#include "Shapes.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <functional>
#include <set>

namespace Shapes
{
X operator*(const X& a, const X& b) { X o; o.s = a.s * b.s; for (int i = 0; i < 3; ++i) { for (int j = 0; j < 3; ++j) { o.r[i * 3 + j] = 0; for (int k = 0; k < 3; ++k) o.r[i * 3 + j] += a.r[i * 3 + k] * b.r[k * 3 + j]; } o.t[i] = a.t[i]; for (int k = 0; k < 3; ++k) o.t[i] += a.s * a.r[i * 3 + k] * b.t[k]; } return o; }

bool Has(const std::string& s, std::initializer_list<const char*> w) { for (auto x : w) if (s.find(x) != std::string::npos) return true; return false; }
namespace {
struct Rd { const u8 *p, *e; bool bad = false; template <class T> T g() { T t{}; if (p + sizeof(T) > e) { bad = true; p = e; return t; } memcpy(&t, p, sizeof(T)); p += sizeof(T); return t; } void skip(size_t n) { if (n > (size_t)(e - p)) { bad = true; p = e; } else p += n; } };


int Material(const std::string& path) {
    auto file = path.substr(path.find_last_of('\\') == std::string::npos ? 0 : path.find_last_of('\\') + 1);
    if (Has(file, { "snow", "icicle", "glacier", "iceberg", "ice0", "ice." })) return 8; if (Has(file, { "bark", "trunk", "stump" })) return 9; if (Has(file, { "roof", "thatch", "shingle", "slate", "hay", "straw" })) return 2;
    if (Has(file, { "iron", "metal", "steel", "bronze", "copper", "gold", "silver", "dwemer", "dwarven", "chain", "anvil" })) return 3; if (Has(file, { "banner", "tapestry", "cloth", "fabric", "rug", "carpet", "tent", "leather", "fur", "linen", "curtain" })) return 7;
    if (Has(file, { "wood", "plank", "siding", "beam", "timber", "lumber", "logs", "logdetail", "barrel", "crate", "lattice", "door", "fence", "table", "chair", "bench", "chest", "shelf", "boat", "ship", "cart", "bridge", "post", "stall" })) return 1;
    if (Has(file, { "dirt", "mud", "moss", "grass", "root", "field", "soil", "sand" })) return 6; if (Has(file, { "stone", "brick", "tile", "marble", "cobble", "wall", "floor", "road", "pave", "pillar", "column", "colm", "arch", "stucco", "plaster", "mortar" })) return 4;
    if (Has(file, { "rock", "mountain", "cliff", "boulder", "slab", "cave" }) || path.find("landscape\\mountains") != std::string::npos) return 5; return Has(path, { "architecture", "dungeons" }) ? 4 : 0;
}

}
// a dead tree or shrub, its wood and its twigs in one shape (the Soul Cairn's): the wood is solid, the twigs are cards. Where there
// is wood it is left alone; a shrub of nothing but cards gives its bushes, each a crown of its own
std::vector<Part> Apart(const Part& p) {
    std::map<std::array<float, 3>, u32> same; std::vector<u32> to(p.v.size() / 3), up; std::vector<std::array<float, 3>> at;
    for (size_t k = 0; k < to.size(); ++k) { const std::array<float, 3> q{ p.v[k * 3], p.v[k * 3 + 1], p.v[k * 3 + 2] }; auto [e, fresh] = same.try_emplace(q, (u32)up.size()); if (fresh) up.push_back((u32)up.size()), at.push_back(q); to[k] = e->second; }
    auto top = [&](u32 x) { while (up[x] != x) x = up[x] = up[up[x]]; return x; };
    for (size_t t = 0; t < p.i.size(); t += 3) for (int j = 1; j < 3; ++j) up[top(to[p.i[t]])] = top(to[p.i[t + j]]);
    struct Piece { std::vector<u32> i; std::map<std::pair<u32, u32>, int> edges; float x = 0, y = 0; }; std::map<u32, Piece> pieces;
    for (size_t t = 0; t < p.i.size(); t += 3) { auto& q = pieces[top(to[p.i[t]])]; for (int j = 0; j < 3; ++j) { const u32 a = to[p.i[t + j]], b = to[p.i[t + (j + 1) % 3]]; ++q.edges[{ std::min(a, b), std::max(a, b) }]; q.i.push_back(p.i[t + j]); q.x += at[a][0]; q.y += at[a][1]; } }
    auto take = [&](Part& o, const Piece& q) { for (const u32 k : q.i) { o.i.push_back((u32)(o.v.size() / 3)); o.v.insert(o.v.end(), &p.v[k * 3], &p.v[k * 3] + 3); } };
    Part none = p; none.v.clear(); none.i.clear(); Part wood = none; std::vector<const Piece*> cards;
    for (auto& [k, q] : pieces) { q.x /= q.i.size(), q.y /= q.i.size(); size_t open = 0; for (auto& e : q.edges) open += e.second == 1; if (open * 4 > q.edges.size()) cards.push_back(&q); else take(wood, q); }
    if (wood.i.size() * 4 > p.i.size()) return { std::move(wood) };
    struct Bush { float x, y; Part part; }; std::vector<Bush> bushes; constexpr float kWide = 170; none.leaf = 3; none.tint = 4 | p.tint << 4;
    for (auto* q : cards) { Bush* best = nullptr; float d = kWide; for (auto& b : bushes) if (const float e = hypotf(b.x - q->x, b.y - q->y); e < d) d = e, best = &b; if (!best) best = &bushes.emplace_back(Bush{ q->x, q->y, none }); take(best->part, *q); }
    std::vector<Part> out; for (auto& b : bushes) out.push_back(std::move(b.part)); return out;
}

void Read(Model& m, const Bytes& b) {
    const u8* nl = (const u8*)memchr(b.data(), '\n', std::min<size_t>(b.size(), 200)); if (!nl) return; Rd r{ nl + 1, b.data() + b.size() };
    r.g<u32>(); r.g<u8>(); r.g<u32>(); u32 nb = r.g<u32>(), bs = r.g<u32>(); for (int i = 0; i < 3; ++i) r.skip(r.g<u8>());
    std::vector<std::string> T(r.g<u16>()); auto str = [&] { u32 l = r.g<u32>(); std::string s; if (l < 100000 && r.p + l <= r.e) s.assign((const char*)r.p, l); r.skip(l); return s; }; for (auto& t : T) t = str();
    if (nb > 100000) return; std::vector<u16> ti(nb); for (auto& t : ti) t = r.g<u16>(); std::vector<u32> sz(nb); for (auto& s : sz) s = r.g<u32>(); u32 ns = r.g<u32>(); r.g<u32>(); if (ns > 100000) return; std::vector<std::string> S(ns); for (auto& s : S) s = str(); r.skip(4 * (size_t)r.g<u32>());
    std::vector<const u8*> at(nb); for (u32 i = 0; i < nb; ++i) { at[i] = r.p; r.skip(sz[i]); } if (r.bad || !nb) return;
    auto type = [&](int i) -> const std::string& { static const std::string none; return i < 0 || i >= (int)nb ? none : T[ti[i] & 0x7fff]; }; auto rd = [&](int i) { return Rd{ at[i], at[i] + sz[i] }; };
    struct AV { int name; u32 flags; X x; }; auto av = [&](Rd& q) { AV a; a.name = q.g<int>(); q.skip(4 * (size_t)q.g<u32>()); q.g<int>(); a.flags = q.g<u32>(); for (auto& t : a.x.t) t = q.g<float>(); for (auto& t : a.x.r) t = q.g<float>(); a.x.s = q.g<float>(); q.g<int>(); return a; };
    std::vector<X> world(nb); const bool byPlant = Has(m.path, { "tree", "plant", "shrub", "bush", "fern", "grass", "foliage" });
    struct Todo { int i; X x; int depth; }; std::vector<Todo> shapes;
    std::function<void(int, X, int)> walk = [&](int i, X up, int d) {
        if (i < 0 || i >= (int)nb || d > 60) return; auto& t = type(i); const bool shape = t == "BSTriShape" || t == "BSSubIndexTriShape" || t == "BSMeshLODTriShape" || t == "BSLODTriShape" || t == "NiTriShape" || t == "NiTriStrips" || t == "BSDynamicTriShape";
        if (!shape && t.find("Node") == std::string::npos && t != "BSDamageStage" && t != "BSMasterParticleSystem") { return; }
        auto q = rd(i); auto a = av(q); auto n = Low(a.name >= 0 && a.name < (int)S.size() ? S[a.name] : ""); if ((a.flags & 1) || n.starts_with("doortoblack") || n.starts_with("editormarker") || n.find("blackplane") != std::string::npos) return; const X w = up * a.x; world[i] = w;
        if (shape) { shapes.push_back({ i, w, d }); return; }
        std::vector<int> kids(std::min<u32>(q.g<u32>(), 10000)); for (auto& k : kids) k = q.g<int>(); int only = -1; if (t == "NiSwitchNode" || t == "NiLODNode") { q.skip(4 * (size_t)q.g<u32>()); q.g<u16>(); only = (int)q.g<u32>(); if (t == "NiLODNode") only = 0; }
        for (int k = 0; k < (int)kids.size(); ++k) if (only < 0 || k == only) walk(kids[k], w, d + 1);
    };
    walk(0, X{}, 0); // the root's own transform is replaced by the reference's
    { auto q = rd(0); if (type(0).find("Node") != std::string::npos) { auto a = av(q); X inv; inv.s = 1 / a.x.s; for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) inv.r[i * 3 + j] = a.x.r[j * 3 + i]; for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) inv.t[i] -= inv.s * inv.r[i * 3 + j] * a.x.t[j]; for (auto& s : shapes) s.x = inv * s.x; for (auto& w : world) w = inv * w; } }
    float lo[3]{ FLT_MAX, FLT_MAX, FLT_MAX }, hi[3]{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
    for (auto& s : shapes) {
        auto& t = type(s.i); if (t == "BSDynamicTriShape" || t[0] == 'N' || t == "BSLODTriShape") { continue; }
        auto q = rd(s.i); auto a = av(q); float c[3], rad; for (auto& f : c) f = q.g<float>(); rad = q.g<float>(); int skin = q.g<int>(), sh = q.g<int>(), al = q.g<int>(); u64 vd = q.g<u64>(); u32 nt = bs >= 130 ? q.g<u32>() : q.g<u16>(), nv = q.g<u16>(), ds = q.g<u32>();
        const u8 *vp = q.p, *ip = nullptr; size_t st = (vd & 15) * 4; std::vector<u32> idx; X place = s.x;
        if (ds) { ip = vp + nv * st; if (ip + nt * 6 > q.e) continue; for (u32 k = 0; k < nt * 3; ++k) { u16 x; memcpy(&x, ip + k * 2, 2); idx.push_back(x); } }
        else if (skin >= 0 && skin < (int)nb) { // its vertices are the skin's
            auto k = rd(skin); int sd = k.g<int>(), sp = k.g<int>(); k.g<int>(); u32 bones = k.g<u32>(); int b0 = bones ? k.g<int>() : -1; if (sp < 0 || sp >= (int)nb || type(sp) != "NiSkinPartition") continue;
            auto g = rd(sp); u32 np = g.g<u32>(), dsz = g.g<u32>(), vs = g.g<u32>(); vd = g.g<u64>(); if (!dsz || !vs) continue; st = vs; nv = dsz / vs; vp = g.p; g.skip(dsz);
            for (u32 j = 0; j < np && !g.bad; ++j) { u32 pv = g.g<u16>(), pt = g.g<u16>(), pb = g.g<u16>(), ps = g.g<u16>(), pw = g.g<u16>(); g.skip(pb * 2); if (g.g<u8>()) g.skip(pv * 2); if (g.g<u8>()) g.skip((size_t)pv * pw * 4); size_t sl = 0; for (u32 z = 0; z < ps; ++z) sl += g.g<u16>(); if (g.g<u8>()) g.skip(ps ? sl * 2 : pt * 6); if (g.g<u8>()) g.skip((size_t)pv * pw); g.skip(2); g.skip(8); for (u32 z = 0; z < pt * 3; ++z) idx.push_back(g.g<u16>()); } if (g.bad) { continue; }
            if (sd >= 0 && sd < (int)nb && b0 >= 0 && b0 < (int)nb) { auto z = rd(sd); z.skip(52); z.g<u32>(); z.g<u8>(); X x; for (auto& f : x.r) f = z.g<float>(); for (auto& f : x.t) f = z.g<float>(); x.s = z.g<float>(); place = world[b0] * x; }
        } else continue;
        // the shader and the alpha
        if (sh < 0 || sh >= (int)nb) continue; auto& shn = type(sh); const bool lit = shn == "BSLightingShaderProperty"; bool water = shn == "BSWaterShaderProperty"; u32 f1 = 0, f2 = 0; std::string tex; { auto k = rd(sh); if (lit) k.g<u32>(); k.g<int>(); k.skip(4 * (size_t)k.g<u32>()); k.g<int>(); f1 = k.g<u32>(); f2 = k.g<u32>(); if (lit) { k.skip(16); int ts = k.g<int>(); if (ts >= 0 && ts < (int)nb && type(ts) == "BSShaderTextureSet") { auto z = rd(ts); if (z.g<u32>()) { u32 l = z.g<u32>(); if (l < 1000 && z.p + l <= z.e) tex = Low(std::string((const char*)z.p, l)); } } } }
        u16 af = 0; if (al >= 0 && al < (int)nb && type(al) == "NiAlphaProperty") { auto k = rd(al); k.g<int>(); k.skip(4 * (size_t)k.g<u32>()); k.g<int>(); af = k.g<u16>(); }
        const auto name = Low(a.name >= 0 && a.name < (int)S.size() ? S[a.name] : ""); if (auto w = m.swaps.find(name); w != m.swaps.end()) tex = w->second; const auto words = name + "|" + m.path;
        const bool kept = Has(words, { "wrstairswater01river01", "wrterwind01waterfall01", "wrgreathouseplatform01river01", "wrmainroadplainsriver01", "fxcreekflatlong01", "fxwaterfallbodyslope", "fxwaterfallbodytall" }); water = water || kept; if (!kept && Has(words, { "effects", "smoke", "fxsteam", "fxmist", "fxfog", "lightray", "godray", "lightbeam", "heatdistort" })) continue;
        if (!water && (!lit || (af & 1) || (f1 & 0x8000) || (f1 & 0x0C000000))) continue;
        if (!water && (af & 0x200) && Has(tex, { "landscape\\icefloes" })) continue; // (slush)
        bool mixed = false; Part p; p.tex = tex; p.kept = kept || water; p.kind = water ? 2 : 0; p.tint = water ? 0 : Material(tex);
        if (!water && (af & 0x200)) { const auto nt2 = name + "|" + tex; const int look = Has(nt2, { "bark", "trunk" }) ? -1 : Has(nt2, { "root", "leaf", "leaves", "moss", "ivy", "vines", "branch", "canopy", "needle", "fern", "grass", "hanging", "foliage", "shrub", "overgrowth" }) ? 1 : 0; const bool grows = byPlant || (f2 & 0x20000000);
            mixed = look < 0 && grows;
            if (look >= 0) p.leaf = (look ? 1 : 0) | (grows ? 2 : 0) | (Has(nt2 + "|" + m.path, { "moss", "ivy", "vines", "hanging", "root" }) ? 4 : 0); auto lw = tex + "|" + m.path; if (p.leaf) p.tint = (Has(lw, { "snow", "frost" }) ? 1 : Has(lw, { "aspen", "autumn", "fallforest" }) ? 2 : Has(lw, { "dead", "burnt", "dry" }) ? 3 : 0) | p.tint << 4; }
        if (st < 12) continue; bool good = true; p.v.resize(nv * 3);
        for (u32 k = 0; k < nv; ++k) { float v[3]; memcpy(v, vp + k * st, 12); for (int z = 0; z < 3; ++z) { p.v[k * 3 + z] = place.t[z] + place.s * (place.r[z * 3] * v[0] + place.r[z * 3 + 1] * v[1] + place.r[z * 3 + 2] * v[2]); good = good && std::isfinite(p.v[k * 3 + z]); } }
        for (auto x : idx) good = good && x < nv; if (!good || idx.empty()) { continue; } p.i = std::move(idx);
        const auto add = [&](Part p) {
            float l2[3]{ FLT_MAX, FLT_MAX, FLT_MAX }, h2[3]{ -FLT_MAX, -FLT_MAX, -FLT_MAX }; for (u32 k = 0; k < p.v.size(); ++k) { l2[k % 3] = std::min(l2[k % 3], p.v[k]); h2[k % 3] = std::max(h2[k % 3], p.v[k]); } float rr = 0; for (int z = 0; z < 3; ++z) { p.c[z] = (l2[z] + h2[z]) / 2; lo[z] = std::min(lo[z], l2[z]); hi[z] = std::max(hi[z], h2[z]); } for (u32 k = 0; k < p.v.size() / 3; ++k) rr = std::max(rr, hypotf(hypotf(p.v[k * 3] - p.c[0], p.v[k * 3 + 1] - p.c[1]), p.v[k * 3 + 2] - p.c[2])); p.radius = rr; m.parts.push_back(std::move(p));
        };
        if (mixed) { for (auto& each : Apart(p)) add(std::move(each)); } else add(std::move(p));
    }
    if (!m.parts.empty()) m.whole = .5f * hypotf(hypotf(hi[0] - lo[0], hi[1] - lo[1]), hi[2] - lo[2]);
}

Mesh Weld(const std::vector<float>& v, const std::vector<u32>& ix) { struct K { u32 a, b, c; bool operator==(const K&) const = default; }; struct H { size_t operator()(const K& k) const { return (k.a * 0x9E3779B1u) ^ (k.b * 0x85EBCA77u) ^ (k.c * 0xC2B2AE3Du); } }; std::unordered_map<K, u32, H> at; Mesh o; for (size_t t = 0; t + 2 < ix.size(); t += 3) { u32 n[3]; for (int k = 0; k < 3; ++k) { K q; memcpy(&q, &v[ix[t + k] * 3], 12); auto [e, fresh] = at.try_emplace(q, (u32)o.v.size() / 3); if (fresh) o.v.insert(o.v.end(), &v[ix[t + k] * 3], &v[ix[t + k] * 3] + 3); n[k] = e->second; } if (n[0] != n[1] && n[1] != n[2] && n[0] != n[2]) o.i.insert(o.i.end(), n, n + 3); } return o; }
// what lies within a square of a side of cell put together in one point; a triangle between the same three once
Mesh Coarse(const Mesh& s, float cell, bool thin) { std::vector<float> top; std::unordered_map<u64, u32> at; std::vector<u32> to(s.v.size() / 3); Mesh o; std::vector<int> n; for (size_t k = 0; k < to.size(); ++k) { u64 key = 0; for (int j = 0; j < 3; ++j) key = key << 21 | ((u64)(i64)floorf(s.v[k * 3 + j] / cell + .5f) & 0x1FFFFF); auto [e, fresh] = at.try_emplace(key, (u32)n.size()); if (fresh) n.push_back(0), o.v.insert(o.v.end(), 3, 0.f), top.push_back(-FLT_MAX); to[k] = e->second; top[to[k]] = std::max(top[to[k]], s.v[k * 3 + 2]); ++n[to[k]]; for (int j = 0; j < 3; ++j) o.v[to[k] * 3 + j] += s.v[k * 3 + j]; } for (size_t k = 0; k < n.size(); ++k) { for (int j = 0; j < 3; ++j) o.v[k * 3 + j] /= n[k]; if (thin) o.v[k * 3 + 2] = top[k]; } // (a floe: its top, or it would lie under the water)
    std::set<std::array<u32, 3>> had; for (size_t t = 0; t < s.i.size(); t += 3) { u32 a[3]{ to[s.i[t]], to[s.i[t + 1]], to[s.i[t + 2]] }; if (a[0] == a[1] || a[1] == a[2] || a[0] == a[2]) continue; std::array<u32, 3> k{ a[0], a[1], a[2] }; std::sort(k.begin(), k.end()); if (had.insert(k).second) o.i.insert(o.i.end(), a, a + 3); } return Weld(o.v, o.i); }
Look LookOf(const Mesh& m) { Look o; for (size_t t = 0; t + 2 < m.i.size(); t += 3) { const float *a = &m.v[m.i[t] * 3], *b = &m.v[m.i[t + 1] * 3], *c = &m.v[m.i[t + 2] * 3]; float u[3], w[3]; for (int k = 0; k < 3; ++k) u[k] = b[k] - a[k], w[k] = c[k] - a[k]; o.top += fabsf(u[0] * w[1] - u[1] * w[0]); o.side += hypotf(u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2]); } return o; }

    Mesh Far(const Mesh& p) { const int n = ((int)p.v.size() / 3 - 2) / 7; struct R { float x, y, z, w; }; std::vector<R> r; auto pt = [&](int k) { return &p.v[k * 3]; }; for (int i = 0; i < n; ++i) { R q{}; float l = 0; for (int k = 0; k < 7; ++k) { auto *a = pt(1 + i * 7 + k), *b = pt(1 + i * 7 + (k + 1) % 7); q.x += a[0] / 7; q.y += a[1] / 7; q.z += a[2] / 7; l += hypotf(a[0] - b[0], a[1] - b[1]); } q.w = l / 3.14159265f; r.push_back(q); }
        const float *lo = pt(0), *hi = pt((int)p.v.size() / 3 - 1); std::vector<R> all{ { lo[0], lo[1], lo[2], 0 } }; all.insert(all.end(), r.begin(), r.end()); all.push_back({ hi[0], hi[1], hi[2], 0 }); auto side = [](const std::vector<R>& q) { float s = 0; for (size_t k = 1; k < q.size(); ++k) s += (q[k].w + q[k - 1].w) / 2 * fabsf(q[k].z - q[k - 1].z); return s; };
        auto mean = [&](int a, int b) { R q{}; for (int k = a; k < b; ++k) q.x += r[k].x / (b - a), q.y += r[k].y / (b - a), q.w += r[k].w / (b - a); return q; }; R A = mean(0, std::max(1, n / 2)), B = mean(std::min(n - 1, n / 2), n); const float H = hi[2] - lo[2]; A.z = lo[2] + H * .1f; B.z = lo[2] + H * .7f; std::vector<R> f{ { A.x, A.y, lo[2], A.w * .8f }, A, B, all.back() }; const float s = side(all) / side(f);
        Mesh o; const float wide = s / (5 * 2 * sinf(3.14159265f / 5) / 3.14159265f); f.erase(f.begin() + 1); for (int i = 0; i < 2; ++i) for (int k = 0; k < 5; ++k) { const float a = 6.2831853f * (k + i * .5f) / 5; o.v.insert(o.v.end(), { f[i].x + cosf(a) * f[i].w * (i ? 1 : 1.12f) * wide, f[i].y + sinf(a) * f[i].w * (i ? 1 : 1.12f) * wide, f[i].z }); } o.v.insert(o.v.end(), { hi[0], hi[1], hi[2] }); for (u32 k = 0; k < 5; ++k) { const u32 a = k, b = (k + 1) % 5, c = 5 + k, d = 5 + (k + 1) % 5; o.i.insert(o.i.end(), { a, b, c, b, d, c, c, d, 10 }); } return o; }

}
