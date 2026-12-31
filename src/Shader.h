#pragma once

// what the world is drawn with (Render.cpp fills in the constants)
namespace Shader
{
    constexpr char kText[] = R"(
cbuffer C : register(b0)
{
    float4 row0, row1, row2;  // world point -> clip space (seen straight from afar)
    float4 size;              // xy the picture's (px), z materials told apart, w how strong corners and edges are
    float4 road;              // x widened by this many world units, y how far more it may lie over or under the ground on it, w on
    float4 snowMap;           // where the land is snow: xy its corner, z texels a world unit, w ...of the rim's sheet
    float4 sunX, sunY, sunZ;  // world point -> the sun's map (clip space)
    float4 sunDir;            // towards the sun, w the light's colour: 0 the sun's .. 1 the moon's
    float4 sunLook;           // x how dark its shadows, y world units a texel, z a texel's size (0..1), w 1: their edges softened
    float4 around;            // x 1: the sea round the lands, 0: a plain dark ground
};
cbuffer K : register(b1)
{
    float4 kind;  // x: 0 objects, 1 land, 2 water, 3 crowns, 4 bushes, 5 grass
};
Texture2D<float2> roadMask : register(t0);  // per pixel: a road drawn there, its height
Texture2D<float>  sunMap : register(t5);    // what the sun sees: how far off the first thing in its way is
Texture2D<float>  snowTex : register(t9);
Texture2D<float>  rimTex : register(t10);  // 0 past a sheet's rim .. 1 well within it
SamplerComparisonState sunCmp : register(s0);

float Hash(float2 p)
{
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float Noise(float2 p)
{
    float2 i = floor(p);
    float2 f = frac(p);
    float2 u = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(Hash(i), Hash(i + float2(1, 0)), u.x), lerp(Hash(i + float2(0, 1)), Hash(i + float2(1, 1)), u.x), u.y);
}

struct VSOut
{
    float4                pos : SV_Position;
    float3                world : TEXCOORD0;
    nointerpolation float tint : TEXCOORD1;  // what grows: 1 snowy, 2 autumn, 3 dead; an object: its material
};

VSOut Project(float3 w, float tint)
{
    VSOut  o;
    float4 q = float4(w, 1.0);
    o.pos = float4(dot(row0, q), dot(row1, q), dot(row2, q), 1.0);
    o.world = w;
    o.tint = tint;
    return o;
}

// a model's vertex placed by its instance (its space -> the world: three rows)
struct VSIn
{
    float3 p : POSITION;
    float4 r0 : ROW0;
    float4 r1 : ROW1;
    float4 r2 : ROW2;
    float4 extra : EXTRA;  // w: the tint, below nought
};

VSOut VS(VSIn v)
{
    float4 q = float4(v.p, 1.0);
    return Project(float3(dot(v.r0, q), dot(v.r1, q), dot(v.r2, q)), -v.extra.w);
}

// the sun's map: depth alone
float4 VSSun(VSIn v) : SV_Position
{
    float4 q = float4(v.p, 1.0);
    float4 w = float4(dot(v.r0, q), dot(v.r1, q), dot(v.r2, q), 1.0);
    return float4(dot(sunX, w), dot(sunY, w), dot(sunZ, w), 1.0);
}

VSOut VSRoad(float3 p : POSITION)
{
    return Project(p, 0.0);
}

float2 PSRoad(VSOut i) : SV_Target
{
    return float2(1.0, i.world.z);
}

// a triangle over the whole picture
float4 VSAll(uint id : SV_VertexID) : SV_Position
{
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

// how much of the land there is snow, 0 .. 1
float SnowAt(float2 xy)
{
    float2 t = (xy - snowMap.xy) * snowMap.z;
    int2   p = int2(floor(t));
    float2 f = t - p;
    float  s = lerp(lerp(snowTex.Load(int3(p, 0)), snowTex.Load(int3(p + int2(1, 0), 0)), f.x), lerp(snowTex.Load(int3(p + int2(0, 1), 0)), snowTex.Load(int3(p + int2(1, 1), 0)), f.x), f.y);
    return smoothstep(0.2, 0.75, s + (Noise(xy / 90.0) - 0.5) * 0.25);
}

// how much of the map is there: past its sheets' rims there is the sea, all the way out
float RimAt(float2 xy)
{
    float2 t = (xy - snowMap.xy) * snowMap.w - 0.5;
    int2   p = int2(floor(t));
    float2 f = t - p;
    float  e = lerp(lerp(rimTex.Load(int3(p, 0)), rimTex.Load(int3(p + int2(1, 0), 0)), f.x), lerp(rimTex.Load(int3(p + int2(0, 1), 0)), rimTex.Load(int3(p + int2(1, 1), 0)), f.x), f.y);
    if (e > 0.996) {
        return 1.0;
    }
    float n = Noise(xy / 9000.0) * 0.5 + Noise(xy / 3100.0 + 7.0) * 0.3 + Noise(xy / 1000.0 + 3.0) * 0.2;
    return smoothstep(0.0, 1.0, saturate(e * 1.9 - n * 0.9));
}

// how much of the sun a surface gets, 0 .. 1 (n: its normal, towards the view)
float Sunlit(float3 w, float3 n)
{
    bool   soft = sunLook.w > 0.5;
    float4 q = float4(w + n * (sunLook.y * (soft ? 2.6 : 1.2) + 1.5), 1.0);
    float2 uv = float2(dot(sunX, q) * 0.5 + 0.5, 0.5 - dot(sunY, q) * 0.5);
    float  z = saturate(dot(sunZ, q)) - 0.00006;
    if (!soft) {
        return sunMap.SampleCmpLevelZero(sunCmp, uv, z);
    }
    float sum = 0.0;
    [unroll] for (int y = -1; y <= 1; ++y) {
        [unroll] for (int x = -1; x <= 1; ++x) {
            sum += (2 - abs(x)) * (2 - abs(y)) * sunMap.SampleCmpLevelZero(sunCmp, uv + float2(x, y) * sunLook.z * 1.4, z);
        }
    }
    return sum / 16.0;
}

// strokes: parallel lines across u, about 1.5 px wide, fast in the world; the spacing snaps to powers of two and the two
// nearest blend as the zoom changes
float StrokeAt(float u, float spacing, float pix)
{
    float d = abs(frac(u / spacing + 0.5) - 0.5) * spacing / pix;
    return 1.0 - smoothstep(0.35, 1.1, d);
}

float WaterLines(float3 w, float pix)
{
    float u = w.y + sin(w.x / 260.0) * 45.0 + sin(w.x / 97.0 + 1.3) * 12.0;
    float lv = log2(max(9.0 * pix, 1e-3));
    float s0 = exp2(floor(lv));
    float wobble = sin(w.x / (s0 * 5.0)) * s0 * 0.12;
    return lerp(StrokeAt(u + wobble, s0, pix), StrokeAt(u + wobble, s0 * 2.0, pix), frac(lv)) * (0.45 + 0.55 * Noise(w.xy / 300.0));
}

// a road there at the surface's height (not one under a roof, nor a bridge's above)
float RoadAt(int2 p, float z)
{
    float2 r = roadMask.Load(int3(p, 0));
    return r.x * (1.0 - smoothstep(60.0, 140.0, abs(z - r.y) - road.y));
}

static const float2 kAround[8] = { float2(1, 0), float2(-1, 0), float2(0, 1), float2(0, -1),
                                   float2(0.7071, 0.7071), float2(-0.7071, 0.7071), float2(0.7071, -0.7071), float2(-0.7071, -0.7071) };

// a road on the pixel, the road widened by r px
float RoadFill(int2 p, float z, float r)
{
    float f = RoadAt(p, z);
    if (r >= 1.0) {
        [unroll] for (int k = 0; k < 8; ++k) {
            f = max(f, RoadAt(p + int2(round(kAround[k] * r)), z));
        }
    }
    return f;
}
)"
                                 R"(
// an object's tone by its material
static const float3 kTone[10] = { float3(1.0, 1.0, 1.0), float3(0.86, 0.70, 0.53), float3(0.66, 0.60, 0.53), float3(0.68, 0.74, 0.80), float3(1.04, 1.03, 1.0),
                                  float3(0.86, 0.86, 0.86), float3(0.72, 0.69, 0.55), float3(1.0, 0.68, 0.56), float3(1.22, 1.26, 1.32), float3(0.58, 0.48, 0.38) };

// the light's colour: warm by day, the shade a little cooler; the moon's by night
float3 LightOf(float shadow)
{
    return lerp(lerp(float3(1.08, 1.00, 0.86), float3(0.97, 0.98, 1.00), shadow), lerp(float3(0.62, 0.82, 1.24), float3(0.50, 0.68, 1.12), shadow), sunDir.w);
}

float3 Water(float2 xy, float pix, float shadow)
{
    float t = saturate(0.16 * (0.9 + 0.3 * WaterLines(float3(xy, 0.0), pix)) * (1.0 - 0.3 * shadow) * (0.93 + 0.07 * Noise(xy / 37.0)));
    return lerp(lerp(float3(0.045, 0.042, 0.036), float3(0.93, 0.87, 0.73), t * t * (3.0 - 2.0 * t)), float3(0.200, 0.260, 0.294), 0.70) * LightOf(shadow);
}

// the world point a pixel shows (d: its depth)
float3 WorldAt(float2 pos, float d)
{
    float3 a = float3(pos.x / size.x * 2.0 - 1.0 - row0.w, 1.0 - pos.y / size.y * 2.0 - row1.w, d - row2.w);
    float3 x = cross(row1.xyz, row2.xyz), y = cross(row2.xyz, row0.xyz), z = cross(row0.xyz, row1.xyz);
    return (x * a.x + y * a.y + z * a.z) / dot(row0.xyz, x);
}

// the sea a pixel would show if nothing stood in it (its level: Skyrim's): the same whatever is drawn there, so that what
// goes into it past a rim leaves no trace
float3 SeaAt(float2 pos)
{
    if (around.x < 0.5) {
        return float3(0.064, 0.060, 0.054);
    }
    float3 w = WorldAt(pos, 0.0), v = cross(row0.xyz, row1.xyz);
    float2 xy = w.xy - v.xy * ((w.z + 14000.0) / v.z);
    return Water(xy, max(max(fwidth(xy.x), fwidth(xy.y)), 1e-4), 0.0);
}

float4 PSSea(float4 pos : SV_Position) : SV_Target
{
    return float4(SeaAt(pos.xy), 1.0);
}

// what a surface looks like (what: K::kind's x; given: its normal, 0: its triangle's)
float4 Look(VSOut i, float what, float3 given)
{
    float3 w = i.world;
    float  rim = RimAt(w.xy);
    // what lies under the sea is seen through its surface: where that ends at the rim, one must not look in under it
    if (w.z < -14001.0) {
        float3 v = cross(row0.xyz, row1.xyz);
        rim = min(rim, RimAt(w.xy - v.xy * ((w.z + 14000.0) / v.z)));
    }
    clip(rim - 0.03);
    bool   isLand = what > 0.5 && what < 1.5, isWater = what > 1.5 && what < 2.5, isLeaf = what > 2.5;
    float3 n = dot(given, given) > 0.0 ? given : normalize(cross(ddx(w), ddy(w)));
    float  up = abs(n.z);
    float3 L = sunDir.xyz;
    // one side of a house lit, the other not (its normal towards the view), and where something stands in the sun's way, the
    // light of the sky alone
    float  light = 0.55 + 0.6 * abs(dot(n, L)), shadow = 0.0;
    if (sunLook.x > 0.0) {
        float3 f = dot(n, row2.xyz) > 0.0 ? -n : n;
        float  sun = saturate(dot(f, L));
        shadow = sun > 0.0 || isWater ? (1.0 - Sunlit(w, f)) * 0.78 * saturate(sunLook.x) : 0.0;
        light = lerp(light, 0.47 + 0.20 * (f.z * 0.5 + 0.5) + 0.44 * sun * (1.0 - shadow), saturate(sunLook.x));
        light *= 1.0 - 0.25 * shadow * max(sunLook.x - 1.0, 0.0);
    }
    float3 material = what < 0.5 && size.z > 0.5 ? kTone[clamp(int(i.tint + 0.5), 0, 9)] : float3(1.0, 1.0, 1.0);
    float  pix = max(max(fwidth(w.x), fwidth(w.y)), 1e-4);  // world units a pixel

    // a road: only where the surface is at its height and not too steep; its border softened over a pixel
    float onRoad = road.w * (isWater || isLeaf ? 0.0 : 1.0) * smoothstep(0.3, 0.6, up), roadFill = 0.0;
    if (onRoad > 0.0) {
        int2  p = int2(i.pos.xy);
        float widen = min(road.x / pix, 8.0), around = 0.0;
        [unroll] for (int k = 0; k < 8; ++k) {
            around += RoadFill(p + int2(round(kAround[k])), w.z, widen);
        }
        roadFill = (RoadFill(p, w.z, widen) * 0.5 + around * 0.0625) * onRoad;
    }

    // the palette of the game's own local map: one dark sepia, the land dark, what stands on it lighter, the roads lightest
    float grain = 0.93 + 0.07 * Noise(w.xy / 37.0);
    float3 col;
    if (isWater) {
        col = Water(w.xy, pix, shadow);
    } else {
        float tone = isLeaf ? lerp((what > 4.5 ? 0.47 : 0.40) * (0.88 + 0.24 * Noise(w.xy / 700.0)), 0.37, 0.6) : isLand ? 0.348 : 0.506;
        tone = lerp(tone * light, 0.752 * lerp(light, 1.0, 0.3), roadFill * 0.8);
        float t = saturate(tone * grain);
        col = lerp(float3(0.045, 0.042, 0.036), float3(0.93, 0.87, 0.73), t * t * (3.0 - 2.0 * t));
        col *= lerp(lerp(material, float3(1.0, 1.0, 1.0), 0.3), float3(1.0, 1.0, 1.0), roadFill);
        // snow: cold and light, on the land and on whatever lies open to the sky on it; a snowy tree keeps its green below
        float ground = SnowAt(w.xy);
        float snowy = isLeaf ? max(i.tint > 0.5 && i.tint < 1.5 ? 1.0 : 0.0, 0.5 * ground) * smoothstep(0.05, 0.45, up) :
                      isLand ? ground : max(i.tint > 7.5 && i.tint < 8.5 ? 1.0 : 0.0, ground * smoothstep(0.45, 0.8, up));
        float3 leaf = isLeaf ? float3(0.84, 1.0, 0.70) : float3(1.0, 1.0, 1.0);
        col = lerp(col * leaf, float3(0.56, 0.62, 0.69) * light * grain, snowy * 0.85 * (1.0 - 0.9 * roadFill));
        col *= isLeaf && i.tint > 1.5 ? (i.tint > 3.5 ? float3(0.70, 0.62, 0.53) : float3(1.08, 0.96, 0.74)) / leaf : float3(1.0, 1.0, 1.0);
        col *= LightOf(shadow);
    }
    return float4(lerp(SeaAt(i.pos.xy), col, rim), 1.0);
}

float4 PS(VSOut i) : SV_Target
{
    return Look(i, kind.x, float3(0.0, 0.0, 0.0));
}

// ---- the land: the whole world space on one grid of heights, drawn cell by cell
cbuffer Q : register(b3)
{
    float4 tile;  // xy the corner, z its lowest height, w a height's unit
    float4 grid;  // x points a cell, y world units from one to the next, w 0..1 lit as its triangles lie (seen from near)
};
Texture2D<float> landH : register(t6);  // the heights: n / 65535
Texture2D<uint>  landK : register(t7);  // a bit a point, eight in one: nothing there
Buffer<int2>     cells : register(t8);  // the ones drawn

float LandZ(int2 p)
{
    return tile.z + landH.Load(int3(p, 0)) * 65535.0 * tile.w;
}

struct LandOut
{
    VSOut  o;
    float2 g : TEXCOORD2;  // the point on the grid
};

uint Gone(int2 p)
{
    return landK.Load(int3(p.x >> 3, p.y, 0)) >> (p.x & 7) & 1;
}

LandOut VSLand(uint id : SV_VertexID, uint n : SV_InstanceID)
{
    uint    side = uint(grid.x) + 1;
    int2    p = cells[n] * int(grid.x) + int2(id % side, id / side);
    LandOut r;
    r.o = Project(float3(tile.xy + p * grid.y, LandZ(p)), 0.0);
    r.g = p;
    return r;
}

float4 PSLand(LandOut i) : SV_Target
{
    uint2 most;
    landH.GetDimensions(most.x, most.y);
    int2   b = clamp(int2(floor(i.g)), 0, int2(most) - 2);
    float4 z = float4(LandZ(b), LandZ(b + int2(1, 0)), LandZ(b + int2(0, 1)), LandZ(b + int2(1, 1)));
    if ((Gone(b) | Gone(b + int2(1, 0)) | Gone(b + int2(0, 1)) | Gone(b + int2(1, 1))) != 0) {
        discard;
    }
    // the slope from the points themselves: as fine as they are, however coarse the triangles
    float3 n = normalize(float3(z.x + z.z - z.y - z.w, z.x + z.y - z.z - z.w, 2.0 * grid.y));
    if (grid.w > 0.0) {
        float3 t = normalize(cross(ddx(i.o.world), ddy(i.o.world)));
        n = normalize(lerp(n, t.z < 0.0 ? -t : t, grid.w));
    }
    return Look(i.o, 1.0, n);
}

)"
                                 R"(
// ---- corners darkened, edges brightened, by the picture's own depth: only on what stands on the map (the stencil).
// Multiplied into the picture (0.5: as it was)
cbuffer P : register(b2)
{
    float4 cavity;  // x: the ring's radius (px), y: ...in world units, z: depth a world unit
};
Texture2DMS<float> depthMs : register(t3);
Texture2D<float>   depth1 : register(t4);

float DepthAt(int2 p, uint s, uniform bool ms)
{
    p = clamp(p, int2(0, 0), int2(size.xy) - 1);
    return ms ? depthMs.Load(p, s) : depth1.Load(int3(p, 0));
}

float4 Shade(float4 pos, uint s, uniform bool ms)
{
    int2  p = int2(pos.xy);
    float d = DepthAt(p, s, ms);
    if (d >= 0.99999) {
        discard;
    }
    // how the surface bends: what lies on opposite sides of the pixel nearer to the view than it is (a corner) or further
    // (a roof's edge). A slope bends nowhere, whichever way it leans; a whole house's height is no corner
    static const float2 kPairs[4] = { float2(1, 0), float2(0, 1), float2(0.7071, 0.7071), float2(0.7071, -0.7071) };
    float dark = 0.0, bright = 0.0;
    [unroll] for (int k = 0; k < 4; ++k) {
        int2  o = int2(round(kPairs[k] * cavity.x));
        float a = DepthAt(p + o, s, ms), b = DepthAt(p - o, s, ms);
        a = a >= 0.99999 ? d : a;
        b = b >= 0.99999 ? d : b;
        float bend = (d - 0.5 * (a + b)) / cavity.z / cavity.y;  // in the ring's own size
        dark += saturate(bend * 1.6 - 0.1) * saturate(2.0 - bend * 0.4);
        bright += saturate(-bend * 1.6 - 0.1);
    }
    float f = 1.0 + (0.07 * bright - 0.11 * dark) * size.w * RimAt(WorldAt(pos.xy, d).xy);
    return float4((saturate(f * 0.5)).xxx, 1.0);
}

float4 PSShade(float4 pos : SV_Position) : SV_Target
{
    return Shade(pos, 0, false);
}

// (each sample by itself: the lines it draws are as smooth as the edges)
float4 PSShadeMs(float4 pos : SV_Position, uint s : SV_SampleIndex) : SV_Target
{
    return Shade(pos, s, true);
}
)";
}
