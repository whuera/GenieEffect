// Prueba de los botones redondos y del panel.
// Licencia MIT. Ver LICENSE.
//
// Con GenieEffect abierto y los botones activados, comprueba en una ventana propia sobre fondo neutro:
//   aspecto   guarda recortes de la barra de título: b_activa, b_inactiva, b_max y panel (.bmp)
//   clics     pulsa minimizar, maximizar, restaurar y cerrar enviando los mensajes a la barrita, sin mover tu ratón
//   Con "look <clase|-> <titulo|-> <archivo.bmp>" solo fotografía la barra de título de otra app.
//   arrastre  mueve la ventana y mide en cada fotograma si los botones se separan de su borde derecho
#define UNICODE
#define _UNICODE
#define NOMINMAX
#include <windows.h>
#include <dwmapi.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <atomic>
#include <map>
#include <thread>
#include <vector>
#pragma comment(lib, "user32")
#pragma comment(lib, "gdi32")
#pragma comment(lib, "dwmapi")
#pragma comment(lib, "d3d11")
#pragma comment(lib, "dxgi")

static HWND g_back;
static bool g_closed;
static std::atomic<bool> g_rec{false}, g_quit{false}, g_ready{false};
static std::atomic<int> g_row{0};
static std::vector<std::vector<DWORD>> g_rows;

static double Now() {
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return t.QuadPart * 1000.0 / f.QuadPart;
}

static LRESULT CALLBACK VP(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_CLOSE) {
        g_closed = true;
        return 0;
    }
    return DefWindowProc(h, m, w, l);
}

static void Pump(double ms) {
    double e = Now() + ms;
    MSG m;
    do {
        while (PeekMessage(&m, 0, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessage(&m);
        }
        if (Now() < e) MsgWaitForMultipleObjects(0, 0, 0, 1, QS_ALLINPUT);
    } while (Now() < e);
}

static DWORD g_ext;  // proceso de la app ajena que se fotografía a propósito

// Privacidad: antes de cada foto comprueba que en esa zona solo se vean ventanas de la prueba. Si no, no hay foto.
static bool OnlyOurs(RECT r) {
    DWORD genie = 0;
    GetWindowThreadProcessId(FindWindow(L"GenieEffectMain", L"GenieEffect"), &genie);
    for (int i = 0; i <= 16; i++)
        for (int j = 0; j <= 16; j++) {
            POINT p = {r.left + (r.right - r.left - 1) * i / 16, r.top + (r.bottom - r.top - 1) * j / 16};
            if (!MonitorFromPoint(p, MONITOR_DEFAULTTONULL)) continue;
            DWORD id = 0;
            GetWindowThreadProcessId(GetAncestor(WindowFromPoint(p), GA_ROOT), &id);
            if (id != GetCurrentProcessId() && id != genie && (!g_ext || id != g_ext)) return false;
        }
    return true;
}

static void Shot(const char* f, RECT r) {
    if (!OnlyOurs(r)) {
        printf("%s: sin foto, hay otra ventana delante\n", f);
        return;
    }
    HDC s = GetDC(0), m = CreateCompatibleDC(s);
    int w = r.right - r.left, h = r.bottom - r.top;
    BITMAPINFO bi = {{40, w, -h, 1, 32, 0}};
    void* b;
    HBITMAP bm = CreateDIBSection(s, &bi, 0, &b, 0, 0);
    SelectObject(m, bm);
    BitBlt(m, 0, 0, w, h, s, r.left, r.top, SRCCOPY);
    GdiFlush();
    BITMAPFILEHEADER fh = {0x4D42, (DWORD)(54 + w * h * 4), 0, 0, 54};
    if (FILE* o = fopen(f, "wb")) {
        fwrite(&fh, 14, 1, o);
        fwrite(&bi, 40, 1, o);
        fwrite(b, 4, w * h, o);
        fclose(o);
    }
    DeleteDC(m);
    DeleteObject(bm);
    ReleaseDC(0, s);
}

static RECT Frame(HWND h) {
    RECT r;
    DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof r);
    return r;
}

static HWND Bar(HWND w) {
    return (HWND)GetPropW(w, L"GenieEffect.Bar");
}

// Pulsa el círculo número slot (0, 1, 2 de izquierda a derecha).
static void Click(HWND w, int slot) {
    HWND b = Bar(w);
    RECT r;
    GetClientRect(b, &r);
    float k = GetDpiForWindow(w) / 96.f;
    int x = (int)(r.right - (13 + 7 + 22 * (2 - slot)) * k), y = r.bottom / 2;
    PostMessage(b, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    PostMessage(b, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
}

static void Capture() {  // guarda una fila de píxeles de cada fotograma
    IDXGIFactory1* fac = 0;
    CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&fac);
    IDXGIAdapter1* ad = 0;
    IDXGIOutputDuplication* dup = 0;
    ID3D11Device* dev = 0;
    ID3D11DeviceContext* ctx = 0;
    for (UINT i = 0; !dup && fac->EnumAdapters1(i, &ad) == S_OK; i++) {
        IDXGIOutput* o = 0;
        for (UINT j = 0; !dup && ad->EnumOutputs(j, &o) == S_OK; j++) {
            if (FAILED(D3D11CreateDevice(ad, D3D_DRIVER_TYPE_UNKNOWN, 0, 0, 0, 0, D3D11_SDK_VERSION, &dev, 0, &ctx)))
                continue;
            IDXGIOutput1* o1 = 0;
            o->QueryInterface(__uuidof(IDXGIOutput1), (void**)&o1);
            o1->DuplicateOutput(dev, &dup);
        }
    }
    g_ready = true;
    if (!dup) {
        printf("sin duplicacion de escritorio\n");
        return;
    }
    ID3D11Texture2D* st = 0;
    while (!g_quit) {
        DXGI_OUTDUPL_FRAME_INFO in;
        IDXGIResource* res = 0;
        if (dup->AcquireNextFrame(20, &in, &res) != S_OK) continue;
        if (g_rec && in.LastPresentTime.QuadPart) {
            ID3D11Texture2D* t = 0;
            res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t);
            D3D11_TEXTURE2D_DESC d;
            t->GetDesc(&d);
            const UINT W = d.Width;
            if (!st) {
                d.Height = 1;
                d.Usage = D3D11_USAGE_STAGING;
                d.BindFlags = d.MiscFlags = 0;
                d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                dev->CreateTexture2D(&d, 0, &st);
            }
            const UINT y = g_row;
            D3D11_BOX box = {0, y, 0, W, y + 1, 1};
            ctx->CopySubresourceRegion(st, 0, 0, 0, 0, t, 0, &box);
            t->Release();
            D3D11_MAPPED_SUBRESOURCE m;
            if (ctx->Map(st, 0, D3D11_MAP_READ, 0, &m) == S_OK) {
                g_rows.emplace_back((DWORD*)m.pData, (DWORD*)m.pData + W);
                ctx->Unmap(st, 0);
            }
        }
        if (res) res->Release();
        dup->ReleaseFrame();
    }
}

int main(int argc, char** argv) {
    setvbuf(stdout, 0, _IONBF, 0);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HINSTANCE hi = GetModuleHandle(0);
    WNDCLASS c = {};
    c.lpfnWndProc = VP;
    c.hInstance = hi;
    c.hCursor = LoadCursor(0, IDC_ARROW);
    c.lpszClassName = L"GBBack";
    c.hbrBackground = CreateSolidBrush(RGB(70, 75, 85));
    RegisterClass(&c);
    c.lpszClassName = L"GBWin";
    c.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
    RegisterClass(&c);
    RECT wa;
    SystemParametersInfo(SPI_GETWORKAREA, 0, &wa, 0);
    const UINT z = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE;
    g_back = CreateWindowEx(WS_EX_TOOLWINDOW, L"GBBack", L"Genie fondo", WS_POPUP | WS_VISIBLE, wa.left, wa.top,
                            wa.right - wa.left, wa.bottom - wa.top, 0, 0, hi, 0);
    if (argc > 4) {
        HWND x = FindWindowA(argv[2][0] == '-' ? 0 : argv[2], argv[3][0] == '-' ? 0 : argv[3]);
        if (!x) {
            printf("no encuentro %s %s\n", argv[2], argv[3]);
            return 1;
        }
        GetWindowThreadProcessId(x, &g_ext);
        ShowWindowAsync(x, SW_RESTORE);
        for (HWND h : {g_back, x})
            for (HWND t : {HWND_TOPMOST, HWND_NOTOPMOST}) SetWindowPos(h, t, 0, 0, 0, 0, z);
        SetForegroundWindow(x);
        Pump(2500);
        RECT f = Frame(x);
        printf("%s: barrita=%d\n", argv[4], Bar(x) && IsWindowVisible(Bar(x)));
        Shot(argv[4], RECT{std::max(f.left, f.right - 700L), f.top, f.right, f.top + 110});
        DestroyWindow(g_back);
        return 0;
    }
    HWND w = CreateWindowEx(0, L"GBWin", L"Prueba de botones", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 300, 150, 1200, 800, 0,
                            0, hi, 0);
    for (HWND h : {g_back, w})
        for (HWND t : {HWND_TOPMOST, HWND_NOTOPMOST}) SetWindowPos(h, t, 0, 0, 0, 0, z);
    SetForegroundWindow(w);
    Pump(1500);
    HWND bar = Bar(w);
    printf("barrita: %s visible=%d\n", bar ? "si" : "NO", bar && IsWindowVisible(bar));
    if (!bar) return 1;
    const auto title = [&] {
        RECT f = Frame(w);
        return RECT{f.right - 520, f.top - 10, f.right + 10, f.top + 90};
    };
    Shot("b_activa.bmp", title());
    SetForegroundWindow(g_back);
    SetWindowPos(w, HWND_TOPMOST, 0, 0, 0, 0, z);
    SetWindowPos(w, HWND_NOTOPMOST, 0, 0, 0, 0, z);
    Pump(400);
    printf("inactiva: visible=%d justo encima=%d\n", IsWindowVisible(bar), GetWindow(w, GW_HWNDPREV) == bar);
    Shot("b_inactiva.bmp", title());
    SetForegroundWindow(w);
    Pump(300);

    if (argc > 2 && !strcmp(argv[1], "genio")) {  // fotos a mitad de animación; usar con el mismo duration_ms
        const double ms = atof(argv[2]);
        RECT f = Frame(w), r = {f.left - 20, f.top - 20, f.right + 20, wa.bottom};
        ShowWindow(w, SW_MINIMIZE);
        // Al minimizar, Windows activa otra ventana: el fondo tiene que volver a taparla.
        for (HWND t : {HWND_TOPMOST, HWND_NOTOPMOST}) SetWindowPos(g_back, t, 0, 0, 0, 0, z);
        Pump(ms * .12);
        Shot("g_min1.bmp", r);
        Pump(ms * .22);
        Shot("g_min2.bmp", r);
        Pump(ms * .9);
        ShowWindow(w, SW_RESTORE);
        Pump(ms * .85);
        Shot("g_res1.bmp", r);
        Pump(ms * .5);
        Shot("g_res2.bmp", r);
        return 0;
    }
    std::thread th(Capture);
    while (!g_ready) Sleep(5);
    RECT br;
    GetWindowRect(bar, &br);
    g_row = (br.top + br.bottom) / 2;
    Pump(300);
    g_rec = true;
    RECT wr;
    GetWindowRect(w, &wr);
    for (int i = 0; i < 120; i++) {  // ida y vuelta, 12 píxeles cada 8 ms
        int d = i < 60 ? i : 120 - i;
        SetWindowPos(w, 0, wr.left + d * 12, wr.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        Pump(8);
    }
    Pump(200);
    g_rec = false;
    Pump(50);
    std::map<int, int> gaps;  // distancia entre el borde derecho de la ventana y el círculo rojo
    for (auto& r : g_rows) {
        int edge = -1, red = -1;
        for (int x = (int)r.size() - 1; x > 0 && edge < 0; x--) {
            DWORD p = r[x] & 0xFFFFFF;
            if (p != 0x464B55 && x > 1 && (r[x - 1] & 0xFFFFFF) != 0x464B55) edge = x;
        }
        for (int x = 0; x < (int)r.size() && red < 0; x++) {
            int R = r[x] >> 16 & 255, G = r[x] >> 8 & 255, B = r[x] & 255;
            if (R > 180 && G < 120 && B < 120) red = x;
        }
        if (edge > 0) gaps[red < 0 ? -1 : edge - red]++;
    }
    printf("arrastre: %d fotogramas; distancia borde-rojo:cuenta ", (int)g_rows.size());
    for (auto& g : gaps) printf("%d:%d ", g.first, g.second);
    printf("\n");
    g_quit = true;
    th.join();

    Click(w, 2);  // verde
    Pump(700);
    printf("verde: maximizada=%d barrita=%d\n", IsZoomed(w), IsWindowVisible(Bar(w)));
    Shot("b_max.bmp", title());
    Click(w, 2);
    Pump(700);
    printf("verde otra vez: maximizada=%d\n", IsZoomed(w));
    Click(w, 1);  // amarillo
    Pump(900);
    printf("amarillo: minimizada=%d barrita=%d\n", IsIconic(w), IsWindowVisible(Bar(w)));
    ShowWindow(w, SW_RESTORE);
    Pump(900);
    printf("restaurada: barrita=%d\n", IsWindowVisible(Bar(w)));
    Click(w, 0);  // rojo
    Pump(300);
    printf("rojo: pidio cerrar=%d\n", g_closed);

    HWND main = FindWindow(L"GenieEffectMain", L"GenieEffect");
    DWORD pid = 0;
    GetWindowThreadProcessId(main, &pid);
    AllowSetForegroundWindow(pid);
    PostMessage(main, RegisterWindowMessage(L"GenieEffect.Show"), 0, 0);
    Pump(700);
    HWND p = FindWindow(L"GenieEffectPanel", 0);
    printf("panel: visible=%d\n", p && IsWindowVisible(p));
    if (p && IsWindowVisible(p)) Shot("panel.bmp", Frame(p));
    PostMessage(p, WM_CLOSE, 0, 0);
    DestroyWindow(w);
    DestroyWindow(g_back);
    return 0;
}
