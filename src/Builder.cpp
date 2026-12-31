#include "Builder.h"

#include "Shapes.h"
#include "Tones.h"

#include <Windows.h>
#include <compressapi.h>
#include <algorithm>
#include <array>
#include <cfloat>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstring>
#include <fstream>
#include <functional>
#include <optional>
#include <ranges>
#include <string_view>
#include <set>
#include <thread>

#include "Foliage.h"

namespace Builder
{
    using namespace GameFiles;
    using namespace Shapes;

    namespace
    {
        // as the plugins name one another: in the system's code page, where it has the letters
        std::string NameOf(const std::filesystem::path& a_path)
        {
            try {
                return a_path.filename().string();
            } catch (const std::exception&) {
                const auto name = a_path.filename().u8string();
                return { name.begin(), name.end() };
            }
        }

        constexpr int   kLods = 6;  // a model whole, and five simpler ones: this many points across its radius
        constexpr float kFine[kLods - 1]{ 40.0f, 20.0f, 10.0f, 5.0f, 2.2f };
        constexpr float kCell = 4096.0f;

        // the walled cities: worlds of their own that stand by the same numbers in the open world, where there are stand-ins
        constexpr const char* kCities[]{ "WhiterunWorld", "SolitudeWorld", "RiftenWorld", "WindhelmWorld", "MarkarthWorld" };

        constexpr u64 kTamriel = 0x3C;

        using CellAt = std::pair<int, int>;

        struct Base
        {
            u8                                       type = 0;
            u32                                      flags = 0;
            std::string                              model;
            std::vector<std::pair<std::string, u64>> swaps;  // a shape's name, its texture set
        };
        enum Type : u8 { kStat, kMstt, kTree, kFlor, kActi, kTact, kFurn, kCont, kDoor, kLigh, kTypes };
        constexpr const char* kTypeNames[kTypes]{ "STAT", "MSTT", "TREE", "FLOR", "ACTI", "TACT", "FURN", "CONT", "DOOR", "LIGH" };

        struct Ref
        {
            u64   base = 0, world = 0, up = 0;  // up: the reference it is switched on and off with (0: none)
            u32   flags = 0;
            float at[6]{}, scale = 1;
            bool  placed = false, opposite = false, primitive = false;
        };

        struct Where { u32 file = 0; std::size_t at = 0; };  // a record

        struct Cell { u32 flags = 0, hide = 0; float water = NAN; };

        struct Land { bool there = false; u32 file = 0; float base = 0; signed char d[1089]{}; };

        struct World
        {
            std::string                          name;
            u64                                  parent = 0;
            float                                water = 0;
            u32                                  shares = 0;     // what it takes of its parent's (PNAM: 1 the land, 2 its far look)
            bool                                 city = false;   // stands by the same numbers in its parent
            std::map<CellAt, Cell>               cells;
            std::map<CellAt, std::vector<Where>> lands;  // the last one read first tried
        };

        struct File
        {
            std::unique_ptr<Mapped> map;
            std::vector<u64>        masters;  // a form's first byte -> whose it is
            u64 Id(u32 a_form) const { return masters[std::min<std::size_t>(a_form >> 24, masters.size() - 1)] | (a_form & 0xFFFFFF); }
        };

        template <class T>
        T At(const u8* a_p) { T t; std::memcpy(&t, a_p, sizeof(T)); return t; }

        bool Is(const u8* a_p, const char* a_type) { return std::memcmp(a_p, a_type, 4) == 0; }

        std::string Text(const u8* a_p, std::size_t a_n) { return std::string(reinterpret_cast<const char*>(a_p), strnlen(reinterpret_cast<const char*>(a_p), a_n)); }

        // a record's fields: a_do(type, data, size)
        template <class F>
        void Fields(const u8* a_p, std::size_t a_n, F&& a_do)
        {
            std::size_t big = 0;
            for (std::size_t i = 0; i + 6 <= a_n;) {
                const u8*   type = a_p + i;
                std::size_t n = At<u16>(a_p + i + 4);
                i += 6;
                if (Is(type, "XXXX")) {
                    big = i + 4 <= a_n ? At<u32>(a_p + i) : 0;
                    i += n;
                    continue;
                }
                if (big) n = big, big = 0;
                if (n > a_n - i) return;
                a_do(type, a_p + i, n);
                i += n;
            }
        }

        // runs a_do(0 .. a_n) on several threads, below the game's own
        void Each(std::size_t a_n, const std::atomic_bool& a_stop, const std::function<void(std::size_t)>& a_do)
        {
            std::atomic<std::size_t> next = 0;
            const auto               work = [&] {
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
                for (std::size_t i; !a_stop && (i = next++) < a_n;) a_do(i);
            };
            std::vector<std::thread> threads;
            const auto               count = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) - 2, 1, 12);
            for (int i = 0; i < count; ++i) threads.emplace_back(work);
            for (auto& t : threads) t.join();
        }

        // ---- the plugins
        struct Plugins
        {
            std::vector<File>                    files;
            std::unordered_map<std::string, u64> index;  // a plugin's name -> its number << 32
            std::unordered_map<u64, Base>        bases;
            std::unordered_map<u64, u64>         landTextures;  // a landscape texture -> its texture set
            std::unordered_map<u64, std::string> textures;      // a texture set -> its first picture
            std::unordered_map<u64, Ref>         refs;
            std::unordered_map<u64, World>       worlds;
            std::unordered_map<u64, std::pair<Where, u64>> navs;  // a navmesh -> where, its world
            std::set<u64>                        wanted;        // the worlds asked for
            u64                                  world = 0;     // the one being read

            // a record's data (unpacked into a_hold where it has to be). False: broken
            bool Data(const File& a_file, std::size_t a_at, Bytes& a_hold, const u8*& a_p, std::size_t& a_n) const
            {
                const u8* r = a_file.map->data + a_at;
                a_p = r + 24, a_n = At<u32>(r + 4);
                if (!(At<u32>(r + 8) & 0x40000)) return true;
                if (a_n < 4) return false;
                const auto whole = At<u32>(a_p);
                if (!Inflate(a_p + 4, a_n - 4, a_hold, whole)) return false;
                a_p = a_hold.data(), a_n = a_hold.size();
                return true;
            }

            // the records of a group, the groups in it gone into: a_do(record's place, its size) / a_group(place, size)
            template <class F, class G>
            void Walk(const File& a_file, std::size_t a_from, std::size_t a_to, F&& a_do, G&& a_group)
            {
                const u8* d = a_file.map->data;
                a_to = std::min(a_to, a_file.map->size);
                for (auto p = a_from; p + 24 <= a_to;) {
                    const std::size_t n = At<u32>(d + p + 4);
                    if (Is(d + p, "GRUP")) {
                        if (n < 24 || n > a_to - p) return;
                        a_group(p, n);
                        p += n;
                    } else {
                        if (n > a_to - p - 24) return;
                        a_do(p);
                        p += 24 + n;
                    }
                }
            }

            void ReadRef(const File& a_file, std::size_t a_at, u64 a_id, u32 a_flags)
            {
                Bytes       hold;
                const u8*   p;
                std::size_t n;
                if (!Data(a_file, a_at, hold, p, n)) return;
                Ref r;
                r.flags = a_flags, r.world = world;
                Fields(p, n, [&](const u8* t, const u8* v, std::size_t l) {
                    if (Is(t, "NAME") && l >= 4) r.base = a_file.Id(At<u32>(v));
                    else if (Is(t, "XSCL") && l >= 4) r.scale = At<float>(v);
                    else if (Is(t, "DATA") && l >= 24) std::memcpy(r.at, v, 24), r.placed = true;
                    else if (Is(t, "XESP") && l >= 8) r.up = a_file.Id(At<u32>(v)), r.opposite = At<u32>(v + 4) & 1;
                    else if (Is(t, "XPRM")) r.primitive = true;
                });
                refs[a_id] = r;
            }

            void ReadWorld(u32 a_file, std::size_t a_from, std::size_t a_to, std::optional<CellAt> a_cell)
            {
                const auto& f = files[a_file];
                Walk(f, a_from, a_to, [&](std::size_t a_at) {
                    const u8*  r = f.map->data + a_at;
                    const u32  flags = At<u32>(r + 8);
                    const auto id = f.Id(At<u32>(r + 12));
                    if (Is(r, "CELL")) {
                        a_cell.reset();
                        Bytes       hold;
                        const u8*   p;
                        std::size_t n;
                        if (!Data(f, a_at, hold, p, n)) return;
                        Cell c;
                        std::optional<CellAt> at;
                        Fields(p, n, [&](const u8* t, const u8* v, std::size_t l) {
                            if (Is(t, "XCLC") && l >= 8) at = CellAt{ At<i32>(v), At<i32>(v + 4) }, c.hide = l >= 12 ? At<u32>(v + 8) & 15 : 0;
                            else if (Is(t, "DATA") && l >= 1) c.flags = v[0] | (l > 1 ? v[1] << 8 : 0);
                            else if (Is(t, "XCLW") && l >= 4) c.water = At<float>(v);
                        });
                        if (at && !(flags & 0x400) && std::abs(at->first) < 1000 && std::abs(at->second) < 1000) {
                            a_cell = at;
                            worlds[world].cells[*at] = c;
                        }
                    } else if (Is(r, "REFR")) {
                        ReadRef(f, a_at, id, flags);
                    } else if (Is(r, "LAND")) {
                        if (a_cell) worlds[world].lands[*a_cell].push_back({ a_file, a_at });
                    } else if (Is(r, "NAVM")) {
                        navs[id] = { { a_file, a_at }, world };
                    }
                }, [&](std::size_t a_at, std::size_t a_n) { ReadWorld(a_file, a_at + 24, a_at + a_n, a_cell); });
            }

            void Read(const std::filesystem::path& a_path)
            {
                File f;
                f.map = std::make_unique<Mapped>(a_path);
                const u8*  d = f.map->data;
                const auto me = static_cast<u64>(files.size()) << 32;
                index[Low(NameOf(a_path))] = me;
                if (f.map->size < 24 || !Is(d, "TES4") || At<u32>(d + 4) > f.map->size - 24) {
                    f.masters.push_back(me);
                    files.push_back(std::move(f));
                    return;
                }
                const std::size_t head = At<u32>(d + 4);
                Fields(d + 24, head, [&](const u8* t, const u8* v, std::size_t l) {
                    if (Is(t, "MAST")) {
                        const auto it = index.find(Low(Text(v, l)));
                        f.masters.push_back(it != index.end() ? it->second : 0xFFFFFFull << 32);
                    }
                });
                f.masters.push_back(me);
                files.push_back(std::move(f));
                const auto  number = static_cast<u32>(files.size() - 1);
                const auto& file = files.back();
                Bytes       hold;
                const u8*   p;
                std::size_t n;
                Walk(file, 24 + head, file.map->size, [](std::size_t) {}, [&](std::size_t a_at, std::size_t a_n) {
                    const u8* label = d + a_at + 8;
                    const auto into = [](std::size_t, std::size_t) {};
                    if (Is(label, "TXST") || Is(label, "LTEX")) {
                        const bool set = Is(label, "TXST");
                        Walk(file, a_at + 24, a_at + a_n, [&](std::size_t a_r) {
                            if (!Data(file, a_r, hold, p, n)) return;
                            const auto id = file.Id(At<u32>(d + a_r + 12));
                            bool       had = false;
                            Fields(p, n, [&](const u8* t, const u8* v, std::size_t l) {
                                if (set && !had && Is(t, "TX00")) textures[id] = Low(Text(v, l)), had = true;
                                else if (!set && Is(t, "TNAM") && l >= 4) landTextures[id] = file.Id(At<u32>(v));
                            });
                        }, into);
                        return;
                    }
                    if (const auto type = std::ranges::find_if(kTypeNames, [&](const char* k) { return Is(label, k); }); type != std::end(kTypeNames)) {
                        Walk(file, a_at + 24, a_at + a_n, [&](std::size_t a_r) {
                            if (!Data(file, a_r, hold, p, n)) return;
                            Base b;
                            b.type = static_cast<u8>(type - std::begin(kTypeNames));
                            b.flags = At<u32>(d + a_r + 8);
                            Fields(p, n, [&](const u8* t, const u8* v, std::size_t l) {
                                if (Is(t, "MODL")) {
                                    b.model = Low(Text(v, l));
                                } else if (Is(t, "MODS") && l >= 4) {
                                    b.swaps.clear();
                                    std::size_t q = 4;
                                    for (u32 k = At<u32>(v); k > 0 && q + 4 <= l; --k) {
                                        const std::size_t m = At<u32>(v + q);
                                        if (m > l || q + 12 + m > l) break;
                                        b.swaps.emplace_back(Low(Text(v + q + 4, m)), file.Id(At<u32>(v + q + 4 + m)));
                                        q += 12 + m;
                                    }
                                }
                            });
                            bases[file.Id(At<u32>(d + a_r + 12))] = std::move(b);
                        }, into);
                        return;
                    }
                    if (!Is(label, "WRLD")) return;
                    bool take = false;
                    Walk(file, a_at + 24, a_at + a_n, [&](std::size_t a_r) {
                        const auto id = file.Id(At<u32>(d + a_r + 12));
                        if (!Data(file, a_r, hold, p, n)) { take = false; return; }
                        auto& w = worlds[id];
                        Fields(p, n, [&](const u8* t, const u8* v, std::size_t l) {
                            if (Is(t, "EDID")) w.name = Text(v, l);
                            else if (Is(t, "WNAM") && l >= 4) w.parent = file.Id(At<u32>(v));
                            else if (Is(t, "DNAM") && l >= 8) w.water = At<float>(v + 4);
                            else if (Is(t, "PNAM") && l >= 1) w.shares = v[0];
                        });
                        world = id;
                        w.city = wanted.contains(w.parent) && !wanted.contains(id) && (std::ranges::find(kCities, w.name) != std::end(kCities) || ((w.shares & 3) && w.parent != kTamriel));  // (Skyrim's: those known to stand there)
                        take = wanted.contains(id) || w.city;
                    }, [&](std::size_t a_g, std::size_t a_size) {
                        if (take) ReadWorld(number, a_g + 24, a_g + a_size, std::nullopt);
                    });
                });
            }

            // it is there in a new game: not deleted, not switched off by itself or what it goes by
            bool On(u64 a_id, int a_deep = 0) const
            {
                const auto it = refs.find(a_id);
                if (it == refs.end() || a_deep > 8) return true;
                const auto& r = it->second;
                if (r.flags & 0x20) return false;
                if (r.up) return On(r.up, a_deep + 1) != r.opposite;
                return !(r.flags & 0x800);
            }
        };

        // ---- the cities put where the open world has their stand-ins
        using Zone = std::set<std::pair<int, int>>;  // squares of 512 units

        struct Cities
        {
            std::set<u64>       gone, taken;  // references: of the open world, of the cities
            std::map<u64, Zone> zones;        // by the city's world
        };

        Cities Settle(const Plugins& a_all, u64 a_world)
        {
            struct Thing { const std::string* model; const Ref* ref; u64 id; };
            std::unordered_map<u64, std::vector<Thing>> by;
            for (const auto& [id, r] : a_all.refs) {
                const auto b = a_all.bases.find(r.base);
                if (b != a_all.bases.end() && !b->second.model.empty() && r.placed && !r.primitive && a_all.On(id)) by[r.world].push_back({ &b->second.model, &r, id });
            }
            Cities out;
            const auto& open = by[a_world];
            std::unordered_map<std::string_view, std::vector<const Ref*>> same;
            for (const auto& t : open) same[*t.model].push_back(t.ref);
            const auto square = [](const Ref& r) { return std::pair{ static_cast<int>(std::floor(r.at[0] / 512)), static_cast<int>(std::floor(r.at[1] / 512)) }; };
            for (const auto& [id, w] : a_all.worlds) {
                if (w.parent != a_world || !w.city) continue;
                const auto&        things = by[id];
                std::vector<float> xs, ys;
                for (const auto& t : things) if (a_world != kTamriel || t.model->starts_with("architecture")) xs.push_back(t.ref->at[0]), ys.push_back(t.ref->at[1]);
                if (xs.size() < 50) continue;  // moved out of its walls by a mod
                std::ranges::sort(xs), std::ranges::sort(ys);
                const auto part = [](const std::vector<float>& v, float a_q) { return v[static_cast<std::size_t>(static_cast<float>(v.size() - 1) * a_q)]; };
                const float x0 = part(xs, 0.02f) - 700, x1 = part(xs, 0.98f) + 700, y0 = part(ys, 0.02f) - 700, y1 = part(ys, 0.98f) + 700;
                const auto  inside = [&](const Ref& r) { return r.at[0] > x0 && r.at[0] < x1 && r.at[1] > y0 && r.at[1] < y1; };
                // where the city really is: squares with something built of it, and those next to them
                std::map<std::pair<int, int>, int> built;
                for (const auto& t : things) if (inside(*t.ref) && !t.model->starts_with("landscape") && !t.model->starts_with("plants") && !t.model->starts_with("critters")) ++built[square(*t.ref)];
                auto& zone = out.zones[id];
                for (const auto& [s, count] : built) if (count >= 2) for (int i = -1; i <= 1; ++i) for (int j = -1; j <= 1; ++j) zone.insert({ s.first + i, s.second + j });
                for (const auto& t : open) {
                    if (!zone.contains(square(*t.ref)) && !inside(*t.ref)) continue;
                    auto name = std::string_view(*t.model).substr(t.model->find_last_of('\\') + 1);
                    name = name.substr(0, name.rfind('.'));
                    auto end = name;
                    while (!end.empty() && end.back() >= '0' && end.back() <= '9') end.remove_suffix(1);
                    if (end.ends_with("lod") || name.contains("_lod") || name.contains("lodwindow")) out.gone.insert(t.id);
                }
                for (const auto& t : things) {
                    if (!zone.contains(square(*t.ref))) continue;
                    const auto it = same.find(*t.model);
                    const bool there = it != same.end() && std::ranges::any_of(it->second, [&](const Ref* r) { return std::hypot(r->at[0] - t.ref->at[0], r->at[1] - t.ref->at[1], r->at[2] - t.ref->at[2]) < 64; });
                    if (!there) out.taken.insert(t.id);
                }
            }
            return out;
        }

        // ---- what is written: Relief's readers know these
        constexpr u8 kEmpty = 255, kRoad = 128;
    void Halve(std::vector<std::uint16_t>& a_heights, std::vector<std::uint8_t>& a_codes, int a_wide, int a_high, int a_cell)
    {
        const int                  w = a_wide * a_cell + 1, h = a_high * a_cell + 1, w2 = a_wide * a_cell / 2 + 1, h2 = a_high * a_cell / 2 + 1;
        std::vector<std::uint16_t> heights(static_cast<std::size_t>(w2) * static_cast<std::size_t>(h2));
        std::vector<std::uint8_t>  codes(heights.size());
        for (int y = 0; y < h2; ++y) {
            for (int x = 0; x < w2; ++x) {
                // the point itself and those round it, the nearer the more
                int                                       sum = 0, weight = 0, roads = 0, best = 0;
                std::array<std::pair<std::uint8_t, int>, 9> seen{};
                std::size_t                               kinds = 0;
                std::uint8_t                              code = kEmpty;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int sx = x * 2 + dx, sy = y * 2 + dy;
                        if (sx < 0 || sy < 0 || sx >= w || sy >= h) {
                            continue;
                        }
                        const auto i = static_cast<std::size_t>(sy) * static_cast<std::size_t>(w) + static_cast<std::size_t>(sx);
                        const auto k = a_codes[i];
                        const int  n = (dx == 0 ? 2 : 1) * (dy == 0 ? 2 : 1);
                        if (k == kEmpty) {
                            continue;
                        }
                        sum += a_heights[i] * n;
                        weight += n;
                        roads += (k & kRoad) ? n : 0;
                        std::size_t at = 0;
                        while (at < kinds && seen[at].first != k) {
                            ++at;
                        }
                        kinds = std::max(kinds, at + 1);
                        seen[at].first = k;
                        if ((seen[at].second += n) > best) {
                            best = seen[at].second;
                            code = k;
                        }
                    }
                }
                const auto to = static_cast<std::size_t>(y) * static_cast<std::size_t>(w2) + static_cast<std::size_t>(x);
                heights[to] = weight ? static_cast<std::uint16_t>(sum / weight) : a_heights[static_cast<std::size_t>(y * 2) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x * 2)];
                codes[to] = roads >= 4 ? static_cast<std::uint8_t>(1 | kRoad) : code;  // (1: the landscape)
            }
        }
        a_heights = std::move(heights);
        a_codes = std::move(codes);
    }



void Planes(std::vector<u8>& o, const u16* h, int w, int n) { // the heights as differences from their neighbours, low bytes, then high ones
    const size_t at = o.size(), k = (size_t)w * n; o.resize(at + k * 2); for (int y = 0; y < n; ++y) for (int x = 0; x < w; ++x) { const int l = x ? h[y * w + x - 1] : 0, u = y ? h[(y - 1) * w + x] : 0, q = x && y ? h[(y - 1) * w + x - 1] : 0; const u16 v = (u16)(h[y * w + x] - (x && y ? l + u - q : x ? l : u)); const u16 z = (u16)((v << 1) ^ (v & 0x8000 ? 0xFFFF : 0)); o[at + y * w + x] = (u8)z; o[at + k + y * w + x] = (u8)(z >> 8); } }
Bytes Pack(const std::vector<u8>& s) { COMPRESSOR_HANDLE q; CreateCompressor(COMPRESS_ALGORITHM_XPRESS_HUFF | COMPRESS_RAW, nullptr, &q); Bytes o; for (size_t a = 0; a < s.size(); a += 65536 * 8) { const size_t n = std::min<size_t>(s.size() - a, 65536 * 8); Bytes b(n + n / 8 + 4096); SIZE_T z = 0; if (!Compress(q, s.data() + a, n, b.data(), b.size(), &z) || z >= n) { z = n; memcpy(b.data(), s.data() + a, n); } u32 l = (u32)z; o.insert(o.end(), (u8*)&l, (u8*)&l + 4); o.insert(o.end(), b.begin(), b.begin() + z); } CloseCompressor(q); return o; }


        // alike bytes together: they pack better
        Bytes Split(const void* a_p, std::size_t a_n, std::size_t a_wide)
        {
            Bytes      r(a_n * a_wide);
            const auto s = static_cast<const u8*>(a_p);
            for (std::size_t b = 0; b < a_wide; ++b) for (std::size_t i = 0; i < a_n; ++i) r[b * a_n + i] = s[i * a_wide + b];
            return r;
        }

        void Block(std::ofstream& a_file, const Bytes& a_raw)
        {
            constexpr std::size_t kPart = 65536 * 8 * 16;
            std::vector<Bytes>    parts((a_raw.size() + kPart - 1) / kPart);
            const std::atomic_bool go = false;
            Each(parts.size(), go, [&](std::size_t i) { parts[i] = Pack({ a_raw.begin() + static_cast<std::ptrdiff_t>(i * kPart), a_raw.begin() + static_cast<std::ptrdiff_t>(std::min(a_raw.size(), (i + 1) * kPart)) }); });
            u32 n[2]{ 0, static_cast<u32>(a_raw.size()) };
            for (const auto& p : parts) n[0] += static_cast<u32>(p.size());
            a_file.write(reinterpret_cast<const char*>(n), 8);
            for (const auto& p : parts) a_file.write(reinterpret_cast<const char*>(p.data()), static_cast<std::streamsize>(p.size()));
        }

        // ---- the models and where they stand
        struct Placed { int model; float row[12], tint, ball[4]; int cx = 0, cy = 0; };
        struct Lib { int kind = 0; std::shared_ptr<const Mesh> lod[kLods]; };
        struct Group
        {
            int                kind = 0, tint = 0, leaf = 0;
            std::vector<Part*> parts;
            Tones::Tone        tone;  // of its first shape, then of all
            std::shared_ptr<Mesh> whole = std::make_shared<Mesh>(), cut = std::make_shared<Mesh>();  // cut: a trunk without what its crowns hide
            float              c[3]{}, radius = 0, cutC[3]{}, cutRadius = 0;
            int                id[2]{ -1, -1 };  // -2: nothing of it
            Foliage::Cover     cover[2];
            bool               covered[2]{}, trimmed = false;
        };
        struct Use { const Ref* ref; u8 type; const Piece* part; };
        struct Job { Model model; std::vector<Use> refs; std::vector<Lib> lib; std::vector<Placed> placed; bool missing = false; };

        // a mesh's middle and how far it reaches from it
        void Measure(const Mesh& a_mesh, float (&a_c)[3], float& a_radius)
        {
            float l[3]{ FLT_MAX, FLT_MAX, FLT_MAX }, h[3]{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
            for (std::size_t k = 0; k < a_mesh.v.size(); ++k) l[k % 3] = std::min(l[k % 3], a_mesh.v[k]), h[k % 3] = std::max(h[k % 3], a_mesh.v[k]);
            for (int j = 0; j < 3; ++j) a_c[j] = (l[j] + h[j]) / 2;
            a_radius = 0;
            for (std::size_t k = 0; k < a_mesh.v.size(); k += 3) a_radius = std::max(a_radius, std::hypot(a_mesh.v[k] - a_c[0], a_mesh.v[k + 1] - a_c[1], a_mesh.v[k + 2] - a_c[2]));
        }

        X PlaceOf(const Ref& a_r)
        {
            const float sx = std::sin(-a_r.at[3]), cx = std::cos(-a_r.at[3]), sy = std::sin(-a_r.at[4]), cy = std::cos(-a_r.at[4]), sz = std::sin(-a_r.at[5]), cz = std::cos(-a_r.at[5]);
            const X rx{ { 1, 0, 0, 0, cx, -sx, 0, sx, cx } }, ry{ { cy, 0, sy, 0, 1, 0, -sy, 0, cy } }, rz{ { cz, -sz, 0, sz, cz, 0, 0, 0, 1 } };
            X q = rx * ry * rz;
            std::memcpy(q.t, a_r.at, 12);
            q.s = a_r.scale;
            return q;
        }

        Lib Simplify(const std::shared_ptr<Mesh>& a_whole, float a_radius, int a_kind)
        {
            Lib L{ a_kind };
            L.lod[0] = a_whole;
            const Look g0 = LookOf(*a_whole);
            float      low = FLT_MAX, high = -FLT_MAX;
            for (std::size_t z = 2; z < a_whole->v.size(); z += 3) low = std::min(low, a_whole->v[z]), high = std::max(high, a_whole->v[z]);
            const bool thin = high - low < a_radius * 0.2f;
            for (int k = 1; k < kLods; ++k) {
                // simpler, but as much of it to see as before: a finer one, or the one before it where it would shrink
                Mesh h;
                bool good = false;
                for (const float s : { 1.0f, 0.75f, 0.55f, 0.4f }) {
                    h = Coarse(*a_whole, a_radius / kFine[k - 1] * s, thin);
                    const Look g1 = LookOf(h);
                    good = g1.top >= g0.top * (g0.side < g0.top * 0.5 ? 0.75 : 0.55) && g1.side >= g0.side * 0.25;
                    if (good) break;
                }
                L.lod[k] = !good || h.i.size() * 10 > L.lod[k - 1]->i.size() * 8 ? L.lod[k - 1] : std::make_shared<const Mesh>(std::move(h));
            }
            return L;
        }

        // how much there is to see of a shape
        double Surface(const Part& a_p)
        {
            double sum = 0;
            for (std::size_t t = 0; t + 2 < a_p.i.size(); t += 3) {
                const float *a = &a_p.v[a_p.i[t] * 3], *b = &a_p.v[a_p.i[t + 1] * 3], *c = &a_p.v[a_p.i[t + 2] * 3];
                const double u[3]{ b[0] - a[0], b[1] - a[1], b[2] - a[2] }, w[3]{ c[0] - a[0], c[1] - a[1], c[2] - a[2] };
                sum += std::sqrt(std::pow(u[1] * w[2] - u[2] * w[1], 2) + std::pow(u[2] * w[0] - u[0] * w[2], 2) + std::pow(u[0] * w[1] - u[1] * w[0], 2));
            }
            return sum;
        }

        // alike enough to be one
        bool Alike(const Tones::Tone& a, const Tones::Tone& b) { return a.there == b.there && std::abs(a.r - b.r) + std::abs(a.g - b.g) + std::abs(a.b - b.b) < 0.24f; }

        // how a thing is coloured: a small number (its material, the look of its leaves), the colour of its texture over it
        float TintOf(int a_small, const Tones::Tone& a_tone) { return -static_cast<float>(a_small + 16 * Tones::Pack(a_tone)); }

        void Work(Job& a_job, const Meshes& a_meshes, Tones::Book& a_tones)
        {
            auto& m = a_job.model;
            Bytes nif;
            if (Has(m.path, { "fchawk", "skullhawk", "seagull", "birdflock", "critters\\birds", "crittermarker" })) return;
            if (!a_meshes.Load(m.path, nif)) { a_job.missing = true; return; }
            Shapes::Read(m, nif);
            std::vector<std::unique_ptr<Group>> groups;  // its shapes of one kind and material together
            for (auto& p : m.parts) {
                Group*     g = nullptr;
                const auto tone = p.kind ? Tones::Tone{} : a_tones.Of(p.tex);
                if (!p.leaf && !p.kept) for (auto& q : groups) if (!q->leaf && q->kind == p.kind && q->tint == p.tint && !q->parts[0]->kept && (q->parts[0]->radius >= 20) == (p.radius >= 20) && Alike(q->tone, tone)) g = q.get();
                if (!g) {
                    g = groups.emplace_back(std::make_unique<Group>()).get();
                    g->kind = p.kind, g->tint = p.tint, g->leaf = p.leaf, g->tone = tone;
                }
                g->parts.push_back(&p);
            }
            for (auto& g : groups) {
                std::vector<float> v;
                std::vector<u32>   ix;
                for (auto* p : g->parts) {
                    const u32 first = static_cast<u32>(v.size() / 3);
                    v.insert(v.end(), p->v.begin(), p->v.end());
                    for (auto k : p->i) ix.push_back(k + first);
                }
                *g->whole = Weld(v, ix);
                Measure(*g->whole, g->c, g->radius);
                if (g->parts.size() > 1 && g->tone.there) {  // their mean, by how much there is of each
                    double of[4]{};
                    for (auto* p : g->parts) if (const auto t = a_tones.Of(p->tex); t.there) { const double w = Surface(*p) + 1e-6; of[0] += t.r * w, of[1] += t.g * w, of[2] += t.b * w, of[3] += w; }
                    g->tone = { static_cast<float>(of[0] / of[3]), static_cast<float>(of[1] / of[3]), static_cast<float>(of[2] / of[3]), true };
                }
            }
            for (const auto& [ref, type, part] : a_job.refs) {
                X q = PlaceOf(*ref);
                q.t[0] += static_cast<float>(part->dx) * kCell, q.t[1] += static_cast<float>(part->dy) * kCell, q.t[2] += part->dz;
                const bool growsType = type == kTree || type == kFlor;
                // what its crowns hide of its trunk and branches is left out
                std::vector<const Foliage::Cover*> covers;
                for (auto& g : groups) {
                    if (!g->leaf || (g->leaf & 4) || !((g->leaf & 2) || growsType) || g->radius * q.s < 34) continue;
                    const int s = g->radius * q.s > 260 ? 0 : 1;
                    if (!g->covered[s]) {
                        g->covered[s] = true;
                        Foliage::Mesh o;
                        if (Foliage::Hull(g->whole->v, g->whole->i, { 0, 0, 1 }, s ? 3 : 6, o)) g->cover[s] = Foliage::CoverOf(o);
                    }
                    if (!g->cover[s].rings.empty()) covers.push_back(&g->cover[s]);
                }
                for (auto& gp : groups) {
                    auto& g = *gp;
                    if (g.whole->i.empty()) continue;
                    const bool   trunk = !g.leaf && !g.kind && !covers.empty() && (type == kTree || g.tint == 9);
                    const float* c = g.c;
                    auto         mesh = g.whole;
                    float        r = g.radius * q.s;
                    int          kind = g.kind, tint = g.tint, slot = trunk ? 1 : 0;
                    if (trunk) {
                        if (!g.trimmed) {
                            g.trimmed = true;
                            Foliage::Mesh               o{ g.whole->v, g.whole->i };
                            std::vector<Foliage::Cover> all;
                            for (auto* k : covers) all.push_back(*k);
                            Foliage::Trim(o, all, [](float x, float y, float z) { return std::array{ x, y, z }; });
                            *g.cut = Weld(o.verts, o.indices);
                            Measure(*g.cut, g.cutC, g.cutRadius);
                            if (g.cut->i.empty()) g.id[1] = -2;
                        }
                        if (g.id[1] == -2) continue;
                        c = g.cutC, mesh = g.cut, r = g.cutRadius * q.s;
                    }
                    if (g.leaf) {
                        const bool look = g.leaf & 1, grows = (g.leaf & 2) || growsType;
                        tint = g.tint >> 4;
                        if (look || grows) {
                            if (!grows || r < 25 || (g.leaf & 4)) continue;
                            kind = r > 260 ? 3 : 4, slot = kind - 3, tint = g.tint & 15;
                            if (kind == 4 && r < 34) continue;
                        }
                    } else if (!trunk && !g.parts[0]->kept && r < 20 && !(m.whole * q.s >= 40 && r >= m.whole * q.s * 0.2f)) {
                        continue;
                    }
                    if (r < 6 || g.id[slot] == -2) continue;
                    if (g.id[slot] < 0) {
                        if (kind >= 3) {
                            Foliage::Mesh o;
                            if (!Foliage::Hull(g.whole->v, g.whole->i, { 0, 0, 1 }, kind == 3 ? 6 : 3, o)) { g.id[slot] = -2; continue; }
                            auto near_ = std::make_shared<Mesh>(Mesh{ std::move(o.verts), std::move(o.indices) });
                            Lib  L{ kind };
                            L.lod[0] = L.lod[1] = L.lod[2] = near_;
                            L.lod[3] = L.lod[4] = L.lod[5] = std::make_shared<const Mesh>(Far(*near_));
                            a_job.lib.push_back(std::move(L));
                        } else {
                            a_job.lib.push_back(Simplify(mesh, r / q.s, kind));
                        }
                        g.id[slot] = static_cast<int>(a_job.lib.size()) - 1;
                    }
                    Placed o{ g.id[slot] };
                    for (int i = 0; i < 3; ++i) {
                        for (int j = 0; j < 3; ++j) o.row[i * 4 + j] = q.r[i * 3 + j] * q.s;
                        o.row[i * 4 + 3] = o.ball[i] = q.t[i];
                        for (int j = 0; j < 3; ++j) o.ball[i] += o.row[i * 4 + j] * c[j];
                    }
                    o.ball[3] = r;
                    o.tint = TintOf(tint, g.tone);
                    a_job.placed.push_back(o);
                }
            }
            m.parts.clear();
        }

        constexpr int kHues = 16;  // the land's colours: so many a cell

        // how much of a cell's land is snow, at its 33 x 33 points; its heights; its colours, every 256 units
        void ReadLand(const Plugins& a_all, const std::vector<Where>& a_from, const std::set<u64>& a_white, const std::unordered_map<u64, Tones::Tone>& a_tones, Land& a_land, std::array<u8, 1089>& a_snow, std::vector<float>& a_hues)
        {
            struct Layer { int order; u64 id; std::vector<u8> how; };
            for (auto it = a_from.rbegin(); it != a_from.rend() && !a_land.there; ++it) {
                const auto& f = a_all.files[it->file];
                Bytes       hold;
                const u8*   p;
                std::size_t n;
                if (!a_all.Data(f, it->at, hold, p, n)) continue;
                std::vector<Layer> quads[4];
                std::vector<u8>    painted;  // over all of it, by hand
                std::vector<float> hues(1089 * 3, 0.0f);
                Layer*             last = nullptr;
                Fields(p, n, [&](const u8* t, const u8* v, std::size_t l) {
                    if (Is(t, "VHGT") && l >= 4 + 1089) {
                        a_land.there = true, a_land.file = it->file;
                        a_land.base = At<float>(v);
                        std::memcpy(a_land.d, v + 4, 1089);
                    } else if (Is(t, "VCLR") && l >= 1089 * 3) {
                        painted.assign(v, v + 1089 * 3);
                    } else if ((Is(t, "BTXT") || Is(t, "ATXT")) && l >= 8) {
                        const auto id = At<u32>(v);
                        last = &quads[v[4] & 3].emplace_back(Layer{ Is(t, "BTXT") ? -1 : At<std::int16_t>(v + 6), id ? f.Id(id) : 0, {} });
                    } else if (Is(t, "VTXT") && last) {
                        last->how.assign(v, v + l);
                    }
                });
                a_snow.fill(0);
                for (int k = 0; k < 4 && a_land.there; ++k) {
                    float w[289]{}, hue[289][3];
                    std::ranges::stable_sort(quads[k], {}, &Layer::order);
                    const auto toneOf = [&](u64 a_id) { const auto it_ = a_tones.find(a_id); return it_ != a_tones.end() && it_->second.there ? it_->second : a_tones.at(0); };
                    for (auto& q : hue) { const auto c = toneOf(0); q[0] = c.r, q[1] = c.g, q[2] = c.b; }
                    for (const auto& layer : quads[k]) {
                        const auto tone = toneOf(layer.id);
                        if (layer.order < 0) for (auto& q : hue) q[0] = tone.r, q[1] = tone.g, q[2] = tone.b;
                        else for (std::size_t i = 0; i + 8 <= layer.how.size(); i += 8) {
                            const auto at = At<u16>(&layer.how[i]);
                            if (at >= 289) continue;
                            const float a = std::clamp(At<float>(&layer.how[i + 4]), 0.0f, 1.0f);
                            auto&       q = hue[at];
                            q[0] += (tone.r - q[0]) * a, q[1] += (tone.g - q[1]) * a, q[2] += (tone.b - q[2]) * a;
                        }
                        const float on = a_white.contains(layer.id) ? 1.0f : 0.0f;
                        if (layer.order < 0) std::ranges::fill(w, on);
                        else for (std::size_t i = 0; i + 8 <= layer.how.size(); i += 8) {
                            const auto  at = At<u16>(&layer.how[i]);
                            const float a = std::clamp(At<float>(&layer.how[i + 4]), 0.0f, 1.0f);
                            if (at < 289) w[at] = w[at] * (1 - a) + on * a;
                        }
                    }
                    for (int y = 0; y < 17; ++y) for (int x = 0; x < 17; ++x) {
                        auto& to = a_snow[static_cast<std::size_t>((16 * (k >> 1) + y) * 33 + 16 * (k & 1) + x)];
                        to = std::max(to, static_cast<u8>(w[y * 17 + x] * 255 + 0.5f));
                        const auto n_ = static_cast<std::size_t>((16 * (k >> 1) + y) * 33 + 16 * (k & 1) + x) * 3;
                        for (std::size_t j = 0; j < 3; ++j) hues[n_ + j] = hue[y * 17 + x][j] * (painted.empty() ? 1.0f : static_cast<float>(painted[n_ + j]) / 255.0f);
                    }
                }
                if (!a_land.there) continue;
                a_hues.resize(kHues * kHues * 3);  // the points round each, the nearer the more
                for (int y = 0; y < kHues; ++y) for (int x = 0; x < kHues; ++x) for (int j = 0; j < 3; ++j) {
                    float sum = 0, all = 0;
                    for (int b = -1; b <= 1; ++b) for (int a = -1; a <= 1; ++a) {
                        const int px = x * 2 + 1 + a, py = y * 2 + 1 + b;
                        const float m = (a ? 1.0f : 2.0f) * (b ? 1.0f : 2.0f);
                        sum += hues[static_cast<std::size_t>((py * 33 + px) * 3 + j)] * m, all += m;
                    }
                    a_hues[static_cast<std::size_t>((y * kHues + x) * 3 + j)] = sum / all;
                }
            }
        }

        // 4 x 4 colours (0 .. 1) in eight bytes, as the graphics card has them (BC1): two of them and what lies between
        void Squeeze(const float (&a_from)[16][3], u8* a_to)
        {
            float low[3]{ 1, 1, 1 }, high[3]{};
            for (const auto& c : a_from) for (int k = 0; k < 3; ++k) low[k] = std::min(low[k], c[k]), high[k] = std::max(high[k], c[k]);
            // which way the others go with green
            float mean[3], with[3]{};
            for (int k = 0; k < 3; ++k) mean[k] = (low[k] + high[k]) / 2;
            for (const auto& c : a_from) for (int k = 0; k < 3; k += 2) with[k] += (c[k] - mean[k]) * (c[1] - mean[1]);
            for (int k = 0; k < 3; k += 2) if (with[k] < 0) std::swap(low[k], high[k]);
            const auto pack = [](const float* c) { return static_cast<u32>(std::clamp(c[0], 0.0f, 1.0f) * 31 + 0.5f) << 11 | static_cast<u32>(std::clamp(c[1], 0.0f, 1.0f) * 63 + 0.5f) << 5 | static_cast<u32>(std::clamp(c[2], 0.0f, 1.0f) * 31 + 0.5f); };
            u32        a = pack(high), b = pack(low), bits = 0;
            if (a < b) std::swap(a, b);
            const auto open = [](u32 v, float* to) { to[0] = static_cast<float>(v >> 11) / 31, to[1] = static_cast<float>(v >> 5 & 63) / 63, to[2] = static_cast<float>(v & 31) / 31; };
            float      c[4][3];
            open(a, c[0]), open(b, c[1]);
            for (int k = 0; k < 3; ++k) c[2][k] = (2 * c[0][k] + c[1][k]) / 3, c[3][k] = (c[0][k] + 2 * c[1][k]) / 3;
            if (a != b) for (u32 i = 0; i < 16; ++i) {
                u32   best = 0;
                float least = FLT_MAX;
                for (u32 n = 0; n < 4; ++n) if (const float d = std::pow(c[n][0] - a_from[i][0], 2.0f) + std::pow(c[n][1] - a_from[i][1], 2.0f) + std::pow(c[n][2] - a_from[i][2], 2.0f); d < least) least = d, best = n;
                bits |= best << (i * 2);
            }
            const u32 to[2]{ a | b << 16, bits };
            std::memcpy(a_to, to, 8);
        }

        // the triangles of a navmesh that are road
        void ReadRoads(const Plugins& a_all, const Where& a_where, std::vector<float>& a_out)
        {
            const auto& f = a_all.files[a_where.file];
            if (At<u32>(f.map->data + a_where.at + 8) & 0x20) return;
            Bytes       hold;
            const u8*   p;
            std::size_t n;
            if (!a_all.Data(f, a_where.at, hold, p, n)) return;
            Fields(p, n, [&](const u8* t, const u8* v, std::size_t l) {
                if (!Is(t, "NVNM") || l < 24) return;
                const std::size_t points = At<u32>(v + 16);
                if (points > l || 20 + points * 12 + 4 > l) return;
                const u8*         corners = v + 20;
                const std::size_t triangles = At<u32>(v + 20 + points * 12);
                const u8*         tris = v + 24 + points * 12;
                if (triangles > l || 24 + points * 12 + triangles * 16 > l) return;
                for (std::size_t i = 0; i < triangles; ++i) {
                    if (!(At<u16>(tris + i * 16 + 12) & 0x40)) continue;
                    for (int k = 0; k < 3; ++k) {
                        const std::size_t c = At<u16>(tris + i * 16 + k * 2);
                        for (int j = 0; j < 3; ++j) a_out.push_back(c < points ? At<float>(corners + c * 12 + j * 4) : 0.0f);
                    }
                }
            });
        }

        // a file whole or not at all
        struct Whole
        {
            std::filesystem::path to, part;
            std::ofstream         file;
            explicit Whole(const std::filesystem::path& a_to) : to(a_to), part(a_to) { part += ".part"; file.open(part, std::ios::binary | std::ios::trunc); }
            bool Written() { file.close(); return !file.fail(); }
        };
    }

    std::uint64_t Signature(const Source& a_source, const std::vector<Target>& a_targets)
    {
        u64        h = 14695981039346656037ull;
        const auto add = [&](u64 a_v) { for (int i = 0; i < 8; ++i) h = (h ^ (a_v >> (i * 8) & 255)) * 1099511628211ull; };
        add(10);  // the form of what is written: another one, and it is all made anew
        for (const auto& t : a_targets) for (const auto& p : t.parts) {
            for (const auto k : p.plugin) add(static_cast<u8>(k));
            for (const int v : { static_cast<int>(p.form), p.x0, p.y0, p.x1, p.y1, p.dx, p.dy, p.over, p.sea ? 1 : 0, (p.floor ? 1 : 0) + (p.rough ? 0 : 2), p.from }) add(static_cast<u64>(static_cast<u32>(v)));
        }
        for (const auto* list : { &a_source.plugins, &a_source.archives }) {
            for (const auto& p : *list) {
                std::error_code ec;
                for (const auto c : p.filename().wstring()) add(c);
                const auto size = std::filesystem::file_size(p, ec);
                add(ec ? 0 : size);
                const auto time = std::filesystem::last_write_time(p, ec);
                add(ec ? 0 : static_cast<u64>(time.time_since_epoch().count()));
            }
        }
        return h;
    }

    Result Build(const Source& a_source, const std::vector<Target>& a_targets, Progress& a_progress)
    {
        const auto start = std::chrono::steady_clock::now();
        Result     out;
        const auto fail = [&](std::string a_why) { out.why = std::move(a_why); return out; };
        a_progress.done = 0.0f;
        Plugins    all;
        {
            // which forms the worlds are: a plugin's number is its place in the list
            std::unordered_map<std::string, u64> number;
            for (std::size_t i = 0; i < a_source.plugins.size(); ++i) number[Low(NameOf(a_source.plugins[i]))] = static_cast<u64>(i) << 32;
            for (const auto& t : a_targets) for (const auto& w : t.parts) if (const auto it = number.find(Low(w.plugin)); it != number.end()) all.wanted.insert(it->second | w.form);
        }
        double whole = 1, read = 0;
        std::error_code ec;
        for (const auto& p : a_source.plugins) whole += static_cast<double>(std::filesystem::file_size(p, ec));
        all.files.reserve(a_source.plugins.size());
        for (const auto& p : a_source.plugins) {
            if (a_progress.stop) return fail("stopped");
            all.Read(p);
            read += static_cast<double>(std::filesystem::file_size(p, ec));
            a_progress.done = static_cast<float>(read / whole) * 0.2f;
        }
        for (auto& [id, w] : all.worlds) if (w.shares & 1) if (const auto parent = all.worlds.find(w.parent); parent != all.worlds.end()) w.water = parent->second.water;  // with the land comes its water
        const Meshes meshes(a_source.archives, a_source.data);
        Tones::Book  tones(meshes);
        std::set<u64> white;  // the landscape's textures that are snow
        for (const auto& [id, set] : all.landTextures) if (const auto t = all.textures.find(set); t != all.textures.end() && Has(t->second, { "snow", "glacier", "\\ice" })) white.insert(id);
        std::unordered_map<u64, Tones::Tone> hues;  // the landscape's textures; 0: the one there is where none is given
        for (const auto& [id, set] : all.landTextures) if (const auto t = all.textures.find(set); t != all.textures.end()) hues[id] = tones.Of(t->second);
        hues[0] = tones.Of("landscape\\dirt02.dds");
        if (!hues[0].there) hues[0] = { 0.30f, 0.27f, 0.23f, true };
        float       from = 0.25f;
        const float share = 0.75f / static_cast<float>(std::max<std::size_t>(a_targets.size(), 1));
        a_progress.done = from;
        for (const auto& target : a_targets) {
            struct Lying { const Piece* part; u64 id; const World* world; Cities cities; };
            std::vector<Lying> parts;
            std::vector<std::unique_ptr<Piece>> raised;
            int minX = INT_MAX, minY = INT_MAX, maxX = INT_MIN, maxY = INT_MIN;
            for (const auto& p : target.parts) {
                const auto plugin = all.index.find(Low(p.plugin));
                const auto at = plugin == all.index.end() ? all.worlds.end() : all.worlds.find(plugin->second | p.form);
                if (at == all.worlds.end() || at->second.cells.empty()) continue;
                raised.push_back(std::make_unique<Piece>(p));
                if (std::isnan(p.dz)) raised.back()->dz = -14000.0f - at->second.water;
                parts.push_back({ raised.back().get(), at->first, &at->second, Settle(all, at->first) });
                minX = std::min(minX, p.x0 + p.dx), maxX = std::max(maxX, p.x1 + p.dx), minY = std::min(minY, p.y0 + p.dy), maxY = std::max(maxY, p.y1 + p.dy);
            }
            if (parts.empty()) { from += share; continue; }
            const auto within = [](const Piece& p, const CellAt& at, int a_over = 0) { return at.first >= p.x0 - a_over && at.first <= p.x1 + a_over && at.second >= p.y0 - a_over && at.second <= p.y1 + a_over; };
            // ---- the models, each with where it stands
            std::vector<Job>                               jobs;
            {
                std::unordered_map<std::string, std::size_t> known;
                for (const auto& [ref, r] : all.refs) {
                    if (r.primitive || !r.placed) continue;
                    const auto lies = std::ranges::find_if(parts, [&](const Lying& l) { return (r.world == l.id || l.cities.taken.contains(ref)) && !l.cities.gone.contains(ref); });
                    if (lies == parts.end()) continue;
                    const auto it = all.bases.find(r.base);
                    if (it == all.bases.end()) continue;
                    const auto& b = it->second;
                    if (b.model.empty() || (b.flags & 0x800000) || Has(b.model, { "blackplane", "tenticle", "tentacle", "hermaeusmorasface", "darkwatereye", "papertwister" }) || b.model.starts_with("markers\\") || b.model.starts_with("markerx") || b.model.starts_with("autoloadmarker") || !all.On(ref)) continue;
                    bool good = r.scale > 0.0f && r.scale < 1000.0f;
                    for (const float f : r.at) good = good && std::isfinite(f) && std::abs(f) < 1.0e7f;
                    if (!good || !within(*lies->part, { static_cast<int>(std::floor(r.at[0] / kCell)), static_cast<int>(std::floor(r.at[1] / kCell)) }, lies->part->over) || r.at[1] < static_cast<float>(lies->part->from) * kCell) continue;
                    auto key = b.model;
                    std::map<std::string, std::string> swaps;
                    for (const auto& [name, set] : b.swaps) if (const auto t = all.textures.find(set); t != all.textures.end()) swaps[name] = t->second, key += "|" + name + "=" + t->second;
                    const auto [k, fresh] = known.try_emplace(std::move(key), jobs.size());
                    if (fresh) jobs.emplace_back(Job{ { b.model, std::move(swaps) } });
                    jobs[k->second].refs.push_back({ &r, b.type, lies->part });
                }
            }
            std::atomic<std::size_t> ready = 0;
            std::atomic_bool         broken = false;
            Each(jobs.size(), a_progress.stop, [&](std::size_t i) {
                // the same whatever order the plugins' forms were met in
                std::ranges::sort(jobs[i].refs, [](const auto& a, const auto& b) { return std::memcmp(a.ref->at, b.ref->at, sizeof(a.ref->at)) < 0; });
                try { Work(jobs[i], meshes, tones); } catch (const std::bad_alloc&) { broken = true; } catch (...) { jobs[i].lib.clear(), jobs[i].placed.clear(), jobs[i].missing = true; }
                a_progress.done = from + share * 0.7f * static_cast<float>(++ready) / static_cast<float>(jobs.size());
            });
            if (a_progress.stop) return fail("stopped");
            if (broken) return fail("not enough memory");
            const int cw = maxX - minX + 1, ch = maxY - minY + 1;
            if (cw > 500 || ch > 500) return fail("the world is too large");
            // ---- the land
            constexpr int      B = 32;
            const int          wide = cw * B + 1, high = ch * B + 1;
            const auto         points = static_cast<std::size_t>(wide) * static_cast<std::size_t>(high);
            constexpr float    kSea = -14000.0f;  // Skyrim's: where there is nothing
            std::vector<float> heights(points, kSea);
            Bytes              codes(points, kEmpty), snow(points), present(static_cast<std::size_t>(cw * ch));
            std::vector<float> colours(static_cast<std::size_t>(cw * ch) * kHues * kHues * 3, 0.28f);
            struct Ground { const Lying* lies; CellAt at; const Cell* cell; Land land; std::array<u8, 1089> white; bool on = false; float low = -FLT_MAX; std::vector<float> hues; };
            std::vector<Ground> grounds;
            std::set<CellAt>    busy, city;  // on the map
            for (const auto& j : jobs) for (const auto& p : j.placed) busy.insert({ static_cast<int>(std::floor(p.row[3] / kCell)), static_cast<int>(std::floor(p.row[7] / kCell)) });
            const Cell nothing;  // for those the world does not have at all
            for (const auto& l : parts) {
                if (l.part->sea) for (int y = l.part->y0; y <= l.part->y1; ++y) for (int x = l.part->x0; x <= l.part->x1; ++x) if (!l.world->cells.contains({ x, y })) grounds.push_back({ &l, { x, y }, &nothing, {}, {} });
                for (const auto& [w, zone] : l.cities.zones) for (const auto& [x, y] : zone) city.insert({ (x >> 3) + l.part->dx, (y >> 3) + l.part->dy });
                for (const auto& [at, cell] : l.world->cells) if (within(*l.part, at)) grounds.push_back({ &l, at, &cell, {}, {} });
            }
            Each(grounds.size(), a_progress.stop, [&](std::size_t i) {
                auto& g = grounds[i];
                if (g.at.second < g.lies->part->from) return;
                if (const auto it = g.lies->world->lands.find(g.at); it != g.lies->world->lands.end()) ReadLand(all, it->second, white, hues, g.land, g.white, g.hues);
            });
            // the sea round a small island may be left out as flat and bare land is: the rim would go round that hole and take
            // the island with it. So there it stays, unless dry land breaks off at it
            const auto flat = [&](const Ground& g) { return !g.land.there || std::ranges::all_of(g.land.d, [](auto v) { return v == 0; }); };
            using Spot = std::pair<const Lying*, CellAt>;
            std::set<Spot> dry, juts, isles, isle;  // something stands out of the water; ...at the cell's edge; the sea round a small island; that itself
            for (const auto& g : grounds) {
                if (!g.lies->part->sea) continue;
                if (g.cell != &nothing && busy.contains({ g.at.first + g.lies->part->dx, g.at.second + g.lies->part->dy })) dry.insert({ g.lies, g.at });
                if (!g.land.there) continue;
                float row = g.land.base;
                for (int y = 0; y < 33; ++y) {
                    row += g.land.d[y * 33];
                    float a = row;
                    for (int x = 0; x < 33; ++x) {
                        a += x ? g.land.d[y * 33 + x] : 0;
                        if (!(a * 8 + g.lies->part->dz > -13990.0f)) continue;
                        dry.insert({ g.lies, g.at });
                        if (x == 0 || y == 0 || x == 32 || y == 32) juts.insert({ g.lies, g.at });
                    }
                }
            }
            {
                std::vector<std::vector<Spot>> all_;
                for (auto left = dry; !left.empty();) {
                    std::vector<Spot> one{ *left.begin() };
                    left.erase(left.begin());
                    for (std::size_t i = 0; i < one.size(); ++i)
                        for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x)
                            if (const auto it = left.find({ one[i].first, { one[i].second.first + x, one[i].second.second + y } }); it != left.end()) one.push_back(*it), left.erase(it);
                    all_.push_back(std::move(one));
                }
                std::map<const Lying*, std::size_t> most;
                for (const auto& one : all_) most[one[0].first] = std::max(most[one[0].first], one.size());
                for (const auto& one : all_)
                    if (one.size() <= 40 && one.size() * 4 < most[one[0].first])
                        for (const auto& [lies, at] : one) for (int y = -5; y <= 5; ++y) for (int x = -5; x <= 5; ++x) {
                            isles.insert({ lies, { at.first + x, at.second + y } });
                            if (std::max(std::abs(x), std::abs(y)) <= 1) isle.insert({ lies, { at.first + x, at.second + y } });
                        }
            }
            for (auto& g : grounds) {
                const auto& part = *g.lies->part;
                const auto& land = g.land;
                const CellAt at{ g.at.first + part.dx, g.at.second + part.dy };
                // past a small world's rim its land goes on flat and bare: not on the map
                const auto idle = [&] {
                    if (part.rough || (land.there && (static_cast<u64>(land.file) << 32) != (g.lies->id & ~0xFFFFFFFFull))) return false;
                    for (int y = -2; y <= 2; ++y) for (int x = -2; x <= 2; ++x) if (busy.contains({ at.first + x, at.second + y })) return false;
                    return true;
                };
                const bool bare = g.cell == &nothing || idle() || (!part.floor && !busy.contains(at) && flat(g));
                g.on = !bare && (part.sea || land.there || busy.contains(at));
                if (bare && isles.contains({ g.lies, g.at }) && !juts.contains({ g.lies, g.at })) {
                    g.on = true;
                    for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) if (juts.contains({ g.lies, { g.at.first + x, g.at.second + y } })) g.on = false;
                }
                if (!g.on) continue;
                present[static_cast<std::size_t>((at.second - minY) * cw + at.first - minX)] = static_cast<u8>((city.contains(at) ? 3 : 1) | (isle.contains({ g.lies, g.at }) ? 4 : 0));  // 4: not to be lost in the rim
                if (!land.there) continue;
                for (int y = 0; y < kHues && !g.hues.empty(); ++y) std::copy_n(&g.hues[static_cast<std::size_t>(y * kHues * 3)], kHues * 3, &colours[(static_cast<std::size_t>((at.second - minY) * kHues + y) * static_cast<std::size_t>(cw * kHues) + static_cast<std::size_t>((at.first - minX) * kHues)) * 3]);
                g.low = FLT_MAX;
                float row = land.base;
                for (int y = 0; y < 33; ++y) {
                    row += land.d[y * 33];
                    float a = row;
                    for (int x = 0; x < 33; ++x) {
                        a += x ? land.d[y * 33 + x] : 0;
                        const auto to = static_cast<std::size_t>((at.second - minY) * B + y) * static_cast<std::size_t>(wide) + static_cast<std::size_t>((at.first - minX) * B + x);
                        const bool gone = g.cell->hide && x % 16 && y % 16 && (g.cell->hide >> ((x > 16) + 2 * (y > 16)) & 1);
                        g.low = std::min(g.low, a * 8 + part.dz);
                        heights[to] = std::isfinite(a) ? a * 8 + part.dz : kSea;
                        codes[to] = gone ? kEmpty : 1;
                        snow[to] = std::max(snow[to], g.white[static_cast<std::size_t>(y * 33 + x)]);
                    }
                }
            }
            Bytes tints(static_cast<std::size_t>(cw * ch) * kHues * kHues / 2);
            Each(static_cast<std::size_t>(ch * kHues / 4), a_progress.stop, [&](std::size_t row) {
                const auto across = static_cast<std::size_t>(cw * kHues);
                for (std::size_t x = 0; x < across / 4; ++x) {
                    float of[16][3];
                    for (std::size_t i = 0; i < 16; ++i) std::memcpy(of[i], &colours[((row * 4 + i / 4) * across + x * 4 + i % 4) * 3], 12);
                    Squeeze(of, &tints[(row * across / 4 + x) * 8]);
                }
            });
            std::vector<float>().swap(colours);
            std::vector<Lib>    lib;
            std::vector<Placed> placed;
            for (auto& j : jobs) {
                const int first = static_cast<int>(lib.size());
                for (auto& l : j.lib) lib.push_back(std::move(l));
                for (auto& p : j.placed) p.model += first, placed.push_back(p);
                out.missing += j.missing;
            }
            jobs.clear();
            {
                // the cells' water: one square
                const auto square = std::make_shared<Mesh>(Mesh{ { 0, 0, 0, kCell, 0, 0, kCell, kCell, 0, 0, kCell, 0 }, { 0, 1, 2, 0, 2, 3 } });
                Lib        l{ 2 };
                std::ranges::fill(l.lod, square);
                const int model = static_cast<int>(lib.size());
                lib.push_back(std::move(l));
                for (const auto& g : grounds) {
                    if (!g.on || !(g.cell->flags & 2)) continue;
                    const auto& part = *g.lies->part;
                    const float z = (g.cell->water > -100000 && g.cell->water < 100000 ? g.cell->water : g.lies->world->water) + part.dz, x = static_cast<float>(g.at.first + part.dx) * kCell, y = static_cast<float>(g.at.second + part.dy) * kCell;
                    if (g.low > z) continue;  // all of it under the land
                    placed.push_back({ model, { 1, 0, 0, x, 0, 1, 0, y, 0, 0, 1, z }, 0, { x + 2048, y + 2048, z, 2897 } });
                }
            }
            for (auto& p : placed) p.cx = std::clamp(static_cast<int>(std::floor(p.row[3] / kCell)), minX, maxX), p.cy = std::clamp(static_cast<int>(std::floor(p.row[7] / kCell)), minY, maxY);
            std::ranges::stable_sort(placed, [](const Placed& a, const Placed& b) { return a.cy != b.cy ? a.cy < b.cy : a.cx != b.cx ? a.cx < b.cx : a.ball[3] > b.ball[3]; });
            grounds.clear();
            // ---- the roads
            std::vector<float> roads;
            for (const auto& [nav, where] : all.navs) {
                const auto lies = std::ranges::find_if(parts, [&](const Lying& l) { return l.id == where.second || l.cities.zones.contains(where.second); });
                if (lies == parts.end()) continue;
                const auto zone = lies->cities.zones.find(where.second);
                const auto before = roads.size();
                ReadRoads(all, where.first, roads);
                const auto& part = *lies->part;
                auto to = before;  // a city's: only within it
                for (auto k = before; k < roads.size(); k += 9) {
                    const float x = (roads[k] + roads[k + 3] + roads[k + 6]) / 3, y = (roads[k + 1] + roads[k + 4] + roads[k + 7]) / 3;
                    if (zone == lies->cities.zones.end() ? within(part, { static_cast<int>(std::floor(x / kCell)), static_cast<int>(std::floor(y / kCell)) }, part.over) : zone->second.contains({ static_cast<int>(std::floor(x / 512)), static_cast<int>(std::floor(y / 512)) })) std::copy_n(roads.begin() + static_cast<std::ptrdiff_t>(k), 9, roads.begin() + static_cast<std::ptrdiff_t>(to)), to += 9;
                }
                roads.resize(to);
                for (auto k = before; k < to; k += 3) roads[k] += static_cast<float>(part.dx) * kCell, roads[k + 1] += static_cast<float>(part.dy) * kCell, roads[k + 2] += part.dz;
            }
            a_progress.done = from + share * 0.75f;
            // ---- written: the models by their kind; what stands in a cell, the biggest first
            struct Header { u32 kind; i32 base; u32 first[kLods], count[kLods]; };
            std::vector<int> by(lib.size()), to(lib.size());
            for (std::size_t k = 0; k < by.size(); ++k) by[k] = static_cast<int>(k);
            std::ranges::stable_sort(by, {}, [&](int k) { return lib[static_cast<std::size_t>(k)].kind; });
            std::vector<Header> models;
            std::vector<float>  v;
            std::vector<u32>    ix;
            for (const int k : by) {
                auto& L = lib[static_cast<std::size_t>(k)];
                to[static_cast<std::size_t>(k)] = static_cast<int>(models.size());
                Header h{ static_cast<u32>(L.kind), static_cast<i32>(v.size() / 3) };
                for (int l = 0; l < kLods; ++l) {
                    int same = -1;
                    for (int j = 0; j < l; ++j) if (L.lod[j] == L.lod[l]) same = j;
                    if (same >= 0) { h.first[l] = h.first[same], h.count[l] = h.count[same]; continue; }
                    const u32 first = static_cast<u32>(v.size() / 3) - static_cast<u32>(h.base);
                    h.first[l] = static_cast<u32>(ix.size()), h.count[l] = static_cast<u32>(L.lod[l]->i.size());
                    v.insert(v.end(), L.lod[l]->v.begin(), L.lod[l]->v.end());
                    for (const auto q : L.lod[l]->i) ix.push_back(q + first);
                }
                models.push_back(h);
                L = {};
            }
            std::vector<u32>   which;
            std::vector<float> rows, balls;
            for (const auto& p : placed) {
                which.push_back(static_cast<u32>(to[static_cast<std::size_t>(p.model)]));
                rows.insert(rows.end(), std::begin(p.row), std::end(p.row));
                rows.push_back(p.tint);
                balls.insert(balls.end(), std::begin(p.ball), std::end(p.ball));
            }
            out.models += models.size(), out.things += placed.size();
            std::filesystem::create_directories(target.folder, ec);
            Whole things(target.folder / "world.dmt"), ground(target.folder / "world.dmw");
            {
                const u32 h[7]{ 0x54544D44, 5, static_cast<u32>(models.size()), static_cast<u32>(which.size()), static_cast<u32>(v.size() / 3), static_cast<u32>(ix.size()), static_cast<u32>(roads.size() / 3) };
                things.file.write(reinterpret_cast<const char*>(h), sizeof(h));
                Block(things.file, Split(models.data(), models.size(), sizeof(Header)));
                Block(things.file, Split(v.data(), v.size(), 4));
                std::vector<float>().swap(v);
                a_progress.done = from + share * 0.85f;
                for (std::size_t k = ix.size(); k-- > 0;) {  // each as its difference from the one before
                    const i32 s = static_cast<i32>(ix[k] - (k ? ix[k - 1] : 0));
                    ix[k] = static_cast<u32>(s) << 1 ^ static_cast<u32>(s >> 31);
                }
                Block(things.file, Split(ix.data(), ix.size(), 4));
                std::vector<u32>().swap(ix);
                Block(things.file, Split(which.data(), which.size(), 4));
                Block(things.file, Split(rows.data(), rows.size(), 4));
                Block(things.file, Split(balls.data(), balls.size(), 4));
                Block(things.file, Split(roads.data(), roads.size(), 4));
            }
            a_progress.done = from + share * 0.95f;
            {
                float low = FLT_MAX, up = -FLT_MAX;
                for (std::size_t i = 0; i < points; ++i) if (codes[i] != kEmpty) low = std::min(low, heights[i]), up = std::max(up, heights[i]);
                if (low > up) low = up = 0;
                const float      unit = std::max((up - low) / 65535, 1.0f);
                std::vector<u16> z(points);
                for (std::size_t i = 0; i < points; ++i) z[i] = static_cast<u16>((std::clamp(heights[i], low, up) - low) / unit + 0.5f);
                const u32   magic[2]{ 0x57574D44, 4 };
                const int   box[4]{ minX, minY, cw, ch };
                const float scale[3]{ kCell / B, low, unit };
                ground.file.write(reinterpret_cast<const char*>(magic), 8);
                ground.file.write(reinterpret_cast<const char*>(box), 16);
                ground.file.write(reinterpret_cast<const char*>(scale), 12);
                Block(ground.file, present);
                Block(ground.file, snow);
                Block(ground.file, tints);
                for (int cell = B; cell >= 4; cell /= 2) {
                    Bytes r;
                    Planes(r, z.data(), cw * cell + 1, ch * cell + 1);
                    r.insert(r.end(), codes.begin(), codes.end());
                    Block(ground.file, r);
                    if (cell > 4) Halve(z, codes, cw, ch, cell);
                }
            }
            if (!things.Written() || !ground.Written()) return fail("the files could not be written (no room on the disk?)");
            for (auto* w : { &things, &ground }) {
                std::filesystem::rename(w->part, w->to, ec);
                if (ec) return fail("the files could not be put in place");
                out.bytes += static_cast<std::size_t>(std::filesystem::file_size(w->to, ec));
            }
            from += share;
            a_progress.done = from;
        }
        a_progress.done = 1.0f;
        out.ok = true;
        out.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        return out;
    }
}
