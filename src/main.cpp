// GenieEffect: efecto "genio" de macOS para minimizar y restaurar en Windows 11.
//
//  WinEvent (fuera de proceso) -> miniaturas compartidas de DWM (superficie viva en GPU)
//  -> N franjas DirectComposition con homografia por franja -> overlay detras de la barra.
//  Via principal: GenieHook.dll avisa ANTES de minimizar/restaurar, y la app espera a que la copia este en pantalla.
//  Via de respaldo (juegos no; apps de 32 bits, elevadas o que bloquean ganchos): WinEvent + SetCloak del shell.
#ifndef UNICODE
#define UNICODE
#define _UNICODE
#endif
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <dwmapi.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <dcomp.h>
#include <servprov.h>
#include <inspectable.h>
#include <uiautomation.h>
#include <wrl/client.h>
#include <stdio.h>
#include <math.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#pragma comment(lib, "user32")
#pragma comment(lib, "gdi32")
#pragma comment(lib, "shell32")
#pragma comment(lib, "advapi32")
#pragma comment(lib, "ole32")
#pragma comment(lib, "oleaut32")
#pragma comment(lib, "dwmapi")
#pragma comment(lib, "d3d11")
#pragma comment(lib, "dxgi")
#pragma comment(lib, "dcomp")
#pragma comment(lib, "uiautomationcore")

using Microsoft::WRL::ComPtr;

// ---------------------------------------------------------------- interfaces no documentadas
static const IID IID_AppView           = { 0x372E1D3B, 0x38D3, 0x42E4, { 0xA1, 0x5B, 0x8A, 0xB2, 0xB1, 0x78, 0xF5, 0x13 } };
static const IID IID_AppViewCollection = { 0x1841C6D7, 0x4F9D, 0x42C0, { 0xAF, 0x41, 0x87, 0x47, 0x53, 0x8F, 0x10, 0xE5 } };
static const IID IID_AppResolver       = { 0xDE25675A, 0x72DE, 0x44B4, { 0x93, 0x73, 0x05, 0x17, 0x04, 0x50, 0xC1, 0x40 } };
struct IAppView : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE SetFocus() = 0;
    virtual HRESULT STDMETHODCALLTYPE SwitchTo() = 0;
    virtual HRESULT STDMETHODCALLTYPE TryInvokeBack(void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetThumbnailWindow(HWND*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetMonitor(void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetVisibility(int*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetCloak(int type, int flags) = 0;
};
struct IAppViewCollection : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetViews(void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetViewsByZOrder(void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetViewsByAppUserModelId(LPCWSTR, void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetViewForHwnd(HWND, IUnknown**) = 0;
};
struct IAppResolver : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetAppIDForShortcut(void*, LPWSTR*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetAppIDForShortcutObject(void*, LPWSTR*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetAppIDForWindow(HWND, LPWSTR*, BOOL*, BOOL*, BOOL*) = 0;
};
using PFN_SharedThumb = HRESULT(WINAPI*)(HWND, HWND, DWORD, DWM_THUMBNAIL_PROPERTIES*, void*, void**, HTHUMBNAIL*);

// ---------------------------------------------------------------- configuracion
struct Config { int durationMs = 420; int strips = 28; bool enabled = true, nativeOff = true, log = false, hook = true, keep = false; std::set<std::wstring> exclude; };
static Config g_cfg;
static std::wstring g_ini;
static const wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t kStateKey[] = L"Software\\GenieEffect\\Cloaked";

static std::wstring Lower(std::wstring s) { if (!s.empty()) CharLowerBuffW(&s[0], (DWORD)s.size()); return s; }
static void LoadConfig() {
    wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
    g_ini = exe; g_ini = g_ini.substr(0, g_ini.find_last_of(L'\\') + 1) + L"GenieEffect.ini";
    g_cfg.durationMs = std::clamp<int>(GetPrivateProfileIntW(L"genie", L"duration_ms", 420, g_ini.c_str()), 120, 10000);
    g_cfg.strips = std::clamp<int>(GetPrivateProfileIntW(L"genie", L"strips", 28, g_ini.c_str()), 16, 160);
    g_cfg.nativeOff = GetPrivateProfileIntW(L"genie", L"native_off", 1, g_ini.c_str()) != 0;
    g_cfg.hook = GetPrivateProfileIntW(L"genie", L"hook", 1, g_ini.c_str()) != 0;
    g_cfg.keep = GetPrivateProfileIntW(L"genie", L"keep_ready", 0, g_ini.c_str()) != 0;
    g_cfg.log = GetPrivateProfileIntW(L"genie", L"log", 0, g_ini.c_str()) != 0;
    wchar_t b[2048]; GetPrivateProfileStringW(L"genie", L"exclude", L"", b, 2048, g_ini.c_str());
    std::wstring cur;
    for (wchar_t* p = b;; ++p) {
        if (*p == L',' || !*p) {
            while (!cur.empty() && cur.back() == L' ') cur.pop_back();
            if (!cur.empty()) g_cfg.exclude.insert(Lower(cur));
            cur.clear(); if (!*p) break;
        } else if (*p != L' ' || !cur.empty()) cur += *p;
    }
}

static std::wstring ProcessPath(HWND h, bool* wow64 = nullptr) {
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid); std::wstring out;
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t f[1024]; DWORD n = 1024; if (QueryFullProcessImageNameW(p, 0, f, &n)) out = Lower(f);
        if (wow64) { BOOL w = FALSE; IsWow64Process(p, &w); *wow64 = w != FALSE; }
        CloseHandle(p);
    }
    return out;
}
static double NowMs() {
    static LARGE_INTEGER f = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return q; }();
    LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart * 1000.0 / f.QuadPart;
}

// ---------------------------------------------------------------- ocultar la ventana real
class Cloaker {
    ComPtr<IAppViewCollection> views_;
    HRESULT Connect() {
        views_.Reset();
        CLSID shell; CLSIDFromString(L"{C2F03A33-21F5-47FA-B4BB-156362A2F239}", &shell);
        ComPtr<IServiceProvider> sp;
        HRESULT hr = CoCreateInstance(shell, nullptr, CLSCTX_LOCAL_SERVER, IID_IServiceProvider, (void**)sp.GetAddressOf());
        return FAILED(hr) ? hr : sp->QueryService(IID_AppViewCollection, IID_AppViewCollection, (void**)views_.GetAddressOf());
    }
    static void Remember(HWND h, bool on) {   // para recuperar la ventana si el proceso muere a mitad
        wchar_t n[32]; wsprintfW(n, L"%lu", (DWORD)(UINT_PTR)h);
        DWORD v = 1;
        if (on) RegSetKeyValueW(HKEY_CURRENT_USER, kStateKey, n, REG_DWORD, &v, 4);
        else RegDeleteKeyValueW(HKEY_CURRENT_USER, kStateKey, n);
    }
public:
    void Reset() { views_.Reset(); }
    bool Set(HWND h, bool on) {
        if (on) Remember(h, true);
        bool ok = false;
        for (int i = 0; i < 2 && !ok; ++i) {   // si Explorer se reinicio, reconecta una vez
            if (!views_ && FAILED(Connect())) break;
            ComPtr<IUnknown> u; ComPtr<IAppView> v;
            HRESULT hr = views_->GetViewForHwnd(h, u.GetAddressOf());
            if (SUCCEEDED(hr) && u) hr = u->QueryInterface(IID_AppView, (void**)v.GetAddressOf());
            if (SUCCEEDED(hr) && v) hr = v->SetCloak(1, on ? 2 : 0);
            ok = SUCCEEDED(hr) && v;
            if (hr == (HRESULT)0x8002802B) break;   // la ventana no tiene vista: no es un fallo de conexion
            if (!ok) views_.Reset();
        }
        if (on ? !ok : (ok || !IsWindow(h))) Remember(h, false);
        return ok;
    }
    void RecoverOrphans() {
        HKEY k; if (RegOpenKeyExW(HKEY_CURRENT_USER, kStateKey, 0, KEY_READ, &k)) return;
        std::vector<HWND> v; wchar_t n[32];
        for (DWORD i = 0, c = 32; !RegEnumValueW(k, i, n, &c, 0, 0, 0, 0); ++i, c = 32) v.push_back((HWND)(UINT_PTR)wcstoul(n, 0, 10));
        RegCloseKey(k);
        for (HWND h : v) Set(h, false);
    }
};
static Cloaker g_cloak;

// ---------------------------------------------------------------- DLL por hilo, nunca en juegos
static UINT g_msgPre, g_msgCmd, g_msgHello;
class HookManager {
    struct Entry { HHOOK cbt = nullptr, cwp = nullptr; bool live = false; double born = 0; std::string exe; };
    HMODULE dll_ = nullptr; HOOKPROC cbt_ = nullptr, cwp_ = nullptr;
    std::unordered_map<DWORD, Entry> threads_;

    static bool KnownToGameBar(const std::wstring& path) {   // lista de juegos que ya mantiene Windows
        HKEY k; if (RegOpenKeyExW(HKEY_CURRENT_USER, L"System\\GameConfigStore\\Children", 0, KEY_READ, &k)) return false;
        bool hit = false; wchar_t sub[128], exe[1024];
        for (DWORD i = 0, c = 128; !hit && !RegEnumKeyExW(k, i, sub, &c, 0, 0, 0, 0); ++i, c = 128) {
            DWORD n = sizeof exe;
            if (!RegGetValueW(k, sub, L"MatchedExeFullPath", RRF_RT_REG_SZ, nullptr, exe, &n)) hit = Lower(exe) == path;
        }
        RegCloseKey(k); return hit;
    }
    static bool IsGame(const std::wstring& path) {
        for (auto s : { L"\\steamapps\\", L"\\epic games\\", L"\\riot games\\", L"\\xboxgames\\", L"\\battle.net\\", L"\\ea games\\", L"\\ubisoft", L"\\gog", L"\\rockstar games\\", L"\\roblox" })
            if (path.find(s) != std::wstring::npos) return true;
        return KnownToGameBar(path);
    }
public:
    static bool FullScreen(HWND h) {
        RECT r; MONITORINFO mi = {}; mi.cbSize = sizeof mi; GetWindowRect(h, &r); GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi);
        return (GetWindowLongW(h, GWL_STYLE) & WS_CAPTION) != WS_CAPTION && EqualRect(&r, &mi.rcMonitor);   // sin barra de titulo y del tamano del monitor
    }
public:
    bool Init() {
        wchar_t f[MAX_PATH]; GetModuleFileNameW(nullptr, f, MAX_PATH); std::wstring d = f; d = d.substr(0, d.find_last_of(L'\\') + 1) + L"GenieHook.dll";
        dll_ = LoadLibraryW(d.c_str()); if (!dll_) return false;
        cbt_ = (HOOKPROC)(void*)GetProcAddress(dll_, "GenieCbtProc"); cwp_ = (HOOKPROC)(void*)GetProcAddress(dll_, "GenieCwpProc");
        return cbt_ && cwp_;
    }
    void Attach(HWND h) {
        if (!dll_ || !g_cfg.hook || !h || GetAncestor(h, GA_ROOT) != h || !IsWindowVisible(h)) return;
        DWORD pid = 0, tid = GetWindowThreadProcessId(h, &pid);
        if (!tid || pid == GetCurrentProcessId() || threads_.count(tid)) return;
        wchar_t cls[64] = L""; GetClassNameW(h, cls, 64);
        for (auto c : { L"Progman", L"WorkerW", L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"XamlExplorerHostIslandWindow" }) if (!lstrcmpiW(c, cls)) return;
        if (FullScreen(h)) return;                               // se reintenta si deja de estarlo
        Entry e; e.born = NowMs(); bool wow = false; std::wstring path = ProcessPath(h, &wow);
        for (wchar_t c : path.substr(path.find_last_of(L'\\') + 1)) e.exe += (char)c;
        if (!path.empty() && !wow && !IsGame(path) && !g_cfg.exclude.count(path.substr(path.find_last_of(L'\\') + 1))) {
            e.cbt = SetWindowsHookExW(WH_CBT, cbt_, dll_, tid);
            if (e.cbt) e.cwp = SetWindowsHookExW(WH_CALLWNDPROC, cwp_, dll_, tid);
        }
        threads_[tid] = e;
        if (e.cwp) SendNotifyMessageW(h, g_msgCmd, 3, 0);         // responde "Hello" si de verdad se cargo
    }
    void Hello(HWND h) { auto it = threads_.find(GetWindowThreadProcessId(h, nullptr)); if (it != threads_.end()) it->second.live = true; }
    bool Live(HWND h) const { auto it = threads_.find(GetWindowThreadProcessId(h, nullptr)); return it != threads_.end() && it->second.live; }
    bool Pending(HWND h) const { auto it = threads_.find(GetWindowThreadProcessId(h, nullptr)); return it != threads_.end() && it->second.cwp && !it->second.live && NowMs() - it->second.born < 1500; }
    void Prune() {
        for (auto it = threads_.begin(); it != threads_.end();) {
            HANDLE t = OpenThread(SYNCHRONIZE, FALSE, it->first); bool dead = t ? WaitForSingleObject(t, 0) == WAIT_OBJECT_0 : GetLastError() == ERROR_INVALID_PARAMETER;
            if (t) CloseHandle(t);
            if (dead) { if (it->second.cbt) UnhookWindowsHookEx(it->second.cbt); if (it->second.cwp) UnhookWindowsHookEx(it->second.cwp); it = threads_.erase(it); } else ++it;
        }
    }
    void DetachAll() {
        for (auto& t : threads_) { if (t.second.cbt) UnhookWindowsHookEx(t.second.cbt); if (t.second.cwp) UnhookWindowsHookEx(t.second.cwp); PostThreadMessageW(t.first, WM_NULL, 0, 0); }
        threads_.clear();                                        // el mensaje vacio hace que cada app suelte la DLL ya
    }
    void Report() {                                              // con log=1: en que apps entro la DLL
        std::set<std::string> lines;
        for (auto& t : threads_) lines.insert((t.second.live ? "dll      " : t.second.cwp ? "respaldo " : "excluida ") + t.second.exe);
        HANDLE f = CreateFileW((g_ini.substr(0, g_ini.size() - 3) + L"apps.log").c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, 0, nullptr);
        if (f == INVALID_HANDLE_VALUE) return;
        for (auto& l : lines) { std::string o = l + "\r\n"; DWORD n; WriteFile(f, o.data(), (DWORD)o.size(), &n, nullptr); } CloseHandle(f);
    }
};
static HookManager g_hooks;

// ---------------------------------------------------------------- posicion del boton en la barra
class TaskbarLocator {
    struct Button { std::wstring id, name; RECT rc; HMONITOR mon; };
    std::mutex m_; std::condition_variable cv_;
    std::vector<Button> buttons_;
    std::unordered_map<HWND, std::wstring> ids_;
    std::vector<HWND> pending_; bool wake_ = false, stop_ = false;
    std::thread th_;

    static std::vector<Button> Scan(IUIAutomation* uia) {
        std::vector<Button> out;
        ComPtr<IUIAutomationCacheRequest> cr; uia->CreateCacheRequest(cr.GetAddressOf());
        if (!cr) return out;
        cr->AddProperty(UIA_BoundingRectanglePropertyId); cr->AddProperty(UIA_AutomationIdPropertyId); cr->AddProperty(UIA_NamePropertyId);
        VARIANT v; VariantInit(&v); v.vt = VT_BSTR; v.bstrVal = SysAllocString(L"Taskbar.TaskListButtonAutomationPeer");
        ComPtr<IUIAutomationCondition> cond; uia->CreatePropertyCondition(UIA_ClassNamePropertyId, v, cond.GetAddressOf()); VariantClear(&v);
        std::vector<HWND> bars;
        if (HWND t = FindWindowW(L"Shell_TrayWnd", nullptr)) bars.push_back(t);
        for (HWND t = nullptr; (t = FindWindowExW(nullptr, t, L"Shell_SecondaryTrayWnd", nullptr));) bars.push_back(t);
        for (HWND bar : bars) {
            ComPtr<IUIAutomationElement> root; ComPtr<IUIAutomationElementArray> arr;
            if (FAILED(uia->ElementFromHandle(bar, root.GetAddressOf())) || !root) continue;
            if (FAILED(root->FindAllBuildCache(TreeScope_Descendants, cond.Get(), cr.Get(), arr.GetAddressOf())) || !arr) continue;
            int n = 0; arr->get_Length(&n);
            for (int i = 0; i < n; ++i) {
                ComPtr<IUIAutomationElement> e; if (FAILED(arr->GetElement(i, e.GetAddressOf()))) continue;
                Button b{}; BSTR s = nullptr;
                e->get_CachedBoundingRectangle(&b.rc);
                if (SUCCEEDED(e->get_CachedAutomationId(&s)) && s) { b.id = Lower(s); SysFreeString(s); }
                s = nullptr;
                if (SUCCEEDED(e->get_CachedName(&s)) && s) { b.name = s; SysFreeString(s); }
                if (b.id.rfind(L"appid: ", 0) == 0) b.id = b.id.substr(7);
                b.mon = MonitorFromWindow(bar, MONITOR_DEFAULTTOPRIMARY);
                if (b.rc.right > b.rc.left) out.push_back(std::move(b));
            }
        }
        return out;
    }
    void Run() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        {
            ComPtr<IUIAutomation> uia; CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_IUIAutomation, (void**)uia.GetAddressOf());
            CLSID rc; CLSIDFromString(L"{660B90C8-73A9-4B58-8CAE-355B7F55341B}", &rc);
            ComPtr<IAppResolver> res; CoCreateInstance(rc, nullptr, CLSCTX_INPROC_SERVER, IID_AppResolver, (void**)res.GetAddressOf());
            for (;;) {
                std::vector<HWND> todo;
                { std::unique_lock<std::mutex> l(m_); cv_.wait(l, [&] { return wake_ || stop_; }); if (stop_) break; wake_ = false; todo.swap(pending_); }
                for (HWND h : todo) {
                    if (!res) break;
                    LPWSTR s = nullptr; BOOL a = 0, b = 0, c = 0;
                    if (SUCCEEDED(res->GetAppIDForWindow(h, &s, &a, &b, &c)) && s) { std::lock_guard<std::mutex> l(m_); ids_[h] = Lower(s); CoTaskMemFree(s); }
                }
                // Dos lecturas: la barra centrada se desplaza con animacion al abrir o cerrar apps.
                for (int pass = 0; pass < 2 && uia; ++pass) {
                    if (pass) { std::unique_lock<std::mutex> l(m_); cv_.wait_for(l, std::chrono::milliseconds(500), [&] { return stop_; }); if (stop_) break; }
                    auto b = Scan(uia.Get());
                    if (!b.empty()) { std::lock_guard<std::mutex> l(m_); buttons_.swap(b); }
                }
                std::lock_guard<std::mutex> l(m_);
                for (auto it = ids_.begin(); it != ids_.end();) it = IsWindow(it->first) ? std::next(it) : ids_.erase(it);
            }
        }
        CoUninitialize();
    }
public:
    void Start() { th_ = std::thread([this] { Run(); }); }
    void Stop() { { std::lock_guard<std::mutex> l(m_); stop_ = true; } cv_.notify_all(); if (th_.joinable()) th_.join(); }
    void Refresh(HWND h) { { std::lock_guard<std::mutex> l(m_); if (h) pending_.push_back(h); wake_ = true; } cv_.notify_all(); }
    RECT Target(HWND h, HMONITOR mon) {
        wchar_t title[256] = L""; InternalGetWindowText(h, title, 256);
        POINT cur; GetCursorPos(&cur);
        std::lock_guard<std::mutex> l(m_);
        auto it = ids_.find(h);
        const Button* best = nullptr; int bestScore = -1;
        for (auto& b : buttons_) {
            bool same = it != ids_.end() && b.id == it->second;
            bool titled = title[0] && b.name.rfind(title, 0) == 0;
            bool under = PtInRect(&b.rc, cur);
            if (!same && !titled && !under) continue;
            int score = same * 8 + titled * 2 + under * 4 + (b.mon == mon);
            if (score > bestScore) { bestScore = score; best = &b; }
        }
        if (best) return best->rc;
        MONITORINFO mi = {}; mi.cbSize = sizeof mi; GetMonitorInfoW(mon, &mi);
        LONG cx = (mi.rcMonitor.left + mi.rcMonitor.right) / 2;
        return RECT{ cx - 30, mi.rcMonitor.bottom - 60, cx + 30, mi.rcMonitor.bottom };
    }
};
static TaskbarLocator g_bar;

// ---------------------------------------------------------------- animacion
struct Strip { ComPtr<IDCompositionVisual2> holder, clip, thumb;   // efecto 3D > recorte > miniatura
    ComPtr<IDCompositionMatrixTransform3D> mtx; HTHUMBNAIL id = nullptr; };
struct Anim {
    HWND hwnd = nullptr; bool restoring = false, cloaked = false, inproc = false;
    double p = 0, last = 0, duration = 420;   // p: 0 = ventana completa, 1 = dentro del icono
    int linger = 0, frames = 0, recloaks = 0, lastPeek = -1; double shown = 0, begun = 0, setup = 0, worst = 0;
    RECT from{}, to{}; SIZE src{};
    ComPtr<IDCompositionVisual2> root; std::vector<Strip> strips;
};
static double g_vsyncMs = 1000.0 / 60, g_maxFlush, g_maxTick, g_maxMsg; static UINT g_maxMsgId;   // medidas para log=1
static float Smooth(float t) { t = std::clamp(t, 0.f, 1.f); return t * t * (3 - 2 * t); }

class Engine {
    HWND overlay_ = nullptr; POINT org_{};
    ComPtr<ID3D11Device> d3d_; ComPtr<IDCompositionDesktopDevice> dc_; ComPtr<IDCompositionTarget> target_; ComPtr<IDCompositionVisual2> root_;
    PFN_SharedThumb shared_ = nullptr;
    std::vector<std::unique_ptr<Anim>> anims_;
    std::unordered_map<HWND, RECT> bounds_;
    std::set<HWND> muted_;

    void Mute(HWND h) {   // desactiva la transicion nativa de DWM solo en esta ventana
        BOOL on = TRUE; if (!muted_.count(h) && SUCCEEDED(DwmSetWindowAttribute(h, DWMWA_TRANSITIONS_FORCEDISABLED, &on, sizeof on))) muted_.insert(h);
    }

    static bool FrameBounds(HWND h, RECT* r) { return SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, r, sizeof *r)) && r->right > r->left; }
    RECT RestoredBounds(HWND h, SIZE src) {
        auto it = bounds_.find(h); if (it != bounds_.end()) return it->second;
        WINDOWPLACEMENT wp = {}; wp.length = sizeof wp; GetWindowPlacement(h, &wp);
        RECT r = wp.rcNormalPosition;
        if (wp.flags & WPF_RESTORETOMAXIMIZED) { MONITORINFO mi = {}; mi.cbSize = sizeof mi; GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &mi); return mi.rcWork; }
        LONG in = std::max<LONG>(0, (r.right - r.left - src.cx) / 2);   // borde invisible de redimension
        return RECT{ r.left + in, r.top, r.right - in, r.bottom - in };
    }
    void Layout(Anim& a) {
        const float L = (float)a.from.left, T = (float)a.from.top, R = (float)a.from.right, B = (float)a.from.bottom;
        const float tl = (float)a.to.left, tr = (float)a.to.right;
        const float ty = std::max((a.to.top + a.to.bottom) * 0.5f, T + 40);
        const float p = (float)a.p;
        const float bend = Smooth(p / 0.42f);                       // 1) la base se estira hacia el icono
        const float slide = powf(std::clamp((p - 0.16f) / 0.84f, 0.f, 1.f), 1.9f);   // 2) cae acelerando; al volver sale rapido y frena
        const float top = T + (ty - T) * slide, bot = B + (ty - B) * bend;
        auto edge = [&](float y, float a0, float a1) { return a0 + (a1 - a0) * Smooth((y - T) / (ty - T)) * bend; };
        const int n = (int)a.strips.size(); const float w = (float)a.src.cx, h = (float)a.src.cy;
        const float ox = (float)org_.x, oy = (float)org_.y;
        for (int i = 0; i < n; ++i) {
            const float s0 = h * i / n, sh = h / n;
            const float y0 = top + (bot - top) * i / n, y1 = std::max(top + (bot - top) * (i + 1) / n, y0 + 0.02f);
            const float l0 = edge(y0, L, tl), r0 = edge(y0, R, tr), l1 = edge(y1, L, tl), r1 = edge(y1, R, tr);
            // Homografia rectangulo -> trapecio: los bordes de franjas vecinas coinciden exactamente.
            const float D = (r0 - l0) / std::max(r1 - l1, 1.f);
            const float A = (r0 - l0) / w, G = (D - 1) / sh, Bx = ((l1 - ox) * D - (l0 - ox)) / sh, E = ((y1 - oy) * D - (y0 - oy)) / sh;
            D3DMATRIX m = {};
            m._11 = A; m._21 = Bx; m._41 = (l0 - ox) - Bx * s0;     // origen local desplazado a s0
            m._22 = E; m._42 = (y0 - oy) - E * s0;
            m._24 = G; m._44 = 1 - G * s0; m._33 = 1;
            a.strips[i].mtx->SetMatrix(m);
            const float over = i + 1 < n ? std::min(1.5f * sh / (y1 - y0), sh * 2) : 0;   // solape contra costuras
            D2D_RECT_F clip = { 0, s0, w, std::min(h, s0 + sh + over) };
            a.strips[i].clip->SetClip(clip);
        }
    }
    bool Build(Anim& a) {
        HTHUMBNAIL q = nullptr;
        if (FAILED(DwmRegisterThumbnail(overlay_, a.hwnd, &q))) return false;
        DwmQueryThumbnailSourceSize(q, &a.src); DwmUnregisterThumbnail(q);
        if (a.src.cx < 60 || a.src.cy < 40) return false;
        if (FAILED(dc_->CreateVisual(a.root.GetAddressOf()))) return false;
        a.root->SetBorderMode(DCOMPOSITION_BORDER_MODE_SOFT);
        a.root->SetBitmapInterpolationMode(DCOMPOSITION_BITMAP_INTERPOLATION_MODE_LINEAR);
        a.strips.resize(g_cfg.strips);
        for (auto& s : a.strips) {
            DWM_THUMBNAIL_PROPERTIES p = {};
            p.dwFlags = DWM_TNP_VISIBLE | DWM_TNP_RECTDESTINATION | DWM_TNP_RECTSOURCE | DWM_TNP_OPACITY | 0x4000000 /*ENABLE3D*/;
            p.fVisible = TRUE; p.opacity = 255; p.rcSource = p.rcDestination = RECT{ 0, 0, a.src.cx, a.src.cy };
            void* v = nullptr;
            if (FAILED(shared_(overlay_, a.hwnd, 2, &p, dc_.Get(), &v, &s.id)) || !v) return false;
            HRESULT hr = ((IUnknown*)v)->QueryInterface(__uuidof(IDCompositionVisual2), (void**)s.thumb.GetAddressOf());
            ((IUnknown*)v)->Release();
            if (FAILED(hr) || FAILED(dc_->CreateVisual(s.holder.GetAddressOf())) || FAILED(dc_->CreateVisual(s.clip.GetAddressOf())) || FAILED(dc_->CreateMatrixTransform3D(s.mtx.GetAddressOf()))) return false;
            s.holder->SetEffect(s.mtx.Get()); s.holder->AddVisual(s.clip.Get(), TRUE, nullptr); s.clip->AddVisual(s.thumb.Get(), TRUE, nullptr);
            a.root->AddVisual(s.holder.Get(), FALSE, a.strips.data() == &s ? nullptr : (&s - 1)->holder.Get());   // debajo de la anterior
        }
        return true;
    }
    static void Log(const Anim& a) {
        if (!g_cfg.log) return;
        wchar_t l[260]; swprintf(l, 260, L"%ls via=%ls preparar=%.1fms total=%.0fms fotogramas=%d peor=%.1fms reocultar=%d espera_dwm=%.0f calculo=%.0f mensajes=%.0f(%u)\r\n", a.restoring ? L"restaurar" : L"minimizar", a.inproc ? L"dll" : L"respaldo", a.setup, NowMs() - a.begun, a.frames, a.worst, a.recloaks, g_maxFlush, g_maxTick, g_maxMsg, g_maxMsgId); g_maxFlush = g_maxTick = g_maxMsg = 0;
        std::string o; for (wchar_t* c = l; *c; ++c) o += (char)*c;
        HANDLE f = CreateFileW((g_ini.substr(0, g_ini.size() - 3) + L"log").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, 0, nullptr);
        if (f != INVALID_HANDLE_VALUE) { DWORD n; WriteFile(f, o.data(), (DWORD)o.size(), &n, nullptr); CloseHandle(f); }
    }
    void Free(Anim& a) {
        if (a.root) root_->RemoveVisual(a.root.Get());
        for (auto& s : a.strips) if (s.id) DwmUnregisterThumbnail(s.id);
        a.strips.clear();
    }
    void ShowOverlay() {
        DWM_TIMING_INFO ti = {}; ti.cbSize = sizeof ti; if (SUCCEEDED(DwmGetCompositionTimingInfo(nullptr, &ti)) && ti.qpcRefreshPeriod) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_vsyncMs = std::clamp(ti.qpcRefreshPeriod * 1000.0 / f.QuadPart, 2.0, 40.0); }
        org_ = { GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN) };
        HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);         // justo detras de la barra de tareas
        SetWindowPos(overlay_, tray && (GetWindowLongW(tray, GWL_EXSTYLE) & WS_EX_TOPMOST) ? tray : HWND_TOPMOST, org_.x, org_.y,
            GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN), SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    static bool Excluded(HWND h) {
        QUERY_USER_NOTIFICATION_STATE st; if (SUCCEEDED(SHQueryUserNotificationState(&st)) && st == QUNS_RUNNING_D3D_FULL_SCREEN) return true;
        if (g_cfg.exclude.empty()) return false;
        std::wstring p = ProcessPath(h); return g_cfg.exclude.count(p.substr(p.find_last_of(L'\\') + 1)) > 0;
    }
public:
    bool Init(HINSTANCE hi) {
        shared_ = (PFN_SharedThumb)(void*)GetProcAddress(GetModuleHandleW(L"dwmapi"), (LPCSTR)147);
        if (!shared_) return false;
        ComPtr<IDXGIDevice> dx;
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, d3d_.GetAddressOf(), nullptr, nullptr))) return false;
        if (FAILED(d3d_->QueryInterface(__uuidof(IDXGIDevice), (void**)dx.GetAddressOf()))) return false;
        if (FAILED(DCompositionCreateDevice3(dx.Get(), __uuidof(IDCompositionDesktopDevice), (void**)dc_.GetAddressOf()))) return false;
        WNDCLASSW wc = {}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = hi; wc.lpszClassName = L"GenieEffectOverlay"; RegisterClassW(&wc);
        overlay_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOREDIRECTIONBITMAP | WS_EX_TRANSPARENT | WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, hi, nullptr);
        if (!overlay_ || FAILED(dc_->CreateTargetForHwnd(overlay_, TRUE, target_.GetAddressOf()))) return false;
        dc_->CreateVisual(root_.GetAddressOf()); target_->SetRoot(root_.Get()); return SUCCEEDED(dc_->Commit());
    }
    void KeepReady(bool fullscreen) {   // opcional (keep_ready=1): capa vacia siempre lista; en las pruebas apenas ahorro tiempo
        if (!g_cfg.keep || Active()) return;
        if (fullscreen || !g_cfg.enabled) { if (IsWindowVisible(overlay_)) ShowWindow(overlay_, SW_HIDE); }
        else if (!IsWindowVisible(overlay_)) ShowOverlay();
    }
    bool Active() const { return !anims_.empty(); }
    bool Animating(HWND h) const { for (auto& a : anims_) if (a->hwnd == h) return true; return false; }
    void Track(HWND h) {   // recuerda la posicion (incluye ventanas acopladas con Snap)
        RECT r; if (h && !IsIconic(h) && IsWindowVisible(h) && !Animating(h) && FrameBounds(h, &r)) { bounds_[h] = r; if (g_cfg.nativeOff && g_cfg.enabled && !g_hooks.Live(h) && !g_hooks.Pending(h)) Mute(h); }
    }
    void Unmute(HWND h) {   // con native_off=0 devuelve maximizar y cerrar nativos tras restaurar
        BOOL off = FALSE; if (!g_cfg.nativeOff && !IsIconic(h) && muted_.erase(h)) DwmSetWindowAttribute(h, DWMWA_TRANSITIONS_FORCEDISABLED, &off, sizeof off);
    }
    void MuteMinimized(HWND h) { if (IsIconic(h) && g_cfg.enabled && !g_hooks.Live(h) && !g_hooks.Pending(h)) Mute(h); }
    void ForceUnmute(HWND h) { BOOL off = FALSE; if (muted_.erase(h)) DwmSetWindowAttribute(h, DWMWA_TRANSITIONS_FORCEDISABLED, &off, sizeof off); }
    void UnmuteAll() { BOOL off = FALSE; for (HWND h : muted_) DwmSetWindowAttribute(h, DWMWA_TRANSITIONS_FORCEDISABLED, &off, sizeof off); muted_.clear(); }
    void Prune() { for (auto it = muted_.begin(); it != muted_.end();) it = IsWindow(*it) ? std::next(it) : muted_.erase(it); for (auto it = bounds_.begin(); it != bounds_.end();) it = IsWindow(it->first) ? std::next(it) : bounds_.erase(it); }
    // Llamado por GenieHook.dll con la app en pausa: op 1 = va a minimizar, 2 = va a restaurar. 0 = que Windows haga lo de siempre.
    LRESULT Pre(HWND h, int op) {
        for (auto& a : anims_) if (a->hwnd == h) { if (!a->inproc) return 0; a->restoring = op == 2; a->linger = 0; return 1; }
        if (!g_cfg.enabled || anims_.size() >= 6 || !g_hooks.Live(h) || Excluded(h)) return 0;
        int c = 0; DwmGetWindowAttribute(h, DWMWA_CLOAKED, &c, sizeof c); if (c) return 0;
        const double t0 = NowMs();
        auto a = std::make_unique<Anim>(); a->hwnd = h; a->inproc = true; a->restoring = op == 2; a->p = op == 2 ? 1 : 0;
        a->duration = g_cfg.durationMs * ((GetAsyncKeyState(VK_SHIFT) & 0x8000) ? 6.0 : 1.0);
        if (!Build(*a)) { Free(*a); return 0; }
        if (op == 2 || !FrameBounds(h, &a->from)) a->from = RestoredBounds(h, a->src);
        else bounds_[h] = a->from;
        a->to = g_bar.Target(h, MonitorFromRect(&a->from, MONITOR_DEFAULTTONEAREST));
        ShowOverlay(); Layout(*a);
        root_->AddVisual(a->root.Get(), TRUE, nullptr); dc_->Commit();
        if (op == 1) { DwmFlush(); DwmFlush(); }                    // la copia ya se ve ANTES de que desaparezca la real
        a->last = a->begun = NowMs(); a->setup = a->begun - t0; anims_.push_back(std::move(a));
        PostThreadMessageW(GetCurrentThreadId(), WM_NULL, 0, 0);    // GetMessage atiende esta llamada por dentro y seguiria dormido
        return 1;
    }
    void Start(HWND h, bool restoring) {
        for (auto& a : anims_) if (a->hwnd == h) { if (!a->inproc) { a->restoring = restoring; a->linger = 0; } return; }   // invierte sin saltos
        if (g_hooks.Live(h)) return;                                // de esta ventana ya se encarga Pre()
        if (!g_cfg.enabled || anims_.size() >= 6 || GetAncestor(h, GA_ROOT) != h || Excluded(h)) return;
        int c = 0; DwmGetWindowAttribute(h, DWMWA_CLOAKED, &c, sizeof c); if (c) return;
        const double t0 = NowMs();
        Mute(h);
        auto a = std::make_unique<Anim>(); a->hwnd = h; a->restoring = restoring; a->p = restoring ? 1 : 0;
        a->duration = g_cfg.durationMs * ((GetAsyncKeyState(VK_SHIFT) & 0x8000) ? 6.0 : 1.0);           // Mayus = camara lenta
        if (restoring && !(a->cloaked = g_cloak.Set(h, true))) { Unmute(h); return; }
        if (!Build(*a)) { Free(*a); if (a->cloaked) g_cloak.Set(h, false); Unmute(h); return; }
        if (!restoring || !FrameBounds(h, &a->from)) a->from = RestoredBounds(h, a->src);
        a->to = g_bar.Target(h, MonitorFromRect(&a->from, MONITOR_DEFAULTTONEAREST));
        ShowOverlay(); Layout(*a);
        root_->AddVisual(a->root.Get(), TRUE, nullptr); dc_->Commit();
        if (!restoring) a->cloaked = g_cloak.Set(h, true);          // tapa la animacion nativa
        a->last = a->begun = NowMs(); a->setup = a->begun - t0; anims_.push_back(std::move(a));
        PostThreadMessageW(GetCurrentThreadId(), WM_NULL, 0, 0);    // GetMessage atiende esta llamada por dentro y seguiria dormido
    }
    void Tick() {
        for (auto it = anims_.begin(); it != anims_.end();) {
            Anim& a = **it; double t = NowMs(), dt = std::min(t - a.last, 2.2 * g_vsyncMs); a.worst = std::max(a.worst, t - a.last); a.frames++; a.last = t;
            bool gone = !IsWindow(a.hwnd);
            a.p = std::clamp(a.p + (a.restoring ? -dt : dt) / a.duration, 0.0, 1.0);
            bool done = a.restoring ? a.p <= 0 : a.p >= 1;
            if (a.inproc && a.restoring && !gone && !IsIconic(a.hwnd)) { RECT r; if (FrameBounds(a.hwnd, &r)) a.from = r; }   // posicion real ya restaurada
            if (a.restoring && a.cloaked && !done && !gone && a.recloaks < 30) {
                // Al activarse, el shell puede volver a mostrar la ventana: se oculta de nuevo.
                int c = 0; DwmGetWindowAttribute(a.hwnd, DWMWA_CLOAKED, &c, sizeof c);
                if (!c) { a.recloaks++; a.lastPeek = a.frames; g_cloak.Set(a.hwnd, true); }
            }
            if (!gone) Layout(a);
            if (done && a.inproc && a.restoring && !gone) {         // la real aparece DEBAJO de la copia; se espera a DWM
                if (a.linger == 0) { SendNotifyMessageW(a.hwnd, g_msgCmd, 1, 0); a.linger = 1; a.shown = t; ++it; continue; }
                int c = 0; DwmGetWindowAttribute(a.hwnd, DWMWA_CLOAKED, &c, sizeof c);
                if (c && t - a.shown < 5000) { ++it; continue; }
                if (a.linger++ < 4) { ++it; continue; }
            }
            if (done && !a.inproc && a.restoring && !gone && a.linger < 3) {     // muestra la real y retira la copia despues
                if (a.linger++ == 0 && a.cloaked) { g_cloak.Set(a.hwnd, false); a.cloaked = false; }
                ++it; continue;
            }
            if (!a.inproc && !a.restoring && !a.cloaked && !done && !gone) a.cloaked = g_cloak.Set(a.hwnd, true);
            if (done || gone) { HWND h = a.hwnd; Log(a); bool c = a.cloaked, in = a.inproc; Free(a); it = anims_.erase(it); if (in && !gone) { SendNotifyMessageW(h, g_msgCmd, 1, 0); SendNotifyMessageW(h, g_msgCmd, 2, 0); } if (c) g_cloak.Set(h, false); Unmute(h); if (!gone) Track(h); }
            else ++it;
        }
        dc_->Commit();
        if (anims_.empty() && !g_cfg.keep) ShowWindow(overlay_, SW_HIDE);
    }
    void FinishAll() {
        for (auto& a : anims_) {
            Free(*a); if (a->cloaked) g_cloak.Set(a->hwnd, false); Unmute(a->hwnd);
            if (a->inproc) for (WPARAM k : { 1, 2 }) SendMessageTimeoutW(a->hwnd, g_msgCmd, k, 0, SMTO_ABORTIFHUNG, 200, nullptr);
        }
        anims_.clear(); if (dc_) dc_->Commit(); if (overlay_) ShowWindow(overlay_, SW_HIDE);
    }
};
static Engine g_engine;

// ---------------------------------------------------------------- eventos y bandeja
static void CALLBACK OnEvent(HWINEVENTHOOK, DWORD ev, HWND h, LONG obj, LONG, DWORD, DWORD) {
    if (!h || obj != OBJID_WINDOW) return;
    switch (ev) {
    case EVENT_SYSTEM_MINIMIZESTART: g_engine.Start(h, false); g_bar.Refresh(h); break;
    case EVENT_SYSTEM_MINIMIZEEND:   g_engine.Start(h, true);  g_bar.Refresh(h); break;
    case EVENT_SYSTEM_FOREGROUND:    g_hooks.Attach(h); g_engine.Track(h); g_bar.Refresh(h); break;
    case EVENT_SYSTEM_MOVESIZEEND:   g_engine.Track(h); break;
    }
}
static BOOL CALLBACK SeedWindow(HWND h, LPARAM) {
    if (IsWindowVisible(h) && !GetWindow(h, GW_OWNER) && GetWindowTextLengthW(h)) { g_hooks.Attach(h); g_engine.Track(h); g_engine.MuteMinimized(h); g_bar.Refresh(h); }
    return TRUE;
}
enum { WM_TRAY = WM_APP + 1, ID_ENABLE = 1, ID_FAST, ID_NORMAL, ID_SLOW, ID_AUTORUN, ID_EXIT, TIMER_TRACK = 1 };
static UINT g_taskbarCreated; static NOTIFYICONDATAW g_nid = {};

static HICON MakeIcon() {
    const int S = 32; BITMAPINFO bi = {}; bi.bmiHeader.biSize = 40; bi.bmiHeader.biWidth = S; bi.bmiHeader.biHeight = -S; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    DWORD* px = nullptr; HDC d = GetDC(nullptr);
    HBITMAP c = CreateDIBSection(d, &bi, 0, (void**)&px, nullptr, 0), m = CreateBitmap(S, S, 1, 1, nullptr); ReleaseDC(nullptr, d);
    for (int y = 0; y < S; ++y) for (int x = 0; x < S; ++x) {
        float e = Smooth((y - 3) / 26.f), l = 2 + 11 * e, r = 30 - 5 * e; bool in = y >= 3 && y < 30 && x >= l && x < r;
        px[y * S + x] = in ? (y < 8 ? 0xFFFFFFFF : 0xFF3B82F6 + ((DWORD)(y * 3) << 16)) : 0;
    }
    ICONINFO ii = { TRUE, 0, 0, m, c }; HICON i = CreateIconIndirect(&ii); DeleteObject(c); DeleteObject(m); return i;
}
static bool Autorun() { return !RegGetValueW(HKEY_CURRENT_USER, kRunKey, L"GenieEffect", RRF_RT_REG_SZ, nullptr, nullptr, nullptr); }
static void SetAutorun(bool on) {
    if (!on) { RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, L"GenieEffect"); return; }
    wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH); std::wstring v = L"\"" + std::wstring(exe) + L"\"";
    RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, L"GenieEffect", REG_SZ, v.c_str(), (DWORD)(v.size() + 1) * 2);
}
static void SetSpeed(int ms) { g_cfg.durationMs = ms; WritePrivateProfileStringW(L"genie", L"duration_ms", std::to_wstring(ms).c_str(), g_ini.c_str()); }

static LRESULT CALLBACK MainProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (g_taskbarCreated && m == g_taskbarCreated) { g_cloak.Reset(); Shell_NotifyIconW(NIM_ADD, &g_nid); g_bar.Refresh(nullptr); return 0; }
    if (g_msgPre && m == g_msgPre) return g_engine.Pre((HWND)l, (int)w);
    if (g_msgHello && m == g_msgHello) { g_hooks.Hello((HWND)l); g_engine.ForceUnmute((HWND)l); return 0; }
    switch (m) {
    case WM_TIMER: { static int n; HWND f = GetForegroundWindow(); g_hooks.Attach(f); g_engine.Track(f); g_engine.KeepReady(f && f != GetShellWindow() && HookManager::FullScreen(f)); if (n == 8 && g_cfg.log) g_hooks.Report(); if (++n % 240 == 0) { g_engine.Prune(); g_hooks.Prune(); } return 0; }
    case WM_TRAY:
        if (LOWORD(l) == WM_RBUTTONUP || LOWORD(l) == WM_LBUTTONUP) {
            HMENU k = CreatePopupMenu(); auto add = [&](UINT id, const wchar_t* s, bool on) { AppendMenuW(k, MF_STRING | (on ? MF_CHECKED : 0), id, s); };
            add(ID_ENABLE, L"Efecto activado", g_cfg.enabled); AppendMenuW(k, MF_SEPARATOR, 0, nullptr);
            add(ID_FAST, L"R\u00E1pido (300 ms)", g_cfg.durationMs == 300); add(ID_NORMAL, L"Normal (420 ms)", g_cfg.durationMs == 420); add(ID_SLOW, L"Lento (800 ms)", g_cfg.durationMs == 800);
            AppendMenuW(k, MF_SEPARATOR, 0, nullptr); add(ID_AUTORUN, L"Iniciar con Windows", Autorun()); add(ID_EXIT, L"Salir", false);
            POINT p; GetCursorPos(&p); SetForegroundWindow(h); TrackPopupMenu(k, TPM_RIGHTBUTTON, p.x, p.y, 0, h, nullptr); DestroyMenu(k);
        }
        return 0;
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case ID_ENABLE: g_cfg.enabled = !g_cfg.enabled; if (g_cfg.enabled) EnumWindows(SeedWindow, 0); else g_engine.UnmuteAll(); break;
        case ID_FAST: SetSpeed(300); break;
        case ID_NORMAL: SetSpeed(420); break;
        case ID_SLOW: SetSpeed(800); break;
        case ID_AUTORUN: SetAutorun(!Autorun()); break;
        case ID_EXIT: DestroyWindow(h); break;
        }
        return 0;
    case WM_ENDSESSION: if (w) { g_engine.FinishAll(); g_engine.UnmuteAll(); } return 0;
    case WM_DESTROY: g_engine.FinishAll(); Shell_NotifyIconW(NIM_DELETE, &g_nid); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, LPWSTR, int) {
    HANDLE once = CreateMutexW(nullptr, TRUE, L"Local\\GenieEffectSingleton");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);   // MTA: las llamadas al shell no reentran en los eventos
    LoadConfig(); g_cloak.RecoverOrphans();
    if (!g_engine.Init(hi)) { MessageBoxW(nullptr, L"Esta versi\u00F3n de Windows no expone las funciones de DWM que necesita el efecto.", L"GenieEffect", MB_ICONERROR); return 1; }
    g_msgPre = RegisterWindowMessageW(L"GenieEffect.Pre"); g_msgCmd = RegisterWindowMessageW(L"GenieEffect.Cmd"); g_msgHello = RegisterWindowMessageW(L"GenieEffect.Hello");
    g_hooks.Init(); g_bar.Start();

    WNDCLASSW wc = {}; wc.lpfnWndProc = MainProc; wc.hInstance = hi; wc.lpszClassName = L"GenieEffectMain"; RegisterClassW(&wc);
    HWND main = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"GenieEffect", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, hi, nullptr);
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    g_nid.cbSize = sizeof g_nid; g_nid.hWnd = main; g_nid.uID = 1; g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP; g_nid.uCallbackMessage = WM_TRAY; g_nid.hIcon = MakeIcon(); lstrcpynW(g_nid.szTip, L"GenieEffect", 64);
    Shell_NotifyIconW(NIM_ADD, &g_nid);
    ChangeWindowMessageFilterEx(main, g_msgPre, MSGFLT_ALLOW, nullptr); ChangeWindowMessageFilterEx(main, g_msgHello, MSGFLT_ALLOW, nullptr);
    EnumWindows(SeedWindow, 0);
    SetTimer(main, TIMER_TRACK, 250, nullptr);

    const DWORD fl = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
    HWINEVENTHOOK k[] = { SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, nullptr, OnEvent, 0, 0, fl),
        SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, OnEvent, 0, 0, fl),
        SetWinEventHook(EVENT_SYSTEM_MOVESIZEEND, EVENT_SYSTEM_MOVESIZEEND, nullptr, OnEvent, 0, 0, fl) };
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);

    MSG msg; bool run = true;
    while (run) {
        if (!g_engine.Active()) { if (GetMessageW(&msg, nullptr, 0, 0) <= 0) break; TranslateMessage(&msg); DispatchMessageW(&msg); continue; }
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { if (msg.message == WM_QUIT) { run = false; break; } double b = NowMs(); TranslateMessage(&msg); DispatchMessageW(&msg); b = NowMs() - b; if (b > g_maxMsg) { g_maxMsg = b; g_maxMsgId = msg.message; } }
        if (run && g_engine.Active()) { double b = NowMs(); g_engine.Tick(); double c = NowMs(); DwmFlush(); g_maxTick = std::max(g_maxTick, c - b); g_maxFlush = std::max(g_maxFlush, NowMs() - c); }
    }
    for (auto x : k) UnhookWinEvent(x);
    g_engine.FinishAll(); g_engine.UnmuteAll(); g_hooks.DetachAll(); g_bar.Stop(); CloseHandle(once);
    ExitProcess(0);
}
