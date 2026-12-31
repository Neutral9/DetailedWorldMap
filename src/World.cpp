#include "World.h"

#include <Windows.h>
#include <compressapi.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

namespace World
{
    namespace
    {
        // packed in pieces of 512 KB, each with its size before it (as large as it was: left as it is)
        bool Unpack(const std::uint8_t* a_from, std::size_t a_size, std::vector<std::uint8_t>& a_to)
        {
            constexpr std::size_t kPiece = 65536 * 8;
            DECOMPRESSOR_HANDLE   with = nullptr;
            if (!CreateDecompressor(COMPRESS_ALGORITHM_XPRESS_HUFF | COMPRESS_RAW, nullptr, &with)) {
                return false;
            }
            std::size_t at = 0;
            bool        good = true;
            for (std::size_t to = 0; to < a_to.size() && good; to += kPiece) {
                const auto    n = std::min(kPiece, a_to.size() - to);
                std::uint32_t size = 0;
                good = at + 4 <= a_size;
                if (good) {
                    std::memcpy(&size, a_from + at, 4);
                    at += 4;
                    good = size <= n && at + size <= a_size;
                }
                if (good && size == n) {
                    std::memcpy(a_to.data() + to, a_from + at, n);
                } else if (good) {
                    SIZE_T out = 0;
                    good = Decompress(with, a_from + at, size, a_to.data() + to, n, &out) && out == n;
                }
                at += size;
            }
            CloseDecompressor(with);
            return good;
        }

        // heights kept as the differences from their neighbours, all the low bytes, then the high ones
        void Heights(const std::uint8_t* a_from, int a_wide, int a_high, std::vector<std::uint16_t>& a_to)
        {
            const auto w = static_cast<std::size_t>(a_wide), points = w * static_cast<std::size_t>(a_high);
            a_to.resize(points);
            for (std::size_t i = 0; i < points; ++i) {
                const auto z = static_cast<std::uint32_t>(a_from[i] | a_from[points + i] << 8);
                const auto d = (z >> 1) ^ (0u - (z & 1u));
                const auto left = i % w ? a_to[i - 1] : 0u, down = i >= w ? a_to[i - w] : 0u, both = i % w && i >= w ? a_to[i - w - 1] : 0u;
                a_to[i] = static_cast<std::uint16_t>(d + left + down - both);
            }
        }

        // a block: its size packed, unpacked, then itself
        bool Block(std::ifstream& a_file, std::vector<std::uint8_t>& a_to, std::size_t a_size)
        {
            std::uint32_t n[2]{};
            if (!a_file.read(reinterpret_cast<char*>(n), sizeof(n)) || n[1] != a_size || n[0] > a_size + a_size / 64 + 4096) {
                return false;
            }
            std::vector<std::uint8_t> packed(n[0]);
            a_to.resize(a_size);
            return a_file.read(reinterpret_cast<char*>(packed.data()), n[0]) && Unpack(packed.data(), packed.size(), a_to);
        }

        // things kept byte by byte apart (all the first bytes, all the second...)
        template <class T>
        bool Things(std::ifstream& a_file, std::vector<T>& a_to, std::size_t a_count)
        {
            constexpr std::size_t     kEach = sizeof(T) == sizeof(Model) ? sizeof(T) : 4;  // (a model's record as a whole, all else by fours)
            std::vector<std::uint8_t> raw;
            if (!Block(a_file, raw, a_count * sizeof(T))) {
                return false;
            }
            a_to.resize(a_count);
            const auto        to = reinterpret_cast<std::uint8_t*>(a_to.data());
            const std::size_t n = raw.size() / kEach;
            for (std::size_t b = 0; b < kEach; ++b) {
                const auto* from = raw.data() + b * n;
                for (std::size_t i = 0; i < n; ++i) {
                    to[i * kEach + b] = from[i];
                }
            }
            return true;
        }

        bool ReadLand(const std::filesystem::path& a_path, Data& a_out)
        {
            struct
            {
                std::uint32_t magic, version;
                std::int32_t  x, y, wide, high;
                float         step, low, unit;
            } h{};
            std::ifstream file(a_path, std::ios::binary);
            if (!file.read(reinterpret_cast<char*>(&h), sizeof(h)) || h.magic != 'WWMD' || h.version != 4 || h.wide <= 0 || h.high <= 0 || h.wide > 500 || h.high > 500 || h.step != kStep || !std::isfinite(h.low) || !std::isfinite(h.unit)) {
                return false;
            }
            a_out.x = h.x, a_out.y = h.y, a_out.wide = h.wide, a_out.high = h.high, a_out.low = h.low, a_out.unit = h.unit;
            const auto side = [](int a_cells, int a_points) { return static_cast<std::size_t>(a_cells * a_points + 1); };
            if (!Block(file, a_out.present, static_cast<std::size_t>(h.wide * h.high)) || !Block(file, a_out.snow, side(h.wide, kSide) * side(h.high, kSide)) || !Block(file, a_out.hues, static_cast<std::size_t>(h.wide * h.high * kHues * kHues / 2))) {
                return false;
            }
            for (int i = 0; i < kLevels; ++i) {
                const int                 cell = kSide >> i;
                const auto                points = side(h.wide, cell) * side(h.high, cell);
                std::vector<std::uint8_t> raw;
                if (!Block(file, raw, points * 3)) {
                    return false;
                }
                Heights(raw.data(), h.wide * cell + 1, h.high * cell + 1, a_out.levels[i].heights);
                a_out.levels[i].codes.assign(raw.begin() + static_cast<std::ptrdiff_t>(points * 2), raw.end());
            }
            return true;
        }

        bool ReadModels(const std::filesystem::path& a_path, Data& a_out)
        {
            std::uint32_t h[7]{};  // magic, version, how many models, things, vertices, corners, the roads' corners
            std::ifstream file(a_path, std::ios::binary);
            if (!file.read(reinterpret_cast<char*>(h), sizeof(h)) || h[0] != 'TTMD' || h[1] != 5 || h[2] > 100000 || h[3] > 10000000 || h[4] > 50000000 || h[5] > 200000000 || h[6] > 10000000 ||
                !Things(file, a_out.models, h[2]) || !Things(file, a_out.verts, static_cast<std::size_t>(h[4]) * 3) || !Things(file, a_out.indices, h[5]) || !Things(file, a_out.which, h[3]) ||
                !Things(file, a_out.places, h[3]) || !Things(file, a_out.bounds, h[3]) || !Things(file, a_out.roads, static_cast<std::size_t>(h[6]) * 3)) {
                return false;
            }
            std::uint32_t last = 0;
            for (auto& i : a_out.indices) {  // each as its difference from the one before
                last += (i >> 1) ^ (0u - (i & 1u));
                i = last;
            }
            for (const auto& m : a_out.models) {
                for (int i = 0; i < kLods; ++i) {
                    if (m.kind > 5 || m.base < 0 || m.first[i] > h[5] || m.count[i] > h[5] - m.first[i]) {
                        return false;
                    }
                }
            }
            // the cells' own: by where each stands
            const auto cells = static_cast<std::size_t>(a_out.wide * a_out.high);
            a_out.starts.assign(cells + 1, 0);
            std::size_t before = 0;
            for (std::size_t i = 0; i < a_out.which.size(); ++i) {
                const auto& p = a_out.places[i];
                const int   x = std::clamp(static_cast<int>(std::floor(p[3] / kCell)) - a_out.x, 0, a_out.wide - 1), y = std::clamp(static_cast<int>(std::floor(p[7] / kCell)) - a_out.y, 0, a_out.high - 1);
                const auto  cell = static_cast<std::size_t>(y * a_out.wide + x);
                if (a_out.which[i] >= a_out.models.size() || cell < before) {
                    return false;
                }
                before = cell;
                ++a_out.starts[cell + 1];
            }
            for (std::size_t i = 0; i < cells; ++i) {
                a_out.starts[i + 1] += a_out.starts[i];
            }
            return true;
        }
    }

    bool Read(const std::filesystem::path& a_folder, Data& a_out)
    {
        return ReadLand(a_folder / "world.dmw", a_out) && ReadModels(a_folder / "world.dmt", a_out);
    }
}
