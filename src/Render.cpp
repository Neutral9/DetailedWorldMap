#include "Render.h"
#include "Builder.h"

#include "Shader.h"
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
            ComPtr<ID3D11ShaderResourceView> land[World::kLevels][2], snow, rim;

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
            float         dir[3]{}, x[4]{}, y[4]{}, z[4]{}, half = 0.0f, u = 0.0f, v = 0.0f, low = 0.0f, high = 0.0f;
        };
        constexpr UINT kSunSize = 4096;

        struct Order
        {
            std::shared_ptr<Scene>  world;
            View                    view;  // of the whole picture (larger than the screen)
            Look                    look;
            float                   rows[3][4]{};
            float                   depth = 0.0f;  // the depth a world unit
        };
        struct Chosen
        {
            List                      things, shadows;
            bool                      drawSun = false;
            Sun                       sun;
            std::vector<std::vector<std::int32_t>> cells;  // by the land
            Order                     order;
        };

        std::mutex              chooseLock;
        std::condition_variable chooseWake, chooseDone;
        std::optional<Order>    asked;
        std::optional<Chosen>   chosen;
        Sun                     lastSun;  // chooser's: what the map holds once the order is drawn

        // with these rows of a projection, px a world unit: what is seen and not too small, each as fine as its size asks for
        void Pick(const Loaded& w, const float (&r0)[4], const float (&r1)[4], float a_scale, bool a_sun, unsigned a_kinds, std::uint32_t a_land, List& a_out)
        {
            const auto had = a_out.data.size();
            const float len0 = std::hypot(r0[0], r0[1], r0[2]), len1 = std::hypot(r1[0], r1[1], r1[2]);
            const auto  off = [&](const float* p, float r) { return std::abs(r0[0] * p[0] + r0[1] * p[1] + r0[2] * p[2] + r0[3]) > 1.0f + r * len0 || std::abs(r1[0] * p[0] + r1[1] * p[1] + r1[2] * p[2] + r1[3]) > 1.0f + r * len1; };
            // px across, half of it: smaller is not drawn; px a simpler one may be off by
            const float least = a_sun ? 3.0f : std::clamp(2.8f - a_scale * 60.0f, 1.0f, 2.8f), error = a_sun ? 2.4f : std::clamp(3.2f - a_scale * 60.0f, 1.2f, 3.2f);
            static std::vector<std::pair<std::uint32_t, std::uint32_t>> found;  // the chooser's thread alone
            static std::vector<std::uint32_t>                           counts, at;
            found.clear();
            counts.assign(w.models.size() * World::kLods + 1, 0);
            for (std::size_t i = 0; i < w.present.size(); ++i) {
                const float middle[3]{ (static_cast<float>(static_cast<int>(i) % w.wide + w.x) + 0.5f) * kCell, (static_cast<float>(static_cast<int>(i) / w.wide + w.y) + 0.5f) * kCell, w.middle[i] };
                if (w.starts[i] == w.starts[i + 1] || off(middle, w.reach[i])) continue;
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
                    const auto key = w.which[n] * static_cast<std::uint32_t>(World::kLods) + level;
                    ++counts[key + 1];
                    found.emplace_back(key, n);
                }
            }
            for (std::size_t i = 1; i < counts.size(); ++i) counts[i] += counts[i - 1];
            at.assign(counts.begin(), counts.end());
            a_out.data.resize(had + found.size());
            for (const auto& [key, n] : found) {
                auto& to = a_out.data[had + at[key]++];
                const auto& p = w.places[n];
                const auto& fit = w.fits[w.which[n]];
                for (std::size_t a = 0; a < 3; ++a) {  // out of the model's box, then to where it stands
                    const float* row = p.data() + a * 4;
                    to.row[a][3] = row[3] + row[0] * fit.low[0] + row[1] * fit.low[1] + row[2] * fit.low[2];
                    for (std::size_t b = 0; b < 3; ++b) to.row[a][b] = row[b] * fit.size[b];
                }
                to.extra[0] = to.extra[1] = to.extra[2] = 0.0f;
                to.extra[3] = w.places[n][12];
            }
            for (std::size_t i = 0; i < w.models.size(); ++i) {
                const auto& m = w.models[i];
                for (std::size_t l = 0; l < World::kLods; ++l) {
                    const auto from = counts[i * World::kLods + l], to = counts[i * World::kLods + l + 1];
                    if (to == from || m.count[l] == 0) continue;
                    a_out.calls.push_back({ m.count[l], to - from, m.first[l], m.base, static_cast<UINT>(had) + from, m.kind, a_land, w.fits[i].of.get(), w.fits[i].wide });
                    a_out.triangles += static_cast<std::size_t>(m.count[l]) / 3 * (to - from);
                }
            }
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

        // the square of the light a picture needs. False: the one there is covers it, not far too coarsely
        bool Aim(const Order& a_o, Sun& s)
        {
            auto [low, high] = Heights(a_o);
            const bool same = s.world == a_o.world->id && s.trees == a_o.look.trees && s.plants == a_o.look.plants && std::equal(std::begin(s.dir), std::end(s.dir), std::begin(a_o.look.sun));
            // the heights it is aimed at are kept while they still do
            if (!same || low < s.low || high > s.high || s.high - s.low > (high - low) * 2.0f + 1500.0f) {
                const float room = 200.0f + (high - low) * 0.2f;
                s.low = low - room, s.high = high + room;
            }
            low = s.low, high = s.high;
            const auto& v = a_o.view;
            const auto& d = a_o.look.sun;
            const float st = std::sin(v.tilt), mid = (low + high) * 0.5f, back = (mid - v.z) / std::max(st, 0.2f) * std::cos(v.tilt);
            const float at[3]{ v.x - std::sin(v.yaw) * back, v.y - std::cos(v.yaw) * back, mid };  // in the picture's middle, at the height of what is there
            const float need = std::hypot(v.range * v.width / v.height, v.range / std::max(st, 0.35f)) + 500.0f + std::min((high - low) * 0.6f, 8000.0f);
            const float flat = std::hypot(d[0], d[1]), ax[3]{ -d[1] / flat, d[0] / flat, 0.0f }, ay[3]{ -d[2] * ax[1], d[2] * ax[0], flat };
            const auto  along = [&](const float* a) { return a[0] * at[0] + a[1] * at[1] + a[2] * at[2]; };
            const float cu = along(ax), cv = along(ay);
            if (same && std::max(std::abs(cu - s.u), std::abs(cv - s.v)) + need <= s.half && s.half <= need * 2.6f) return false;
            // in steps, on whole texels: the shadows' edges stay as they are from one to the next
            s.half = std::pow(1.2f, std::ceil(std::log(need * 1.35f) / std::log(1.2f)));
            const float texel = 2.0f * s.half / static_cast<float>(kSunSize), deep = s.half + 8000.0f;
            s.u = std::round(cu / texel) * texel, s.v = std::round(cv / texel) * texel;
            s.world = a_o.world->id, s.trees = a_o.look.trees, s.plants = a_o.look.plants;
            std::copy_n(d, 3, s.dir);
            for (int i = 0; i < 3; ++i) s.x[i] = ax[i] / s.half, s.y[i] = ay[i] / s.half, s.z[i] = -d[i] / (2.0f * deep);
            s.x[3] = -s.u / s.half, s.y[3] = -s.v / s.half, s.z[3] = 0.5f + along(d) / (2.0f * deep);
            return true;
        }

        Chosen Choose(const Order& a_o)
        {
            Chosen         c;
            const auto&    lands = a_o.world->lands;
            const unsigned grows = (a_o.look.trees ? 8u : 0u) | (a_o.look.plants ? 48u : 0u);
            for (std::uint32_t k = 0; k < lands.size(); ++k) Pick(*lands[k], a_o.rows[0], a_o.rows[1], a_o.view.Scale(), false, 3u | grows | (a_o.look.water ? 4u : 0u), k, c.things);
            if (a_o.look.shadows > 0.0f) {
                c.drawSun = Aim(a_o, lastSun);
                c.sun = lastSun;
                if (c.drawSun) for (std::uint32_t k = 0; k < lands.size(); ++k) Pick(*lands[k], c.sun.x, c.sun.y, static_cast<float>(kSunSize) / (2.0f * c.sun.half), true, 3u | grows, k, c.shadows);
            }
            const auto off = [&](const float (&r)[4], float x, float y, float z) { return std::abs(r[0] * x + r[1] * y + r[2] * z + r[3]) > 1.0f + 9000.0f * std::hypot(r[0], r[1], r[2]); };
            for (const auto& land : lands) {
            const auto& w = *land;
            auto&       cells = c.cells.emplace_back();
            for (int i = 0; i < static_cast<int>(w.present.size()); ++i) {
                const float x = (static_cast<float>(i % w.wide + w.x) + 0.5f) * kCell, y = (static_cast<float>(i / w.wide + w.y) + 0.5f) * kCell, z = w.middle[static_cast<std::size_t>(i)];
                if (w.present[static_cast<std::size_t>(i)] && !off(a_o.rows[0], x, y, z) && !off(a_o.rows[1], x, y, z)) cells.push_back(i % w.wide), cells.push_back(i / w.wide);
            }
            }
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

        // ---- the shaders, compiled on a thread
        enum Entry { kVs, kPs, kVsSun, kVsRoad, kPsRoad, kVsAll, kVsLand, kPsLand, kPsShade, kPsShadeMs, kPsSea, kEntries };
        struct
        {
            std::atomic_bool done = false;
            ComPtr<ID3DBlob> blobs[kEntries];
        } compiled;

        void Compile()
        {
            constexpr std::pair<const char*, const char*> kNames[kEntries]{ { "VS", "vs_5_0" }, { "PS", "ps_5_0" }, { "VSSun", "vs_5_0" }, { "VSRoad", "vs_5_0" }, { "PSRoad", "ps_5_0" }, { "VSAll", "vs_5_0" },
                { "VSLand", "vs_5_0" }, { "PSLand", "ps_5_0" }, { "PSShade", "ps_5_0" }, { "PSShadeMs", "ps_5_0" }, { "PSSea", "ps_5_0" } };
            for (int i = 0; i < kEntries; ++i) {
                ComPtr<ID3DBlob> errors;
                if (FAILED(D3DCompile(Shader::kText, sizeof(Shader::kText) - 1, "world", nullptr, nullptr, kNames[i].first, kNames[i].second, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &compiled.blobs[i], &errors)))
                    logger::error("render: {} does not compile: {}", kNames[i].first, errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
            }
            compiled.done = true;
        }

        // ---- render thread from here on
        struct Constants { float row0[4], row1[4], row2[4], size[4], road[4], snowMap[4], sunX[4], sunY[4], sunZ[4], sunDir[4], sunLook[4], around[4]; };

        constexpr int kGrids[]{ 32, 16, 8, 4 }, kStrides = 4;  // points a cell of the land; every 1, 2, 4, 8 of them a triangle
        struct
        {
            bool                             tried = false, ready = false;
            ComPtr<ID3D11VertexShader>       vs, vsSun, vsRoad, vsAll, vsLand;
            ComPtr<ID3D11PixelShader>        ps, psRoad, psLand, psSea, psShade[2];
            ComPtr<ID3D11InputLayout>        layout, roadLayout;
            ComPtr<ID3D11Buffer>             cb, kindCb, shadeCb, gridCb, gridIb, cells;
            ComPtr<ID3D11ShaderResourceView> cellsSrv;
            UINT                             cellRoom = 0;
            UINT                             first[4][kStrides]{}, count[4][kStrides]{};
            ComPtr<ID3D11RasterizerState>    raster, sunRaster;
            ComPtr<ID3D11DepthStencilState>  depth, corners;
            ComPtr<ID3D11BlendState>         plain, most, times;
            ComPtr<ID3D11SamplerState>       compare;
            ComPtr<ID3D11DepthStencilView>   sunDsv;
            ComPtr<ID3D11ShaderResourceView> sunSrv;
        } r;

        struct Target
        {
            int                              width = 0, height = 0;
            UINT                             samples = 0;
            ComPtr<ID3D11Texture2D>          color, depthTex;
            ComPtr<ID3D11RenderTargetView>   rtv, roadRtv;
            ComPtr<ID3D11DepthStencilView>   dsv, dsvRead;
            ComPtr<ID3D11ShaderResourceView> depthSrv, roadSrv;
        } target;

        struct Picture
        {
            ComPtr<ID3D11Texture2D>          texture;
            ComPtr<ID3D11ShaderResourceView> srv;
            std::uint32_t                    world = 0;  // 0: none
            View                             view;
            Look                             look;
        } picture;

        struct Vessel  // the instances' buffer
        {
            ComPtr<ID3D11Buffer> buffer;
            UINT                 room = 0;
        } thingsIn, shadowsIn;

        struct
        {
            Order  order;
            Chosen list;
            bool   waiting = false, fresh = false;  // the chooser is at the next one; this one is not on the GPU yet
        } job;
        Stats stats;

        struct Query
        {
            ComPtr<ID3D11Query> clock, from, to;
            bool                pending = false;
        } queries[8];

        bool Init(ID3D11Device* d)
        {
            if (r.tried || !compiled.done) return r.ready;
            r.tried = true;
            auto& b = compiled.blobs;
            for (const auto& blob : b) if (!blob) return false;
            const auto vs = [&](Entry e, ComPtr<ID3D11VertexShader>& to) { return SUCCEEDED(d->CreateVertexShader(b[e]->GetBufferPointer(), b[e]->GetBufferSize(), nullptr, &to)); };
            const auto ps = [&](Entry e, ComPtr<ID3D11PixelShader>& to) { return SUCCEEDED(d->CreatePixelShader(b[e]->GetBufferPointer(), b[e]->GetBufferSize(), nullptr, &to)); };
            bool       ok = vs(kVs, r.vs) && ps(kPs, r.ps) && vs(kVsSun, r.vsSun) && vs(kVsRoad, r.vsRoad) && ps(kPsRoad, r.psRoad) && vs(kVsAll, r.vsAll) && vs(kVsLand, r.vsLand) && ps(kPsLand, r.psLand) && ps(kPsShade, r.psShade[0]) && ps(kPsShadeMs, r.psShade[1]) && ps(kPsSea, r.psSea);
            const D3D11_INPUT_ELEMENT_DESC elements[]{ { "POSITION", 0, DXGI_FORMAT_R16G16B16A16_UNORM, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 }, { "ROW", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
                { "ROW", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 }, { "ROW", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D11_INPUT_PER_INSTANCE_DATA, 1 }, { "EXTRA", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 48, D3D11_INPUT_PER_INSTANCE_DATA, 1 } };
            const D3D11_INPUT_ELEMENT_DESC road{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 };
            ok = ok && SUCCEEDED(d->CreateInputLayout(elements, 5, b[kVs]->GetBufferPointer(), b[kVs]->GetBufferSize(), &r.layout)) && SUCCEEDED(d->CreateInputLayout(&road, 1, b[kVsRoad]->GetBufferPointer(), b[kVsRoad]->GetBufferSize(), &r.roadLayout));
            const auto room = [&](UINT a_size, ComPtr<ID3D11Buffer>& to) { const D3D11_BUFFER_DESC c{ a_size, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 }; return SUCCEEDED(d->CreateBuffer(&c, nullptr, &to)); };
            ok = ok && room(sizeof(Constants), r.cb) && room(16, r.kindCb) && room(16, r.shadeCb) && room(32, r.gridCb);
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
            rs.FillMode = D3D11_FILL_SOLID, rs.CullMode = D3D11_CULL_NONE, rs.DepthClipEnable = rs.MultisampleEnable = TRUE;
            ok = ok && SUCCEEDED(d->CreateRasterizerState(&rs, &r.raster));
            rs.DepthClipEnable = FALSE, rs.MultisampleEnable = FALSE, rs.SlopeScaledDepthBias = 1.5f, rs.DepthBiasClamp = 0.01f;  // what stands nearer to the sun than the map reaches still throws its shadow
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
            D3D11_SAMPLER_DESC sm{};
            sm.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT, sm.AddressU = sm.AddressV = sm.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;  // off the map: lit
            std::ranges::fill(sm.BorderColor, 1.0f);
            sm.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL, sm.MaxLOD = D3D11_FLOAT32_MAX;
            ok = ok && SUCCEEDED(d->CreateSamplerState(&sm, &r.compare));
            r.ready = ok;
            logger::info("render: {}", ok ? "ready" : "FAILED");
            return ok;
        }

        bool SunMap(ID3D11Device* d)
        {
            if (r.sunSrv) return true;
            ComPtr<ID3D11Texture2D>               t;
            const D3D11_TEXTURE2D_DESC            td{ kSunSize, kSunSize, 1, 1, DXGI_FORMAT_R16_TYPELESS, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0, 0 };
            const D3D11_DEPTH_STENCIL_VIEW_DESC   dv{ DXGI_FORMAT_D16_UNORM, D3D11_DSV_DIMENSION_TEXTURE2D, 0, {} };
            D3D11_SHADER_RESOURCE_VIEW_DESC       sv{};
            sv.Format = DXGI_FORMAT_R16_UNORM, sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, sv.Texture2D.MipLevels = 1;
            return SUCCEEDED(d->CreateTexture2D(&td, nullptr, &t)) && SUCCEEDED(d->CreateDepthStencilView(t.Get(), &dv, &r.sunDsv)) && SUCCEEDED(d->CreateShaderResourceView(t.Get(), &sv, &r.sunSrv));
        }

        bool Targets(ID3D11Device* d, int w, int h, UINT a_samples)
        {
            if (target.rtv && target.width == w && target.height == h && target.samples == a_samples) return true;
            target = {};
            const bool           ms = a_samples > 1;
            D3D11_TEXTURE2D_DESC t{ static_cast<UINT>(w), static_cast<UINT>(h), 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { a_samples, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0 };
            bool                 ok = SUCCEEDED(d->CreateTexture2D(&t, nullptr, &target.color)) && SUCCEEDED(d->CreateRenderTargetView(target.color.Get(), nullptr, &target.rtv));
            t.Format = DXGI_FORMAT_R24G8_TYPELESS, t.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
            ok = ok && SUCCEEDED(d->CreateTexture2D(&t, nullptr, &target.depthTex));
            D3D11_DEPTH_STENCIL_VIEW_DESC dv{};
            dv.Format = DXGI_FORMAT_D24_UNORM_S8_UINT, dv.ViewDimension = ms ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D;
            ok = ok && SUCCEEDED(d->CreateDepthStencilView(target.depthTex.Get(), &dv, &target.dsv));
            dv.Flags = D3D11_DSV_READ_ONLY_DEPTH | D3D11_DSV_READ_ONLY_STENCIL;
            ok = ok && SUCCEEDED(d->CreateDepthStencilView(target.depthTex.Get(), &dv, &target.dsvRead));
            D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
            sv.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS, sv.ViewDimension = ms ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D, sv.Texture2D.MipLevels = ms ? 0 : 1;
            ok = ok && SUCCEEDED(d->CreateShaderResourceView(target.depthTex.Get(), &sv, &target.depthSrv));
            t.Format = DXGI_FORMAT_R32G32_FLOAT, t.SampleDesc.Count = 1, t.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            ComPtr<ID3D11Texture2D> road;
            ok = ok && SUCCEEDED(d->CreateTexture2D(&t, nullptr, &road)) && SUCCEEDED(d->CreateRenderTargetView(road.Get(), nullptr, &target.roadRtv)) && SUCCEEDED(d->CreateShaderResourceView(road.Get(), nullptr, &target.roadSrv));
            t.Format = DXGI_FORMAT_R8G8B8A8_UNORM, t.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            picture = {};
            ok = ok && SUCCEEDED(d->CreateTexture2D(&t, nullptr, &picture.texture)) && SUCCEEDED(d->CreateShaderResourceView(picture.texture.Get(), nullptr, &picture.srv));
            if (!ok) {
                target = {}, picture = {};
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
            ComPtr<ID3D11ShaderResourceView>  psSrv[11], vsSrv[3];
            ComPtr<ID3D11SamplerState>        sampler;
            ComPtr<ID3D11RasterizerState>     raster;
            D3D11_VIEWPORT                    views[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
            UINT                              viewCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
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
                c->PSGetShaderResources(0, 11, psSrv[0].GetAddressOf()), c->VSGetShaderResources(6, 3, vsSrv[0].GetAddressOf()), c->PSGetSamplers(0, 1, &sampler);
                c->RSGetState(&raster), c->RSGetViewports(&viewCount, views);
                c->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtv[0].GetAddressOf(), &dsv), c->OMGetBlendState(&blend, factor, &mask), c->OMGetDepthStencilState(&depth, &ref);
                c->HSSetShader(nullptr, nullptr, 0), c->DSSetShader(nullptr, nullptr, 0), c->GSSetShader(nullptr, nullptr, 0);
            }
            ~Backup()
            {
                ID3D11ShaderResourceView* none[11]{};
                c->PSSetShaderResources(0, 11, none);
                c->IASetInputLayout(layout.Get()), c->IASetPrimitiveTopology(topology);
                c->IASetVertexBuffers(0, 2, vb[0].GetAddressOf(), stride, offset), c->IASetIndexBuffer(ib.Get(), ibFormat, ibOffset);
                c->VSSetShader(vs.Get(), nullptr, 0), c->PSSetShader(ps.Get(), nullptr, 0), c->GSSetShader(gs.Get(), nullptr, 0), c->HSSetShader(hs.Get(), nullptr, 0), c->DSSetShader(ds.Get(), nullptr, 0);
                c->VSSetConstantBuffers(0, 4, vsCb[0].GetAddressOf()), c->PSSetConstantBuffers(0, 4, psCb[0].GetAddressOf());
                c->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtv[0].GetAddressOf(), dsv.Get());
                c->PSSetShaderResources(0, 11, psSrv[0].GetAddressOf()), c->VSSetShaderResources(6, 3, vsSrv[0].GetAddressOf()), c->PSSetSamplers(0, 1, sampler.GetAddressOf());
                c->RSSetState(raster.Get()), c->RSSetViewports(viewCount, views);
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
            const auto& o = job.order;
            const auto& l = o.look;
            const auto& s = job.list.sun;
            const float px = o.view.Scale();
            Constants   k{};
            std::memcpy(k.row0, o.rows, sizeof(o.rows));
            k.size[0] = o.view.width, k.size[1] = o.view.height, k.size[2] = l.materials ? 1.0f : 0.0f, k.size[3] = l.shadows;
            k.road[0] = std::max(l.roads - 1.0f, 0.0f) * 150.0f, k.road[1] = std::max(2.5f / px - 30.0f, 0.0f), k.road[3] = l.roads > 0.0f && std::ranges::any_of(o.world->lands, [](const auto& w) { return w->roadCorners > 0; }) ? 1.0f : 0.0f;  // (over a pixel far out the ground rises more than close by)
            k.snowMap[0] = static_cast<float>(a_land.x) * kCell, k.snowMap[1] = static_cast<float>(a_land.y) * kCell, k.snowMap[2] = 1.0f / World::kStep, k.snowMap[3] = static_cast<float>(kRim) / kCell;
            std::copy_n(s.x, 4, k.sunX), std::copy_n(s.y, 4, k.sunY), std::copy_n(s.z, 4, k.sunZ);
            std::copy_n(l.sun, 3, k.sunDir), k.sunDir[3] = l.night, k.around[0] = l.sea ? 1.0f : 0.0f;
            k.sunLook[0] = l.shadows, k.sunLook[1] = 2.0f * s.half / static_cast<float>(kSunSize), k.sunLook[2] = 1.0f / static_cast<float>(kSunSize), k.sunLook[3] = l.smooth ? 1.0f : 0.0f;
            Put(c, r.cb.Get(), &k, sizeof(k));
        }

        // what is drawn next is this land's
        void Of(ID3D11DeviceContext* c, const Loaded& a_land)
        {
            Fill(c, a_land);
            c->PSSetShaderResources(9, 1, a_land.snow.GetAddressOf()), c->PSSetShaderResources(10, 1, a_land.rim.GetAddressOf());
        }

        void Calls(ID3D11DeviceContext* c, const List& a_list, Vessel& a_in, bool a_sun)
        {
            if (a_list.calls.empty()) return;
            if (job.fresh) {
                D3D11_MAPPED_SUBRESOURCE m{};
                if (FAILED(c->Map(a_in.buffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
                std::memcpy(m.pData, a_list.data.data(), a_list.data.size() * sizeof(Instance));
                c->Unmap(a_in.buffer.Get(), 0);
            }
            constexpr UINT          kStride[2]{ 8, sizeof(Instance) }, kOffset[2]{};
            c->IASetInputLayout(r.layout.Get());
            std::uint32_t kind = ~0u, land = ~0u;
            const Shapes* of = nullptr;
            int           wide = -1;
            for (const auto& call : a_list.calls) {
                if (call.land != land) {
                    land = call.land;
                    if (!a_sun) Of(c, *job.order.world->lands[land]);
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
                    const float v[4]{ static_cast<float>(kind) };
                    Put(c, r.kindCb.Get(), v, sizeof(v));
                    c->OMSetDepthStencilState(r.depth.Get(), kind == World::kWater ? 0 : 1);
                }
                c->DrawIndexedInstanced(call.corners, call.count, call.first, call.base, call.from);
            }
        }

        void Land(ID3D11Device* d, ID3D11DeviceContext* c, const Loaded& w, const std::vector<std::int32_t>& list)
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
            Put(c, r.cells.Get(), list.data(), list.size() * 4);
            // about a point a pixel, and triangles of a few: it is the points that are lit
            const float scale = job.order.view.Scale();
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
            if (job.order.look.roads > 0.0f) {
                constexpr UINT kStride = 12, kOffset = 0;
                c->IASetInputLayout(r.roadLayout.Get());
                c->VSSetShader(r.vsRoad.Get(), nullptr, 0), c->PSSetShader(r.psRoad.Get(), nullptr, 0);
                c->OMSetRenderTargets(1, target.roadRtv.GetAddressOf(), nullptr);
                c->OMSetBlendState(r.most.Get(), nullptr, ~0u);
                // far out, where a road is hardly a pixel wide, wider: the same again a little to every side
                const float by = std::clamp((0.03f - job.order.view.Scale()) * 60.0f, 0.0f, 1.2f);
                for (int i = 0; i < (by > 0.1f ? 5 : 1); ++i) {
                    auto aside = a_all;
                    aside.TopLeftX += i == 1 ? by : i == 2 ? -by : 0.0f, aside.TopLeftY += i == 3 ? by : i == 4 ? -by : 0.0f;
                    c->RSSetViewports(1, &aside);
                    for (const auto& w : job.order.world->lands) {
                        if (!w->roadCorners) continue;
                        c->IASetVertexBuffers(0, 1, w->roads.GetAddressOf(), &kStride, &kOffset);
                        c->Draw(w->roadCorners, 0);
                    }
                }
                c->RSSetViewports(1, &a_all);
            }
            // the sea, all the way out: what there is of the map is drawn over it
            c->OMSetRenderTargets(1, target.rtv.GetAddressOf(), nullptr), c->OMSetBlendState(r.plain.Get(), nullptr, ~0u);
            c->IASetInputLayout(nullptr);
            c->VSSetShader(r.vsAll.Get(), nullptr, 0), c->PSSetShader(r.psSea.Get(), nullptr, 0);
            c->Draw(3, 0);
            c->ClearDepthStencilView(target.dsv.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
        }

        void Finish(ID3D11DeviceContext* c)
        {
            const auto& o = job.order;
            if (o.look.shadows > 0.0f) {
                const float px = o.view.Scale(), ring = std::clamp(16.0f * px, 1.2f, 4.0f), k[4]{ ring, ring / px, o.depth, 0.0f };
                Put(c, r.shadeCb.Get(), k, sizeof(k));
                c->OMSetRenderTargets(1, target.rtv.GetAddressOf(), target.dsvRead.Get());
                c->OMSetBlendState(r.times.Get(), nullptr, ~0u), c->OMSetDepthStencilState(r.corners.Get(), 1);
                c->IASetInputLayout(nullptr);
                c->VSSetShader(r.vsAll.Get(), nullptr, 0), c->PSSetShader(r.psShade[target.samples > 1].Get(), nullptr, 0);
                c->PSSetConstantBuffers(2, 1, r.shadeCb.GetAddressOf());
                c->PSSetShaderResources(target.samples > 1 ? 3 : 4, 1, target.depthSrv.GetAddressOf());
                c->Draw(3, 0);
                ID3D11ShaderResourceView* none = nullptr;
                c->PSSetShaderResources(target.samples > 1 ? 3 : 4, 1, &none);
            }
            if (target.samples > 1) c->ResolveSubresource(picture.texture.Get(), 0, target.color.Get(), 0, DXGI_FORMAT_R8G8B8A8_UNORM);
            else c->CopyResource(picture.texture.Get(), target.color.Get());
            picture.world = o.world->id, picture.view = o.view, picture.look = o.look;
            ++stats.pictures;
            stats.triangles = job.list.things.triangles + job.list.shadows.triangles;
            stats.calls = job.list.things.calls.size() + job.list.shadows.calls.size();
        }

        void Draw(ID3D11Device* d, ID3D11DeviceContext* c)
        {
            const Backup         backup(c);
            const D3D11_VIEWPORT all{ 0.0f, 0.0f, job.order.view.width, job.order.view.height, 0.0f, 1.0f }, light{ 0.0f, 0.0f, static_cast<float>(kSunSize), static_cast<float>(kSunSize), 0.0f, 1.0f };
            Fill(c, *job.order.world->lands.front());
            c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            c->VSSetConstantBuffers(0, 1, r.cb.GetAddressOf()), c->PSSetConstantBuffers(0, 1, r.cb.GetAddressOf()), c->PSSetConstantBuffers(1, 1, r.kindCb.GetAddressOf());
            c->OMSetBlendState(r.plain.Get(), nullptr, ~0u);
            if (job.fresh && job.list.drawSun) {
                ID3D11ShaderResourceView* none[11]{};
                c->PSSetShaderResources(0, 11, none);
                c->ClearDepthStencilView(r.sunDsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
                c->RSSetViewports(1, &light), c->RSSetState(r.sunRaster.Get());
                c->OMSetRenderTargets(0, nullptr, r.sunDsv.Get()), c->OMSetDepthStencilState(r.depth.Get(), 0);
                c->VSSetShader(r.vsSun.Get(), nullptr, 0), c->PSSetShader(nullptr, nullptr, 0);
                Calls(c, job.list.shadows, shadowsIn, true);
            }
            c->RSSetViewports(1, &all), c->RSSetState(r.raster.Get());
            Base(c, all);
            c->OMSetRenderTargets(1, target.rtv.GetAddressOf(), target.dsv.Get()), c->OMSetBlendState(r.plain.Get(), nullptr, ~0u);
            c->PSSetShaderResources(0, 1, target.roadSrv.GetAddressOf()), c->PSSetShaderResources(5, 1, r.sunSrv.GetAddressOf());
            c->PSSetSamplers(0, 1, r.compare.GetAddressOf());
            c->VSSetShader(r.vs.Get(), nullptr, 0), c->PSSetShader(r.ps.Get(), nullptr, 0);
            Calls(c, job.list.things, thingsIn, false);
            for (std::size_t k = 0; k < job.order.world->lands.size(); ++k) Land(d, c, *job.order.world->lands[k], job.list.cells[k]);
            Finish(c);
            job.fresh = false;
        }

        // ---- what is on the screen: chosen for a little more than it, so that it does for the next frames too
        void Ask(const std::shared_ptr<Scene>& w, const View& a_now, const View& a_goal, float a_vx, float a_vy, const Look& a_look)
        {
            Order o;
            o.world = w, o.look = a_look, o.view = a_now;
            // where the screen will be in a moment
            o.view.x += a_vx * 0.03f, o.view.y += a_vy * 0.03f;
            const float more = (1.12f + std::min(std::hypot(a_vx, a_vy) * a_now.Scale() / a_now.height * 0.06f, 0.3f)) * std::clamp(a_goal.range / a_now.range, 1.0f, 1.12f);
            o.view.range *= more, o.view.width *= more, o.view.height *= more;
            Project(o);
            {
                std::scoped_lock guard(chooseLock);
                chosen.reset();
                asked = std::move(o);
            }
            chooseWake.notify_one();
            job.waiting = true;
        }

        // what has been chosen meanwhile taken over; a_wait: until it is there
        bool Take(bool a_wait)
        {
            if (!job.waiting) return false;
            std::unique_lock guard(chooseLock);
            if (a_wait) chooseDone.wait_for(guard, std::chrono::milliseconds(1000), [] { return chosen.has_value(); });
            if (!chosen) return false;
            auto next = std::move(*chosen);
            chosen.reset();
            job.waiting = false;
            if (job.fresh && job.list.drawSun && !next.drawSun && next.sun.world == job.list.sun.world) next.drawSun = true, next.shadows = std::move(job.list.shadows);  // (never drawn: still to be)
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
        const auto on = w ? w->Of(a_x, a_y) : nullptr;
        if (!on) return a_z;
        const float ground = on->Ground(a_x, a_y);
        if (a_z < ground - 100.0f) return ground;
        if (a_z < ground + 150.0f) return a_z;
        const auto [it, first] = w->stands.try_emplace({ a_x, a_y, a_z }, a_z);
        if (first) if (const float top = Top(*on, a_x, a_y, a_z - 150.0f); a_z > top + 150.0f) it->second = top;  // (under a roof, on a cliff: as it is)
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

    void* Frame(ID3D11Device* d, ID3D11DeviceContext* c, const View& a_now, const View& a_goal, float a_vx, float a_vy, const Look& a_look)
    {
        const auto start = Clock::now();
        const auto w = Current();
        if (!w || a_now.width < 16.0f || a_now.height < 16.0f || !Init(d)) return nullptr;
        Collect(c);
        const UINT wanted = a_now.width * a_now.height > 5.0e6f ? 2 : 4;
        UINT       quality = 0;
        const UINT samples = a_look.smooth && SUCCEEDED(d->CheckMultisampleQualityLevels(DXGI_FORMAT_R8G8B8A8_UNORM, wanted, &quality)) && quality ? wanted : 1;
        if (!Targets(d, static_cast<int>(a_now.width), static_cast<int>(a_now.height), samples) || !SunMap(d)) {
            logger::error("render: no room for a picture of {} x {}", a_now.width, a_now.height);
            r.ready = false;
            return nullptr;
        }
        // the list: of this world and look, all over the screen, for about this size; else the next one is waited for
        Take(false);
        const auto  same = [&] { return job.list.order.world == w && job.list.order.look == a_look; };
        const auto  does = [&] { return same() && Spare(a_now) >= 0.0f && std::abs(job.list.order.view.Scale() / a_now.Scale() - 1.0f) < 0.12f; };
        const auto  ask = [&] { Ask(w, a_now, a_goal, a_vx, a_vy, a_look); };
        for (int i = 0; i < 3 && !does(); ++i) {
            if (!job.waiting) ask();
            Take(true);
        }
        if (!same()) return nullptr;
        if (!job.waiting && (!SameWay(job.list.order.view, a_now) || !SameSize(job.list.order.view, a_now) || Spare(a_now) < a_now.height * 0.03f)) ask();
        const auto& p = picture;
        if (!job.fresh && p.world == w->id && p.look == a_look && SameWay(p.view, a_now) && p.view.range == a_now.range && p.view.x == a_now.x && p.view.y == a_now.y && p.view.z == a_now.z) return p.srv.Get();
        if (job.fresh && (!Room(d, thingsIn, job.list.things.data.size()) || !Room(d, shadowsIn, job.list.shadows.data.size()))) return nullptr;
        job.order.world = w, job.order.view = a_now, job.order.look = a_look;
        Project(job.order);
        Query* q = nullptr;
        for (auto& each : queries) if (!each.pending) q = &each;
        if (q && !q->to) {
            const D3D11_QUERY_DESC clock{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 }, stamp{ D3D11_QUERY_TIMESTAMP, 0 };
            if (FAILED(d->CreateQuery(&clock, &q->clock)) || FAILED(d->CreateQuery(&stamp, &q->from)) || FAILED(d->CreateQuery(&stamp, &q->to))) *q = {}, q = nullptr;
        }
        if (q) c->Begin(q->clock.Get()), c->End(q->from.Get());
        Draw(d, c);
        if (q) c->End(q->to.Get()), c->End(q->clock.Get()), q->pending = true;
        job.order.world.reset();
        stats.cpuMs = static_cast<float>(MsSince(start));
        return p.srv.Get();
    }

    void Rest(bool a_all)
    {
        if (!a_all) return;
        if (job.waiting) {
            std::unique_lock guard(chooseLock);
            if (!chooseDone.wait_for(guard, std::chrono::milliseconds(200), [] { return chosen.has_value(); })) return;
            chosen.reset();
        }
        job = {};
        target = {}, picture = {};
        thingsIn = shadowsIn = {};
        r.sunDsv.Reset(), r.sunSrv.Reset();
        std::scoped_lock guard(chooseLock);
        lastSun = {};
    }

    Stats Told() { return stats; }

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
        if (target.rtv) told.screens = static_cast<std::size_t>(target.width) * static_cast<std::size_t>(target.height) * (8 * std::max(target.samples, 1u) + 8 + 4);  // colour and depth a sample, the roads, the picture itself
        if (r.sunSrv) told.screens += static_cast<std::size_t>(kSunSize) * kSunSize * 2;
        told.screens += (thingsIn.room + shadowsIn.room) * sizeof(Instance);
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
