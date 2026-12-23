// BstText: sharp text for BLACK SHEEP TOWN (Unity 2019.4 IL2CPP, Utage).
// Drop-in version.dll. Unity registers its engine functions with the game through
// il2cpp_add_internal_call; we substitute our wrappers there, so no code is patched.
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>
#include <atomic>
#include <unordered_map>

static wchar_t g_dir[MAX_PATH]; static CRITICAL_SECTION g_cs;
static int g_enabled = 1, g_verbose = 0; static float g_cfgScale = 0;

static void Log(const char* f, ...) {
    static bool first = true; wchar_t p[MAX_PATH + 16]; swprintf(p, MAX_PATH + 16, L"%lsBstText.log", g_dir);
    EnterCriticalSection(&g_cs);
    if (FILE* o = _wfopen(p, first ? L"w" : L"a")) { va_list a; va_start(a, f); vfprintf(o, f, a); va_end(a); fputc('\n', o); fclose(o); }
    first = false; LeaveCriticalSection(&g_cs);
}

// ---- version.dll forwarding ----
#define EXPORTS(X) X(GetFileVersionInfoA) X(GetFileVersionInfoByHandle) X(GetFileVersionInfoExA) X(GetFileVersionInfoExW) \
 X(GetFileVersionInfoSizeA) X(GetFileVersionInfoSizeExA) X(GetFileVersionInfoSizeExW) X(GetFileVersionInfoSizeW) X(GetFileVersionInfoW) \
 X(VerFindFileA) X(VerFindFileW) X(VerInstallFileA) X(VerInstallFileW) X(VerLanguageNameA) X(VerLanguageNameW) X(VerQueryValueA) X(VerQueryValueW)
#define DEF(n) extern "C" { void* p_##n; __attribute__((naked)) void fwd_##n() { __asm__("jmp *p_" #n "(%rip)"); } }
EXPORTS(DEF)
static bool LoadReal() {
    wchar_t p[MAX_PATH]; UINT n = GetSystemDirectoryW(p, MAX_PATH - 16); wcscpy(p + n, L"\\version.dll");
    HMODULE h = LoadLibraryW(p); if (!h) return false;
#define GET(n) p_##n = (void*)GetProcAddress(h, #n);
    EXPORTS(GET) return true;
}

// ---- engine types ----
struct Rect { float x, y, w, h; };
struct CharacterInfo { int index; Rect uv, vert; float width; int size, style; bool flipped; };
typedef void (*RequestChars_t)(void*, void*, int, int);
typedef bool (*GetCharInfo_t)(void*, unsigned short, CharacterInfo*, int, int);
typedef float (*GetFloat_t)(void*);
typedef int (*GetInt_t)(void*);
typedef void (*AddICall_t)(const char*, void*);
static RequestChars_t o_Request; static GetCharInfo_t o_GetInfo; static GetFloat_t o_ScaleFactor; static GetInt_t o_RenderMode; static AddICall_t o_Add;

// Layout is 1920x1080. S is fixed at first use so requests and lookups always agree.
static float Scale() {
    static float s = 0; if (s) return s;
    if (g_cfgScale > 0) s = g_cfgScale;
    else {
        HWND w = nullptr;
        EnumWindows([](HWND h, LPARAM l) -> BOOL { DWORD p; wchar_t c[32] = {}; GetWindowThreadProcessId(h, &p); GetClassNameW(h, c, 32);
            if (p == GetCurrentProcessId() && !wcscmp(c, L"UnityWndClass")) { *(HWND*)l = h; return FALSE; } return TRUE; }, (LPARAM)&w);
        MONITORINFO mi = { sizeof mi }; GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTOPRIMARY), &mi);
        float a = (mi.rcMonitor.right - mi.rcMonitor.left) / 1920.f, b = (mi.rcMonitor.bottom - mi.rcMonitor.top) / 1080.f; s = a < b ? a : b;
    }
    if (!(s >= 1.f)) s = 1.f; if (s > 4.f) s = 4.f;
    Log("text scale %.3f", s); return s;
}
static int Big(int size) { return size > 0 ? (int)lroundf(size * Scale()) : size; }

// Original letter widths, so line breaks and spacing stay exactly as the game (and translation) laid them out.
struct Key { void* font; int size; unsigned chStyle; bool operator==(const Key& o) const { return font == o.font && size == o.size && chStyle == o.chStyle; } };
struct KeyHash { size_t operator()(const Key& k) const { return ((size_t)k.font >> 4) * 1000003u ^ (size_t)k.size * 7919u ^ (size_t)k.chStyle * 31337u; } };
static std::unordered_map<Key, float, KeyHash> g_adv;
static Key MakeKey(void* f, unsigned short ch, int size, int style) { return { f, size, (unsigned)ch | (unsigned)style << 16 }; }
struct Il2CppString { void* klass; void* monitor; int len; unsigned short ch[1]; };

static void H_Request(void* font, void* str, int size, int style) {
    int big = Big(size); auto s = (Il2CppString*)str;
    if (big != size && s) {
        bool missing = false;
        for (int i = 0; i < s->len && !missing; i++) missing = !g_adv.count(MakeKey(font, s->ch[i], size, style));
        if (missing) {
            o_Request(font, str, size, style);
            for (int i = 0; i < s->len; i++) { CharacterInfo ci = {}; bool ok = o_GetInfo(font, s->ch[i], &ci, size, style); g_adv[MakeKey(font, s->ch[i], size, style)] = ok ? ci.width : -1.f; }
        }
    }
    o_Request(font, str, big, style);
}

static bool H_GetInfo(void* font, unsigned short ch, CharacterInfo* ci, int size, int style) {
    int big = Big(size);
    if (big == size) return o_GetInfo(font, ch, ci, size, style);
    if (!o_GetInfo(font, ch, ci, big, style)) return false;
    CharacterInfo raw = *ci; float s = (float)big / size;
    auto it = g_adv.find(MakeKey(font, ch, size, style));
    ci->size = size; ci->width = it != g_adv.end() && it->second >= 0 ? it->second : roundf(raw.width / s);
    float L = raw.vert.x, R = L + raw.vert.w, T = raw.vert.y, B = T + raw.vert.h;
    if (R > L && T > B) {
        // The game reads glyph boxes as whole layout units. Grow the box outward to whole units and
        // grow the texture area by the same amount, so texels still land 1:1 on screen pixels.
        float l = floorf(L / s), r = ceilf(R / s), t = ceilf(T / s), b = floorf(B / s);
        float s0 = (l * s - L) / (R - L), s1 = (r * s - L) / (R - L), t0 = (b * s - B) / (T - B), t1 = (t * s - B) / (T - B);
        Rect q = raw.uv;
        if (raw.flipped) { float a = s0, c = s1; s0 = t0; s1 = t1; t0 = a; t1 = c; }
        ci->uv = { q.x + s0 * q.w, q.y + t0 * q.h, (s1 - s0) * q.w, (t1 - t0) * q.h };
        ci->vert = { l, t, r - l, b - t };
    } else ci->vert = { L / s, T / s, raw.vert.w / s, raw.vert.h / s };
    if (g_verbose) { static std::atomic<int> n{0}; if (n++ < 400) Log("glyph U+%04X %d->%d style %d raw vert %.2f,%.2f %.2fx%.2f adv %.2f uv %.5f,%.5f %.5fx%.5f flip %d -> vert %.0f,%.0f %.0fx%.0f adv %.0f",
        ch, size, big, style, L, T, raw.vert.w, raw.vert.h, raw.width, raw.uv.x, raw.uv.y, raw.uv.w, raw.uv.h, raw.flipped, ci->vert.x, ci->vert.y, ci->vert.w, ci->vert.h, ci->width); }
    return true;
}
// Standard UI Text rasterizes at fontSize * canvas.scaleFactor and divides positions back.
// World-space canvases report 1 here, whatever the screen size.
static float H_ScaleFactor(void* canvas) {
    float f = o_ScaleFactor(canvas);
    return (o_RenderMode && f == 1.f && o_RenderMode(canvas) == 2) ? Scale() : f;
}

static void H_AddICall(const char* name, void* fn) {
    struct { const char* n; void* hook; void** orig; } t[] = {
        { "UnityEngine.Font::RequestCharactersInTexture", (void*)H_Request, (void**)&o_Request },
        { "UnityEngine.Font::GetCharacterInfo", (void*)H_GetInfo, (void**)&o_GetInfo },
        { "UnityEngine.Canvas::get_scaleFactor", (void*)H_ScaleFactor, (void**)&o_ScaleFactor },
        { "UnityEngine.Canvas::get_renderMode", nullptr, (void**)&o_RenderMode } };
    for (auto& e : t) if (!strcmp(name, e.n)) { *e.orig = fn; Log("found %s", name); if (e.hook) fn = e.hook; }
    o_Add(name, fn);
}
static FARPROC WINAPI H_GetProcAddress(HMODULE m, LPCSTR n) {
    FARPROC p = GetProcAddress(m, n);
    if (p && (ULONG_PTR)n > 0xFFFF && !strcmp(n, "il2cpp_add_internal_call")) { o_Add = (AddICall_t)p; Log("hooked engine registration"); return (FARPROC)H_AddICall; }
    return p;
}
static bool PatchIat(HMODULE m, const char* fn, void* repl) {
    auto b = (BYTE*)m; auto nt = (IMAGE_NT_HEADERS*)(b + ((IMAGE_DOS_HEADER*)b)->e_lfanew);
    auto& d = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT]; if (!d.Size) return false; bool ok = false;
    for (auto i = (IMAGE_IMPORT_DESCRIPTOR*)(b + d.VirtualAddress); i->Name; i++) {
        if (!i->OriginalFirstThunk) continue;
        auto o = (IMAGE_THUNK_DATA*)(b + i->OriginalFirstThunk), t = (IMAGE_THUNK_DATA*)(b + i->FirstThunk);
        for (; o->u1.AddressOfData; o++, t++) if (!IMAGE_SNAP_BY_ORDINAL(o->u1.Ordinal) && !strcmp((char*)((IMAGE_IMPORT_BY_NAME*)(b + o->u1.AddressOfData))->Name, fn)) {
            DWORD old; if (VirtualProtect(&t->u1.Function, 8, PAGE_READWRITE, &old)) { t->u1.Function = (ULONGLONG)repl; VirtualProtect(&t->u1.Function, 8, old, &old); ok = true; } }
    }
    return ok;
}
// Unity minimizes its own window when it loses focus in fullscreen. Only the engine's calls come through
// here; minimizing from the taskbar or Win+D is done by Windows and still works.
static BOOL WINAPI H_ShowWindow(HWND h, int cmd) {
    if (cmd == SW_MINIMIZE || cmd == SW_SHOWMINIMIZED || cmd == SW_SHOWMINNOACTIVE || cmd == SW_FORCEMINIMIZE) {
        static bool once; if (!once) { once = true; Log("blocked minimize on focus loss"); }
        return IsWindowVisible(h);
    }
    return ShowWindow(h, cmd);
}
BOOL WINAPI DllMain(HINSTANCE h, DWORD why, LPVOID) {
    if (why != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(h); InitializeCriticalSection(&g_cs);
    GetModuleFileNameW(h, g_dir, MAX_PATH); if (wchar_t* s = wcsrchr(g_dir, L'\\')) s[1] = 0;
    if (!LoadReal()) return FALSE;
    HMODULE u = GetModuleHandleW(L"UnityPlayer.dll"); if (!u) return TRUE;   // the crash handler loads us too: just forward
    wchar_t ini[MAX_PATH + 16], v[32]; swprintf(ini, MAX_PATH + 16, L"%lsBstText.ini", g_dir);
    if (GetFileAttributesW(ini) == INVALID_FILE_ATTRIBUTES) if (FILE* f = _wfopen(ini, L"w")) {
        fputs("[BstText]\n; 1 = sharp text, 0 = original look\nEnabled=1\n; 1 = stay open when you tab out, 0 = minimize like the original\nKeepOpen=1\n; 0 = match the monitor automatically (4K = 2). Or force a value from 1 to 4\nScale=0\n; 1 = detailed BstText.log\nVerbose=0\n", f); fclose(f); }
    g_enabled = GetPrivateProfileIntW(L"BstText", L"Enabled", 1, ini); g_verbose = GetPrivateProfileIntW(L"BstText", L"Verbose", 0, ini);
    GetPrivateProfileStringW(L"BstText", L"Scale", L"0", v, 32, ini); g_cfgScale = (float)_wtof(v);
    int keep = GetPrivateProfileIntW(L"BstText", L"KeepOpen", 1, ini);
    Log("BstText 1.1 enabled=%d UnityPlayer=%p", g_enabled, u);
    if (g_enabled) Log("import hook %s", PatchIat(u, "GetProcAddress", (void*)H_GetProcAddress) ? "ok" : "FAILED - text left unchanged");
    if (keep) Log("minimize block %s", PatchIat(u, "ShowWindow", (void*)H_ShowWindow) ? "ok" : "FAILED");
    return TRUE;
}
