// Botones redondos de cerrar, minimizar y maximizar, sobre los nativos de cada ventana.
// Licencia MIT. Ver LICENSE. Este archivo se incluye desde main.cpp.
//
// No se modifica ninguna app. Cada ventana recibe una pequeña ventana nuestra (la "barrita") colocada justo encima de
// sus botones. Si GenieEffect se cierra o falla, las barritas desaparecen con él y los botones nativos siguen ahí.
//
// Tres problemas y cómo se resuelven
//   Dónde están los botones   Cada app los dibuja a su manera. Le preguntamos qué hay en cada punto (WM_NCHITTEST),
//                             lo mismo que hace Windows para saber qué pulsa el ratón.
//   Taparlos sin parche       Se estira una columna de la propia barra de título, en vivo, con las miniaturas de DWM.
//   Seguir a la ventana       GenieHook.dll avisa en cuanto se mueve. Donde no hay DLL, se usa un WinEvent por hilo.
#pragma once

static UINT g_msgFollow;                               // DLL -> barrita: "mi ventana se ha movido"
static const wchar_t kBarProp[] = L"GenieEffect.Bar";  // propiedad con la que la DLL encuentra la barrita

class CaptionButtons {
public:
    enum Kind { Close, Minimize, Zoom };

    // Medidas en píxeles a 96 ppp. Se escalan con el monitor de cada ventana.
    static constexpr float kDiameter = 14, kPitch = 22, kMargin = 13, kPad = 2;

private:
    struct Zone {
        int left = 0, top = 0, right = 0, bottom = 0;  // relativa a la esquina superior derecha de la ventana
        bool min = false, max = false;

        bool operator==(const Zone& o) const {
            return left == o.left && top == o.top && right == o.right && bottom == o.bottom && min == o.min &&
                   max == o.max;
        }
    };

    struct Item {
        HWND target = nullptr, bar = nullptr;
        Zone zone;
        int dpi = 96, hot = -1, down = -1;
        bool zoomed = false, square = false, inside = false, active = false, hidden = false, suppressed = false;
        int drawn = -1;  // último dibujo puesto, para no repetirlo
        SIZE size{};
        HWINEVENTHOOK follow = nullptr;
        HTHUMBNAIL patchId = nullptr;
        ComPtr<IDCompositionTarget> comp;
        ComPtr<IDCompositionVisual2> root, patch, face;
    };

    ID3D11DeviceContext* ctx_ = nullptr;
    IDCompositionDesktopDevice* dc_ = nullptr;
    PFN_SharedThumb shared_ = nullptr;
    std::unordered_map<HWND, std::unique_ptr<Item>> items_;
    std::unordered_map<int, ComPtr<IDCompositionSurface>> cache_;

    struct Backoff {
        DWORD wait = 0, when = 0;
    };

    std::unordered_map<HWND, Backoff> retry_;  // ventanas en las que aún no hemos encontrado botones
    bool dirty_ = false;

    // Acoplada a un lado con Snap. IsWindowArranged existe en user32, pero no figura en las cabeceras del SDK.
    static bool Snapped(HWND h) {
        static const auto f =
            (BOOL(WINAPI*)(HWND))(void*)GetProcAddress(GetModuleHandleW(L"user32"), "IsWindowArranged");
        return f && f(h);
    }

    static bool Frame(HWND h, RECT* r) {
        return SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, r, sizeof *r)) && r->right > r->left;
    }

    static int HitTest(HWND h, int x, int y, bool* ok) {
        DWORD_PTR r = 0;
        *ok = SendMessageTimeoutW(h, WM_NCHITTEST, 0, MAKELPARAM(x, y), SMTO_ABORTIFHUNG | SMTO_BLOCK, 40, &r) != 0;
        return (int)r;
    }

    // Busca los botones recorriendo la barra de título de derecha a izquierda. Falla en ventanas sin botones, en apps
    // que no contestan y en las abiertas como administrador, que Windows no nos deja consultar.
    static bool Probe(HWND h, const RECT& f, int dpi, Zone* z) {
        const auto px = [&](float v) {
            return (int)(v * dpi / 96);
        };
        const int y = f.top + px(14), limit = std::max((int)f.left, (int)f.right - px(260));
        int left = INT_MAX, right = INT_MIN, closeL = INT_MAX, closeR = INT_MIN;
        for (int x = f.right - 2; x > limit; x -= 3) {
            bool ok;
            const int ht = HitTest(h, x, y, &ok);
            if (!ok) return false;
            if (ht == HTCLOSE || ht == HTMINBUTTON || ht == HTMAXBUTTON) {
                left = std::min(left, x), right = std::max(right, x);
                if (ht == HTCLOSE) closeL = std::min(closeL, x), closeR = std::max(closeR, x);
                z->min |= ht == HTMINBUTTON;
                z->max |= ht == HTMAXBUTTON;
            } else if (left != INT_MAX && left - x > px(24))
                break;  // ya hemos pasado los botones
        }
        if (closeL == INT_MAX) return false;
        const int cx = (closeL + closeR) / 2;
        int top = -1, bottom = -1;
        for (int i = 0; i < px(64); ++i) {
            bool ok;
            const bool hit = HitTest(h, cx, f.top + i, &ok) == HTCLOSE;
            if (!ok) return false;
            if (hit && top < 0) top = i;
            if (hit)
                bottom = i + 1;
            else if (top >= 0)
                break;
        }
        if (top < 0 || bottom - top < px(16)) return false;
        z->left = left - 2 - f.right;
        z->right = std::min(0, right + 3 - (int)f.right);
        z->top = top;
        z->bottom = bottom;
        // En las ventanas clásicas Windows responde con una medida antigua, más estrecha que lo que dibuja. La buena la
        // tiene DWM; en las apps con barra propia viene vacía y se ignora.
        RECT b{}, w{};
        if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CAPTION_BUTTON_BOUNDS, &b, sizeof b)) &&
            b.right - b.left > px(20) && GetWindowRect(h, &w)) {
            z->left = std::min(z->left, (int)(w.left + b.left - f.right));
            z->top = std::min(z->top, std::max(0, (int)(w.top + b.top - f.top)));
            z->bottom = std::max(z->bottom, (int)(w.top + b.bottom - f.top));
            z->right = 0;
        }
        // Los cuadros de diálogo solo tienen el botón de cerrar: se amplía la zona para que quepan los tres círculos.
        z->left = std::min(z->left, z->right - px(kPitch * 2 + kDiameter + kMargin * 1.6f));
        return true;
    }

    static bool Eligible(HWND h) {
        if (!g_cfg.buttons || !IsWindow(h) || !IsWindowVisible(h) || GetAncestor(h, GA_ROOT) != h) return false;
        const LONG s = GetWindowLongW(h, GWL_STYLE), ex = GetWindowLongW(h, GWL_EXSTYLE);
        if ((s & WS_CHILD) || (ex & WS_EX_TOOLWINDOW) || !(s & (WS_CAPTION | WS_SYSMENU | WS_THICKFRAME))) return false;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid == GetCurrentProcessId() || HookManager::ShellWindow(h) || HookManager::FullScreen(h)) return false;
        const std::wstring path = ProcessPath(h);
        return !path.empty() && !HookManager::IsGame(path) &&
               !g_cfg.exclude.count(path.substr(path.find_last_of(L'\\') + 1));
    }

    // ------------------------------------------------------------------------------------------------ dibujo
    struct Rgb {
        float r, g, b;
    };

    static float Seg(float x, float y, float ax, float ay, float bx, float by) {  // distancia de un punto a un segmento
        const float dx = bx - ax, dy = by - ay,
                    t = std::clamp(((x - ax) * dx + (y - ay) * dy) / (dx * dx + dy * dy), 0.f, 1.f);
        return hypotf(x - ax - t * dx, y - ay - t * dy);
    }

    // Símbolo de cada botón, en coordenadas de -1 a 1. Solo se ven al acercar el ratón.
    static bool Glyph(int kind, bool zoomed, float x, float y) {
        if (kind == Close)
            return std::min(Seg(x, y, -.33f, -.33f, .33f, .33f), Seg(x, y, -.33f, .33f, .33f, -.33f)) < .095f;
        if (kind == Minimize) return Seg(x, y, -.42f, 0, .42f, 0) < .1f;
        // Dos triángulos: hacia fuera para maximizar y hacia dentro para volver al tamaño normal.
        const float a = zoomed ? -1.f : 1.f, u = x * a, v = y * a;
        const float o = zoomed ? .44f : 0.f;
        const auto tri = [&](float px, float py) {
            return px > -.42f + o * .9f && py > -.42f + o * .9f && px + py < -.12f + o * 1.8f;
        };
        return zoomed ? tri(u, v) || tri(-u, -v) : tri(u, v) || tri(-u, -v);
    }

    // Color de un punto del círculo. Imita una gota de cristal: base de color, luz que se acumula abajo, reflejo arriba
    // y un borde algo más oscuro.
    static Rgb Shade(int kind, bool lit, bool pressed, float x, float y) {
        static const Rgb base[] = {{1.f, .36f, .33f}, {1.f, .74f, .17f}, {.17f, .80f, .28f}};
        Rgb c = lit ? base[kind] : Rgb{.67f, .68f, .70f};
        const float d = hypotf(x, y);
        const float glow = expf(-(x * x / .55f + (y - .62f) * (y - .62f) / .20f)) * .42f;
        const float hx = x / .60f, hy = (y + .50f) / .30f, spec = std::max(0.f, 1 - (hx * hx + hy * hy));
        const float shine = powf(spec, .7f) * (lit ? .62f : .38f);
        const float k =
            (1.f - .13f * Smooth((-y + .2f) * .8f)) * (1.f - .24f * Smooth((d - .78f) / .22f)) * (pressed ? .74f : 1.f);
        const auto mix = [&](float v) {
            v *= k;
            v += (1 - v) * glow;
            return v + (1 - v) * shine;
        };
        return {mix(c.r), mix(c.g), mix(c.b)};
    }

    // Dibuja los tres botones por software. Son muy pequeños y se guardan ya hechos, así que solo se paga una vez.
    // look: 0 = ventana inactiva, 1 = activa, 2 = con el ratón encima, 3..5 = pulsando el botón (look - 3).
    ComPtr<IDCompositionSurface> Draw(int dpi, int look, bool min, bool max, bool zoomed) {
        const int key = dpi | look << 12 | min << 16 | max << 17 | zoomed << 18 | g_cfg.winOrder << 19;
        auto& s = cache_[key];
        if (s) return s;
        const float k = dpi / 96.f, r = kDiameter * k / 2;
        const int w = (int)ceilf((kPitch * 2 + kDiameter + kPad * 2) * k), h = (int)ceilf((kDiameter + kPad * 2) * k);
        std::vector<DWORD> px(w * h);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const int slot = std::clamp((int)((x / k - kPad + (kPitch - kDiameter) / 2) / kPitch), 0, 2),
                          kind = KindAt(slot);
                const bool enabled = kind == Close || (kind == Minimize ? min : max);
                const bool lit = look > 0 && enabled, glyph = look >= 2 && enabled;
                float a = 0, cr = 0, cg = 0, cb = 0;
                for (int j = 0; j < 16; ++j) {  // 16 muestras por píxel: bordes suaves
                    const float u = ((x + (j % 4 + .5f) / 4) - (kPad + kDiameter / 2 + kPitch * slot) * k) / r;
                    const float v = ((y + (j / 4 + .5f) / 4) - (kPad + kDiameter / 2) * k) / r;
                    if (u * u + v * v > 1) continue;
                    Rgb c = Shade(kind, lit, look == 3 + kind, u, v);
                    if (glyph && Glyph(kind, zoomed, u, v)) c = {c.r * .34f, c.g * .30f, c.b * .30f};
                    a += 1, cr += c.r, cg += c.g, cb += c.b;
                }
                const auto b8 = [](float v) {
                    return (DWORD)std::clamp(v / 16 * 255 + .5f, 0.f, 255.f);
                };
                px[y * w + x] = b8(a) << 24 | b8(cr) << 16 | b8(cg) << 8 | b8(cb);
            }
        ComPtr<ID3D11Texture2D> tex;
        POINT off{};
        if (FAILED(
                dc_->CreateSurface(w, h, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_ALPHA_MODE_PREMULTIPLIED, s.GetAddressOf())))
            return nullptr;
        if (FAILED(s->BeginDraw(nullptr, __uuidof(ID3D11Texture2D), (void**)tex.GetAddressOf(), &off))) {
            s.Reset();
            return nullptr;
        }
        const D3D11_BOX box = {(UINT)off.x, (UINT)off.y, 0, (UINT)off.x + w, (UINT)off.y + h, 1};
        ctx_->UpdateSubresource(tex.Get(), 0, &box, px.data(), w * 4, 0);
        s->EndDraw();
        return s;
    }

    static int KindAt(int slot) {  // orden de izquierda a derecha
        static const int mac[] = {Close, Minimize, Zoom}, win[] = {Minimize, Zoom, Close};
        return g_cfg.winOrder ? win[slot] : mac[slot];
    }

    // Esquina superior izquierda del grupo de botones dentro de la barrita.
    static D2D_POINT_2F Origin(const Item& it) {
        const float k = it.dpi / 96.f, w = (kPitch * 2 + kDiameter + kPad * 2) * k, h = (kDiameter + kPad * 2) * k;
        return {floorf(it.size.cx - w - (kMargin - kPad) * k), floorf((it.size.cy - h) / 2)};
    }

    void Paint(Item& it) {
        const int look = it.down >= 0 && it.hot == it.down ? 3 + it.down
                         : it.inside || it.down >= 0       ? 2
                         : it.active                       ? 1
                                                           : 0;
        const int key =
            it.dpi | look << 12 | it.zone.min << 16 | it.zone.max << 17 | it.zoomed << 18 | g_cfg.winOrder << 19;
        if (key == it.drawn) return;
        if (auto s = Draw(it.dpi, look, it.zone.min, it.zone.max, it.zoomed)) it.face->SetContent(s.Get());
        it.drawn = key;
        dirty_ = true;
    }

    // Miniatura viva que estira dos píxeles de barra de título sobre la zona de los botones.
    bool MakePatch(HWND dest, HWND target, SIZE src, const Zone& z, RECT to, IDCompositionVisual2** out,
                   HTHUMBNAIL* id) {
        DWM_THUMBNAIL_PROPERTIES p = {};
        p.dwFlags =
            DWM_TNP_VISIBLE | DWM_TNP_RECTDESTINATION | DWM_TNP_RECTSOURCE | DWM_TNP_OPACITY | 0x4000000 /*ENABLE3D*/;
        p.fVisible = TRUE;
        p.opacity = 255;
        const LONG x = std::max<LONG>(2, src.cx + z.left - 4);
        p.rcSource = RECT{x, z.top, x + 2, z.bottom};
        p.rcDestination = to;
        void* v = nullptr;
        if (FAILED(shared_(dest, target, 2, &p, dc_, &v, id)) || !v) return false;
        const HRESULT hr = ((IUnknown*)v)->QueryInterface(__uuidof(IDCompositionVisual2), (void**)out);
        ((IUnknown*)v)->Release();
        return SUCCEEDED(hr);
    }

    // Respeta la forma de la ventana: deja ver su borde de un píxel y la esquina redondeada, que las ventanas
    // maximizadas y las acopladas no tienen.
    void Shape(HWND target, IDCompositionVisual2* v, RECT r, int dpi) {
        ComPtr<IDCompositionRectangleClip> c;
        if (FAILED(dc_->CreateRectangleClip(c.GetAddressOf()))) return;
        const bool square = IsZoomed(target) || Snapped(target);
        const float edge = square ? 0.f : 1.f, rad = square ? 0.f : 7.f * dpi / 96;
        c->SetLeft((float)r.left);
        c->SetTop(r.top + edge);
        c->SetRight(r.right - edge);
        c->SetBottom((float)r.bottom);
        c->SetTopRightRadiusX(rad);
        c->SetTopRightRadiusY(rad);
        v->SetBorderMode(DCOMPOSITION_BORDER_MODE_SOFT);
        v->SetClip(c.Get());
    }

    static SIZE SourceSize(HWND dest, HWND target) {
        SIZE s{};
        HTHUMBNAIL q = nullptr;
        if (SUCCEEDED(DwmRegisterThumbnail(dest, target, &q))) {
            DwmQueryThumbnailSourceSize(q, &s);
            DwmUnregisterThumbnail(q);
        }
        return s;
    }

    // ------------------------------------------------------------------------------------------------ colocación
    // Mide de nuevo los botones y rehace la barrita. Hace falta al maximizar, al cambiar de monitor o si la app cambia.
    bool Measure(Item& it) {
        RECT f;
        if (IsIconic(it.target) || !Frame(it.target, &f)) return false;
        Zone z;
        const int dpi = (int)GetDpiForWindow(it.target);
        if (!Probe(it.target, f, dpi, &z)) return false;
        const LONG s = GetWindowLongW(it.target, GWL_STYLE);
        z.min |= (s & WS_MINIMIZEBOX) != 0;
        z.max |= (s & WS_MAXIMIZEBOX) != 0;
        // Si nada cambió no se toca: rehacer el parche podría dejar un fotograma en blanco.
        if (it.patch && z == it.zone && dpi == it.dpi && (IsZoomed(it.target) != 0) == it.zoomed) return true;
        it.zone = z;
        it.dpi = dpi;
        it.zoomed = IsZoomed(it.target) != 0;
        it.size = {z.right - z.left, z.bottom - z.top};
        if (it.patch) it.root->RemoveVisual(it.patch.Get());
        if (it.patchId) DwmUnregisterThumbnail(it.patchId);
        it.patch.Reset();
        it.patchId = nullptr;
        if (!MakePatch(it.bar, it.target, SourceSize(it.bar, it.target), z, RECT{0, 0, it.size.cx, it.size.cy},
                       it.patch.GetAddressOf(), &it.patchId))
            return false;
        Shape(it.target, it.patch.Get(), RECT{0, 0, it.size.cx, it.size.cy}, dpi);
        it.square = IsZoomed(it.target) || Snapped(it.target);
        it.root->AddVisual(it.patch.Get(), FALSE, it.face.Get());  // detrás de los círculos
        const auto o = Origin(it);
        it.face->SetOffsetX(o.x);
        it.face->SetOffsetY(o.y);
        dirty_ = true;
        return true;
    }

    static bool ShouldShow(const Item& it) {
        int c = 0;
        DwmGetWindowAttribute(it.target, DWMWA_CLOAKED, &c, sizeof c);
        return !it.suppressed && !it.hidden && !c && IsWindowVisible(it.target) && !IsIconic(it.target) &&
               !HookManager::FullScreen(it.target);
    }

    // Coloca la barrita sobre los botones y justo por encima de su ventana, sin adelantar a las demás.
    void Place(Item& it) {
        RECT f;
        if (!ShouldShow(it) || !Frame(it.target, &f)) {
            if (IsWindowVisible(it.bar)) ShowWindow(it.bar, SW_HIDE);
            return;
        }
        if ((IsZoomed(it.target) != 0) != it.zoomed || (int)GetDpiForWindow(it.target) != it.dpi) {
            if (!Measure(it)) return;
        }
        const HWND fg = GetForegroundWindow();
        it.active = fg == it.target || (fg && GetAncestor(fg, GA_ROOTOWNER) == it.target);
        if ((IsZoomed(it.target) || Snapped(it.target)) != it.square) {
            it.square = !it.square;
            Shape(it.target, it.patch.Get(), RECT{0, 0, it.size.cx, it.size.cy}, it.dpi);
            dirty_ = true;
        }
        Paint(it);
        const bool top = (GetWindowLongW(it.target, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        const int x = f.right + it.zone.left, y = f.top + it.zone.top, w = it.size.cx, h = it.size.cy;
        const UINT flags =
            SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOCOPYBITS | (IsWindowVisible(it.bar) ? 0 : SWP_SHOWWINDOW);
        const HWND above = GetWindow(it.target, GW_HWNDPREV);
        if (above == it.bar) {  // ya está justo encima: solo se mueve
            SetWindowPos(it.bar, nullptr, x, y, w, h, flags | SWP_NOZORDER);
        } else if (above && (top || !(GetWindowLongW(above, GWL_EXSTYLE) & WS_EX_TOPMOST))) {
            SetWindowPos(it.bar, above, x, y, w, h, flags);  // detrás de la que tiene encima = delante de la suya
        } else {
            // Su ventana es la primera de su grupo. HWND_TOP no sirve: Windows lo ignora si no somos el programa
            // activo.
            SetWindowPos(it.bar, HWND_TOPMOST, x, y, w, h, flags);
            if (!top)
                SetWindowPos(it.bar, HWND_NOTOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
    }

    void Remove(HWND h) {
        auto i = items_.find(h);
        if (i == items_.end()) return;
        Item& it = *i->second;
        if (IsWindow(h)) RemovePropW(h, kBarProp);
        if (it.follow) UnhookWinEvent(it.follow);
        if (it.patchId) DwmUnregisterThumbnail(it.patchId);
        SetWindowLongPtrW(it.bar, GWLP_USERDATA, 0);
        const HWND bar = it.bar;
        items_.erase(i);
        DestroyWindow(bar);
        dirty_ = true;
    }

    // ------------------------------------------------------------------------------------------------ ratón
    static int HotAt(const Item& it, POINT p, bool* group) {
        const auto o = Origin(it);
        const float k = it.dpi / 96.f, x = (p.x - o.x) / k - kPad, y = (p.y - o.y) / k - kPad;
        *group = x > -4 && x < kPitch * 2 + kDiameter + 4 && y > -5 && y < kDiameter + 5;
        for (int i = 0; i < 3; ++i)
            if (hypotf(x - kPitch * i - kDiameter / 2, y - kDiameter / 2) < kDiameter / 2 + 3) return KindAt(i);
        return -1;
    }

    void Act(Item& it, int kind) {
        if (kind == Close)
            PostMessageW(it.target, WM_SYSCOMMAND, SC_CLOSE, 0);
        else if (kind == Minimize && it.zone.min)
            PostMessageW(it.target, WM_SYSCOMMAND, SC_MINIMIZE, 0);
        else if (kind == Zoom && it.zone.max)
            PostMessageW(it.target, WM_SYSCOMMAND, IsZoomed(it.target) ? SC_RESTORE : SC_MAXIMIZE, 0);
    }

    static LRESULT CALLBACK BarProc(HWND h, UINT m, WPARAM w, LPARAM l);
    static void CALLBACK OnMove(HWINEVENTHOOK, DWORD, HWND h, LONG obj, LONG, DWORD, DWORD);

public:
    bool Init(HINSTANCE hi, ID3D11DeviceContext* ctx, IDCompositionDesktopDevice* dc, PFN_SharedThumb shared) {
        ctx_ = ctx, dc_ = dc, shared_ = shared;
        WNDCLASSW wc = {};
        wc.lpfnWndProc = BarProc;
        wc.hInstance = hi;
        wc.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW);
        wc.lpszClassName = L"GenieEffectButtons";
        return RegisterClassW(&wc) != 0;
    }

    // Crea la barrita de una ventana o la actualiza. Con measure = true vuelve a buscar los botones.
    void Refresh(HWND h, bool measure) {
        if (!g_cfg.buttons || !h) return;
        auto i = items_.find(h);
        if (i == items_.end()) {
            // Muchas ventanas no tienen botones. Tras cada intento fallido se espera el doble, hasta 8 segundos.
            const DWORD now = GetTickCount();
            auto t = retry_.find(h);
            if (t != retry_.end() && (int)(now - t->second.when) < 0) return;
            Backoff& b = retry_[h];
            b.wait = std::min<DWORD>(b.wait ? b.wait * 2 : 250, 8000);
            b.when = now + b.wait;
            if (!Eligible(h)) return;
            int c = 0;
            DwmGetWindowAttribute(h, DWMWA_CLOAKED, &c, sizeof c);
            if (IsIconic(h) || c) return;  // se creará cuando se vea
            auto it = std::make_unique<Item>();
            it->target = h;
            it->bar =
                CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"GenieEffectButtons",
                                L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
            if (!it->bar) return;
            SetWindowLongPtrW(it->bar, GWLP_USERDATA, (LONG_PTR)it.get());
            ChangeWindowMessageFilterEx(it->bar, g_msgFollow, MSGFLT_ALLOW, nullptr);
            const bool ok = SUCCEEDED(dc_->CreateTargetForHwnd(it->bar, TRUE, it->comp.GetAddressOf())) &&
                            SUCCEEDED(dc_->CreateVisual(it->root.GetAddressOf())) &&
                            SUCCEEDED(dc_->CreateVisual(it->face.GetAddressOf()));
            if (ok) {
                it->comp->SetRoot(it->root.Get());
                it->root->AddVisual(it->face.Get(), FALSE, nullptr);
            }
            Item* raw = it.get();
            items_[h] = std::move(it);
            if (!ok || !Measure(*raw)) {
                Remove(h);
                return Commit();
            }
            retry_.erase(h);
            SetPropW(h, kBarProp, (HANDLE)raw->bar);
            if (!g_hooks.Live(h)) {  // sin DLL: aviso de movimiento solo para ese hilo
                DWORD pid = 0, tid = GetWindowThreadProcessId(h, &pid);
                raw->follow = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr, OnMove,
                                              pid, tid, WINEVENT_OUTOFCONTEXT);
            }
            Paint(*raw);
            Commit();  // dibujada antes de mostrarse: así no parpadea
            Place(*raw);
        } else {
            if (measure && !i->second->inside) Measure(*i->second);
            Place(*i->second);
        }
        Commit();
    }

    // Recoloca todas: cambió la ventana activa y con ella el orden y los colores.
    void Restack() {
        for (auto& i : items_) Place(*i.second);
        Commit();
    }

    void Follow(HWND h) {
        auto i = items_.find(h);
        if (i != items_.end()) {
            Place(*i->second);
            Commit();
        }
    }

    void Gone(HWND h) {
        retry_.erase(h);
        Remove(h);
        Commit();
    }

    void Commit() {
        if (dirty_ && dc_) dc_->Commit();
        dirty_ = false;
    }

    void Prune() {
        std::vector<HWND> dead;
        for (auto& i : items_)
            if (!IsWindow(i.first)) dead.push_back(i.first);
        for (HWND h : dead) Remove(h);
        for (auto i = retry_.begin(); i != retry_.end();) i = IsWindow(i->first) ? std::next(i) : retry_.erase(i);
        Commit();
    }

    void Clear() {
        while (!items_.empty()) Remove(items_.begin()->first);
        cache_.clear();
        retry_.clear();
        Commit();
    }

    // Mientras dura la animación, la barrita se esconde: la copia ya lleva dibujados los botones.
    void Suppress(HWND h, bool on) {
        auto i = items_.find(h);
        if (i == items_.end()) return;
        i->second->suppressed = on;
        i->second->inside = false;
        i->second->hot = i->second->down = -1;
        Place(*i->second);
        Commit();
    }

    // Termina la animación: la barrita vuelve a su sitio. Si la ventana aún no tenía, se crea ahora.
    void Release(HWND h) {
        if (items_.count(h)) return Suppress(h, false);
        retry_.erase(h);
        Refresh(h, false);
    }

    // Añade el parche y los botones a una franja de la copia animada. Las coordenadas son las de la ventana entera.
    // Devuelve la miniatura creada, que hay que liberar al terminar.
    HTHUMBNAIL AddToStrip(HWND overlay, HWND h, SIZE src, float y0, float y1, IDCompositionVisual2* clip,
                          IDCompositionVisual2* above) {
        auto i = items_.find(h);
        if (i == items_.end()) return nullptr;
        const Item& it = *i->second;
        const RECT to{src.cx + it.zone.left, it.zone.top, src.cx + it.zone.right, it.zone.bottom};
        if (to.bottom < y0 || to.top > y1) return nullptr;
        HTHUMBNAIL id = nullptr;
        ComPtr<IDCompositionVisual2> patch, face;
        // DWM rechaza un destino que no empiece en (0, 0): se crea en el origen y se desplaza el visual.
        const RECT local{0, 0, to.right - to.left, to.bottom - to.top};
        if (!MakePatch(overlay, h, src, it.zone, local, patch.GetAddressOf(), &id)) return nullptr;
        Shape(h, patch.Get(), local, it.dpi);
        patch->SetOffsetX((float)to.left);
        patch->SetOffsetY((float)to.top);
        clip->AddVisual(patch.Get(), TRUE, above);
        auto s = Draw(it.dpi, 1, it.zone.min, it.zone.max, it.zoomed);
        if (s && SUCCEEDED(dc_->CreateVisual(face.GetAddressOf()))) {
            const auto o = Origin(it);
            face->SetContent(s.Get());
            face->SetOffsetX(to.left + o.x);
            face->SetOffsetY(to.top + o.y);
            clip->AddVisual(face.Get(), TRUE, patch.Get());
        }
        return id;
    }
};

static CaptionButtons g_buttons;

// Movimientos de las ventanas sin DLL.
inline void CALLBACK CaptionButtons::OnMove(HWINEVENTHOOK, DWORD, HWND h, LONG obj, LONG, DWORD, DWORD) {
    if (h && obj == OBJID_WINDOW) g_buttons.Follow(h);
}

inline LRESULT CALLBACK CaptionButtons::BarProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    Item* it = (Item*)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (!it) return DefWindowProcW(h, m, w, l);
    if (g_msgFollow && m == g_msgFollow) {
        g_buttons.Follow(it->target);
        return 0;
    }
    POINT p{(short)LOWORD(l), (short)HIWORD(l)};
    bool group = false;
    switch (m) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;  // como en macOS: pulsar un botón no trae la ventana al frente
    case WM_MOUSEMOVE: {
        const int hot = HotAt(*it, p, &group);
        if (!it->inside && group) {
            TRACKMOUSEEVENT t = {sizeof t, TME_LEAVE, h, 0};
            TrackMouseEvent(&t);
        }
        it->inside = group;
        it->hot = hot;
        g_buttons.Paint(*it);
        g_buttons.Commit();
        return 0;
    }
    case WM_MOUSELEAVE:
        it->inside = false;
        it->hot = -1;
        g_buttons.Paint(*it);
        g_buttons.Commit();
        return 0;
    case WM_LBUTTONDOWN: {
        it->hot = it->down = HotAt(*it, p, &group);
        if (it->down >= 0)
            SetCapture(h);
        else if (!group) {  // fuera de los círculos sigue siendo barra de título
            const HWND t = it->target;
            SetForegroundWindow(t);
            PostMessageW(t, WM_SYSCOMMAND, SC_MOVE | HTCAPTION, 0);
            return 0;
        }
        g_buttons.Paint(*it);
        g_buttons.Commit();
        return 0;
    }
    case WM_LBUTTONUP: {  // solo cuenta si se suelta sobre el mismo botón
        const int down = it->down, up = HotAt(*it, p, &group);
        it->down = -1;
        if (GetCapture() == h) ReleaseCapture();
        g_buttons.Paint(*it);
        g_buttons.Commit();
        if (down >= 0 && down == up) g_buttons.Act(*it, down);
        return 0;
    }
    case WM_CAPTURECHANGED:
        it->down = -1;
        return 0;
    case WM_RBUTTONUP:  // menú de la ventana, como en la barra de título
        ClientToScreen(h, &p);
        PostMessageW(it->target, 0x313 /*WM_POPUPSYSTEMMENU*/, 0, MAKELPARAM(p.x, p.y));
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
