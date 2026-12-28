// Mide el flash: graba CADA fotograma presentado (Desktop Duplication) de una ventana propia sobre fondo neutro.
// Uso: test.exe [ms] [cap|nocap] [titulo de ventana ajena]   -> imprime la superficie visible por fotograma y guarda hojas min.bmp / res.bmp / max.bmp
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
#include <atomic>
#include <algorithm>
#include <thread>
#include <vector>
#pragma comment(lib,"user32")
#pragma comment(lib,"gdi32")
#pragma comment(lib,"dwmapi")
#pragma comment(lib,"d3d11")
#pragma comment(lib,"dxgi")
static const int STEP = 8;
struct Frame { double t; int cov; std::vector<DWORD> px; };
static HWND g_back; static DWORD g_ext; static RECT g_area; static int GW, GH; static std::atomic<bool> g_rec{false}, g_quit{false}, g_ready{false}; static std::vector<Frame> g_frames;
static LARGE_INTEGER F; static double Ms(LONGLONG q){ return q*1000.0/F.QuadPart; } static double Now(){ LARGE_INTEGER t; QueryPerformanceCounter(&t); return Ms(t.QuadPart); }

static void Capture() {
    IDXGIFactory1* fac = 0; CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&fac); IDXGIAdapter1* ad = 0; IDXGIOutputDuplication* dup = 0; ID3D11Device* dev = 0; ID3D11DeviceContext* ctx = 0;
    for (UINT i = 0; !dup && fac->EnumAdapters1(i, &ad) == S_OK; i++) { IDXGIOutput* o = 0;
        for (UINT j = 0; !dup && ad->EnumOutputs(j, &o) == S_OK; j++) { DXGI_OUTPUT_DESC d; o->GetDesc(&d); if (d.DesktopCoordinates.left || d.DesktopCoordinates.top) continue;
            if (FAILED(D3D11CreateDevice(ad, D3D_DRIVER_TYPE_UNKNOWN, 0, 0, 0, 0, D3D11_SDK_VERSION, &dev, 0, &ctx))) continue;
            IDXGIOutput1* o1 = 0; o->QueryInterface(__uuidof(IDXGIOutput1), (void**)&o1); HRESULT hr = o1->DuplicateOutput(dev, &dup); if (FAILED(hr)) printf("DuplicateOutput %08lx\n", hr); } }
    if (!dup) { printf("sin duplicacion de escritorio\n"); g_ready = true; return; }
    ID3D11Texture2D* st = 0; g_ready = true;
    while (!g_quit) {
        DXGI_OUTDUPL_FRAME_INFO in; IDXGIResource* res = 0; HRESULT hr = dup->AcquireNextFrame(20, &in, &res); if (hr != S_OK) { if (hr == DXGI_ERROR_ACCESS_LOST) { printf("duplicacion perdida\n"); return; } continue; }
        if (g_rec && in.LastPresentTime.QuadPart) {
            ID3D11Texture2D* t = 0; res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t); D3D11_TEXTURE2D_DESC d; t->GetDesc(&d);
            if (!st) { d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.MiscFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; dev->CreateTexture2D(&d, 0, &st); }
            ctx->CopyResource(st, t); t->Release(); D3D11_MAPPED_SUBRESOURCE m;
            if (st && ctx->Map(st, 0, D3D11_MAP_READ, 0, &m) == S_OK) {
                Frame f; f.t = Ms(in.LastPresentTime.QuadPart); f.cov = 0; f.px.resize(GW * GH);
                for (int y = 0; y < GH; y++) for (int x = 0; x < GW; x++) { DWORD c = *(DWORD*)((BYTE*)m.pData + (g_area.top + y * STEP) * m.RowPitch + (g_area.left + x * STEP) * 4) & 0xFFFFFF; f.px[y * GW + x] = c;
                    int b = c & 255, g = c >> 8 & 255, r = c >> 16; f.cov += (r - b > 60) || (b - r > 60); }   // amarillo o azul del tablero
                ctx->Unmap(st, 0); g_frames.push_back(std::move(f)); } }
        if (res) res->Release(); dup->ReleaseFrame(); }
}
static LRESULT CALLBACK VP(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) { PAINTSTRUCT p; HDC d = BeginPaint(h, &p); RECT r; GetClientRect(h, &r);
        for (int y = 0; y < r.bottom; y += 60) for (int x = 0; x < r.right; x += 60) { RECT q = { x, y, x + 60, y + 60 }; HBRUSH b = CreateSolidBrush(((x + y) / 60) & 1 ? RGB(30, 90, 200) : RGB(240, 200, 60)); FillRect(d, &q, b); DeleteObject(b); }
        EndPaint(h, &p); return 0; }
    return DefWindowProc(h, m, w, l); }
static void Pump(double ms) { double e = Now() + ms; MSG m; do { while (PeekMessage(&m, 0, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessage(&m); } if (Now() < e) MsgWaitForMultipleObjects(0, 0, 0, 1, QS_ALLINPUT); } while (Now() < e); }
static bool Covered() { for (int i = 1; i < 12; i++) for (int j = 1; j < 12; j++) { POINT p = { g_area.left + (g_area.right - g_area.left) * i / 12, g_area.top + (g_area.bottom - g_area.top) * j / 12 }; DWORD id = 0; GetWindowThreadProcessId(GetAncestor(WindowFromPoint(p), GA_ROOT), &id); if (id != GetCurrentProcessId() && (!g_ext || id != g_ext)) return false; } return true; }
static void Sheet(const char* f, const std::vector<int>& pick) {      // 4 columnas, cada celda a 1/2 de la rejilla
    int cw = GW / 2, ch = GH / 2, W = (cw + 4) * 4, H = (ch + 4) * (((int)pick.size() + 3) / 4); std::vector<DWORD> o(W * H, 0xFFFFFF);
    for (size_t k = 0; k < pick.size(); k++) for (int y = 0; y < ch; y++) for (int x = 0; x < cw; x++) o[((int)k / 4 * (ch + 4) + y) * W + (int)(k % 4) * (cw + 4) + x] = g_frames[pick[k]].px[y * 2 * GW + x * 2];
    BITMAPINFOHEADER bi = { 40, W, -H, 1, 32 }; BITMAPFILEHEADER fh = { 0x4D42, (DWORD)(54 + W * H * 4), 0, 0, 54 }; FILE* q = fopen(f, "wb"); fwrite(&fh, 14, 1, q); fwrite(&bi, 40, 1, q); fwrite(o.data(), 4, o.size(), q); fclose(q); }
template <class Fn> static void Take(const char* name, double ms, Fn act) {
    Pump(400); if (!Covered()) { printf("%s: descartada, otra ventana delante\n", name); act(); Pump(ms + 500); return; }
    g_frames.clear(); g_frames.reserve(400); g_rec = true; Pump(30); double t0 = Now(); act(); double blocked = Now() - t0; Pump(ms + 350); g_rec = false; Pump(40);
    if (!Covered()) { printf("%s: descartada\n", name); return; }
    int n = (int)g_frames.size(), full = 1, flashes = 0; for (auto& f : g_frames) full = std::max(full, f.cov);
    printf("%s: llamada %.1f ms, %d fotogramas\n  ", name, blocked, n);
    for (int i = 0; i < n; i++) { double d = i ? (g_frames[i].cov - g_frames[i - 1].cov) * 100.0 / full : 0; bool bad = d > 25 || d < -25; flashes += bad; printf("%.0f:%d%s ", g_frames[i].t - t0, g_frames[i].cov * 100 / full, bad ? "<<" : ""); }
    printf("\n  SALTOS=%d\n", flashes);
    std::vector<int> pick; for (int i = 0; i < std::min(n, 12); i++) pick.push_back(i); for (int i = std::max(12, n - 12); i < n; i++) pick.push_back(i); char f[64]; sprintf(f, "%s.bmp", name); if (n) Sheet(f, pick); }
int main(int c, char** v) {
    setvbuf(stdout, 0, _IONBF, 0); double ms = c > 1 ? atof(v[1]) : 420; QueryPerformanceFrequency(&F); SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HINSTANCE hi = GetModuleHandle(0); WNDCLASS b = {}; b.lpfnWndProc = DefWindowProc; b.hInstance = hi; b.lpszClassName = L"GTBack"; b.hbrBackground = CreateSolidBrush(RGB(70, 75, 85)); RegisterClass(&b);
    WNDCLASS k = {}; k.lpfnWndProc = VP; k.hInstance = hi; k.lpszClassName = L"GTWin"; k.hCursor = LoadCursor(0, IDC_ARROW); RegisterClass(&k);
    SystemParametersInfo(SPI_GETWORKAREA, 0, &g_area, 0); GW = (g_area.right - g_area.left) / STEP; GH = (g_area.bottom - g_area.top) / STEP; const UINT z = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE;
    g_back = CreateWindowEx(0, L"GTBack", L"Genie fondo", WS_POPUP | WS_VISIBLE, g_area.left, g_area.top, g_area.right - g_area.left, g_area.bottom - g_area.top, 0, 0, hi, 0); SetWindowPos(g_back, HWND_TOPMOST, 0, 0, 0, 0, z); SetWindowPos(g_back, HWND_NOTOPMOST, 0, 0, 0, 0, z);
    HWND w = CreateWindowEx(0, L"GTWin", L"Genie prueba", WS_OVERLAPPEDWINDOW | (c > 3 ? 0 : WS_VISIBLE), 300, 150, 1500, 1000, 0, 0, hi, 0);
    if (c > 3) { HWND x = FindWindowA(0, v[3]); if (!x) { printf("no encuentro la ventana\n"); return 1; } w = x; GetWindowThreadProcessId(w, &g_ext); SetWindowPos(w, 0, 300, 150, 1500, 1000, SWP_NOZORDER | SWP_NOACTIVATE); }
    const bool cap = c < 3 || strcmp(v[2], "nocap"); auto Show = [&](int k) { if (g_ext) ShowWindowAsync(w, k); else ShowWindow(w, k); };
    SetWindowPos(w, HWND_TOPMOST, 0, 0, 0, 0, z); SetWindowPos(w, HWND_NOTOPMOST, 0, 0, 0, 0, z); SetForegroundWindow(w);
    std::thread th; if (cap) th = std::thread(Capture); while (cap && !g_ready) Sleep(5); Pump(1800);
    if (c > 2 && !strcmp(v[2], "kill")) {   // GenieEffect muere a mitad de restaurar: la DLL debe mostrar la ventana
        int k1 = 0, k2 = 0; Show(SW_MINIMIZE); Pump(ms + 500); Show(SW_RESTORE); Pump(ms * .4); DwmGetWindowAttribute(w, DWMWA_CLOAKED, &k1, 4);
        system("taskkill /f /im GenieEffect.exe >nul"); Pump(1000); DwmGetWindowAttribute(w, DWMWA_CLOAKED, &k2, 4);
        printf("muerte a mitad: oculta antes=%d, despues=%d\n", k1, k2); g_quit = true; if (cap) th.join(); return 0; }
    for (int i = 0; i < 2; i++) { char a[16], r[16]; sprintf(a, "min%d", i); sprintf(r, "res%d", i); Take(a, ms, [&] { Show(SW_MINIMIZE); }); Take(r, ms, [&] { Show(SW_RESTORE); }); }
    Take("max", 300, [&] { Show(SW_MAXIMIZE); }); Take("maxmin", ms, [&] { Show(SW_MINIMIZE); }); Take("maxres", ms, [&] { Show(SW_RESTORE); });
    int cl = 0; for (int i = 0; i < 12; i++) { Show(i & 1 ? SW_RESTORE : SW_MINIMIZE); Pump(ms * .35); } Pump(ms * 1.5 + 100); DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cl, 4); printf("tras 12 inversiones: minimizada=%d oculta=%d\n", IsIconic(w), cl);
    g_quit = true; if (cap) th.join(); if (!g_ext) DestroyWindow(w); DestroyWindow(g_back); return 0; }
