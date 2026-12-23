// Native-resolution text for Rance X (Rance10.exe, no ASLR). Included by mod.cpp.
//
// The engine renders every character on the CPU (0x641870, cached) into a CSurface and builds message lines, buttons,
// numbers... out of those with one blitter object (CGraphImplement). The finished surface's own pixel memory is then
// handed to CreateTexture2D. So: each surface that has text in it gets a "twin" K times as large. A character's twin
// is the same character asked from the engine at K times the size; every blit is repeated on the twins; and when a
// surface becomes a texture, its twin becomes the texture's hi-res copy. Nothing is guessed from pixels, and a twin
// that does not look like its surface is thrown away (the texture is then upscaled like any other art).
#pragma once
#include <mutex>
#include <tuple>
#include <map>

static const DWORD kVaTextCache = 0x641870, kVaDashes = 0x63DE80, kVtBlitter = 0x79555C, kVtSurface = 0x79A08C;
static const DWORD kPtrFactory = 0x7FCBD4;

#define THISCALL __attribute__((thiscall))
static void** SfVt(void* s) { return *(void***)s; }
static BYTE* SfPx(void* s) { return ((BYTE*(THISCALL*)(void*, int, int))SfVt(s)[2])(s, 0, 0); }
static int SfW(void* s) { return ((int(THISCALL*)(void*))SfVt(s)[4])(s); }
static int SfH(void* s) { return ((int(THISCALL*)(void*))SfVt(s)[5])(s); }
static int SfBpp(void* s) { return ((int(THISCALL*)(void*))SfVt(s)[6])(s); }
static int SfPitch(void* s) { return ((int(THISCALL*)(void*))SfVt(s)[7])(s); }
static bool SfAlpha(void* s) { return ((bool(THISCALL*)(void*))SfVt(s)[10])(s); }
static void SfRelease(void* s) { ((void(THISCALL*)(void*))SfVt(s)[1])(s); }
static void* SfNew(int w, int h, bool alpha) {   // zero-filled, one reference
    void* f = *(void**)kPtrFactory;
    if (!f || w <= 0 || h <= 0) return nullptr;
    return ((void*(THISCALL*)(void*, int, int, int))SfVt(f)[alpha ? 2 : 3])(f, w, h, 32);
}

struct Twin {
    void* s = nullptr;
    int w = 0, h = 0, k = 0;   // size of the 1x surface, scale
    ~Twin() { if (s) SfRelease(s); }
};
typedef std::shared_ptr<Twin> TwinP;
static std::mutex g_twinMx;
static std::unordered_map<void*, TwinP> g_twins;   // key: the 1x surface's pixel memory
static std::atomic<int> g_twinCount{0};
static thread_local int t_inText = 0;
static std::atomic<int> g_stGlyph{0}, g_stTex{0}, g_stReject{0}, g_stGlyphUs{0}, g_stBlit{0};
static bool g_textHooks = false;

static int TextK() {
    if (!g_cfg.nativeText || !g_textHooks || g_S < 1.01f) return 0;
    return g_S <= 2.01f ? 2 : g_S <= 3.01f ? 3 : 4;
}
static TwinP TwinOf(void* px, int w, int h) {
    if (!g_twinCount || !px) return nullptr;
    std::lock_guard<std::mutex> lk(g_twinMx);
    auto it = g_twins.find(px);
    return it != g_twins.end() && it->second->w == w && it->second->h == h ? it->second : nullptr;
}
static void TwinPut(void* px, const TwinP& t) {
    TwinP old;   // released outside the lock: its surface's destructor comes back to TwinDrop
    { std::lock_guard<std::mutex> lk(g_twinMx); auto& s = g_twins[px]; old = s; s = t; g_twinCount = (int)g_twins.size(); }
}
static void TwinDrop(void* px) {
    if (!g_twinCount || !px) return;
    TwinP old;
    {
        std::lock_guard<std::mutex> lk(g_twinMx);
        auto it = g_twins.find(px);
        if (it == g_twins.end()) return;
        old = it->second;
        g_twins.erase(it);
        g_twinCount = (int)g_twins.size();
    }
}

// The engine dims pictures with a pattern of alternating pixels. At 1080p on a 4K screen it blurs into an even tone;
// enlarged sharply it shows as dots. Finds it tile by tile inside x,y,w,h (the finest diagonal detail changes sign with
// every pixel) and takes it out of a copy of the picture. False: nothing found, `out` is not used.
static bool RemoveDither(const BYTE* sx, int sp, int W, int H, int x, int y, int w, int h, bool solid, std::vector<BYTE>& out) {
    if (w < 16 || h < 16) return false;
    const int T = 16, P = T + 2;
    bool any = false;
    int px[P][P][4], hh[T][T][4];   // colours weighted with alpha (unless solid), 0..255*255
    for (int ty = y; ty < y + h; ty += T)
        for (int tx = x; tx < x + w; tx += T) {
            int nx = tx + T < x + w ? T : x + w - tx, ny = ty + T < y + h ? T : y + h - ty;
            for (int j = 0; j < ny + 2; j++) {
                int yy = ty + j - 1; yy = yy < 0 ? 1 : yy >= H ? H - 2 : yy;   // mirrored, which keeps the pattern going
                for (int i = 0; i < nx + 2; i++) {
                    int xx = tx + i - 1; xx = xx < 0 ? 1 : xx >= W ? W - 2 : xx;
                    const BYTE* c = sx + (size_t)yy * sp + xx * 4;
                    int a = solid ? 255 : c[3];
                    for (int e = 0; e < 3; e++) px[j][i][e] = c[e] * a;
                    px[j][i][3] = solid ? 0 : c[3] * 255;
                }
            }
            INT64 mag = 0, best = 0;
            for (int e = 0; e < 4; e++) {
                INT64 m = 0; int s1 = 0;
                for (int j = 1; j <= ny; j++)
                    for (int i = 1; i <= nx; i++) {
                        int v = (4 * px[j][i][e] - 2 * (px[j - 1][i][e] + px[j + 1][i][e] + px[j][i - 1][e] + px[j][i + 1][e]) + px[j - 1][i - 1][e] +
                                 px[j - 1][i + 1][e] + px[j + 1][i - 1][e] + px[j + 1][i + 1][e]) / 16;
                        hh[j - 1][i - 1][e] = v;
                        s1 += ((i + j) & 1 ? -v : v) / 16; m += abs(v) / 16;
                    }
                mag += m;
                best += abs(s1);
            }
            if (best * 10 < mag * 7 || mag < (INT64)nx * ny * 3 * 255 / 16) continue;   // not regular, or fainter than one level
            if (!any) {
                any = true;
                out.resize((size_t)W * H * 4);
                for (int j = 0; j < H; j++) memcpy(&out[(size_t)j * W * 4], sx + (size_t)j * sp, (size_t)W * 4);
            }
            for (int j = 0; j < ny; j++)
                for (int i = 0; i < nx; i++) {
                    BYTE* o = &out[((size_t)(ty + j) * W + tx + i) * 4];
                    int a = solid ? 255 * 255 : px[j + 1][i + 1][3] - hh[j][i][3];
                    a = a < 0 ? 0 : a > 255 * 255 ? 255 * 255 : a;
                    if (a >= 128)
                        for (int e = 0; e < 3; e++) {
                            INT64 v = (INT64)(px[j + 1][i + 1][e] - hh[j][i][e]) * 255 / a;
                            o[e] = (BYTE)(v < 0 ? 0 : v > 255 ? 255 : v);
                        }
                    if (!solid) o[3] = (BYTE)((a + 127) / 255);
                }
        }
    return any;
}

// K-times enlarged copy (Catmull-Rom on premultiplied colour) of the rectangle x,y,w,h of `s`.
// Many of the engine's pictures without transparency keep 0 in the alpha byte and are drawn as solid pictures (the
// cards' skill view, for one): there the colours count as they are and must not be weighted with alpha.
static void* EnlargeRect(void* s, int x, int y, int w, int h, int k) {
    int W = SfW(s), H = SfH(s), sp = SfPitch(s);
    if (SfBpp(s) != 32 || x < 0 || y < 0 || w <= 0 || h <= 0 || x + w > W || y + h > H) return nullptr;
    const BYTE* sx = SfPx(s);
    void* d = SfNew(w * k, h * k, SfAlpha(s));
    if (!d) return nullptr;
    DWORD all = 0;
    for (int j = 0; j < h; j++) {
        const DWORD* p = (const DWORD*)(sx + (size_t)(y + j) * sp) + x;
        for (int i = 0; i < w; i++) all |= p[i];
    }
    if (!all) return d;
    bool solid = !SfAlpha(s) || !(all >> 24);
    std::vector<BYTE> even;
    if (RemoveDither(sx, sp, W, H, x, y, w, h, solid, even)) { sx = even.data(); sp = W * 4; }
    float wt[4][4];
    for (int p = 0; p < k; p++) {
        float t = (p + 0.5f) / k - 0.5f;
        if (t < 0) t += 1;
        float t2 = t * t, t3 = t2 * t;
        wt[p][0] = 0.5f * (-t3 + 2 * t2 - t); wt[p][1] = 0.5f * (3 * t3 - 5 * t2 + 2);
        wt[p][2] = 0.5f * (-3 * t3 + 4 * t2 + t); wt[p][3] = 0.5f * (t3 - t2);
    }
    std::vector<float> tmp((size_t)w * k * (h + 4) * 4), row((size_t)(w + 4) * 4);
    for (int j = -2; j < h + 2; j++) {
        int yy = y + j; yy = yy < 0 ? 0 : yy >= H ? H - 1 : yy;
        const BYTE* p = sx + (size_t)yy * sp;
        for (int i = -2; i < w + 2; i++) {
            int xx = x + i; xx = xx < 0 ? 0 : xx >= W ? W - 1 : xx;
            const BYTE* c = p + xx * 4; float* r = &row[(size_t)(i + 2) * 4];
            float a = solid ? 1 : c[3] / 255.0f;
            r[0] = c[0] * a; r[1] = c[1] * a; r[2] = c[2] * a; r[3] = c[3];
        }
        float* o = &tmp[(size_t)(j + 2) * w * k * 4];
        for (int i = 0; i < w; i++)
            for (int q = 0; q < k; q++, o += 4) {
                const float* r = &row[(size_t)(i + 2 - (q * 2 + 1 < k ? 2 : 1)) * 4];
                for (int c = 0; c < 4; c++) o[c] = r[c] * wt[q][0] + r[c + 4] * wt[q][1] + r[c + 8] * wt[q][2] + r[c + 12] * wt[q][3];
            }
    }
    BYTE* dp = SfPx(d); int dpt = SfPitch(d); size_t st = (size_t)w * k * 4;
    for (int j = 0; j < h; j++)
        for (int q = 0; q < k; q++) {
            const float* r = &tmp[(size_t)(j + 2 - (q * 2 + 1 < k ? 2 : 1)) * st];
            BYTE* o = dp + (size_t)(j * k + q) * dpt;
            for (int i = 0; i < w * k; i++, o += 4, r += 4) {
                float v[4];
                for (int c = 0; c < 4; c++) v[c] = r[c] * wt[q][0] + r[c + st] * wt[q][1] + r[c + st * 2] * wt[q][2] + r[c + st * 3] * wt[q][3];
                float a = v[3] < 0 ? 0 : v[3] > 255 ? 255 : v[3], inv = solid ? 1 : a > 0.5f ? 255.0f / a : 0;
                if (inv == 0) {   // invisible here, but keep the colour underneath
                    *(DWORD*)o = *(const DWORD*)(sx + (size_t)(y + j) * sp + (size_t)(x + i / k) * 4) & 0xFFFFFF;
                    continue;
                }
                for (int c = 0; c < 3; c++) { float f = v[c] * inv; o[c] = (BYTE)(f < 0 ? 0 : f > 255 ? 255 : f + 0.5f); }
                o[3] = (BYTE)(a + 0.5f);
            }
        }
    return d;
}

// --- characters ------------------------------------------------------------------------------
struct TextParams { void* vt; int font, size; int a[4]; float edge1, edge2; int b[4]; };   // CTextSurfaceProperty
static_assert(sizeof(TextParams) == 0x34, "layout");
typedef void*(__stdcall* PFN_TextCache)(TextParams*, void*);
typedef void*(__stdcall* PFN_Dashes)(int, int, TextParams*);
static PFN_TextCache o_TextCache;
static PFN_Dashes o_Dashes;
static LONGLONG Qpc() { LARGE_INTEGER l; QueryPerformanceCounter(&l); return l.QuadPart; }
static int EdgePad(const TextParams& p) {   // same rule as 0x6407c0
    int a = (int)ceilf(p.edge1), b = (int)ceilf(p.edge2);
    if (a > p.size) a = p.size;
    if (b > p.size) b = p.size;
    return a > b ? a : b;
}
static TextParams ScaleParams(const TextParams& p, int k) {
    TextParams q = p;
    q.size *= k; q.edge1 *= k; q.edge2 *= k;
    return q;
}
// The font rounds its baseline differently at K times the size, which can move the letters by up to half a pixel.
// The first solid character of each font size decides the correction, so all letters of a line keep one baseline.
static std::map<std::tuple<int, int, int>, int> g_baseFix;
static std::mutex g_baseMx;
static int BaseFix(const TextParams& p, void* s1, void* big, int off, int k) {
    auto key = std::make_tuple(p.font, p.size, k);
    std::lock_guard<std::mutex> lk(g_baseMx);
    auto it = g_baseFix.find(key);
    if (it != g_baseFix.end()) return it->second;
    int w = SfW(s1), h = SfH(s1), bw = SfW(big), bh = SfH(big), p1 = SfPitch(s1), pb = SfPitch(big);
    const BYTE *a = SfPx(s1), *b = SfPx(big);
    double ink = 0, best = 1e30;
    int fix = 0;
    for (int n = 0; n <= 2 * k; n++) {   // 0, -1, 1, -2, 2 ...: ties go to the smaller move
        int dy = n & 1 ? -(n + 1) / 2 : n / 2;
        double e = 0; ink = 0;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int v = 0;
                for (int j = 0; j < k; j++)
                    for (int i = 0; i < k; i++) {
                        int sx = x * k + i - off, sy = y * k + j - off - dy;
                        if (sx >= 0 && sy >= 0 && sx < bw && sy < bh) v += b[(size_t)sy * pb + sx * 4 + 3];
                    }
                int o = a[(size_t)y * p1 + x * 4 + 3];
                e += abs(v / (k * k) - o); ink += o;
            }
        if (e < best * 0.97) { best = e; fix = dy; }
    }
    if (ink < 255 * 12) return 0;   // a space or a dot: let a later character decide
    if (g_cfg.verbose) Log("font %d size %d: baseline moved by %d of %d", p.font, p.size, fix, k);
    return g_baseFix[key] = fix;
}
// Puts the engine's own K-times rendering on a surface of exactly K times the 1x size, lined up on the glyph box.
static void AttachGlyph(void* s1, void* big, int off, int k, int dy = 0) {
    int w = SfW(s1), h = SfH(s1);
    auto t = std::make_shared<Twin>();
    t->s = SfNew(w * k, h * k, SfAlpha(s1)); t->w = w; t->h = h; t->k = k;
    if (!t->s) return;
    int bw = SfW(big), bh = SfH(big), bp = SfPitch(big), dp = SfPitch(t->s);
    const BYTE* s = SfPx(big); BYTE* d = SfPx(t->s);
    DWORD clear = 0;   // transparent pixels keep the text colour, as in the engine's own images
    for (int i = 0; i < bw * bh && !clear; i++) { DWORD c = *(const DWORD*)(s + (size_t)(i / bw) * bp + (i % bw) * 4); if (!(c >> 24)) clear = c; }
    for (int y = 0; y < h * k; y++) {
        DWORD* o = (DWORD*)(d + (size_t)y * dp);
        int sy = y - off - dy;
        const DWORD* r = sy >= 0 && sy < bh ? (const DWORD*)(s + (size_t)sy * bp) : nullptr;
        for (int x = 0; x < w * k; x++) { int sx = x - off; o[x] = r && sx >= 0 && sx < bw ? r[sx] : clear; }
    }
    TwinPut(SfPx(s1), t);
}
static void* __stdcall h_TextCache(TextParams* p, void* str) {
    void* r = o_TextCache(p, str);
    int k = TextK();
    if (!r || !k || t_inText || SfBpp(r) != 32) return r;
    TwinP have = TwinOf(SfPx(r), SfW(r), SfH(r));
    if (have && have->k == k) return r;
    t_inText++;
    LONGLONG t0 = Qpc();
    TextParams q = ScaleParams(*p, k);
    if (void* big = o_TextCache(&q, str)) {
        int off = k * EdgePad(*p) - EdgePad(q);
        AttachGlyph(r, big, off, k, BaseFix(*p, r, big, off, k));
        if (g_cfg.verbose && g_stGlyph < 40)
            Log("glyph font %d size %d edges %.2f %.2f a=%x %x %x %x b=%x %x %x %x: %dx%d, big %dx%d", p->font, p->size, p->edge1, p->edge2, p->a[0], p->a[1],
                p->a[2], p->a[3], p->b[0], p->b[1], p->b[2], p->b[3], SfW(r), SfH(r), SfW(big), SfH(big));
        SfRelease(big);
        g_stGlyph++;
    }
    static LONGLONG freq = 0;
    if (!freq) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); freq = f.QuadPart; }
    g_stGlyphUs += (int)((Qpc() - t0) * 1000000 / freq);
    t_inText--;
    return r;
}
static void* __stdcall h_Dashes(int w, int h, TextParams* p) {   // long dashes are drawn as one stretched line
    void* r = o_Dashes(w, h, p);
    int k = TextK();
    if (!r || !k || t_inText || SfBpp(r) != 32) return r;
    t_inText++;
    TextParams q = ScaleParams(*p, k);
    if (void* big = o_Dashes(w * k, h * k, &q)) { AttachGlyph(r, big, 0, k); SfRelease(big); }
    t_inText--;
    return r;
}

// --- blits -----------------------------------------------------------------------------------
static void* o_blt[28];
static bool TwinnableDst(void* dst, int w, int h) { return *(DWORD*)dst == kVtSurface && w > 0 && h > 0 && (INT64)w * h <= 2100000 && SfBpp(dst) == 32; }
struct Mirror {   // decided before the 1x blit runs, because a new twin starts from the old contents
    TwinP d, s;
    void* tmp = nullptr;      // enlarged source rectangle, when the source has no twin
    int k = 0, ox = 0, oy = 0;
    void* src() { return tmp ? tmp : s->s; }
    Mirror(void* dst, void* sf, int x, int y, int w, int h) {
        if (!g_twinCount || t_inText || !dst) return;
        int dw = SfW(dst), dh = SfH(dst);
        BYTE* dp = SfPx(dst);
        d = TwinOf(dp, dw, dh);
        if (sf) s = TwinOf(SfPx(sf), SfW(sf), SfH(sf));
        if (!d && !s) return;
        t_inText++;
        k = d ? d->k : s->k;
        if (s && s->k != k) s = nullptr;
        if (!d) {
            if (TwinnableDst(dst, dw, dh)) {
                auto t = std::make_shared<Twin>();
                t->s = EnlargeRect(dst, 0, 0, dw, dh, k); t->w = dw; t->h = dh; t->k = k;
                if (t->s) { d = t; TwinPut(dp, t); }
            } else VLOG("text drawn onto a surface without a twin: vt %lx %dx%d", *(DWORD*)dst, dw, dh);
        }
        if (d && sf && !s) {
            int x1 = x + w, y1 = y + h, W = SfW(sf), H = SfH(sf);
            if (x < 0) x = 0;
            if (y < 0) y = 0;
            if (x1 > W) x1 = W;
            if (y1 > H) y1 = H;
            tmp = EnlargeRect(sf, x, y, x1 - x, y1 - y, k);
            ox = x; oy = y;
            if (!tmp) { TwinDrop(dp); d = nullptr; }
        }
        if (d) g_stBlit++;
        t_inText--;
    }
    explicit operator bool() const { return d != nullptr; }
    ~Mirror() { if (tmp) SfRelease(tmp); }
};
#define BLT(I, ...) ((void(THISCALL*)(__VA_ARGS__))o_blt[I])
template <int I> static void THISCALL hb_Rect(void* b, void* d, int dx, int dy, void* s, int sx, int sy, int w, int h) {
    Mirror m(d, s, sx, sy, w, h);
    auto f = BLT(I, void*, void*, int, int, void*, int, int, int, int);
    f(b, d, dx, dy, s, sx, sy, w, h);
    if (m) f(b, m.d->s, dx * m.k, dy * m.k, m.src(), (sx - m.ox) * m.k, (sy - m.oy) * m.k, w * m.k, h * m.k);
}
template <int I, bool Radius> static void THISCALL hb_Rect1(void* b, void* d, int dx, int dy, void* s, int sx, int sy, int w, int h, int v) {
    Mirror m(d, s, sx, sy, w, h);
    auto f = BLT(I, void*, void*, int, int, void*, int, int, int, int, int);
    f(b, d, dx, dy, s, sx, sy, w, h, v);
    if (m) f(b, m.d->s, dx * m.k, dy * m.k, m.src(), (sx - m.ox) * m.k, (sy - m.oy) * m.k, w * m.k, h * m.k, Radius ? v * m.k : v);
}
template <int I> static void THISCALL hb_Rect3(void* b, void* d, int dx, int dy, void* s, int sx, int sy, int w, int h, int r, int g, int bl) {
    Mirror m(d, s, sx, sy, w, h);
    auto f = BLT(I, void*, void*, int, int, void*, int, int, int, int, int, int, int);
    f(b, d, dx, dy, s, sx, sy, w, h, r, g, bl);
    if (m) f(b, m.d->s, dx * m.k, dy * m.k, m.src(), (sx - m.ox) * m.k, (sy - m.oy) * m.k, w * m.k, h * m.k, r, g, bl);
}
template <int I> static void THISCALL hb_Fill1(void* b, void* d, int x, int y, int w, int h, int v) {
    Mirror m(d, nullptr, 0, 0, 0, 0);
    auto f = BLT(I, void*, void*, int, int, int, int, int);
    f(b, d, x, y, w, h, v);
    if (m) f(b, m.d->s, x * m.k, y * m.k, w * m.k, h * m.k, v);
}
template <int I> static void THISCALL hb_Fill3(void* b, void* d, int x, int y, int w, int h, int r, int g, int bl) {
    Mirror m(d, nullptr, 0, 0, 0, 0);
    auto f = BLT(I, void*, void*, int, int, int, int, int, int, int);
    f(b, d, x, y, w, h, r, g, bl);
    if (m) f(b, m.d->s, x * m.k, y * m.k, w * m.k, h * m.k, r, g, bl);
}
template <int I> static void THISCALL hb_Fill4(void* b, void* d, int x, int y, int w, int h, int r, int g, int bl, int a) {
    Mirror m(d, nullptr, 0, 0, 0, 0);
    auto f = BLT(I, void*, void*, int, int, int, int, int, int, int, int);
    f(b, d, x, y, w, h, r, g, bl, a);
    if (m) f(b, m.d->s, x * m.k, y * m.k, w * m.k, h * m.k, r, g, bl, a);
}
template <int I> static void THISCALL hb_StretchI(void* b, void* d, int dx, int dy, int dw, int dh, void* s, int sx, int sy, int sw, int sh) {
    Mirror m(d, s, sx, sy, sw, sh);
    auto f = BLT(I, void*, void*, int, int, int, int, void*, int, int, int, int);
    f(b, d, dx, dy, dw, dh, s, sx, sy, sw, sh);
    if (m) f(b, m.d->s, dx * m.k, dy * m.k, dw * m.k, dh * m.k, m.src(), (sx - m.ox) * m.k, (sy - m.oy) * m.k, sw * m.k, sh * m.k);
}
template <int I> static void THISCALL hb_StretchIF(void* b, void* d, int dx, int dy, int dw, int dh, void* s, float sx, float sy, float sw, float sh) {
    Mirror m(d, s, (int)floorf(sx), (int)floorf(sy), (int)ceilf(sx + sw) - (int)floorf(sx), (int)ceilf(sy + sh) - (int)floorf(sy));
    auto f = BLT(I, void*, void*, int, int, int, int, void*, float, float, float, float);
    f(b, d, dx, dy, dw, dh, s, sx, sy, sw, sh);
    if (m) f(b, m.d->s, dx * m.k, dy * m.k, dw * m.k, dh * m.k, m.src(), (sx - m.ox) * m.k, (sy - m.oy) * m.k, sw * m.k, sh * m.k);
}
template <int I> static void THISCALL hb_StretchF(void* b, void* d, float dx, float dy, float dw, float dh, void* s, float sx, float sy, float sw, float sh) {
    Mirror m(d, s, (int)floorf(sx), (int)floorf(sy), (int)ceilf(sx + sw) - (int)floorf(sx), (int)ceilf(sy + sh) - (int)floorf(sy));
    auto f = BLT(I, void*, void*, float, float, float, float, void*, float, float, float, float);
    f(b, d, dx, dy, dw, dh, s, sx, sy, sw, sh);
    if (m) f(b, m.d->s, dx * m.k, dy * m.k, dw * m.k, dh * m.k, m.src(), (sx - m.ox) * m.k, (sy - m.oy) * m.k, sw * m.k, sh * m.k);
}

typedef void*(THISCALL* PFN_SurfDtor)(void*, int);
static PFN_SurfDtor o_SurfDtor;
static void* THISCALL h_SurfDtor(void* s, int f) {
    TwinDrop(((void**)s)[0x2C / 4]);
    return o_SurfDtor(s, f);
}

// --- surface -> texture ----------------------------------------------------------------------
// Mean difference between the twin, averaged back to 1x, and the surface itself (0..255, premultiplied).
static float TwinError(const BYTE* px, UINT pitch, const Twin& t) {
    const BYTE* tp = SfPx(t.s); int tpt = SfPitch(t.s), k = t.k;
    const bool solid = !SfAlpha(t.s);   // alpha means nothing: compare the colours alone
    double err = 0, ink = 0;
    for (int y = 0; y < t.h; y++)
        for (int x = 0; x < t.w; x++) {
            const BYTE* c = px + (size_t)y * pitch + x * 4;
            int v[4] = {}, n = k * k;
            for (int j = 0; j < k; j++)
                for (int i = 0; i < k; i++) {
                    const BYTE* q = tp + (size_t)(y * k + j) * tpt + (x * k + i) * 4;
                    for (int e = 0; e < 3; e++) v[e] += solid ? q[e] : q[e] * q[3] / 255;
                    v[3] += solid ? 0 : q[3];
                }
            int m = 0, top = 0;
            for (int e = 0; e < 4; e++) {
                int o = solid ? (e < 3 ? c[e] : 0) : e < 3 ? c[e] * c[3] / 255 : c[3], b = v[e] / n, df = abs(b - o);
                if (df > m) m = df;
                if (o > top) top = o;
                if (b > top) top = b;
            }
            err += m;
            ink += solid ? top : c[3] > v[3] / n ? c[3] : v[3] / n;
        }
    return ink > 0 ? (float)(err * 255.0 / ink) : 0;
}
// Thin outlines alone give 50-60 with everything in place; a wrong or shifted image gives well over 100.
static const float kMaxError = 90;
static bool TextShadow(ID3D11Device* dev, const D3D11_TEXTURE2D_DESC& d, const D3D11_SUBRESOURCE_DATA* init, Shadow& out) {
    TwinP t = TwinOf((void*)init->pSysMem, d.Width, d.Height);
    if (!t) return false;
    float e = TwinError((const BYTE*)init->pSysMem, init->SysMemPitch, *t);
    if (g_cfg.verbose >= 2 && (e > kMaxError ? g_stReject < 12 : g_stTex < 12)) {   // debugging: raw images for tools/raw.py
        char fn[MAX_PATH];
        for (int big = 0; big < 2; big++) {
            int w = big ? t->w * t->k : t->w, h = big ? t->h * t->k : t->h, pt = big ? SfPitch(t->s) : (int)init->SysMemPitch;
            const BYTE* p = big ? SfPx(t->s) : (const BYTE*)init->pSysMem;
            snprintf(fn, sizeof fn, "%sRanceX4K_%s_%03d_%d_%dx%d.raw", g_dir, e > kMaxError ? "rej" : "dump", (int)(e > kMaxError ? g_stReject : g_stTex), big, w, h);
            if (FILE* f = fopen(fn, "wb")) { for (int y = 0; y < h; y++) fwrite(p + (size_t)y * pt, 4, w, f); fclose(f); }
        }
    }
    if (e > kMaxError) {
        g_stReject++;
        VLOG("text texture %ux%u: twin differs from the game's image (%.1f), upscaling it instead", d.Width, d.Height, e);
        return false;
    }
    UINT W = t->w * t->k, H = t->h * t->k, mips = 1;
    if (d.MipLevels > 1) for (UINT m = W > H ? W : H; m > 1 && mips < d.MipLevels + 1; m >>= 1) mips++;
    std::vector<std::vector<BYTE>> lv(mips);
    std::vector<D3D11_SUBRESOURCE_DATA> sd(mips);
    sd[0] = {SfPx(t->s), (UINT)SfPitch(t->s), 0};
    UINT pw = W, ph = H;
    const bool solid = !SfAlpha(t->s);
    for (UINT m = 1; m < mips; m++) {
        UINT w = pw > 1 ? pw / 2 : 1, h = ph > 1 ? ph / 2 : 1;
        lv[m].resize((size_t)w * h * 4);
        const BYTE* s = (const BYTE*)sd[m - 1].pSysMem; UINT sp = sd[m - 1].SysMemPitch;
        for (UINT y = 0; y < h; y++)
            for (UINT x = 0; x < w; x++) {
                UINT x1 = x * 2 + 1 < pw ? x * 2 + 1 : x * 2, y1 = y * 2 + 1 < ph ? y * 2 + 1 : y * 2;
                const BYTE* q[4] = {s + y * 2 * sp + x * 8, s + y * 2 * sp + x1 * 4, s + y1 * sp + x * 8, s + y1 * sp + x1 * 4};
                UINT a = q[0][3] + q[1][3] + q[2][3] + q[3][3];
                BYTE* o = &lv[m][((size_t)y * w + x) * 4];
                for (int c = 0; c < 3; c++)   // (solid pictures: alpha is ignored)
                    o[c] = solid ? (BYTE)((q[0][c] + q[1][c] + q[2][c] + q[3][c] + 2) / 4) : a ? (BYTE)((q[0][c] * q[0][3] + q[1][c] * q[1][3] + q[2][c] * q[2][3] + q[3][c] * q[3][3] + a / 2) / a) : q[0][c];
                o[3] = (BYTE)((a + 2) / 4);
            }
        sd[m] = {lv[m].data(), w * 4, 0};
        pw = w; ph = h;
    }
    D3D11_TEXTURE2D_DESC n = d;
    n.Width = W; n.Height = H; n.MipLevels = mips;
    if (FAILED(o_CreateTexture2D(dev, &n, sd.data(), &out.tex))) return false;
    if (FAILED(dev->lpVtbl->CreateShaderResourceView(dev, (ID3D11Resource*)out.tex, nullptr, &out.srv))) { out.Release(); return false; }
    out.w = W; out.h = H; out.fmt = d.Format; out.mips = mips;
    g_stTex++;
    if (g_cfg.verbose && g_stTex < 200) VLOG("text texture %ux%u mips %u -> %ux%u, difference %.1f", d.Width, d.Height, d.MipLevels, W, H, e);
    return true;
}

static void InstallTextHooks() {
    if (!g_cfg.nativeText) return;
    static const BYTE eCache[10] = {0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0xAE, 0x63, 0x74, 0x00};
    static const BYTE eDash[5] = {0x83, 0xEC, 0x08, 0x53, 0x8B};
    static const BYTE eDash8[8] = {0x83, 0xEC, 0x08, 0x53, 0x8B, 0x5C, 0x24, 0x18};
    void** vb = (void**)kVtBlitter; void** vs = (void**)kVtSurface;
    // another build of the exe: leave text alone (it is then upscaled like the rest)
    if ((DWORD)(UINT_PTR)GetModuleHandleA(nullptr) != 0x400000 || IsBadReadPtr(vb, 29 * 4) || IsBadReadPtr(vs, 13 * 4) || (DWORD)vb[7] != 0x478F60 ||
        (DWORD)vb[23] != 0x478DF0 || (DWORD)vb[27] != 0x479ED0 || (DWORD)vs[2] != 0x692EC0 || (DWORD)vs[12] != 0x692E30 ||
        memcmp((void*)kVaTextCache, eCache, 10) || memcmp((void*)kVaDashes, eDash8, 8)) {
        Log("this Rance10.exe is a different build: native text is off, everything else works");
        return;
    }
    (void)eDash;
    o_TextCache = (PFN_TextCache)InlineHook32(kVaTextCache, 10, eCache, (void*)h_TextCache);
    o_Dashes = (PFN_Dashes)InlineHook32(kVaDashes, 8, eDash8, (void*)h_Dashes);
    if (!o_TextCache || !o_Dashes) { Log("text hooks failed"); return; }
    void* h[28] = {};
    h[3] = (void*)hb_Rect<3>; h[4] = (void*)hb_Rect<4>; h[5] = (void*)hb_Rect1<5, false>; h[6] = (void*)hb_Rect<6>; h[7] = (void*)hb_Rect<7>;
    h[8] = (void*)hb_Rect3<8>; h[9] = (void*)hb_Rect<9>; h[10] = (void*)hb_Rect<10>; h[11] = (void*)hb_Fill3<11>; h[12] = (void*)hb_Fill1<12>;
    h[13] = (void*)hb_Fill4<13>; h[14] = (void*)hb_StretchIF<14>; h[15] = (void*)hb_StretchI<15>; h[16] = (void*)hb_StretchI<16>;
    h[17] = (void*)hb_Rect<17>; h[18] = (void*)hb_Rect<18>; h[19] = (void*)hb_Rect<19>; h[20] = (void*)hb_Rect<20>;
    h[21] = (void*)hb_Rect1<21, true>; h[22] = (void*)hb_Rect1<22, true>; h[23] = (void*)hb_Rect<23>; h[24] = (void*)hb_Rect<24>;
    h[25] = (void*)hb_Fill4<25>; h[26] = (void*)hb_StretchIF<26>; h[27] = (void*)hb_StretchF<27>;
    DWORD old;
    VirtualProtect(vb, 28 * 4, PAGE_READWRITE, &old);
    for (int i = 3; i < 28; i++) { o_blt[i] = vb[i]; if (h[i]) vb[i] = h[i]; }
    VirtualProtect(vb, 28 * 4, old, &old);
    VirtualProtect(vs + 12, 4, PAGE_READWRITE, &old);
    o_SurfDtor = (PFN_SurfDtor)vs[12]; vs[12] = (void*)h_SurfDtor;
    VirtualProtect(vs + 12, 4, old, &old);
    g_textHooks = true;
    Log("native text hooks installed");
}
