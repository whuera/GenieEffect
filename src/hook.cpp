// GenieHook.dll: avisa a GenieEffect ANTES de que una ventana se minimice o se restaure.
// Se carga por hilo con SetWindowsHookEx (nunca en juegos: ver HookManager en main.cpp).
// Solo mira HCBT_MINMAX y un mensaje propio; no lee teclado, texto ni contenido.
#ifndef UNICODE
#define UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <dwmapi.h>
#pragma comment(lib, "user32")
#pragma comment(lib, "dwmapi")

static UINT g_pre, g_cmd, g_hello;
static SRWLOCK g_lock = SRWLOCK_INIT;
static HWND g_touched[32];                              // ventanas con atributos nuestros puestos

static void Set(HWND h, DWORD attr, BOOL v) { DwmSetWindowAttribute(h, attr, &v, sizeof v); }
static void Init() {
    if (g_pre) return;
    g_cmd = RegisterWindowMessageW(L"GenieEffect.Cmd");
    g_hello = RegisterWindowMessageW(L"GenieEffect.Hello");
    g_pre = RegisterWindowMessageW(L"GenieEffect.Pre");
}
static bool Remember(HWND h) {
    bool ok = false; AcquireSRWLockExclusive(&g_lock);
    for (HWND& t : g_touched) if (t == h) ok = true;
    for (HWND& t : g_touched) if (!ok && !t) { t = h; ok = true; }
    ReleaseSRWLockExclusive(&g_lock); return ok;
}
static void Forget(HWND h) {
    AcquireSRWLockExclusive(&g_lock);
    for (HWND& t : g_touched) if (t == h) t = nullptr;
    ReleaseSRWLockExclusive(&g_lock);
}
static bool IsTopLevelVisible(HWND h) {
    const LONG s = GetWindowLongW(h, GWL_STYLE);
    return (s & WS_VISIBLE) && !(s & WS_CHILD);
}

static void AskHost(HWND h, WPARAM op) {                // 1 = va a minimizar, 2 = va a restaurar
    HWND host = FindWindowW(L"GenieEffectMain", L"GenieEffect");
    DWORD_PTR yes = 0;
    if (!host || !SendMessageTimeoutW(host, g_pre, op, (LPARAM)h, SMTO_NORMAL | SMTO_ABORTIFHUNG, 150, &yes) || yes != 1) return;
    if (!Remember(h)) return;
    Set(h, DWMWA_TRANSITIONS_FORCEDISABLED, TRUE);      // sin animacion nativa, solo esta vez
    if (op == 2) Set(h, DWMWA_CLOAK, TRUE);             // al restaurar nace oculta: no asoma
}

extern "C" __declspec(dllexport) LRESULT CALLBACK GenieCbtProc(int code, WPARAM w, LPARAM l) {
    if (code == HCBT_MINMAX) {
        Init();
        HWND h = (HWND)w; const int cmd = LOWORD(l);
        const bool toMin = cmd == SW_SHOWMINIMIZED || cmd == SW_MINIMIZE || cmd == SW_SHOWMINNOACTIVE || cmd == SW_FORCEMINIMIZE;
        if (IsTopLevelVisible(h)) {
            if (toMin && !IsIconic(h)) AskHost(h, 1);
            else if (!toMin && cmd != SW_HIDE && IsIconic(h)) AskHost(h, 2);
        }
    }
    return CallNextHookEx(nullptr, code, w, l);
}

// Ordenes de GenieEffect: 1 = mostrar la ventana real, 2 = devolver transiciones nativas, 3 = responder "cargada".
extern "C" __declspec(dllexport) LRESULT CALLBACK GenieCwpProc(int code, WPARAM w, LPARAM l) {
    if (code == HC_ACTION) {
        Init();
        const CWPSTRUCT* m = (const CWPSTRUCT*)l;
        if (m->message == g_cmd) {
            if (m->wParam == 1) Set(m->hwnd, DWMWA_CLOAK, FALSE);
            else if (m->wParam == 2) { Set(m->hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, FALSE); Forget(m->hwnd); }
            else if (m->wParam == 3) { if (HWND host = FindWindowW(L"GenieEffectMain", L"GenieEffect")) PostMessageW(host, g_hello, 0, (LPARAM)m->hwnd); }
        }
    }
    return CallNextHookEx(nullptr, code, w, l);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD why, LPVOID exiting) {
    if (why == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(inst);
    if (why == DLL_PROCESS_DETACH && !exiting)          // GenieEffect cerro o fallo: no dejar nada oculto
        for (HWND h : g_touched) if (h) { Set(h, DWMWA_CLOAK, FALSE); Set(h, DWMWA_TRANSITIONS_FORCEDISABLED, FALSE); }
    return TRUE;
}
