// Logging-only d3d11.dll proxy for The Shell (TheShell.exe) (Artemis engine, 64-bit). Learns how the engine creates
// its window, swap chain, render targets and text textures. Writes RanceXProbe.log next to the game.
// F7 (or frame 300) logs every call of two frames in detail.
#include "common.h"
#include <d3d11_3.h>
#include <map>
#include <set>
#include <string>
#include <vector>
#include <mutex>
#include "ctx_wrap_gen.h"

static int g_frame = 0;
static ID3D11Device* g_dev = nullptr;
static ID3D11DeviceContext4* g_real = nullptr;
static CtxWrap* g_wrap = nullptr;
static ID3D11DeviceContext4Vtbl g_wrapVtbl;
static bool g_detail = false;
static int g_detailFrames = 0;
static std::recursive_mutex g_mx;
static std::map<void*, std::string> g_res;
static std::set<std::string> g_seen;
static int g_draws = 0, g_uploads = 0, g_maps = 0;
static BYTE* g_exe = nullptr;

static std::string Chain(int depth) {   // x64: no frame pointers in MSVC code, so scan the stack for exe addresses
    std::string out;
    void** sp = (void**)__builtin_frame_address(0);
    auto nt = (IMAGE_NT_HEADERS*)(g_exe + ((IMAGE_DOS_HEADER*)g_exe)->e_lfanew);
    BYTE* lo = g_exe + nt->OptionalHeader.BaseOfCode;
    BYTE* hi = lo + nt->OptionalHeader.SizeOfCode;
    int found = 0;
    for (int i = 0; i < 400 && found < depth; i++) {
        BYTE* v = (BYTE*)sp[i];
        if (v >= lo && v < hi) {
            char b[24]; snprintf(b, sizeof b, "%llx ", (unsigned long long)(ULONG_PTR)v); out += b; found++;
        }
    }
    return out;
}
static void LogChainOnce(const char* what, int depth) {
    std::string c = std::string(what) + ": " + Chain(depth);
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    if (g_seen.insert(c).second) Log("CHAIN %s", c.c_str());
}
static std::string DescTex(const D3D11_TEXTURE2D_DESC* d) {
    char b[200];
    snprintf(b, sizeof b, "tex %ux%u fmt=%d mips=%u arr=%u ms=%u usage=%d bind=0x%x cpu=0x%x misc=0x%x", d->Width, d->Height,
             d->Format, d->MipLevels, d->ArraySize, d->SampleDesc.Count, d->Usage, d->BindFlags, d->CPUAccessFlags, d->MiscFlags);
    return b;
}
static std::string ResName(void* r) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_res.find(r);
    if (it == g_res.end()) { char b[32]; snprintf(b, sizeof b, "?%p", r); return b; }
    return it->second;
}
static void* ViewRes(void* view) {
    if (!view) return nullptr;
    ID3D11Resource* r = nullptr;
    ((ID3D11View*)view)->lpVtbl->GetResource((ID3D11View*)view, &r);
    if (r) r->lpVtbl->Release(r);
    return r;
}

// ---------------- device hooks
static HRESULT(STDMETHODCALLTYPE* o_CreateTexture2D)(ID3D11Device*, const D3D11_TEXTURE2D_DESC*, const D3D11_SUBRESOURCE_DATA*,
                                                     ID3D11Texture2D**);
struct RecentGlyph { int w, h; std::vector<DWORD> px; std::string ch; void* img; };
static std::vector<RecentGlyph> g_recent;
static std::mutex g_recentMx;
static void FindGlyphs(const D3D11_TEXTURE2D_DESC* d, const D3D11_SUBRESOURCE_DATA* init, int texNo) {
    if (!init || d->Format != DXGI_FORMAT_R8G8B8A8_UNORM || d->Width > 2048 || d->Height > 2048) return;
    std::vector<RecentGlyph> rg;
    { std::lock_guard<std::mutex> l(g_recentMx); rg.swap(g_recent); }
    if (rg.empty()) return;
    const BYTE* base = (const BYTE*)init->pSysMem; UINT pitch = init->SysMemPitch;
    int found = 0, missed = 0; std::string pos;
    for (auto& g : rg) {
        bool hit = false;
        // first inked pixel of the glyph as anchor
        int ax = -1, ay = -1;
        for (int y = 0; y < g.h && ax < 0; y++) for (int x = 0; x < g.w; x++) if (g.px[y * g.w + x] >> 24) { ax = x; ay = y; break; }
        if (ax < 0) continue;
        DWORD anchor = g.px[ay * g.w + ax];
        for (int y = 0; y + g.h <= (int)d->Height && !hit; y++)
            for (int x = 0; x + g.w <= (int)d->Width && !hit; x++) {
                const DWORD* row = (const DWORD*)(base + (y + ay) * pitch) + x + ax;
                if (*row != anchor) continue;
                bool ok = true;
                for (int yy = 0; yy < g.h && ok; yy++) if (memcmp(base + (y + yy) * pitch + x * 4, &g.px[yy * g.w], g.w * 4)) ok = false;
                if (ok) { hit = true; char b[64]; snprintf(b, sizeof b, "'%s'%dx%d@%d,%d ", g.ch.c_str(), g.w, g.h, x, y); if (pos.size() < 600) pos += b; }
            }
        if (hit) found++; else missed++;
    }
    Log("ATLAS? #%d %ux%u: %d glyphs found, %d missed: %s", texNo, d->Width, d->Height, found, missed, pos.c_str());
    if (missed && rg.size()) {
        static int dumps = 0;
        if (dumps++ < 3) {
            char p[MAX_PATH]; snprintf(p, sizeof p, "%sprobe_tex%d_%ux%u.raw", g_dir, texNo, d->Width, d->Height);
            if (FILE* f = fopen(p, "wb")) { for (UINT y = 0; y < d->Height; y++) fwrite(base + y * pitch, 4, d->Width, f); fclose(f); }
            auto& g = rg[0];
            snprintf(p, sizeof p, "%sprobe_glyph%d_%dx%d.raw", g_dir, texNo, g.w, g.h);
            if (FILE* f = fopen(p, "wb")) { fwrite(g.px.data(), 4, g.px.size(), f); fclose(f); }
        }
    }
}
static HRESULT STDMETHODCALLTYPE h_CreateTexture2D(ID3D11Device* d, const D3D11_TEXTURE2D_DESC* desc, const D3D11_SUBRESOURCE_DATA* init,
                                                   ID3D11Texture2D** out) {
    HRESULT hr = o_CreateTexture2D(d, desc, init, out);
    static int n = 0;
    FindGlyphs(desc, init, n);
    std::string s = DescTex(desc);
    if (SUCCEEDED(hr) && out && *out) {
        char b[64]; snprintf(b, sizeof b, "#%d ", n);
        std::lock_guard<std::recursive_mutex> lk(g_mx);
        g_res[*out] = b + s;
    }
    if (n < 3000 || (desc->BindFlags & D3D11_BIND_RENDER_TARGET) || g_detail)
        Log("CreateTexture2D #%d %s init=%d -> %p", n, s.c_str(), init != nullptr, out ? *out : 0);
    if (desc->BindFlags & D3D11_BIND_RENDER_TARGET) { char w[64]; snprintf(w, sizeof w, "rt %ux%u", desc->Width, desc->Height); LogChainOnce(w, 8); }
    else { char w[64]; snprintf(w, sizeof w, "tex init=%d usage=%d", init != nullptr, desc->Usage); LogChainOnce(w, 8); }
    n++;
    return hr;
}
static HRESULT(STDMETHODCALLTYPE* o_CreateRTV)(ID3D11Device*, ID3D11Resource*, const D3D11_RENDER_TARGET_VIEW_DESC*, ID3D11RenderTargetView**);
static HRESULT STDMETHODCALLTYPE h_CreateRTV(ID3D11Device* d, ID3D11Resource* r, const D3D11_RENDER_TARGET_VIEW_DESC* desc,
                                             ID3D11RenderTargetView** out) {
    HRESULT hr = o_CreateRTV(d, r, desc, out);
    Log("CreateRTV res=%s -> %p", ResName(r).c_str(), out ? *out : 0);
    return hr;
}
static HRESULT(STDMETHODCALLTYPE* o_CreateUAV)(ID3D11Device*, ID3D11Resource*, const D3D11_UNORDERED_ACCESS_VIEW_DESC*, ID3D11UnorderedAccessView**);
static HRESULT STDMETHODCALLTYPE h_CreateUAV(ID3D11Device* d, ID3D11Resource* r, const D3D11_UNORDERED_ACCESS_VIEW_DESC* desc,
                                             ID3D11UnorderedAccessView** out) {
    HRESULT hr = o_CreateUAV(d, r, desc, out);
    Log("CreateUAV res=%s -> %p", ResName(r).c_str(), out ? *out : 0);
    return hr;
}
static HRESULT(STDMETHODCALLTYPE* o_CreateBuffer)(ID3D11Device*, const D3D11_BUFFER_DESC*, const D3D11_SUBRESOURCE_DATA*, ID3D11Buffer**);
static HRESULT STDMETHODCALLTYPE h_CreateBuffer(ID3D11Device* d, const D3D11_BUFFER_DESC* desc, const D3D11_SUBRESOURCE_DATA* init,
                                                ID3D11Buffer** out) {
    HRESULT hr = o_CreateBuffer(d, desc, init, out);
    static int n = 0;
    if (SUCCEEDED(hr) && out && *out) {
        char b[100]; snprintf(b, sizeof b, "buf#%d %u bind=0x%x usage=%d", n, desc->ByteWidth, desc->BindFlags, desc->Usage);
        std::string full = b;
        if (init && init->pSysMem && (desc->BindFlags & (D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_CONSTANT_BUFFER)) && desc->ByteWidth <= 128) {
            const float* fp = (const float*)init->pSysMem; full += " [";
            for (UINT i = 0; i < desc->ByteWidth / 4; i++) { char t[24]; snprintf(t, sizeof t, "%g ", fp[i]); full += t; }
            full += "]";
        }
        { std::lock_guard<std::recursive_mutex> lk(g_mx); g_res[*out] = full; }
        if (n < 200) Log("CreateBuffer %s -> %p", b, *out);
    }
    n++;
    return hr;
}
static void DumpBlob(const char* kind, int k, const void* bc, SIZE_T n) {
    char p[MAX_PATH];
    snprintf(p, sizeof p, "%sprobe_shaders", g_dir); CreateDirectoryA(p, 0);
    snprintf(p, sizeof p, "%sprobe_shaders\\%s_%03d.cso", g_dir, kind, k);
    if (FILE* f = fopen(p, "wb")) { fwrite(bc, 1, n, f); fclose(f); }
}
static HRESULT(STDMETHODCALLTYPE* o_CreateVS)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11VertexShader**);
static HRESULT STDMETHODCALLTYPE h_CreateVS(ID3D11Device* d, const void* bc, SIZE_T n, ID3D11ClassLinkage* l, ID3D11VertexShader** out) {
    HRESULT hr = o_CreateVS(d, bc, n, l, out);
    static int k = 0;
    DumpBlob("vs", k, bc, n);
    Log("CreateVS #%d size=%u -> %p", k, (unsigned)n, out ? *out : 0);
    if (out && *out) { char b[32]; snprintf(b, sizeof b, "vs#%d", k); std::lock_guard<std::recursive_mutex> lk(g_mx); g_res[*out] = b; }
    k++;
    return hr;
}
static HRESULT(STDMETHODCALLTYPE* o_CreatePS)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11PixelShader**);
static HRESULT STDMETHODCALLTYPE h_CreatePS(ID3D11Device* d, const void* bc, SIZE_T n, ID3D11ClassLinkage* l, ID3D11PixelShader** out) {
    HRESULT hr = o_CreatePS(d, bc, n, l, out);
    static int k = 0;
    DumpBlob("ps", k, bc, n);
    Log("CreatePS #%d size=%u -> %p", k, (unsigned)n, out ? *out : 0);
    if (out && *out) { char b[32]; snprintf(b, sizeof b, "ps#%d", k); std::lock_guard<std::recursive_mutex> lk(g_mx); g_res[*out] = b; }
    k++;
    return hr;
}
static HRESULT(STDMETHODCALLTYPE* o_CreateCS)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11ComputeShader**);
static HRESULT STDMETHODCALLTYPE h_CreateCS(ID3D11Device* d, const void* bc, SIZE_T n, ID3D11ClassLinkage* l, ID3D11ComputeShader** out) {
    HRESULT hr = o_CreateCS(d, bc, n, l, out);
    static int k = 0;
    DumpBlob("cs", k, bc, n);
    Log("CreateCS #%d size=%u -> %p", k, (unsigned)n, out ? *out : 0);
    k++;
    return hr;
}
static HRESULT(STDMETHODCALLTYPE* o_CreateSampler)(ID3D11Device*, const D3D11_SAMPLER_DESC*, ID3D11SamplerState**);
static HRESULT STDMETHODCALLTYPE h_CreateSampler(ID3D11Device* d, const D3D11_SAMPLER_DESC* s, ID3D11SamplerState** out) {
    HRESULT hr = o_CreateSampler(d, s, out);
    Log("CreateSampler filter=0x%x addr=%d,%d -> %p", s->Filter, s->AddressU, s->AddressV, out ? *out : 0);
    return hr;
}

// ---------------- watch writes into the glyph atlases' CPU copies (page guard + vectored handler)
struct Watch { BYTE *lo, *hi, *plo; SIZE_T plen; };
static std::vector<Watch> g_watch;
static std::set<ULONG_PTR> g_watchSeen;
static thread_local int t_rearm = -1;
static void Arm(const Watch& w) { DWORD old; VirtualProtect(w.plo, w.plen, PAGE_READWRITE | PAGE_GUARD, &old); }
static std::string ChainFrom(void** sp, int depth) {
    std::string out;
    auto nt = (IMAGE_NT_HEADERS*)(g_exe + ((IMAGE_DOS_HEADER*)g_exe)->e_lfanew);
    BYTE* lo = g_exe + nt->OptionalHeader.BaseOfCode; BYTE* hi = lo + nt->OptionalHeader.SizeOfCode;
    int found = 0;
    for (int i = 0; i < 300 && found < depth; i++) { BYTE* v = (BYTE*)sp[i]; if (v >= lo && v < hi) { char b[24]; snprintf(b, sizeof b, "%llx ", (unsigned long long)(ULONG_PTR)v); out += b; found++; } }
    return out;
}
static LONG CALLBACK Veh(EXCEPTION_POINTERS* e) {
    DWORD code = e->ExceptionRecord->ExceptionCode;
    if (code == STATUS_GUARD_PAGE_VIOLATION) {
        BYTE* a = (BYTE*)e->ExceptionRecord->ExceptionInformation[1];
        for (size_t k = 0; k < g_watch.size(); k++) {
            const Watch& w = g_watch[k];
            if (a < w.plo || a >= w.plo + w.plen) continue;
            ULONG_PTR rip = e->ContextRecord->Eip;
            if (a >= w.lo && a < w.hi && g_watchSeen.size() < 80 && g_watchSeen.insert(rip).second)
                Log("ATLAS%d %s at +0x%llx by rip %llx  chain %s", (int)k, e->ExceptionRecord->ExceptionInformation[0] ? "write" : "read",
                    (unsigned long long)(a - w.lo), (unsigned long long)rip,
                    ChainFrom((void**)e->ContextRecord->Esp, 12).c_str());
            t_rearm = (int)k;
            e->ContextRecord->EFlags |= 0x100;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    if (code == STATUS_SINGLE_STEP && t_rearm >= 0) { Arm(g_watch[t_rearm]); t_rearm = -1; return EXCEPTION_CONTINUE_EXECUTION; }
    return EXCEPTION_CONTINUE_SEARCH;
}
static void WatchAtlas(const void* data, size_t n) {
    for (auto& w : g_watch) if (w.lo == data) return;
    if (g_watch.size() >= 8) return;
    if (g_watch.empty()) AddVectoredExceptionHandler(1, Veh);
    Watch w; w.lo = (BYTE*)data; w.hi = w.lo + n;
    w.plo = (BYTE*)((ULONG_PTR)w.lo & ~0xFFFull);
    w.plen = (((ULONG_PTR)w.hi + 0xFFF) & ~0xFFFull) - (ULONG_PTR)w.plo;
    g_watch.push_back(w);
    Log("watching atlas CPU buffer %p..%p", w.lo, w.hi);
    Arm(w);
}

// ---------------- context wrapper (logging)
#define DL(...) do { if (g_detail) Log(__VA_ARGS__); } while (0)
static void STDMETHODCALLTYPE W_OMSetRenderTargets(ID3D11DeviceContext4* T, UINT n, ID3D11RenderTargetView* const* rtv, ID3D11DepthStencilView* dsv) {
    DL("  OMSetRT n=%u rt0=%s dsv=%p", n, n && rtv && rtv[0] ? ResName(ViewRes(rtv[0])).c_str() : "-", dsv);
    g_real->lpVtbl->OMSetRenderTargets(g_real, n, rtv, dsv);
}
static void STDMETHODCALLTYPE W_RSSetViewports(ID3D11DeviceContext4* T, UINT n, const D3D11_VIEWPORT* v) {
    if (n) DL("  RSSetViewports %g,%g %gx%g", v[0].TopLeftX, v[0].TopLeftY, v[0].Width, v[0].Height);
    g_real->lpVtbl->RSSetViewports(g_real, n, v);
}
static void STDMETHODCALLTYPE W_RSSetScissorRects(ID3D11DeviceContext4* T, UINT n, const D3D11_RECT* r) {
    if (n) DL("  RSSetScissor %ld,%ld-%ld,%ld", r[0].left, r[0].top, r[0].right, r[0].bottom);
    g_real->lpVtbl->RSSetScissorRects(g_real, n, r);
}
static void STDMETHODCALLTYPE W_RSSetState(ID3D11DeviceContext4* T, ID3D11RasterizerState* s) {
    if (g_detail && s) { D3D11_RASTERIZER_DESC d; s->lpVtbl->GetDesc(s, &d); Log("  RSSetState scissor=%d cull=%d", d.ScissorEnable, d.CullMode); }
    g_real->lpVtbl->RSSetState(g_real, s);
}
static void STDMETHODCALLTYPE W_PSSetShaderResources(ID3D11DeviceContext4* T, UINT s, UINT n, ID3D11ShaderResourceView* const* v) {
    if (g_detail) for (UINT i = 0; i < n; i++) if (v && v[i]) Log("  PSSetSRV slot%u %s", s + i, ResName(ViewRes(v[i])).c_str());
    g_real->lpVtbl->PSSetShaderResources(g_real, s, n, v);
}
static void STDMETHODCALLTYPE W_PSSetSamplers(ID3D11DeviceContext4* T, UINT s, UINT n, ID3D11SamplerState* const* v) {
    if (g_detail) for (UINT i = 0; i < n; i++) if (v && v[i]) { D3D11_SAMPLER_DESC d; v[i]->lpVtbl->GetDesc(v[i], &d); Log("  PSSetSampler slot%u filter=0x%x", s + i, d.Filter); }
    g_real->lpVtbl->PSSetSamplers(g_real, s, n, v);
}
static void STDMETHODCALLTYPE W_PSSetShader(ID3D11DeviceContext4* T, ID3D11PixelShader* p, ID3D11ClassInstance* const* ci, UINT n) {
    DL("  PSSetShader %s", p ? ResName(p).c_str() : "-");
    g_real->lpVtbl->PSSetShader(g_real, p, ci, n);
}
static void STDMETHODCALLTYPE W_VSSetShader(ID3D11DeviceContext4* T, ID3D11VertexShader* p, ID3D11ClassInstance* const* ci, UINT n) {
    DL("  VSSetShader %s", p ? ResName(p).c_str() : "-");
    g_real->lpVtbl->VSSetShader(g_real, p, ci, n);
}
static void STDMETHODCALLTYPE W_VSSetConstantBuffers(ID3D11DeviceContext4* T, UINT s, UINT n, ID3D11Buffer* const* b) {
    if (g_detail) for (UINT i = 0; i < n; i++) if (b && b[i]) Log("  VSSetCB slot%u %s", s + i, ResName(b[i]).c_str());
    g_real->lpVtbl->VSSetConstantBuffers(g_real, s, n, b);
}
static void STDMETHODCALLTYPE W_OMSetBlendState(ID3D11DeviceContext4* T, ID3D11BlendState* b, const FLOAT f[4], UINT m) {
    if (g_detail && b) { D3D11_BLEND_DESC d; b->lpVtbl->GetDesc(b, &d); auto& r = d.RenderTarget[0];
        Log("  Blend en=%d src=%d dst=%d op=%d srcA=%d dstA=%d", r.BlendEnable, r.SrcBlend, r.DestBlend, r.BlendOp, r.SrcBlendAlpha, r.DestBlendAlpha); }
    g_real->lpVtbl->OMSetBlendState(g_real, b, f, m);
}
static void STDMETHODCALLTYPE W_IASetVertexBuffers(ID3D11DeviceContext4* T, UINT s, UINT n, ID3D11Buffer* const* b, const UINT* st, const UINT* o) {
    if (g_detail) for (UINT i = 0; i < n; i++) if (b && b[i]) Log("  IASetVB slot%u stride %u %s", s + i, st[i], ResName(b[i]).c_str());
    g_real->lpVtbl->IASetVertexBuffers(g_real, s, n, b, st, o);
}
static void STDMETHODCALLTYPE W_PSSetConstantBuffers(ID3D11DeviceContext4* T, UINT s, UINT n, ID3D11Buffer* const* b) {
    if (g_detail) for (UINT i = 0; i < n; i++) if (b && b[i]) Log("  PSSetCB slot%u %s", s + i, ResName(b[i]).c_str());
    g_real->lpVtbl->PSSetConstantBuffers(g_real, s, n, b);
}
static void STDMETHODCALLTYPE W_Draw(ID3D11DeviceContext4* T, UINT n, UINT s) { g_draws++; DL("  Draw %u from %u", n, s); g_real->lpVtbl->Draw(g_real, n, s); }
static void STDMETHODCALLTYPE W_DrawIndexed(ID3D11DeviceContext4* T, UINT n, UINT s, INT b) { g_draws++; DL("  DrawIndexed %u from %u base %d", n, s, b); g_real->lpVtbl->DrawIndexed(g_real, n, s, b); }
static void STDMETHODCALLTYPE W_DrawIndexedInstanced(ID3D11DeviceContext4* T, UINT n, UINT i, UINT s, INT b, UINT si) { g_draws++; DL("  DrawIndexedInstanced %u x%u", n, i); g_real->lpVtbl->DrawIndexedInstanced(g_real, n, i, s, b, si); }
static void STDMETHODCALLTYPE W_DrawInstanced(ID3D11DeviceContext4* T, UINT n, UINT i, UINT s, UINT si) { g_draws++; DL("  DrawInstanced %u x%u", n, i); g_real->lpVtbl->DrawInstanced(g_real, n, i, s, si); }
static void STDMETHODCALLTYPE W_Dispatch(ID3D11DeviceContext4* T, UINT x, UINT y, UINT z) { DL("  Dispatch %u %u %u", x, y, z); LogChainOnce("dispatch", 8); g_real->lpVtbl->Dispatch(g_real, x, y, z); }
static void STDMETHODCALLTYPE W_CSSetUAVs(ID3D11DeviceContext4* T, UINT s, UINT n, ID3D11UnorderedAccessView* const* u, const UINT* c) {
    if (g_detail) for (UINT i = 0; i < n; i++) if (u && u[i]) Log("  CSSetUAV slot%u %s", s + i, ResName(ViewRes(u[i])).c_str());
    g_real->lpVtbl->CSSetUnorderedAccessViews(g_real, s, n, u, c);
}
static void STDMETHODCALLTYPE W_CSSetSRVs(ID3D11DeviceContext4* T, UINT s, UINT n, ID3D11ShaderResourceView* const* v) {
    if (g_detail) for (UINT i = 0; i < n; i++) if (v && v[i]) Log("  CSSetSRV slot%u %s", s + i, ResName(ViewRes(v[i])).c_str());
    g_real->lpVtbl->CSSetShaderResources(g_real, s, n, v);
}
static void STDMETHODCALLTYPE W_UpdateSubresource(ID3D11DeviceContext4* T, ID3D11Resource* r, UINT sub, const D3D11_BOX* box, const void* data, UINT rp, UINT dp) {
    D3D11_RESOURCE_DIMENSION dim; r->lpVtbl->GetType(r, &dim);
    if (dim == D3D11_RESOURCE_DIMENSION_BUFFER && g_detail && data) {
        std::string c; const float* fp = (const float*)data;
        for (int i = 0; i < 24; i++) { char t[24]; snprintf(t, sizeof t, "%g ", fp[i]); c += t; }
        Log("  UpdateSubresource buf %s box %d: %s", ResName(r).c_str(), box != nullptr, c.c_str());
    }
    if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
        g_uploads++;
        { D3D11_TEXTURE2D_DESC td; ((ID3D11Texture2D*)r)->lpVtbl->GetDesc((ID3D11Texture2D*)r, &td);
          if (td.Width == 512 && td.Height == 512 && !box && data) {
              char p[MAX_PATH]; snprintf(p, sizeof p, "%sprobe_atlas_%p.raw", g_dir, r);
              if (FILE* fp = fopen(p, "wb")) { for (int y = 0; y < 512; y++) fwrite((const BYTE*)data + (size_t)y * rp, 1, 2048, fp); fclose(fp); } } }
        std::string w = std::string("updatesub ") + (box ? "box" : "full");
        LogChainOnce(w.c_str(), 8);
        static int n = 0;
        if (g_detail || n++ < 300) {
            if (box) Log("  UpdateSubresource %s box %u,%u-%u,%u pitch %u", ResName(r).c_str(), box->left, box->top, box->right, box->bottom, rp);
            else Log("  UpdateSubresource %s full pitch %u", ResName(r).c_str(), rp);
        }
    }
    g_real->lpVtbl->UpdateSubresource(g_real, r, sub, box, data, rp, dp);
}
static HRESULT STDMETHODCALLTYPE W_Map(ID3D11DeviceContext4* T, ID3D11Resource* r, UINT sub, D3D11_MAP t, UINT f, D3D11_MAPPED_SUBRESOURCE* m) {
    D3D11_RESOURCE_DIMENSION dim; r->lpVtbl->GetType(r, &dim);
    if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
        g_maps++;
        std::string w = std::string("map tex type ") + std::to_string(t); LogChainOnce(w.c_str(), 8);
        static int n = 0;
        if (g_detail || n++ < 300) Log("  Map %s type %d", ResName(r).c_str(), t);
    } else DL("  Map buf %s type %d", ResName(r).c_str(), t);
    return g_real->lpVtbl->Map(g_real, r, sub, t, f, m);
}
static void STDMETHODCALLTYPE W_CopySubresourceRegion(ID3D11DeviceContext4* T, ID3D11Resource* d, UINT ds, UINT x, UINT y, UINT z, ID3D11Resource* s, UINT ss, const D3D11_BOX* b) {
    static int n = 0;
    if (g_detail || n++ < 100) Log("  CopySubresourceRegion %s <- %s at %u,%u box %d", ResName(d).c_str(), ResName(s).c_str(), x, y, b != nullptr);
    LogChainOnce("copysub", 8);
    g_real->lpVtbl->CopySubresourceRegion(g_real, d, ds, x, y, z, s, ss, b);
}
static void STDMETHODCALLTYPE W_CopyResource(ID3D11DeviceContext4* T, ID3D11Resource* d, ID3D11Resource* s) {
    static int n = 0;
    if (g_detail || n++ < 100) Log("  CopyResource %s <- %s", ResName(d).c_str(), ResName(s).c_str());
    LogChainOnce("copyres", 8);
    g_real->lpVtbl->CopyResource(g_real, d, s);
}
static void STDMETHODCALLTYPE W_ClearRTV(ID3D11DeviceContext4* T, ID3D11RenderTargetView* v, const FLOAT c[4]) {
    DL("  ClearRTV %s (%g %g %g %g)", ResName(ViewRes(v)).c_str(), c[0], c[1], c[2], c[3]);
    g_real->lpVtbl->ClearRenderTargetView(g_real, v, c);
}
static HRESULT STDMETHODCALLTYPE W_QueryInterface(ID3D11DeviceContext4* This, REFIID riid, void** out) {
    if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, IID_ID3D11DeviceChild) || IsEqualGUID(riid, IID_ID3D11DeviceContext) ||
        IsEqualGUID(riid, IID_ID3D11DeviceContext1) || IsEqualGUID(riid, IID_ID3D11DeviceContext2) ||
        IsEqualGUID(riid, IID_ID3D11DeviceContext3) || IsEqualGUID(riid, IID_ID3D11DeviceContext4)) {
        g_real->lpVtbl->AddRef(g_real); *out = This; return S_OK;
    }
    Log("ctx QI for other IID");
    return g_real->lpVtbl->QueryInterface(g_real, riid, out);
}
static void SetupWrapper(ID3D11DeviceContext* ctx) {
    ID3D11DeviceContext4* c4 = nullptr;
    if (FAILED(ctx->lpVtbl->QueryInterface(ctx, IID_ID3D11DeviceContext4, (void**)&c4)) || !c4) { Log("no ctx4"); return; }
    c4->lpVtbl->Release(c4);
    g_real = c4;
    FillCtxVtbl(&g_wrapVtbl);
    g_wrapVtbl.QueryInterface = W_QueryInterface;
    g_wrapVtbl.OMSetRenderTargets = W_OMSetRenderTargets;
    g_wrapVtbl.RSSetViewports = W_RSSetViewports;
    g_wrapVtbl.RSSetScissorRects = W_RSSetScissorRects;
    g_wrapVtbl.RSSetState = W_RSSetState;
    g_wrapVtbl.PSSetShaderResources = W_PSSetShaderResources;
    g_wrapVtbl.PSSetSamplers = W_PSSetSamplers;
    g_wrapVtbl.PSSetShader = W_PSSetShader;
    g_wrapVtbl.VSSetShader = W_VSSetShader;
    g_wrapVtbl.VSSetConstantBuffers = W_VSSetConstantBuffers;
    g_wrapVtbl.OMSetBlendState = W_OMSetBlendState;
    g_wrapVtbl.Draw = W_Draw;
    g_wrapVtbl.IASetVertexBuffers = W_IASetVertexBuffers;
    g_wrapVtbl.PSSetConstantBuffers = W_PSSetConstantBuffers;
    g_wrapVtbl.DrawIndexed = W_DrawIndexed;
    g_wrapVtbl.DrawIndexedInstanced = W_DrawIndexedInstanced;
    g_wrapVtbl.DrawInstanced = W_DrawInstanced;
    g_wrapVtbl.Dispatch = W_Dispatch;
    g_wrapVtbl.CSSetUnorderedAccessViews = W_CSSetUAVs;
    g_wrapVtbl.CSSetShaderResources = W_CSSetSRVs;
    g_wrapVtbl.UpdateSubresource = W_UpdateSubresource;
    g_wrapVtbl.Map = W_Map;
    g_wrapVtbl.CopySubresourceRegion = W_CopySubresourceRegion;
    g_wrapVtbl.CopyResource = W_CopyResource;
    g_wrapVtbl.ClearRenderTargetView = W_ClearRTV;
    g_wrap = new CtxWrap{&g_wrapVtbl, c4, 1};
}
static ID3D11DeviceContext* WrapCtx(ID3D11DeviceContext* real) {
    if (!g_wrap || !real) return real;
    void* r4 = nullptr;
    if (SUCCEEDED(real->lpVtbl->QueryInterface(real, IID_ID3D11DeviceContext4, &r4))) {
        ((IUnknown*)r4)->lpVtbl->Release((IUnknown*)r4);
        if (r4 == (void*)g_real) return (ID3D11DeviceContext*)g_wrap;
    }
    return real;
}
static void(STDMETHODCALLTYPE* o_GetImmediateContext)(ID3D11Device*, ID3D11DeviceContext**);
static void STDMETHODCALLTYPE h_GetImmediateContext(ID3D11Device* d, ID3D11DeviceContext** out) {
    o_GetImmediateContext(d, out);
    if (out && *out) *out = WrapCtx(*out);
}

// ---------------- swap chain
static HRESULT(STDMETHODCALLTYPE* o_Present)(IDXGISwapChain*, UINT, UINT);
static DWORD g_statT = 0;
static HRESULT STDMETHODCALLTYPE h_Present(IDXGISwapChain* sc, UINT sync, UINT flags) {
    DL("Present sync=%u flags=%u (frame %d)", sync, flags, g_frame);
    HRESULT hr = o_Present(sc, sync, flags);
    g_frame++;
    if (g_detailFrames > 0 && --g_detailFrames == 0) { g_detail = false; Log("=== detail end"); }
    if (GetTickCount() - g_statT > 5000) {
        Log("frame %d: draws/frame ~%d, tex uploads %d, tex maps %d (last 5 s)", g_frame, g_draws, g_uploads, g_maps);
        g_statT = GetTickCount(); g_draws = 0; g_uploads = 0; g_maps = 0;
    } else g_draws = 0;
    bool key = (GetAsyncKeyState(VK_F7) & 1) != 0;
    if (g_frame == 300 || key) { g_detail = true; g_detailFrames = 2; Log("=== detail begin frame %d", g_frame); }
    return hr;
}
static HRESULT(STDMETHODCALLTYPE* o_ResizeBuffers)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
static HRESULT STDMETHODCALLTYPE h_ResizeBuffers(IDXGISwapChain* sc, UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT fl) {
    HRESULT hr = o_ResizeBuffers(sc, n, w, h, f, fl);
    Log("ResizeBuffers n=%u %ux%u fmt=%d flags=%u -> 0x%lx  [%s]", n, w, h, f, fl, hr, Chain(6).c_str());
    return hr;
}
static HRESULT(STDMETHODCALLTYPE* o_SetFullscreen)(IDXGISwapChain*, BOOL, IDXGIOutput*);
static HRESULT STDMETHODCALLTYPE h_SetFullscreen(IDXGISwapChain* sc, BOOL fs, IDXGIOutput* o) {
    Log("SetFullscreenState %d", fs);
    return o_SetFullscreen(sc, fs, o);
}
static HRESULT(STDMETHODCALLTYPE* o_ResizeTarget)(IDXGISwapChain*, const DXGI_MODE_DESC*);
static HRESULT STDMETHODCALLTYPE h_ResizeTarget(IDXGISwapChain* sc, const DXGI_MODE_DESC* m) {
    Log("ResizeTarget %ux%u", m ? m->Width : 0, m ? m->Height : 0);
    return o_ResizeTarget(sc, m);
}
static void HookSwapChain(IDXGISwapChain* sc) {
    PatchSlot(sc, VT_OFF(IDXGISwapChainVtbl, Present), (void*)h_Present, &o_Present);
    PatchSlot(sc, VT_OFF(IDXGISwapChainVtbl, ResizeBuffers), (void*)h_ResizeBuffers, &o_ResizeBuffers);
    PatchSlot(sc, VT_OFF(IDXGISwapChainVtbl, SetFullscreenState), (void*)h_SetFullscreen, &o_SetFullscreen);
    PatchSlot(sc, VT_OFF(IDXGISwapChainVtbl, ResizeTarget), (void*)h_ResizeTarget, &o_ResizeTarget);
    ID3D11Texture2D* bb = nullptr;
    if (SUCCEEDED(sc->lpVtbl->GetBuffer(sc, 0, IID_ID3D11Texture2D, (void**)&bb)) && bb) {
        D3D11_TEXTURE2D_DESC d; bb->lpVtbl->GetDesc(bb, &d);
        { std::lock_guard<std::recursive_mutex> lk(g_mx); g_res[bb] = "BACKBUFFER " + DescTex(&d); }
        Log("backbuffer %p %s", bb, DescTex(&d).c_str());
        bb->lpVtbl->Release(bb);
    }
}
static HRESULT(STDMETHODCALLTYPE* o_FactCreateSC)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
static HRESULT STDMETHODCALLTYPE h_FactCreateSC(IDXGIFactory* f, IUnknown* dev, DXGI_SWAP_CHAIN_DESC* d, IDXGISwapChain** out) {
    Log("Factory::CreateSwapChain %ux%u fmt=%d refresh=%u/%u buffers=%u windowed=%d effect=%d flags=0x%x hwnd=%p usage=0x%x ms=%u scaling=%d",
        d->BufferDesc.Width, d->BufferDesc.Height, d->BufferDesc.Format, d->BufferDesc.RefreshRate.Numerator, d->BufferDesc.RefreshRate.Denominator,
        d->BufferCount, d->Windowed, d->SwapEffect, d->Flags, d->OutputWindow, d->BufferUsage, d->SampleDesc.Count, d->BufferDesc.Scaling);
    HRESULT hr = o_FactCreateSC(f, dev, d, out);
    if (SUCCEEDED(hr) && out && *out) HookSwapChain(*out);
    return hr;
}

static void HookDevice(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    g_dev = dev;
    PatchSlot(dev, VT_OFF(ID3D11DeviceVtbl, CreateTexture2D), (void*)h_CreateTexture2D, &o_CreateTexture2D);
    PatchSlot(dev, VT_OFF(ID3D11DeviceVtbl, CreateRenderTargetView), (void*)h_CreateRTV, &o_CreateRTV);
    PatchSlot(dev, VT_OFF(ID3D11DeviceVtbl, CreateUnorderedAccessView), (void*)h_CreateUAV, &o_CreateUAV);
    PatchSlot(dev, VT_OFF(ID3D11DeviceVtbl, CreateBuffer), (void*)h_CreateBuffer, &o_CreateBuffer);
    PatchSlot(dev, VT_OFF(ID3D11DeviceVtbl, CreateVertexShader), (void*)h_CreateVS, &o_CreateVS);
    PatchSlot(dev, VT_OFF(ID3D11DeviceVtbl, CreatePixelShader), (void*)h_CreatePS, &o_CreatePS);
    PatchSlot(dev, VT_OFF(ID3D11DeviceVtbl, CreateComputeShader), (void*)h_CreateCS, &o_CreateCS);
    PatchSlot(dev, VT_OFF(ID3D11DeviceVtbl, CreateSamplerState), (void*)h_CreateSampler, &o_CreateSampler);
    PatchSlot(dev, VT_OFF(ID3D11DeviceVtbl, GetImmediateContext), (void*)h_GetImmediateContext, &o_GetImmediateContext);
    if (ctx) SetupWrapper(ctx);
    IDXGIDevice* dx = nullptr;
    if (SUCCEEDED(dev->lpVtbl->QueryInterface(dev, IID_IDXGIDevice, (void**)&dx))) {
        IDXGIAdapter* ad = nullptr;
        if (SUCCEEDED(dx->lpVtbl->GetAdapter(dx, &ad))) {
            IDXGIFactory* f = nullptr;
            if (SUCCEEDED(ad->lpVtbl->GetParent(ad, IID_IDXGIFactory, (void**)&f))) {
                PatchSlot(f, VT_OFF(IDXGIFactoryVtbl, CreateSwapChain), (void*)h_FactCreateSC, &o_FactCreateSC);
                f->lpVtbl->Release(f);
            }
            ad->lpVtbl->Release(ad);
        }
        dx->lpVtbl->Release(dx);
    }
}
extern "C" HRESULT WINAPI D3D11CreateDevice(IDXGIAdapter* a, D3D_DRIVER_TYPE t, HMODULE sw, UINT flags, const D3D_FEATURE_LEVEL* fl, UINT nfl,
                                            UINT sdk, ID3D11Device** dev, D3D_FEATURE_LEVEL* outFl, ID3D11DeviceContext** ctx) {
    auto real = (PFN_CreateDevice)GetProcAddress(RealD3D11(), "D3D11CreateDevice");
    HMODULE caller = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)__builtin_return_address(0), &caller);
    bool game = caller == GetModuleHandleA(nullptr);
    ID3D11DeviceContext* localCtx = nullptr;
    ID3D11DeviceContext** pc = ctx ? ctx : (game ? &localCtx : nullptr);
    HRESULT hr = real(a, t, sw, flags, fl, nfl, sdk, dev, outFl, pc);
    Log("D3D11CreateDevice game=%d type=%d flags=0x%x nfl=%u -> hr=0x%lx fl=0x%x", game, t, flags, nfl, hr, outFl ? *outFl : 0);
    if (game && SUCCEEDED(hr) && dev && *dev && !g_dev) {
        HookDevice(*dev, pc ? *pc : nullptr);
        if (ctx && *ctx) *ctx = WrapCtx(*ctx);
    }
    if (localCtx) localCtx->lpVtbl->Release(localCtx);
    return hr;
}
extern "C" HRESULT WINAPI D3D11CreateDeviceAndSwapChain(IDXGIAdapter* a, D3D_DRIVER_TYPE t, HMODULE sw, UINT flags, const D3D_FEATURE_LEVEL* fl,
                                                        UINT nfl, UINT sdk, const DXGI_SWAP_CHAIN_DESC* sd, IDXGISwapChain** sc,
                                                        ID3D11Device** dev, D3D_FEATURE_LEVEL* outFl, ID3D11DeviceContext** ctx) {
    auto real = (PFN_CreateDeviceAndSwapChain)GetProcAddress(RealD3D11(), "D3D11CreateDeviceAndSwapChain");
    Log("D3D11CreateDeviceAndSwapChain");
    return real(a, t, sw, flags, fl, nfl, sdk, sd, sc, dev, outFl, ctx);
}

// ---------------- window / GDI hooks on the exe
static decltype(&CreateWindowExA) o_CreateWindowExA;
static HWND WINAPI h_CreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR name, DWORD style, int x, int y, int w, int h, HWND p, HMENU m, HINSTANCE i, LPVOID lp) {
    HWND r = o_CreateWindowExA(ex, cls, name, style, x, y, w, h, p, m, i, lp);
    Log("CreateWindowExA ex=0x%lx cls=%s style=0x%lx %d,%d %dx%d parent=%p -> %p", ex, HIWORD((ULONG_PTR)cls) ? cls : "#atom", style, x, y, w, h, p, r);
    return r;
}
static decltype(&CreateWindowExW) o_CreateWindowExW;
static HWND WINAPI h_CreateWindowExW(DWORD ex, LPCWSTR cls, LPCWSTR name, DWORD style, int x, int y, int w, int h, HWND p, HMENU m, HINSTANCE i, LPVOID lp) {
    HWND r = o_CreateWindowExW(ex, cls, name, style, x, y, w, h, p, m, i, lp);
    char c[64] = "#atom"; if (HIWORD((ULONG_PTR)cls)) WideCharToMultiByte(CP_UTF8, 0, cls, -1, c, 63, 0, 0);
    Log("CreateWindowExW ex=0x%lx cls=%s style=0x%lx %d,%d %dx%d parent=%p -> %p", ex, c, style, x, y, w, h, p, r);
    return r;
}
static decltype(&SetWindowPos) o_SetWindowPos;
static BOOL WINAPI h_SetWindowPos(HWND hw, HWND after, int x, int y, int w, int h, UINT f) {
    Log("SetWindowPos %p %d,%d %dx%d flags=0x%x", hw, x, y, w, h, f);
    return o_SetWindowPos(hw, after, x, y, w, h, f);
}
static decltype(&MoveWindow) o_MoveWindow;
static BOOL WINAPI h_MoveWindow(HWND hw, int x, int y, int w, int h, BOOL rp) {
    Log("MoveWindow %p %d,%d %dx%d", hw, x, y, w, h);
    return o_MoveWindow(hw, x, y, w, h, rp);
}
static decltype(&SetWindowLongA) o_SetWindowLongA;
static LONG WINAPI h_SetWindowLongA(HWND hw, int idx, LONG v) {
    Log("SetWindowLongA %p idx=%d v=0x%lx", hw, idx, v);
    return o_SetWindowLongA(hw, idx, v);
}
static decltype(&SetWindowLongPtrA) o_SetWindowLongPtrA;
static LONG_PTR WINAPI h_SetWindowLongPtrA(HWND hw, int idx, LONG_PTR v) {
    Log("SetWindowLongPtrA %p idx=%d v=0x%llx", hw, idx, (unsigned long long)v);
    return o_SetWindowLongPtrA(hw, idx, v);
}
static decltype(&AdjustWindowRect) o_AdjustWindowRect;
static BOOL WINAPI h_AdjustWindowRect(LPRECT r, DWORD s, BOOL m) {
    Log("AdjustWindowRect %ld,%ld-%ld,%ld style=0x%lx", r->left, r->top, r->right, r->bottom, s);
    return o_AdjustWindowRect(r, s, m);
}
static decltype(&ShowWindow) o_ShowWindow;
static BOOL WINAPI h_ShowWindow(HWND hw, int c) { Log("ShowWindow %p %d", hw, c); return o_ShowWindow(hw, c); }
static decltype(&GetClientRect) o_GetClientRect;
static BOOL WINAPI h_GetClientRect(HWND hw, LPRECT r) {
    BOOL b = o_GetClientRect(hw, r);
    static int n = 0;
    if (n++ < 30) Log("GetClientRect %p -> %ldx%ld  [%s]", hw, r->right, r->bottom, Chain(4).c_str());
    return b;
}
static decltype(&GetWindowRect) o_GetWindowRect;
static BOOL WINAPI h_GetWindowRect(HWND hw, LPRECT r) {
    BOOL b = o_GetWindowRect(hw, r);
    static int n = 0;
    if (n++ < 30) Log("GetWindowRect %p -> %ld,%ld-%ld,%ld", hw, r->left, r->top, r->right, r->bottom);
    return b;
}
static decltype(&GetCursorPos) o_GetCursorPos;
static BOOL WINAPI h_GetCursorPos(LPPOINT p) {
    BOOL b = o_GetCursorPos(p);
    static int n = 0;
    if (n++ < 5) Log("GetCursorPos -> %ld,%ld [%s]", p->x, p->y, Chain(4).c_str());
    return b;
}
static decltype(&GetSystemMetrics) o_GetSystemMetrics;
static int WINAPI h_GetSystemMetrics(int i) { int r = o_GetSystemMetrics(i); Log("GetSystemMetrics %d -> %d", i, r); return r; }
static decltype(&GetMonitorInfoA) o_GetMonitorInfoA;
static BOOL WINAPI h_GetMonitorInfoA(HMONITOR m, LPMONITORINFO mi) {
    BOOL b = o_GetMonitorInfoA(m, mi);
    Log("GetMonitorInfoA -> %ld,%ld-%ld,%ld", mi->rcMonitor.left, mi->rcMonitor.top, mi->rcMonitor.right, mi->rcMonitor.bottom);
    return b;
}
static decltype(&CreateFontW) o_CreateFontW;
static HFONT WINAPI h_CreateFontW(int h, int w, int esc, int ori, int wt, DWORD it, DWORD ul, DWORD so, DWORD cs, DWORD op, DWORD cp, DWORD q, DWORD pf, LPCWSTR face) {
    HFONT f = o_CreateFontW(h, w, esc, ori, wt, it, ul, so, cs, op, cp, q, pf, face);
    char fn[64] = {}; if (face) WideCharToMultiByte(CP_UTF8, 0, face, -1, fn, 63, 0, 0);
    Log("CreateFontW h=%d w=%d weight=%d q=%lu face='%s' -> %p [%s]", h, w, wt, q, fn, f, Chain(4).c_str());
    return f;
}
static decltype(&CreateFontA) o_CreateFontA;
static HFONT WINAPI h_CreateFontA(int h, int w, int esc, int ori, int wt, DWORD it, DWORD ul, DWORD so, DWORD cs, DWORD op, DWORD cp, DWORD q, DWORD pf, LPCSTR face) {
    HFONT f = o_CreateFontA(h, w, esc, ori, wt, it, ul, so, cs, op, cp, q, pf, face);
    Log("CreateFontA h=%d w=%d weight=%d q=%lu face='%s' -> %p [%s]", h, w, wt, q, face ? face : "", f, Chain(4).c_str());
    return f;
}
static decltype(&GetGlyphOutlineW) o_GetGlyphOutlineW;
static DWORD WINAPI h_GetGlyphOutlineW(HDC dc, UINT ch, UINT fmt, LPGLYPHMETRICS gm, DWORD cb, LPVOID buf, const MAT2* m) {
    DWORD r = o_GetGlyphOutlineW(dc, ch, fmt, gm, cb, buf, m);
    static int n = 0;
    if (cb) LogChainOnce("ggoW", 8);
    if (n++ < 100) Log("GetGlyphOutlineW ch=U+%04X fmt=%u cb=%lu -> %lu", ch, fmt, cb, r);
    return r;
}
static decltype(&GetGlyphOutlineA) o_GetGlyphOutlineA;
static DWORD WINAPI h_GetGlyphOutlineA(HDC dc, UINT ch, UINT fmt, LPGLYPHMETRICS gm, DWORD cb, LPVOID buf, const MAT2* m) {
    DWORD r = o_GetGlyphOutlineA(dc, ch, fmt, gm, cb, buf, m);
    static int n = 0;
    if (cb) LogChainOnce("ggoA", 8);
    if (n++ < 100) Log("GetGlyphOutlineA ch=0x%04X fmt=%u cb=%lu -> %lu", ch, fmt, cb, r);
    return r;
}

// ---------------- Rance X text: 0x641870 stdcall(params*, std::string*) -> text image (cache lookup)
//                                0x640520 thiscall(renderer, params*, std::string*) -> render one character
struct MsvcString { char buf[16]; size_t size; size_t cap; };
static const char* StrOf(void* p) { MsvcString* s = (MsvcString*)p; return s->cap >= 16 ? *(char**)s->buf : s->buf; }
typedef void*(__stdcall* PFN_TextCache)(BYTE*, void*);
typedef void*(__attribute__((thiscall)) * PFN_RenderCh)(void*, BYTE*, void*);
static PFN_TextCache o_TextCache; static PFN_RenderCh o_RenderCh;
static std::string Hex(const BYTE* p, int n) { std::string o; char b[4]; for (int i = 0; i < n; i++) { snprintf(b, 4, "%02x", p[i]); o += b; if ((i & 3) == 3) o += ' '; } return o; }
static void LogImg(const char* tag, void* img) {
    if (!img) { Log("  %s -> null", tag); return; }
    void** vt = *(void***)img;
    Log("  %s -> %p vt=%p [%s]", tag, img, vt, Hex((BYTE*)img, 0x40).c_str());
}
static void* __stdcall h_TextCache(BYTE* params, void* str) {
    void* r = o_TextCache(params, str);
    if (r) {
        BYTE* im = (BYTE*)r; RecentGlyph g; g.w = *(int*)(im + 8); g.h = *(int*)(im + 0xc); g.img = r; g.ch = StrOf(str);
        int pitch = *(int*)(im + 0x18); BYTE* px = *(BYTE**)(im + 0x2c);
        if (g.w > 0 && g.h > 0 && g.w < 512 && g.h < 512 && px) {
            g.px.resize(g.w * g.h);
            for (int y = 0; y < g.h; y++) memcpy(&g.px[y * g.w], px + y * pitch, g.w * 4);
            std::lock_guard<std::mutex> l(g_recentMx); if (g_recent.size() < 2000) g_recent.push_back(std::move(g));
        }
    }
    static int n = 0;
    if (n++ < 40) {
        Log("TEXTCACHE ra=%p str='%s' len=%u params=[%s] chain %s", __builtin_return_address(0), StrOf(str), ((MsvcString*)str)->size, Hex(params, 0x34).c_str(), Chain(6).c_str());
        LogImg("img", r);
    }
    return r;
}
static void* __attribute__((thiscall)) h_RenderCh(void* self, BYTE* params, void* str) {
    void* r = o_RenderCh(self, params, str);
    static int n = 0;
    if (n++ < 40) { Log("RENDERCH self=%p str='%s' ovs=%d ra=%p", self, StrOf(str), *(int*)((BYTE*)self + 0x48), __builtin_return_address(0)); LogImg("img", r); }
    return r;
}

static void HookExe() {
    HMODULE m = GetModuleHandleA(nullptr);
#define H(dll, fn) o_##fn = (decltype(o_##fn))PatchIat(m, dll, #fn, (void*)h_##fn); Log("hook %s %s", #fn, o_##fn ? "ok" : "MISSING");
    H("USER32.dll", CreateWindowExA)
    H("USER32.dll", CreateWindowExW)
    H("USER32.dll", SetWindowPos)
    H("USER32.dll", MoveWindow)
    H("USER32.dll", SetWindowLongA)
    H("USER32.dll", SetWindowLongPtrA)
    H("USER32.dll", AdjustWindowRect)
    H("USER32.dll", ShowWindow)
    H("USER32.dll", GetClientRect)
    H("USER32.dll", GetWindowRect)
    H("USER32.dll", GetCursorPos)
    H("USER32.dll", GetSystemMetrics)
    H("USER32.dll", GetMonitorInfoA)
    H("GDI32.dll", CreateFontW)
    H("GDI32.dll", CreateFontA)
    H("GDI32.dll", GetGlyphOutlineW)
    H("GDI32.dll", GetGlyphOutlineA)
#undef H
    static const BYTE kTC[] = {0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0xAE, 0x63, 0x74, 0x00};
    static const BYTE kRC[] = {0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0xA4, 0x62, 0x74, 0x00};
    o_TextCache = (PFN_TextCache)InlineHook32(0x641870, 10, kTC, (void*)h_TextCache);
    o_RenderCh = (PFN_RenderCh)InlineHook32(0x640520, 10, kRC, (void*)h_RenderCh);
    Log("text hooks %p %p", o_TextCache, o_RenderCh);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        InitDir(inst);
        g_exe = (BYTE*)GetModuleHandleA(nullptr);
        LogOpen("RanceXProbe.log");
        char exe[MAX_PATH]; GetModuleFileNameA(nullptr, exe, MAX_PATH);
        Log("probe loaded into %s (exe base %p)", exe, g_exe);
        ResolveForwards();
        HookExe();
    }
    return TRUE;
}
