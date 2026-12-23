// Logging-only d3d11.dll proxy: learns how Mware (Nitroplus Diesel engine) creates its window,
// swap chain, render targets, and text glyphs. Writes MuramasaProbe.log next to the game.
#include "common.h"
#include <map>
#include <set>
#include <string>
#include <vector>

static int g_frame = 0;
static std::vector<ID3D11Texture2D*> g_pages;
static ID3D11Device* g_dev = nullptr;
static ID3D11DeviceContext* g_ctx = nullptr;
static std::set<std::string> g_seenChains;
static std::string Chain(int depth) {
    std::string out;
    void** fp = (void**)__builtin_frame_address(0);
    for (int i = 0; i < depth && fp; i++) {
        void* ret = fp[1];
        char b[16]; snprintf(b, sizeof b, "%p ", ret); out += b;
        void** next = (void**)fp[0];
        if (next <= fp || (char*)next - (char*)fp > 0x100000) break;
        fp = next;
    }
    return out;
}
static void LogChainOnce(const char* what, int depth) {
    std::string c = std::string(what) + ": " + Chain(depth);
    if (g_seenChains.insert(c).second) Log("CHAIN %s", c.c_str());
}
static bool g_detail = false;     // log every call this frame
static int g_detailFrames = 0;
static std::map<void*, std::string> g_res;   // resource -> description

static std::string DescTex(const D3D11_TEXTURE2D_DESC* d) {
    char b[200];
    snprintf(b, sizeof b, "tex %ux%u fmt=%d mips=%u arr=%u ms=%u usage=%d bind=0x%x cpu=0x%x misc=0x%x", d->Width,
             d->Height, d->Format, d->MipLevels, d->ArraySize, d->SampleDesc.Count, d->Usage, d->BindFlags,
             d->CPUAccessFlags, d->MiscFlags);
    return b;
}
static const char* ResName(void* r) {
    auto it = g_res.find(r);
    return it == g_res.end() ? "?" : it->second.c_str();
}
static void* ViewRes(void* view) {   // any ID3D11View
    if (!view) return nullptr;
    ID3D11Resource* r = nullptr;
    ID3D11View_GetResource((ID3D11View*)view, &r);
    if (r) ID3D11Resource_Release(r);
    return r;
}

// ---------------- device hooks
static HRESULT(STDMETHODCALLTYPE* o_CreateTexture2D)(ID3D11Device*, const D3D11_TEXTURE2D_DESC*,
                                                     const D3D11_SUBRESOURCE_DATA*, ID3D11Texture2D**);
static HRESULT STDMETHODCALLTYPE h_CreateTexture2D(ID3D11Device* d, const D3D11_TEXTURE2D_DESC* desc,
                                                   const D3D11_SUBRESOURCE_DATA* init, ID3D11Texture2D** out) {
    HRESULT hr = o_CreateTexture2D(d, desc, init, out);
    static int n = 0;
    static int dumped = 0;
    if (SUCCEEDED(hr) && out && *out && desc->Width == 1024 && desc->Height <= 80 && !(desc->BindFlags & D3D11_BIND_RENDER_TARGET)) {
        ID3D11Texture2D_AddRef(*out); g_pages.push_back(*out);
    }
    if (init && desc->Height <= 64 && desc->Width >= 100 && desc->Format == 28) {
        LogChainOnce("texttex", 10);
        if (dumped < 40) {
            char p[MAX_PATH]; snprintf(p, sizeof p, "%sprobe_tex/t%03d_%ux%u_p%u.raw", g_dir, dumped, desc->Width, desc->Height, init->SysMemPitch);
            CreateDirectoryA((std::string(g_dir) + "probe_tex").c_str(), 0);
            if (FILE* f = fopen(p, "wb")) { fwrite(init->pSysMem, 1, init->SysMemPitch * desc->Height, f); fclose(f); }
            dumped++;
        }
    }
    std::string s = DescTex(desc);
    if (SUCCEEDED(hr) && out && *out) {
        char b[64]; snprintf(b, sizeof b, "#%d ", n);
        g_res[*out] = b + s;
    }
    if (n < 4000 || (desc->BindFlags & D3D11_BIND_RENDER_TARGET) || g_detail)
        Log("CreateTexture2D #%d %s init=%d -> %p", n, s.c_str(), init != nullptr, out ? *out : 0);
    n++;
    return hr;
}
static HRESULT(STDMETHODCALLTYPE* o_CreateRTV)(ID3D11Device*, ID3D11Resource*, const D3D11_RENDER_TARGET_VIEW_DESC*,
                                               ID3D11RenderTargetView**);
static HRESULT STDMETHODCALLTYPE h_CreateRTV(ID3D11Device* d, ID3D11Resource* r, const D3D11_RENDER_TARGET_VIEW_DESC* desc,
                                             ID3D11RenderTargetView** out) {
    HRESULT hr = o_CreateRTV(d, r, desc, out);
    Log("CreateRTV res=%p (%s) -> %p", r, ResName(r), out ? *out : 0);
    return hr;
}
static HRESULT(STDMETHODCALLTYPE* o_CreateBuffer)(ID3D11Device*, const D3D11_BUFFER_DESC*, const D3D11_SUBRESOURCE_DATA*,
                                                  ID3D11Buffer**);
static HRESULT STDMETHODCALLTYPE h_CreateBuffer(ID3D11Device* d, const D3D11_BUFFER_DESC* desc,
                                                const D3D11_SUBRESOURCE_DATA* init, ID3D11Buffer** out) {
    HRESULT hr = o_CreateBuffer(d, desc, init, out);
    static int n = 0;
    if (SUCCEEDED(hr) && out && *out) {
        char b[100]; snprintf(b, sizeof b, "buf#%d %u bind=0x%x usage=%d", n, desc->ByteWidth, desc->BindFlags, desc->Usage);
        g_res[*out] = b;
        if (n < 100) Log("CreateBuffer %s -> %p", b, *out);
    }
    n++;
    return hr;
}
static HRESULT(STDMETHODCALLTYPE* o_CreateVS)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11VertexShader**);
static HRESULT STDMETHODCALLTYPE h_CreateVS(ID3D11Device* d, const void* bc, SIZE_T n, ID3D11ClassLinkage* l,
                                            ID3D11VertexShader** out) {
    HRESULT hr = o_CreateVS(d, bc, n, l, out);
    static int k = 0;
    char p[MAX_PATH]; snprintf(p, sizeof p, "%sprobe_shaders\\vs_%03d.cso", g_dir, k);
    CreateDirectoryA((std::string(g_dir) + "probe_shaders").c_str(), 0);
    if (FILE* f = fopen(p, "wb")) { fwrite(bc, 1, n, f); fclose(f); }
    Log("CreateVS #%d size=%u -> %p", k++, (unsigned)n, out ? *out : 0);
    if (out && *out) { char b[32]; snprintf(b, sizeof b, "vs#%d", k - 1); g_res[*out] = b; }
    return hr;
}
static HRESULT(STDMETHODCALLTYPE* o_CreatePS)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11PixelShader**);
static HRESULT STDMETHODCALLTYPE h_CreatePS(ID3D11Device* d, const void* bc, SIZE_T n, ID3D11ClassLinkage* l,
                                            ID3D11PixelShader** out) {
    HRESULT hr = o_CreatePS(d, bc, n, l, out);
    static int k = 0;
    char p[MAX_PATH]; snprintf(p, sizeof p, "%sprobe_shaders\\ps_%03d.cso", g_dir, k);
    CreateDirectoryA((std::string(g_dir) + "probe_shaders").c_str(), 0);
    if (FILE* f = fopen(p, "wb")) { fwrite(bc, 1, n, f); fclose(f); }
    Log("CreatePS #%d size=%u -> %p", k++, (unsigned)n, out ? *out : 0);
    if (out && *out) { char b[32]; snprintf(b, sizeof b, "ps#%d", k - 1); g_res[*out] = b; }
    return hr;
}
static HRESULT(STDMETHODCALLTYPE* o_CreateSampler)(ID3D11Device*, const D3D11_SAMPLER_DESC*, ID3D11SamplerState**);
static HRESULT STDMETHODCALLTYPE h_CreateSampler(ID3D11Device* d, const D3D11_SAMPLER_DESC* s, ID3D11SamplerState** out) {
    HRESULT hr = o_CreateSampler(d, s, out);
    Log("CreateSampler filter=0x%x addr=%d,%d -> %p", s->Filter, s->AddressU, s->AddressV, out ? *out : 0);
    return hr;
}

// ---------------- context hooks
static void(STDMETHODCALLTYPE* o_OMSetRT)(ID3D11DeviceContext*, UINT, ID3D11RenderTargetView* const*, ID3D11DepthStencilView*);
static void STDMETHODCALLTYPE h_OMSetRT(ID3D11DeviceContext* c, UINT n, ID3D11RenderTargetView* const* rtv,
                                        ID3D11DepthStencilView* dsv) {
    if (g_detail) Log("  OMSetRT n=%u rt0=%s dsv=%p", n, n && rtv && rtv[0] ? ResName(ViewRes(rtv[0])) : "-", dsv);
    o_OMSetRT(c, n, rtv, dsv);
}
static void(STDMETHODCALLTYPE* o_RSSetVP)(ID3D11DeviceContext*, UINT, const D3D11_VIEWPORT*);
static void STDMETHODCALLTYPE h_RSSetVP(ID3D11DeviceContext* c, UINT n, const D3D11_VIEWPORT* v) {
    if (g_detail && n) Log("  RSSetViewports %g,%g %gx%g", v[0].TopLeftX, v[0].TopLeftY, v[0].Width, v[0].Height);
    o_RSSetVP(c, n, v);
}
static void(STDMETHODCALLTYPE* o_RSSetSc)(ID3D11DeviceContext*, UINT, const D3D11_RECT*);
static void STDMETHODCALLTYPE h_RSSetSc(ID3D11DeviceContext* c, UINT n, const D3D11_RECT* r) {
    if (g_detail && n) Log("  RSSetScissor %ld,%ld-%ld,%ld", r[0].left, r[0].top, r[0].right, r[0].bottom);
    o_RSSetSc(c, n, r);
}
static void(STDMETHODCALLTYPE* o_PSSetSRV)(ID3D11DeviceContext*, UINT, UINT, ID3D11ShaderResourceView* const*);
static void STDMETHODCALLTYPE h_PSSetSRV(ID3D11DeviceContext* c, UINT s, UINT n, ID3D11ShaderResourceView* const* v) {
    if (g_detail) for (UINT i = 0; i < n; i++) if (v && v[i]) Log("  PSSetSRV slot%u %s", s + i, v && v[i] ? ResName(ViewRes(v[i])) : "-");
    o_PSSetSRV(c, s, n, v);
}
static void(STDMETHODCALLTYPE* o_PSSetShader)(ID3D11DeviceContext*, ID3D11PixelShader*, ID3D11ClassInstance* const*, UINT);
static void STDMETHODCALLTYPE h_PSSetShader(ID3D11DeviceContext* c, ID3D11PixelShader* p, ID3D11ClassInstance* const* ci, UINT n) {
    if (g_detail) Log("  PSSetShader %s", p ? ResName(p) : "-");
    o_PSSetShader(c, p, ci, n);
}
static void(STDMETHODCALLTYPE* o_VSSetShader)(ID3D11DeviceContext*, ID3D11VertexShader*, ID3D11ClassInstance* const*, UINT);
static void STDMETHODCALLTYPE h_VSSetShader(ID3D11DeviceContext* c, ID3D11VertexShader* p, ID3D11ClassInstance* const* ci, UINT n) {
    if (g_detail) Log("  VSSetShader %s", p ? ResName(p) : "-");
    o_VSSetShader(c, p, ci, n);
}
static void(STDMETHODCALLTYPE* o_VSSetCB)(ID3D11DeviceContext*, UINT, UINT, ID3D11Buffer* const*);
static void STDMETHODCALLTYPE h_VSSetCB(ID3D11DeviceContext* c, UINT s, UINT n, ID3D11Buffer* const* b) {
    if (g_detail) for (UINT i = 0; i < n; i++) if (b && b[i]) Log("  VSSetCB slot%u %s", s + i, b && b[i] ? ResName(b[i]) : "-");
    o_VSSetCB(c, s, n, b);
}
static void(STDMETHODCALLTYPE* o_Draw)(ID3D11DeviceContext*, UINT, UINT);
static void STDMETHODCALLTYPE h_Draw(ID3D11DeviceContext* c, UINT n, UINT start) {
    if (g_detail) Log("  Draw %u from %u", n, start);
    o_Draw(c, n, start);
}
static void(STDMETHODCALLTYPE* o_DrawIndexed)(ID3D11DeviceContext*, UINT, UINT, INT);
static void STDMETHODCALLTYPE h_DrawIndexed(ID3D11DeviceContext* c, UINT n, UINT s, INT b) {
    if (g_detail) Log("  DrawIndexed %u from %u base %d", n, s, b);
    o_DrawIndexed(c, n, s, b);
}
static void(STDMETHODCALLTYPE* o_DII)(ID3D11DeviceContext*, UINT, UINT, UINT, INT, UINT);
static void STDMETHODCALLTYPE h_DII(ID3D11DeviceContext* c, UINT n, UINT inst, UINT s, INT b, UINT si) {
    if (g_detail) Log("  DrawIndexedInstanced %u x%u from %u base %d", n, inst, s, b);
    o_DII(c, n, inst, s, b, si);
}
static void(STDMETHODCALLTYPE* o_DI)(ID3D11DeviceContext*, UINT, UINT, UINT, UINT);
static void STDMETHODCALLTYPE h_DI(ID3D11DeviceContext* c, UINT n, UINT inst, UINT s, UINT si) {
    if (g_detail) Log("  DrawInstanced %u x%u from %u", n, inst, s);
    o_DI(c, n, inst, s, si);
}
static void(STDMETHODCALLTYPE* o_Update)(ID3D11DeviceContext*, ID3D11Resource*, UINT, const D3D11_BOX*, const void*, UINT, UINT);
static void STDMETHODCALLTYPE h_Update(ID3D11DeviceContext* c, ID3D11Resource* r, UINT sub, const D3D11_BOX* box,
                                       const void* data, UINT rp, UINT dp) {
    static int n = 0;
    { D3D11_RESOURCE_DIMENSION dim; ID3D11Resource_GetType(r, &dim);
      if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) { std::string w = std::string("updatesub ") + (box ? "box " : "full ") + ResName(r); LogChainOnce(w.c_str(), 8); } }
    if (g_detail || n < 200) {
        if (box) Log("  UpdateSubresource %s box %u,%u-%u,%u pitch %u", ResName(r), box->left, box->top, box->right, box->bottom, rp);
        else Log("  UpdateSubresource %s full pitch %u", ResName(r), rp);
    }
    n++;
    o_Update(c, r, sub, box, data, rp, dp);
}
static HRESULT(STDMETHODCALLTYPE* o_Map)(ID3D11DeviceContext*, ID3D11Resource*, UINT, D3D11_MAP, UINT, D3D11_MAPPED_SUBRESOURCE*);
static HRESULT STDMETHODCALLTYPE h_Map(ID3D11DeviceContext* c, ID3D11Resource* r, UINT sub, D3D11_MAP t, UINT f,
                                       D3D11_MAPPED_SUBRESOURCE* m) {
    if (g_detail) Log("  Map %s type %d", ResName(r), t);
    { D3D11_RESOURCE_DIMENSION dim; ID3D11Resource_GetType(r, &dim); if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) { std::string w = std::string("map tex type ") + std::to_string(t); LogChainOnce(w.c_str(), 8); } }
    return o_Map(c, r, sub, t, f, m);
}
static void(STDMETHODCALLTYPE* o_CopySub)(ID3D11DeviceContext*, ID3D11Resource*, UINT, UINT, UINT, UINT, ID3D11Resource*, UINT, const D3D11_BOX*);
static void STDMETHODCALLTYPE h_CopySub(ID3D11DeviceContext* c, ID3D11Resource* d, UINT ds, UINT x, UINT y, UINT z,
                                        ID3D11Resource* s, UINT ss, const D3D11_BOX* b) {
    if (g_detail) Log("  CopySubresourceRegion %s <- %s at %u,%u", ResName(d), ResName(s), x, y);
    o_CopySub(c, d, ds, x, y, z, s, ss, b);
}
static void(STDMETHODCALLTYPE* o_CopyRes)(ID3D11DeviceContext*, ID3D11Resource*, ID3D11Resource*);
static void STDMETHODCALLTYPE h_CopyRes(ID3D11DeviceContext* c, ID3D11Resource* d, ID3D11Resource* s) {
    if (g_detail) Log("  CopyResource %s <- %s", ResName(d), ResName(s));
    o_CopyRes(c, d, s);
}
static void(STDMETHODCALLTYPE* o_ClearRTV)(ID3D11DeviceContext*, ID3D11RenderTargetView*, const FLOAT[4]);
static void STDMETHODCALLTYPE h_ClearRTV(ID3D11DeviceContext* c, ID3D11RenderTargetView* v, const FLOAT col[4]) {
    if (g_detail) Log("  ClearRTV %s (%g %g %g %g)", ResName(ViewRes(v)), col[0], col[1], col[2], col[3]);
    o_ClearRTV(c, v, col);
}

// ---------------- swap chain
static HRESULT(STDMETHODCALLTYPE* o_Present)(IDXGISwapChain*, UINT, UINT);
static HRESULT STDMETHODCALLTYPE h_Present(IDXGISwapChain* sc, UINT sync, UINT flags) {
    if (g_detail) Log("Present sync=%u flags=%u (frame %d)", sync, flags, g_frame);
    HRESULT hr = o_Present(sc, sync, flags);
    g_frame++;
    if (g_detailFrames > 0) {
        if (--g_detailFrames == 0) { g_detail = false; Log("=== detail end"); }
    }
    bool key = (GetAsyncKeyState(VK_F7) & 1) != 0;
    if ((GetAsyncKeyState(VK_F8) & 1) && g_dev) {
        CreateDirectoryA((std::string(g_dir) + "probe_pages").c_str(), 0);
        int i = 0;
        for (auto t : g_pages) {
            D3D11_TEXTURE2D_DESC d; ID3D11Texture2D_GetDesc(t, &d);
            d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
            ID3D11Texture2D* st = nullptr;
            if (FAILED(o_CreateTexture2D(g_dev, &d, nullptr, &st))) continue;
            o_CopyRes(g_ctx, (ID3D11Resource*)st, (ID3D11Resource*)t);
            D3D11_MAPPED_SUBRESOURCE m;
            if (SUCCEEDED(o_Map(g_ctx, (ID3D11Resource*)st, 0, D3D11_MAP_READ, 0, &m))) {
                char p[MAX_PATH]; snprintf(p, sizeof p, "%sprobe_pages/p%03d_%ux%u_p%u.raw", g_dir, i, d.Width, d.Height, m.RowPitch);
                if (FILE* f = fopen(p, "wb")) { fwrite(m.pData, 1, m.RowPitch * d.Height, f); fclose(f); }
                ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource*)st, 0);
            }
            ID3D11Texture2D_Release(st);
            i++;
        }
        Log("dumped %d pages", i);
    }
    if (g_frame == 300 || key) { g_detail = true; g_detailFrames = 2; Log("=== detail begin frame %d", g_frame); }
    return hr;
}
static HRESULT(STDMETHODCALLTYPE* o_ResizeBuffers)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
static HRESULT STDMETHODCALLTYPE h_ResizeBuffers(IDXGISwapChain* sc, UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT fl) {
    Log("ResizeBuffers n=%u %ux%u fmt=%d flags=%u", n, w, h, f, fl);
    return o_ResizeBuffers(sc, n, w, h, f, fl);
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
    if (SUCCEEDED(IDXGISwapChain_GetBuffer(sc, 0, IID_ID3D11Texture2D, (void**)&bb)) && bb) {
        D3D11_TEXTURE2D_DESC d; ID3D11Texture2D_GetDesc(bb, &d);
        g_res[bb] = "BACKBUFFER " + DescTex(&d);
        Log("backbuffer %p %s", bb, DescTex(&d).c_str());
        ID3D11Texture2D_Release(bb);
    }
}
static HRESULT(STDMETHODCALLTYPE* o_FactCreateSC)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
static HRESULT STDMETHODCALLTYPE h_FactCreateSC(IDXGIFactory* f, IUnknown* dev, DXGI_SWAP_CHAIN_DESC* d, IDXGISwapChain** out) {
    Log("Factory::CreateSwapChain %ux%u fmt=%d refresh=%u/%u buffers=%u windowed=%d effect=%d flags=0x%x hwnd=%p usage=0x%x ms=%u",
        d->BufferDesc.Width, d->BufferDesc.Height, d->BufferDesc.Format, d->BufferDesc.RefreshRate.Numerator,
        d->BufferDesc.RefreshRate.Denominator, d->BufferCount, d->Windowed, d->SwapEffect, d->Flags, d->OutputWindow,
        d->BufferUsage, d->SampleDesc.Count);
    HRESULT hr = o_FactCreateSC(f, dev, d, out);
    if (SUCCEEDED(hr) && out && *out) HookSwapChain(*out);
    return hr;
}
static HRESULT(STDMETHODCALLTYPE* o_FactCreateSCHwnd)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                                                      const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**);
static HRESULT STDMETHODCALLTYPE h_FactCreateSCHwnd(IDXGIFactory2* f, IUnknown* dev, HWND h, const DXGI_SWAP_CHAIN_DESC1* d,
                                                    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fs, IDXGIOutput* o, IDXGISwapChain1** out) {
    Log("Factory2::CreateSwapChainForHwnd %ux%u fmt=%d buffers=%u effect=%d scaling=%d flags=0x%x fs=%d",
        d->Width, d->Height, d->Format, d->BufferCount, d->SwapEffect, d->Scaling, d->Flags, fs ? fs->Windowed : -1);
    HRESULT hr = o_FactCreateSCHwnd(f, dev, h, d, fs, o, out);
    if (SUCCEEDED(hr) && out && *out) HookSwapChain((IDXGISwapChain*)*out);
    return hr;
}

static void HookContext(ID3D11DeviceContext* ctx);
static HRESULT(STDMETHODCALLTYPE* o_CreateDeferred)(ID3D11Device*, UINT, ID3D11DeviceContext**);
static HRESULT STDMETHODCALLTYPE h_CreateDeferred(ID3D11Device* d, UINT f, ID3D11DeviceContext** out) {
    HRESULT hr = o_CreateDeferred(d, f, out);
    Log("CreateDeferredContext -> %p vtbl %p (%s)", out ? *out : 0, out && *out ? *(void**)*out : 0, Chain(6).c_str());
    if (SUCCEEDED(hr) && out && *out) HookContext(*out);
    return hr;
}
static void(STDMETHODCALLTYPE* o_ExecCL)(ID3D11DeviceContext*, ID3D11CommandList*, BOOL);
static void STDMETHODCALLTYPE h_ExecCL(ID3D11DeviceContext* c, ID3D11CommandList* l, BOOL r) {
    if (g_detail) Log("  ExecuteCommandList %p on %p", l, c);
    o_ExecCL(c, l, r);
}
static HRESULT(STDMETHODCALLTYPE* o_FinishCL)(ID3D11DeviceContext*, BOOL, ID3D11CommandList**);
static HRESULT STDMETHODCALLTYPE h_FinishCL(ID3D11DeviceContext* c, BOOL r, ID3D11CommandList** l) {
    HRESULT hr = o_FinishCL(c, r, l);
    if (g_detail) Log("  FinishCommandList on %p -> %p (tid %lu)", c, l ? *l : 0, GetCurrentThreadId());
    return hr;
}
static void HookDevice(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    PatchSlot(dev, VT_OFF(ID3D11DeviceVtbl, CreateDeferredContext), (void*)h_CreateDeferred, &o_CreateDeferred);
    PatchSlot(dev, VT_OFF(ID3D11DeviceVtbl, CreateTexture2D), (void*)h_CreateTexture2D, &o_CreateTexture2D);
    PatchSlot(dev, VT_OFF(ID3D11DeviceVtbl, CreateRenderTargetView), (void*)h_CreateRTV, &o_CreateRTV);
    PatchSlot(dev, VT_OFF(ID3D11DeviceVtbl, CreateBuffer), (void*)h_CreateBuffer, &o_CreateBuffer);
    PatchSlot(dev, VT_OFF(ID3D11DeviceVtbl, CreateVertexShader), (void*)h_CreateVS, &o_CreateVS);
    PatchSlot(dev, VT_OFF(ID3D11DeviceVtbl, CreatePixelShader), (void*)h_CreatePS, &o_CreatePS);
    PatchSlot(dev, VT_OFF(ID3D11DeviceVtbl, CreateSamplerState), (void*)h_CreateSampler, &o_CreateSampler);
    if (ctx) { Log("immediate ctx %p vtbl %p", ctx, *(void**)ctx); HookContext(ctx); }
    if (0) {
        PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, OMSetRenderTargets), (void*)h_OMSetRT, &o_OMSetRT);
        PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, RSSetViewports), (void*)h_RSSetVP, &o_RSSetVP);
        PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, RSSetScissorRects), (void*)h_RSSetSc, &o_RSSetSc);
        PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, PSSetShaderResources), (void*)h_PSSetSRV, &o_PSSetSRV);
        PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, PSSetShader), (void*)h_PSSetShader, &o_PSSetShader);
        PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, VSSetShader), (void*)h_VSSetShader, &o_VSSetShader);
        PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, VSSetConstantBuffers), (void*)h_VSSetCB, &o_VSSetCB);
        PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, Draw), (void*)h_Draw, &o_Draw);
        PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, DrawIndexed), (void*)h_DrawIndexed, &o_DrawIndexed);
        PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, DrawIndexedInstanced), (void*)h_DII, &o_DII);
        PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, DrawInstanced), (void*)h_DI, &o_DI);
        PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, UpdateSubresource), (void*)h_Update, &o_Update);
        PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, Map), (void*)h_Map, &o_Map);
        PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, CopySubresourceRegion), (void*)h_CopySub, &o_CopySub);
        PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, CopyResource), (void*)h_CopyRes, &o_CopyRes);
        PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, ClearRenderTargetView), (void*)h_ClearRTV, &o_ClearRTV);
    }
    IDXGIDevice* dx = nullptr;
    (void)0;
    if (SUCCEEDED(ID3D11Device_QueryInterface(dev, IID_IDXGIDevice, (void**)&dx))) {
        IDXGIAdapter* ad = nullptr;
        if (SUCCEEDED(IDXGIDevice_GetAdapter(dx, &ad))) {
            IDXGIFactory* f = nullptr;
            if (SUCCEEDED(IDXGIAdapter_GetParent(ad, IID_IDXGIFactory, (void**)&f))) {
                PatchSlot(f, VT_OFF(IDXGIFactoryVtbl, CreateSwapChain), (void*)h_FactCreateSC, &o_FactCreateSC);
                IDXGIFactory2* f2 = nullptr;
                if (SUCCEEDED(IDXGIFactory_QueryInterface(f, IID_IDXGIFactory2, (void**)&f2))) {
                    PatchSlot(f2, VT_OFF(IDXGIFactory2Vtbl, CreateSwapChainForHwnd), (void*)h_FactCreateSCHwnd, &o_FactCreateSCHwnd);
                    IDXGIFactory2_Release(f2);
                }
                IDXGIFactory_Release(f);
            }
            IDXGIAdapter_Release(ad);
        }
        IDXGIDevice_Release(dx);
    }
}

static void* g_immVtbl = nullptr;
static void HookContext(ID3D11DeviceContext* ctx) {
    void* vt = *(void**)ctx;
    if (!g_immVtbl) g_immVtbl = vt;
    else if (vt != g_immVtbl) { Log("deferred ctx has a DIFFERENT vtable %p (imm %p) - first slot draw %p vs %p", vt, g_immVtbl,
                                    ((void**)vt)[13], ((void**)g_immVtbl)[13]); return; }
    else { Log("deferred ctx shares vtable"); return; }
    PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, OMSetRenderTargets), (void*)h_OMSetRT, &o_OMSetRT);
    PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, RSSetViewports), (void*)h_RSSetVP, &o_RSSetVP);
    PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, RSSetScissorRects), (void*)h_RSSetSc, &o_RSSetSc);
    PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, PSSetShaderResources), (void*)h_PSSetSRV, &o_PSSetSRV);
    PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, PSSetShader), (void*)h_PSSetShader, &o_PSSetShader);
    PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, VSSetShader), (void*)h_VSSetShader, &o_VSSetShader);
    PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, VSSetConstantBuffers), (void*)h_VSSetCB, &o_VSSetCB);
    PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, Draw), (void*)h_Draw, &o_Draw);
    PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, DrawIndexed), (void*)h_DrawIndexed, &o_DrawIndexed);
    PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, DrawIndexedInstanced), (void*)h_DII, &o_DII);
    PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, DrawInstanced), (void*)h_DI, &o_DI);
    PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, UpdateSubresource), (void*)h_Update, &o_Update);
    PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, Map), (void*)h_Map, &o_Map);
    PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, CopySubresourceRegion), (void*)h_CopySub, &o_CopySub);
    PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, CopyResource), (void*)h_CopyRes, &o_CopyRes);
    PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, ClearRenderTargetView), (void*)h_ClearRTV, &o_ClearRTV);
    PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, ExecuteCommandList), (void*)h_ExecCL, &o_ExecCL);
    PatchSlot(ctx, VT_OFF(ID3D11DeviceContextVtbl, FinishCommandList), (void*)h_FinishCL, &o_FinishCL);
}
extern "C" HRESULT WINAPI D3D11CreateDevice(IDXGIAdapter* a, D3D_DRIVER_TYPE t, HMODULE sw, UINT flags,
                                            const D3D_FEATURE_LEVEL* fl, UINT nfl, UINT sdk, ID3D11Device** dev,
                                            D3D_FEATURE_LEVEL* outFl, ID3D11DeviceContext** ctx) {
    auto real = (PFN_CreateDevice)GetProcAddress(RealD3D11(), "D3D11CreateDevice");
    void* ret = __builtin_return_address(0);
    HMODULE caller = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)ret, &caller);
    char cn[MAX_PATH] = "?"; GetModuleFileNameA(caller, cn, MAX_PATH);
    HRESULT hr = real(a, t, sw, flags, fl, nfl, sdk, dev, outFl, ctx);
    Log("D3D11CreateDevice from %s type=%d flags=0x%x nfl=%u -> hr=0x%lx fl=0x%x", cn, t, flags, nfl, hr, outFl ? *outFl : 0);
    static bool hooked = false;
    if (SUCCEEDED(hr) && dev && *dev && !hooked && strstr(cn, "Mware")) {
        hooked = true;
        ID3D11DeviceContext* c = ctx ? *ctx : nullptr;
        HookDevice(*dev, c); g_dev = *dev; g_ctx = c;
    }
    return hr;
}
extern "C" HRESULT WINAPI D3D11CreateDeviceAndSwapChain(IDXGIAdapter* a, D3D_DRIVER_TYPE t, HMODULE sw, UINT flags,
                                                        const D3D_FEATURE_LEVEL* fl, UINT nfl, UINT sdk,
                                                        const DXGI_SWAP_CHAIN_DESC* sd, IDXGISwapChain** sc,
                                                        ID3D11Device** dev, D3D_FEATURE_LEVEL* outFl, ID3D11DeviceContext** ctx) {
    auto real = (PFN_CreateDeviceAndSwapChain)GetProcAddress(RealD3D11(), "D3D11CreateDeviceAndSwapChain");
    Log("D3D11CreateDeviceAndSwapChain");
    return real(a, t, sw, flags, fl, nfl, sdk, sd, sc, dev, outFl, ctx);
}

// ---------------- window / GDI hooks on Mware.dll
static decltype(&CreateWindowExA) o_CreateWindowExA;
static HWND WINAPI h_CreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR name, DWORD style, int x, int y, int w, int h, HWND p,
                                     HMENU m, HINSTANCE i, LPVOID lp) {
    HWND r = o_CreateWindowExA(ex, cls, name, style, x, y, w, h, p, m, i, lp);
    Log("CreateWindowExA ex=0x%lx cls=%s style=0x%lx %d,%d %dx%d parent=%p -> %p", ex, HIWORD(cls) ? cls : "#atom", style, x, y, w, h, p, r);
    return r;
}
static decltype(&SetWindowPos) o_SetWindowPos;
static BOOL WINAPI h_SetWindowPos(HWND hw, HWND after, int x, int y, int w, int h, UINT f) {
    Log("SetWindowPos %p %d,%d %dx%d flags=0x%x", hw, x, y, w, h, f);
    return o_SetWindowPos(hw, after, x, y, w, h, f);
}
static decltype(&SetWindowLongA) o_SetWindowLongA;
static LONG WINAPI h_SetWindowLongA(HWND hw, int idx, LONG v) {
    Log("SetWindowLongA %p idx=%d v=0x%lx", hw, idx, v);
    return o_SetWindowLongA(hw, idx, v);
}
static decltype(&AdjustWindowRectEx) o_AdjustWindowRectEx;
static BOOL WINAPI h_AdjustWindowRectEx(LPRECT r, DWORD s, BOOL m, DWORD ex) {
    Log("AdjustWindowRectEx %ld,%ld-%ld,%ld style=0x%lx ex=0x%lx", r->left, r->top, r->right, r->bottom, s, ex);
    return o_AdjustWindowRectEx(r, s, m, ex);
}
static decltype(&AdjustWindowRect) o_AdjustWindowRect;
static BOOL WINAPI h_AdjustWindowRect(LPRECT r, DWORD s, BOOL m) {
    Log("AdjustWindowRect %ld,%ld-%ld,%ld style=0x%lx", r->left, r->top, r->right, r->bottom, s);
    return o_AdjustWindowRect(r, s, m);
}
static decltype(&ShowWindow) o_ShowWindow;
static BOOL WINAPI h_ShowWindow(HWND hw, int c) {
    Log("ShowWindow %p %d", hw, c);
    return o_ShowWindow(hw, c);
}
static decltype(&GetClientRect) o_GetClientRect;
static BOOL WINAPI h_GetClientRect(HWND hw, LPRECT r) {
    BOOL b = o_GetClientRect(hw, r);
    static int n = 0;
    if (n++ < 20) Log("GetClientRect %p -> %ldx%ld", hw, r->right, r->bottom);
    return b;
}
static decltype(&CreateFontW) o_CreateFontW;
static HFONT WINAPI h_CreateFontW(int h, int w, int esc, int ori, int wt, DWORD it, DWORD ul, DWORD so, DWORD cs, DWORD op,
                                  DWORD cp, DWORD q, DWORD pf, LPCWSTR face) {
    HFONT f = o_CreateFontW(h, w, esc, ori, wt, it, ul, so, cs, op, cp, q, pf, face);
    char fn[64] = {}; if (face) WideCharToMultiByte(CP_UTF8, 0, face, -1, fn, 63, 0, 0);
    void* ret = __builtin_return_address(0);
    Log("CreateFontW h=%d w=%d weight=%d q=%lu face='%s' -> %p (caller %p)", h, w, wt, q, fn, f, ret);
    return f;
}
static decltype(&GetGlyphOutlineW) o_GetGlyphOutlineW;
static DWORD WINAPI h_GetGlyphOutlineW(HDC dc, UINT ch, UINT fmt, LPGLYPHMETRICS gm, DWORD cb, LPVOID buf, const MAT2* m) {
    DWORD r = o_GetGlyphOutlineW(dc, ch, fmt, gm, cb, buf, m);
    static int n = 0;
    if (cb) LogChainOnce("glyph", 10);
    if (n < 300 || g_detail) {
        TEXTMETRICW tm; GetTextMetricsW(dc, &tm);
        Log("GetGlyphOutlineW ch=U+%04X fmt=%u cb=%lu -> %lu  bb=%ux%u origin=%ld,%ld inc=%d,%d  font h=%ld asc=%ld (caller %p)", ch, fmt, cb, r,
            gm ? gm->gmBlackBoxX : 0, gm ? gm->gmBlackBoxY : 0, gm ? gm->gmptGlyphOrigin.x : 0, gm ? gm->gmptGlyphOrigin.y : 0,
            gm ? gm->gmCellIncX : 0, gm ? gm->gmCellIncY : 0, tm.tmHeight, tm.tmAscent, __builtin_return_address(0));
    }
    n++;
    return r;
}
static decltype(&GetSystemMetrics) o_GetSystemMetrics;
static int WINAPI h_GetSystemMetrics(int i) {
    int r = o_GetSystemMetrics(i);
    Log("GetSystemMetrics %d -> %d", i, r);
    return r;
}

static void HookMware() {
    HMODULE mw = GetModuleHandleA("Mware.dll");
    Log("Mware.dll at %p", mw);
#define H(dll, fn) o_##fn = (decltype(o_##fn))PatchIat(mw, dll, #fn, (void*)h_##fn); Log("hook %s %s", #fn, o_##fn ? "ok" : "MISSING");
    H("USER32.dll", CreateWindowExA)
    H("USER32.dll", SetWindowPos)
    H("USER32.dll", SetWindowLongA)
    H("USER32.dll", AdjustWindowRectEx)
    H("USER32.dll", AdjustWindowRect)
    H("USER32.dll", ShowWindow)
    H("USER32.dll", GetClientRect)
    H("USER32.dll", GetSystemMetrics)
    H("GDI32.dll", CreateFontW)
    H("GDI32.dll", GetGlyphOutlineW)
#undef H
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        InitDir(inst);
        LogOpen("MuramasaProbe.log");
        char exe[MAX_PATH]; GetModuleFileNameA(nullptr, exe, MAX_PATH);
        Log("probe loaded into %s", exe);
        ResolveForwards();
        HookMware();
    }
    return TRUE;
}
