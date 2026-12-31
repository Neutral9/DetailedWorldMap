#include "Markers.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>

namespace Markers
{
    using namespace GameFiles;

    namespace
    {
        // as the map menu's exports are called, in the order of RE::MARKER_TYPE
        constexpr const char* kNames[kGame]{ "", "City", "Town", "Settlement", "Cave", "Camp", "Fort", "NordicRuin", "Dwemer", "Shipwreck", "Grove", "Landmark", "Dragonlair", "Farm", "WoodMill", "Mine", "ImperialCamp",
            "StormcloakCamp", "Doomstone", "WheatMill", "Smelter", "Stable", "ImperialTower", "Clearing", "Pass", "Altar", "Rock", "Lighthouse", "OrcStronghold", "GiantCamp", "Shack", "NordicTower", "NordicDwelling",
            "Docks", "Shrine", "RiftenCastle", "RiftenCapitol", "WindhelmCastle", "WindhelmCapitol", "WhiterunCastle", "WhiterunCapitol", "SolitudeCastle", "SolitudeCapitol", "MarkarthCastle", "MarkarthCapitol",
            "WinterholdCastle", "WinterholdCapitol", "MorthalCastle", "MorthalCapitol", "FalkreathCastle", "FalkreathCapitol", "DawnstarCastle", "DawnstarCapitol", "DLC02MiraakTemple", "DLC02RavenRock",
            "DLC02StandingStones", "DLC02TelvanniTower", "DLC02ToSkyrim", "DLC02ToSolstheim", "DLC02CastleKarstaag" };

        struct Matrix
        {
            float a = 1, b = 0, c = 0, d = 1, x = 0, y = 0;  // x' = a x + c y + x, y' = b x + d y + y
            Matrix operator*(const Matrix& o) const { return { a * o.a + c * o.b, b * o.a + d * o.b, a * o.c + c * o.d, b * o.c + d * o.d, a * o.x + c * o.y + x, b * o.x + d * o.y + y }; }
        };

        struct Edge { float x0, y0, x1, y1; };
        struct Area { float color[4]; std::vector<Edge> edges; };  // what lies inside its edges, even and odd

        // reads bits, from the highest of each byte
        struct Bits
        {
            const u8 *p, *end;
            int       at = 0;
            u32       U(int a_n)
            {
                u32 v = 0;
                for (; a_n > 0; --a_n) {
                    v = v << 1 | (p < end ? (*p >> (7 - at)) & 1u : 0u);
                    if (++at == 8) at = 0, ++p;
                }
                return v;
            }
            i32  S(int a_n) { const u32 v = U(a_n); return a_n > 0 && a_n < 32 && (v >> (a_n - 1) & 1) ? static_cast<i32>(v | ~0u << a_n) : static_cast<i32>(v); }
            void Align() { if (at) at = 0, ++p; }
            u32  Byte() { Align(); return p < end ? *p++ : 0u; }
            u32  Word() { const u32 l = Byte(); return l | Byte() << 8; }
            void Rect() { Align(); const int n = static_cast<int>(U(5)); U(n), U(n), U(n), U(n); Align(); }
            Matrix Move()
            {
                Matrix m;
                Align();
                if (U(1)) { const int n = static_cast<int>(U(5)); m.a = static_cast<float>(S(n)) / 65536, m.d = static_cast<float>(S(n)) / 65536; }
                if (U(1)) { const int n = static_cast<int>(U(5)); m.b = static_cast<float>(S(n)) / 65536, m.c = static_cast<float>(S(n)) / 65536; }
                const int n = static_cast<int>(U(5));
                m.x = static_cast<float>(S(n)), m.y = static_cast<float>(S(n));
                Align();
                return m;
            }
        };

        struct Tag { int code; const u8 *p, *end; };

        std::vector<Tag> Tags(const u8* p, const u8* a_end)
        {
            std::vector<Tag> out;
            while (a_end - p >= 2) {
                const u32   h = p[0] | p[1] << 8;
                std::size_t n = h & 63;
                p += 2;
                if (n == 63) {
                    if (a_end - p < 4) break;
                    u32 l;
                    std::memcpy(&l, p, 4);
                    n = l, p += 4;
                }
                if (n > static_cast<std::size_t>(a_end - p)) break;
                out.push_back({ static_cast<int>(h >> 6), p, p + n });
                p += n;
                if (h >> 6 == 0) break;
            }
            return out;
        }

        struct Movie
        {
            std::map<u32, Tag> things;
            struct Fill { float color[4]; };

            static std::vector<Fill> Fills(Bits& b, int a_version)
            {
                std::vector<Fill> out;
                u32               n = b.Byte();
                if (n == 255 && a_version >= 2) n = b.Word();
                const auto color = [&](float (&c)[4]) { for (int i = 0; i < (a_version >= 3 ? 4 : 3); ++i) c[i] = static_cast<float>(b.Byte()) / 255; if (a_version < 3) c[3] = 1; };
                for (u32 i = 0; i < n && b.p < b.end; ++i) {
                    Fill      f{};
                    const u32 type = b.Byte();
                    if (type == 0) {
                        color(f.color);
                    } else if (type == 0x10 || type == 0x12 || type == 0x13) {  // shades: their middle one
                        b.Move();
                        const u32 k = b.Byte() & 15;
                        for (u32 j = 0; j < k; ++j) {
                            float c[4];
                            b.Byte(), color(c);
                            for (int q = 0; q < 4; ++q) f.color[q] += c[q] / static_cast<float>(k);
                        }
                        if (type == 0x13) b.Word();
                    } else {
                        b.Word(), b.Move();
                    }
                    out.push_back(f);
                }
                return out;
            }

            static void Lines(Bits& b, int a_version)
            {
                u32 n = b.Byte();
                if (n == 255) n = b.Word();
                for (u32 i = 0; i < n && b.p < b.end; ++i) {
                    b.Word();
                    if (a_version < 4) {
                        for (int j = 0; j < (a_version >= 3 ? 4 : 3); ++j) b.Byte();
                        continue;
                    }
                    const u32 flags = b.Word();
                    if ((flags & 0x30) == 0x20) b.Word();
                    if (flags & 8) { b.p -= 0; Bits one{ b.p, b.end }; const u32 type = one.Byte(); b.Byte(); if (type == 0) for (int j = 0; j < 4; ++j) b.Byte(); } else for (int j = 0; j < 4; ++j) b.Byte();
                }
            }

            void Shape(const Tag& a_tag, int a_version, const Matrix& a_at, float a_alpha, std::vector<Area>& a_out) const
            {
                Bits b{ a_tag.p, a_tag.end };
                b.Word();
                b.Rect();
                if (a_version == 4) b.Rect(), b.Byte();
                auto fills = Fills(b, a_version);
                Lines(b, a_version);
                std::vector<std::vector<Edge>> edges(fills.size() + 1);
                const auto done = [&] {
                    for (std::size_t i = 1; i < edges.size(); ++i) {
                        if (edges[i].empty() || fills[i - 1].color[3] <= 0) continue;
                        Area a;
                        std::copy(std::begin(fills[i - 1].color), std::end(fills[i - 1].color), a.color);
                        a.color[3] *= a_alpha;
                        a.edges = std::move(edges[i]);
                        a_out.push_back(std::move(a));
                    }
                };
                int   fb = static_cast<int>(b.U(4)), lb = static_cast<int>(b.U(4));
                u32   f0 = 0, f1 = 0;
                float x = 0, y = 0;
                const auto line = [&](float x1, float y1) {
                    if (f0 != f1) {
                        const Edge e{ a_at.a * x + a_at.c * y + a_at.x, a_at.b * x + a_at.d * y + a_at.y, a_at.a * x1 + a_at.c * y1 + a_at.x, a_at.b * x1 + a_at.d * y1 + a_at.y };
                        for (const u32 f : { f0, f1 }) if (f > 0 && f < edges.size()) edges[f].push_back(e);
                    }
                    x = x1, y = y1;
                };
                while (b.p < b.end) {
                    if (b.U(1)) {
                        const bool straight = b.U(1);
                        const int  n = static_cast<int>(b.U(4)) + 2;
                        if (straight) {
                            float dx = 0, dy = 0;
                            if (b.U(1)) dx = static_cast<float>(b.S(n)), dy = static_cast<float>(b.S(n));
                            else if (b.U(1)) dy = static_cast<float>(b.S(n));
                            else dx = static_cast<float>(b.S(n));
                            line(x + dx, y + dy);
                        } else {
                            const float x0 = x, y0 = y, cx = x + static_cast<float>(b.S(n)), cy = y + static_cast<float>(b.S(n)), ax = cx + static_cast<float>(b.S(n)), ay = cy + static_cast<float>(b.S(n));
                            for (int i = 1; i <= 8; ++i) {
                                const float t = static_cast<float>(i) / 8, s = 1 - t;
                                line(s * s * x0 + 2 * s * t * cx + t * t * ax, s * s * y0 + 2 * s * t * cy + t * t * ay);
                            }
                        }
                        continue;
                    }
                    const u32 flags = b.U(5);
                    if (!flags) break;
                    if (flags & 1) { const int n = static_cast<int>(b.U(5)); x = static_cast<float>(b.S(n)), y = static_cast<float>(b.S(n)); }
                    if (flags & 2) f0 = b.U(fb);
                    if (flags & 4) f1 = b.U(fb);
                    if (flags & 8) b.U(lb);
                    if (flags & 16) {
                        done();
                        fills = Fills(b, a_version);
                        Lines(b, a_version);
                        b.Align();
                        edges.assign(fills.size() + 1, {});
                        fb = static_cast<int>(b.U(4)), lb = static_cast<int>(b.U(4));
                    }
                }
                done();
            }

            void Put(u32 a_id, const Matrix& a_at, float a_alpha, int a_deep, std::vector<Area>& a_out) const
            {
                const auto it = things.find(a_id);
                if (it == things.end() || a_deep > 8) return;
                const auto& t = it->second;
                if (t.code == 2 || t.code == 22 || t.code == 32 || t.code == 83) {
                    Shape(t, t.code == 2 ? 1 : t.code == 22 ? 2 : t.code == 32 ? 3 : 4, a_at, a_alpha, a_out);
                    return;
                }
                if (t.code != 39 || t.end - t.p < 4) return;
                struct On { u32 id; Matrix at; float alpha; };
                std::map<u32, On> on;  // by its depth; the first frame alone
                for (const auto& s : Tags(t.p + 4, t.end)) {
                    if (s.code == 1) break;
                    if (s.code != 26 && s.code != 70) continue;
                    Bits      b{ s.p, s.end };
                    const u32 flags = b.Byte(), more = s.code == 70 ? b.Byte() : 0;
                    const u32 depth = b.Word();
                    if (more & 8 || (more & 16 && flags & 2)) continue;
                    auto& o = on.try_emplace(depth, On{ 0, {}, 1 }).first->second;
                    if (flags & 2) o.id = b.Word();
                    if (flags & 4) o.at = b.Move();
                    if (flags & 8) {
                        b.Align();
                        const bool add = b.U(1), times = b.U(1);
                        const int  n = static_cast<int>(b.U(4));
                        if (times) b.S(n), b.S(n), b.S(n), o.alpha = std::clamp(static_cast<float>(b.S(n)) / 256, 0.0f, 1.0f);
                        if (add) b.S(n), b.S(n), b.S(n), o.alpha = std::clamp(o.alpha + static_cast<float>(b.S(n)) / 255, 0.0f, 1.0f);
                    }
                }
                for (const auto& [depth, o] : on) if (o.id && o.alpha > 0) Put(o.id, a_at * o.at, a_alpha * o.alpha, a_deep + 1, a_out);
            }
        };

        // the areas one over another into a square of the picture
        void Paint(const std::vector<Area>& a_areas, const float (&a_box)[4], u32* a_to, int a_row)
        {
            constexpr int   kInside = kCell - 6, kFine = 4;
            const float     wide = a_box[2] - a_box[0], high = a_box[3] - a_box[1], scale = kInside / std::max(wide, high);
            const float     ox = (kCell - wide * scale) / 2 - a_box[0] * scale, oy = (kCell - high * scale) / 2 - a_box[1] * scale;
            std::vector<float> sum(kCell * kCell * 4), cover(kCell);  // premultiplied
            std::vector<float> xs;
            for (const auto& area : a_areas) {
                for (int y = 0; y < kCell; ++y) {
                    std::ranges::fill(cover, 0.0f);
                    for (int s = 0; s < kFine; ++s) {
                        const float at = static_cast<float>(y) + (static_cast<float>(s) + 0.5f) / kFine;
                        xs.clear();
                        for (const auto& e : area.edges) {
                            const float y0 = e.y0 * scale + oy, y1 = e.y1 * scale + oy;
                            if ((y0 <= at) != (y1 <= at)) xs.push_back((e.x0 + (e.x1 - e.x0) * (at - y0) / (y1 - y0)) * scale + ox);
                        }
                        std::ranges::sort(xs);
                        for (std::size_t i = 0; i + 1 < xs.size(); i += 2) {
                            const float l = std::clamp(xs[i], 0.0f, static_cast<float>(kCell)), r = std::clamp(xs[i + 1], 0.0f, static_cast<float>(kCell));
                            for (int x = static_cast<int>(l); x < std::min(static_cast<int>(std::ceil(r)), kCell); ++x) cover[static_cast<std::size_t>(x)] += std::max(std::min(r, static_cast<float>(x + 1)) - std::max(l, static_cast<float>(x)), 0.0f) / kFine;
                        }
                    }
                    for (int x = 0; x < kCell; ++x) {
                        const float a = std::min(cover[static_cast<std::size_t>(x)], 1.0f) * (area.color[3] > 0.2f ? 1.0f : area.color[3]);  // solid: how much shows through is a setting of its own
                        auto*       to = &sum[static_cast<std::size_t>((y * kCell + x) * 4)];
                        for (int c = 0; c < 3; ++c) to[c] = to[c] * (1 - a) + area.color[c] * a;
                        to[3] = to[3] * (1 - a) + a;
                    }
                }
            }
            for (int y = 0; y < kCell; ++y) {
                for (int x = 0; x < kCell; ++x) {
                    const auto* f = &sum[static_cast<std::size_t>((y * kCell + x) * 4)];
                    u32         v = static_cast<u32>(f[3] * 255 + 0.5f) << 24;
                    for (int c = 0; c < 3; ++c) v |= static_cast<u32>(f[3] > 0 ? std::min(f[c] / f[3], 1.0f) * 255 + 0.5f : 0.0f) << (c * 8);
                    a_to[y * a_row + x] = v;
                }
            }
        }
    }

    namespace
    {
        bool Open(const Bytes& a_swf, Bytes& body, Movie& movie, std::map<std::string, u32>& names)
        {
        if (a_swf.size() < 12) return false;
        u32 whole;
        std::memcpy(&whole, &a_swf[4], 4);
        if (a_swf[0] == 'C') {
            if (whole < 12 || whole > (64u << 20) || !Inflate(&a_swf[8], a_swf.size() - 8, body, whole - 8)) return false;
        } else if (a_swf[0] == 'F' || a_swf[0] == 'G') {
            body.assign(a_swf.begin() + 8, a_swf.end());
        } else {
            return false;
        }
        const std::size_t head = (5 + (body[0] >> 3) * 4 + 7) / 8 + 4u;
        if (head >= body.size()) return false;
        for (const auto& t : Tags(body.data() + head, body.data() + body.size())) {
            Bits b{ t.p, t.end };
            if (t.code == 2 || t.code == 22 || t.code == 32 || t.code == 83 || t.code == 39) {
                movie.things[b.Word()] = t;
            } else if (t.code == 56) {
                for (u32 n = b.Word(); n > 0 && b.p < b.end; --n) {
                    const u32   id = b.Word();
                    std::string name;
                    while (b.p < b.end) { const auto c = static_cast<char>(b.Byte()); if (!c) break; name += c; }
                    names[Low(name)] = id;
                }
            }
        }
        return true;
        }
    }

    void Skyui(const Bytes& a_swf, std::vector<Extra>& a_extra)
    {
        for (int i = 1; i < kGame; ++i) a_extra.push_back({ i, &a_swf, std::format("#{}", i), std::format("#u{}", i), 0.0f });
    }

    bool Draw(const Bytes& a_swf, const std::vector<Extra>& a_extra, Sheet& a_out)
    {
        struct Found { int type, known; std::vector<Area> areas; float box[4]; float scale = 1.0f; };
        std::vector<Found> found;
        const auto         take = [&](Movie& a_movie, const std::map<std::string, u32>& a_names, int a_type, int a_known, const std::string& a_name, float a_scale = 1.0f) {
            const auto it = a_names.find(a_name);
            if (it == a_names.end()) return;
            Found f{ a_type, a_known, {}, { FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX }, a_scale };
            a_movie.Put(it->second, {}, 1, 0, f.areas);
            for (const auto& a : f.areas) for (const auto& e : a.edges) f.box[0] = std::min({ f.box[0], e.x0, e.x1 }), f.box[1] = std::min({ f.box[1], e.y0, e.y1 }), f.box[2] = std::max({ f.box[2], e.x0, e.x1 }), f.box[3] = std::max({ f.box[3], e.y0, e.y1 });
            if (f.box[2] - f.box[0] > 1 && f.box[3] - f.box[1] > 1) found.push_back(std::move(f));
        };
        {
            Bytes                      body;
            Movie                      movie;
            std::map<std::string, u32> names;
            if (!Open(a_swf, body, movie, names)) return false;
            for (int i = 1; i < kGame; ++i) for (int known = 0; known < 2; ++known) take(movie, names, i, known, Low(kNames[i]) + (known ? "marker" : "markerundiscovered"));
        }
        if (found.empty()) return false;
        {
            // a file at a time, whatever order they are asked for in
            std::vector<const Extra*> by;
            for (const auto& e : a_extra) if (e.swf && e.type > 0 && e.type < kTypes) by.push_back(&e);
            std::ranges::stable_sort(by, {}, [](const Extra* e) { return e->swf; });
            for (std::size_t i = 0; i < by.size();) {
                Bytes                      body;
                Movie                      movie;
                std::map<std::string, u32> names;
                const auto*                swf = by[i]->swf;
                const bool                 good = Open(*swf, body, movie, names);
                // SkyUI's: one sprite, a frame an icon by the marker's number, the undiscovered after the frame called so
                if (const auto art = good ? names.find("mapmarkerart") : names.end(); art != names.end()) {
                    const auto               t = movie.things[art->second];
                    int                      frame = 0, second = -1;
                    std::map<int, u32>       put;
                    for (const auto& in : Tags(t.p + 4, t.end)) {
                        Bits b{ in.p, in.end };
                        if (in.code == 1) ++frame;
                        else if (in.code == 43 && in.end - in.p >= 12 && std::memcmp(in.p, "Undiscovered", 12) == 0) second = frame;
                        else if (in.code == 26) { const auto flags = b.Byte(); b.Word(); if (flags & 2) put[frame] = b.Word(); }
                    }
                    for (const auto& [at, id] : put) {
                        if (at > 0 && at < kGame && (second < 0 || at < second)) names[std::format("#{}", at)] = id;
                        else if (second >= 0 && at > second && at - second < kGame) names[std::format("#u{}", at - second)] = id;
                    }
                }
                for (; i < by.size() && by[i]->swf == swf; ++i) if (good) take(movie, names, by[i]->type, 0, Low(by[i]->unknown), by[i]->scale), take(movie, names, by[i]->type, 1, Low(by[i]->known), by[i]->scale);
            }
        }
        const int kAcross = found.size() > 200 ? 24 : 12;
        a_out = {};
        a_out.width = kAcross * kCell, a_out.height = (static_cast<int>(found.size()) + kAcross - 1) / kAcross * kCell;
        a_out.pixels.assign(static_cast<std::size_t>(a_out.width) * static_cast<std::size_t>(a_out.height), 0);
        for (std::size_t n = 0; n < found.size(); ++n) {
            const auto& f = found[n];
            const int   x = static_cast<int>(n) % kAcross * kCell, y = static_cast<int>(n) / kAcross * kCell;
            Paint(f.areas, f.box, &a_out.pixels[static_cast<std::size_t>(y * a_out.width + x)], a_out.width);
            // one size for all, whatever their mods make of it: each fills the same square, those that fill it to the corners a bit less
            const float wide = f.box[2] - f.box[0], high = f.box[3] - f.box[1], full = std::min(wide, high) / std::max({ wide, high, 0.001f }), size = 1.0f - 0.35f * std::max(full - 0.65f, 0.0f);
            a_out.icons[static_cast<std::size_t>(f.type)][static_cast<std::size_t>(f.known)] = { static_cast<float>(x) / static_cast<float>(a_out.width), static_cast<float>(y) / static_cast<float>(a_out.height), static_cast<float>(x + kCell) / static_cast<float>(a_out.width), static_cast<float>(y + kCell) / static_cast<float>(a_out.height), size };
        }
        return true;
    }
}
