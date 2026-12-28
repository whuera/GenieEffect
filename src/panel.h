// Panel de ajustes: la ventanita que sale junto al reloj.
// Licencia MIT. Ver LICENSE. Este archivo se incluye desde main.cpp.
//
// Los interruptores son casillas y botones de opción normales de Windows; solo cambiamos cómo se pintan
// (NM_CUSTOMDRAW). Así el teclado, el foco y los lectores de pantalla funcionan sin escribir nada más.
//
// Cada cambio se aplica y se guarda al momento. No hay botón de aceptar.
#pragma once
#include <windowsx.h>
#include <commctrl.h>

namespace Gdiplus {
using std::max;
using std::min;
}  // namespace Gdiplus

#include <gdiplus.h>
#pragma comment(lib, "gdiplus")
#pragma comment(lib, "comctl32")
// NM_CUSTOMDRAW en botones necesita la versión 6 de los controles comunes.
#pragma comment(                                                                                                       \
    linker,                                                                                                            \
    "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

class Panel {
    enum Id { GENIE = 100, FAST, NORMAL, SLOW, ROUND, MAC, WIN, AUTORUN, QUIT };

    enum Style { Toggle, Segment, Link };

    struct Control {
        int id;
        Style style;
        const wchar_t* text;
        float x, y, w, h;  // a 96 ppp
        bool group;        // empieza un grupo de opciones
    };

    static constexpr float W = 348, H = 414;
    static constexpr Control kControls[] = {
        {GENIE, Toggle, L"Efecto genio", 280, 92, 44, 22, true},
        {FAST, Segment, L"R\u00E1pido", 32, 134, 92, 30, true},
        {NORMAL, Segment, L"Normal", 128, 134, 92, 30, false},
        {SLOW, Segment, L"Lento", 224, 134, 92, 30, false},
        {ROUND, Toggle, L"Botones redondos", 280, 206, 44, 22, true},
        {MAC, Segment, L"Orden de macOS", 32, 248, 140, 30, true},
        {WIN, Segment, L"Orden de Windows", 176, 248, 140, 30, false},
        {AUTORUN, Toggle, L"Iniciar con Windows", 280, 316, 44, 22, true},
        {QUIT, Link, L"Salir de GenieEffect", 16, 370, 150, 30, true},
    };

    HWND wnd_ = nullptr;
    int dpi_ = 96;
    bool dark_ = false;
    ULONG_PTR gdip_ = 0;
    DWORD closed_ = 0;

    int Px(float v) const { return (int)(v * dpi_ / 96 + .5f); }

    static Gdiplus::Color C(DWORD rgb, BYTE a = 255) {
        return Gdiplus::Color(a, (BYTE)(rgb >> 16), (BYTE)(rgb >> 8), (BYTE)rgb);
    }

    DWORD Pick(DWORD light, DWORD dark) const { return dark_ ? dark : light; }

    static void Round(Gdiplus::GraphicsPath& p, Gdiplus::RectF r, float rad) {
        const float d = std::min(rad * 2, std::min(r.Width, r.Height));
        p.AddArc(r.X, r.Y, d, d, 180, 90);
        p.AddArc(r.GetRight() - d, r.Y, d, d, 270, 90);
        p.AddArc(r.GetRight() - d, r.GetBottom() - d, d, d, 0, 90);
        p.AddArc(r.X, r.GetBottom() - d, d, d, 90, 90);
        p.CloseFigure();
    }

    void Fill(Gdiplus::Graphics& g, Gdiplus::RectF r, float rad, Gdiplus::Color fill,
              Gdiplus::Color line = Gdiplus::Color(0, 0, 0, 0)) const {
        Gdiplus::GraphicsPath p;
        Round(p, r, rad);
        Gdiplus::SolidBrush b(fill);
        g.FillPath(&b, &p);
        if (line.GetA()) {
            Gdiplus::Pen pen(line, std::max(1.f, dpi_ / 96.f));
            g.DrawPath(&pen, &p);
        }
    }

    void Text(Gdiplus::Graphics& g, const wchar_t* s, Gdiplus::RectF r, float size, DWORD color, bool bold = false,
              bool center = false) const {
        Gdiplus::FontFamily fam(L"Segoe UI");
        Gdiplus::Font f(&fam, size * dpi_ / 96, bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular,
                        Gdiplus::UnitPixel);
        Gdiplus::SolidBrush b(C(color));
        Gdiplus::StringFormat sf;
        sf.SetAlignment(center ? Gdiplus::StringAlignmentCenter : Gdiplus::StringAlignmentNear);
        sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        sf.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
        g.DrawString(s, -1, &f, r, &sf, &b);
    }

    Gdiplus::RectF R(float x, float y, float w, float h) const {
        return {(float)Px(x), (float)Px(y), (float)Px(w), (float)Px(h)};
    }

    static void Setup(Gdiplus::Graphics& g) {
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);
    }

    DWORD Back() const { return Pick(0xF3F3F3, 0x202020); }

    DWORD Card() const { return Pick(0xFFFFFF, 0x2D2D2D); }

    DWORD Ink() const { return Pick(0x1B1B1B, 0xFFFFFF); }

    DWORD Soft() const { return Pick(0x5F5F5F, 0xC2C2C2); }

    DWORD Accent() const { return Pick(0x0067C0, 0x4CC2FF); }

    // Fondo, tarjetas y textos fijos.
    void PaintBack(HDC dc) const {
        Gdiplus::Graphics g(dc);
        Setup(g);
        g.Clear(C(Back()));
        const auto line = C(Pick(0x000000, 0xFFFFFF), 20);
        DrawIconEx(dc, Px(20), Px(18), icon_, Px(32), Px(32), 0, nullptr, DI_NORMAL);
        Text(g, L"GenieEffect", R(62, 12, 260, 24), 16, Ink(), true);
        Text(g, L"Un toque de macOS en tus ventanas", R(62, 34, 270, 20), 12, Soft());
        Fill(g, R(16, 70, 316, 108), 8, C(Card()), line);
        Text(g, L"Efecto genio", R(30, 82, 240, 22), 14, Ink());
        Text(g, L"Al minimizar y restaurar", R(30, 102, 240, 20), 12, Soft());
        Fill(g, R(16, 184, 316, 108), 8, C(Card()), line);
        Text(g, L"Botones redondos", R(30, 196, 240, 22), 14, Ink());
        Text(g, L"Cerrar, minimizar y maximizar", R(30, 216, 240, 20), 12, Soft());
        Fill(g, R(16, 298, 316, 58), 8, C(Card()), line);
        Text(g, L"Iniciar con Windows", R(30, 306, 240, 22), 14, Ink());
        Text(g, L"Se abre en segundo plano", R(30, 325, 240, 20), 12, Soft());
    }

    // Pinta un interruptor, una opción o el enlace de salir según su estado.
    void PaintControl(const NMCUSTOMDRAW& d) const {
        const Control* c = nullptr;
        for (auto& k : kControls)
            if ((UINT_PTR)k.id == d.hdr.idFrom) c = &k;
        if (!c) return;
        const RECT rc = d.rc;
        const int w = rc.right - rc.left, h = rc.bottom - rc.top;
        const bool on = SendMessageW(d.hdr.hwndFrom, BM_GETCHECK, 0, 0) == BST_CHECKED,
                   hot = (d.uItemState & CDIS_HOT) != 0, down = (d.uItemState & CDIS_SELECTED) != 0,
                   off = (d.uItemState & CDIS_DISABLED) != 0,
                   focus = (d.uItemState & CDIS_FOCUS) && !(SendMessageW(wnd_, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
        HDC mem = CreateCompatibleDC(d.hdc);
        HBITMAP bmp = CreateCompatibleBitmap(d.hdc, w, h), old = (HBITMAP)SelectObject(mem, bmp);
        {
            Gdiplus::Graphics g(mem);
            Setup(g);
            g.Clear(C(c->style == Link ? Back() : Card()));
            const float k = dpi_ / 96.f, m = k;
            const Gdiplus::RectF r(m, m, w - 2 * m, h - 2 * m);
            const DWORD accent = off ? Pick(0xBFBFBF, 0x545454) : Accent(),
                        onAccent = Pick(0xFFFFFF, off ? 0xA0A0A0 : 0x000000);
            if (c->style == Toggle) {
                const float rad = r.Height / 2, dot = (hot ? 7.f : 6.f) * k;
                if (on)
                    Fill(g, r, rad, C(accent, hot ? 230 : 255));
                else
                    Fill(g, r, rad, C(Pick(0x000000, 0xFFFFFF), hot ? 16 : 8), C(Pick(0x858585, 0x9A9A9A)));
                const float cx = on ? r.GetRight() - rad : r.X + rad, cy = r.Y + rad;
                Gdiplus::SolidBrush b(C(on ? onAccent : Pick(0x5C5C5C, 0xCFCFCF)));
                g.FillEllipse(&b, cx - dot, cy - dot, dot * 2, dot * 2);
            } else if (c->style == Segment) {
                if (on)
                    Fill(g, r, 5 * k, C(accent, hot && !off ? 230 : 255));
                else
                    Fill(g, r, 5 * k,
                         C(Pick(0x000000, 0xFFFFFF), down  ? 6
                                                     : hot ? 18
                                                           : 10),
                         C(Pick(0x000000, 0xFFFFFF), 22));
                Text(g, c->text, r, 12.5f, on ? onAccent : off ? Pick(0xA0A0A0, 0x777777) : Ink(), false, true);
            } else {
                if (hot || down) Fill(g, r, 5 * k, C(Pick(0x000000, 0xFFFFFF), down ? 10 : 18));
                Text(g, c->text, r, 12.5f, Ink(), false, true);
            }
            if (focus) {
                Gdiplus::GraphicsPath p;
                Round(p, r, c->style == Toggle ? r.Height / 2 : 5 * k);
                Gdiplus::Pen pen(C(Ink()), 2 * k);
                g.DrawPath(&pen, &p);
            }
        }
        BitBlt(d.hdc, rc.left, rc.top, w, h, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
    }

    // Lleva la configuración actual a los controles.
    void Sync() const {
        const auto set = [&](int id, bool on) {
            SendDlgItemMessageW(wnd_, id, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
        };
        set(GENIE, g_cfg.enabled);
        set(FAST, g_cfg.durationMs == 300);
        set(NORMAL, g_cfg.durationMs == 420);
        set(SLOW, g_cfg.durationMs == 800);
        set(ROUND, g_cfg.buttons);
        set(MAC, !g_cfg.winOrder);
        set(WIN, g_cfg.winOrder);
        set(AUTORUN, Autorun());
        for (int id : {FAST, NORMAL, SLOW}) EnableWindow(GetDlgItem(wnd_, id), g_cfg.enabled);
        for (int id : {MAC, WIN}) EnableWindow(GetDlgItem(wnd_, id), g_cfg.buttons);
        RedrawWindow(wnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
    }

    void Command(int id) {
        switch (id) {
        case GENIE:
            SetGenie(!g_cfg.enabled);
            break;
        case FAST:
            SetSpeed(300);
            break;
        case NORMAL:
            SetSpeed(420);
            break;
        case SLOW:
            SetSpeed(800);
            break;
        case ROUND:
            SetButtons(!g_cfg.buttons);
            break;
        case MAC:
            SetOrder(false);
            break;
        case WIN:
            SetOrder(true);
            break;
        case AUTORUN:
            SetAutorun(!Autorun());
            break;
        case QUIT:
            Hide();
            PostMessageW(owner_, WM_CLOSE, 0, 0);
            return;
        case IDCANCEL:
            Hide();
            return;  // tecla Esc
        default:
            return;
        }
        Sync();
    }

    static LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
        Panel* p = (Panel*)GetWindowLongPtrW(h, GWLP_USERDATA);
        if (p) switch (m) {
            case WM_ERASEBKGND:
                return 1;
            case WM_PAINT: {
                PAINTSTRUCT ps;
                HDC dc = BeginPaint(h, &ps);
                RECT r;
                GetClientRect(h, &r);
                HDC mem = CreateCompatibleDC(dc);
                HBITMAP bmp = CreateCompatibleBitmap(dc, r.right, r.bottom), old = (HBITMAP)SelectObject(mem, bmp);
                p->PaintBack(mem);
                BitBlt(dc, 0, 0, r.right, r.bottom, mem, 0, 0, SRCCOPY);
                SelectObject(mem, old);
                DeleteObject(bmp);
                DeleteDC(mem);
                EndPaint(h, &ps);
                return 0;
            }
            case WM_NOTIFY: {
                auto* d = (NMCUSTOMDRAW*)l;
                if (d->hdr.code == NM_CUSTOMDRAW && d->dwDrawStage == CDDS_PREPAINT) {
                    p->PaintControl(*d);
                    return CDRF_SKIPDEFAULT;
                }
                break;
            }
            case WM_COMMAND:
                if (HIWORD(w) == BN_CLICKED) p->Command(LOWORD(w));
                return 0;
            case WM_ACTIVATE:
                if (LOWORD(w) == WA_INACTIVE) p->Hide();  // se cierra al hacer clic fuera
                return 0;
            case WM_SETTINGCHANGE:
                if (IsWindowVisible(h)) {
                    p->ReadTheme();
                    p->Sync();
                }
                return 0;
            case WM_CLOSE:
                p->Hide();
                return 0;
            }
        return DefWindowProcW(h, m, w, l);
    }

    void ReadTheme() {
        DWORD v = 1, n = sizeof v;
        RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &n);
        dark_ = v == 0;
    }

    HWND owner_ = nullptr;
    HICON icon_ = nullptr;

public:
    bool Init(HINSTANCE hi, HWND owner) {
        owner_ = owner;
        Gdiplus::GdiplusStartupInput in;
        Gdiplus::GdiplusStartup(&gdip_, &in, nullptr);
        INITCOMMONCONTROLSEX ic = {sizeof ic, ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&ic);
        WNDCLASSW wc = {};
        wc.style = CS_DROPSHADOW;
        wc.lpfnWndProc = Proc;
        wc.hInstance = hi;
        wc.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW);
        wc.lpszClassName = L"GenieEffectPanel";
        RegisterClassW(&wc);
        wnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_CONTROLPARENT, wc.lpszClassName,
                               L"Ajustes de GenieEffect", WS_POPUP | WS_CLIPCHILDREN, 0, 0, 10, 10, nullptr, nullptr,
                               hi, nullptr);
        if (!wnd_) return false;
        SetWindowLongPtrW(wnd_, GWLP_USERDATA, (LONG_PTR)this);
        const DWORD corner = 2 /*DWMWCP_ROUND*/;
        DwmSetWindowAttribute(wnd_, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &corner, sizeof corner);
        for (auto& c : kControls) {
            const DWORD kind = c.style == Toggle    ? BS_AUTOCHECKBOX
                               : c.style == Segment ? BS_AUTORADIOBUTTON
                                                    : BS_PUSHBUTTON;
            CreateWindowExW(0, L"BUTTON", c.text, WS_CHILD | WS_VISIBLE | kind | (c.group ? WS_GROUP | WS_TABSTOP : 0),
                            0, 0, 10, 10, wnd_, (HMENU)(INT_PTR)c.id, hi, nullptr);
        }
        return true;
    }

    // Sale en la esquina inferior derecha del monitor donde está el ratón, junto al reloj.
    void Show() {
        if (!wnd_) return;
        POINT cur;
        GetCursorPos(&cur);
        MONITORINFO mi = {};
        mi.cbSize = sizeof mi;
        GetMonitorInfoW(MonitorFromPoint(cur, MONITOR_DEFAULTTOPRIMARY), &mi);
        SetWindowPos(wnd_, nullptr, mi.rcWork.left, mi.rcWork.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        dpi_ = (int)GetDpiForWindow(wnd_);
        if (icon_) DestroyIcon(icon_);
        icon_ = MakeIcon(Px(32));  // al tamaño justo, para que no salga dentado
        ReadTheme();
        for (auto& c : kControls)
            SetWindowPos(GetDlgItem(wnd_, c.id), nullptr, Px(c.x), Px(c.y), Px(c.w), Px(c.h),
                         SWP_NOZORDER | SWP_NOACTIVATE);
        Sync();
        SetWindowPos(wnd_, HWND_TOPMOST, mi.rcWork.right - Px(W + 12), mi.rcWork.bottom - Px(H + 12), Px(W), Px(H),
                     SWP_SHOWWINDOW);
        SetForegroundWindow(wnd_);
        SetFocus(GetDlgItem(wnd_, GENIE));
        UpdateWindow(wnd_);
    }

    void Hide() {
        if (!wnd_ || !IsWindowVisible(wnd_)) return;
        ShowWindow(wnd_, SW_HIDE);
        closed_ = GetTickCount();
    }

    // Clic en el icono: abre o cierra. Al pulsar el icono el panel ya se ha cerrado por perder el foco; sin esta espera
    // se volvería a abrir enseguida.
    void Toggled() {
        if (IsWindowVisible(wnd_))
            Hide();
        else if (GetTickCount() - closed_ > 300)
            Show();
    }

    bool Handle(MSG* m) const { return wnd_ && IsWindowVisible(wnd_) && IsDialogMessageW(wnd_, m); }

    HWND Window() const { return wnd_; }

    void Close() {
        if (wnd_) DestroyWindow(wnd_);
        wnd_ = nullptr;
        if (gdip_) Gdiplus::GdiplusShutdown(gdip_);
        gdip_ = 0;
    }
};

static Panel g_panel;
