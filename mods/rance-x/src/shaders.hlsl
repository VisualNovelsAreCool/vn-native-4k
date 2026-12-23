// RanceX4K upscale shaders (Shader Model 5.0, compiled at runtime by d3dcompiler_47).
// VS_MAIN draws one full-viewport triangle. PS_ART builds the hi-res copy of a 2D texture
// (ART selects the filter, SHARPEN adds an RCAS pass). PS_COPY resamples between render
// targets of different sizes (e.g. a 4K screen copied into a 1024x576 save thumbnail).
//
// FSR 1.0 EASU/RCAS are ports of AMD FidelityFX Super Resolution 1.0
// (ffx_fsr1.h, Copyright (c) 2021 Advanced Micro Devices, Inc., MIT License).

cbuffer CB : register(b0) {
    float4 g_src;     // source texture w, h, 1/w, 1/h
    float4 g_uv;      // source uv rect: x, y, w, h
    float4 g_sharp;   // x = RCAS sharpness (exp2(-stops))
    float4 g_out;     // 1/out w, 1/out h (uv size of one output pixel), out w, out h
};
Texture2D t0 : register(t0);
SamplerState sLinear : register(s0);

struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

VSOut VS_MAIN(uint id : SV_VertexID) {
    VSOut o;
    float2 t = float2((id << 1) & 2, id & 2);        // (0,0) (2,0) (0,2)
    o.pos = float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = g_uv.xy + t * g_uv.zw;
    return o;
}

// ---------------- resampling copy (render target <-> render target) ----------------
float4 PS_COPY(VSOut i) : SV_Target {
    // 4x4 bilinear taps across one output pixel: a good box filter when shrinking,
    // plain bilinear when enlarging.
    float2 step = g_out.xy * g_uv.zw * 0.25;
    float4 acc = 0;
    [unroll] for (int y = 0; y < 4; y++)
        [unroll] for (int x = 0; x < 4; x++)
            acc += t0.SampleLevel(sLinear, i.uv + (float2(x, y) - 1.5) * step, 0);
    return acc / 16.0;
}

// ---------------- the game's last step (finished picture -> screen) ----------------
// The game enlarges its 1080p picture here with a 16-tap bicubic. Ours is already at screen size,
// so it is copied as it is. Inputs match the game's own vertex shader.
float4 PS_BLIT(float4 pos : SV_Position, float4 col : COLOR0, float2 uv : TEXCOORD0) : SV_Target {
    return t0.SampleLevel(sLinear, uv, 0);
}

// ---------------- on-screen message (straight alpha, g_sharp.y = fade) ----------------
float4 PS_OSD(VSOut i) : SV_Target {
    float4 c = t0.SampleLevel(sLinear, i.uv, 0);
    return float4(c.rgb, c.a * g_sharp.y);
}

#ifdef ART
#define PI 3.14159265

float Lanczos(float x, float a) {
    x = abs(x);
    if (x < 1e-5) return 1.0;
    if (x >= a) return 0.0;
    float px = PI * x;
    return a * sin(px) * sin(px / a) / (px * px);
}
float CatmullRom(float x) {
    x = abs(x);
    float x2 = x * x, x3 = x2 * x;
    if (x < 1.0) return 1.5 * x3 - 2.5 * x2 + 1.0;
    if (x < 2.0) return -0.5 * x3 + 2.5 * x2 - 4.0 * x + 2.0;
    return 0.0;
}
float Luma(float3 c) { return c.b * 0.5 + (c.r * 0.5 + c.g); }

// Premultiplied texel fetch with edge clamping (so transparent borders don't bleed colour).
float4 TapPM(float2 texel) {
    int2 p = int2(clamp(texel, float2(0, 0), g_src.xy - 1));
    float4 c = t0.Load(int3(p, 0));
    c.rgb *= c.a;
    return c;
}
float4 Ring(float4 c, float2 base) {
    float4 a = TapPM(base), b = TapPM(base + float2(1, 0));
    float4 d = TapPM(base + float2(0, 1)), e = TapPM(base + float2(1, 1));
    return clamp(c, min(min(a, b), min(d, e)), max(max(a, b), max(d, e)));
}

#if ART == 3
float KW(float x) { return CatmullRom(x); }
#define RAD 2
#elif ART == 5
float KW(float x) { return Lanczos(x, 3.0); }
#define RAD 3
#else
float KW(float x) { return Lanczos(x, 2.0); }
#define RAD 2
#endif
float4 Kernel(float2 uv) {
    float2 pos = uv * g_src.xy - 0.5;
    float2 base = floor(pos);
    float2 f = pos - base;
    float wx[2 * RAD], wy[2 * RAD];
    [unroll] for (int k = 0; k < 2 * RAD; k++) {
        wx[k] = KW(float(k - RAD + 1) - f.x);
        wy[k] = KW(float(k - RAD + 1) - f.y);
    }
    float4 acc = 0;
    float wsum = 0;
    [unroll] for (int j = 0; j < 2 * RAD; j++)
        [unroll] for (int i = 0; i < 2 * RAD; i++) {
            float w = wx[i] * wy[j];
            acc += TapPM(base + float2(i - RAD + 1, j - RAD + 1)) * w;
            wsum += w;
        }
    return Ring(acc / wsum, base);
}

void EasuSet(inout float2 dir, inout float len, float w, float lA, float lB, float lC, float lD, float lE) {
    float dc = lD - lC, cb = lC - lB;
    float lenX = max(abs(dc), abs(cb));
    lenX = 1.0 / max(lenX, 1e-6);
    float dirX = lD - lB;
    dir.x += dirX * w;
    lenX = saturate(abs(dirX) * lenX);
    lenX *= lenX;
    len += lenX * w;
    float ec = lE - lC, ca = lC - lA;
    float lenY = max(abs(ec), abs(ca));
    lenY = 1.0 / max(lenY, 1e-6);
    float dirY = lE - lA;
    dir.y += dirY * w;
    lenY = saturate(abs(dirY) * lenY);
    lenY *= lenY;
    len += lenY * w;
}
void EasuTap4(inout float4 aC, inout float aW, float2 off, float2 dir, float2 len, float lob, float clp, float4 c) {
    float2 v;
    v.x = off.x * dir.x + off.y * dir.y;
    v.y = off.x * (-dir.y) + off.y * dir.x;
    v *= len;
    float d2 = min(v.x * v.x + v.y * v.y, clp);
    float wB = 2.0 / 5.0 * d2 - 1.0;
    float wA = lob * d2 - 1.0;
    wB *= wB;
    wA *= wA;
    wB = 25.0 / 16.0 * wB - (25.0 / 16.0 - 1.0);
    float w = wB * wA;
    aC += c * w;
    aW += w;
}
float4 Easu4(float2 uv) {
    float2 pp = uv * g_src.xy - 0.5;
    float2 fp = floor(pp);
    pp -= fp;
    float4 bC = TapPM(fp + float2( 0, -1)), cC = TapPM(fp + float2( 1, -1));
    float4 eC = TapPM(fp + float2(-1,  0)), fC = TapPM(fp + float2( 0,  0));
    float4 gC = TapPM(fp + float2( 1,  0)), hC = TapPM(fp + float2( 2,  0));
    float4 iC = TapPM(fp + float2(-1,  1)), jC = TapPM(fp + float2( 0,  1));
    float4 kC = TapPM(fp + float2( 1,  1)), lC = TapPM(fp + float2( 2,  1));
    float4 nC = TapPM(fp + float2( 0,  2)), oC = TapPM(fp + float2( 1,  2));
    float2 dir = 0;
    float len = 0;
    EasuSet(dir, len, (1.0 - pp.x) * (1.0 - pp.y), Luma(bC.rgb), Luma(eC.rgb), Luma(fC.rgb), Luma(gC.rgb), Luma(jC.rgb));
    EasuSet(dir, len, pp.x * (1.0 - pp.y),         Luma(cC.rgb), Luma(fC.rgb), Luma(gC.rgb), Luma(hC.rgb), Luma(kC.rgb));
    EasuSet(dir, len, (1.0 - pp.x) * pp.y,         Luma(fC.rgb), Luma(iC.rgb), Luma(jC.rgb), Luma(kC.rgb), Luma(nC.rgb));
    EasuSet(dir, len, pp.x * pp.y,                 Luma(gC.rgb), Luma(jC.rgb), Luma(kC.rgb), Luma(lC.rgb), Luma(oC.rgb));
    float2 dir2 = dir * dir;
    float dirR = dir2.x + dir2.y;
    bool zro = dirR < (1.0 / 32768.0);
    dirR = zro ? 1.0 : rsqrt(dirR);
    dir.x = zro ? 1.0 : dir.x;
    dir *= dirR;
    len = len * 0.5;
    len *= len;
    float stretch = (dir.x * dir.x + dir.y * dir.y) / max(abs(dir.x), abs(dir.y));
    float2 len2 = float2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
    float clp = 1.0 / lob;
    float4 aC = 0;
    float aW = 0;
    EasuTap4(aC, aW, float2( 0, -1) - pp, dir, len2, lob, clp, bC);
    EasuTap4(aC, aW, float2( 1, -1) - pp, dir, len2, lob, clp, cC);
    EasuTap4(aC, aW, float2(-1,  1) - pp, dir, len2, lob, clp, iC);
    EasuTap4(aC, aW, float2( 0,  1) - pp, dir, len2, lob, clp, jC);
    EasuTap4(aC, aW, float2( 0,  0) - pp, dir, len2, lob, clp, fC);
    EasuTap4(aC, aW, float2(-1,  0) - pp, dir, len2, lob, clp, eC);
    EasuTap4(aC, aW, float2( 1,  1) - pp, dir, len2, lob, clp, kC);
    EasuTap4(aC, aW, float2( 2,  1) - pp, dir, len2, lob, clp, lC);
    EasuTap4(aC, aW, float2( 2,  0) - pp, dir, len2, lob, clp, hC);
    EasuTap4(aC, aW, float2( 1,  0) - pp, dir, len2, lob, clp, gC);
    EasuTap4(aC, aW, float2( 1,  2) - pp, dir, len2, lob, clp, oC);
    EasuTap4(aC, aW, float2( 0,  2) - pp, dir, len2, lob, clp, nC);
    float4 mn = min(min(fC, gC), min(jC, kC)), mx = max(max(fC, gC), max(jC, kC));
    return min(mx, max(mn, aC / aW));
}

float4 Art(float2 uv) {
#if ART == 1
    return TapPM(floor(uv * g_src.xy));
#elif ART == 2
    float2 pos = uv * g_src.xy - 0.5;
    float2 b = floor(pos), f = pos - b;
    return lerp(lerp(TapPM(b), TapPM(b + float2(1, 0)), f.x), lerp(TapPM(b + float2(0, 1)), TapPM(b + float2(1, 1)), f.x), f.y);
#elif ART == 6
    return Easu4(uv);
#else
    return Kernel(uv);
#endif
}

float4 PS_ART(VSOut i) : SV_Target {
    float2 uv = i.uv;
    float4 c = Art(uv);
#if SHARPEN
    // RCAS on the upscaled result (neighbours re-evaluated one output pixel away).
    float4 b = Art(uv + float2(0, -g_out.y)), d = Art(uv + float2(-g_out.x, 0));
    float4 f = Art(uv + float2(g_out.x, 0)), h = Art(uv + float2(0, g_out.y));
    float3 mn4 = min(min(b.rgb, d.rgb), min(f.rgb, h.rgb));
    float3 mx4 = max(max(b.rgb, d.rgb), max(f.rgb, h.rgb));
    float3 hitMin = min(mn4, c.rgb) / (4.0 * mx4 + 1e-5);
    float3 hitMax = (max(c.a, 1e-3) - max(mx4, c.rgb)) / (4.0 * mn4 - 4.0 * max(c.a, 1e-3) - 1e-5);
    float3 lobeRGB = max(-hitMin, hitMax);
    float lobe = max(-(0.25 - 1.0 / 16.0), min(max(lobeRGB.r, max(lobeRGB.g, lobeRGB.b)), 0.0)) * g_sharp.x;
    c = (lobe * (b + d + h + f) + c) / (4.0 * lobe + 1.0);
    c.rgb = min(c.rgb, c.a);
#endif
    c = saturate(c);
    // Nothing visible: keep the colour underneath, because some solid pictures carry alpha 0 and are drawn all the same.
    c.rgb = c.a > (1.0 / 1024.0) ? c.rgb / c.a : t0.SampleLevel(sLinear, uv, 0).rgb;
    return c;
}
#endif
