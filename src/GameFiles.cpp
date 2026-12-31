#include "GameFiles.h"

#include <Windows.h>
#include <algorithm>
#include <cstring>
#include <fstream>

namespace GameFiles
{
    // ---- unpacking (RFC 1951): a compressed record's fields
    namespace
    {
        struct Bits
        {
            const std::uint8_t* at;
            const std::uint8_t* end;
            std::uint64_t       hold = 0;
            int                 held = 0;
            int                 past = 0;  // bytes taken from past the end

            void Need(int a_n)
            {
                while (held < a_n) {
                    std::uint64_t b = 0;
                    if (at < end) {
                        b = *at++;
                    } else {
                        ++past;
                    }
                    hold |= b << held;
                    held += 8;
                }
            }
            std::uint32_t Take(int a_n)
            {
                Need(a_n);
                const auto v = static_cast<std::uint32_t>(hold & ((1ull << a_n) - 1));
                hold >>= a_n;
                held -= a_n;
                return v;
            }
        };

        struct Codes
        {
            static constexpr int kFast = 10;
            std::uint16_t        fast[1 << kFast];  // length << 12 | symbol (symbols under 4096); 0: longer
            std::uint16_t        count[16], symbol[320];

            bool Make(const std::uint8_t* a_lengths, int a_n)
            {
                std::fill(std::begin(count), std::end(count), std::uint16_t{});
                std::fill(std::begin(fast), std::end(fast), std::uint16_t{});
                for (int i = 0; i < a_n; ++i) {
                    ++count[a_lengths[i]];
                }
                count[0] = 0;
                int left = 1;
                for (int l = 1; l < 16; ++l) {
                    left = left * 2 - count[l];
                    if (left < 0) {
                        return false;
                    }
                }
                std::uint16_t offset[16]{};
                int           code[16]{};
                for (int l = 1; l < 15; ++l) {
                    offset[l + 1] = static_cast<std::uint16_t>(offset[l] + count[l]);
                }
                for (int l = 1, c = 0; l < 16; ++l) {
                    c = (c + count[l - 1]) << 1;
                    code[l] = c;
                }
                for (int i = 0; i < a_n; ++i) {
                    const int l = a_lengths[i];
                    if (l == 0) {
                        continue;
                    }
                    symbol[offset[l]++] = static_cast<std::uint16_t>(i);
                    const int c = code[l]++;
                    if (l <= kFast) {
                        int r = 0;
                        for (int k = 0; k < l; ++k) {
                            r |= ((c >> k) & 1) << (l - 1 - k);
                        }
                        for (; r < (1 << kFast); r += 1 << l) {
                            fast[r] = static_cast<std::uint16_t>(l << 12 | i);
                        }
                    }
                }
                return true;
            }

            int Next(Bits& a_b) const
            {
                a_b.Need(15);
                if (const auto f = fast[a_b.hold & ((1 << kFast) - 1)]) {
                    a_b.hold >>= f >> 12;
                    a_b.held -= f >> 12;
                    return f & 0xFFF;
                }
                int code = 0, first = 0, index = 0;
                for (int l = 1; l < 16; ++l) {
                    code |= static_cast<int>(a_b.hold & 1);
                    a_b.hold >>= 1;
                    --a_b.held;
                    if (code - count[l] < first) {
                        return symbol[index + (code - first)];
                    }
                    index += count[l];
                    first = (first + count[l]) << 1;
                    code <<= 1;
                }
                return -1;
            }
        };
    }

    bool Inflate(const std::uint8_t* a_in, std::size_t a_size, std::vector<std::uint8_t>& a_out, std::size_t a_length)
    {
        static constexpr std::uint16_t kLen[] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
        static constexpr std::uint8_t  kLenBits[] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
        static constexpr std::uint16_t kDist[] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
        static constexpr std::uint8_t  kDistBits[] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
        a_out.clear();
        if (a_size < 6 || a_length > (64u << 20)) {
            return false;
        }
        a_out.resize(a_length);
        std::size_t n = 0;
        Bits        b{ a_in + 2, a_in + a_size };
        for (bool last = false; !last;) {
            last = b.Take(1) != 0;
            const auto type = b.Take(2);
            if (type == 0) {
                b.Take(b.held & 7);
                const auto len = b.Take(16);
                b.Take(16);
                for (std::uint32_t i = 0; i < len; ++i) {
                    if (n >= a_length || b.past > 8) {
                        return false;
                    }
                    a_out[n++] = static_cast<std::uint8_t>(b.Take(8));
                }
                continue;
            }
            if (type == 3) {
                return false;
            }
            Codes        lit, dist;
            std::uint8_t lengths[320]{};
            if (type == 1) {
                std::fill(lengths, lengths + 144, std::uint8_t{ 8 });
                std::fill(lengths + 144, lengths + 256, std::uint8_t{ 9 });
                std::fill(lengths + 256, lengths + 280, std::uint8_t{ 7 });
                std::fill(lengths + 280, lengths + 288, std::uint8_t{ 8 });
                std::fill(lengths + 288, lengths + 318, std::uint8_t{ 5 });
                lit.Make(lengths, 288);
                dist.Make(lengths + 288, 30);
            } else {
                static constexpr std::uint8_t kOrder[] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
                const int                     nl = static_cast<int>(b.Take(5)) + 257, nd = static_cast<int>(b.Take(5)) + 1, nc = static_cast<int>(b.Take(4)) + 4;
                if (nl > 286 || nd > 30) {
                    return false;
                }
                for (int i = 0; i < nc; ++i) {
                    lengths[kOrder[i]] = static_cast<std::uint8_t>(b.Take(3));
                }
                if (!lit.Make(lengths, 19)) {
                    return false;
                }
                std::fill(std::begin(lengths), std::end(lengths), std::uint8_t{});
                for (int i = 0; i < nl + nd;) {
                    const int s = lit.Next(b);
                    if (s < 0 || b.past > 8) {
                        return false;
                    }
                    if (s < 16) {
                        lengths[i++] = static_cast<std::uint8_t>(s);
                        continue;
                    }
                    if (s == 16 && i == 0) {
                        return false;
                    }
                    const std::uint8_t what = s == 16 ? lengths[i - 1] : std::uint8_t{};
                    int                times = s == 16 ? 3 + static_cast<int>(b.Take(2)) : s == 17 ? 3 + static_cast<int>(b.Take(3)) : 11 + static_cast<int>(b.Take(7));
                    if (i + times > nl + nd) {
                        return false;
                    }
                    while (times-- > 0) {
                        lengths[i++] = what;
                    }
                }
                if (!lit.Make(lengths, nl) || !dist.Make(lengths + nl, nd)) {
                    return false;
                }
            }
            for (;;) {
                const int s = lit.Next(b);
                if (s < 0 || b.past > 8) {
                    return false;
                }
                if (s < 256) {
                    if (n >= a_length) {
                        return false;
                    }
                    a_out[n++] = static_cast<std::uint8_t>(s);
                    continue;
                }
                if (s == 256) {
                    break;
                }
                if (s > 285) {
                    return false;
                }
                const std::size_t len = kLen[s - 257] + b.Take(kLenBits[s - 257]);
                const int         ds = dist.Next(b);
                if (ds < 0 || ds > 29) {
                    return false;
                }
                const std::size_t back = kDist[ds] + b.Take(kDistBits[ds]);
                if (back > n || n + len > a_length) {
                    return false;
                }
                for (std::size_t i = 0; i < len; ++i, ++n) {
                    a_out[n] = a_out[n - back];
                }
            }
        }
        return n == a_length;
    }


    std::string Low(std::string a_path)
    {
        for (auto& c : a_path) c = c == '/' ? '\\' : c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
        return a_path;
    }

    Mapped::Mapped(const std::filesystem::path& a_path)
    {
        file = CreateFileW(a_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) { file = nullptr; return; }
        LARGE_INTEGER n{};
        if (!GetFileSizeEx(file, &n) || n.QuadPart == 0) return;
        map = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
        data = map ? static_cast<const u8*>(MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0)) : nullptr;
        size = data ? static_cast<std::size_t>(n.QuadPart) : 0;
    }

    Mapped::~Mapped()
    {
        if (data) UnmapViewOfFile(data);
        if (map) CloseHandle(map);
        if (file) CloseHandle(file);
    }

    namespace
    {
        // an LZ4 frame, as the archives keep a file
Bytes Lz4(const u8* s, size_t n, size_t want) { if (n < 7) return {};
    Bytes o; o.reserve(want); size_t i = 7 + ((s[4] & 8) ? 8 : 0); const bool sum = s[4] & 16;
    while (i + 4 <= n) { u32 k; memcpy(&k, s + i, 4); i += 4; if (!k) break; const bool raw = k >> 31; k &= 0x7fffffff; if (k > n - i) return {}; const u8 *p = s + i, *e = p + k; i += k + (sum ? 4 : 0);
        if (raw) { o.insert(o.end(), p, e); continue; }
        while (p < e) { u8 t = *p++; size_t l = t >> 4; if (l == 15) { u8 x; do { x = *p++; l += x; } while (x == 255); } if (l > (size_t)(e - p)) return {}; o.insert(o.end(), p, p + l); p += l; if (p >= e) break; size_t d = p[0] | p[1] << 8; p += 2; size_t m = t & 15; if (m == 15) { u8 x; do { x = *p++; m += x; } while (x == 255); } m += 4; if (d == 0 || d > o.size() || o.size() + m > want + 65536) return {}; size_t a = o.size() - d; for (; m; --m) o.push_back(o[a++]); } }
    return o;
}

        // one block of such a frame into its own room, till that is full. How much came; 0: broken
        std::size_t Unblock(const u8* p, std::size_t a_n, u8* a_to, std::size_t a_room)
        {
            const u8*   e = p + a_n;
            std::size_t n = 0;
            while (p < e && n < a_room) {
                const u8    t = *p++;
                std::size_t l = t >> 4;
                if (l == 15) for (u8 x = 255; x == 255 && p < e;) l += x = *p++;
                if (l > static_cast<std::size_t>(e - p)) return 0;
                std::memcpy(a_to + n, p, std::min(l, a_room - n));
                n += std::min(l, a_room - n), p += l;
                if (e - p < 2 || n >= a_room) break;
                const std::size_t d = p[0] | p[1] << 8;
                p += 2;
                std::size_t m = t & 15;
                if (m == 15) for (u8 x = 255; x == 255 && p < e;) m += x = *p++;
                m = std::min(m + 4, a_room - n);
                if (d == 0 || d > n) return 0;
                for (const u8* from = a_to + n - d; m; --m) a_to[n++] = *from++;
            }
            return n;
        }

        // a frame's first and last bytes, without the rest where its blocks do not lean on one another
        bool FrameEnds(const u8* s, std::size_t n, std::size_t a_whole, std::size_t a_first, std::size_t a_last, Bytes& a_head, Bytes& a_tail)
        {
            if (n < 15) return false;
            a_first = std::min(a_first, a_whole), a_last = std::min(a_last, a_whole);
            const std::size_t most = std::size_t{ 1 } << (8 + 2 * std::clamp(s[5] >> 4 & 7, 4, 7));
            if (!(s[4] & 32)) {
                const auto all = Lz4(s, n, a_whole);
                if (all.size() < a_whole) return false;
                a_head.assign(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(a_first)), a_tail.assign(all.end() - static_cast<std::ptrdiff_t>(a_last), all.end());
                return true;
            }
            std::vector<std::pair<std::size_t, u32>> blocks;
            for (std::size_t i = 7 + ((s[4] & 8) ? 8 : 0); i + 4 <= n;) {
                u32 k;
                std::memcpy(&k, s + i, 4);
                i += 4;
                if (!k) break;
                if ((k & 0x7FFFFFFF) > n - i) return false;
                blocks.emplace_back(i, k);
                i += (k & 0x7FFFFFFF) + ((s[4] & 16) ? 4 : 0);
            }
            if (blocks.empty()) return false;
            const auto open = [&](std::size_t b, std::size_t room, Bytes& to) {
                to.resize(room);
                const auto [at, k] = blocks[b];
                if (k >> 31) { to.resize(std::min<std::size_t>(room, k & 0x7FFFFFFF)), std::memcpy(to.data(), s + at, to.size()); return true; }
                const auto got = Unblock(s + at, k, to.data(), room);
                to.resize(got);
                return got > 0;
            };
            if (!open(0, std::min(a_first, most), a_head)) return false;
            a_tail.clear();
            for (std::size_t b = blocks.size(); b-- > 0 && a_tail.size() < a_last;) {
                Bytes one;
                if (!open(b, most, one)) return false;
                a_tail.insert(a_tail.begin(), one.begin(), one.end());
            }
            if (a_tail.size() > a_last) a_tail.erase(a_tail.begin(), a_tail.end() - static_cast<std::ptrdiff_t>(a_last));
            return true;
        }
    }

    Meshes::Meshes(const std::vector<std::filesystem::path>& a_archives, std::filesystem::path a_data) :
        data(std::move(a_data))
    {
        for (const auto& p : a_archives) Open(p);
    }

    void Meshes::Open(const std::filesystem::path& a_path)
    {
        auto f = std::make_unique<Mapped>(a_path);
        if (f->size < 36) return;
        u32 h[9];
        std::memcpy(h, f->data, sizeof(h));
        if (std::memcmp(h, "BSA", 4) != 0 || h[1] != 105 || (h[3] & 3) != 3) return;
        const u8 *p = f->data + 36, *end = f->data + f->size;
        const u8* dirs = p;
        if (static_cast<std::size_t>(end - p) < 24ull * h[4]) return;
        p += 24ull * h[4];
        std::vector<std::pair<std::string, Entry>> found;
        found.reserve(h[5]);
        for (u32 d = 0; d < h[4]; ++d) {
            u32 count;
            std::memcpy(&count, dirs + 24ull * d + 8, 4);
            if (p >= end) return;
            const u8 length = *p++;
            if (static_cast<std::size_t>(end - p) < length + 16ull * count) return;
            const std::string dir(reinterpret_cast<const char*>(p), length ? length - 1u : 0u);
            p += length;
            for (u32 i = 0; i < count; ++i, p += 16) {
                u32 r[2];
                std::memcpy(r, p + 8, 8);
                found.emplace_back(dir, Entry{ static_cast<u32>(archives.size()), r[0], r[1], h[3] });
            }
        }
        if (static_cast<std::size_t>(end - p) < h[7]) return;
        const u8* names = p + h[7];
        for (auto& [dir, entry] : found) {
            const auto* z = static_cast<const u8*>(std::memchr(p, 0, static_cast<std::size_t>(names - p)));
            if (!z) return;
            auto key = Low(dir + "\\" + std::string(reinterpret_cast<const char*>(p), static_cast<std::size_t>(z - p)));
            p = z + 1;
            if (key.ends_with(".nif") || key.ends_with(".swf") || (key.ends_with(".dds") && !key.ends_with("_n.dds"))) files[std::move(key)] = entry;
        }
        archives.push_back(std::move(f));
    }

    bool Meshes::Load(const std::string& a_model, Bytes& a_out) const
    {
        const auto key = a_model.starts_with("meshes\\") ? a_model : "meshes\\" + a_model;
        if (!data.empty()) {
            std::ifstream f(data / key, std::ios::binary);
            if (f) {
                f.seekg(0, std::ios::end);
                const auto n = static_cast<std::streamoff>(f.tellg());
                f.seekg(0);
                if (n > 0) {
                    a_out.resize(static_cast<std::size_t>(n));
                    if (f.read(reinterpret_cast<char*>(a_out.data()), n)) return true;
                }
            }
        }
        return Read(key, a_out);
    }

    bool Meshes::Read(const std::string& a_file, Bytes& a_out) const
    {
        const auto it = files.find(a_file);
        if (it == files.end()) return false;
        const auto& e = it->second;
        const auto& f = *archives[e.archive];
        std::size_t n = e.size & 0x3FFFFFFF, at = e.at;
        if (at > f.size || n > f.size - at || n < 5) return false;
        if (e.flags & 0x100) {
            const std::size_t skip = 1ull + f.data[at];  // its name before it
            if (skip + 4 > n) return false;
            at += skip, n -= skip;
        }
        if (((e.flags & 4) != 0) != ((e.size & 0x40000000) != 0)) {
            u32 whole;
            std::memcpy(&whole, f.data + at, 4);
            if (whole > (256u << 20)) return false;
            a_out = Lz4(f.data + at + 4, n - 4, whole);
        } else {
            a_out.assign(f.data + at, f.data + at + n);
        }
        return !a_out.empty();
    }

    bool Meshes::Ends(const std::string& a_file, std::size_t a_first, std::size_t a_last, Bytes& a_head, Bytes& a_tail) const
    {
        if (!data.empty()) {
            std::ifstream f(data / a_file, std::ios::binary);
            if (f) {
                f.seekg(0, std::ios::end);
                const auto n = static_cast<std::size_t>(std::max<std::streamoff>(f.tellg(), 0));
                a_head.resize(std::min(a_first, n)), a_tail.resize(std::min(a_last, n));
                f.seekg(0);
                f.read(reinterpret_cast<char*>(a_head.data()), static_cast<std::streamsize>(a_head.size()));
                f.seekg(static_cast<std::streamoff>(n - a_tail.size()));
                if (n && f.read(reinterpret_cast<char*>(a_tail.data()), static_cast<std::streamsize>(a_tail.size()))) return true;
            }
        }
        const auto it = files.find(a_file);
        if (it == files.end()) return false;
        const auto& e = it->second;
        const auto& f = *archives[e.archive];
        std::size_t n = e.size & 0x3FFFFFFF, at = e.at;
        if (at > f.size || n > f.size - at || n < 5) return false;
        if (e.flags & 0x100) {
            const std::size_t skip = 1ull + f.data[at];
            if (skip + 4 > n) return false;
            at += skip, n -= skip;
        }
        if (((e.flags & 4) != 0) != ((e.size & 0x40000000) != 0)) {
            u32 whole;
            std::memcpy(&whole, f.data + at, 4);
            return whole <= (256u << 20) && FrameEnds(f.data + at + 4, n - 4, whole, a_first, a_last, a_head, a_tail);
        }
        a_head.assign(f.data + at, f.data + at + std::min(a_first, n)), a_tail.assign(f.data + at + n - std::min(a_last, n), f.data + at + n);
        return true;
    }
}
