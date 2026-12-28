// GenieHook.dll
// Licencia MIT. Ver LICENSE.
//
// Es la pieza que elimina el "flash". Windows avisa a los programas externos de que una ventana se minimiza cuando el
// cambio YA empezó; para entonces es tarde y se cuela algún fotograma en mal estado. Un gancho WH_CBT, en cambio, se
// ejecuta dentro de la propia app y ANTES del cambio. Mientras no devolvamos el control, la ventana no se mueve.
//
// Conversación con GenieEffect.exe (los números viajan en wParam y la ventana en lParam):
//
//   Pre    DLL -> exe   1 = "voy a minimizar", 2 = "voy a restaurar". La app espera la respuesta (150 ms como máximo).
//                       Si contesta 1, el exe se encarga de la animación. Cualquier otra cosa: Windows hace lo de
//                       siempre.
//   Cmd    exe -> DLL   1 = muestra la ventana real, 2 = devuelve las transiciones nativas, 3 = "¿estás cargada?"
//   Hello  DLL -> exe   Respuesta a Cmd 3.
//   Follow DLL -> exe   La ventana se ha movido. Va directo a la barrita de botones redondos, si la ventana tiene una.
//
// Regla para quien la modifique: este código corre dentro de programas ajenos. Mantenlo mínimo, sin hilos, sin
// excepciones y sin esperas largas. Un fallo aquí tumba la app del usuario, no la nuestra.
#ifndef UNICODE
#define UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <dwmapi.h>
#pragma comment(lib, "user32")
#pragma comment(lib, "dwmapi")

// Identificadores de los mensajes. Se registran por nombre para que el exe y la DLL obtengan el mismo número.
static UINT g_pre, g_cmd, g_hello, g_follow;
// Ventanas a las que les cambiamos algún atributo. Hay que recordarlas para poder dejarlas como estaban si
// GenieEffect se cierra a mitad de una animación. Las 32 plazas sobran: solo se animan 6 ventanas a la vez.
static SRWLOCK g_lock = SRWLOCK_INIT;
static HWND g_touched[32];

// Pone o quita un atributo de DWM. Funciona siempre porque la llamada sale del proceso dueño de la ventana.
static void Set(HWND h, DWORD attr, BOOL v) {
    DwmSetWindowAttribute(h, attr, &v, sizeof v);
}

// Registra los mensajes la primera vez que hacen falta. No se hace en DllMain porque ahí conviene no llamar a nada
// que no sea imprescindible. g_pre va el último: si ya tiene valor, los demás también.
static void Init() {
    if (g_pre) return;
    g_cmd = RegisterWindowMessageW(L"GenieEffect.Cmd");
    g_hello = RegisterWindowMessageW(L"GenieEffect.Hello");
    g_follow = RegisterWindowMessageW(L"GenieEffect.Follow");
    g_pre = RegisterWindowMessageW(L"GenieEffect.Pre");
}

// Apunta la ventana. Devuelve false si no queda sitio; en ese caso preferimos no tocarla.
static bool Remember(HWND h) {
    bool ok = false;
    AcquireSRWLockExclusive(&g_lock);
    for (HWND& t : g_touched)
        if (t == h) ok = true;
    for (HWND& t : g_touched)
        if (!ok && !t) {
            t = h;
            ok = true;
        }
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

// La ventana ya quedó como estaba: se borra de la lista.
static void Forget(HWND h) {
    AcquireSRWLockExclusive(&g_lock);
    for (HWND& t : g_touched)
        if (t == h) t = nullptr;
    ReleaseSRWLockExclusive(&g_lock);
}

// Solo interesan ventanas de primer nivel y visibles; los controles hijos también generan estos avisos.
static bool IsTopLevelVisible(HWND h) {
    const LONG s = GetWindowLongW(h, GWL_STYLE);
    return (s & WS_VISIBLE) && !(s & WS_CHILD);
}

// Pregunta a GenieEffect si quiere animar esta ventana y espera su respuesta. Al volver de aquí Windows continúa, así
// que todo lo que deba estar listo antes del cambio tiene que haber ocurrido ya.
static void AskHost(HWND h, WPARAM op) {
    HWND host = FindWindowW(L"GenieEffectMain", L"GenieEffect");
    DWORD_PTR yes = 0;
    if (!host || !SendMessageTimeoutW(host, g_pre, op, (LPARAM)h, SMTO_NORMAL | SMTO_ABORTIFHUNG, 150, &yes) ||
        yes != 1)
        return;
    if (!Remember(h)) return;
    // Apaga la animación nativa solo para este cambio; si no, se verían dos a la vez.
    Set(h, DWMWA_TRANSITIONS_FORCEDISABLED, TRUE);
    // Al restaurar, la ventana aparece ya oculta: el usuario ve la copia animada, nunca la real asomando.
    if (op == 2) Set(h, DWMWA_CLOAK, TRUE);
}

// Gancho WH_CBT. HCBT_MINMAX llega antes de minimizar, maximizar o restaurar; w es la ventana y l el comando SW_*.
// Maximizar una ventana que ya está visible no se toca: conserva la animación normal de Windows.
extern "C" __declspec(dllexport) LRESULT CALLBACK GenieCbtProc(int code, WPARAM w, LPARAM l) {
    if (code == HCBT_MINMAX) {
        Init();
        HWND h = (HWND)w;
        const int cmd = LOWORD(l);
        const bool toMin =
            cmd == SW_SHOWMINIMIZED || cmd == SW_MINIMIZE || cmd == SW_SHOWMINNOACTIVE || cmd == SW_FORCEMINIMIZE;
        if (IsTopLevelVisible(h)) {
            if (toMin && !IsIconic(h))
                AskHost(h, 1);
            else if (!toMin && cmd != SW_HIDE && IsIconic(h))
                AskHost(h, 2);
        }
    }
    return CallNextHookEx(nullptr, code, w, l);
}

// Gancho WH_CALLWNDPROC: por aquí llegan las órdenes del exe. Hace falta porque DWMWA_CLOAK solo se puede cambiar desde
// el proceso dueño de la ventana. Ve pasar todos los mensajes del hilo, pero ignora los que no son nuestros.
extern "C" __declspec(dllexport) LRESULT CALLBACK GenieCwpProc(int code, WPARAM w, LPARAM l) {
    if (code == HC_ACTION) {
        Init();
        const CWPSTRUCT* m = (const CWPSTRUCT*)l;
        // La ventana se ha movido, ha cambiado de tamaño o de orden: se avisa a sus botones redondos, si los tiene.
        // No espera respuesta, así que arrastrar la ventana no se vuelve más lento.
        if (m->message == WM_WINDOWPOSCHANGED) {
            if (HWND bar = (HWND)GetPropW(m->hwnd, L"GenieEffect.Bar")) SendNotifyMessageW(bar, g_follow, 0, 0);
        }
        if (m->message == g_cmd) {
            if (m->wParam == 1)
                Set(m->hwnd, DWMWA_CLOAK, FALSE);
            else if (m->wParam == 2) {
                Set(m->hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, FALSE);
                Forget(m->hwnd);
            } else if (m->wParam == 3) {
                if (HWND host = FindWindowW(L"GenieEffectMain", L"GenieEffect"))
                    PostMessageW(host, g_hello, 0, (LPARAM)m->hwnd);
            }
        }
    }
    return CallNextHookEx(nullptr, code, w, l);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD why, LPVOID exiting) {
    if (why == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(inst);
    // Red de seguridad. Si GenieEffect termina, aunque sea de golpe, Windows retira los ganchos y descarga esta DLL.
    // Antes de irnos, ninguna ventana puede quedarse oculta. Si es la app la que se cierra (exiting), no hace falta.
    if (why == DLL_PROCESS_DETACH && !exiting)
        for (HWND h : g_touched)
            if (h) {
                Set(h, DWMWA_CLOAK, FALSE);
                Set(h, DWMWA_TRANSITIONS_FORCEDISABLED, FALSE);
            }
    return TRUE;
}
