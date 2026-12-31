#include "Render.h"
#include "Builder.h"

#include "Shader.h"
#include "Sky.h"
#include "World.h"

#include <map>
#include <dxgi1_4.h>
#include <cfloat>
#include <bit>
#include <unordered_map>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <condition_variable>
#include <mutex>
#include <thread>

namespace Render
{
    using Microsoft::WRL::ComPtr;
    using World::kCell;

    namespace
    {
        using Clock = std::chrono::steady_clock;
        using V3 = float[3];

        double MsSince(Clock::time_point a_from) { return std::chrono::duration<double, std::milli>(Clock::now() - a_from).count(); }

        // the screen's axes in the world: right, up, into it
        struct Axes
        {
            float right[3], up[3], into[3];
            explicit Axes(const View& v)
            {
                const float sy = std::sin(v.yaw), cy = std::cos(v.yaw), st = std::sin(v.tilt), ct = std::cos(v.tilt);
                const float r[3]{ cy, -sy, 0.0f }, u[3]{ sy * st, cy * st, ct }, i[3]{ sy * ct, cy * ct, -st };
                std::copy_n(r, 3, right), std::copy_n(u, 3, up), std::copy_n(i, 3, into);
            }
        };

        bool SameWay(const View& a, const View& b) { return a.yaw == b.yaw && a.tilt == b.tilt; }
        bool Close(const View& a, const View& b) { return std::abs(a.range / b.range - 1.0f) < 1.0e-5f; }  // the same to a hundredth of a pixel
        bool SameSize(const View& a, const View& b) { return std::abs(a.Scale() / b.Scale() - 1.0f) < 1.0e-4f; }

        // ---- a world on the GPU, and what of it is needed to choose from
        // models on the GPU: a point 8 bytes, by its place in the model's own box; corners 2 bytes each, 4 in the few that need them
        struct Shapes { ComPtr<ID3D11Buffer> verts, corners[2]; };
        struct Solid  // a big one's shape, simpler, for the main thread: what markers stand on
        {
            std::vector<std::array<std::uint16_t, 3>> verts;
            std::vector<std::uint16_t>                corners;
        };
        struct Fit  // where a model is: whose Shapes (another land's, if it has the same one), its box
        {
            std::shared_ptr<const Shapes> of;
            std::shared_ptr<const Solid>  solid;
            bool                          wide = false;
            float                         low[3]{}, size[3]{};
        };

        struct Loaded
        {
            std::vector<Fit>                 fits;  // by the model
            float                            far_ = 0.0f;  // the farthest a cell's things reach
            std::vector<std::array<float, 4>> blocks;       // of 8 x 8 cells: a ball round all that stands in them (no size: nothing does)
            float                            lowest = 0.0f, highest = 0.0f;  // the cells' heights
            std::size_t                      bytes[4]{}, shared = 0;  // models, land, files, the game's memory
            std::uint32_t                    id = 0;
            int                              x = 0, y = 0, wide = 0, high = 0;
            float                            low = 0.0f, unit = 0.0f;
            std::vector<std::uint8_t>        present;
            std::vector<float>               middle, reach;  // a cell's height, how far what stands in it reaches
            std::vector<float>               coarse;         // the land every 1024 units
            std::vector<World::Model>        models;
            std::vector<std::uint32_t>       which, starts;
            std::vector<std::array<float, 13>> places;
            std::vector<std::array<float, 4>>  bounds;
            ComPtr<ID3D11Buffer>             roads;
            UINT                             roadCorners = 0;
            ComPtr<ID3D11ShaderResourceView> land[World::kLevels][2], snow, rim, hues, mood;
            std::vector<std::uint8_t>        moods;  // a cell's, RGBA
            float                            air[4]{};  // its mood, if it is one land alone

            float Ground(float a_x, float a_y) const
            {
                constexpr int n = World::kSide >> (World::kLevels - 1);
                const float   gx = std::clamp((a_x / kCell - static_cast<float>(x)) * n, 0.0f, static_cast<float>(wide * n) - 0.001f), gy = std::clamp((a_y / kCell - static_cast<float>(y)) * n, 0.0f, static_cast<float>(high * n) - 0.001f);
                const int     ix = static_cast<int>(gx), iy = static_cast<int>(gy), row = wide * n + 1;
                const auto    at = [&](int i, int j) { return coarse[static_cast<std::size_t>((iy + j) * row + ix + i)]; };
                return std::lerp(std::lerp(at(0, 0), at(1, 0), gx - static_cast<float>(ix)), std::lerp(at(0, 1), at(1, 1), gx - static_cast<float>(ix)), gy - static_cast<float>(iy));
            }
        };
        // the highest there is at a point: the land, or the big things on it (once it is a_enough: that)
        float Top(const Loaded& w, float a_x, float a_y, float a_enough)
        {
            thread_local std::vector<std::array<float, 2>> flat;  // a thing's points from above, from the one asked about
            float     top = w.Ground(a_x, a_y);
            const int cx = static_cast<int>(std::floor(a_x / kCell)) - w.x, cy = static_cast<int>(std::floor(a_y / kCell)) - w.y, by = static_cast<int>(w.far_ / kCell) + 1;
            for (int j = std::max(cy - by, 0); j <= std::min(cy + by, w.high - 1); ++j) for (int i = std::max(cx - by, 0); i <= std::min(cx + by, w.wide - 1); ++i) {
                const auto cell = static_cast<std::size_t>(j * w.wide + i);
                if (std::hypot((static_cast<float>(i + w.x) + 0.5f) * kCell - a_x, (static_cast<float>(j + w.y) + 0.5f) * kCell - a_y) > w.reach[cell]) continue;
                for (auto n = w.starts[cell]; n < w.starts[cell + 1]; ++n) {
                    const auto& b = w.bounds[n];
                    if (b[3] < 150.0f) break;  // the biggest first
                    const auto& fit = w.fits[w.which[n]];
                    if (!fit.solid || b[2] + b[3] <= top || std::hypot(b[0] - a_x, b[1] - a_y) > b[3]) continue;
                    const auto& p = w.places[n];
                    const float sx = fit.size[0] / 65535.0f, sy = fit.size[1] / 65535.0f, sz = fit.size[2] / 65535.0f;
                    const auto  row = [&](std::size_t k) { return std::array<float, 4>{ p[k] * sx, p[k + 1] * sy, p[k + 2] * sz, p[k] * fit.low[0] + p[k + 1] * fit.low[1] + p[k + 2] * fit.low[2] + p[k + 3] }; };
                    const auto  put = [](const std::array<float, 4>& r_, const std::array<std::uint16_t, 3>& q) { return r_[0] * static_cast<float>(q[0]) + r_[1] * static_cast<float>(q[1]) + r_[2] * static_cast<float>(q[2]) + r_[3]; };
                    const auto  rx = row(0), ry = row(4), rz = row(8);
                    const auto& verts = fit.solid->verts;
                    flat.resize(verts.size());
                    for (std::size_t v = 0; v < verts.size(); ++v) flat[v] = { put(rx, verts[v]) - a_x, put(ry, verts[v]) - a_y };
                    const auto& c = fit.solid->corners;
                    for (std::size_t t = 0; t + 2 < c.size(); t += 3) {
                        const auto &o = flat[c[t]], &u = flat[c[t + 1]], &v = flat[c[t + 2]];
                        const float e0 = u[0] * v[1] - u[1] * v[0], e1 = v[0] * o[1] - v[1] * o[0], e2 = o[0] * u[1] - o[1] * u[0], sum = e0 + e1 + e2;
                        if ((e0 < 0.0f || e1 < 0.0f || e2 < 0.0f) && (e0 > 0.0f || e1 > 0.0f || e2 > 0.0f)) continue;
                        if (std::abs(sum) < 0.001f) continue;
                        top = std::max(top, (e0 * put(rz, verts[c[t]]) + e1 * put(rz, verts[c[t + 1]]) + e2 * put(rz, verts[c[t + 2]])) / sum);
                    }
                    if (top >= a_enough) return top;
                }
            }
            return top;
        }

        struct Scene  // the lands on the map
        {
            std::uint32_t                        id = 0;
            float                                box[4]{};
            std::vector<std::shared_ptr<Loaded>> lands;
            ComPtr<ID3D11ShaderResourceView>     low, moods;  // for the weather, a cell each: the lowest ground round it and how much land there is; its mood
            std::map<std::array<float, 3>, float> stands;  // main thread: what Stand has answered

            const Loaded* Of(float a_x, float a_y) const
            {
                for (const auto& w : lands) {
                    const int x = static_cast<int>(std::floor(a_x / kCell)) - w->x, y = static_cast<int>(std::floor(a_y / kCell)) - w->y;
                    if (x >= 0 && y >= 0 && x < w->wide && y < w->high && w->present[static_cast<std::size_t>(y * w->wide + x)]) return w.get();
                }
                return nullptr;
            }
            float Ground(float a_x, float a_y) const
            {
                const auto w = Of(a_x, a_y);
                return w ? w->Ground(a_x, a_y) : -14000.0f;  // the sea
            }
        };

        std::mutex              worldLock;
        std::shared_ptr<Scene> world;  // under worldLock
        std::shared_ptr<Scene> Current()
        {
            std::scoped_lock guard(worldLock);
            return world;
        }

        // ---- the sheets' rims: rounded, and how far within them a point lies
        constexpr int kRim = 4;  // points a cell

        // to each point the distance to the nearest one that is set, in points
        std::vector<float> Away(const std::vector<std::uint8_t>& a_set, int a_wide, int a_high)
        {
            constexpr float    kFar = 1.0e9f;
            std::vector<float> d(a_set.size());
            for (std::size_t i = 0; i < d.size(); ++i) d[i] = a_set[i] ? 0.0f : kFar;
            std::vector<float> f, z;
            std::vector<int>   v;
            const auto         line = [&](std::size_t a_from, std::size_t a_step, int n) {  // squares of distances, a parabola from each point
                f.resize(static_cast<std::size_t>(n)), v.assign(static_cast<std::size_t>(n), 0), z.assign(static_cast<std::size_t>(n) + 1, 0.0f);
                for (int q = 0; q < n; ++q) f[static_cast<std::size_t>(q)] = d[a_from + static_cast<std::size_t>(q) * a_step];
                int k = 0;
                z[0] = -kFar, z[1] = kFar;
                for (int q = 1; q < n; ++q) {
                    const auto cross = [&](int p) { return (f[static_cast<std::size_t>(q)] - f[static_cast<std::size_t>(p)] + static_cast<float>(q * q - p * p)) / static_cast<float>(2 * (q - p)); };
                    float      s = cross(v[static_cast<std::size_t>(k)]);
                    while (k > 0 && s <= z[static_cast<std::size_t>(k)]) s = cross(v[static_cast<std::size_t>(--k)]);
                    if (s > z[static_cast<std::size_t>(k)]) ++k;
                    v[static_cast<std::size_t>(k)] = q, z[static_cast<std::size_t>(k)] = s, z[static_cast<std::size_t>(k) + 1] = kFar;
                }
                k = 0;
                for (int q = 0; q < n; ++q) {
                    while (z[static_cast<std::size_t>(k) + 1] < static_cast<float>(q)) ++k;
                    const int p = v[static_cast<std::size_t>(k)];
                    d[a_from + static_cast<std::size_t>(q) * a_step] = std::min(static_cast<float>((q - p) * (q - p)) + f[static_cast<std::size_t>(p)], kFar);
                }
            };
            for (int x = 0; x < a_wide; ++x) line(static_cast<std::size_t>(x), static_cast<std::size_t>(a_wide), a_high);
            for (int y = 0; y < a_high; ++y) line(static_cast<std::size_t>(y) * static_cast<std::size_t>(a_wide), 1, a_wide);
            for (auto& e : d) e = std::sqrt(e);
            return d;
        }

        std::vector<std::uint8_t> Rims(const World::Data& w, const std::vector<Builder::Piece>& a_pieces)
        {
            const int                 wide = w.wide * kRim, high = w.high * kRim;
            const auto                points = static_cast<std::size_t>(wide) * static_cast<std::size_t>(high);
            std::vector<std::uint8_t> out(points);
            const auto                pieceAt = [&](int x, int y) {  // a cell's
                for (const auto& p : a_pieces) if (x >= p.x0 + p.dx && x <= p.x1 + p.dx && y >= p.y0 + p.dy && y <= p.y1 + p.dy) return &p;
                return static_cast<const Builder::Piece*>(nullptr);
            };
            for (int group = 0; group < 8; ++group) {
                std::vector<const Builder::Piece*> of(static_cast<std::size_t>(w.wide * w.high));
                bool                               any = false;
                for (int i = 0; i < w.wide * w.high; ++i) {
                    const auto p = w.present[static_cast<std::size_t>(i)] ? pieceAt(i % w.wide + w.x, i / w.wide + w.y) : nullptr;
                    if (p && p->group == group) of[static_cast<std::size_t>(i)] = p, any = true;
                }
                if (!any) continue;
                // room round it: the map's own edge is a rim too
                const int                 w2 = wide + 2, h2 = high + 2;
                const auto                size = static_cast<std::size_t>(w2) * static_cast<std::size_t>(h2);
                const auto                piece = [&](int x, int y) { return x < 1 || y < 1 || x > wide || y > high ? nullptr : of[static_cast<std::size_t>((y - 1) / kRim * w.wide + (x - 1) / kRim)]; };
                std::vector<std::uint8_t> set(size);
                for (int y = 0; y < h2; ++y) for (int x = 0; x < w2; ++x) set[static_cast<std::size_t>(y * w2 + x)] = !piece(x, y);
                const auto deep = Away(set, w2, h2);
                // what a disc of that size reaches without leaving the sheet: its corners go round
                std::map<float, std::vector<float>> reach;
                // ...no larger than the land lets in: a world of a few cells would go whole
                struct Edge { float deepest = 0.0f, round = 0.0f, fade = 0.0f; };
                std::map<const Builder::Piece*, Edge> edges;
                for (int y = 0; y < h2; ++y) for (int x = 0; x < w2; ++x) if (const auto p = piece(x, y)) { auto& e = edges[p]; e.deepest = std::max(e.deepest, deep[static_cast<std::size_t>(y * w2 + x)] / kRim); }
                for (auto& [p, e] : edges) {
                    const bool fits = p->round <= e.deepest * 0.75f;
                    e.round = fits ? p->round : e.deepest * 0.6f, e.fade = fits ? p->fade : std::min(p->fade, e.round * 0.5f);
                }
                for (int y = 0; y < h2; ++y) for (int x = 0; x < w2; ++x) {
                    const auto p = piece(x, y);
                    if (!p) continue;
                    const auto& edge = edges[p];
                    auto&       d = reach[edge.round];
                    if (d.empty()) {
                        for (std::size_t i = 0; i < size; ++i) set[i] = deep[i] >= edge.round * kRim;
                        d = Away(set, w2, h2);
                    }
                    // not along a ruler: in some places further in than in others
                    const float cx = static_cast<float>(x) / kRim, cy = static_cast<float>(y) / kRim;
                    const float waves = 0.5f + 0.3f * std::sin(cx * 0.21f + 1.7f * std::sin(cy * 0.17f + 0.6f)) + 0.2f * std::sin(cy * 0.33f + 1.5f * std::sin(cx * 0.27f + 2.0f));
                    const float in = std::clamp((edge.round - d[static_cast<std::size_t>(y * w2 + x)] / kRim - waves * edge.fade * (p->sea ? 0.8f : 0.4f)) / edge.fade, 0.0f, 1.0f);
                    // a small island goes whole, but where its own sea ends
                    const bool  isle = w.present[static_cast<std::size_t>((y - 1) / kRim * w.wide + (x - 1) / kRim)] & 4;
                    const float out_ = isle ? std::max(in, std::clamp((deep[static_cast<std::size_t>(y * w2 + x)] / kRim - 0.25f) / 0.75f, 0.0f, 1.0f)) : in;
                    out[static_cast<std::size_t>((y - 1) * wide + x - 1)] = static_cast<std::uint8_t>(out_ * 255.0f + 0.5f);
                }
            }
            return out;
        }

        // ---- choosing what is on a picture: on a thread of its own, the picture's frames wait for it
        struct Instance { float row[3][4], extra[4]; };
        struct Call { UINT corners, count, first; INT base; UINT from; std::uint32_t kind, land; const Shapes* of; bool wide; };  // (of: the order's world has it)
        struct List
        {
            std::vector<Instance> data;
            std::vector<Call>     calls;
            std::size_t           triangles = 0;
        };

        struct Sun  // the square of its light that is drawn into the map
        {
            std::uint32_t world = 0;  // 0: nothing yet
            bool          trees = false, plants = false;
            float         dir[3]{}, x[4]{}, y[4]{}, z[4]{}, half = 0.0f, reach = 0.0f, u = 0.0f, v = 0.0f, low = 0.0f, high = 0.0f;
        };
        constexpr UINT kSunSize = 4096;

        struct Order
        {
            std::shared_ptr<Scene>  world;
            View                    view;  // of the whole picture (larger than the screen)
            Look                    look;
            float                   rows[3][4]{};
            float                   depth = 0.0f;  // the depth a world unit
            float                   fine = 1.0f;   // (on a screen of more lines than 1080 no more than there: px of those)
        };
        struct Chosen
        {
            List                      things, shadows;
            float                     ms = 0.0f, low = 0.0f, high = 0.0f;  // what choosing took; the heights of what is there
            Sun                       sun;
            std::vector<std::vector<std::int32_t>> cells;  // by the land
            Order                     order;
        };

        std::mutex              chooseLock;
        std::condition_variable chooseWake, chooseDone;
        std::optional<Order>    asked;
        std::optional<Chosen>   chosen;

        // what throws shadows is chosen on another thread: no picture waits for that
        struct Cast
        {
            std::shared_ptr<Scene> world;
            Sun                    sun;
            List                   list;
            float                  ms = 0.0f;
        };
        std::mutex              castLock;
        std::condition_variable castWake, castDone;
        std::optional<Cast>     castAsked, castChosen;

        // with these rows of a projection, px a world unit: what is seen and not too small, each as fine as its size asks for
        struct Edges { float x0 = -1.0f, y0 = -1.0f, x1 = 1.0f, y1 = 1.0f; };  // of the picture (clip space): a part of it
        struct Span { int x0 = 0, y0 = 0, x1 = INT_MAX, y1 = INT_MAX; };  // cells of a land, the last ones not

        // the cells from which something can be seen in a part of a picture, or throw its shadow into it
        Span Under(const Loaded& w, const Order& a_o, const Edges& e, float a_reach, bool a_shadows)
        {
            const auto& v = a_o.view;
            const Axes  a(v);
            const auto& sun = a_o.look.sun;
            const float s = v.Scale(), low = std::min(w.lowest, -14000.0f), sy = std::max(std::sin(v.tilt), 0.05f);
            float       box[4]{ 1.0e9f, 1.0e9f, -1.0e9f, -1.0e9f };
            for (const float x : { e.x0, e.x1 }) for (const float y : { e.y0, e.y1 }) for (const float z : { a_shadows ? low : w.lowest, w.highest }) {
                const float across = x * v.width * 0.5f / s, along = (y * v.height * 0.5f / s - a.up[2] * (z - v.z)) / sy;
                for (const float down : { 0.0f, a_shadows ? std::max(w.highest + a_reach - z, 0.0f) : 0.0f }) {
                    const float gx = v.x + std::cos(v.yaw) * across + std::sin(v.yaw) * along + sun[0] / std::max(sun[2], 0.1f) * down, gy = v.y - std::sin(v.yaw) * across + std::cos(v.yaw) * along + sun[1] / std::max(sun[2], 0.1f) * down;
                    box[0] = std::min(box[0], gx), box[1] = std::min(box[1], gy), box[2] = std::max(box[2], gx), box[3] = std::max(box[3], gy);
                }
            }
            // (what stands out of its cell's height or place: its reach over the ground, as much again leaning into sight)
            const float room = a_reach * (1.0f + std::abs(a.up[2]) / sy) + kCell;
            const auto  cell = [](float at, int from, int most) { return std::clamp(static_cast<int>(std::floor(at / kCell)) - from, 0, most); };
            return { cell(box[0] - room, w.x, w.wide), cell(box[1] - room, w.y, w.high), cell(box[2] + room + kCell, w.x, w.wide), cell(box[3] + room + kCell, w.y, w.high) };
        }

        struct Sweep  // only what throws its shadow into that part
        {
            const Order* order;
            Edges        in;
            float        low;  // no ground under this
        };
        void Pick(const Loaded& w, const float (&r0)[4], const float (&r1)[4], float a_scale, bool a_sun, unsigned a_kinds, std::uint32_t a_land, List& a_out, const Edges& e = {}, const Sweep* a_sweep = nullptr, const Span& a_span = {})
        {
            const auto had = a_out.data.size();
            const float len0 = std::hypot(r0[0], r0[1], r0[2]), len1 = std::hypot(r1[0], r1[1], r1[2]);
            const auto  dot = [](const float* a_row, const float* p) { return a_row[0] * p[0] + a_row[1] * p[1] + a_row[2] * p[2] + a_row[3]; };
            float       by[2]{}, len[2]{};  // a shadow's way over the picture, a unit it falls
            if (a_sweep) for (int i = 0; i < 2; ++i) {
                const auto& row = a_sweep->order->rows[i];
                const auto& sun = a_sweep->order->look.sun;
                by[i] = -(row[0] * sun[0] + row[1] * sun[1] + row[2] * sun[2]) / std::max(sun[2], 0.1f), len[i] = std::hypot(row[0], row[1], row[2]);
            }
            const auto  off = [&](const float* p, float q) {
                const float x = dot(r0, p), y = dot(r1, p);
                if (x > e.x1 + q * len0 || x < e.x0 - q * len0 || y > e.y1 + q * len1 || y < e.y0 - q * len1) return true;
                if (!a_sweep) return false;
                const auto& in = a_sweep->in;
                const float down = std::max(p[2] + q - a_sweep->low, 0.0f), sx = dot(a_sweep->order->rows[0], p), sy = dot(a_sweep->order->rows[1], p), tx = sx + by[0] * down, ty = sy + by[1] * down;
                return std::min(sx, tx) > in.x1 + q * len[0] || std::max(sx, tx) < in.x0 - q * len[0] || std::min(sy, ty) > in.y1 + q * len[1] || std::max(sy, ty) < in.y0 - q * len[1];
            };
            const float half[2]{ static_cast<float>(w.wide) * kCell * 0.5f, static_cast<float>(w.high) * kCell * 0.5f }, all[3]{ static_cast<float>(w.x) * kCell + half[0], static_cast<float>(w.y) * kCell + half[1], 0.0f };
            if (off(all, std::hypot(half[0], half[1]) + 60000.0f)) return;
            // px across, half of it: smaller is not drawn; px a simpler one may be off by
            const float least = a_sun ? 3.5f : std::clamp(3.0f - a_scale * 45.0f, 1.0f, 3.0f), error = a_sun ? 4.0f : std::clamp(4.2f - a_scale * 60.0f, 1.2f, 4.2f);
            thread_local std::vector<std::pair<std::uint32_t, std::uint32_t>> found;
            thread_local std::vector<std::uint32_t>                           counts, at;
            found.clear();
            const int across = (w.wide + 7) / 8, right = std::min(a_span.x1, w.wide), bottom = std::min(a_span.y1, w.high);
            for (int row = a_span.y0 / 8; row * 8 < bottom; ++row) for (int column = a_span.x0 / 8; column * 8 < right; ++column) {
                const auto& block = w.blocks[static_cast<std::size_t>(row * across + column)];
                if (block[3] <= 0.0f || off(block.data(), block[3])) continue;
            for (int cy = std::max(row * 8, a_span.y0); cy < std::min(row * 8 + 8, bottom); ++cy) for (int cx = std::max(column * 8, a_span.x0); cx < std::min(column * 8 + 8, right); ++cx) {
                const auto i = static_cast<std::size_t>(cy) * static_cast<std::size_t>(w.wide) + static_cast<std::size_t>(cx);
                if (w.starts[i] == w.starts[i + 1]) continue;
                const float middle[3]{ (static_cast<float>(static_cast<int>(i) % w.wide + w.x) + 0.5f) * kCell, (static_cast<float>(static_cast<int>(i) / w.wide + w.y) + 0.5f) * kCell, w.middle[i] };
                if (off(middle, w.reach[i])) continue;
                for (auto n = w.starts[i]; n < w.starts[i + 1]; ++n) {
                    const auto& b = w.bounds[n];
                    const float px = b[3] * a_scale;
                    if (px < least) {  // the biggest first: the rest are smaller still. A cell's water stays, or its bed shows
                        if (b[3] < 2000.0f) break;
                        if (w.models[w.which[n]].kind != World::kWater) continue;
                    }
                    if (!(a_kinds >> w.models[w.which[n]].kind & 1) || off(b.data(), b[3])) continue;
                    auto level = static_cast<std::uint32_t>(World::kLods - 1);
                    while (level > 0 && px > error * World::kFine[level - 1]) --level;
                    found.emplace_back(w.which[n] * static_cast<std::uint32_t>(World::kLods) + level, n);
                }
            }
            }
            if (found.empty()) return;
            const auto instance = [&](Instance& to, std::uint32_t n) {
                const auto& p = w.places[n];
                const auto& fit = w.fits[w.which[n]];
                for (std::size_t a = 0; a < 3; ++a) {  // out of the model's box, then to where it stands
                    const float* row = p.data() + a * 4;
                    to.row[a][3] = row[3] + row[0] * fit.low[0] + row[1] * fit.low[1] + row[2] * fit.low[2];
                    for (std::size_t b = 0; b < 3; ++b) to.row[a][b] = row[b] * fit.size[b];
                }
                to.extra[0] = to.extra[1] = to.extra[2] = 0.0f;
                to.extra[3] = w.places[n][12];
            };
            const auto call = [&](std::size_t a_key, std::uint32_t from, std::uint32_t to) {
                const auto  i = a_key / World::kLods, l = a_key % World::kLods;
                const auto& m = w.models[i];
                if (m.count[l] == 0) return;
                a_out.calls.push_back({ m.count[l], to - from, m.first[l], m.base, static_cast<UINT>(had) + from, m.kind, a_land, w.fits[i].of.get(), w.fits[i].wide });
                a_out.triangles += static_cast<std::size_t>(m.count[l]) / 3 * (to - from);
            };
            a_out.data.resize(had + found.size());
            if (found.size() * 8 < w.models.size() * World::kLods) {  // few of many
                std::ranges::sort(found);
                for (std::size_t i = 0, from = 0; i < found.size(); ++i) {
                    instance(a_out.data[had + i], found[i].second);
                    if (i + 1 == found.size() || found[i + 1].first != found[i].first) call(found[i].first, static_cast<std::uint32_t>(from), static_cast<std::uint32_t>(i + 1)), from = i + 1;
                }
                return;
            }
            counts.assign(w.models.size() * World::kLods + 1, 0);
            for (const auto& [key, n] : found) ++counts[key + 1];
            for (std::size_t i = 1; i < counts.size(); ++i) counts[i] += counts[i - 1];
            at.assign(counts.begin(), counts.end());
            for (const auto& [key, n] : found) instance(a_out.data[had + at[key]++], n);
            for (std::size_t i = 0; i + 1 < counts.size(); ++i) if (counts[i + 1] > counts[i]) call(i, counts[i], counts[i + 1]);
        }

        // the heights of what a picture shows, but for the odd ones
        std::pair<float, float> Heights(const Order& a_o)
        {
            const auto& m = a_o.rows;
            const auto  off = [&](float x, float y, float z) { return std::max(std::abs(m[0][0] * x + m[0][1] * y + m[0][2] * z + m[0][3]), std::abs(m[1][0] * x + m[1][1] * y + m[1][2] * z + m[1][3])); };
            const float len = std::max(std::hypot(m[0][0], m[0][1], m[0][2]), std::hypot(m[1][0], m[1][1], m[1][2]));
            const bool  close = len * kCell > 0.1f;  // few cells on it: more of each, and what stands there (a town on a rock over the sea)
            constexpr int   n = World::kSide >> (World::kLevels - 1);
            constexpr float step = kCell / n;
            std::vector<float> all;
            for (const auto& land : a_o.world->lands) {
            const auto& w = *land;
            for (std::size_t i = 0; i < w.present.size(); ++i) {
                if (!w.present[i]) continue;
                const int   cx = static_cast<int>(i) % w.wide, cy = static_cast<int>(i) / w.wide;
                const float x = static_cast<float>(cx + w.x) * kCell, y = static_cast<float>(cy + w.y) * kCell, at = off(x + kCell / 2, y + kCell / 2, w.middle[i]);
                if (!close) {
                    if (at < 1.0f) all.push_back(w.middle[i]);
                    continue;
                }
                if (at > 1.0f + std::max(w.reach[i], 9000.0f) * len) continue;
                for (int k = 0; k < n * n; ++k) {
                    const float z = w.coarse[static_cast<std::size_t>((cy * n + k / n) * (w.wide * n + 1) + cx * n + k % n)];
                    if (off(x + static_cast<float>(k % n) * step, y + static_cast<float>(k / n) * step, z) < 1.0f) all.push_back(z);
                }
                for (auto t = w.starts[i]; t < std::min(w.starts[i + 1], w.starts[i] + 150u); ++t)
                    if (const auto& b = w.bounds[t]; w.models[w.which[t]].kind != World::kWater && off(b[0], b[1], b[2]) < 1.0f) all.push_back(b[2]);
            }
            }
            if (all.size() < 4) {
                const float z = a_o.world->Ground(a_o.view.x, a_o.view.y);
                return { z, z };
            }
            const auto at = [&](std::size_t k) { std::ranges::nth_element(all, all.begin() + static_cast<std::ptrdiff_t>(k)); return all[k]; };
            const float low = at(all.size() / 20);
            return { low, at(all.size() - 1 - all.size() / 20) };
        }

        // the square of the light set over a point: on whole texels, so that the shadows' edges stay as they are from one to the next
        void Place(Sun& s, const float (&at)[3])
        {
            const auto& d = s.dir;
            const float flat = std::hypot(d[0], d[1]), ax[3]{ -d[1] / flat, d[0] / flat, 0.0f }, ay[3]{ -d[2] * ax[1], d[2] * ax[0], flat };
            const auto  along = [&](const float* a) { return a[0] * at[0] + a[1] * at[1] + a[2] * at[2]; };
            const float texel = 2.0f * s.half / static_cast<float>(kSunSize), deep = s.half + 8000.0f;
            s.u = std::round(along(ax) / texel) * texel, s.v = std::round(along(ay) / texel) * texel;
            for (int i = 0; i < 3; ++i) s.x[i] = ax[i] / s.half, s.y[i] = ay[i] / s.half, s.z[i] = -d[i] / (2.0f * deep);
            s.x[3] = -s.u / s.half, s.y[3] = -s.v / s.half, s.z[3] = 0.5f + along(d) / (2.0f * deep);
        }

        // how far from the picture's middle the light's square has to reach, whichever way it is turned; at: that middle, where what is there lies
        float Needed(const View& v, float low, float high, float (&at)[3])
        {
            const float st = std::sin(v.tilt), mid = (low + high) * 0.5f, back = (mid - v.z) / std::max(st, 0.2f) * std::cos(v.tilt);
            at[0] = v.x - std::sin(v.yaw) * back, at[1] = v.y - std::cos(v.yaw) * back, at[2] = mid;
            return std::hypot(v.range * v.width / v.height, v.range / std::max(st, 0.35f)) + 500.0f + std::min((high - low) * 0.6f, 8000.0f);
        }

        // The light's maps: the light stands still while the view does not, so they are kept: squares of a few sizes, each twice as
        // wide as the one before, the largest over all there is. A picture takes the finest of those that cover it
        constexpr float kLeastHalf = 8000.0f;
        float Largest(const Scene& w)
        {
            const float all = std::hypot(w.box[2] - w.box[0], w.box[3] - w.box[1]) * 0.5f * 1.05f + 12000.0f;
            float       half = kLeastHalf;
            while (half < all) half *= 2.0f;
            return half;
        }

        // how far the middle of what a view shows is from the middle of the square
        float Aside(const Sun& s, const float (&at)[3])
        {
            const float flat = std::hypot(s.dir[0], s.dir[1]), ax[3]{ -s.dir[1] / flat, s.dir[0] / flat, 0.0f }, ay[3]{ -s.dir[2] * ax[1], s.dir[2] * ax[0], flat };
            const auto  along = [&](const float* a) { return a[0] * at[0] + a[1] * at[1] + a[2] * at[2]; };
            return std::hypot(along(ax) - s.u, along(ay) - s.v);
        }

        bool Like(const Sun& s, const Scene& w, const Look& l) { return s.world == w.id && s.trees == l.trees && s.plants == l.plants && std::equal(std::begin(s.dir), std::end(s.dir), std::begin(l.sun)); }

        // the cells of land in a part of the picture
        void Fields(const Order& a_o, const Edges& e, Chosen& c)
        {
            const auto outside = [](float a, float a_low, float a_high, const float (&r)[4]) { const float room = 9000.0f * std::hypot(r[0], r[1], r[2]); return a > a_high + room || a < a_low - room; };
            const auto off = [&](float x, float y, float z) { const auto at = [&](const float (&r)[4]) { return r[0] * x + r[1] * y + r[2] * z + r[3]; }; return outside(at(a_o.rows[0]), e.x0, e.x1, a_o.rows[0]) || outside(at(a_o.rows[1]), e.y0, e.y1, a_o.rows[1]); };
            for (const auto& land : a_o.world->lands) {
                const auto& w = *land;
                auto&       cells = c.cells.emplace_back();
                const auto  span = Under(w, a_o, e, 9000.0f, false);
                for (int cy = span.y0; cy < span.y1; ++cy) for (int cx = span.x0; cx < span.x1; ++cx) {
                    const int   i = cy * w.wide + cx;
                    const float x = (static_cast<float>(cx + w.x) + 0.5f) * kCell, y = (static_cast<float>(cy + w.y) + 0.5f) * kCell;
                    if (w.present[static_cast<std::size_t>(i)] && !off(x, y, w.middle[static_cast<std::size_t>(i)])) cells.push_back(i % w.wide), cells.push_back(i / w.wide);
                }
            }
        }

        Chosen Choose(const Order& a_o)
        {
            Chosen         c;
            const auto     start = Clock::now();
            const auto&    lands = a_o.world->lands;
            const unsigned grows = (a_o.look.trees ? 8u : 0u) | (a_o.look.plants ? 48u : 0u);
            for (std::uint32_t k = 0; k < lands.size(); ++k) Pick(*lands[k], a_o.rows[0], a_o.rows[1], a_o.view.Scale() * a_o.fine, false, 3u | grows | (a_o.look.water ? 4u : 0u), k, c.things);
            std::tie(c.low, c.high) = Heights(a_o);
            Fields(a_o, {}, c);
            c.ms = static_cast<float>(MsSince(start));
            return c;
        }

        void Chooser()
        {
            for (;;) {
                Order o;
                {
                    std::unique_lock guard(chooseLock);
                    chooseWake.wait(guard, [] { return asked.has_value(); });
                    o = std::move(*asked);
                    asked.reset();
                }
                auto c = Choose(o);
                c.order = std::move(o);
                std::scoped_lock guard(chooseLock);
                chosen = std::move(c);
                chooseDone.notify_all();
            }
        }

        void Caster()
        {
            for (;;) {
                Cast o;
                {
                    std::unique_lock guard(castLock);
                    castWake.wait(guard, [] { return castAsked.has_value(); });
                    o = std::move(*castAsked);
                    castAsked.reset();
                }
                const auto     start = Clock::now();
                const auto&    s = o.sun;
                const unsigned kinds = 3u | (s.trees ? 8u : 0u) | (s.plants ? 48u : 0u);
                for (std::uint32_t k = 0; k < o.world->lands.size(); ++k) Pick(*o.world->lands[k], s.x, s.y, static_cast<float>(kSunSize) / (2.0f * s.half), true, kinds, k, o.list);
                o.ms = static_cast<float>(MsSince(start));
                std::scoped_lock guard(castLock);
                castChosen = std::move(o);
                castDone.notify_all();
            }
        }

        // ---- the shaders, compiled on a thread
        enum Entry { kVs, kPs, kVsSun, kVsRoad, kPsRoad, kVsAll, kVsLand, kPsLand, kPsColour, kPsColour2, kPsColour4, kPsSea, kPsSky, kVsDrop, kPsDrop, kEntries };
        struct
        {
            std::atomic_bool done = false;
            ComPtr<ID3DBlob> blobs[kEntries];
        } compiled;

        // two sheets of clouds without a seam, each its own; with their smaller ones
        constexpr int                           kNoise = 512;
        std::vector<std::vector<std::uint16_t>> noise;

        void Noise()
        {
            std::vector<float> all(kNoise * kNoise * 2);
            const auto hash = [](std::uint32_t x, std::uint32_t y, std::uint32_t s) {
                std::uint32_t h = x * 374761393u + y * 668265263u + s * 2246822519u;
                h = (h ^ (h >> 13)) * 1274126177u;
                return static_cast<float>((h ^ (h >> 16)) & 0xFFFF) / 65535.0f * 6.2831853f;
            };
            for (std::uint32_t c = 0; c < 2; ++c) {
                float least = 1e9f, most = -1e9f;
                for (int y = 0; y < kNoise; ++y) for (int x = 0; x < kNoise; ++x) {
                    float sum = 0.0f, part = 1.0f;
                    for (std::uint32_t o = 0, n = 5; o < 6; ++o, n *= 2, part *= 0.52f) {
                        const float u = static_cast<float>(x) * static_cast<float>(n) / kNoise, v = static_cast<float>(y) * static_cast<float>(n) / kNoise;
                        const auto  i = static_cast<std::uint32_t>(u), j = static_cast<std::uint32_t>(v);
                        const float fx = u - static_cast<float>(i), fy = v - static_cast<float>(j);
                        const auto  at = [&](std::uint32_t a, std::uint32_t b) { const float t = hash((i + a) % n, (j + b) % n, o * 7 + c * 101); return std::cos(t) * (fx - static_cast<float>(a)) + std::sin(t) * (fy - static_cast<float>(b)); };
                        const float sx = fx * fx * fx * (fx * (fx * 6.0f - 15.0f) + 10.0f), sy = fy * fy * fy * (fy * (fy * 6.0f - 15.0f) + 10.0f);
                        sum += part * std::lerp(std::lerp(at(0, 0), at(1, 0), sx), std::lerp(at(0, 1), at(1, 1), sx), sy);
                    }
                    all[static_cast<std::size_t>(y * kNoise + x) * 2 + c] = sum;
                    least = std::min(least, sum), most = std::max(most, sum);
                }
                for (std::size_t i = c; i < all.size(); i += 2) all[i] = (all[i] - least) / (most - least);
            }
            for (int n = kNoise; n; n /= 2) {
                auto& to = noise.emplace_back();
                for (const float f : all) to.push_back(static_cast<std::uint16_t>(f * 65535.0f + 0.5f));
                std::vector<float> less;
                for (int y = 0; y < n / 2; ++y) for (int x = 0; x < n / 2; ++x) for (int c = 0; c < 2; ++c) {
                    const auto at = [&](int a, int b) { return all[static_cast<std::size_t>((y * 2 + b) * n + x * 2 + a) * 2 + static_cast<std::size_t>(c)]; };
                    less.push_back((at(0, 0) + at(1, 0) + at(0, 1) + at(1, 1)) * 0.25f);
                }
                all = std::move(less);
            }
        }

        void Compile()
        {
            constexpr std::pair<const char*, const char*> kNames[kEntries]{ { "VS", "vs_5_0" }, { "PS", "ps_5_0" }, { "VSSun", "vs_5_0" }, { "VSRoad", "vs_5_0" }, { "PSRoad", "ps_5_0" }, { "VSAll", "vs_5_0" },
                { "VSLand", "vs_5_0" }, { "PSLand", "ps_5_0" }, { "PSColour", "ps_5_0" }, { "PSColour", "ps_5_0" }, { "PSColour", "ps_5_0" }, { "PSSea", "ps_5_0" }, { "PSSky", "ps_5_0" }, { "VSDrop", "vs_5_0" }, { "PSDrop", "ps_5_0" } };
            // the colours' one takes a second or two: several at once
            std::atomic_int          next = 0;
            std::vector<std::thread> threads;
            for (int n = 0; n < 4; ++n) threads.emplace_back([&] { for (int i; (i = next++) < kEntries;) {
                ComPtr<ID3DBlob> errors;
                const D3D_SHADER_MACRO many[]{ { "MANY", i == kPsColour2 || i == kPsColour4 ? "1" : "0" }, { "SAMPLES", i == kPsColour4 ? "4" : i == kPsColour2 ? "2" : "1" }, {} };
                const std::string_view text = i >= kPsSky ? std::string_view(Shader::kSky) : std::string_view(Shader::kText);
                if (FAILED(D3DCompile(text.data(), text.size(), "world", many, nullptr, kNames[i].first, kNames[i].second, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &compiled.blobs[i], &errors)))
                    logger::error("render: {} does not compile: {}", kNames[i].first, errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
            } });
            Noise();
            for (auto& one : threads) one.join();
            compiled.done = true;
        }

        // ---- render thread from here on
        struct Constants { float row0[4], row1[4], row2[4], size[4], road[4], snowMap[4], sunX[4], sunY[4], sunZ[4], sunDir[4], sunLook[4], around[4], tint[4], stepX[4], stepY[4], stepZ[4], air[4]; };

        struct SkyConstants { float rows[3][4], size[4], box[4], here[4], now[4], calm[4], drift[2][4], fall[4], sun[4], eye[4]; };

        constexpr int kGrids[]{ 32, 16, 8, 4 }, kStrides = 4;  // points a cell of the land; every 1, 2, 4, 8 of them a triangle
        struct
        {
            bool                             tried = false, ready = false;
            ComPtr<ID3D11VertexShader>       vs, vsSun, vsRoad, vsAll, vsLand, vsDrop;
            ComPtr<ID3D11PixelShader>        ps, psRoad, psLand, psSea, psColour[3], psSky, psDrop;
            ComPtr<ID3D11InputLayout>        layout, roadLayout;
            ComPtr<ID3D11Buffer>             cb, kindCb, shadeCb, skyCb, gridCb, gridIb, cells;
            ComPtr<ID3D11ShaderResourceView> cellsSrv;
            UINT                             cellRoom = 0;
            UINT                             first[4][kStrides]{}, count[4][kStrides]{};
            ComPtr<ID3D11RasterizerState>    raster, sunRaster;
            ComPtr<ID3D11DepthStencilState>  depth, corners;
            ComPtr<ID3D11BlendState>         plain, most, times, over;
            ComPtr<ID3D11SamplerState>       compare, wrap, edge;
            ComPtr<ID3D11ShaderResourceView> noise, grain;
            ComPtr<ID3D11BlendState>         onSea;
        } r;

        struct  // what is where: each point's surface and depth, the roads (Shader.h: Thin)
        {
            int                              width = 0, height = 0;
            UINT                             samples = 0;
            ComPtr<ID3D11RenderTargetView>   rtv, roadRtv;
            ComPtr<ID3D11DepthStencilView>   dsv;
            ComPtr<ID3D11ShaderResourceView> srv, depthSrv, roadSrv;
        } target;

        struct SunMap
        {
            ComPtr<ID3D11DepthStencilView>   dsv;
            ComPtr<ID3D11ShaderResourceView> srv;
            Sun                              held, begun;  // all of it drawn; ...some of it: the calls before next
            std::size_t                      next = 0;
            bool                             none = false;  // no room for it
        } suns[4], spare, stripMap;  // those there are; the one being drawn; a strip's own

        struct Sheet  // the picture there is, and room for the next
        {
            ComPtr<ID3D11Texture2D>          color, depth;
            ComPtr<ID3D11RenderTargetView>   colorRtv, depthRtv;
            ComPtr<ID3D11ShaderResourceView> srv, depthSrv;
            std::uint32_t                    world = 0;  // 0: none
            View                             view;
            Look                             look;
            Sun                              sun;
            float                            scale = 0.0f;  // what is on it was chosen for this
        } sheets[2];
        int    front = 0;
        Sheet& Shown() { return sheets[front]; }

        struct  // the picture with the weather over it
        {
            ComPtr<ID3D11Texture2D>          texture;
            ComPtr<ID3D11RenderTargetView>   rtv;
            ComPtr<ID3D11ShaderResourceView> srv;
            int                              width = 0, height = 0;
            Clock::time_point                last{};
            double                           clouds = 0.31, mist = 0.0, rain = 0.0, snow = 0.0, time = 0.0;
        } skies;

        struct Vessel  // the instances' buffer
        {
            ComPtr<ID3D11Buffer> buffer;
            UINT                 room = 0;
        };

        struct Job  // a list, and how far it has been drawn
        {
            Order  order;
            Chosen list;
            bool   fresh = false;  // not on the GPU yet
            Vessel things, shadows;
        } job, strip, cast;  // (cast: into the spare map)
        std::size_t castPoured = 0;
        bool casting = false, castWaiting = false;  // there is some of it to draw; it is being chosen
        bool waiting = false;  // the chooser is at the next list

        struct  // what is being drawn
        {
            Order*     order = nullptr;
            Chosen*    list = nullptr;
            D3D11_RECT clip{};
        } on;
        Stats stats;
        std::vector<float> spent[4];  // ms of each picture since Recount: whole, moved (the GPU's); the same (the CPU's)

        struct Query
        {
            ComPtr<ID3D11Query> clock, from, to;
            bool                pending = false;
            int                 kind = 0;  // 1 a strip, 2 all of it drawn
        } queries[8];

        bool Init(ID3D11Device* d)
        {
            if (r.tried || !compiled.done) return r.ready;
            r.tried = true;
            auto& b = compiled.blobs;
            for (const auto& blob : b) if (!blob) return false;
            const auto vs = [&](Entry e, ComPtr<ID3D11VertexShader>& to) { return SUCCEEDED(d->CreateVertexShader(b[e]->GetBufferPointer(), b[e]->GetBufferSize(), nullptr, &to)); };
            const auto ps = [&](Entry e, ComPtr<ID3D11PixelShader>& to) { return SUCCEEDED(d->CreatePixelShader(b[e]->GetBufferPointer(), b[e]->GetBufferSize(), nullptr, &to)); };
            bool       ok = vs(kVs, r.vs) && ps(kPs, r.ps) && vs(kVsSun, r.vsSun) && vs(kVsRoad, r.vsRoad) && ps(kPsRoad, r.psRoad) && vs(kVsAll, r.vsAll) && vs(kVsLand, r.vsLand) && ps(kPsLand, r.psLand) && ps(kPsColour, r.psColour[0]) && ps(kPsColour2, r.psColour[1]) && ps(kPsColour4, r.psColour[2]) && ps(kPsSea, r.psSea) && ps(kPsSky, r.psSky) && vs(kVsDrop, r.vsDrop) && ps(kPsDrop, r.psDrop);
            const D3D11_INPUT_ELEMENT_DESC elements[]{ { "POSITION", 0, DXGI_FORMAT_R16G16B16A16_UNORM, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 }, { "ROW", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
                { "ROW", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 }, { "ROW", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D11_INPUT_PER_INSTANCE_DATA, 1 }, { "EXTRA", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 48, D3D11_INPUT_PER_INSTANCE_DATA, 1 } };
            const D3D11_INPUT_ELEMENT_DESC road{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 };
            ok = ok && SUCCEEDED(d->CreateInputLayout(elements, 5, b[kVs]->GetBufferPointer(), b[kVs]->GetBufferSize(), &r.layout)) && SUCCEEDED(d->CreateInputLayout(&road, 1, b[kVsRoad]->GetBufferPointer(), b[kVsRoad]->GetBufferSize(), &r.roadLayout));
            const auto room = [&](UINT a_size, ComPtr<ID3D11Buffer>& to) { const D3D11_BUFFER_DESC c{ a_size, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 }; return SUCCEEDED(d->CreateBuffer(&c, nullptr, &to)); };
            ok = ok && room(sizeof(Constants), r.cb) && room(16, r.kindCb) && room(16, r.shadeCb) && room(sizeof(SkyConstants), r.skyCb) && room(32, r.gridCb);
            std::vector<std::uint32_t> ix;
            for (int g = 0; g < 4; ++g) {
                const auto n = static_cast<std::uint32_t>(kGrids[g]), side = n + 1;
                for (int s = 0; s < kStrides && (1u << s) <= n; ++s) {
                    const std::uint32_t k = 1u << s;
                    r.first[g][s] = static_cast<UINT>(ix.size());
                    for (std::uint32_t y = 0; y < n; y += k) for (std::uint32_t x = 0; x < n; x += k) {
                        const std::uint32_t i = y * side + x, j = i + k, l = i + k * side, m = l + k;
                        if ((x / k ^ y / k) & 1) ix.insert(ix.end(), { i, j, l, j, m, l });  // (as the game's own land: leaning one way, then the other)
                        else ix.insert(ix.end(), { i, j, m, i, m, l });
                    }
                    r.count[g][s] = static_cast<UINT>(ix.size()) - r.first[g][s];
                }
            }
            const D3D11_BUFFER_DESC      id{ static_cast<UINT>(ix.size() * 4), D3D11_USAGE_IMMUTABLE, D3D11_BIND_INDEX_BUFFER, 0, 0, 0 };
            const D3D11_SUBRESOURCE_DATA from{ ix.data(), 0, 0 };
            ok = ok && SUCCEEDED(d->CreateBuffer(&id, &from, &r.gridIb));
            D3D11_RASTERIZER_DESC rs{};
            rs.FillMode = D3D11_FILL_SOLID, rs.CullMode = D3D11_CULL_NONE, rs.DepthClipEnable = rs.MultisampleEnable = rs.ScissorEnable = TRUE;
            ok = ok && SUCCEEDED(d->CreateRasterizerState(&rs, &r.raster));
            rs.DepthClipEnable = FALSE, rs.MultisampleEnable = rs.ScissorEnable = FALSE, rs.SlopeScaledDepthBias = 1.5f, rs.DepthBiasClamp = 0.01f;  // what stands nearer to the sun than the map reaches still throws its shadow
            ok = ok && SUCCEEDED(d->CreateRasterizerState(&rs, &r.sunRaster));
            D3D11_DEPTH_STENCIL_DESC ds{};  // the stencil: 1 where what stands on the land is on top
            ds.DepthEnable = TRUE, ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL, ds.DepthFunc = D3D11_COMPARISON_LESS, ds.StencilEnable = TRUE, ds.StencilReadMask = ds.StencilWriteMask = 0xFF;
            ds.FrontFace = ds.BackFace = { D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_REPLACE, D3D11_COMPARISON_ALWAYS };
            ok = ok && SUCCEEDED(d->CreateDepthStencilState(&ds, &r.depth));
            ds = {};
            ds.DepthFunc = D3D11_COMPARISON_ALWAYS, ds.StencilEnable = TRUE, ds.StencilReadMask = 0xFF;
            ds.FrontFace = ds.BackFace = { D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_EQUAL };
            ok = ok && SUCCEEDED(d->CreateDepthStencilState(&ds, &r.corners));
            D3D11_BLEND_DESC bd{};
            bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
            ok = ok && SUCCEEDED(d->CreateBlendState(&bd, &r.plain));
            bd.RenderTarget[0] = { TRUE, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_MAX, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_MAX, D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN };
            ok = ok && SUCCEEDED(d->CreateBlendState(&bd, &r.most));
            bd.RenderTarget[0] = { TRUE, D3D11_BLEND_DEST_COLOR, D3D11_BLEND_SRC_COLOR, D3D11_BLEND_OP_ADD, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL };
            ok = ok && SUCCEEDED(d->CreateBlendState(&bd, &r.times));
            bd.RenderTarget[0] = { TRUE, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL };
            ok = ok && SUCCEEDED(d->CreateBlendState(&bd, &r.over));
            bd.IndependentBlendEnable = TRUE;  // the depth beside the colour as it is
            bd.RenderTarget[0] = { TRUE, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL };
            bd.RenderTarget[1].BlendEnable = FALSE, bd.RenderTarget[1].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
            ok = ok && SUCCEEDED(d->CreateBlendState(&bd, &r.onSea));
            D3D11_SAMPLER_DESC sm{};
            sm.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT, sm.AddressU = sm.AddressV = sm.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;  // off the map: lit
            std::ranges::fill(sm.BorderColor, 1.0f);
            sm.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL, sm.MaxLOD = D3D11_FLOAT32_MAX;
            ok = ok && SUCCEEDED(d->CreateSamplerState(&sm, &r.compare));
            sm.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR, sm.ComparisonFunc = D3D11_COMPARISON_NEVER, sm.AddressU = sm.AddressV = sm.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
            ok = ok && SUCCEEDED(d->CreateSamplerState(&sm, &r.wrap));
            {
                std::vector<std::uint16_t> chance(256 * 256);
                std::uint32_t              x = 2463534242u;
                for (auto& one : chance) x ^= x << 13, x ^= x >> 17, x ^= x << 5, one = static_cast<std::uint16_t>(x >> 8);
                const D3D11_TEXTURE2D_DESC   td{ 256, 256, 1, 1, DXGI_FORMAT_R16_UNORM, { 1, 0 }, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
                const D3D11_SUBRESOURCE_DATA numbers{ chance.data(), 512, 0 };
                ComPtr<ID3D11Texture2D>      texture;
                ok = ok && SUCCEEDED(d->CreateTexture2D(&td, &numbers, &texture)) && SUCCEEDED(d->CreateShaderResourceView(texture.Get(), nullptr, &r.grain));
            }
            sm.AddressU = sm.AddressV = sm.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            ok = ok && SUCCEEDED(d->CreateSamplerState(&sm, &r.edge));
            {
                std::vector<D3D11_SUBRESOURCE_DATA> each;
                for (std::size_t i = 0; i < noise.size(); ++i) each.push_back({ noise[i].data(), static_cast<UINT>(kNoise >> i) * 4, 0 });
                const D3D11_TEXTURE2D_DESC t{ kNoise, kNoise, static_cast<UINT>(each.size()), 1, DXGI_FORMAT_R16G16_UNORM, { 1, 0 }, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
                ComPtr<ID3D11Texture2D>    texture;
                ok = ok && SUCCEEDED(d->CreateTexture2D(&t, each.data(), &texture)) && SUCCEEDED(d->CreateShaderResourceView(texture.Get(), nullptr, &r.noise));
                noise = {};
            }
            r.ready = ok;
            logger::info("render: {}", ok ? "ready" : "FAILED");
            return ok;
        }

        bool SunRoom(ID3D11Device* d, SunMap& a_map)
        {
            if (a_map.srv) return true;
            ComPtr<ID3D11Texture2D>               t;
            const D3D11_TEXTURE2D_DESC            td{ kSunSize, kSunSize, 1, 1, DXGI_FORMAT_R16_TYPELESS, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0, 0 };
            const D3D11_DEPTH_STENCIL_VIEW_DESC   dv{ DXGI_FORMAT_D16_UNORM, D3D11_DSV_DIMENSION_TEXTURE2D, 0, {} };
            D3D11_SHADER_RESOURCE_VIEW_DESC       sv{};
            sv.Format = DXGI_FORMAT_R16_UNORM, sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, sv.Texture2D.MipLevels = 1;
            a_map.held = a_map.begun = {};
            return SUCCEEDED(d->CreateTexture2D(&td, nullptr, &t)) && SUCCEEDED(d->CreateDepthStencilView(t.Get(), &dv, &a_map.dsv)) && SUCCEEDED(d->CreateShaderResourceView(t.Get(), &sv, &a_map.srv));
        }

        bool Same(const Sun& a, const Sun& b) { return a.world && a.world == b.world && a.trees == b.trees && a.plants == b.plants && a.half == b.half && a.u == b.u && a.v == b.v && std::equal(std::begin(a.dir), std::end(a.dir), std::begin(b.dir)) && a.z[3] == b.z[3]; }

        bool Targets(ID3D11Device* d, int w, int h, UINT a_samples)
        {
            if (target.rtv && target.width == w && target.height == h && target.samples == a_samples) return true;
            target = {};
            for (auto& s : sheets) s = {};
            const bool                      ms = a_samples > 1;
            ComPtr<ID3D11Texture2D>         thin, depth, road;
            D3D11_TEXTURE2D_DESC            t{ static_cast<UINT>(w), static_cast<UINT>(h), 1, 1, DXGI_FORMAT_R32G32_UINT, { a_samples, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0 };
            bool                            ok = SUCCEEDED(d->CreateTexture2D(&t, nullptr, &thin)) && SUCCEEDED(d->CreateRenderTargetView(thin.Get(), nullptr, &target.rtv)) && SUCCEEDED(d->CreateShaderResourceView(thin.Get(), nullptr, &target.srv));
            D3D11_DEPTH_STENCIL_VIEW_DESC   dv{};
            D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
            t.Format = DXGI_FORMAT_R32_TYPELESS, t.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
            dv.Format = DXGI_FORMAT_D32_FLOAT, dv.ViewDimension = ms ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D;
            sv.Format = DXGI_FORMAT_R32_FLOAT, sv.ViewDimension = ms ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D, sv.Texture2D.MipLevels = ms ? 0 : 1;
            ok = ok && SUCCEEDED(d->CreateTexture2D(&t, nullptr, &depth)) && SUCCEEDED(d->CreateDepthStencilView(depth.Get(), &dv, &target.dsv)) && SUCCEEDED(d->CreateShaderResourceView(depth.Get(), &sv, &target.depthSrv));
            t.Format = DXGI_FORMAT_R32G32_FLOAT, t.SampleDesc.Count = 1, t.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            ok = ok && SUCCEEDED(d->CreateTexture2D(&t, nullptr, &road)) && SUCCEEDED(d->CreateRenderTargetView(road.Get(), nullptr, &target.roadRtv)) && SUCCEEDED(d->CreateShaderResourceView(road.Get(), nullptr, &target.roadSrv));
            for (auto& s : sheets) {
                t.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                ok = ok && SUCCEEDED(d->CreateTexture2D(&t, nullptr, &s.color)) && SUCCEEDED(d->CreateRenderTargetView(s.color.Get(), nullptr, &s.colorRtv)) && SUCCEEDED(d->CreateShaderResourceView(s.color.Get(), nullptr, &s.srv));
                t.Format = DXGI_FORMAT_R32_FLOAT;
                ok = ok && SUCCEEDED(d->CreateTexture2D(&t, nullptr, &s.depth)) && SUCCEEDED(d->CreateRenderTargetView(s.depth.Get(), nullptr, &s.depthRtv)) && SUCCEEDED(d->CreateShaderResourceView(s.depth.Get(), nullptr, &s.depthSrv));
            }
            if (!ok) {
                target = {};
                for (auto& s : sheets) s = {};
                return false;
            }
            target.width = w, target.height = h, target.samples = a_samples;
            return true;
        }

        // the pipeline as the game left it, put back afterwards
        struct Backup
        {
            ID3D11DeviceContext*              c;
            ComPtr<ID3D11InputLayout>         layout;
            D3D11_PRIMITIVE_TOPOLOGY          topology{};
            ComPtr<ID3D11Buffer>              vb[2], ib, vsCb[4], psCb[4];
            UINT                              stride[2]{}, offset[2]{}, ibOffset = 0;
            DXGI_FORMAT                       ibFormat{};
            ComPtr<ID3D11VertexShader>        vs;
            ComPtr<ID3D11PixelShader>         ps;
            ComPtr<ID3D11GeometryShader>      gs;
            ComPtr<ID3D11HullShader>          hs;
            ComPtr<ID3D11DomainShader>        ds;
            ComPtr<ID3D11ShaderResourceView>  psSrv[13], vsSrv[3], vsLow[3], vsRim;
            ComPtr<ID3D11SamplerState>        sampler[2], vsSampler[2];
            ComPtr<ID3D11RasterizerState>     raster;
            D3D11_VIEWPORT                    views[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
            UINT                              viewCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
            D3D11_RECT                        scissors[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
            UINT                              scissorCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
            ComPtr<ID3D11RenderTargetView>    rtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
            ComPtr<ID3D11DepthStencilView>    dsv;
            ComPtr<ID3D11BlendState>          blend;
            float                             factor[4]{};
            UINT                              mask = 0, ref = 0;
            ComPtr<ID3D11DepthStencilState>   depth;

            explicit Backup(ID3D11DeviceContext* a_c) : c(a_c)
            {
                c->IAGetInputLayout(&layout), c->IAGetPrimitiveTopology(&topology);
                c->IAGetVertexBuffers(0, 2, vb[0].GetAddressOf(), stride, offset), c->IAGetIndexBuffer(&ib, &ibFormat, &ibOffset);
                c->VSGetShader(&vs, nullptr, nullptr), c->PSGetShader(&ps, nullptr, nullptr), c->GSGetShader(&gs, nullptr, nullptr), c->HSGetShader(&hs, nullptr, nullptr), c->DSGetShader(&ds, nullptr, nullptr);
                c->VSGetConstantBuffers(0, 4, vsCb[0].GetAddressOf()), c->PSGetConstantBuffers(0, 4, psCb[0].GetAddressOf());
                c->PSGetShaderResources(0, 13, psSrv[0].GetAddressOf()), c->VSGetShaderResources(6, 3, vsSrv[0].GetAddressOf()), c->VSGetShaderResources(1, 3, vsLow[0].GetAddressOf()), c->VSGetShaderResources(10, 1, &vsRim), c->VSGetSamplers(0, 2, vsSampler[0].GetAddressOf()), c->PSGetSamplers(0, 2, sampler[0].GetAddressOf());
                c->RSGetState(&raster), c->RSGetViewports(&viewCount, views), c->RSGetScissorRects(&scissorCount, scissors);
                c->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtv[0].GetAddressOf(), &dsv), c->OMGetBlendState(&blend, factor, &mask), c->OMGetDepthStencilState(&depth, &ref);
                c->HSSetShader(nullptr, nullptr, 0), c->DSSetShader(nullptr, nullptr, 0), c->GSSetShader(nullptr, nullptr, 0);
            }
            ~Backup()
            {
                ID3D11ShaderResourceView* none[13]{};
                c->PSSetShaderResources(0, 13, none);
                c->IASetInputLayout(layout.Get()), c->IASetPrimitiveTopology(topology);
                c->IASetVertexBuffers(0, 2, vb[0].GetAddressOf(), stride, offset), c->IASetIndexBuffer(ib.Get(), ibFormat, ibOffset);
                c->VSSetShader(vs.Get(), nullptr, 0), c->PSSetShader(ps.Get(), nullptr, 0), c->GSSetShader(gs.Get(), nullptr, 0), c->HSSetShader(hs.Get(), nullptr, 0), c->DSSetShader(ds.Get(), nullptr, 0);
                c->VSSetConstantBuffers(0, 4, vsCb[0].GetAddressOf()), c->PSSetConstantBuffers(0, 4, psCb[0].GetAddressOf());
                c->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtv[0].GetAddressOf(), dsv.Get());
                c->PSSetShaderResources(0, 13, psSrv[0].GetAddressOf()), c->VSSetShaderResources(6, 3, vsSrv[0].GetAddressOf()), c->VSSetShaderResources(1, 3, vsLow[0].GetAddressOf()), c->VSSetShaderResources(10, 1, vsRim.GetAddressOf()), c->VSSetSamplers(0, 2, vsSampler[0].GetAddressOf()), c->PSSetSamplers(0, 2, sampler[0].GetAddressOf());
                c->RSSetState(raster.Get()), c->RSSetViewports(viewCount, views), c->RSSetScissorRects(scissorCount, scissors);
                c->OMSetBlendState(blend.Get(), factor, mask), c->OMSetDepthStencilState(depth.Get(), ref);
            }
        };

        void Put(ID3D11DeviceContext* c, ID3D11Buffer* b, const void* a_from, std::size_t a_size)
        {
            D3D11_MAPPED_SUBRESOURCE m{};
            if (SUCCEEDED(c->Map(b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
                std::memcpy(m.pData, a_from, a_size);
                c->Unmap(b, 0);
            }
        }

        bool Room(ID3D11Device* d, Vessel& v, std::size_t a_count)
        {
            if (a_count <= v.room) return true;
            v = {};
            const auto              n = static_cast<UINT>(a_count * 5 / 4 + 4096);
            const D3D11_BUFFER_DESC b{ n * static_cast<UINT>(sizeof(Instance)), D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
            if (FAILED(d->CreateBuffer(&b, nullptr, &v.buffer))) return false;
            v.room = n;
            return true;
        }

        void Fill(ID3D11DeviceContext* c, const Loaded& a_land)
        {
            const auto& o = *on.order;
            const auto& l = o.look;
            const auto& s = on.list->sun;
            const float px = o.view.Scale();
            Constants   k{};
            std::memcpy(k.row0, o.rows, sizeof(o.rows));
            k.size[0] = o.view.width, k.size[1] = o.view.height, k.size[2] = l.materials ? 1.0f : 0.0f, k.size[3] = l.shadows;
            k.road[0] = std::max(l.roads - 1.0f, 0.0f) * 150.0f, k.road[1] = std::max(2.5f / px - 30.0f, 0.0f), k.road[3] = l.roads > 0.0f && std::ranges::any_of(o.world->lands, [](const auto& w) { return w->roadCorners > 0; }) ? 1.0f : 0.0f;  // (over a pixel far out the ground rises more than close by)
            k.snowMap[0] = static_cast<float>(a_land.x) * kCell, k.snowMap[1] = static_cast<float>(a_land.y) * kCell, k.snowMap[2] = 1.0f / World::kStep, k.snowMap[3] = static_cast<float>(kRim) / kCell;
            std::copy_n(s.x, 4, k.sunX), std::copy_n(s.y, 4, k.sunY), std::copy_n(s.z, 4, k.sunZ);
            std::copy_n(l.sun, 3, k.sunDir), k.sunDir[3] = l.night, k.around[0] = l.sea ? 1.0f : 0.0f, k.around[1] = l.colours, k.around[2] = l.moods ? 1.0f : 0.0f;
            std::copy_n(l.tint, 4, k.tint);
            const Axes a(o.view);
            for (int i = 0; i < 3; ++i) k.stepX[i] = a.right[i] / px, k.stepY[i] = -a.up[i] / px, k.stepZ[i] = a.into[i] / o.depth;
            k.stepX[3] = 1.0f / px;
            if (o.world->lands.size() == 1 && l.moods) std::copy_n(a_land.air, 4, k.air);
            k.sunLook[0] = l.shadows, k.sunLook[1] = 2.0f * s.half / static_cast<float>(kSunSize), k.sunLook[2] = 1.0f / static_cast<float>(kSunSize), k.sunLook[3] = l.smooth ? 1.0f : 0.0f;
            Put(c, r.cb.Get(), &k, sizeof(k));
        }

        // what is drawn next is this land's
        void Of(ID3D11DeviceContext* c, const Loaded& a_land)
        {
            Fill(c, a_land);
            c->VSSetShaderResources(10, 1, a_land.rim.GetAddressOf());
            c->PSSetShaderResources(9, 1, a_land.snow.GetAddressOf()), c->PSSetShaderResources(10, 1, a_land.rim.GetAddressOf()), c->PSSetShaderResources(11, 1, a_land.hues.GetAddressOf()), c->PSSetShaderResources(12, 1, a_land.mood.GetAddressOf());
        }

        // the instances onto the GPU
        bool Pour(ID3D11Device* d, ID3D11DeviceContext* c, const List& a_list, Vessel& a_in)
        {
            if (a_list.data.empty()) return true;
            D3D11_MAPPED_SUBRESOURCE m{};
            if (!Room(d, a_in, a_list.data.size()) || FAILED(c->Map(a_in.buffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
            std::memcpy(m.pData, a_list.data.data(), a_list.data.size() * sizeof(Instance));
            c->Unmap(a_in.buffer.Get(), 0);
            return true;
        }

        // the same a part at a time, a megabyte a frame; true: all of it is there
        bool PourOn(ID3D11Device* d, ID3D11DeviceContext* c, const List& a_list, Vessel& a_in, std::size_t& a_done, bool a_all)
        {
            if (a_done >= a_list.data.size()) return true;
            if (a_done == 0 && !Room(d, a_in, a_list.data.size())) return false;
            const auto               n = std::min(a_list.data.size() - a_done, a_all ? a_list.data.size() : std::size_t{ 16384 });
            D3D11_MAPPED_SUBRESOURCE m{};
            if (FAILED(c->Map(a_in.buffer.Get(), 0, a_done ? D3D11_MAP_WRITE_NO_OVERWRITE : D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
            std::memcpy(static_cast<Instance*>(m.pData) + a_done, a_list.data.data() + a_done, n * sizeof(Instance));
            c->Unmap(a_in.buffer.Get(), 0);
            return (a_done += n) >= a_list.data.size();
        }

        // from a call on, until so many triangles are drawn; the next one
        std::size_t Calls(ID3D11DeviceContext* c, const List& a_list, Vessel& a_in, bool a_sun, std::size_t a_from = 0, std::size_t a_most = ~std::size_t{})
        {
            if (a_from >= a_list.calls.size()) return a_from;
            constexpr UINT          kStride[2]{ 8, sizeof(Instance) }, kOffset[2]{};
            c->IASetInputLayout(r.layout.Get());
            std::uint32_t kind = ~0u, land = ~0u;
            const Shapes* of = nullptr;
            int           wide = -1;
            std::size_t   next = a_from;
            for (std::size_t drawn = 0; next < a_list.calls.size() && drawn < a_most; ++next) {
                const auto& call = a_list.calls[next];
                drawn += static_cast<std::size_t>(call.corners) / 3 * call.count + 1500;  // (a call costs something too)
                if (call.land != land) {
                    land = call.land;
                    if (!a_sun) Of(c, *on.order->world->lands[land]), kind = ~0u;
                }
                if (call.of != of || call.wide != (wide > 0)) wide = -1;
                if (call.of != of) {
                    of = call.of;
                    ID3D11Buffer* const vb[2]{ of->verts.Get(), a_in.buffer.Get() };
                    c->IASetVertexBuffers(0, 2, vb, kStride, kOffset);
                }
                if (wide < 0) wide = call.wide, c->IASetIndexBuffer(of->corners[wide].Get(), wide ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT, 0);
                if (!a_sun && call.kind != kind) {
                    kind = call.kind;
                    const float v[4]{ static_cast<float>(kind), static_cast<float>(land) };
                    Put(c, r.kindCb.Get(), v, sizeof(v));
                    c->OMSetDepthStencilState(r.depth.Get(), 0);
                }
                c->DrawIndexedInstanced(call.corners, call.count, call.first, call.base, call.from);
            }
            return next;
        }

        void Land(ID3D11Device* d, ID3D11DeviceContext* c, const Loaded& w, std::size_t a_which, const std::vector<std::int32_t>& list)
        {
            if (list.empty()) return;
            if (list.size() / 2 > r.cellRoom) {
                r.cells.Reset(), r.cellsSrv.Reset();
                r.cellRoom = static_cast<UINT>(w.present.size());
                const D3D11_BUFFER_DESC         b{ r.cellRoom * 8, D3D11_USAGE_DYNAMIC, D3D11_BIND_SHADER_RESOURCE, D3D11_CPU_ACCESS_WRITE, 0, 0 };
                D3D11_SHADER_RESOURCE_VIEW_DESC s{};
                s.Format = DXGI_FORMAT_R32G32_SINT, s.ViewDimension = D3D11_SRV_DIMENSION_BUFFER, s.Buffer.NumElements = r.cellRoom;
                if (FAILED(d->CreateBuffer(&b, nullptr, &r.cells)) || FAILED(d->CreateShaderResourceView(r.cells.Get(), &s, &r.cellsSrv))) { r.cellRoom = 0; return; }
            }
            Of(c, w);
            const float what[4]{ 1.0f, static_cast<float>(a_which) };
            Put(c, r.kindCb.Get(), what, sizeof(what));
            Put(c, r.cells.Get(), list.data(), list.size() * 4);
            // about a point a pixel, and triangles of a few: it is the points that are lit
            const float scale = on.order->view.Scale();
            int         level = 0, stride = 0;
            while (level + 1 < World::kLevels && World::kStep * static_cast<float>(1 << level) * scale < 0.75f) ++level;
            const float step = World::kStep * static_cast<float>(1 << level);
            const int   points = World::kSide >> level;
            while (stride + 1 < kStrides && (2 << stride) <= points / 4 && step * scale * static_cast<float>(1 << stride) < 2.8f) ++stride;
            const float grid[8]{ static_cast<float>(w.x) * kCell, static_cast<float>(w.y) * kCell, w.low - 8.0f, w.unit, static_cast<float>(points), step, 0.0f, std::clamp((step * scale - 5.0f) / 9.0f, 0.0f, 1.0f) };
            Put(c, r.gridCb.Get(), grid, sizeof(grid));
            ID3D11ShaderResourceView* const srv[3]{ w.land[level][0].Get(), w.land[level][1].Get(), r.cellsSrv.Get() };
            c->IASetInputLayout(nullptr);
            c->IASetIndexBuffer(r.gridIb.Get(), DXGI_FORMAT_R32_UINT, 0);
            c->VSSetShader(r.vsLand.Get(), nullptr, 0), c->PSSetShader(r.psLand.Get(), nullptr, 0);
            c->VSSetConstantBuffers(3, 1, r.gridCb.GetAddressOf()), c->PSSetConstantBuffers(3, 1, r.gridCb.GetAddressOf());
            c->VSSetShaderResources(6, 3, srv), c->PSSetShaderResources(6, 2, srv);
            c->OMSetDepthStencilState(r.depth.Get(), 0);
            c->DrawIndexedInstanced(r.count[level][stride], static_cast<UINT>(list.size() / 2), r.first[level][stride], 0, 0);
        }

        // a row of the projection, as the shaders and the choosing have it
        void Project(Order& a_o)
        {
            const auto& v = a_o.view;
            const Axes  a(v);
            const float s[3]{ v.height / (v.width * v.range), 1.0f / v.range, 1.0f / (2.0f * std::max(4.0f * v.range, 100000.0f)) };
            const float* const rows[3]{ a.right, a.up, a.into };
            for (int i = 0; i < 3; ++i) {
                for (int j = 0; j < 3; ++j) a_o.rows[i][j] = rows[i][j] * s[i];
                a_o.rows[i][3] = -(rows[i][0] * v.x + rows[i][1] * v.y + rows[i][2] * v.z) * s[i] + (i == 2 ? 0.5f : 0.0f);
            }
            a_o.depth = s[2];
        }

        void Base(ID3D11DeviceContext* c, const D3D11_VIEWPORT& a_all)
        {
            // first the roads into their mask (a pixel: covered, the road's height - the upper of two), exact at any zoom
            const float none[4]{ 0.0f, -1.0e6f };
            c->ClearRenderTargetView(target.roadRtv.Get(), none);
            if (on.order->look.roads > 0.0f) {
                constexpr UINT kStride = 12, kOffset = 0;
                c->IASetInputLayout(r.roadLayout.Get());
                c->VSSetShader(r.vsRoad.Get(), nullptr, 0), c->PSSetShader(r.psRoad.Get(), nullptr, 0);
                c->OMSetRenderTargets(1, target.roadRtv.GetAddressOf(), nullptr);
                c->OMSetBlendState(r.most.Get(), nullptr, ~0u);
                // far out, where a road is hardly a pixel wide, wider: the same again a little to every side
                const float by = std::clamp((0.03f - on.order->view.Scale()) * 60.0f, 0.0f, 1.2f);
                for (int i = 0; i < (by > 0.1f ? 5 : 1); ++i) {
                    auto aside = a_all;
                    aside.TopLeftX += i == 1 ? by : i == 2 ? -by : 0.0f, aside.TopLeftY += i == 3 ? by : i == 4 ? -by : 0.0f;
                    c->RSSetViewports(1, &aside);
                    for (const auto& w : on.order->world->lands) {
                        if (!w->roadCorners) continue;
                        c->IASetVertexBuffers(0, 1, w->roads.GetAddressOf(), &kStride, &kOffset);
                        c->Draw(w->roadCorners, 0);
                    }
                }
                c->RSSetViewports(1, &a_all);
            }
            constexpr float kNothing[4]{};
            c->ClearRenderTargetView(target.rtv.Get(), kNothing);
            c->ClearDepthStencilView(target.dsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
        }

        // the states all of it is drawn with; a part of the picture, a little more than is wanted of it
        void Begin(ID3D11DeviceContext* c)
        {
            const D3D11_VIEWPORT all{ 0.0f, 0.0f, on.order->view.width, on.order->view.height, 0.0f, 1.0f };
            Fill(c, *on.order->world->lands.front());
            c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            c->VSSetConstantBuffers(0, 1, r.cb.GetAddressOf()), c->PSSetConstantBuffers(0, 1, r.cb.GetAddressOf()), c->PSSetConstantBuffers(1, 1, r.kindCb.GetAddressOf());
            c->OMSetBlendState(r.plain.Get(), nullptr, ~0u);
            c->RSSetViewports(1, &all), c->RSSetState(r.raster.Get()), c->RSSetScissorRects(1, &on.clip);
        }

        // the light's map: on from where it was left; true: all of it is there
        bool Shadows(ID3D11DeviceContext* c, SunMap& a_map, Vessel& a_in, std::size_t a_most = ~std::size_t{})
        {
            const auto& list = on.list->shadows;
            if (Same(a_map.held, on.list->sun)) return true;
            Begin(c);
            const D3D11_VIEWPORT      light{ 0.0f, 0.0f, static_cast<float>(kSunSize), static_cast<float>(kSunSize), 0.0f, 1.0f };
            ID3D11ShaderResourceView* none[13]{};
            c->PSSetShaderResources(0, 13, none);
            if (!Same(a_map.begun, on.list->sun)) c->ClearDepthStencilView(a_map.dsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0), a_map.begun = on.list->sun, a_map.held = {}, a_map.next = 0;
            c->RSSetViewports(1, &light), c->RSSetState(r.sunRaster.Get());
            c->OMSetRenderTargets(0, nullptr, a_map.dsv.Get()), c->OMSetDepthStencilState(r.depth.Get(), 0);
            c->VSSetShader(r.vsSun.Get(), nullptr, 0), c->PSSetShader(nullptr, nullptr, 0);
            const auto from = std::exchange(a_map.next, Calls(c, list, a_in, true, a_map.next, a_most));
            for (auto i = from; i < a_map.next; ++i) stats.triangles += static_cast<std::size_t>(list.calls[i].corners) / 3 * list.calls[i].count, ++stats.calls;
            if (a_map.next < list.calls.size()) return false;
            a_map.held = on.list->sun, a_map.begun = {};
            return true;
        }

        // where on the screen a land may be seen
        D3D11_RECT Seen(const Loaded& w, const View& v, const D3D11_RECT& a_in)
        {
            float      box[4]{ 1.0e9f, 1.0e9f, -1.0e9f, -1.0e9f };
            for (const int x : { w.x - 1, w.x + w.wide + 1 }) for (const int y : { w.y - 1, w.y + w.high + 1 }) for (const float z : { std::min(w.lowest, -14000.0f) - 3000.0f, w.highest + w.far_ }) {
                float sx, sy;
                v.ToScreen(static_cast<float>(x) * kCell, static_cast<float>(y) * kCell, z, sx, sy);
                box[0] = std::min(box[0], sx), box[1] = std::min(box[1], sy), box[2] = std::max(box[2], sx), box[3] = std::max(box[3], sy);
            }
            const auto in = [](float a, LONG from, LONG to) { return static_cast<LONG>(std::clamp(a, static_cast<float>(from), static_cast<float>(to))); };
            return { in(box[0] - 2.0f, a_in.left, a_in.right), in(box[1] - 2.0f, a_in.top, a_in.bottom), in(box[2] + 3.0f, a_in.left, a_in.right), in(box[3] + 3.0f, a_in.top, a_in.bottom) };
        }

        // a_want of the picture into the sheet; on: the list, a little more of it than that
        void Paint(ID3D11Device* d, ID3D11DeviceContext* c, Job& j, SunMap& a_map, Sheet& a_to, const D3D11_RECT& a_clip, const D3D11_RECT& a_want)
        {
            on = { &j.order, &j.list, a_clip };
            const auto&          o = j.order;
            const auto&          lands = o.world->lands;
            const D3D11_VIEWPORT all{ 0.0f, 0.0f, o.view.width, o.view.height, 0.0f, 1.0f };
            stats.triangles += j.list.things.triangles, stats.calls += j.list.things.calls.size();
            if (o.look.shadows > 0.0f) Shadows(c, a_map, j.shadows);
            Begin(c);
            // what is where
            Base(c, all);
            c->OMSetRenderTargets(1, target.rtv.GetAddressOf(), target.dsv.Get()), c->OMSetBlendState(r.plain.Get(), nullptr, ~0u);
            c->VSSetShader(r.vs.Get(), nullptr, 0), c->PSSetShader(r.ps.Get(), nullptr, 0);
            Calls(c, j.list.things, j.things, false);
            for (std::size_t k = 0; k < lands.size(); ++k) Land(d, c, *lands[k], k, j.list.cells[k]);
            // its colours: the sea all the way out, then each land's
            ID3D11RenderTargetView* const   to[2]{ a_to.colorRtv.Get(), a_to.depthRtv.Get() };
            ID3D11ShaderResourceView* const from[3]{ target.roadSrv.Get(), target.srv.Get(), target.depthSrv.Get() };
            c->OMSetRenderTargets(2, to, nullptr), c->OMSetDepthStencilState(nullptr, 0);
            c->IASetInputLayout(nullptr), c->VSSetShader(r.vsAll.Get(), nullptr, 0), c->PSSetShader(r.psSea.Get(), nullptr, 0);
            c->RSSetScissorRects(1, &a_want);
            ID3D11SamplerState* const samplers[2]{ r.compare.Get(), r.wrap.Get() };
            c->PSSetShaderResources(0, 3, from), c->PSSetShaderResources(3, 1, r.grain.GetAddressOf()), c->PSSetShaderResources(5, 1, a_map.srv.GetAddressOf()), c->PSSetSamplers(0, 2, samplers);
            Fill(c, *lands.front());
            c->Draw(3, 0);
            c->OMSetBlendState(r.onSea.Get(), nullptr, ~0u);
            c->PSSetShader(r.psColour[target.samples >= 4 ? 2 : target.samples == 2 ? 1 : 0].Get(), nullptr, 0), c->PSSetConstantBuffers(2, 1, r.shadeCb.GetAddressOf());
            std::vector<std::uint8_t> there(lands.size());
            for (const auto& call : j.list.things.calls) there[call.land] = 1;
            for (std::size_t k = 0; k < lands.size(); ++k) {
                if (!there[k] && j.list.cells[k].empty()) continue;
                const auto seen = Seen(*lands[k], o.view, a_want);
                if (seen.right <= seen.left || seen.bottom <= seen.top) continue;
                const float px = o.view.Scale(), ring = std::clamp(16.0f * px, 1.2f, 4.0f), v[4]{ ring, ring / px, o.depth, static_cast<float>(k) };
                Put(c, r.shadeCb.Get(), v, sizeof(v));
                Of(c, *lands[k]);
                c->RSSetScissorRects(1, &seen);
                c->Draw(3, 0);
            }
            ID3D11ShaderResourceView* none[6]{};
            c->PSSetShaderResources(0, 6, none), c->OMSetRenderTargets(0, nullptr, nullptr);
        }

        D3D11_RECT Whole(const View& v) { return { 0, 0, static_cast<LONG>(v.width), static_cast<LONG>(v.height) }; }

        void Name(Sheet& a_to, const Order& a_o, const Sun& a_sun)  // what it shows now
        {
            a_to.world = a_o.world->id, a_to.view = a_o.view, a_to.look = a_o.look, a_to.sun = a_sun;
            if (on.list == &job.list) a_to.scale = job.list.order.view.Scale();
            front = &a_to == &sheets[1];
        }

        bool Ready(ID3D11Device* d, ID3D11DeviceContext* c, Job& j)
        {
            if (j.fresh && (!Pour(d, c, j.list.things, j.things) || !Pour(d, c, j.list.shadows, j.shadows))) return false;
            j.fresh = false;
            return true;
        }

        // of the maps there are, the finest that covers a view
        SunMap* Best(const Scene& w, const View& v, const Look& l)
        {
            const float top = Largest(w);
            SunMap*     best = nullptr;
            for (auto& m : suns) {
                if (!m.srv || !Like(m.held, w, l) || (best && best->held.half <= m.held.half)) continue;
                float       at[3];
                const float need = Needed(v, job.list.low, job.list.high, at);
                if (m.held.half >= top || Aside(m.held, at) + need <= m.held.half) best = &m;
            }
            return best;
        }

        // The maps that will be wanted, made one after another and each a part at a time. a_must: this view's, now
        void Lights(ID3D11Device* d, ID3D11DeviceContext* c, const std::shared_ptr<Scene>& w, const View& a_now, const View& a_goal, const Look& a_look, std::size_t a_most, bool a_must, bool a_moves = false)
        {
            struct Want { float half, at[3], room; };  // room: how far aside the middle may be
            std::vector<Want> wants;
            const float       top = Largest(*w), low = job.list.low, high = job.list.high;
            const auto        want = [&](const View& v, float a_times) {
                Want        n{};
                const float need = Needed(v, low, high, n.at);
                n.half = kLeastHalf;
                while (n.half < need * 1.15f) n.half *= 2.0f;
                n.half *= a_times;
                if (n.half < kLeastHalf || n.half >= top || wants.size() >= 4 || std::ranges::any_of(wants, [&](const Want& o) { return o.half == n.half; })) return;
                n.room = std::max(n.half - need * 1.05f, n.half * 0.12f);
                if (a_times < 1.0f) n.room = n.half * 0.4f;
                wants.push_back(n);
            };
            if (!a_must && std::abs(a_goal.range / a_now.range - 1.0f) > 0.15f) want(a_goal, 1.0f);
            want(a_now, 1.0f);
            const auto& b = w->box;
            if (wants.size() < 4) wants.push_back({ top, { (b[0] + b[2]) * 0.5f, (b[1] + b[3]) * 0.5f, (low + high) * 0.5f }, 1.0e9f });
            if (!a_moves) want(a_now, 2.0f), want(a_now, 0.5f);  // (these once it rests)
            const auto rank = [&](const Sun& s) {
                if (!Like(s, *w, a_look)) return Same(s, Shown().sun) ? 100 : 101;
                for (int i = 0; i < static_cast<int>(wants.size()); ++i) if (s.half == wants[static_cast<std::size_t>(i)].half && Aside(s, wants[static_cast<std::size_t>(i)].at) <= wants[static_cast<std::size_t>(i)].room) return i;
                return 50;
            };
            for (int turns = 0; turns < (a_must ? 6 : 1); ++turns) {
                if (a_must && Best(*w, a_now, a_look)) return;
                if (castWaiting) {
                    std::unique_lock guard(castLock);
                    if (a_must) {
                        const auto start = Clock::now();
                        castDone.wait_for(guard, std::chrono::milliseconds(1000), [] { return castChosen.has_value(); });
                        stats.waitMs += static_cast<float>(MsSince(start));
                    }
                    if (castChosen) {
                        stats.chooseSunMs = castChosen->ms;
                        cast.order.world = castChosen->world, cast.list.sun = castChosen->sun, cast.list.shadows = std::move(castChosen->list);
                        casting = true, castWaiting = false, castPoured = 0;
                        castChosen.reset();
                    }
                }
                if (casting && !Like(cast.list.sun, *w, a_look)) casting = false;  // another light, or world, by now
                if (casting && PourOn(d, c, cast.list.shadows, cast.shadows, castPoured, a_must)) {
                    const Backup backup(c);
                    cast.order.view = a_now, cast.order.look = a_look;
                    Project(cast.order);
                    on = { &cast.order, &cast.list, Whole(a_now) };
                    if (Shadows(c, spare, cast.shadows, a_must ? ~std::size_t{} : a_most)) {
                        SunMap* to = &suns[0];
                        for (auto& m : suns) if (m.srv && rank(m.held) > rank(to->held)) to = &m;
                        std::swap(*to, spare);
                        spare.held = spare.begun = {}, casting = false;
                    }
                }
                if (!casting) cast.order.world.reset();
                if (casting || castWaiting) continue;
                const auto room = std::min(static_cast<std::ptrdiff_t>(wants.size()), std::ranges::count_if(suns, [](const SunMap& m) { return m.srv != nullptr; }));
                for (int i = 0; i < static_cast<int>(room); ++i) {
                    if (std::ranges::any_of(suns, [&](const SunMap& m) { return rank(m.held) == i; })) continue;
                    Cast  o;
                    auto& s = o.sun;
                    o.world = w;
                    s.world = w->id, s.trees = a_look.trees, s.plants = a_look.plants, s.half = s.reach = wants[static_cast<std::size_t>(i)].half, s.low = low, s.high = high;
                    std::copy_n(a_look.sun, 3, s.dir);
                    Place(s, wants[static_cast<std::size_t>(i)].at);
                    {
                        std::scoped_lock guard(castLock);
                        castChosen.reset(), castAsked = std::move(o);
                    }
                    castWaiting = true;
                    castWake.notify_one();
                    break;
                }
            }
        }

        // all of it
        bool Draw(ID3D11Device* d, ID3D11DeviceContext* c, SunMap& a_map)
        {
            auto& j = job;
            if (!Ready(d, c, j)) return false;
            const Backup backup(c);
            auto&        to = sheets[1 - front];
            const auto   all = Whole(j.order.view);
            j.list.sun = a_map.held;
            Paint(d, c, j, a_map, to, all, all);
            Name(to, j.order, j.list.sun);
            return true;
        }

        // px the picture has gone when the view goes from one to the other; false: not by whole ones, or not the same picture
        bool Gone(const View& a_from, const View& a_to, int& a_x, int& a_y)
        {
            if (!SameWay(a_from, a_to) || !Close(a_from, a_to) || a_from.width != a_to.width || a_from.height != a_to.height) return false;
            const Axes   a(a_to);
            const double s = a_to.Scale(), dx = static_cast<double>(a_to.x) - a_from.x, dy = static_cast<double>(a_to.y) - a_from.y, dz = static_cast<double>(a_to.z) - a_from.z;
            const double x = -(a.right[0] * dx + a.right[1] * dy) * s, y = (a.up[0] * dx + a.up[1] * dy + a.up[2] * dz) * s;
            if (std::abs(x) > 1.0e6 || std::abs(y) > 1.0e6 || std::abs(x - std::round(x)) > 0.03 || std::abs(y - std::round(y)) > 0.03) return false;
            a_x = static_cast<int>(std::lround(x)), a_y = static_cast<int>(std::lround(y));
            return true;
        }

        // a part of the picture that has come into sight, as fine as the rest of it
        bool Strip(ID3D11Device* d, ID3D11DeviceContext* c, const Order& a_o, Sun a_sun, Sheet& a_to, const D3D11_RECT& a_want)
        {
            constexpr LONG kMore = 8;  // px: a pixel's shade looks at those round it
            auto&          j = strip;
            const auto&    v = a_o.view;
            const auto     whole = Whole(v);
            const D3D11_RECT clip{ std::max(a_want.left - kMore, 0L), std::max(a_want.top - kMore, 0L), std::min(a_want.right + kMore, whole.right), std::min(a_want.bottom + kMore, whole.bottom) };
            const Edges    e{ static_cast<float>(clip.left) / v.width * 2.0f - 1.0f, 1.0f - static_cast<float>(clip.bottom) / v.height * 2.0f, static_cast<float>(clip.right) / v.width * 2.0f - 1.0f, 1.0f - static_cast<float>(clip.top) / v.height * 2.0f };
            const unsigned grows = (a_o.look.trees ? 8u : 0u) | (a_o.look.plants ? 48u : 0u);
            const auto&    lands = a_o.world->lands;
            j.order = a_o;
            j.list.things.data.clear(), j.list.things.calls.clear(), j.list.shadows.data.clear(), j.list.shadows.calls.clear(), j.list.cells.clear();
            j.list.things.triangles = j.list.shadows.triangles = 0;
            for (std::uint32_t k = 0; k < lands.size(); ++k) Pick(*lands[k], a_o.rows[0], a_o.rows[1], v.Scale() * a_o.fine, false, 3u | grows | (a_o.look.water ? 4u : 0u), k, j.list.things, e, nullptr, Under(*lands[k], a_o, e, lands[k]->far_, false));
            Fields(a_o, e, j.list);
            j.list.sun = a_sun;
            // a map there is, as fine as the picture's, that has all of this strip
            auto* map = &stripMap;
            if (a_o.look.shadows > 0.0f) for (auto& m : suns) {
                if (m.held.half != a_sun.half || !Like(m.held, *a_o.world, a_o.look)) continue;
                const Axes a(v);
                bool       in = true;
                for (const float x : { e.x0, e.x1 }) for (const float y : { e.y0, e.y1 }) for (const float z : { a_sun.low - 4000.0f, a_sun.high + 8000.0f }) {
                    const float across = x * v.width * 0.5f / v.Scale(), along = (y * v.height * 0.5f / v.Scale() - a.up[2] * (z - v.z)) / std::max(std::sin(v.tilt), 0.05f);
                    const float p[3]{ v.x + std::cos(v.yaw) * across + std::sin(v.yaw) * along, v.y - std::sin(v.yaw) * across + std::cos(v.yaw) * along, z };
                    const auto  far_ = [&](const float (&s)[4]) { return std::abs(s[0] * p[0] + s[1] * p[1] + s[2] * p[2] + s[3]); };
                    in = in && std::max(far_(m.held.x), far_(m.held.y)) < 0.99f;
                }
                if (in) map = &m, j.list.sun = m.held;
            }
            if (a_o.look.shadows > 0.0f && map == &stripMap) {
                // the light's square over it, its texels as they were
                const float mid = (a_sun.low + a_sun.high) * 0.5f, back = (mid - v.z) / std::max(std::sin(v.tilt), 0.2f) * std::cos(v.tilt);
                float       at[3]{ 0.0f, 0.0f, mid };
                v.ToGround(static_cast<float>(clip.left + clip.right) * 0.5f, static_cast<float>(clip.top + clip.bottom) * 0.5f, at[0], at[1]);
                at[0] -= std::sin(v.yaw) * back, at[1] -= std::cos(v.yaw) * back;
                Place(j.list.sun, at);
                const Sweep sweep{ &a_o, e, std::min(a_sun.low, -14000.0f) };
                for (std::uint32_t k = 0; k < lands.size(); ++k) Pick(*lands[k], j.list.sun.x, j.list.sun.y, static_cast<float>(kSunSize) / (2.0f * j.list.sun.half), true, 3u | grows, k, j.list.shadows, {}, &sweep, Under(*lands[k], a_o, e, lands[k]->far_, true));
            }
            if (!Pour(d, c, j.list.things, j.things) || !Pour(d, c, j.list.shadows, j.shadows)) return false;
            stripMap.held = stripMap.begun = {};
            Paint(d, c, j, *map, a_to, clip, a_want);
            return true;
        }

        // the picture there is, moved to where the view is now
        bool Move(ID3D11Device* d, ID3D11DeviceContext* c, const std::shared_ptr<Scene>& w, const View& a_now, int dx, int dy)
        {
            const Backup backup(c);
            auto&        from = sheets[front];
            auto&        to = sheets[1 - front];
            const LONG   wide = static_cast<LONG>(a_now.width), high = static_cast<LONG>(a_now.height);
            const D3D11_BOX box{ static_cast<UINT>(std::max(-dx, 0)), static_cast<UINT>(std::max(-dy, 0)), 0, static_cast<UINT>(std::min<LONG>(wide - dx, wide)), static_cast<UINT>(std::min<LONG>(high - dy, high)), 1 };
            ID3D11ShaderResourceView* none[13]{};
            c->PSSetShaderResources(0, 13, none), c->OMSetRenderTargets(0, nullptr, nullptr);
            c->CopySubresourceRegion(to.color.Get(), 0, static_cast<UINT>(std::max(dx, 0)), static_cast<UINT>(std::max(dy, 0)), 0, from.color.Get(), 0, &box);
            c->CopySubresourceRegion(to.depth.Get(), 0, static_cast<UINT>(std::max(dx, 0)), static_cast<UINT>(std::max(dy, 0)), 0, from.depth.Get(), 0, &box);
            Order o;
            o.world = w, o.view = a_now, o.look = from.look, o.fine = std::min(1080.0f / a_now.height, 1.0f);
            Project(o);
            // (with what was at the very rim before: its shade knew nothing of what lay beyond)
            constexpr LONG kRimmed = 5;
            const LONG     left = std::min<LONG>(dx + kRimmed, wide), right = std::max<LONG>(wide + dx - kRimmed, 0), x0 = dx > 0 ? left : 0, x1 = dx < 0 ? right : wide;
            if (dx && !Strip(d, c, o, from.sun, to, dx > 0 ? D3D11_RECT{ 0, 0, left, high } : D3D11_RECT{ right, 0, wide, high })) return false;
            if (dy && !Strip(d, c, o, from.sun, to, dy > 0 ? D3D11_RECT{ x0, 0, x1, std::min<LONG>(dy + kRimmed, high) } : D3D11_RECT{ x0, std::max<LONG>(high + dy - kRimmed, 0), x1, high })) return false;
            Name(to, o, from.sun);
            return true;
        }

        // the weather over the picture there is; the picture alone if it cannot be
        ID3D11ShaderResourceView* Skies(ID3D11Device* d, ID3D11DeviceContext* c, const Scene& w, const Weather& a_w)
        {
            auto& s = skies;
            const auto& shown = Shown();
            if (!w.low || !w.moods) return shown.srv.Get();
            if (!s.srv || s.width != target.width || s.height != target.height) {
                s.texture.Reset(), s.rtv.Reset(), s.srv.Reset();
                D3D11_TEXTURE2D_DESC t;
                shown.color->GetDesc(&t);
                s.width = target.width, s.height = target.height;
                if (FAILED(d->CreateTexture2D(&t, nullptr, &s.texture)) || FAILED(d->CreateRenderTargetView(s.texture.Get(), nullptr, &s.rtv)) || FAILED(d->CreateShaderResourceView(s.texture.Get(), nullptr, &s.srv))) s.srv.Reset();
            }
            if (!s.srv) return shown.srv.Get();
            const auto   at = Clock::now();
            const double dt = std::clamp(std::chrono::duration<double>(at - s.last).count(), 0.0, 0.1), wind = 0.5 + std::clamp(a_w.wind, 0.0f, 1.0f);
            s.last = at, s.time = std::fmod(s.time + dt, 3600.0);
            s.clouds = std::fmod(s.clouds + dt * wind * 0.0042, 100.0), s.mist = std::fmod(s.mist + dt * wind * 0.0030, 100.0);  // (100: every layer below is back where it began)
            s.rain = std::fmod(s.rain + dt * 4.2, 4096.0), s.snow = std::fmod(s.snow + dt * (0.8 + 0.3 * wind), 4096.0);
            Order o;
            o.view = shown.view;
            Project(o);
            const auto&  v = shown.view;
            const auto   part = [](double a) { return static_cast<float>(a - std::floor(a)); };
            SkyConstants k{};
            std::memcpy(k.rows, o.rows, sizeof(k.rows));
            k.size[0] = v.width, k.size[1] = v.height, k.size[2] = v.Scale(), k.size[3] = v.height / 1080.0f;
            k.box[0] = w.box[0], k.box[1] = w.box[1], k.box[2] = 1.0f / (w.box[2] - w.box[0]), k.box[3] = 1.0f / (w.box[3] - w.box[1]);
            k.here[0] = a_w.x, k.here[1] = a_w.y, k.here[2] = 120000.0f, k.here[3] = a_w.here ? 1.0f : 0.0f;
            k.now[0] = a_w.clouds, k.now[1] = a_w.mist, k.now[2] = a_w.rain, k.now[3] = a_w.snow;
            k.calm[0] = a_w.calmClouds, k.calm[1] = a_w.calmMist, k.calm[2] = a_w.much, k.calm[3] = shown.look.night;
            k.drift[0][0] = part(s.clouds), k.drift[0][1] = part(s.clouds * 0.35), k.drift[0][2] = part(s.clouds * 4.6), k.drift[0][3] = part(s.clouds * 1.9);
            k.drift[1][0] = part(s.mist), k.drift[1][1] = part(s.mist * -0.4), k.drift[1][2] = part(s.mist * 5.7), k.drift[1][3] = part(s.mist * 0.8);
            k.fall[0] = static_cast<float>(s.rain), k.fall[1] = static_cast<float>(s.snow), k.fall[2] = static_cast<float>(s.time), k.fall[3] = shown.look.moods ? 1.0f : 0.0f;
            std::copy_n(shown.look.sun, 3, k.sun), k.sun[3] = shown.look.sea ? 1.0f : 0.0f;
            k.eye[0] = v.x, k.eye[1] = v.y, k.eye[2] = v.z, k.eye[3] = v.range;
            const Backup         backup(c);
            const D3D11_VIEWPORT all{ 0.0f, 0.0f, v.width, v.height, 0.0f, 1.0f };
            const D3D11_RECT     clip = Whole(v);
            Put(c, r.skyCb.Get(), &k, sizeof(k));
            ID3D11ShaderResourceView* const srv[5]{ shown.srv.Get(), r.noise.Get(), w.low.Get(), w.moods.Get(), shown.depthSrv.Get() };
            ID3D11SamplerState* const       samplers[2]{ r.wrap.Get(), r.edge.Get() };
            c->OMSetRenderTargets(1, s.rtv.GetAddressOf(), nullptr), c->OMSetBlendState(r.plain.Get(), nullptr, ~0u), c->OMSetDepthStencilState(nullptr, 0);
            c->RSSetViewports(1, &all), c->RSSetState(r.raster.Get()), c->RSSetScissorRects(1, &clip);
            c->IASetInputLayout(nullptr), c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            c->VSSetShader(r.vsAll.Get(), nullptr, 0), c->PSSetShader(r.psSky.Get(), nullptr, 0);
            c->PSSetConstantBuffers(0, 1, r.skyCb.GetAddressOf());
            c->PSSetShaderResources(0, 5, srv), c->PSSetSamplers(0, 2, samplers);
            c->Draw(3, 0);
            if (a_w.here && (a_w.rain > 0.0f || a_w.snow > 0.0f)) {  // VSDrop: twice 5000 of the one, then of the other
                c->VSSetShader(r.vsDrop.Get(), nullptr, 0), c->PSSetShader(r.psDrop.Get(), nullptr, 0);
                c->VSSetConstantBuffers(0, 1, r.skyCb.GetAddressOf()), c->VSSetShaderResources(1, 3, srv + 1), c->VSSetSamplers(0, 2, samplers);
                c->OMSetBlendState(r.over.Get(), nullptr, ~0u);
                c->Draw(a_w.snow > 0.0f ? 120000 : 60000, 0);
            }
            return s.srv.Get();
        }

        // ---- what is on the screen: chosen for a little more than it, so that it does for the next frames too
        void Order_(Order o)
        {
            Project(o);
            waiting = true;
            {
                std::scoped_lock guard(chooseLock);
                chosen.reset();
                asked = std::move(o);
            }
            chooseWake.notify_one();
        }

        void Ask(const std::shared_ptr<Scene>& w, const View& a_now, const View& a_goal, float a_vx, float a_vy, const Look& a_look)
        {
            Order o;
            o.world = w, o.look = a_look, o.view = a_now, o.fine = std::min(1080.0f / a_now.height, 1.0f);
            // where the screen will be in a moment
            o.view.x += a_vx * 0.03f, o.view.y += a_vy * 0.03f;
            const float more = (1.12f + std::min(std::hypot(a_vx, a_vy) * a_now.Scale() / a_now.height * 0.06f, 0.3f)) * std::clamp(a_goal.range / a_now.range, 1.0f, 1.25f);
            o.view.range *= more, o.view.width *= more, o.view.height *= more;
            Order_(std::move(o));
        }

        // what has been chosen meanwhile taken over; a_wait: until it is there
        bool Take(bool a_wait)
        {
            if (!waiting) return false;
            const auto       start = Clock::now();
            std::unique_lock guard(chooseLock);
            if (a_wait) chooseDone.wait_for(guard, std::chrono::milliseconds(1000), [] { return chosen.has_value(); });
            if (a_wait) stats.waitMs += static_cast<float>(MsSince(start));
            if (!chosen) return false;
            stats.chooseMs = chosen->ms;
            auto next = std::move(*chosen);
            chosen.reset();
            waiting = false;
            job.list = std::move(next), job.fresh = true;
            return true;
        }

        // px the screen lies within what the list was chosen for; under 0: past it
        float Spare(const View& a_now)
        {
            const auto& o = job.list.order.view;
            const float leans = 15000.0f * std::abs(o.tilt - a_now.tilt) * a_now.Scale();  // tilted, what is high moves against what is low
            float       least = 1.0e9f;
            for (const float x : { 0.0f, a_now.width }) for (const float y : { 0.0f, a_now.height }) {
                float gx, gy, sx, sy;
                a_now.ToGround(x, y, gx, gy);
                o.ToScreen(gx, gy, a_now.z, sx, sy);
                least = std::min({ least, sx, sy, o.width - sx, o.height - sy });
            }
            return least - leans;
        }

        void Collect(ID3D11DeviceContext* c)
        {
            for (auto& q : queries) {
                D3D11_QUERY_DATA_TIMESTAMP_DISJOINT k{};
                UINT64                              from = 0, to = 0;
                if (!q.pending || c->GetData(q.clock.Get(), &k, sizeof(k), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK || c->GetData(q.from.Get(), &from, 8, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK || c->GetData(q.to.Get(), &to, 8, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
                q.pending = false;
                if (k.Disjoint || !k.Frequency || to < from) continue;
                const float ms = static_cast<float>(static_cast<double>(to - from) * 1000.0 / static_cast<double>(k.Frequency));
                stats.gpuMs = ms;
                if (q.kind && spent[2 - q.kind].size() < 200000) spent[2 - q.kind].push_back(ms);
                if (q.kind == 1) stats.stripMost = std::max(stats.stripMost, ms);
                if (q.kind == 2) stats.wholeMost = std::max(stats.wholeMost, ms);
            }
        }
    }

    void View::ToScreen(float a_x, float a_y, float a_z, float& a_sx, float& a_sy) const
    {
        const Axes  a(*this);
        const float d[3]{ a_x - x, a_y - y, a_z - z }, s = Scale();
        a_sx = width * 0.5f + (d[0] * a.right[0] + d[1] * a.right[1]) * s;
        a_sy = height * 0.5f - (d[0] * a.up[0] + d[1] * a.up[1] + d[2] * a.up[2]) * s;
    }

    void View::ToGround(float a_sx, float a_sy, float& a_x, float& a_y) const
    {
        const float s = Scale(), across = (a_sx - width * 0.5f) / s, along = (height * 0.5f - a_sy) / s / std::max(std::sin(tilt), 0.05f), sy = std::sin(yaw), cy = std::cos(yaw);
        a_x = x + cy * across + sy * along;
        a_y = y - sy * across + cy * along;
    }

    void Prepare()
    {
        static std::once_flag once;
        std::call_once(once, [] {
            std::thread(Compile).detach();
            std::thread(Chooser).detach();
            std::thread(Caster).detach();
        });
    }

    namespace
    {
    namespace
    {
        // the models brought so far, of all lands of a map: many mods stand the same trees and houses
        struct Pool
        {
            struct One { std::shared_ptr<Shapes> of; std::shared_ptr<const Solid> solid; World::Model model; bool wide; };
            struct Hash { std::size_t operator()(const std::pair<std::uint64_t, std::uint64_t>& a) const { return static_cast<std::size_t>(a.first); } };
            std::mutex                                                              lock;
            std::unordered_map<std::pair<std::uint64_t, std::uint64_t>, One, Hash> all;
        };

        struct Sum  // of bytes, two numbers of 64 bits
        {
            std::uint64_t a = 0x9E3779B97F4A7C15ull, b = 0xC2B2AE3D27D4EB4Full;
            void          Of(const void* a_what, std::size_t a_size)
            {
                const auto* p = static_cast<const std::uint8_t*>(a_what);
                for (std::size_t i = 0; i < a_size; i += 8) {
                    std::uint64_t v = 0;
                    std::memcpy(&v, p + i, std::min<std::size_t>(8, a_size - i));
                    a = std::rotl((a ^ v) * 0xFF51AFD7ED558CCDull, 29), b = std::rotl(b + v * 0x9FB21C651E98DF25ull, 37) * 0x165667B19E3779F9ull;
                }
                a ^= a_size;
            }
        };

        constexpr int kSolid = 1;  // the level of theirs markers stand on

        // only the models that stand here, each packed, those another land has already taken from it; their first corners and points in w.models anew
        bool Pack(ID3D11Device* d, const World::Data& from, Loaded& w, Pool& a_pool)
        {
            std::vector<std::uint8_t> stands(w.models.size());
            for (const auto m : from.which) stands[m] = 1;
            const auto                                own = std::make_shared<Shapes>();
            std::vector<std::array<std::uint16_t, 4>> verts, some;
            std::vector<std::uint16_t>                small_;
            std::vector<std::uint32_t>                big;
            w.fits.resize(w.models.size());
            for (std::size_t i = 0; i < w.models.size(); ++i) {
                auto& m = w.models[i];
                auto& fit = w.fits[i];
                fit.of = own;
                if (!stands[i]) continue;
                std::uint32_t top = 0;
                bool          any = false;
                for (int l = 0; l < World::kLods; ++l) for (std::uint32_t n = 0; n < m.count[l]; ++n) top = std::max(top, from.indices[m.first[l] + n]), any = true;
                const std::size_t points = any ? top + 1 : 0, start = static_cast<std::size_t>(m.base) * 3;
                if (start + points * 3 > from.verts.size()) return false;
                const float* p = from.verts.data() + start;
                float        high[3]{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
                for (float& v : fit.low) v = any ? FLT_MAX : 0.0f;
                for (std::size_t n = 0; n < points; ++n) for (int a = 0; a < 3; ++a) fit.low[a] = std::min(fit.low[a], p[n * 3 + a]), high[a] = std::max(high[a], p[n * 3 + a]);
                float step[3]{};
                for (int a = 0; a < 3 && any; ++a) {
                    step[a] = (high[a] - fit.low[a]) / 65535.0f;
                    if (step[a] > 0.25f) step[a] = std::exp2(std::ceil(std::log2(step[a])));  // (a sheet of water: the corners of its cells stay where they are)
                    fit.size[a] = step[a] * 65535.0f;
                }
                some.resize(points);
                for (std::size_t n = 0; n < points; ++n) {
                    for (std::size_t a = 0; a < 3; ++a) some[n][a] = step[a] > 0.0f ? static_cast<std::uint16_t>(std::clamp(std::lround((p[n * 3 + a] - fit.low[a]) / step[a]), 0l, 65535l)) : std::uint16_t{ 0 };
                    some[n][3] = 0;
                }
                fit.wide = points > 65535;
                Sum sum;
                sum.Of(some.data(), some.size() * 8), sum.Of(m.count, sizeof(m.count));
                for (int l = 0; l < World::kLods; ++l) sum.Of(from.indices.data() + m.first[l], m.count[l] * std::size_t{ 4 });
                const std::scoped_lock guard(a_pool.lock);
                const auto             kind = m.kind;
                if (const auto [it, first] = a_pool.all.try_emplace({ sum.a, sum.b }); !first) {
                    m = it->second.model, fit.of = it->second.of, fit.solid = it->second.solid, fit.wide = it->second.wide;
                    ++w.shared;
                } else {
                    const auto was = m;
                    m.base = static_cast<std::int32_t>(verts.size());
                    verts.insert(verts.end(), some.begin(), some.end());
                    for (int l = 0; l < World::kLods; ++l) {
                        if (l && was.first[l] == was.first[l - 1] && was.count[l] == was.count[l - 1]) { m.first[l] = m.first[l - 1]; continue; }
                        const auto b = from.indices.begin() + was.first[l], e = b + was.count[l];
                        m.first[l] = static_cast<std::uint32_t>(fit.wide ? big.size() : small_.size());
                        if (fit.wide) big.insert(big.end(), b, e);
                        else for (auto n = b; n != e; ++n) small_.push_back(static_cast<std::uint16_t>(*n));
                    }
                    if (kind <= World::kWater && !fit.wide && std::hypot(fit.size[0], fit.size[1], fit.size[2]) > 300.0f) {
                        const auto                 solid = std::make_shared<Solid>();
                        std::vector<std::uint16_t> to(points, 0xFFFF);
                        for (std::uint32_t n = 0; n < was.count[kSolid]; ++n) {
                            const auto from_ = from.indices[was.first[kSolid] + n];
                            if (to[from_] == 0xFFFF) to[from_] = static_cast<std::uint16_t>(solid->verts.size()), solid->verts.push_back({ some[from_][0], some[from_][1], some[from_][2] });
                            solid->corners.push_back(to[from_]);
                        }
                        solid->verts.shrink_to_fit(), solid->corners.shrink_to_fit();
                        w.bytes[3] += solid->verts.size() * 6 + solid->corners.size() * 2;
                        fit.solid = solid;
                    }
                    it->second = { own, fit.solid, m, fit.wide };
                }
                m.kind = kind;
            }
            const auto buffer = [&](const void* p, std::size_t n, UINT a_bind, ComPtr<ID3D11Buffer>& to) {
                const D3D11_BUFFER_DESC      b{ static_cast<UINT>(n), D3D11_USAGE_IMMUTABLE, a_bind, 0, 0, 0 };
                const D3D11_SUBRESOURCE_DATA s{ p, 0, 0 };
                w.bytes[0] += n;
                return n == 0 || SUCCEEDED(d->CreateBuffer(&b, &s, &to));
            };
            return buffer(verts.data(), verts.size() * 8, D3D11_BIND_VERTEX_BUFFER, own->verts) && buffer(small_.data(), small_.size() * 2, D3D11_BIND_INDEX_BUFFER, own->corners[0]) && buffer(big.data(), big.size() * 4, D3D11_BIND_INDEX_BUFFER, own->corners[1]);
        }
    }

    std::shared_ptr<Loaded> LoadPart(ID3D11Device* d, const Part& a_part, Pool& a_pool)
    {
        const int   a_only = a_part.only;
        const auto& pieces = a_part.pieces;
        World::Data from;
        if (!World::Read(a_part.folder, from)) return nullptr;
        auto       w = std::make_shared<Loaded>();
        if (a_only >= 0) {  // the others' cells are not there then
            const auto of = [&](int x, int y) { return std::ranges::find_if(pieces, [&](const auto& p) { return x >= p.x0 + p.dx && x <= p.x1 + p.dx && y >= p.y0 + p.dy && y <= p.y1 + p.dy; }) - pieces.begin(); };
            for (std::size_t i = 0; i < from.present.size(); ++i) if (of(static_cast<int>(i) % from.wide + from.x, static_cast<int>(i) / from.wide + from.y) != a_only) from.present[i] = 0;
        }
        const auto rims = Rims(from, pieces);
        {
            // what stands past a rim would hide what lies behind it
            const auto at = [&](float x, float y) {
                const int i = static_cast<int>(std::floor((x / kCell - static_cast<float>(from.x)) * kRim)), j = static_cast<int>(std::floor((y / kCell - static_cast<float>(from.y)) * kRim));
                return i < 0 || j < 0 || i >= from.wide * kRim || j >= from.high * kRim ? 0 : static_cast<int>(rims[static_cast<std::size_t>(j * from.wide * kRim + i)]);
            };
            std::uint32_t to = 0;
            for (std::size_t cell = 0; cell + 1 < from.starts.size(); ++cell) {
                const auto first = from.starts[cell], last = from.starts[cell + 1];
                from.starts[cell] = to;
                for (auto n = first; n < last; ++n) {
                    if (a_only >= 0 && !from.present[cell]) break;
                    if (from.models[from.which[n]].kind != World::kWater && at(from.bounds[n][0], from.bounds[n][1]) < 100) continue;
                    from.which[to] = from.which[n], from.places[to] = from.places[n], from.bounds[to] = from.bounds[n];
                    ++to;
                }
            }
            from.starts.back() = to;
            from.which.resize(to), from.places.resize(to), from.bounds.resize(to);
        }
        const auto buffer = [&](const void* p, std::size_t n, UINT a_bind, ComPtr<ID3D11Buffer>& to) {
            const D3D11_BUFFER_DESC      b{ static_cast<UINT>(n), D3D11_USAGE_IMMUTABLE, a_bind, 0, 0, 0 };
            const D3D11_SUBRESOURCE_DATA s{ p, 0, 0 };
            w->bytes[1] += n;
            return n > 0 && SUCCEEDED(d->CreateBuffer(&b, &s, &to));
        };
        const auto sheet = [&](const void* p, int a_points, DXGI_FORMAT a_format, UINT a_bytes, ComPtr<ID3D11ShaderResourceView>& to) {
            const auto                   wide = static_cast<UINT>(from.wide * a_points + 1), high = static_cast<UINT>(from.high * a_points + 1);
            const D3D11_TEXTURE2D_DESC   t{ wide, high, 1, 1, a_format, { 1, 0 }, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
            const D3D11_SUBRESOURCE_DATA s{ p, wide * a_bytes, 0 };
            ComPtr<ID3D11Texture2D>      texture;
            w->bytes[1] += static_cast<std::size_t>(wide) * high * a_bytes;
            return SUCCEEDED(d->CreateTexture2D(&t, &s, &texture)) && SUCCEEDED(d->CreateShaderResourceView(texture.Get(), nullptr, &to));
        };
        const auto gone = [&](const std::vector<std::uint8_t>& a_codes, int a_points, ComPtr<ID3D11ShaderResourceView>& to) {  // (255: nothing there)
            const auto                   wide = static_cast<std::size_t>(from.wide * a_points + 1), high = static_cast<std::size_t>(from.high * a_points + 1), row = (wide + 7) / 8;
            std::vector<std::uint8_t>    bits(row * high);
            for (std::size_t y = 0; y < high; ++y) for (std::size_t x = 0; x < wide; ++x) if (a_codes[y * wide + x] > 229) bits[y * row + x / 8] |= static_cast<std::uint8_t>(1 << x % 8);
            const D3D11_TEXTURE2D_DESC   t{ static_cast<UINT>(row), static_cast<UINT>(high), 1, 1, DXGI_FORMAT_R8_UINT, { 1, 0 }, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
            const D3D11_SUBRESOURCE_DATA s{ bits.data(), t.Width, 0 };
            ComPtr<ID3D11Texture2D>      texture;
            w->bytes[1] += bits.size();
            return SUCCEEDED(d->CreateTexture2D(&t, &s, &texture)) && SUCCEEDED(d->CreateShaderResourceView(texture.Get(), nullptr, &to));
        };
        w->models = std::move(from.models);
        bool ok = Pack(d, from, *w, a_pool) && sheet(from.snow.data(), World::kSide, DXGI_FORMAT_R8_UNORM, 1, w->snow);
        for (int l = 0; l < World::kLevels && ok; ++l) ok = sheet(from.levels[l].heights.data(), World::kSide >> l, DXGI_FORMAT_R16_UNORM, 2, w->land[l][0]) && gone(from.levels[l].codes, World::kSide >> l, w->land[l][1]);
        if (!ok) {
            logger::error("render: the world does not go onto the GPU");
            return nullptr;
        }
        {
            const D3D11_TEXTURE2D_DESC   t{ static_cast<UINT>(from.wide * kRim), static_cast<UINT>(from.high * kRim), 1, 1, DXGI_FORMAT_R8_UNORM, { 1, 0 }, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
            const D3D11_SUBRESOURCE_DATA s{ rims.data(), t.Width, 0 };
            ComPtr<ID3D11Texture2D>      texture;
            if (FAILED(d->CreateTexture2D(&t, &s, &texture)) || FAILED(d->CreateShaderResourceView(texture.Get(), nullptr, &w->rim))) return nullptr;
        }
        {
            const auto wide = static_cast<UINT>(from.wide * World::kHues), high = static_cast<UINT>(from.high * World::kHues);
            const D3D11_TEXTURE2D_DESC   t{ wide, high, 1, 1, DXGI_FORMAT_BC1_UNORM, { 1, 0 }, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
            const D3D11_SUBRESOURCE_DATA s{ from.hues.data(), wide * 2, 0 };
            ComPtr<ID3D11Texture2D>      texture;
            w->bytes[1] += from.hues.size();
            if (FAILED(d->CreateTexture2D(&t, &s, &texture)) || FAILED(d->CreateShaderResourceView(texture.Get(), nullptr, &w->hues))) return nullptr;
        }
        {
            // a cell's mood: its piece's
            std::vector<std::uint8_t> moods(static_cast<std::size_t>(from.wide * from.high) * 4);
            for (std::size_t i = 0; i < moods.size() / 4; ++i) {
                const int  x = static_cast<int>(i) % from.wide + from.x, y = static_cast<int>(i) / from.wide + from.y;
                const auto p = std::ranges::find_if(pieces, [&](const auto& q) { return x >= q.x0 + q.dx && x <= q.x1 + q.dx && y >= q.y0 + q.dy && y <= q.y1 + q.dy; });
                if (p != pieces.end()) for (std::size_t k = 0; k < 4; ++k) moods[i * 4 + k] = static_cast<std::uint8_t>(p->mood[k] * 255.0f + 0.5f);
            }
            if (pieces.size() == 1 || a_only >= 0) std::copy_n(pieces[static_cast<std::size_t>(std::max(a_only, 0))].mood, 4, w->air);
            const D3D11_TEXTURE2D_DESC   t{ static_cast<UINT>(from.wide), static_cast<UINT>(from.high), 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
            const D3D11_SUBRESOURCE_DATA s{ moods.data(), t.Width * 4, 0 };
            ComPtr<ID3D11Texture2D>      texture;
            if (FAILED(d->CreateTexture2D(&t, &s, &texture)) || FAILED(d->CreateShaderResourceView(texture.Get(), nullptr, &w->mood))) return nullptr;
            w->moods = std::move(moods);
        }
        w->roadCorners = buffer(from.roads.data(), from.roads.size() * 4, D3D11_BIND_VERTEX_BUFFER, w->roads) ? static_cast<UINT>(from.roads.size() / 3) : 0;
        w->x = from.x, w->y = from.y, w->wide = from.wide, w->high = from.high, w->low = from.low, w->unit = from.unit;
        w->present = std::move(from.present), w->which = std::move(from.which), w->starts = std::move(from.starts), w->places = std::move(from.places), w->bounds = std::move(from.bounds);
        const auto& last = from.levels[World::kLevels - 1].heights;
        w->coarse.resize(last.size());
        for (std::size_t i = 0; i < last.size(); ++i) w->coarse[i] = from.low + from.unit * last[i];
        w->middle.resize(w->present.size()), w->reach.assign(w->present.size(), 0.0f);
        for (std::size_t i = 0; i < w->present.size(); ++i) {
            const float x = (static_cast<float>(static_cast<int>(i) % w->wide + w->x) + 0.5f) * kCell, y = (static_cast<float>(static_cast<int>(i) / w->wide + w->y) + 0.5f) * kCell;
            w->middle[i] = w->Ground(x, y);
            for (auto n = w->starts[i]; n < w->starts[i + 1]; ++n) {
                const auto& b = w->bounds[n];
                w->reach[i] = std::max(w->reach[i], b[3] + std::hypot(b[0] - x, b[1] - y, b[2] - w->middle[i]));
            }
        }
        for (const char* name : { "world.dmw", "world.dmt" }) {
            std::error_code ec;
            if (const auto n = std::filesystem::file_size(a_part.folder / name, ec); !ec) w->bytes[2] += static_cast<std::size_t>(n);
        }
        const int across = (w->wide + 7) / 8, down = (w->high + 7) / 8;
        w->blocks.assign(static_cast<std::size_t>(across) * static_cast<std::size_t>(down), {});
        for (int by = 0; by < down; ++by) for (int bx = 0; bx < across; ++bx) {
            auto& b = w->blocks[static_cast<std::size_t>(by * across + bx)];
            float low = FLT_MAX, high = -FLT_MAX;
            const auto each = [&](auto a_do) {
                for (int y = by * 8; y < std::min(by * 8 + 8, w->high); ++y) for (int x = bx * 8; x < std::min(bx * 8 + 8, w->wide); ++x)
                    if (const auto i = static_cast<std::size_t>(y * w->wide + x); w->starts[i] != w->starts[i + 1]) a_do((static_cast<float>(x + w->x) + 0.5f) * kCell, (static_cast<float>(y + w->y) + 0.5f) * kCell, i);
            };
            each([&](float, float, std::size_t i) { low = std::min(low, w->middle[i]), high = std::max(high, w->middle[i]); });
            if (low > high) continue;
            b = { static_cast<float>(bx * 8 + w->x + 4) * kCell, static_cast<float>(by * 8 + w->y + 4) * kCell, (low + high) * 0.5f, 0.0f };
            each([&](float x, float y, std::size_t i) { b[3] = std::max(b[3], w->reach[i] + std::hypot(x - b[0], y - b[1], w->middle[i] - b[2])); });
            b[3] = std::max(b[3], 1.0f);
        }
        if (!w->middle.empty()) w->lowest = *std::ranges::min_element(w->middle), w->highest = *std::ranges::max_element(w->middle);
        w->far_ = w->reach.empty() ? 0.0f : *std::ranges::max_element(w->reach);
        w->bytes[3] += w->places.size() * (sizeof(w->places[0]) + sizeof(w->bounds[0]) + 4) + w->models.size() * (sizeof(World::Model) + sizeof(Fit)) + (w->coarse.size() + w->middle.size() * 2 + w->starts.size()) * 4;
        return w;
    }
    }

    namespace { std::shared_ptr<Scene> beside; }  // under worldLock

    bool Take(std::uint32_t a_id)
    {
        std::scoped_lock guard(worldLock);
        if (!beside || beside->id != a_id) return false;
        world = std::move(beside);
        beside.reset();
        return true;
    }
    void Drop()
    {
        std::shared_ptr<Scene> old;  // (freed outside the lock)
        std::scoped_lock             guard(worldLock);
        old.swap(beside);
    }

    // what the weather has to know of a map's lands, a texel a cell
    static void Cells(ID3D11Device* d, Scene& a_scene)
    {
        const int                 x0 = static_cast<int>(std::lround(a_scene.box[0] / kCell)), y0 = static_cast<int>(std::lround(a_scene.box[1] / kCell)), wide = static_cast<int>(std::lround(a_scene.box[2] / kCell)) - x0, high = static_cast<int>(std::lround(a_scene.box[3] / kCell)) - y0;
        if (wide <= 0 || high <= 0 || wide > 8192 || high > 8192) return;
        const auto                n = static_cast<std::size_t>(wide) * static_cast<std::size_t>(high);
        std::vector<float>        height(n, -14000.0f), there(n), sheet(n * 2);
        std::vector<std::uint8_t> moods(n * 4, 128);
        float                     air[4]{ 0.5f, 0.5f, 0.5f, 0.0f };
        if (a_scene.lands.size() == 1 && a_scene.lands.front()->air[3] > 0.0f) std::copy_n(a_scene.lands.front()->air, 4, air);
        for (std::size_t i = 0; i < moods.size(); ++i) moods[i] = static_cast<std::uint8_t>(air[i % 4] * 255.0f + 0.5f);
        for (const auto& w : a_scene.lands) for (int y = 0; y < w->high; ++y) for (int x = 0; x < w->wide; ++x) {
            const auto from = static_cast<std::size_t>(y * w->wide + x);
            const int  cx = x + w->x - x0, cy = y + w->y - y0;
            if (!w->present[from] || cx < 0 || cy < 0 || cx >= wide || cy >= high) continue;
            const auto to = static_cast<std::size_t>(cy) * static_cast<std::size_t>(wide) + static_cast<std::size_t>(cx);
            height[to] = std::max(w->middle[from], -14000.0f), there[to] = 1.0f;
            if (w->moods.size() > from * 4 + 3 && w->moods[from * 4 + 3]) std::copy_n(&w->moods[from * 4], 4, &moods[to * 4]);
        }
        // the lowest within two cells, then softened: no step from one cell to the next
        const auto around = [&](const std::vector<float>& a_of, int a_far, auto a_do) {
            for (int y = 0; y < high; ++y) for (int x = 0; x < wide; ++x)
                for (int b = std::max(y - a_far, 0); b <= std::min(y + a_far, high - 1); ++b) for (int a = std::max(x - a_far, 0); a <= std::min(x + a_far, wide - 1); ++a) {
                    const auto from = static_cast<std::size_t>(b) * static_cast<std::size_t>(wide) + static_cast<std::size_t>(a);
                    a_do(static_cast<std::size_t>(y) * static_cast<std::size_t>(wide) + static_cast<std::size_t>(x), a_of[from], from);
                }
        };
        std::vector<float> least(n, 1.0e9f), sum(n), of(n), land(n);
        around(height, 2, [&](std::size_t to, float h, std::size_t from) { if (there[from] > 0.0f) least[to] = std::min(least[to], h); });
        for (auto& h : least) if (h > 1.0e8f) h = -14000.0f;
        around(least, 2, [&](std::size_t to, float h, std::size_t from) { sum[to] += h, of[to] += 1.0f, land[to] += there[from]; });
        for (std::size_t i = 0; i < n; ++i) sheet[i * 2] = sum[i] / of[i], sheet[i * 2 + 1] = std::min(land[i] / of[i] * 1.6f, 1.0f);
        const auto make = [&](DXGI_FORMAT a_format, const void* a_from, UINT a_row, ComPtr<ID3D11ShaderResourceView>& a_to) {
            const D3D11_TEXTURE2D_DESC   t{ static_cast<UINT>(wide), static_cast<UINT>(high), 1, 1, a_format, { 1, 0 }, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
            const D3D11_SUBRESOURCE_DATA s{ a_from, a_row, 0 };
            ComPtr<ID3D11Texture2D>      texture;
            if (FAILED(d->CreateTexture2D(&t, &s, &texture)) || FAILED(d->CreateShaderResourceView(texture.Get(), nullptr, &a_to))) a_to.Reset();
        };
        make(DXGI_FORMAT_R32G32_FLOAT, sheet.data(), static_cast<UINT>(wide) * 8, a_scene.low);
        make(DXGI_FORMAT_R8G8B8A8_UNORM, moods.data(), static_cast<UINT>(wide) * 4, a_scene.moods);
    }

    bool Load(ID3D11Device* d, const std::vector<Part>& a_parts, std::uint32_t a_id, bool a_beside)
    {
        auto scene = std::make_shared<Scene>();
        scene->id = a_id;
        scene->lands.resize(a_parts.size());
        // several at once, not all: each takes some hundred megabytes for a moment
        Pool                     pool;
        std::atomic<std::size_t> next = 0;
        std::vector<std::thread> threads;
        for (std::size_t t = 0; t < std::min<std::size_t>(a_parts.size(), 4); ++t) threads.emplace_back([&] {
            for (std::size_t i; (i = next++) < a_parts.size();) try { scene->lands[i] = LoadPart(d, a_parts[i], pool); } catch (const std::exception& e) { logger::error("render: {}", e.what()); }
        });
        for (auto& t : threads) t.join();
        int box[4]{ INT_MAX, INT_MAX, INT_MIN, INT_MIN };
        for (std::size_t i = 0; i < a_parts.size(); ++i) {
            if (!scene->lands[i]) {
                logger::error("render: a land could not be read: {}", a_parts[i].folder.string());
                continue;
            }
            const auto& of = a_parts[i];
            for (int k = 0; k < static_cast<int>(of.pieces.size()); ++k) {
                const auto& p = of.pieces[static_cast<std::size_t>(k)];
                if (of.only >= 0 && of.only != k) continue;
                box[0] = std::min(box[0], p.x0 + p.dx), box[1] = std::min(box[1], p.y0 + p.dy), box[2] = std::max(box[2], p.x1 + p.dx + 1), box[3] = std::max(box[3], p.y1 + p.dy + 1);
            }
        }
        std::erase(scene->lands, nullptr);
        for (const auto& w : scene->lands) for (std::size_t i = 0; i < w->fits.size(); ++i) if (const auto& of = *w->fits[i].of; !of.verts || !of.corners[w->fits[i].wide]) std::ranges::fill(w->models[i].count, 0u);
        if (scene->lands.empty()) return false;
        for (int i = 0; i < 4; ++i) scene->box[i] = static_cast<float>(box[i]) * kCell;
        Cells(d, *scene);
        std::scoped_lock guard(worldLock);
        (a_beside ? beside : world) = std::move(scene);
        return true;
    }

    std::uint32_t Ready()
    {
        std::scoped_lock guard(worldLock);
        return world ? world->id : 0;
    }

    void Unload()
    {
        std::scoped_lock guard(worldLock);
        world.reset();
    }

    bool Box(float (&a_box)[4])
    {
        const auto w = Current();
        if (!w) return false;
        std::copy_n(w->box, 4, a_box);
        return true;
    }

    float Stand(float a_x, float a_y, float a_z)
    {
        const auto w = Current();
        const auto under = w ? w->Of(a_x, a_y) : nullptr;
        if (!under) return a_z;
        const float ground = under->Ground(a_x, a_y);
        if (a_z < ground - 100.0f) return ground;
        if (a_z < ground + 150.0f) return a_z;
        const auto [it, first] = w->stands.try_emplace({ a_x, a_y, a_z }, a_z);
        if (first) if (const float top = Top(*under, a_x, a_y, a_z - 150.0f); a_z > top + 150.0f) it->second = top;  // (under a roof, on a cliff: as it is)
        const float to = it->second;
        if (w->stands.size() > 20000) w->stands.clear();  // (one who walks about)
        return to;
    }

    float Ground(float a_x, float a_y)
    {
        const auto w = Current();
        return w ? w->Ground(a_x, a_y) : 0.0f;
    }

    void Whole(const View& v, float a_x, float a_y, float a_z, float& a_dx, float& a_dy)
    {
        // reckoned from the net alone, not from where the view is: the same in every frame
        const Axes   a(v);
        const double s = v.Scale(), across = (static_cast<double>(a.right[0]) * a_x + static_cast<double>(a.right[1]) * a_y) * s, along = (static_cast<double>(a.up[0]) * a_x + static_cast<double>(a.up[1]) * a_y + static_cast<double>(a.up[2]) * a_z) * s;
        a_dx = static_cast<float>(std::round(across) - across), a_dy = static_cast<float>(along - std::round(along));
    }

    void Snap(View& v)
    {
        const Axes   a(v);
        const double s = v.Scale(), across = (static_cast<double>(a.right[0]) * v.x + static_cast<double>(a.right[1]) * v.y) * s, along = (static_cast<double>(a.up[0]) * v.x + static_cast<double>(a.up[1]) * v.y + static_cast<double>(a.up[2]) * v.z) * s;
        const double dx = (std::round(across) - across) / s, dy = (std::round(along) - along) / s / std::max(std::sin(v.tilt), 0.05f), sy = std::sin(v.yaw), cy = std::cos(v.yaw);
        v.x += static_cast<float>(a.right[0] * dx + sy * dy), v.y += static_cast<float>(a.right[1] * dx + cy * dy);
    }

    void* Frame(ID3D11Device* d, ID3D11DeviceContext* c, const View& a_now, const View& a_goal, float a_vx, float a_vy, const Look& a_look, const Weather& a_weather)
    {
        const auto start = Clock::now();
        const auto w = Current();
        if (!w || a_now.width < 16.0f || a_now.height < 16.0f || !Init(d)) return nullptr;
        Collect(c);
        const UINT wanted = a_now.width * a_now.height > 5.0e6f ? 2 : 4;
        UINT       quality = 0;
        const UINT samples = a_look.smooth && SUCCEEDED(d->CheckMultisampleQualityLevels(DXGI_FORMAT_R8G8B8A8_UNORM, wanted, &quality)) && quality ? wanted : 1;
        if (!Targets(d, static_cast<int>(a_now.width), static_cast<int>(a_now.height), samples) || !SunRoom(d, spare) || !SunRoom(d, stripMap) || !SunRoom(d, suns[0])) {
            logger::error("render: no room for a picture of {} x {}", a_now.width, a_now.height);
            r.ready = false;
            return nullptr;
        }
        stats.waitMs = 0.0f;
        for (auto& s : suns) if (!s.srv && !s.none) s.none = !SunRoom(d, s);  // (short of memory: fewer of them)
        Take(false);
        const bool shades = a_look.shadows > 0.0f;
        const auto ask = [&] { Ask(w, a_now, a_goal, a_vx, a_vy, a_look); };
        // a list of what is on it: of this world, all over the screen; best for about this size, but a while another does
        const auto listed = [&](float a_low, float a_high) {
            const auto& o = job.list.order;
            const float size = o.world == w ? o.view.Scale() / a_now.Scale() : 0.0f;
            return size > a_low && size < a_high && o.look.trees == a_look.trees && o.look.plants == a_look.plants && o.look.water == a_look.water && Spare(a_now) >= 0.0f;
        };
        // the light goes on once there is a map of its shadows; until then it stays as it was
        const auto lit = [&] {
            auto look = a_look;
            if (const auto& p = Shown(); shades && p.world == w->id && !(job.list.order.world == w && Best(*w, a_now, a_look))) std::copy_n(p.look.sun, 3, look.sun), look.night = p.look.night;
            return look;
        };
        auto look = lit();

        // the picture there is of this view, moved: does it do?
        int        x = 0, y = 0;
        const auto& p = Shown();
        bool       follow = p.world == w->id && p.look == look && Gone(p.view, a_now, x, y) && std::abs(x) <= static_cast<int>(a_now.width * 0.6f) && std::abs(y) <= static_cast<int>(a_now.height * 0.6f);
        if (follow && !x && !y) {
            // at rest: is there a finer map of the light by now, or a list for just this size? Then once more
            const auto* best = shades && job.list.order.world == w ? Best(*w, a_now, look) : nullptr;
            const bool  finer = best && best->held.half < p.sun.half * 0.9f, off = std::abs(p.scale / a_now.Scale() - 1.0f) > 0.12f;
            if (off && !waiting && !listed(0.89f, 1.12f)) ask();
            if ((finer || off) && listed(0.89f, 1.12f)) follow = false;
        }
        if (!follow) {
            if (!waiting && !listed(0.89f, 1.12f)) ask();
            for (int i = 0; i < 3 && !listed(0.4f, 2.5f); ++i) {
                if (!waiting) ask();
                Take(true);
            }
        }

        Query* q = nullptr;
        for (auto& each : queries) if (!each.pending) q = &each;
        if (q && !q->to) {
            const D3D11_QUERY_DESC clock{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 }, stamp{ D3D11_QUERY_TIMESTAMP, 0 };
            if (FAILED(d->CreateQuery(&clock, &q->clock)) || FAILED(d->CreateQuery(&stamp, &q->from)) || FAILED(d->CreateQuery(&stamp, &q->to))) *q = {}, q = nullptr;
        }
        if (q) c->Begin(q->clock.Get()), c->End(q->from.Get());
        const auto was = std::pair(stats.triangles, stats.calls);
        stats.triangles = stats.calls = 0;
        bool drawn = false, whole = false;
        const auto before = p.view;
        const int  why = p.world != w->id ? 0 : !SameWay(before, a_now) ? 1 : !Close(before, a_now) ? 2 : !(p.look == look) ? 3 : x || y || !Gone(before, a_now, x, y) ? 4 : 5;

        const bool known = job.list.order.world == w;
        if (follow) {
            if (x || y) drawn = true, follow = Move(d, c, w, a_now, x, y);
            if (shades && known) Lights(d, c, w, a_now, a_goal, a_look, x || y ? 700000 : 1500000, false, x || y);
        }
        if (!follow && known) {
            if (shades) Lights(d, c, w, a_now, a_goal, a_look, 700000, false, true), look = lit();
            auto* map = shades ? Best(*w, a_now, look) : &spare;
            if (!map) Lights(d, c, w, a_now, a_goal, a_look, 0, true), look = a_look, map = Best(*w, a_now, look);
            if (map) {
                job.order.world = w, job.order.view = a_now, job.order.look = look, job.order.fine = job.list.order.fine;
                Project(job.order);
                drawn = whole = Draw(d, c, *map);
                job.order.world.reset();
            }
            if (!waiting && (!SameWay(job.list.order.view, a_now) || !SameSize(job.list.order.view, a_now) || Spare(a_now) < a_now.height * 0.03f)) ask();
        }
        if (drawn) ++stats.pictures, ++(whole ? stats.wholes : stats.strips);
        else stats.triangles = was.first, stats.calls = was.second;
        const auto& now = Shown();
        stats.fine = now.world == w->id;
        const bool  there = now.world == w->id && now.look == look;
        void* const to = !there ? nullptr : a_weather.on && a_weather.much > 0.0f ? Skies(d, c, *w, a_weather) : now.srv.Get();
        if (q) {
            c->End(q->to.Get()), c->End(q->clock.Get());
            q->pending = true, q->kind = !drawn ? 0 : whole ? 2 : 1;
        }
        stats.cpuMs = static_cast<float>(MsSince(start));
        if (whole) ++stats.why[why];
        if (drawn && spent[whole ? 2 : 3].size() < 200000) spent[whole ? 2 : 3].push_back(stats.cpuMs);
        return to;
    }

    void Rest(bool a_all)
    {
        if (!a_all) return;
        if (waiting) {
            std::unique_lock guard(chooseLock);
            if (!chooseDone.wait_for(guard, std::chrono::milliseconds(200), [] { return chosen.has_value(); })) return;
            chosen.reset();
            waiting = false;
        }
        if (castWaiting) {
            std::unique_lock guard(castLock);
            if (!castDone.wait_for(guard, std::chrono::milliseconds(200), [] { return castChosen.has_value(); })) return;
            castChosen.reset();
            castWaiting = false;
        }
        job = {}, strip = {}, cast = {}, casting = false, on = {}, target = {}, spare = {}, stripMap = {};
        for (auto& s : suns) s = {};
        for (auto& s : sheets) s = {};
        skies.texture.Reset(), skies.rtv.Reset(), skies.srv.Reset();
    }

    Stats Told() { return stats; }
    void  Recount()
    {
        stats.wholes = stats.strips = 0, stats.wholeMost = stats.stripMost = 0.0f;
        std::ranges::fill(stats.why, 0);
        for (auto& s : spent) s.clear();
    }

    std::string Spent()
    {
        const auto of = [](std::vector<float> a) {
            if (a.empty()) return std::string("-");
            std::ranges::sort(a);
            const auto at = [&](double k) { return a[static_cast<std::size_t>(static_cast<double>(a.size() - 1) * k)]; };
            return std::format("{:.1f} / {:.1f} / {:.1f}", at(0.5), at(0.95), at(1.0));
        };
        const auto& y = stats.why;
        return std::format("{} pictures drawn whole (first {}, turned {}, zoomed {}, light or settings {}, settling {}, finer at rest {}), {} moved; ms, half of them under / 95% / at worst: whole GPU {}, CPU {}; moved GPU {}, CPU {}",
            stats.wholes, y[0], y[1], y[2], y[3], y[4], y[5], stats.strips, of(spent[0]), of(spent[2]), of(spent[1]), of(spent[3]));
    }

    Holds Held(ID3D11Device* a_device)
    {
        Holds                  told;
        std::shared_ptr<Scene> w, next;
        {
            std::scoped_lock guard(worldLock);
            w = world, next = beside;
        }
        if (w) {
            told.lands = w->lands.size();
            for (const auto& l : w->lands) told.models += l->bytes[0], told.land += l->bytes[1], told.files += l->bytes[2], told.own += l->bytes[3], told.kinds += l->models.size(), told.shared += l->shared, told.things += l->which.size();
        }
        if (next) for (const auto& l : next->lands) told.ahead += l->bytes[0] + l->bytes[1];
        if (target.rtv) told.screens += static_cast<std::size_t>(target.width) * static_cast<std::size_t>(target.height) * (12 * std::max(target.samples, 1u) + 8 + 16);  // a sample's surface and depth; the roads; two sheets
        if (skies.srv) told.screens += static_cast<std::size_t>(target.width) * static_cast<std::size_t>(target.height) * 4;
        for (const auto* s : { &suns[0], &suns[1], &suns[2], &suns[3], &spare, &stripMap }) if (s->srv) told.screens += static_cast<std::size_t>(kSunSize) * kSunSize * 2;
        for (const auto* j : { &job, &strip, &cast }) told.screens += (j->things.room + j->shadows.room) * sizeof(Instance);
        static ComPtr<IDXGIAdapter3> adapter;
        if (a_device && !adapter) {
            ComPtr<IDXGIDevice>  device;
            ComPtr<IDXGIAdapter> plain;
            if (SUCCEEDED(a_device->QueryInterface(IID_PPV_ARGS(&device))) && SUCCEEDED(device->GetAdapter(&plain))) plain.As(&adapter);
        }
        if (DXGI_QUERY_VIDEO_MEMORY_INFO info{}; adapter && SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) told.game = info.CurrentUsage, told.room = info.Budget;
        return told;
    }
}
