// Rance IX upscaler shaders (Shader Model 3.0, compiled at runtime by d3dcompiler_47).
// MODE selects the pixel shader; VS_MAIN is the shared vertex shader.
//
// FSR 1.0 EASU/RCAS below are ports of AMD FidelityFX Super Resolution 1.0
// (ffx_fsr1.h, Copyright (c) 2021 Advanced Micro Devices, Inc., MIT License).

// ---------------- Vertex shader ----------------
// Takes the game's own pre-transformed (pixel-space) quad and converts it to clip space.
float4 g_vp : register(c0);      // viewport x, y, w, h

struct VSIn  { float4 pos : POSITION; float4 col : COLOR0; float2 uv : TEXCOORD0; };
struct VSOut { float4 pos : POSITION; float4 col : COLOR0; float2 uv : TEXCOORD0; };

VSOut VS_MAIN(VSIn i) {
    VSOut o;
    o.pos.x = (i.pos.x - g_vp.x) / g_vp.z * 2.0 - 1.0;
    o.pos.y = 1.0 - (i.pos.y - g_vp.y) / g_vp.w * 2.0;
    o.pos.z = 0.0;
    o.pos.w = 1.0;
    o.col = i.col;
    o.uv = i.uv;
    return o;
}

// ---------------- Pixel shaders ----------------
float4 g_src   : register(c0);   // tex w, h, 1/w, 1/h
float4 g_clamp : register(c1);   // valid uv min.xy, max.xy (content region inside the texture)
float4 g_sharp : register(c2);   // x = RCAS sharpness (exp2(-stops)), y = 1 if sharpening on
sampler2D s0 : register(s0);

float3 TexelAt(float2 texel) {
    float2 uv = clamp((texel + 0.5) * g_src.zw, g_clamp.xy, g_clamp.zw);
    return tex2Dlod(s0, float4(uv, 0, 0)).rgb;
}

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

// Shared FSR helper (direction/length analysis), used by the screen and art upscalers.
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

float Luma(float3 c) { return c.b * 0.5 + (c.r * 0.5 + c.g); }

#if MODE == 1   // Nearest neighbour (sampler set to POINT)
float4 PS_MAIN(float2 uv : TEXCOORD0) : COLOR {
    return float4(tex2Dlod(s0, float4(clamp(uv, g_clamp.xy, g_clamp.zw), 0, 0)).rgb, 1);
}
#endif

#if MODE == 2   // Bilinear (sampler set to LINEAR)
float4 PS_MAIN(float2 uv : TEXCOORD0) : COLOR {
    return float4(tex2Dlod(s0, float4(clamp(uv, g_clamp.xy, g_clamp.zw), 0, 0)).rgb, 1);
}
#endif

#if MODE == 3 || MODE == 4 || MODE == 5   // Separable windowed kernels
#if MODE == 5
  #define RADIUS 3
#else
  #define RADIUS 2
#endif
float KernelW(float x) {
#if MODE == 3
    return CatmullRom(x);
#elif MODE == 4
    return Lanczos(x, 2.0);
#else
    return Lanczos(x, 3.0);
#endif
}
float4 PS_MAIN(float2 uv : TEXCOORD0) : COLOR {
    float2 pos = uv * g_src.xy - 0.5;
    float2 base = floor(pos);
    float2 f = pos - base;
    float wx[2 * RADIUS], wy[2 * RADIUS];
    [unroll] for (int k = 0; k < 2 * RADIUS; k++) {
        wx[k] = KernelW(float(k - RADIUS + 1) - f.x);
        wy[k] = KernelW(float(k - RADIUS + 1) - f.y);
    }
    float3 acc = 0;
    float wsum = 0;
    [unroll] for (int j = 0; j < 2 * RADIUS; j++) {
        [unroll] for (int i = 0; i < 2 * RADIUS; i++) {
            float w = wx[i] * wy[j];
            acc += TexelAt(base + float2(i - RADIUS + 1, j - RADIUS + 1)) * w;
            wsum += w;
        }
    }
    float3 c = acc / wsum;
    // Anti-ringing: clamp to the range of the 4 nearest source texels.
    float3 a = TexelAt(base), b = TexelAt(base + float2(1, 0));
    float3 d = TexelAt(base + float2(0, 1)), e = TexelAt(base + float2(1, 1));
    float3 mn = min(min(a, b), min(d, e)), mx = max(max(a, b), max(d, e));
    c = lerp(c, clamp(c, mn, mx), 0.85);
    return float4(saturate(c), 1);
}
#endif

#if MODE == 6   // FSR 1.0 EASU (Edge Adaptive Spatial Upsampling)
void EasuTap(inout float3 aC, inout float aW, float2 off, float2 dir, float2 len, float lob, float clp, float3 c) {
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


float4 PS_MAIN(float2 uv : TEXCOORD0) : COLOR {
    float2 pp = uv * g_src.xy - 0.5;
    float2 fp = floor(pp);
    pp -= fp;
    //    b c
    //  e f g h
    //  i j k l
    //    n o
    float3 bC = TexelAt(fp + float2( 0, -1)), cC = TexelAt(fp + float2( 1, -1));
    float3 eC = TexelAt(fp + float2(-1,  0)), fC = TexelAt(fp + float2( 0,  0));
    float3 gC = TexelAt(fp + float2( 1,  0)), hC = TexelAt(fp + float2( 2,  0));
    float3 iC = TexelAt(fp + float2(-1,  1)), jC = TexelAt(fp + float2( 0,  1));
    float3 kC = TexelAt(fp + float2( 1,  1)), lC = TexelAt(fp + float2( 2,  1));
    float3 nC = TexelAt(fp + float2( 0,  2)), oC = TexelAt(fp + float2( 1,  2));
    float bL = Luma(bC), cL = Luma(cC), eL = Luma(eC), fL = Luma(fC), gL = Luma(gC), hL = Luma(hC);
    float iL = Luma(iC), jL = Luma(jC), kL = Luma(kC), lL = Luma(lC), nL = Luma(nC), oL = Luma(oC);

    float2 dir = 0;
    float len = 0;
    EasuSet(dir, len, (1.0 - pp.x) * (1.0 - pp.y), bL, eL, fL, gL, jL);
    EasuSet(dir, len, pp.x * (1.0 - pp.y),         cL, fL, gL, hL, kL);
    EasuSet(dir, len, (1.0 - pp.x) * pp.y,         fL, iL, jL, kL, nL);
    EasuSet(dir, len, pp.x * pp.y,                 gL, jL, kL, lL, oL);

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

    float3 min4 = min(min(fC, gC), min(jC, kC));
    float3 max4 = max(max(fC, gC), max(jC, kC));

    float3 aC = 0;
    float aW = 0;
    EasuTap(aC, aW, float2( 0, -1) - pp, dir, len2, lob, clp, bC);
    EasuTap(aC, aW, float2( 1, -1) - pp, dir, len2, lob, clp, cC);
    EasuTap(aC, aW, float2(-1,  1) - pp, dir, len2, lob, clp, iC);
    EasuTap(aC, aW, float2( 0,  1) - pp, dir, len2, lob, clp, jC);
    EasuTap(aC, aW, float2( 0,  0) - pp, dir, len2, lob, clp, fC);
    EasuTap(aC, aW, float2(-1,  0) - pp, dir, len2, lob, clp, eC);
    EasuTap(aC, aW, float2( 1,  1) - pp, dir, len2, lob, clp, kC);
    EasuTap(aC, aW, float2( 2,  1) - pp, dir, len2, lob, clp, lC);
    EasuTap(aC, aW, float2( 2,  0) - pp, dir, len2, lob, clp, hC);
    EasuTap(aC, aW, float2( 1,  0) - pp, dir, len2, lob, clp, gC);
    EasuTap(aC, aW, float2( 1,  2) - pp, dir, len2, lob, clp, oC);
    EasuTap(aC, aW, float2( 0,  2) - pp, dir, len2, lob, clp, nC);
    float3 c = min(max4, max(min4, aC / aW));
    return float4(c, 1);
}
#endif

#if MODE == 100  // FSR 1.0 RCAS (Robust Contrast Adaptive Sharpening), full-res pass
#define RCAS_LIMIT (0.25 - (1.0 / 16.0))
float4 PS_MAIN(float2 vpos : VPOS) : COLOR {
    float2 uv = (vpos + 0.5) * g_src.zw;
    float3 b = tex2Dlod(s0, float4(uv + float2(0, -g_src.w), 0, 0)).rgb;
    float3 d = tex2Dlod(s0, float4(uv + float2(-g_src.z, 0), 0, 0)).rgb;
    float3 e = tex2Dlod(s0, float4(uv, 0, 0)).rgb;
    float3 f = tex2Dlod(s0, float4(uv + float2(g_src.z, 0), 0, 0)).rgb;
    float3 h = tex2Dlod(s0, float4(uv + float2(0, g_src.w), 0, 0)).rgb;
    float3 mn4 = min(min(b, d), min(f, h));
    float3 mx4 = max(max(b, d), max(f, h));
    float3 hitMin = min(mn4, e) / (4.0 * mx4 + 1e-5);
    float3 hitMax = (1.0 - max(mx4, e)) / (4.0 * mn4 - 4.0 - 1e-5);
    float3 lobeRGB = max(-hitMin, hitMax);
    float lobe = max(-RCAS_LIMIT, min(max(lobeRGB.r, max(lobeRGB.g, lobeRGB.b)), 0.0)) * g_sharp.x;
    float3 c = (lobe * (b + d + h + f) + e) / (4.0 * lobe + 1.0);
    return float4(saturate(c), 1);
}
#endif

#if MODE == 300  // RGBA art upscaler for the hi-res pipeline; ART selects the filter (premultiplied alpha)
float4 g_out : register(c3);     // 1/out w, 1/out h (uv size of one output pixel)
float4 TapPM(float2 texel) {
    float2 uv = clamp((texel + 0.5) * g_src.zw, g_clamp.xy, g_clamp.zw);
    float4 c = tex2Dlod(s0, float4(uv, 0, 0));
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
#elif ART == 5 || ART == 7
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
#if ART == 7
// UI text: Lanczos-3, then each edge is pulled into a thin contour. Within the 2x2 source texels around
// this pixel the colour is projected onto the darkest->brightest axis and pushed through a steep
// S-curve, so a 3x enlarged edge becomes ~1 output pixel wide (like text drawn at full resolution)
// instead of a soft 3-pixel ramp. Flat areas and gentle gradients are left alone.
float4 SnapEdges(float4 c, float2 uv) {
    float2 base = floor(uv * g_src.xy - 0.5);
    float4 a = TapPM(base), b = TapPM(base + float2(1, 0));
    float4 d = TapPM(base + float2(0, 1)), e = TapPM(base + float2(1, 1));
    float4 mn = min(min(a, b), min(d, e)), mx = max(max(a, b), max(d, e));
    float4 rng = mx - mn;
    float r2 = dot(rng, rng);
    if (r2 < 1e-4) return c;
    float t = saturate(dot(c - mn, rng) / r2);
    float k = g_sharp.z;
    float4 snapped = mn + rng * smoothstep(0.5 - k, 0.5 + k, t);
    return lerp(c, snapped, smoothstep(0.01, 0.08, r2));
}
#endif
float4 PS_MAIN(float2 uv : TEXCOORD0) : COLOR {
    float4 c = Art(uv);
#if ART == 7
    c = SnapEdges(c, uv);
#endif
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
    float3 under = tex2Dlod(s0, float4(clamp(uv, g_clamp.xy, g_clamp.zw), 0, 0)).rgb;
    c.rgb = c.a > (1.0 / 1024.0) ? c.rgb / c.a : under;
    return c;
}
#endif

#if MODE == 200  // On-screen text overlay
float4 PS_MAIN(float4 col : COLOR0, float2 uv : TEXCOORD0) : COLOR {
    return tex2Dlod(s0, float4(uv, 0, 0)) * col;
}
#endif
