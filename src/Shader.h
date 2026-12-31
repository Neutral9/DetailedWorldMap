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
    float4 around;            // x 1: the sea round the lands, 0: a plain dark ground; y how much of the textures' own colours, z 1: moods
    float4 tint;              // the water's own colour, w how much of it
    float4 stepX, stepY, stepZ;  // a pixel to the right, one down, all of the depth: so far in the world; w of the first: a pixel, units
    float4 air;               // the mood of a land that is there alone: the ground round it is in it too
};
cbuffer K : register(b1)
{
    float4 kind;  // y: which land; x: 0 objects, 1 land, 2 water, 3 crowns, 4 bushes, 5 grass
};
Texture2D<float2> roadMask : register(t0);  // per pixel: a road drawn there, its height
Texture2D<float>  sunMap : register(t5);    // what the sun sees: how far off the first thing in its way is
Texture2D<float>  snowTex : register(t9);
Texture2D<float>  rimTex : register(t10);  // 0 past a sheet's rim .. 1 well within it
Texture2D<float3> hueTex : register(t11);  // the land's colours, one every 256 units
Texture2D<float4> moodTex : register(t12);  // a cell's mood: a colour (0.5: as it is), how much of it
SamplerComparisonState sunCmp : register(s0);
Texture2D<float>  grainTex : register(t3);  // 256 x 256 chance numbers, again and again
SamplerState      grainWrap : register(s1);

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

// the like of it out of a texture (the colours' pass only)
float Grain(float2 p)
{
    float2 i = floor(p), f = p - i;
    return grainTex.SampleLevel(grainWrap, (i + f * f * (3.0 - 2.0 * f) + 0.5) / 256.0, 0);
}

// The picture is drawn in two goes. First what is where: each point's depth, which way its surface looks and what it is made of,
// nothing more, as most of it is hidden by the next thing. Then each point of the screen is given its colour, once
struct Thin
{
    float4               pos : SV_Position;
    nointerpolation uint what : TEXCOORD0;  // what grows: 1 snowy, 2 autumn, 3 dead; an object: its material; its texture's colour over that
    float                in_ : SV_ClipDistance0;
};

float RimAt(float2 xy);

// past its sheet's rim there is nothing. What lies under the sea is seen through its surface: where that ends, one must not look in under it
float InSheet(float3 w)
{
    float rim = RimAt(w.xy);
    [branch] if (w.z < -14001.0) {
        float3 v = cross(row0.xyz, row1.xyz);
        rim = min(rim, RimAt(w.xy - v.xy * ((w.z + 14000.0) / v.z)));
    }
    return rim;
}

float4 Placed(float3 w)
{
    float4 q = float4(w, 1.0);
    return float4(dot(row0, q), dot(row1, q), dot(row2, q), 1.0);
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

Thin VS(VSIn v)
{
    float4 q = float4(v.p, 1.0);
    float3 w = float3(dot(v.r0, q), dot(v.r1, q), dot(v.r2, q));
    Thin   o;
    o.pos = Placed(w);
    o.what = uint(0.5 - v.extra.w);
    o.in_ = InSheet(w) - 0.03;
    return o;
}

// the triangle's own normal, towards the view
float3 Flat(float z)
{
    float3 n = normalize(cross(stepX.xyz + stepZ.xyz * ddx(z), stepY.xyz + stepZ.xyz * ddy(z)));
    return dot(n, row2.xyz) > 0.0 ? -n : n;
}

// two numbers: a normal (across, up; towards the view what is left of it), what it is with its land
uint2 Packed(float3 n, uint what, uint kind_)
{
    int2 a = int2(round(clamp(float2(dot(n, normalize(row0.xyz)), dot(n, normalize(row1.xyz))), -1.0, 1.0) * 32767.0));
    return uint2((uint(a.x) & 0xFFFF) | uint(a.y) << 16, (what & 0xFFFFF) | kind_ << 20 | uint(kind.y) << 23 | 0x80000000);
}

float3 Unpacked(uint a)
{
    float2 n = float2(int(a << 16) >> 16, int(a) >> 16) / 32767.0;
    return normalize(row0.xyz) * n.x + normalize(row1.xyz) * n.y - normalize(row2.xyz) * sqrt(saturate(1.0 - dot(n, n)));
}

uint2 PS(Thin i) : SV_Target
{
    return Packed(Flat(i.pos.z), i.what, uint(kind.x));
}

// the sun's map: depth alone
float4 VSSun(VSIn v) : SV_Position
{
    float4 q = float4(v.p, 1.0);
    float4 w = float4(dot(v.r0, q), dot(v.r1, q), dot(v.r2, q), 1.0);
    return float4(dot(sunX, w), dot(sunY, w), dot(sunZ, w), 1.0);
}

struct Road
{
    float4 pos : SV_Position;
    float  z : TEXCOORD0;
};

Road VSRoad(float3 p : POSITION)
{
    Road o;
    o.pos = Placed(p);
    o.z = p.z;
    return o;
}

float2 PSRoad(Road i) : SV_Target
{
    return float2(1.0, i.z);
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
    return smoothstep(0.2, 0.75, s + (Grain(xy / 90.0) - 0.5) * 0.25);
}

float3 HueAt(float2 xy)
{
    float2 t = (xy - snowMap.xy) / 256.0 - 0.5;
    int2   p = int2(floor(t)), most;
    float2 f = t - p;
    hueTex.GetDimensions(most.x, most.y);
    --most;
#define HUE(x, y) hueTex.Load(int3(clamp(p + int2(x, y), int2(0, 0), most), 0))
    return lerp(lerp(HUE(0, 0), HUE(1, 0), f.x), lerp(HUE(0, 1), HUE(1, 1), f.x), f.y);
}

static const float3 kLight = float3(0.30, 0.59, 0.11);

// a colour in a light of another: darker and lighter as it was, most of its own colour gone
float3 InMood(float3 c, float4 m)
{
    return lerp(c, lerp(dot(c, kLight).xxx, c, 0.4) * m.rgb * 2.0, m.a);
}

float4 MoodAt(float2 xy)
{
    return moodTex.Load(int3(int2(floor((xy - snowMap.xy) / 4096.0)), 0));
}

// how much of the map is there: past its sheets' rims there is the sea, all the way out
float RimAt(float2 xy)
{
    float2 t = (xy - snowMap.xy) * snowMap.w - 0.5;
    int2   p = int2(floor(t));
    float2 f = t - p;
    float  e = lerp(lerp(rimTex.Load(int3(p, 0)), rimTex.Load(int3(p + int2(1, 0), 0)), f.x), lerp(rimTex.Load(int3(p + int2(0, 1), 0)), rimTex.Load(int3(p + int2(1, 1), 0)), f.x), f.y);
    float at = 1.0;
    [branch] if (e <= 0.996) {
        float n = Noise(xy / 9000.0) * 0.5 + Noise(xy / 3100.0 + 7.0) * 0.3 + Noise(xy / 1000.0 + 3.0) * 0.2;
        at = smoothstep(0.0, 1.0, saturate(e * 1.9 - n * 0.9));
    }
    return at;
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
    return lerp(StrokeAt(u + wobble, s0, pix), StrokeAt(u + wobble, s0 * 2.0, pix), frac(lv)) * (0.45 + 0.55 * Grain(w.xy / 300.0));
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
        [loop] for (int k = 0; k < 8; ++k) {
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
    float t = saturate(0.16 * (0.9 + 0.3 * WaterLines(float3(xy, 0.0), pix)) * (1.0 - 0.3 * shadow) * (0.93 + 0.07 * Grain(xy / 37.0)));
    float3 c = lerp(lerp(float3(0.045, 0.042, 0.036), float3(0.93, 0.87, 0.73), t * t * (3.0 - 2.0 * t)), float3(0.200, 0.260, 0.294), 0.70);
    return lerp(c, tint.rgb * dot(c, float3(0.299, 0.587, 0.114)) * 5.0, tint.w) * LightOf(shadow);
}

// the world point a pixel shows (d: its depth)
float3 WorldAt(float2 pos, float d)
{
    float3 a = float3(pos.x / size.x * 2.0 - 1.0 - row0.w, 1.0 - pos.y / size.y * 2.0 - row1.w, d - row2.w);
    float3 x = cross(row1.xyz, row2.xyz), y = cross(row2.xyz, row0.xyz), z = cross(row0.xyz, row1.xyz);
    return (x * a.x + y * a.y + z * a.z) / dot(row0.xyz, x);
}

// world units a pixel, on a surface that looks that way
float PixelOn(float3 n)
{
    float3 v = normalize(row2.xyz);
    float  d = min(dot(v, n), -0.05);
    float3 x = stepX.xyz - v * (dot(stepX.xyz, n) / d), y = stepY.xyz - v * (dot(stepY.xyz, n) / d);
    return max(max(abs(x.x) + abs(y.x), abs(x.y) + abs(y.y)), 1e-4);
}

// the sea a pixel would show if nothing stood in it (its level: Skyrim's): the same whatever is drawn there, so that what
// goes into it past a rim leaves no trace
float3 SeaAt(float2 pos)
{
    if (around.x < 0.5) {
        return InMood(float3(0.064, 0.060, 0.054), air);
    }
    float3 w = WorldAt(pos, 0.0), v = cross(row0.xyz, row1.xyz);
    float2 xy = w.xy - v.xy * ((w.z + 14000.0) / v.z);
    return InMood(Water(xy, PixelOn(float3(0.0, 0.0, 1.0)), 0.0), air);
}

// into the sheet that is kept: the colour; the depth, so that it holds wherever the view is moved (1e9: nothing there)
struct Out
{
    float4 colour : SV_Target0;
    float  depth : SV_Target1;
};

Out PSSea(float4 pos : SV_Position)
{
    Out o;
    o.colour = float4(SeaAt(pos.xy), 1.0);
    o.depth = 1.0e9;
    return o;
}

// what a surface looks like: at a pixel, the point there, its normal, what it is (Packed); w: how much of it there is over the sea
float4 Surface(int2 at, float3 w, float3 n, uint given)
{
    float  rim = InSheet(w), what = float(given >> 20 & 7);
    bool   isLand = what > 0.5 && what < 1.5, isWater = what > 1.5 && what < 2.5, isLeaf = what > 2.5;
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
    int    code = int(given & 0xFFFFF), look = code & 15, hue = code >> 4;
    float3 material = what < 0.5 && size.z > 0.5 ? kTone[clamp(look, 0, 9)] : float3(1.0, 1.0, 1.0);
    // the texture's own colour: of the land's by where it is, of a thing's by itself
    float  known = isWater || (!isLand && hue == 0) ? 0.0 : around.y;
    float3 own = float3(hue >> 11, (hue >> 5) & 63, hue & 31) / float3(31.0, 63.0, 31.0);
    [branch] if (isLand && around.y > 0.0) {
        own = HueAt(w.xy);
    }
    float  pix = PixelOn(n);

    // a road: only where the surface is at its height and not too steep; its border softened over a pixel
    float onRoad = road.w * (isWater || isLeaf ? 0.0 : 1.0) * smoothstep(0.3, 0.6, up), roadFill = 0.0;
    [branch] if (onRoad > 0.0) {
        int2  p = at;
        float widen = min(road.x / pix, 8.0), around = 0.0;
        [loop] for (int k = 0; k < 8; ++k) {
            around += RoadFill(p + int2(round(kAround[k])), w.z, widen);
        }
        roadFill = (RoadFill(p, w.z, widen) * 0.5 + around * 0.0625) * onRoad;
    }

    // the palette of the game's own local map: one dark sepia, the land dark, what stands on it lighter, the roads lightest
    float grain = 0.93 + 0.07 * Grain(w.xy / 37.0);
    float3 col;
    if (isWater) {
        col = Water(w.xy, pix, shadow);
    } else {
        float tone = isLeaf ? lerp((what > 4.5 ? 0.47 : 0.40) * (0.88 + 0.24 * Grain(w.xy / 700.0)), 0.37, 0.6) : isLand ? 0.348 : 0.506;
        tone = lerp(tone * light, 0.752 * lerp(light, 1.0, 0.3), roadFill * 0.8);
        float t = saturate(tone * grain);
        col = lerp(float3(0.045, 0.042, 0.036), float3(0.93, 0.87, 0.73), t * t * (3.0 - 2.0 * t));
        col *= lerp(lerp(material, float3(1.0, 1.0, 1.0), 0.3), float3(1.0, 1.0, 1.0), roadFill);
        if (known > 0.0) {
            // its hue, livelier than the grey-brown most of them come to; as light as it was, but for how light the texture is
            float  l = max(dot(own, kLight), 0.02), was = dot(lerp(float3(0.045, 0.042, 0.036), float3(0.93, 0.87, 0.73), t * t * (3.0 - 2.0 * t)), kLight);
            float3 c = max(lerp(float3(1.0, 1.0, 1.0), own / l, isLeaf ? 1.05 : isLand ? 0.92 : 1.05), 0.0);
            float  bright = clamp(sqrt(l / (isLand ? 0.27 : isLeaf ? 0.26 : 0.32)), 0.62, 1.40);
            col = lerp(col, was * bright * c / max(dot(c, kLight), 0.2), known * 0.88 * (1.0 - roadFill));
        }
        // snow: cold and light, on the land and on whatever lies open to the sky on it; a snowy tree keeps its green below
        float ground = SnowAt(w.xy);
        float snowy = isLeaf ? max(look == 1 ? 1.0 : 0.0, 0.5 * ground) * smoothstep(0.05, 0.45, up) :
                      isLand ? ground : max(look == 8 ? 1.0 : 0.0, ground * smoothstep(0.45, 0.8, up));
        float3 leaf = isLeaf ? lerp(float3(0.84, 1.0, 0.70), float3(1.0, 1.0, 1.0), known) : float3(1.0, 1.0, 1.0);
        col = lerp(col * leaf, float3(0.56, 0.62, 0.69) * light * grain, snowy * 0.85 * (1.0 - 0.9 * roadFill));
        col *= isLeaf && look > 1 && known < 0.5 ? (look > 3 ? float3(0.70, 0.62, 0.53) : float3(1.08, 0.96, 0.74)) / leaf : float3(1.0, 1.0, 1.0);
        col *= LightOf(shadow);
    }
    [branch] if (around.z > 0.5) {
        col = InMood(col, MoodAt(w.xy));
    }
    return float4(col, rim);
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
    float4 pos : SV_Position;
    float2 g : TEXCOORD0;  // the point on the grid
    float  in_ : SV_ClipDistance0;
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
    float3  w = float3(tile.xy + p * grid.y, LandZ(p));
    r.pos = Placed(w);
    r.g = p;
    r.in_ = InSheet(w) - 0.03;
    return r;
}

uint2 PSLand(LandOut i) : SV_Target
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
        float3 t = Flat(i.pos.z);
        n = normalize(lerp(n, t.z < 0.0 ? -t : t, grid.w));
    }
    return Packed(n, 0, 1);
}

)"
                                 R"(
// ---- the colours. Corners darkened, edges brightened, by the picture's own depth: only on what stands on the map
cbuffer P : register(b2)
{
    float4 cavity;  // x: the ring's radius (px), y: ...in world units, z: depth a world unit, w: which land
};
#if MANY
Texture2DMS<uint2> thin : register(t1);
Texture2DMS<float> depths : register(t2);
uint2 ThinAt(int2 p, uint s) { return thin.Load(p, s); }
float DepthOf(int2 p, uint s) { return depths.Load(p, s); }
#else
Texture2D<uint2> thin : register(t1);
Texture2D<float> depths : register(t2);
uint2 ThinAt(int2 p, uint s) { return thin.Load(int3(p, 0)); }
float DepthOf(int2 p, uint s) { return depths.Load(int3(p, 0)); }
#endif

float Bent(int2 p, uint s, float d)
{
    // how the surface bends: what lies on opposite sides of the pixel nearer to the view than it is (a corner) or further
    // (a roof's edge). A slope bends nowhere, whichever way it leans; a whole house's height is no corner
    static const float2 kPairs[4] = { float2(1, 0), float2(0, 1), float2(0.7071, 0.7071), float2(0.7071, -0.7071) };
    float dark = 0.0, bright = 0.0;
    int2  most = int2(size.xy) - 1;
    [unroll] for (int k = 0; k < 4; ++k) {
        int2  o = int2(round(kPairs[k] * cavity.x));
        float a = DepthOf(clamp(p + o, 0, most), s), b = DepthOf(clamp(p - o, 0, most), s);
        a = a >= 0.99999 ? d : a;
        b = b >= 0.99999 ? d : b;
        float bend = (d - 0.5 * (a + b)) / cavity.z / cavity.y;  // in the ring's own size
        dark += saturate(bend * 1.6 - 0.1) * saturate(2.0 - bend * 0.4);
        bright += saturate(-bend * 1.6 - 0.1);
    }
    return 1.0 + (0.07 * bright - 0.11 * dark) * size.w;
}

// one land's points: each of a pixel's samples has its colour, but those of one surface have it together
Out PSColour(float4 pos : SV_Position)
{
    int2  p = int2(pos.xy);
    uint2 g[SAMPLES];
    float z[SAMPLES];
    uint  land = 256;
    int   s;
    [unroll] for (s = SAMPLES - 1; s >= 0; --s) {
        g[s] = ThinAt(p, s), z[s] = DepthOf(p, s);
        land = g[s].y >> 31 ? g[s].y >> 23 & 255 : land;
    }
    if (land != uint(cavity.w)) {
        discard;
    }
    // for how many of them one stands (four bits each): the same triangle's, or the next one's of the same thing, looking much the same way
    uint stands = 0;
    [unroll] for (s = 0; s < SAMPLES; ++s) {
        int2 a = int2(int(g[s].x << 16) >> 16, int(g[s].x) >> 16);
        int  same = s;
        [unroll] for (int k = s - 1; k >= 0; --k) {
            int2 b = abs(int2(int(g[k].x << 16) >> 16, int(g[k].x) >> 16) - a);
            same = g[k].y == g[s].y && max(b.x, b.y) < 4000 && abs(z[k] - z[s]) < cavity.z * stepX.w * 6.0 ? k : same;
        }
        stands += 1u << (same * 4);
    }
#if SAMPLES == 4
    // of three or four different ones: two, the rest go with them
    if (countbits((stands | stands >> 1 | stands >> 2) & 0x1111) > 2) {
        stands = 0x2002;
    }
#endif
    float4 sum = 0.0;
    [loop] for (s = 0; s < SAMPLES; ++s) {
        uint of = stands >> (s * 4) & 15;
        [branch] if (of) {
            uint2  at = ThinAt(p, s);
            float  depth = DepthOf(p, s);
            [branch] if (at.y >> 31) {
                uint kind_ = at.y >> 20 & 7;
                float4 col = Surface(p, WorldAt(pos.xy, depth), Unpacked(at.x), at.y);
                [branch] if (size.w > 0.0 && kind_ != 1 && kind_ != 2) {
                    col.rgb *= Bent(p, s, depth);
                }
                sum += float4(saturate(col.rgb) * col.w, col.w) * of;
            }
        }
    }
    Out o;
    o.colour = sum / SAMPLES;  // (over the sea that is there)
    o.depth = z[0] >= 0.99999 ? 1.0e9 : z[0] - row2.w;
    return o;
}
)";
}
