#include "Tones.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace Tones
{
    using namespace GameFiles;

    namespace
    {
        struct Sum
        {
            double r = 0, g = 0, b = 0, w = 0;
            void   Add(double a_r, double a_g, double a_b, double a_w) { r += a_r * a_w, g += a_g * a_w, b += a_b * a_w, w += a_w; }
        };

        // how much a point counts by its alpha (0 .. 1): what is see-through has any colour at all
        double Weight(double a_alpha) { return a_alpha < 0.25 ? 0.002 : a_alpha; }

        // a block of 4 x 4 of the old kind; a_alpha: of its points (null: all solid)
        void Bc1(const u8* p, const double* a_alpha, bool a_four, Sum& a_to)
        {
            const u32 c0 = p[0] | p[1] << 8, c1 = p[2] | p[3] << 8;
            double    c[4][4];
            const auto open = [](u32 v, double* to) { to[0] = (v >> 11) / 31.0, to[1] = (v >> 5 & 63) / 63.0, to[2] = (v & 31) / 31.0, to[3] = 1.0; };
            open(c0, c[0]), open(c1, c[1]);
            for (int k = 0; k < 3; ++k) {
                if (a_four || c0 > c1) c[2][k] = (2 * c[0][k] + c[1][k]) / 3, c[3][k] = (c[0][k] + 2 * c[1][k]) / 3;
                else c[2][k] = (c[0][k] + c[1][k]) / 2, c[3][k] = 0;
            }
            c[2][3] = 1.0, c[3][3] = a_four || c0 > c1 ? 1.0 : 0.0;
            u32 bits;
            std::memcpy(&bits, p + 4, 4);
            for (int i = 0; i < 16; ++i, bits >>= 2) {
                const auto& q = c[bits & 3];
                a_to.Add(q[0], q[1], q[2], Weight(a_alpha ? a_alpha[i] : q[3]));
            }
        }

        void Alphas(const u8* p, double (&a_to)[16])
        {
            double a[8]{ p[0] / 255.0, p[1] / 255.0 };
            if (p[0] > p[1]) for (int i = 1; i < 7; ++i) a[i + 1] = ((7 - i) * a[0] + i * a[1]) / 7;
            else { for (int i = 1; i < 5; ++i) a[i + 1] = ((5 - i) * a[0] + i * a[1]) / 5; a[6] = 0, a[7] = 1; }
            u64 bits = 0;
            std::memcpy(&bits, p + 2, 6);
            for (int i = 0; i < 16; ++i, bits >>= 3) a_to[i] = a[bits & 7];
        }

        struct Bits
        {
            const u8* p;
            int       at = 0;
            u32       Take(int a_n) { u32 v = 0; for (int i = 0; i < a_n; ++i, ++at) v |= static_cast<u32>(p[at >> 3] >> (at & 7) & 1) << i; return v; }
        };

        // the newer kind: the middle of its ends. Close enough over many blocks; the commonest form point by point
        void Bc7(const u8* p, Sum& a_to)
        {
            struct Mode { int parts, partBits, turn, which, colour, alpha, each, shared; };
            static constexpr Mode kModes[8]{ { 3, 4, 0, 0, 4, 0, 1, 0 }, { 2, 6, 0, 0, 6, 0, 0, 1 }, { 3, 6, 0, 0, 5, 0, 0, 0 }, { 2, 6, 0, 0, 7, 0, 1, 0 }, { 1, 0, 2, 1, 5, 6, 0, 0 }, { 1, 0, 2, 0, 7, 8, 0, 0 }, { 1, 0, 0, 0, 7, 7, 1, 0 }, { 2, 6, 0, 0, 5, 5, 1, 0 } };
            int m = 0;
            while (m < 8 && !(p[0] >> m & 1)) ++m;
            if (m == 8) return;
            const auto& o = kModes[m];
            Bits        in{ p, m + 1 };
            in.Take(o.partBits);
            const u32 turn = in.Take(o.turn);
            in.Take(o.which);
            const int ends = o.parts * 2;
            u32       v[4][6]{};
            for (int k = 0; k < 3; ++k) for (int e = 0; e < ends; ++e) v[k][e] = in.Take(o.colour);
            if (o.alpha) for (int e = 0; e < ends; ++e) v[3][e] = in.Take(o.alpha);
            int c = o.colour, a = o.alpha;
            if (o.each || o.shared) {
                u32 low[6]{};
                if (o.each) for (int e = 0; e < ends; ++e) low[e] = in.Take(1);
                else for (int e = 0; e < ends; e += 2) low[e] = low[e + 1] = in.Take(1);
                for (int e = 0; e < ends; ++e) { for (int k = 0; k < 3; ++k) v[k][e] = v[k][e] << 1 | low[e]; if (a) v[3][e] = v[3][e] << 1 | low[e]; }
                ++c, a += a ? 1 : 0;
            }
            double q[4][6];
            for (int e = 0; e < ends; ++e) {
                for (int k = 0; k < 3; ++k) q[k][e] = v[k][e] / static_cast<double>((1 << c) - 1);
                q[3][e] = a ? v[3][e] / static_cast<double>((1 << a) - 1) : 1.0;
                if (turn) std::swap(q[3][e], q[turn - 1][e]);
            }
            if (m == 6) {
                for (int i = 0; i < 16; ++i) {
                    const double t = in.Take(i ? 4 : 3) / 15.0;
                    const auto   mix = [&](int k) { return q[k][0] + (q[k][1] - q[k][0]) * t; };
                    a_to.Add(mix(0), mix(1), mix(2), Weight(mix(3)));
                }
                return;
            }
            for (int e = 0; e < ends; ++e) a_to.Add(q[0][e], q[1][e], q[2][e], Weight(q[3][e]) * 16.0 / ends);
        }
    }

    Tone Mean(const Bytes& a_head, const Bytes& a_tail)
    {
        if (a_head.size() < 128 || std::memcmp(a_head.data(), "DDS ", 4) != 0) return {};
        const auto at = [&](std::size_t i) { u32 v = 0; if (i + 4 <= a_head.size()) std::memcpy(&v, a_head.data() + i, 4); return v; };
        const u32  high = at(12), wide = at(16), mips = std::clamp(at(28), 1u, 16u), flags = at(80), code = at(84), each = at(88);
        enum { kNone, kBc1, kBc2, kBc3, kBc7, kPlain } form = kNone;
        u32 mask[4]{ at(92), at(96), at(100), at(104) }, bytes = each / 8;
        if (flags & 4) {
            char name[4];
            std::memcpy(name, &code, 4);
            if (!std::memcmp(name, "DXT1", 4)) form = kBc1;
            else if (!std::memcmp(name, "DXT2", 4) || !std::memcmp(name, "DXT3", 4)) form = kBc2;
            else if (!std::memcmp(name, "DXT4", 4) || !std::memcmp(name, "DXT5", 4)) form = kBc3;
            else if (!std::memcmp(name, "DX10", 4)) {
                switch (at(128)) {
                case 70: case 71: case 72: form = kBc1; break;
                case 73: case 74: case 75: form = kBc2; break;
                case 76: case 77: case 78: form = kBc3; break;
                case 97: case 98: case 99: form = kBc7; break;
                case 27: case 28: case 29: form = kPlain, bytes = 4, mask[0] = 0xFF, mask[1] = 0xFF00, mask[2] = 0xFF0000, mask[3] = 0xFF000000; break;
                case 87: case 90: case 91: form = kPlain, bytes = 4, mask[0] = 0xFF0000, mask[1] = 0xFF00, mask[2] = 0xFF, mask[3] = 0xFF000000; break;
                case 88: case 92: case 93: form = kPlain, bytes = 4, mask[0] = 0xFF0000, mask[1] = 0xFF00, mask[2] = 0xFF, mask[3] = 0; break;
                default: break;
                }
            }
        } else if (mask[0] && bytes >= 2 && bytes <= 4) {
            form = kPlain;
            if (!(flags & 1)) mask[3] = 0;
            if (!mask[1]) mask[1] = mask[2] = mask[0];  // (one light alone)
        }
        if (form == kNone || !wide || !high || wide > 16384 || high > 16384) return {};
        const std::size_t block = form == kBc1 ? 8 : 16;
        const auto        size = [&](u32 l) { const std::size_t w = std::max(wide >> l, 1u), h = std::max(high >> l, 1u); return form == kPlain ? w * h * bytes : (w + 3) / 4 * ((h + 3) / 4) * block; };
        // the largest of the small pictures that is there whole; a file without any: its last lines
        std::size_t past = 0, from = 0, length = 0;
        for (u32 l = mips; l-- > 0;) {
            const auto n = size(l);
            if (past + n > a_tail.size() || (std::max(wide >> l, high >> l) > 32 && length)) break;
            past += n, from = a_tail.size() - past, length = n;
        }
        if (!length) {
            const auto unit = form == kPlain ? static_cast<std::size_t>(bytes) : block;
            length = a_tail.size() / unit * unit, from = a_tail.size() - length;
        }
        Sum       sum;
        const u8* p = a_tail.data() + from;
        if (form == kPlain) {
            const auto part = [](u32 v, u32 m) { if (!m) return 1.0; const int s = std::countr_zero(m); return (v & m) >> s == 0 ? 0.0 : static_cast<double>((v & m) >> s) / static_cast<double>(m >> s); };
            for (std::size_t i = 0; i + bytes <= length; i += bytes) {
                u32 v = 0;
                std::memcpy(&v, p + i, bytes);
                sum.Add(part(v, mask[0]), part(v, mask[1]), part(v, mask[2]), Weight(part(v, mask[3])));
            }
        } else for (std::size_t i = 0; i + block <= length; i += block) {
            double alpha[16];
            switch (form) {
            case kBc1: Bc1(p + i, nullptr, false, sum); break;
            case kBc2: for (int k = 0; k < 16; ++k) alpha[k] = (p[i + static_cast<std::size_t>(k / 2)] >> (k % 2 * 4) & 15) / 15.0; Bc1(p + i + 8, alpha, true, sum); break;
            case kBc3: Alphas(p + i, alpha); Bc1(p + i + 8, alpha, true, sum); break;
            default: Bc7(p + i, sum); break;
            }
        }
        if (!(sum.w > 0)) return {};
        return { static_cast<float>(sum.r / sum.w), static_cast<float>(sum.g / sum.w), static_cast<float>(sum.b / sum.w), true };
    }

    std::uint16_t Pack(const Tone& a_tone)
    {
        if (!a_tone.there) return 0;
        const auto part = [](float v, int most) { return static_cast<int>(std::clamp(v, 0.0f, 1.0f) * static_cast<float>(most) + 0.5f); };
        return static_cast<std::uint16_t>(std::max(part(a_tone.r, 31) << 11 | part(a_tone.g, 63) << 5 | part(a_tone.b, 31), 1));
    }

    Tone Book::Of(const std::string& a_texture)
    {
        if (a_texture.empty()) return {};
        const auto at = a_texture.rfind("textures\\");  // (some name it by a whole path of somebody's disk)
        const auto name = at == std::string::npos ? "textures\\" + a_texture : a_texture.substr(at);
        {
            std::scoped_lock guard(lock);
            if (const auto it = known.find(name); it != known.end()) return it->second;
        }
        Bytes head, tail;
        Tone  tone;
        if (files.Ends(name, 148, 16384, head, tail)) tone = Mean(head, tail);
        std::scoped_lock guard(lock);
        return known.try_emplace(name, tone).first->second;
    }
}
