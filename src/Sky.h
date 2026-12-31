#pragma once

// the weather over the finished picture: mist in the hollows, clouds and their shadows, rain and snow (Render.cpp fills in the constants)
namespace Shader
{
    constexpr char kSky[] = R"(
cbuffer C : register(b0)
{
    float4 row0, row1, row2;  // world point -> clip space, as the picture was drawn
    float4 size;              // xy the picture's (px), z px a world unit, w a pixel of a screen 1080 high
    float4 box;               // xy the corner of the cells' sheet, zw 1 / its size (world units)
    float4 here;              // xy the character, z how far the weather reaches, w 1: on this map
    float4 now;               // the weather there: x clouds, y mist, z rain, w snow
    float4 calm;              // x, y elsewhere; z how much there is of it all, w the light's colour: 0 the sun's .. 1 the moon's
    float4 drift0, drift1;    // how far the clouds, their frays, the mists and their frays have gone (parts of the sheet)
    float4 fall;              // x how far the rain has fallen, y the snow, z the time, w 1: moods
    float4 sun;               // xyz towards it, w 1: the sea round the lands
    float4 eye;               // xyz the point in the screen's middle, w units from there to its top
};
Texture2D<float4>   picture : register(t0);
Texture2D<float2>   noise : register(t1);   // two sheets of clouds, without a seam
Texture2D<float2>   low : register(t2);     // a cell: the lowest ground round it, how much of a land there is
Texture2D<float4>   moods : register(t3);
Texture2D<float>    depth : register(t4);   // as Sheet has it: past row2.w, 1e9 where nothing is
SamplerState wrap : register(s0);
SamplerState edge : register(s1);

static const float kUp = 11000.0;  // the clouds, over the ground

float3 WorldAt(float2 pos, float d)
{
    float3 a = float3(pos.x / size.x * 2.0 - 1.0 - row0.w, 1.0 - pos.y / size.y * 2.0 - row1.w, d - row2.w);
    float3 x = cross(row1.xyz, row2.xyz), y = cross(row2.xyz, row0.xyz), z = cross(row0.xyz, row1.xyz);
    return (x * a.x + y * a.y + z * a.z) / dot(row0.xyz, x);
}

// without the corners a sheet has between its points when it is seen from close by
float2 Sheet(float2 uv)
{
    float2 p = uv * 512.0 + 0.5, i = floor(p), f = frac(p);
    float  far = saturate(max(fwidth(uv.x), fwidth(uv.y)) * 512.0);
    f = lerp(f * f * (3.0 - 2.0 * f), f, far);
    return noise.SampleGrad(wrap, (i + f - 0.5) / 512.0, ddx(uv), ddy(uv));
}

float Cloud(float2 xy, float cover)
{
    // they go in flocks, with a clear sky between them
    float2 flock = noise.SampleLevel(wrap, xy.yx / 1700000.0 + float2(0.13, 0.58), 1.0);
    float  a = Sheet(xy / 340000.0 - drift0.xy).x, b = Sheet(xy / 83000.0 - drift0.zw).y;
    float  n = a * 0.82 + b * 0.18, from = lerp(0.70, 0.38, cover) - (flock.x - 0.5) * 0.55;
    return smoothstep(from, from + 0.24, n);
}

float Hash(float2 p)
{
    float3 q = frac(float3(p.xyx) * 0.1031);
    q += dot(q, q.yzx + 33.33);
    return frac((q.x + q.y) * q.z);
}

float3 InMood(float3 c, float4 m)
{
    return lerp(c, lerp(dot(c, float3(0.299, 0.587, 0.114)).xxx, c, 0.4) * m.rgb * 2.0, m.a * fall.w);
}

float4 PSSky(float4 pos : SV_Position) : SV_Target
{
    float3 col = picture.Load(int3(pos.xy, 0)).rgb;
    float  d = depth.Load(int3(pos.xy, 0)) + row2.w;
    float3 ray = cross(row0.xyz, row1.xyz), w = WorldAt(pos.xy, 0.0);
    // what is there; the sea, where nothing is
    float3 p = d < 1.0e8 ? WorldAt(pos.xy, d) : w - ray * ((w.z + 14000.0) / ray.z);
    float2 uv = (p.xy - box.xy) * box.zw, about = low.SampleLevel(edge, uv, 0);
    float4 mood = moods.SampleLevel(edge, uv, 0);
    float  land = lerp(about.y, 1.0, sun.w * 0.65), night = calm.w, much = calm.z;

    // the weather is where the character is, with a frayed rim; elsewhere it is calm
    float2 slow = Sheet(p.xy / 330000.0 + 0.37);
    float  near = here.w * (1.0 - smoothstep(0.72, 1.0, length(p.xy - here.xy) / here.z + (slow.x - 0.5) * 0.5));
    float  cover = lerp(calm.x, now.x, near), mist = lerp(calm.y, now.y, near), rain = now.z * near, snow = now.w * near;
    float  wet = max(rain, snow * 0.6);

    // the ground under rain: darker, colder
    float grey = dot(col, float3(0.299, 0.587, 0.114));
    col = lerp(col, lerp(col, grey.xxx, 0.45) * float3(0.76, 0.81, 0.88), saturate(max(rain * 0.75, snow * 0.45) * min(much, 1.1)));

    // from close by one is under the clouds: their shadows are left
    float  high = smoothstep(26000.0, 95000.0, size.y * 0.5 / size.z);
    float2 v = (pos.xy / size.xy - 0.5) * 2.0;
    float  open = lerp(0.50, 1.0, smoothstep(0.35, 1.15, length(v)));  // the middle, where one looks, clearer
    float  shade = 0.0, cloud = 0.0, lit = 0.0;
    if (cover > 0.001) {
        float2 to = sun.xy / max(sun.z, 0.4);
        shade = Cloud(p.xy + to * kUp, cover) * land;
        float2 c = p.xy + ray.xy / ray.z * kUp;
        cloud = Cloud(c, cover);
        lit = saturate(0.55 + (cloud - Cloud(c + to * 6500.0, cover)) * 1.2);
    }
    col *= 1.0 - shade * lerp(0.26, 0.15, night) * min(much, 1.1);

    // mist, in the hollows
    if (mist > 0.001) {
        float n = Sheet(p.xy / 118000.0 - drift1.xy).y * 0.62 + Sheet(p.xy / 27000.0 - drift1.zw).x * 0.38;
        float deep = 1.0 - smoothstep(200.0, 2600.0 + 1800.0 * mist, p.z - about.x);
        float a = smoothstep(lerp(0.66, 0.34, mist), lerp(0.92, 0.66, mist), n) * deep * about.y * lerp(1.0, p.z < -13990.0 ? 0.12 : 0.6, high);
        float3 pale = InMood(lerp(float3(0.66, 0.67, 0.64), float3(0.20, 0.28, 0.46), night), mood);
        col = lerp(col, pale, saturate(a * lerp(0.42, 0.62, mist) * lerp(open, 1.0, 0.4) * much));
    }

    // clouds: paper, lit from where the sun is, dark ones where it rains
    float3 bright = lerp(float3(0.84, 0.82, 0.76), float3(0.30, 0.40, 0.62), night), dark = lerp(float3(0.42, 0.44, 0.45), float3(0.13, 0.17, 0.24), night);
    float3 paper = InMood(lerp(dark, bright, lit) * lerp(1.0, 0.62, wet), mood);
    col = lerp(col, paper, saturate(cloud * lerp(0.46, 0.60, wet) * open * high * land * much));

    return float4(col + (Hash(pos.xy) - 0.5) / 255.0, 1.0);
}

// ---- rain and snow: they fall in the map's own space, and are moved, turned and brought nearer with it. Two sheets of them, for
// one size of the view and for the next: one goes as the other comes
struct Drop
{
    float4 pos : SV_Position;
    float2 at : TEXCOORD0;                  // -1 .. 1 across and along
    nointerpolation float3 half : TEXCOORD1;  // px: across, along; z 1: a flake
    float  depth : TEXCOORD2;
    float4 col : TEXCOORD3;
};

static const uint kDrops = 5000;

Drop VSDrop(uint id : SV_VertexID)
{
    static const float2 kAt[6] = { float2(-1, -1), float2(1, -1), float2(-1, 1), float2(-1, 1), float2(1, -1), float2(1, 1) };
    uint  n = id / 6, sheet = (n / kDrops) % 2;
    bool  flake = n >= kDrops * 2;
    float l = log2(eye.w), level = floor(l) + sheet, m = n % kDrops, seed = level * 7.0 + (flake ? 3.0 : 0.0);
    float4 h = float4(Hash(float2(m, seed)), Hash(float2(m + 0.5, seed + 11.0)), Hash(float2(seed + 23.0, m)), Hash(float2(seed + 37.0, m + 0.5)));
    float tile = 8.0 * exp2(level), high = min(tile * 0.35, 30000.0), k = size.w;
    float fallen = flake ? fall.y * (0.10 + 0.06 * h.w) : fall.x * (0.22 + 0.06 * h.w);
    float up = frac(h.z - fallen - eye.z / high), gone = 1.0 - up;
    float2 wind = float2(0.8, -0.6) * (flake ? 0.9 : 0.42);
    float3 p;
    p.xy = eye.xy + tile * (frac(h.xy - eye.xy / tile) - 0.5) + wind * high * (gone - 0.5);
    p.z = eye.z + high * (up - 0.12);
    if (flake) {
        p.xy += float2(sin(gone * 19.0 + h.x * 40.0), cos(gone * 15.0 + h.y * 40.0)) * high * 0.03;
    }
    float2 slow = noise.SampleLevel(wrap, p.xy / 330000.0 + 0.37, 1.0);
    float  near = here.w * (1.0 - smoothstep(0.72, 1.0, length(p.xy - here.xy) / here.z + (slow.x - 0.5) * 0.5));
    float  some = (flake ? now.w : now.z) * near, ends = smoothstep(0.0, 0.12, up) * smoothstep(0.0, 0.12, gone);
    float  a = (sheet ? frac(l) : 1.0 - frac(l)) * ends * step(h.w, some) * calm.z * (flake ? 0.85 : (0.55 + 0.45 * smoothstep(0.35, 0.65, slow.y)) * 0.50);
    float3 d = normalize(float3(wind, -1.0));
    float2 to = float2(dot(row0.xyz, d) * size.x, -dot(row1.xyz, d) * size.y) * 0.5;
    float  seen = saturate(length(to) / size.z);
    to = seen > 0.02 ? normalize(to) : float2(0.0, 1.0);
    float2 middle = float2((dot(row0.xyz, p) + row0.w + 1.0) * size.x, (1.0 - dot(row1.xyz, p) - row1.w) * size.y) * 0.5;
    float2 v = (middle / size.xy - 0.5) * 2.0;
    Drop o;
    o.half = flake ? float3((lerp(1.0, 2.9, h.y * h.y) * k).xx, 1.0) : float3(lerp(0.45, 0.8, h.x) * k, lerp(13.0, 30.0, h.y) * k * lerp(0.4, 1.0, seen), 0.0);
    o.at = kAt[id % 6];
    float2 out_ = (o.half.xy + 1.0) * o.at;
    middle += flake ? out_ : to * out_.y + float2(-to.y, to.x) * out_.x;
    o.at = out_;
    o.pos = a > 0.004 ? float4(middle.x / size.x * 2.0 - 1.0, 1.0 - middle.y / size.y * 2.0, 0.5, 1.0) : float4(-2.0, -2.0, 0.5, 1.0);
    o.depth = dot(row2.xyz, p);
    float4 mood = moods.SampleLevel(edge, (p.xy - box.xy) * box.zw, 0);
    o.col = float4(InMood((flake ? float3(0.93, 0.94, 0.95) : float3(0.74, 0.79, 0.83)) * lerp(1.0, 0.7, calm.w), mood), saturate(a * lerp(0.75, 1.0, smoothstep(0.35, 1.15, length(v)))));
    return o;
}

float4 PSDrop(Drop i) : SV_Target
{
    if (i.depth > depth.Load(int3(i.pos.xy, 0))) {  // behind a mountain
        discard;
    }
    float a = i.half.z > 0.5 ? smoothstep(i.half.x + 0.7, i.half.x - 0.9, length(i.at)) : saturate(i.half.x + 0.5 - abs(i.at.x)) * smoothstep(1.0, 0.3, abs(i.at.y) / i.half.y);
    return float4(i.col.rgb, i.col.a * a);
}
)";
}
