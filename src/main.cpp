// GenieEffect.exe
// Efecto "genio" de macOS al minimizar y restaurar ventanas en Windows 11.
// Licencia MIT. Ver LICENSE. El README explica la arquitectura con diagramas.
//
// La idea en pocas palabras
//   1. Una app va a minimizar o restaurar una ventana y nos enteramos (HookManager y GenieHook.dll).
//   2. Pedimos a DWM una copia viva de esa ventana, sin capturar la pantalla (Engine::Build).
//   3. La cortamos en franjas horizontales y deformamos cada una para formar el embudo (Engine::Layout).
//   4. La dibujamos en una capa transparente que cubre el escritorio y queda justo detrás de la barra de tareas.
//   5. La ventana real cambia de estado escondida debajo de la copia, sin que se note.
//
// Hay dos caminos para el paso 1
//   Principal: GenieHook.dll avisa ANTES del cambio y la app espera (Engine::Pre). Sin flash.
//   Respaldo:  Windows avisa DESPUÉS (Engine::Start). Lo usan los juegos y las apps de 32 bits, elevadas o que bloquean
//              ganchos. Puede verse algún fotograma suelto.
//
// Hilos
//   Principal: mensajes, eventos y animación. Todo lo que toca DirectComposition ocurre aquí.
//   Barra:     TaskbarLocator busca los botones con UI Automation, que es lento, sin frenar la animación.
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

// ================================================================================================
// Interfaces no documentadas
//
// Salen de la ingeniería inversa de la comunidad. El orden de los métodos es la interfaz: si una versión nueva de
// Windows inserta uno en medio, llamaremos al método equivocado. Si algo deja de funcionar tras una actualización,
// empieza por aquí.
// ================================================================================================
static const IID IID_AppView = {0x372E1D3B, 0x38D3, 0x42E4, {0xA1, 0x5B, 0x8A, 0xB2, 0xB1, 0x78, 0xF5, 0x13}};
static const IID IID_AppViewCollection = {0x1841C6D7, 0x4F9D, 0x42C0, {0xAF, 0x41, 0x87, 0x47, 0x53, 0x8F, 0x10, 0xE5}};
static const IID IID_AppResolver = {0xDE25675A, 0x72DE, 0x44B4, {0x93, 0x73, 0x05, 0x17, 0x04, 0x50, 0xC1, 0x40}};

// La "vista" que el shell guarda de cada ventana. Solo usamos SetCloak; los demás están para que cuadre el orden.
struct IAppView : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE SetFocus() = 0;
    virtual HRESULT STDMETHODCALLTYPE SwitchTo() = 0;
    virtual HRESULT STDMETHODCALLTYPE TryInvokeBack(void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetThumbnailWindow(HWND*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetMonitor(void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetVisibility(int*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetCloak(int type, int flags) = 0;
};

// Permite obtener la vista a partir de un HWND.
struct IAppViewCollection : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetViews(void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetViewsByZOrder(void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetViewsByAppUserModelId(LPCWSTR, void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetViewForHwnd(HWND, IUnknown**) = 0;
};

// Dice qué identificador de aplicación (AppUserModelID) usa la barra de tareas para una ventana.
struct IAppResolver : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetAppIDForShortcut(void*, LPWSTR*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetAppIDForShortcutObject(void*, LPWSTR*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetAppIDForWindow(HWND, LPWSTR*, BOOL*, BOOL*, BOOL*) = 0;
};

// DwmpCreateSharedThumbnailVisual, exportada por dwmapi.dll solo con el ordinal 147. Devuelve la superficie viva de una
// ventana como un visual de DirectComposition. Es la función de la que depende todo el efecto.
using PFN_SharedThumb = HRESULT(WINAPI*)(HWND, HWND, DWORD, DWM_THUMBNAIL_PROPERTIES*, void*, void**, HTHUMBNAIL*);

// ================================================================================================
// Configuración
//
// Se lee una vez al arrancar desde GenieEffect.ini, junto al ejecutable. El README describe cada opción.
// ================================================================================================
struct Config {
    int durationMs = 420;
    int strips = 28;
    bool enabled = true, buttons = false, winOrder = false;  // efecto genio, botones redondos y su orden
    bool nativeOff = true, log = false, hook = true, keep = false;
    std::set<std::wstring> exclude;
};

static Config g_cfg;
static std::wstring g_ini;
// Arranque con Windows y, debajo, lista de ventanas ocultas por si el programa muere a mitad (ver Cloaker).
static const wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t kStateKey[] = L"Software\\GenieEffect\\Cloaked";

// Las rutas y los nombres de programa se comparan siempre en minúsculas.
static std::wstring Lower(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(&s[0], (DWORD)s.size());
    return s;
}

static void LoadConfig() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    g_ini = exe;
    g_ini = g_ini.substr(0, g_ini.find_last_of(L'\\') + 1) + L"GenieEffect.ini";
    g_cfg.durationMs = std::clamp<int>(GetPrivateProfileIntW(L"genie", L"duration_ms", 420, g_ini.c_str()), 120, 10000);
    g_cfg.strips = std::clamp<int>(GetPrivateProfileIntW(L"genie", L"strips", 28, g_ini.c_str()), 16, 160);
    g_cfg.nativeOff = GetPrivateProfileIntW(L"genie", L"native_off", 1, g_ini.c_str()) != 0;
    g_cfg.enabled = GetPrivateProfileIntW(L"genie", L"effect", 1, g_ini.c_str()) != 0;
    g_cfg.buttons = GetPrivateProfileIntW(L"genie", L"round_buttons", 0, g_ini.c_str()) != 0;
    g_cfg.winOrder = GetPrivateProfileIntW(L"genie", L"windows_order", 0, g_ini.c_str()) != 0;
    g_cfg.hook = GetPrivateProfileIntW(L"genie", L"hook", 1, g_ini.c_str()) != 0;
    g_cfg.keep = GetPrivateProfileIntW(L"genie", L"keep_ready", 0, g_ini.c_str()) != 0;
    g_cfg.log = GetPrivateProfileIntW(L"genie", L"log", 0, g_ini.c_str()) != 0;
    wchar_t b[2048];
    GetPrivateProfileStringW(L"genie", L"exclude", L"", b, 2048, g_ini.c_str());
    // Separa la lista "a.exe, b.exe" por comas, ignorando los espacios sobrantes.
    std::wstring cur;
    for (wchar_t* p = b;; ++p) {
        if (*p == L',' || !*p) {
            while (!cur.empty() && cur.back() == L' ') cur.pop_back();
            if (!cur.empty()) g_cfg.exclude.insert(Lower(cur));
            cur.clear();
            if (!*p) break;
        } else if (*p != L' ' || !cur.empty())
            cur += *p;
    }
}

// Ruta completa, en minúsculas, del programa dueño de la ventana. Opcionalmente dice si es de 32 bits.
static std::wstring ProcessPath(HWND h, bool* wow64 = nullptr) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    std::wstring out;
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t f[1024];
        DWORD n = 1024;
        if (QueryFullProcessImageNameW(p, 0, f, &n)) out = Lower(f);
        if (wow64) {
            BOOL w = FALSE;
            IsWow64Process(p, &w);
            *wow64 = w != FALSE;
        }
        CloseHandle(p);
    }
    return out;
}

// Reloj de alta resolución, en milisegundos.
static double NowMs() {
    static LARGE_INTEGER f = [] {
        LARGE_INTEGER q;
        QueryPerformanceFrequency(&q);
        return q;
    }();
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart * 1000.0 / f.QuadPart;
}

// ================================================================================================
// Cloaker: ocultar la ventana real desde fuera (camino de respaldo)
//
// "Cloak" es el mecanismo de Windows para que una ventana exista pero no se dibuje; lo usan los escritorios virtuales.
// Un proceso externo no puede activarlo directamente, así que se lo pedimos al shell. El camino principal no usa esta
// clase: ahí es la DLL quien oculta la ventana desde dentro.
// ================================================================================================
class Cloaker {
    ComPtr<IAppViewCollection> views_;

    // Conexión con el shell. Se pierde cuando Explorer se reinicia, por eso se puede rehacer.
    HRESULT Connect() {
        views_.Reset();
        CLSID shell;
        CLSIDFromString(L"{C2F03A33-21F5-47FA-B4BB-156362A2F239}", &shell);
        ComPtr<IServiceProvider> sp;
        HRESULT hr =
            CoCreateInstance(shell, nullptr, CLSCTX_LOCAL_SERVER, IID_IServiceProvider, (void**)sp.GetAddressOf());
        return FAILED(hr)
                   ? hr
                   : sp->QueryService(IID_AppViewCollection, IID_AppViewCollection, (void**)views_.GetAddressOf());
    }

    // Apunta en el registro las ventanas que tenemos ocultas. Si el proceso muere, el siguiente arranque las encuentra
    // y las vuelve a mostrar (RecoverOrphans).
    static void Remember(HWND h, bool on) {
        wchar_t n[32];
        wsprintfW(n, L"%lu", (DWORD)(UINT_PTR)h);
        DWORD v = 1;
        if (on)
            RegSetKeyValueW(HKEY_CURRENT_USER, kStateKey, n, REG_DWORD, &v, 4);
        else
            RegDeleteKeyValueW(HKEY_CURRENT_USER, kStateKey, n);
    }

public:
    void Reset() { views_.Reset(); }

    // Oculta o muestra la ventana. Se apunta ANTES de ocultar, para no dejar un hueco sin protección.
    bool Set(HWND h, bool on) {
        if (on) Remember(h, true);
        bool ok = false;
        // Dos intentos: si Explorer se reinició, el primero falla y el segundo ya usa una conexión nueva.
        for (int i = 0; i < 2 && !ok; ++i) {
            if (!views_ && FAILED(Connect())) break;
            ComPtr<IUnknown> u;
            ComPtr<IAppView> v;
            HRESULT hr = views_->GetViewForHwnd(h, u.GetAddressOf());
            if (SUCCEEDED(hr) && u) hr = u->QueryInterface(IID_AppView, (void**)v.GetAddressOf());
            // Valores averiguados probando: 2 oculta y 0 muestra.
            if (SUCCEEDED(hr) && v) hr = v->SetCloak(1, on ? 2 : 0);
            ok = SUCCEEDED(hr) && v;
            // TYPE_E_ELEMENTNOTFOUND: la ventana no tiene vista en el shell. Reintentar no serviría.
            if (hr == (HRESULT)0x8002802B) break;
            if (!ok) views_.Reset();
        }
        if (on ? !ok : (ok || !IsWindow(h))) Remember(h, false);
        return ok;
    }

    // Se llama al arrancar, por si la ejecución anterior terminó mal.
    void RecoverOrphans() {
        HKEY k;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, kStateKey, 0, KEY_READ, &k)) return;
        std::vector<HWND> v;
        wchar_t n[32];
        for (DWORD i = 0, c = 32; !RegEnumValueW(k, i, n, &c, 0, 0, 0, 0); ++i, c = 32)
            v.push_back((HWND)(UINT_PTR)wcstoul(n, 0, 10));
        RegCloseKey(k);
        for (HWND h : v) Set(h, false);
    }
};

static Cloaker g_cloak;

// ================================================================================================
// HookManager: decide dónde se carga GenieHook.dll
//
// La DLL se instala hilo por hilo, no en todo el sistema. Así podemos dejar fuera los juegos, donde un anti-cheat
// podría interpretarla como una trampa. Ante la duda, mejor no instalarla: el camino de respaldo sigue funcionando.
// ================================================================================================
static UINT g_msgPre, g_msgCmd, g_msgHello;

class HookManager {
    // live = la DLL confirmó que está dentro. Que SetWindowsHookEx no falle no garantiza que se haya cargado.
    struct Entry {
        HHOOK cbt = nullptr, cwp = nullptr;
        bool live = false;
        double born = 0;
        std::string exe;
    };

    HMODULE dll_ = nullptr;
    HOOKPROC cbt_ = nullptr, cwp_ = nullptr;
    // Clave: identificador del hilo. También guarda los descartados, para no volver a evaluarlos.
    std::unordered_map<DWORD, Entry> threads_;

    // Windows mantiene su propia lista de juegos para la Game Bar. La aprovechamos.
    static bool KnownToGameBar(const std::wstring& path) {
        HKEY k;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"System\\GameConfigStore\\Children", 0, KEY_READ, &k)) return false;
        bool hit = false;
        wchar_t sub[128], exe[1024];
        for (DWORD i = 0, c = 128; !hit && !RegEnumKeyExW(k, i, sub, &c, 0, 0, 0, 0); ++i, c = 128) {
            DWORD n = sizeof exe;
            if (!RegGetValueW(k, sub, L"MatchedExeFullPath", RRF_RT_REG_SZ, nullptr, exe, &n)) hit = Lower(exe) == path;
        }
        RegCloseKey(k);
        return hit;
    }

public:
    // Carpetas habituales de las tiendas de juegos. Si falta alguna, este es el sitio para añadirla.
    static bool IsGame(const std::wstring& path) {
        for (auto s : {L"\\steamapps\\", L"\\epic games\\", L"\\riot games\\", L"\\xboxgames\\", L"\\battle.net\\",
                       L"\\ea games\\", L"\\ubisoft", L"\\gog", L"\\rockstar games\\", L"\\roblox"})
            if (path.find(s) != std::wstring::npos) return true;
        return KnownToGameBar(path);
    }

    // El escritorio y las barras de tareas no se minimizan, y pertenecen a Explorer: mejor no tocarlos.
    static bool ShellWindow(HWND h) {
        wchar_t cls[64] = L"";
        GetClassNameW(h, cls, 64);
        for (auto c :
             {L"Progman", L"WorkerW", L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"XamlExplorerHostIslandWindow"})
            if (!lstrcmpiW(c, cls)) return true;
        return false;
    }

    // Pantalla completa: ocupa todo el monitor y no tiene barra de título.
    static bool FullScreen(HWND h) {
        RECT r;
        MONITORINFO mi = {};
        mi.cbSize = sizeof mi;
        GetWindowRect(h, &r);
        GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi);
        return (GetWindowLongW(h, GWL_STYLE) & WS_CAPTION) != WS_CAPTION && EqualRect(&r, &mi.rcMonitor);
    }

public:
    bool Init() {
        wchar_t f[MAX_PATH];
        GetModuleFileNameW(nullptr, f, MAX_PATH);
        std::wstring d = f;
        d = d.substr(0, d.find_last_of(L'\\') + 1) + L"GenieHook.dll";
        dll_ = LoadLibraryW(d.c_str());
        if (!dll_) return false;
        cbt_ = (HOOKPROC)(void*)GetProcAddress(dll_, "GenieCbtProc");
        cwp_ = (HOOKPROC)(void*)GetProcAddress(dll_, "GenieCwpProc");
        return cbt_ && cwp_;
    }

    // Instala los ganchos en el hilo de la ventana, si procede. Llamarla de más no cuesta nada: cada hilo se evalúa una
    // vez.
    void Attach(HWND h) {
        if (!dll_ || !g_cfg.hook || !h || GetAncestor(h, GA_ROOT) != h || !IsWindowVisible(h)) return;
        DWORD pid = 0, tid = GetWindowThreadProcessId(h, &pid);
        if (!tid || pid == GetCurrentProcessId() || threads_.count(tid)) return;
        if (ShellWindow(h)) return;
        // No se apunta como descartada: si luego deja la pantalla completa, se volverá a evaluar.
        if (FullScreen(h)) return;
        Entry e;
        e.born = NowMs();
        bool wow = false;
        std::wstring path = ProcessPath(h, &wow);
        for (wchar_t c : path.substr(path.find_last_of(L'\\') + 1)) e.exe += (char)c;
        if (!path.empty() && !wow && !IsGame(path) && !g_cfg.exclude.count(path.substr(path.find_last_of(L'\\') + 1))) {
            e.cbt = SetWindowsHookExW(WH_CBT, cbt_, dll_, tid);
            if (e.cbt) e.cwp = SetWindowsHookExW(WH_CALLWNDPROC, cwp_, dll_, tid);
        }
        threads_[tid] = e;
        // Le preguntamos si está dentro. Hasta que no conteste (Hello) no contamos con ella.
        if (e.cwp) SendNotifyMessageW(h, g_msgCmd, 3, 0);
    }

    // La DLL contestó desde esa ventana: su hilo ya está listo.
    void Hello(HWND h) {
        auto it = threads_.find(GetWindowThreadProcessId(h, nullptr));
        if (it != threads_.end()) it->second.live = true;
    }

    bool Live(HWND h) const {
        auto it = threads_.find(GetWindowThreadProcessId(h, nullptr));
        return it != threads_.end() && it->second.live;
    }

    // Instalada hace un momento y aún sin respuesta. Pasado segundo y medio la damos por bloqueada.
    bool Pending(HWND h) const {
        auto it = threads_.find(GetWindowThreadProcessId(h, nullptr));
        return it != threads_.end() && it->second.cwp && !it->second.live && NowMs() - it->second.born < 1500;
    }

    // Olvida los hilos que ya terminaron. Windows reutiliza los identificadores, así que no conviene acumularlos.
    void Prune() {
        for (auto it = threads_.begin(); it != threads_.end();) {
            HANDLE t = OpenThread(SYNCHRONIZE, FALSE, it->first);
            bool dead = t ? WaitForSingleObject(t, 0) == WAIT_OBJECT_0 : GetLastError() == ERROR_INVALID_PARAMETER;
            if (t) CloseHandle(t);
            if (dead) {
                if (it->second.cbt) UnhookWindowsHookEx(it->second.cbt);
                if (it->second.cwp) UnhookWindowsHookEx(it->second.cwp);
                it = threads_.erase(it);
            } else
                ++it;
        }
    }

    // Retira todos los ganchos. Cada app suelta la DLL cuando su hilo procesa un mensaje, así que le enviamos uno vacío
    // para que lo haga ya.
    void DetachAll() {
        for (auto& t : threads_) {
            if (t.second.cbt) UnhookWindowsHookEx(t.second.cbt);
            if (t.second.cwp) UnhookWindowsHookEx(t.second.cwp);
            PostThreadMessageW(t.first, WM_NULL, 0, 0);
        }
        threads_.clear();
    }

    // Con log=1 escribe GenieEffect.apps.log: en qué apps entró la DLL y cuáles usan el respaldo.
    void Report() {
        std::set<std::string> lines;
        for (auto& t : threads_)
            lines.insert((t.second.live ? "dll      " : t.second.cwp ? "respaldo " : "excluida ") + t.second.exe);
        HANDLE f = CreateFileW((g_ini.substr(0, g_ini.size() - 3) + L"apps.log").c_str(), GENERIC_WRITE,
                               FILE_SHARE_READ, nullptr, CREATE_ALWAYS, 0, nullptr);
        if (f == INVALID_HANDLE_VALUE) return;
        for (auto& l : lines) {
            std::string o = l + "\r\n";
            DWORD n;
            WriteFile(f, o.data(), (DWORD)o.size(), &n, nullptr);
        }
        CloseHandle(f);
    }
};

static HookManager g_hooks;

// ================================================================================================
// TaskbarLocator: hacia qué botón de la barra debe caer la ventana
//
// La barra de Windows 11 es XAML y no expone sus botones como ventanas. La única vía es UI Automation, la API de
// accesibilidad. Como es lenta, un hilo aparte mantiene la lista al día y la animación solo consulta el último
// resultado.
// ================================================================================================
class TaskbarLocator {
    struct Button {
        std::wstring id, name;
        RECT rc;
        HMONITOR mon;
    };

    std::mutex m_;
    std::condition_variable cv_;
    std::vector<Button> buttons_;
    std::unordered_map<HWND, std::wstring> ids_;
    std::vector<HWND> pending_;
    bool wake_ = false, stop_ = false;
    std::thread th_;

    // Lee todos los botones de todas las barras. Pide las propiedades en bloque para hacer pocas llamadas a Explorer.
    static std::vector<Button> Scan(IUIAutomation* uia) {
        std::vector<Button> out;
        ComPtr<IUIAutomationCacheRequest> cr;
        uia->CreateCacheRequest(cr.GetAddressOf());
        if (!cr) return out;
        cr->AddProperty(UIA_BoundingRectanglePropertyId);
        cr->AddProperty(UIA_AutomationIdPropertyId);
        cr->AddProperty(UIA_NamePropertyId);
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_BSTR;
        v.bstrVal = SysAllocString(L"Taskbar.TaskListButtonAutomationPeer");
        ComPtr<IUIAutomationCondition> cond;
        uia->CreatePropertyCondition(UIA_ClassNamePropertyId, v, cond.GetAddressOf());
        VariantClear(&v);
        std::vector<HWND> bars;
        if (HWND t = FindWindowW(L"Shell_TrayWnd", nullptr)) bars.push_back(t);
        for (HWND t = nullptr; (t = FindWindowExW(nullptr, t, L"Shell_SecondaryTrayWnd", nullptr));) bars.push_back(t);
        for (HWND bar : bars) {
            ComPtr<IUIAutomationElement> root;
            ComPtr<IUIAutomationElementArray> arr;
            if (FAILED(uia->ElementFromHandle(bar, root.GetAddressOf())) || !root) continue;
            if (FAILED(root->FindAllBuildCache(TreeScope_Descendants, cond.Get(), cr.Get(), arr.GetAddressOf())) ||
                !arr)
                continue;
            int n = 0;
            arr->get_Length(&n);
            for (int i = 0; i < n; ++i) {
                ComPtr<IUIAutomationElement> e;
                if (FAILED(arr->GetElement(i, e.GetAddressOf()))) continue;
                Button b{};
                BSTR s = nullptr;
                e->get_CachedBoundingRectangle(&b.rc);
                if (SUCCEEDED(e->get_CachedAutomationId(&s)) && s) {
                    b.id = Lower(s);
                    SysFreeString(s);
                }
                s = nullptr;
                if (SUCCEEDED(e->get_CachedName(&s)) && s) {
                    b.name = s;
                    SysFreeString(s);
                }
                // El identificador llega como "Appid: Chrome"; quitamos el prefijo para poder compararlo.
                if (b.id.rfind(L"appid: ", 0) == 0) b.id = b.id.substr(7);
                b.mon = MonitorFromWindow(bar, MONITOR_DEFAULTTOPRIMARY);
                if (b.rc.right > b.rc.left) out.push_back(std::move(b));
            }
        }
        return out;
    }

    // Bucle del hilo: duerme hasta que alguien llama a Refresh.
    void Run() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        {
            ComPtr<IUIAutomation> uia;
            CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_IUIAutomation,
                             (void**)uia.GetAddressOf());
            CLSID rc;
            CLSIDFromString(L"{660B90C8-73A9-4B58-8CAE-355B7F55341B}", &rc);
            ComPtr<IAppResolver> res;
            CoCreateInstance(rc, nullptr, CLSCTX_INPROC_SERVER, IID_AppResolver, (void**)res.GetAddressOf());
            for (;;) {
                std::vector<HWND> todo;
                {
                    std::unique_lock<std::mutex> l(m_);
                    cv_.wait(l, [&] { return wake_ || stop_; });
                    if (stop_) break;
                    wake_ = false;
                    todo.swap(pending_);
                }
                // Primero, el identificador de aplicación de las ventanas nuevas.
                for (HWND h : todo) {
                    if (!res) break;
                    LPWSTR s = nullptr;
                    BOOL a = 0, b = 0, c = 0;
                    if (SUCCEEDED(res->GetAppIDForWindow(h, &s, &a, &b, &c)) && s) {
                        std::lock_guard<std::mutex> l(m_);
                        ids_[h] = Lower(s);
                        CoTaskMemFree(s);
                    }
                }
                // Después, los botones, dos veces: la barra centrada se desplaza con una animación al abrir o cerrar
                // apps.
                for (int pass = 0; pass < 2 && uia; ++pass) {
                    if (pass) {
                        std::unique_lock<std::mutex> l(m_);
                        cv_.wait_for(l, std::chrono::milliseconds(500), [&] { return stop_; });
                        if (stop_) break;
                    }
                    auto b = Scan(uia.Get());
                    if (!b.empty()) {
                        std::lock_guard<std::mutex> l(m_);
                        buttons_.swap(b);
                    }
                }
                std::lock_guard<std::mutex> l(m_);
                for (auto it = ids_.begin(); it != ids_.end();)
                    it = IsWindow(it->first) ? std::next(it) : ids_.erase(it);
            }
        }
        CoUninitialize();
    }

public:
    void Start() {
        th_ = std::thread([this] { Run(); });
    }

    void Stop() {
        {
            std::lock_guard<std::mutex> l(m_);
            stop_ = true;
        }
        cv_.notify_all();
        if (th_.joinable()) th_.join();
    }

    // Pide una lectura nueva. No espera: vuelve enseguida.
    void Refresh(HWND h) {
        {
            std::lock_guard<std::mutex> l(m_);
            if (h) pending_.push_back(h);
            wake_ = true;
        }
        cv_.notify_all();
    }

    // Elige el botón más probable. Pesa más el identificador de la app; el cursor y el título desempatan cuando hay
    // varios botones de la misma. Si no hay ninguno, cae al centro inferior del monitor.
    RECT Target(HWND h, HMONITOR mon) {
        wchar_t title[256] = L"";
        InternalGetWindowText(h, title, 256);
        POINT cur;
        GetCursorPos(&cur);
        std::lock_guard<std::mutex> l(m_);
        auto it = ids_.find(h);
        const Button* best = nullptr;
        int bestScore = -1;
        for (auto& b : buttons_) {
            bool same = it != ids_.end() && b.id == it->second;
            bool titled = title[0] && b.name.rfind(title, 0) == 0;
            bool under = PtInRect(&b.rc, cur);
            if (!same && !titled && !under) continue;
            int score = same * 8 + titled * 2 + under * 4 + (b.mon == mon);
            if (score > bestScore) {
                bestScore = score;
                best = &b;
            }
        }
        if (best) return best->rc;
        MONITORINFO mi = {};
        mi.cbSize = sizeof mi;
        GetMonitorInfoW(mon, &mi);
        LONG cx = (mi.rcMonitor.left + mi.rcMonitor.right) / 2;
        return RECT{cx - 30, mi.rcMonitor.bottom - 60, cx + 30, mi.rcMonitor.bottom};
    }
};

static TaskbarLocator g_bar;

// ================================================================================================
// Animación
// ================================================================================================
// Una franja horizontal de la ventana. Son tres visuales anidados, y el orden importa: el recorte tiene que ir DENTRO
// del efecto 3D. En el mismo visual, DirectComposition recorta después de deformar y el embudo sale cortado.
//   holder (deformación) > clip (recorte de la franja) > thumb (la ventana entera, viva)
struct Strip {
    ComPtr<IDCompositionVisual2> holder, clip, thumb;
    ComPtr<IDCompositionMatrixTransform3D> mtx;
    HTHUMBNAIL id = nullptr;
};

// Una ventana en movimiento.
//   p         avance: 0 = ventana completa, 1 = dentro del icono. Restaurar es el mismo recorrido hacia atrás.
//   inproc    true = camino principal (DLL), false = respaldo.
//   linger    fotogramas extra que la copia sigue visible al final, hasta que la ventana real ya se ve.
//   from, to  rectángulos de la ventana y del botón, en píxeles de pantalla. src es el tamaño de la copia.
// El resto son medidas para el registro.
struct Anim {
    HWND hwnd = nullptr;
    bool restoring = false, cloaked = false, inproc = false;
    double p = 0, last = 0, duration = 420;
    int linger = 0, frames = 0, recloaks = 0, lastPeek = -1;
    double shown = 0, begun = 0, setup = 0, worst = 0;
    RECT from{}, to{};
    SIZE src{};
    ComPtr<IDCompositionVisual2> root;
    std::vector<Strip> strips;
    std::vector<HTHUMBNAIL> extra;  // miniaturas del parche de los botones redondos
};

// Duración de un fotograma y tiempos máximos medidos, para log=1.
static double g_vsyncMs = 1000.0 / 60, g_maxFlush, g_maxTick, g_maxMsg;
static UINT g_maxMsgId;

// Curva suave de 0 a 1 que arranca y frena sin tirones (smoothstep).
static float Smooth(float t) {
    t = std::clamp(t, 0.f, 1.f);
    return t * t * (3 - 2 * t);
}

#include "buttons.h"

// El motor: crea las copias, las deforma en cada fotograma y coordina el relevo con la ventana real.
class Engine {
    HWND overlay_ = nullptr;
    POINT org_{};
    ComPtr<ID3D11Device> d3d_;
    ComPtr<IDCompositionDesktopDevice> dc_;
    ComPtr<IDCompositionTarget> target_;
    ComPtr<IDCompositionVisual2> root_;
    ComPtr<ID3D11DeviceContext> ctx_;
    PFN_SharedThumb shared_ = nullptr;
    // anims_: animaciones en curso. bounds_: última posición conocida de cada ventana, porque una minimizada ya no la
    // dice. muted_: ventanas con las transiciones nativas apagadas por nosotros.
    std::vector<std::unique_ptr<Anim>> anims_;
    std::unordered_map<HWND, RECT> bounds_;
    std::set<HWND> muted_;

    // Apaga la transición nativa de una ventana del camino de respaldo. Tiene que hacerse con antelación: cuando llega
    // el aviso, la animación de Windows ya ha empezado y no se puede parar.
    void Mute(HWND h) {
        BOOL on = TRUE;
        if (!muted_.count(h) && SUCCEEDED(DwmSetWindowAttribute(h, DWMWA_TRANSITIONS_FORCEDISABLED, &on, sizeof on)))
            muted_.insert(h);
    }

    // Rectángulo visible de la ventana. GetWindowRect no sirve: incluye un borde invisible para redimensionar.
    static bool FrameBounds(HWND h, RECT* r) {
        return SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, r, sizeof *r)) && r->right > r->left;
    }

    // Dónde estará la ventana al restaurarse. Se usa la posición recordada, que acierta también con las acopladas
    // (Snap).
    RECT RestoredBounds(HWND h, SIZE src) {
        auto it = bounds_.find(h);
        if (it != bounds_.end()) return it->second;
        WINDOWPLACEMENT wp = {};
        wp.length = sizeof wp;
        GetWindowPlacement(h, &wp);
        RECT r = wp.rcNormalPosition;
        if (wp.flags & WPF_RESTORETOMAXIMIZED) {
            MONITORINFO mi = {};
            mi.cbSize = sizeof mi;
            GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &mi);
            return mi.rcWork;
        }
        // Descuenta el borde invisible comparando con el tamaño real de la copia.
        LONG in = std::max<LONG>(0, (r.right - r.left - src.cx) / 2);
        return RECT{r.left + in, r.top, r.right - in, r.bottom - in};
    }

    // Calcula la forma del embudo para el avance actual y se la aplica a cada franja. Para cambiar el aspecto o el
    // ritmo del efecto, este es el sitio.
    //
    // Son dos movimientos solapados:
    //   bend   la base se estira hacia el botón y los lados se curvan. Ocupa el primer 42 % del tiempo.
    //   slide  el borde superior baja y el contenido cae por el embudo. Empieza al 16 % y va acelerando.
    // Al restaurar se recorre al revés: sale rápido del icono y frena al llegar.
    void Layout(Anim& a) {
        const float L = (float)a.from.left, T = (float)a.from.top, R = (float)a.from.right, B = (float)a.from.bottom;
        const float tl = (float)a.to.left, tr = (float)a.to.right;
        const float ty = std::max((a.to.top + a.to.bottom) * 0.5f, T + 40);
        const float p = (float)a.p;
        const float bend = Smooth(p / 0.42f);
        const float slide = powf(std::clamp((p - 0.16f) / 0.84f, 0.f, 1.f), 1.9f);
        const float top = T + (ty - T) * slide, bot = B + (ty - B) * bend;
        // Posición horizontal de un lado a la altura y: el lado original arriba, el del botón abajo y una curva suave
        // entre ambos.
        auto edge = [&](float y, float a0, float a1) {
            return a0 + (a1 - a0) * Smooth((y - T) / (ty - T)) * bend;
        };
        const int n = (int)a.strips.size();
        const float w = (float)a.src.cx, h = (float)a.src.cy;
        const float ox = (float)org_.x, oy = (float)org_.y;
        for (int i = 0; i < n; ++i) {
            // Franja de origen (s0, sh) y trapecio de destino: izquierda y derecha arriba (l0, r0) y abajo (l1, r1).
            const float s0 = h * i / n, sh = h / n;
            const float y0 = top + (bot - top) * i / n, y1 = std::max(top + (bot - top) * (i + 1) / n, y0 + 0.02f);
            const float l0 = edge(y0, L, tl), r0 = edge(y0, R, tr), l1 = edge(y1, L, tl), r1 = edge(y1, R, tr);
            // Homografía que convierte la franja, un rectángulo, en ese trapecio. Con escalar e inclinar no basta: los
            // lados quedarían escalonados. Como el borde inferior de una franja usa los mismos números que el superior
            // de la siguiente, encajan exactamente. La deducción está en el README.
            const float D = (r0 - l0) / std::max(r1 - l1, 1.f);
            const float A = (r0 - l0) / w, G = (D - 1) / sh, Bx = ((l1 - ox) * D - (l0 - ox)) / sh,
                        E = ((y1 - oy) * D - (y0 - oy)) / sh;
            D3DMATRIX m = {};
            m._11 = A;
            m._21 = Bx;
            m._41 = (l0 - ox) - Bx * s0;
            m._22 = E;
            m._42 = (y0 - oy) - E * s0;
            m._24 = G;
            m._44 = 1 - G * s0;
            m._33 = 1;
            a.strips[i].mtx->SetMatrix(m);
            // Cada franja se solapa un poco con la siguiente para que el suavizado de bordes no deje costuras visibles.
            const float over = i + 1 < n ? std::min(1.5f * sh / (y1 - y0), sh * 2) : 0;
            D2D_RECT_F clip = {0, s0, w, std::min(h, s0 + sh + over)};
            a.strips[i].clip->SetClip(clip);
        }
    }

    // Crea la copia viva: una miniatura compartida de DWM por franja. No se captura nada. Es la misma superficie que
    // Windows ya tiene en la GPU, así que los vídeos siguen moviéndose, y funciona incluso con la ventana ya
    // minimizada.
    bool Build(Anim& a) {
        HTHUMBNAIL q = nullptr;
        if (FAILED(DwmRegisterThumbnail(overlay_, a.hwnd, &q))) return false;
        DwmQueryThumbnailSourceSize(q, &a.src);
        DwmUnregisterThumbnail(q);
        // Demasiado pequeña para que el efecto tenga sentido.
        if (a.src.cx < 60 || a.src.cy < 40) return false;
        if (FAILED(dc_->CreateVisual(a.root.GetAddressOf()))) return false;
        a.root->SetBorderMode(DCOMPOSITION_BORDER_MODE_SOFT);
        a.root->SetBitmapInterpolationMode(DCOMPOSITION_BITMAP_INTERPOLATION_MODE_LINEAR);
        a.strips.resize(g_cfg.strips);
        for (auto& s : a.strips) {
            DWM_THUMBNAIL_PROPERTIES p = {};
            // 0x4000000 no está documentado: habilita las transformaciones 3D sobre la miniatura.
            p.dwFlags = DWM_TNP_VISIBLE | DWM_TNP_RECTDESTINATION | DWM_TNP_RECTSOURCE | DWM_TNP_OPACITY |
                        0x4000000 /*ENABLE3D*/;
            p.fVisible = TRUE;
            p.opacity = 255;
            p.rcSource = p.rcDestination = RECT{0, 0, a.src.cx, a.src.cy};
            void* v = nullptr;
            if (FAILED(shared_(overlay_, a.hwnd, 2, &p, dc_.Get(), &v, &s.id)) || !v) return false;
            HRESULT hr = ((IUnknown*)v)->QueryInterface(__uuidof(IDCompositionVisual2), (void**)s.thumb.GetAddressOf());
            ((IUnknown*)v)->Release();
            if (FAILED(hr) || FAILED(dc_->CreateVisual(s.holder.GetAddressOf())) ||
                FAILED(dc_->CreateVisual(s.clip.GetAddressOf())) ||
                FAILED(dc_->CreateMatrixTransform3D(s.mtx.GetAddressOf())))
                return false;
            s.holder->SetEffect(s.mtx.Get());
            s.holder->AddVisual(s.clip.Get(), TRUE, nullptr);
            s.clip->AddVisual(s.thumb.Get(), TRUE, nullptr);
            // Si la ventana lleva botones redondos, la copia también: así no cambian de aspecto al animarse.
            const float sh = (float)a.src.cy / a.strips.size(), y = sh * (&s - a.strips.data());
            if (auto id = g_buttons.AddToStrip(overlay_, a.hwnd, a.src, y, y + sh * 3, s.clip.Get(), s.thumb.Get()))
                a.extra.push_back(id);
            // Cada franja va debajo de la anterior; así el solape queda tapado.
            a.root->AddVisual(s.holder.Get(), FALSE, a.strips.data() == &s ? nullptr : (&s - 1)->holder.Get());
        }
        return true;
    }

    // Con log=1 añade una línea por animación a GenieEffect.log.
    static void Log(const Anim& a) {
        if (!g_cfg.log) return;
        wchar_t l[260];
        swprintf(
            l, 260,
            L"%ls via=%ls preparar=%.1fms total=%.0fms fotogramas=%d peor=%.1fms reocultar=%d espera_dwm=%.0f calculo=%.0f mensajes=%.0f(%u) botones=%d\r\n",
            a.restoring ? L"restaurar" : L"minimizar", a.inproc ? L"dll" : L"respaldo", a.setup, NowMs() - a.begun,
            a.frames, a.worst, a.recloaks, g_maxFlush, g_maxTick, g_maxMsg, g_maxMsgId, (int)a.extra.size());
        g_maxFlush = g_maxTick = g_maxMsg = 0;
        std::string o;
        for (wchar_t* c = l; *c; ++c) o += (char)*c;
        HANDLE f = CreateFileW((g_ini.substr(0, g_ini.size() - 3) + L"log").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ,
                               nullptr, OPEN_ALWAYS, 0, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD n;
            WriteFile(f, o.data(), (DWORD)o.size(), &n, nullptr);
            CloseHandle(f);
        }
    }

    // Retira la copia y devuelve sus miniaturas a DWM.
    void Free(Anim& a) {
        if (a.root) root_->RemoveVisual(a.root.Get());
        for (auto& s : a.strips)
            if (s.id) DwmUnregisterThumbnail(s.id);
        for (auto id : a.extra) DwmUnregisterThumbnail(id);
        a.extra.clear();
        a.strips.clear();
    }

    // Muestra la capa transparente. Cubre todos los monitores y va justo detrás de la barra, que tapa la punta del
    // embudo.
    void ShowOverlay() {
        DWM_TIMING_INFO ti = {};
        ti.cbSize = sizeof ti;
        if (SUCCEEDED(DwmGetCompositionTimingInfo(nullptr, &ti)) && ti.qpcRefreshPeriod) {
            LARGE_INTEGER f;
            QueryPerformanceFrequency(&f);
            g_vsyncMs = std::clamp(ti.qpcRefreshPeriod * 1000.0 / f.QuadPart, 2.0, 40.0);
        }
        org_ = {GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN)};
        HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
        SetWindowPos(overlay_, tray && (GetWindowLongW(tray, GWL_EXSTYLE) & WS_EX_TOPMOST) ? tray : HWND_TOPMOST,
                     org_.x, org_.y, GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN),
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }

    // Apps que el usuario no quiere animar, o un juego en pantalla completa exclusiva.
    static bool Excluded(HWND h) {
        QUERY_USER_NOTIFICATION_STATE st;
        if (SUCCEEDED(SHQueryUserNotificationState(&st)) && st == QUNS_RUNNING_D3D_FULL_SCREEN) return true;
        if (g_cfg.exclude.empty()) return false;
        std::wstring p = ProcessPath(h);
        return g_cfg.exclude.count(p.substr(p.find_last_of(L'\\') + 1)) > 0;
    }

public:
    // Prepara la GPU y la capa. Devuelve false si a esta versión de Windows le falta alguna función necesaria.
    // La capa deja pasar los clics (TRANSPARENT), no roba el foco (NOACTIVATE) y no reserva memoria de imagen
    // (NOREDIRECTIONBITMAP).
    bool Init(HINSTANCE hi) {
        shared_ = (PFN_SharedThumb)(void*)GetProcAddress(GetModuleHandleW(L"dwmapi"), (LPCSTR)147);
        if (!shared_) return false;
        ComPtr<IDXGIDevice> dx;
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                     nullptr, 0, D3D11_SDK_VERSION, d3d_.GetAddressOf(), nullptr, nullptr)))
            return false;
        if (FAILED(d3d_->QueryInterface(__uuidof(IDXGIDevice), (void**)dx.GetAddressOf()))) return false;
        if (FAILED(
                DCompositionCreateDevice3(dx.Get(), __uuidof(IDCompositionDesktopDevice), (void**)dc_.GetAddressOf())))
            return false;
        WNDCLASSW wc = {};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = hi;
        wc.lpszClassName = L"GenieEffectOverlay";
        RegisterClassW(&wc);
        overlay_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOREDIRECTIONBITMAP | WS_EX_TRANSPARENT | WS_EX_LAYERED |
                                       WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                                   wc.lpszClassName, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, hi, nullptr);
        if (!overlay_ || FAILED(dc_->CreateTargetForHwnd(overlay_, TRUE, target_.GetAddressOf()))) return false;
        dc_->CreateVisual(root_.GetAddressOf());
        target_->SetRoot(root_.Get());
        ComPtr<ID3D11DeviceContext> ctx;
        d3d_->GetImmediateContext(ctx.GetAddressOf());
        ctx_ = ctx;
        if (!g_buttons.Init(hi, ctx_.Get(), dc_.Get(), shared_)) return false;
        return SUCCEEDED(dc_->Commit());
    }

    // Opcional (keep_ready=1): deja la capa siempre visible y vacía. En las pruebas apenas ahorró tiempo.
    void KeepReady(bool fullscreen) {
        if (!g_cfg.keep || Active()) return;
        if (fullscreen || !g_cfg.enabled) {
            if (IsWindowVisible(overlay_)) ShowWindow(overlay_, SW_HIDE);
        } else if (!IsWindowVisible(overlay_))
            ShowOverlay();
    }

    bool Active() const { return !anims_.empty(); }

    bool Animating(HWND h) const {
        for (auto& a : anims_)
            if (a->hwnd == h) return true;
        return false;
    }

    // Anota dónde está la ventana. Si no tiene la DLL, además le apaga la transición nativa con antelación.
    void Track(HWND h) {
        RECT r;
        if (h && !IsIconic(h) && IsWindowVisible(h) && !Animating(h) && FrameBounds(h, &r)) {
            bounds_[h] = r;
            if (g_cfg.nativeOff && g_cfg.enabled && !g_hooks.Live(h) && !g_hooks.Pending(h)) Mute(h);
        }
    }

    // Con native_off=0 devuelve las transiciones nativas en cuanto termina de restaurar.
    void Unmute(HWND h) {
        BOOL off = FALSE;
        if (!g_cfg.nativeOff && !IsIconic(h) && muted_.erase(h))
            DwmSetWindowAttribute(h, DWMWA_TRANSITIONS_FORCEDISABLED, &off, sizeof off);
    }

    // Lo mismo que Mute, para las ventanas que ya estaban minimizadas al arrancar.
    void MuteMinimized(HWND h) {
        if (IsIconic(h) && g_cfg.enabled && !g_hooks.Live(h) && !g_hooks.Pending(h)) Mute(h);
    }

    // La DLL acaba de entrar en esta app: ya no hace falta tenerle apagadas las transiciones.
    void ForceUnmute(HWND h) {
        BOOL off = FALSE;
        if (muted_.erase(h)) DwmSetWindowAttribute(h, DWMWA_TRANSITIONS_FORCEDISABLED, &off, sizeof off);
    }

    // Al pausar o salir, todas las ventanas recuperan sus animaciones normales.
    void UnmuteAll() {
        BOOL off = FALSE;
        for (HWND h : muted_) DwmSetWindowAttribute(h, DWMWA_TRANSITIONS_FORCEDISABLED, &off, sizeof off);
        muted_.clear();
    }

    void Prune() {
        for (auto it = muted_.begin(); it != muted_.end();) it = IsWindow(*it) ? std::next(it) : muted_.erase(it);
        for (auto it = bounds_.begin(); it != bounds_.end();)
            it = IsWindow(it->first) ? std::next(it) : bounds_.erase(it);
    }

    // CAMINO PRINCIPAL. Lo llama GenieHook.dll con la app detenida: op 1 = va a minimizar, 2 = va a restaurar.
    // Devuelve 1 si nos encargamos y 0 para que Windows haga lo de siempre. La app no avanza hasta que esto termina:
    // debe ser rápido.
    LRESULT Pre(HWND h, int op) {
        // Ya se estaba moviendo: basta con cambiar el sentido. Sigue desde donde está, sin saltos.
        for (auto& a : anims_)
            if (a->hwnd == h) {
                if (!a->inproc) return 0;
                a->restoring = op == 2;
                a->linger = 0;
                if (op == 1) g_buttons.Suppress(h, true);
                return 1;
            }
        if (!g_cfg.enabled || anims_.size() >= 6 || !g_hooks.Live(h) || Excluded(h)) return 0;
        int c = 0;
        DwmGetWindowAttribute(h, DWMWA_CLOAKED, &c, sizeof c);
        if (c) return 0;
        const double t0 = NowMs();
        auto a = std::make_unique<Anim>();
        a->hwnd = h;
        a->inproc = true;
        a->restoring = op == 2;
        a->p = op == 2 ? 1 : 0;
        // Con Mayús pulsada va seis veces más lento, como en macOS.
        a->duration = g_cfg.durationMs * ((GetAsyncKeyState(VK_SHIFT) & 0x8000) ? 6.0 : 1.0);
        if (!Build(*a)) {
            Free(*a);
            return 0;
        }
        if (op == 2 || !FrameBounds(h, &a->from))
            a->from = RestoredBounds(h, a->src);
        else
            bounds_[h] = a->from;
        a->to = g_bar.Target(h, MonitorFromRect(&a->from, MONITOR_DEFAULTTONEAREST));
        ShowOverlay();
        Layout(*a);
        root_->AddVisual(a->root.Get(), TRUE, nullptr);
        dc_->Commit();
        // La clave de que no haya flash: esperar dos fotogramas a que la copia esté EN PANTALLA antes de dejar que la
        // ventana real desaparezca.
        if (op == 1) {
            DwmFlush();
            DwmFlush();
        }
        g_buttons.Suppress(h, true);
        a->last = a->begun = NowMs();
        a->setup = a->begun - t0;
        anims_.push_back(std::move(a));
        // Imprescindible. GetMessage atiende esta llamada por dentro y sigue durmiendo; sin este mensaje vacío, la
        // animación no arrancaría hasta el siguiente temporizador (hasta 250 ms parada).
        PostThreadMessageW(GetCurrentThreadId(), WM_NULL, 0, 0);
        return 1;
    }

    // CAMINO DE RESPALDO. Lo llama OnEvent cuando el cambio ya ha empezado, así que toca disimular: ocultar la ventana
    // real a través del shell y poner la copia encima lo antes posible.
    void Start(HWND h, bool restoring) {
        for (auto& a : anims_)
            if (a->hwnd == h) {
                if (!a->inproc) {
                    a->restoring = restoring;
                    a->linger = 0;
                }
                return;
            }
        // Esta ventana tiene la DLL: ya se encarga Pre.
        if (g_hooks.Live(h)) return;
        if (!g_cfg.enabled || anims_.size() >= 6 || GetAncestor(h, GA_ROOT) != h || Excluded(h)) return;
        int c = 0;
        DwmGetWindowAttribute(h, DWMWA_CLOAKED, &c, sizeof c);
        if (c) return;
        const double t0 = NowMs();
        Mute(h);
        auto a = std::make_unique<Anim>();
        a->hwnd = h;
        a->restoring = restoring;
        a->p = restoring ? 1 : 0;
        a->duration = g_cfg.durationMs * ((GetAsyncKeyState(VK_SHIFT) & 0x8000) ? 6.0 : 1.0);
        if (restoring && !(a->cloaked = g_cloak.Set(h, true))) {
            Unmute(h);
            return;
        }
        if (!Build(*a)) {
            Free(*a);
            if (a->cloaked) g_cloak.Set(h, false);
            Unmute(h);
            return;
        }
        if (!restoring || !FrameBounds(h, &a->from)) a->from = RestoredBounds(h, a->src);
        a->to = g_bar.Target(h, MonitorFromRect(&a->from, MONITOR_DEFAULTTONEAREST));
        ShowOverlay();
        Layout(*a);
        root_->AddVisual(a->root.Get(), TRUE, nullptr);
        dc_->Commit();
        // Se oculta después de mostrar la copia, para no dejar un hueco entre ambas.
        if (!restoring) a->cloaked = g_cloak.Set(h, true);
        g_buttons.Suppress(h, true);
        a->last = a->begun = NowMs();
        a->setup = a->begun - t0;
        anims_.push_back(std::move(a));
        // Mismo motivo que en Pre: despertar el bucle.
        PostThreadMessageW(GetCurrentThreadId(), WM_NULL, 0, 0);
    }

    // Avanza todas las animaciones un fotograma.
    void Tick() {
        for (auto it = anims_.begin(); it != anims_.end();) {
            Anim& a = **it;
            // Si un fotograma se retrasa, avanzamos como mucho 2,2 fotogramas. Es preferible terminar unos milisegundos
            // tarde a que la ventana dé un salto.
            double t = NowMs(), dt = std::min(t - a.last, 2.2 * g_vsyncMs);
            a.worst = std::max(a.worst, t - a.last);
            a.frames++;
            a.last = t;
            bool gone = !IsWindow(a.hwnd);
            a.p = std::clamp(a.p + (a.restoring ? -dt : dt) / a.duration, 0.0, 1.0);
            bool done = a.restoring ? a.p <= 0 : a.p >= 1;
            // Al empezar solo podíamos suponer la posición final; en cuanto Windows la fija, usamos la buena.
            if (a.inproc && a.restoring && !gone && !IsIconic(a.hwnd)) {
                RECT r;
                if (FrameBounds(a.hwnd, &r)) a.from = r;
            }
            // Respaldo: al activar la ventana, el shell a veces la vuelve a mostrar por su cuenta. La ocultamos otra
            // vez.
            if (a.restoring && a.cloaked && !done && !gone && a.recloaks < 30) {
                int c = 0;
                DwmGetWindowAttribute(a.hwnd, DWMWA_CLOAKED, &c, sizeof c);
                if (!c) {
                    a.recloaks++;
                    a.lastPeek = a.frames;
                    g_cloak.Set(a.hwnd, true);
                }
            }
            if (!gone) Layout(a);
            // Relevo al terminar de restaurar. Primero la ventana real aparece DEBAJO de la copia, que en ese momento
            // es idéntica. Cuando DWM confirma que ya es visible, esperamos unos fotogramas más y retiramos la copia.
            // Si la app no responde en 5 segundos, la retiramos igualmente.
            if (done && a.inproc && a.restoring && !gone) {
                if (a.linger == 0) {
                    SendNotifyMessageW(a.hwnd, g_msgCmd, 1, 0);
                    a.linger = 1;
                    a.shown = t;
                    ++it;
                    continue;
                }
                int c = 0;
                DwmGetWindowAttribute(a.hwnd, DWMWA_CLOAKED, &c, sizeof c);
                if (c && t - a.shown < 5000) {
                    ++it;
                    continue;
                }
                if (a.linger == 1) g_buttons.Release(a.hwnd);  // la barrita también vuelve debajo de la copia
                if (a.linger++ < 4) {
                    ++it;
                    continue;
                }
            }
            // El mismo relevo por el camino de respaldo.
            if (done && !a.inproc && a.restoring && !gone && a.linger < 3) {
                if (a.linger++ == 0 && a.cloaked) {
                    g_cloak.Set(a.hwnd, false);
                    a.cloaked = false;
                    g_buttons.Release(a.hwnd);
                }
                ++it;
                continue;
            }
            // Respaldo: si no se pudo ocultar al principio, se vuelve a intentar.
            if (!a.inproc && !a.restoring && !a.cloaked && !done && !gone) a.cloaked = g_cloak.Set(a.hwnd, true);
            // Fin, o la ventana se cerró a mitad. Se limpia todo y la ventana queda como estaba.
            if (done || gone) {
                HWND h = a.hwnd;
                Log(a);
                bool c = a.cloaked, in = a.inproc;
                Free(a);
                it = anims_.erase(it);
                if (in && !gone) {
                    SendNotifyMessageW(h, g_msgCmd, 1, 0);
                    SendNotifyMessageW(h, g_msgCmd, 2, 0);
                }
                if (c) g_cloak.Set(h, false);
                Unmute(h);
                g_buttons.Release(h);
                if (!gone) Track(h);
            } else
                ++it;
        }
        dc_->Commit();
        if (anims_.empty() && !g_cfg.keep) ShowWindow(overlay_, SW_HIDE);
    }

    // Termina de golpe todas las animaciones. Se usa al salir o al cerrar sesión.
    void FinishAll() {
        for (auto& a : anims_) {
            Free(*a);
            if (a->cloaked) g_cloak.Set(a->hwnd, false);
            Unmute(a->hwnd);
            if (a->inproc)
                for (WPARAM k : {1, 2}) SendMessageTimeoutW(a->hwnd, g_msgCmd, k, 0, SMTO_ABORTIFHUNG, 200, nullptr);
        }
        anims_.clear();
        if (dc_) dc_->Commit();
        if (overlay_) ShowWindow(overlay_, SW_HIDE);
    }
};

static Engine g_engine;

// ================================================================================================
// Eventos, bandeja del sistema y arranque
// ================================================================================================
// Avisos de Windows sobre ventanas ajenas. Llegan DESPUÉS de que algo ocurra: sirven para el camino de respaldo y para
// mantener al día posiciones, ganchos y botones.
static void CALLBACK OnEvent(HWINEVENTHOOK, DWORD ev, HWND h, LONG obj, LONG, DWORD, DWORD) {
    if (!h || obj != OBJID_WINDOW) return;
    switch (ev) {
    case EVENT_SYSTEM_MINIMIZESTART:
        g_engine.Start(h, false);
        g_bar.Refresh(h);
        g_buttons.Follow(h);
        break;
    case EVENT_SYSTEM_MINIMIZEEND:
        g_engine.Start(h, true);
        g_bar.Refresh(h);
        g_buttons.Follow(h);
        break;
    case EVENT_SYSTEM_FOREGROUND:
        g_hooks.Attach(h);
        g_engine.Track(h);
        g_bar.Refresh(h);
        g_buttons.Restack();
        g_buttons.Refresh(h, true);
        break;
    case EVENT_SYSTEM_MOVESIZEEND:
        g_engine.Track(h);
        break;
    // Los siguientes solo se vigilan con los botones redondos activados (ver SetButtons).
    case EVENT_OBJECT_DESTROY:
        g_buttons.Gone(h);
        break;
    case EVENT_OBJECT_SHOW:
    case EVENT_OBJECT_UNCLOAKED:
        g_buttons.Refresh(h, false);
        break;
    case EVENT_OBJECT_HIDE:
    case EVENT_OBJECT_CLOAKED:
        g_buttons.Follow(h);
        break;
    }
}

// Se llama con cada ventana abierta, al arrancar o al reactivar el efecto.
static BOOL CALLBACK SeedWindow(HWND h, LPARAM) {
    if (IsWindowVisible(h) && !GetWindow(h, GW_OWNER) && GetWindowTextLengthW(h)) {
        g_hooks.Attach(h);
        g_engine.Track(h);
        g_engine.MuteMinimized(h);
        g_bar.Refresh(h);
        g_buttons.Refresh(h, false);
    }
    return TRUE;
}

// Mensajes y opciones del menú de la bandeja.
enum { WM_TRAY = WM_APP + 1, ID_PANEL = 1, ID_GENIE, ID_ROUND, ID_EXIT, TIMER_TRACK = 1 };

static UINT g_taskbarCreated, g_msgShow;
static NOTIFYICONDATAW g_nid = {};

// Dibuja el icono por código, con la misma curva del embudo, para no necesitar un archivo de recursos.
static HICON MakeIcon(int S) {
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = 40;
    bi.bmiHeader.biWidth = S;
    bi.bmiHeader.biHeight = -S;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    DWORD* px = nullptr;
    HDC d = GetDC(nullptr);
    HBITMAP c = CreateDIBSection(d, &bi, 0, (void**)&px, nullptr, 0), m = CreateBitmap(S, S, 1, 1, nullptr);
    ReleaseDC(nullptr, d);
    for (int y = 0; y < S; ++y)
        for (int x = 0; x < S; ++x) {
            int n = 0, bar = 0;
            for (int j = 0; j < 16; ++j) {  // 16 muestras por píxel: bordes suaves
                const float u = (x + (j % 4 + .5f) / 4) / S, v = (y + (j / 4 + .5f) / 4) / S;
                const float e = Smooth((v - .10f) / .82f);
                if (v < .10f || v > .94f || u < .05f + .33f * e || u > .95f - .15f * e) continue;
                ++n;
                bar += v < .26f;
            }
            const float t = (float)y / S, w = n ? (float)bar / n : 0;  // barra blanca y degradado azul a violeta
            const auto mix = [&](float a, float b) {
                return (DWORD)((a + (b - a) * t) * (1 - w) + 255 * w + .5f);
            };
            px[y * S + x] = (DWORD)(n * 255 / 16) << 24 | mix(59, 150) << 16 | mix(130, 110) << 8 | mix(246, 246);
        }
    ICONINFO ii = {TRUE, 0, 0, m, c};
    HICON i = CreateIconIndirect(&ii);
    DeleteObject(c);
    DeleteObject(m);
    return i;
}

// "Iniciar con Windows": una entrada en la clave Run del usuario. No necesita permisos de administrador.
static bool Autorun() {
    return !RegGetValueW(HKEY_CURRENT_USER, kRunKey, L"GenieEffect", RRF_RT_REG_SZ, nullptr, nullptr, nullptr);
}

static void SetAutorun(bool on) {
    if (!on) {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, L"GenieEffect");
        return;
    }
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring v = L"\"" + std::wstring(exe) + L"\" --tray";  // --tray: arranca sin abrir el panel
    RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, L"GenieEffect", REG_SZ, v.c_str(), (DWORD)(v.size() + 1) * 2);
}

// Las versiones anteriores se registraban sin --tray y abrirían el panel en cada inicio de sesión.
static void UpgradeAutorun() {
    wchar_t v[1024] = L"";
    DWORD n = sizeof v;
    if (!RegGetValueW(HKEY_CURRENT_USER, kRunKey, L"GenieEffect", RRF_RT_REG_SZ, nullptr, v, &n) &&
        !wcsstr(v, L"--tray"))
        SetAutorun(true);
}

// Cada ajuste se aplica y se guarda en el .ini al momento. Los usan el panel y el menú de la bandeja.
static void Save(const wchar_t* key, int v) {
    WritePrivateProfileStringW(L"genie", key, std::to_wstring(v).c_str(), g_ini.c_str());
}

static void SetSpeed(int ms) {
    g_cfg.durationMs = ms;
    Save(L"duration_ms", ms);
}

static void SetGenie(bool on) {
    g_cfg.enabled = on;
    Save(L"effect", on);
    if (on)
        EnumWindows(SeedWindow, 0);
    else
        g_engine.UnmuteAll();
}

// Crear, mostrar, ocultar y destruir ventanas genera muchos avisos: solo se escuchan si hacen falta.
static void SetButtons(bool on) {
    static HWINEVENTHOOK k[2];
    g_cfg.buttons = on;
    Save(L"round_buttons", on);
    const DWORD fl = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
    if (on && !k[0]) {
        k[0] = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_HIDE, nullptr, OnEvent, 0, 0, fl);
        k[1] = SetWinEventHook(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED, nullptr, OnEvent, 0, 0, fl);
        EnumWindows(SeedWindow, 0);
    } else if (!on) {
        for (auto& x : k) {
            if (x) UnhookWinEvent(x);
            x = nullptr;
        }
        g_buttons.Clear();
    }
}

static void SetOrder(bool windowsOrder) {
    g_cfg.winOrder = windowsOrder;
    Save(L"windows_order", windowsOrder);
    g_buttons.Restack();
}

#include "panel.h"

// Procedimiento de la ventana principal, que es invisible. Recibe los mensajes de la DLL, el temporizador y el menú.
static LRESULT CALLBACK MainProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    // Explorer se reinició: hay que reconectar con el shell y volver a poner el icono.
    if (g_taskbarCreated && m == g_taskbarCreated) {
        g_cloak.Reset();
        Shell_NotifyIconW(NIM_ADD, &g_nid);
        g_bar.Refresh(nullptr);
        return 0;
    }
    // Se ha abierto GenieEffect otra vez: en lugar de una segunda copia, se muestra el panel.
    if (g_msgShow && m == g_msgShow) {
        g_panel.Show();
        return 0;
    }
    if (g_msgPre && m == g_msgPre) return g_engine.Pre((HWND)l, (int)w);
    if (g_msgHello && m == g_msgHello) {
        g_hooks.Hello((HWND)l);
        g_engine.ForceUnmute((HWND)l);
        return 0;
    }
    switch (m) {
    // Cada 250 ms: posición de la ventana activa, ganchos pendientes y, una vez por minuto, limpieza.
    case WM_TIMER: {
        static int n;
        HWND f = GetForegroundWindow();
        g_hooks.Attach(f);
        g_engine.Track(f);
        g_engine.KeepReady(f && f != GetShellWindow() && HookManager::FullScreen(f));
        g_buttons.Refresh(f, n % 8 == 0);
        if (n == 8 && g_cfg.log) g_hooks.Report();
        if (++n % 240 == 0) {
            g_engine.Prune();
            g_hooks.Prune();
            g_buttons.Prune();
        }
        return 0;
    }
    case WM_TRAY:
        if (LOWORD(l) == WM_LBUTTONUP) g_panel.Toggled();
        if (LOWORD(l) == WM_RBUTTONUP) {
            HMENU k = CreatePopupMenu();
            auto add = [&](UINT id, const wchar_t* s, bool on) {
                AppendMenuW(k, MF_STRING | (on ? MF_CHECKED : 0), id, s);
            };
            add(ID_PANEL, L"Ajustes", false);
            SetMenuDefaultItem(k, ID_PANEL, FALSE);
            AppendMenuW(k, MF_SEPARATOR, 0, nullptr);
            add(ID_GENIE, L"Efecto genio", g_cfg.enabled);
            add(ID_ROUND, L"Botones redondos", g_cfg.buttons);
            AppendMenuW(k, MF_SEPARATOR, 0, nullptr);
            add(ID_EXIT, L"Salir", false);
            POINT p;
            GetCursorPos(&p);
            SetForegroundWindow(h);
            TrackPopupMenu(k, TPM_RIGHTBUTTON, p.x, p.y, 0, h, nullptr);
            DestroyMenu(k);
        }
        return 0;
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case ID_PANEL:
            g_panel.Show();
            break;
        case ID_GENIE:
            SetGenie(!g_cfg.enabled);
            break;
        case ID_ROUND:
            SetButtons(!g_cfg.buttons);
            break;
        case ID_EXIT:
            DestroyWindow(h);
            break;
        }
        return 0;
    case WM_ENDSESSION:
        if (w) {
            g_engine.FinishAll();
            g_engine.UnmuteAll();
        }
        return 0;
    case WM_DESTROY:
        g_engine.FinishAll();
        g_buttons.Clear();
        g_panel.Close();
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// Arranque y bucle principal.
int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, LPWSTR args, int) {
    const bool quiet = wcsstr(args, L"--tray") != nullptr;  // así lo abre "Iniciar con Windows"
    g_msgShow = RegisterWindowMessageW(L"GenieEffect.Show");
    // Una sola instancia por sesión. Si ya hay una, le pedimos que enseñe el panel.
    HANDLE once = CreateMutexW(nullptr, TRUE, L"Local\\GenieEffectSingleton");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = FindWindowW(L"GenieEffectMain", L"GenieEffect");
        DWORD pid = 0;
        if (!quiet && GetWindowThreadProcessId(other, &pid)) {
            AllowSetForegroundWindow(pid);
            PostMessageW(other, g_msgShow, 0, 0);
        }
        return 0;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // MTA a propósito: en un STA, las llamadas al shell atenderían mensajes mientras esperan y los eventos entrarían
    // unos dentro de otros.
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    LoadConfig();
    g_cloak.RecoverOrphans();
    if (!g_engine.Init(hi)) {
        MessageBoxW(nullptr, L"Esta versi\u00F3n de Windows no expone las funciones de DWM que necesita el efecto.",
                    L"GenieEffect", MB_ICONERROR);
        return 1;
    }
    g_msgPre = RegisterWindowMessageW(L"GenieEffect.Pre");
    g_msgCmd = RegisterWindowMessageW(L"GenieEffect.Cmd");
    g_msgHello = RegisterWindowMessageW(L"GenieEffect.Hello");
    g_msgFollow = RegisterWindowMessageW(L"GenieEffect.Follow");
    g_hooks.Init();
    g_bar.Start();

    WNDCLASSW wc = {};
    wc.lpfnWndProc = MainProc;
    wc.hInstance = hi;
    wc.lpszClassName = L"GenieEffectMain";
    RegisterClassW(&wc);
    HWND main = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"GenieEffect", WS_POPUP, 0, 0, 0, 0, nullptr,
                                nullptr, hi, nullptr);
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    g_nid.cbSize = sizeof g_nid;
    g_nid.hWnd = main;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAY;
    g_nid.hIcon = MakeIcon(GetSystemMetrics(SM_CXSMICON) * 2);
    lstrcpynW(g_nid.szTip, L"GenieEffect", 64);
    Shell_NotifyIconW(NIM_ADD, &g_nid);
    // Permite que apps con menos privilegios que nosotros nos envíen estos dos mensajes.
    ChangeWindowMessageFilterEx(main, g_msgPre, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(main, g_msgHello, MSGFLT_ALLOW, nullptr);
    g_panel.Init(hi, main);
    UpgradeAutorun();
    if (g_cfg.buttons)
        SetButtons(true);
    else
        EnumWindows(SeedWindow, 0);
    SetTimer(main, TIMER_TRACK, 250, nullptr);

    const DWORD fl = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
    HWINEVENTHOOK k[] = {
        SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, nullptr, OnEvent, 0, 0, fl),
        SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, OnEvent, 0, 0, fl),
        SetWinEventHook(EVENT_SYSTEM_MOVESIZEEND, EVENT_SYSTEM_MOVESIZEEND, nullptr, OnEvent, 0, 0, fl)};
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);

    // Bucle con dos modos: sin animaciones duerme (GetMessage) y no gasta CPU; con animaciones avanza un fotograma y
    // espera al siguiente refresco de la pantalla (DwmFlush).
    if (!quiet) PostMessageW(main, g_msgShow, 0, 0);
    MSG msg;
    bool run = true;
    while (run) {
        if (!g_engine.Active()) {
            if (GetMessageW(&msg, nullptr, 0, 0) <= 0) break;
            if (g_panel.Handle(&msg)) continue;  // teclado del panel
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            continue;
        }
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                run = false;
                break;
            }
            if (g_panel.Handle(&msg)) continue;
            double b = NowMs();
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            b = NowMs() - b;
            if (b > g_maxMsg) {
                g_maxMsg = b;
                g_maxMsgId = msg.message;
            }
        }
        if (run && g_engine.Active()) {
            double b = NowMs();
            g_engine.Tick();
            double c = NowMs();
            DwmFlush();
            g_maxTick = std::max(g_maxTick, c - b);
            g_maxFlush = std::max(g_maxFlush, NowMs() - c);
        }
    }
    // Salida ordenada: nada oculto, nada silenciado y la DLL fuera de todas las apps.
    for (auto x : k) UnhookWinEvent(x);
    g_engine.FinishAll();
    g_engine.UnmuteAll();
    g_hooks.DetachAll();
    g_bar.Stop();
    CloseHandle(once);
    ExitProcess(0);
}
