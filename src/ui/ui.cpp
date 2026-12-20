#include "ui/ui.h"
#include "platform/platform.h"
#include <windows.h>
#include <windowsx.h>
#include <cstdio>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace echo {

namespace {
constexpr wchar_t kClassName[] = L"EchoCapsuleWindow";
constexpr UINT_PTR kFrameTimer = 1;
constexpr float kCanvasW = 540.0f, kCanvasH = 100.0f;
constexpr float kPillH = 64.0f, kPillZh = 300.0f, kPillEn = 348.0f; // Rust 版为 316/364；按用户要求把计时与取消按钮的间隙缩短约 16 DIP
constexpr float kCancelSize = 28.0f;
constexpr int kBars = 15; constexpr float kBarW = 4.0f, kBarGap = 4.0f;
constexpr float kMarginDip = 20.0f;

D2D1_COLOR_F rgb(float r, float g, float b, float a = 1.0f) { return D2D1::ColorF(r, g, b, a); }
D2D1_COLOR_F pill_bg() { return rgb(0.072f, 0.076f, 0.092f, 0.97f); }
D2D1_COLOR_F pill_border() { return rgb(0.26f, 0.28f, 0.33f, 1.0f); }
D2D1_COLOR_F text_col() { return rgb(0.95f, 0.96f, 0.98f, 1.0f); }
D2D1_COLOR_F text_dim() { return rgb(0.64f, 0.68f, 0.74f, 1.0f); }
D2D1_COLOR_F rec_red() { return rgb(0.94f, 0.32f, 0.28f, 1.0f); }
D2D1_COLOR_F en_blue() { return rgb(0.36f, 0.60f, 0.99f, 1.0f); }
D2D1_COLOR_F warn_col() { return rgb(0.98f, 0.62f, 0.28f, 1.0f); }
D2D1_COLOR_F dot_idle() { return rgb(0.34f, 0.37f, 0.43f, 1.0f); }
D2D1_COLOR_F bar_active() { return rgb(0.55f, 0.74f, 0.99f, 1.0f); }
D2D1_COLOR_F bar_idle() { return rgb(0.34f, 0.37f, 0.43f, 1.0f); }
D2D1_COLOR_F btn_bg() { return rgb(0.72f, 0.74f, 0.78f, 1.0f); }
D2D1_COLOR_F btn_x() { return rgb(0.025f, 0.03f, 0.04f, 1.0f); }
D2D1_COLOR_F en_badge_bg() { return rgb(0.92f, 0.94f, 0.97f, 1.0f); }
D2D1_COLOR_F en_badge_text() { return rgb(0.02f, 0.025f, 0.035f, 1.0f); }

struct Layout { float pill_w = kPillZh; float pill_x = (kCanvasW - kPillZh) / 2; float pill_y = (kCanvasH - kPillH) / 2; float cancel_x = 0; float cancel_y = 0; };
Layout layout_for(const CapsuleModel& m) { Layout l; l.pill_w = (m.translate || m.wide) ? kPillEn : kPillZh; l.pill_x = (kCanvasW - l.pill_w) / 2; l.pill_y = (kCanvasH - kPillH) / 2; l.cancel_x = l.pill_x + l.pill_w - 16.0f - kCancelSize; l.cancel_y = l.pill_y + (kPillH - kCancelSize) / 2; return l; }
std::string format_timer(double ms) { long long secs = (long long)(ms / 1000.0); if (secs < 0) secs = 0; char b[32]; std::snprintf(b, sizeof(b), "%02lld:%02lld", secs / 60, secs % 60); return b; }

} // namespace

struct CapsuleWindow::Impl {
    HINSTANCE instance = nullptr; HWND hwnd = nullptr; std::function<void()> on_cancel;
    ComPtr<ID2D1Factory> d2d; ComPtr<IDWriteFactory> dwrite; ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> bitmap; ComPtr<ID2D1RenderTarget> rt; ComPtr<ID2D1SolidColorBrush> brush; ComPtr<ID2D1StrokeStyle> stroke;
    HDC mem_dc = nullptr; HBITMAP dib = nullptr; HGDIOBJ old_bmp = nullptr; void* bits = nullptr;
    int width = 0, height = 0; float scale = 1.0f; CapsuleModel model; bool visible = false;
};

static void ensure_stroke(CapsuleWindow::Impl* im) { if (im->stroke || !im->d2d) return; D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND, D2D1_DEFAULT_FLATTENING_TOLERANCE); im->d2d->CreateStrokeStyle(sp, nullptr, 0, &im->stroke); }
static bool ensure_factories(CapsuleWindow::Impl* im) {
    if (im->d2d && im->dwrite && im->wic) return true;
    if (!im->d2d) { D2D1_FACTORY_OPTIONS opts{}; if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), &opts, reinterpret_cast<void**>(im->d2d.GetAddressOf())))) return false; }
    if (!im->dwrite) { if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(im->dwrite.GetAddressOf())))) return false; }
    if (!im->wic) { if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(im->wic.GetAddressOf())))) return false; }
    ensure_stroke(im);
    return true;
}
static void release_graphics(CapsuleWindow::Impl* im) {
    im->rt.Reset(); im->bitmap.Reset(); im->brush.Reset(); im->stroke.Reset();
    if (im->dib) { if (im->mem_dc) SelectObject(im->mem_dc, im->old_bmp); DeleteObject(im->dib); im->dib = nullptr; }
    if (im->mem_dc) { DeleteDC(im->mem_dc); im->mem_dc = nullptr; }
    im->d2d.Reset(); im->dwrite.Reset(); im->wic.Reset(); im->width = 0; im->height = 0;
}
static bool ensure_rt(CapsuleWindow::Impl* im, int w, int h, float scale) {
    if (im->width == w && im->height == h && im->rt && im->dib) { im->scale = scale; return true; }
    im->rt.Reset(); im->bitmap.Reset(); if (im->dib) { if (im->mem_dc) SelectObject(im->mem_dc, im->old_bmp); DeleteObject(im->dib); im->dib = nullptr; } if (im->mem_dc) { DeleteDC(im->mem_dc); im->mem_dc = nullptr; }
    BITMAPINFO bi{}; bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    im->mem_dc = CreateCompatibleDC(nullptr); if (!im->mem_dc) return false;
    im->dib = CreateDIBSection(im->mem_dc, &bi, DIB_RGB_COLORS, &im->bits, nullptr, 0); if (!im->dib) return false; im->old_bmp = SelectObject(im->mem_dc, im->dib);
    if (FAILED(im->wic->CreateBitmap((UINT)w, (UINT)h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &im->bitmap))) return false;
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(im->d2d->CreateWicBitmapRenderTarget(im->bitmap.Get(), props, &im->rt))) return false;
    im->rt->SetDpi(96.0f * scale, 96.0f * scale); im->rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE); im->rt->CreateSolidColorBrush(pill_bg(), &im->brush);
    im->width = w; im->height = h; im->scale = scale; return true;
}

static void draw_text(CapsuleWindow::Impl* im, const std::wstring& text, float x, float y, float w, float h, float size, D2D1_COLOR_F color, const wchar_t* family, DWRITE_FONT_WEIGHT weight, DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING, bool mono = false) {
    ComPtr<IDWriteTextFormat> fmt; if (FAILED(im->dwrite->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"zh-CN", &fmt))) return;
    fmt->SetTextAlignment(align); fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    ComPtr<IDWriteTextLayout> lay; if (FAILED(im->dwrite->CreateTextLayout(text.c_str(), (UINT32)text.size(), fmt.Get(), w, h, &lay))) return;
    if (mono) { DWRITE_TEXT_RANGE r{0, (UINT32)text.size()}; lay->SetFontFamilyName(family, r); }
    im->brush->SetColor(color); im->rt->DrawTextLayout(D2D1::Point2F(x, y), lay.Get(), im->brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

// 心电仪式滚动波形：wave[] 是最新在最右的幅度历史（每 ~33ms 左移一格、新采样从右端进入）；
// 曲线 y = cy - amp * 13 * sin(相位 + i*0.8)，相位随 elapsed_ms 推进，整条波因而从右往左流动。
// 幅度来自 WaveformMeter 的 dBFS 映射（×2.4 后开平方），静音时回到中线。
static void draw_wave_trace(CapsuleWindow::Impl* im, float wx, float cy, const std::array<float, WaveformTrace::kPoints>& wave, double elapsed_ms) {
    constexpr int N = WaveformTrace::kPoints;
    constexpr float kWaveW = 116.0f, kMaxAmp = 13.0f, kPhaseStep = 0.8f;
    float step = kWaveW / (float)(N - 1);
    im->brush->SetColor(rgb(0.55f, 0.74f, 0.99f, 0.18f));
    im->rt->DrawLine(D2D1::Point2F(wx, cy), D2D1::Point2F(wx + kWaveW, cy), im->brush.Get(), 1.0f);
    float phase0 = (float)(elapsed_ms / 1000.0) * 8.0f;
    std::array<D2D1_POINT_2F, N> pts{};
    for (int i = 0; i < N; ++i) {
        float a = std::clamp(wave[(size_t)i], 0.0f, 1.0f);
        pts[(size_t)i] = D2D1::Point2F(wx + i * step, cy - a * kMaxAmp * std::sin(phase0 + i * kPhaseStep));
    }
    ComPtr<ID2D1PathGeometry> geom;
    if (SUCCEEDED(im->d2d->CreatePathGeometry(&geom))) {
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(geom->Open(&sink))) {
            sink->BeginFigure(pts[0], D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLines(pts.data(), (UINT32)N);
            sink->EndFigure(D2D1_FIGURE_END_OPEN);
            sink->Close();
            im->brush->SetColor(bar_active());
            im->rt->DrawGeometry(geom.Get(), im->brush.Get(), 2.0f, im->stroke.Get());
        }
    }
    // 最右端：最新采样点（亮圆点）
    float a_new = std::clamp(wave[(size_t)(N - 1)], 0.0f, 1.0f);
    float y_new = cy - a_new * kMaxAmp * std::sin(phase0 + (N - 1) * kPhaseStep);
    im->brush->SetColor(bar_active());
    im->rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(wx + kWaveW, y_new), 2.4f, 2.4f), im->brush.Get());
}

static void render(CapsuleWindow::Impl* im) { if (!im->rt) return; auto& m = im->model; Layout l = layout_for(m);
    im->rt->BeginDraw(); im->rt->Clear(D2D1::ColorF(0, 0, 0, 0));
    D2D1_ROUNDED_RECT pill{D2D1::RectF(l.pill_x, l.pill_y, l.pill_x + l.pill_w, l.pill_y + kPillH), kPillH / 2, kPillH / 2};
    im->brush->SetColor(pill_bg()); im->rt->FillRoundedRectangle(pill, im->brush.Get());
    im->brush->SetColor(pill_border()); im->rt->DrawRoundedRectangle(pill, im->brush.Get(), 1.0f);
    float x = l.pill_x + 18.0f;
    if (m.recording || m.polishing) {
        // 与 Rust + Rune 版 capsule.rs 的 view() 对齐：16px 内边距、10px 间距、16px 圆点、
        // 116px 波形、72px 宽 24px 粗体等宽计时、28px 取消按钮；不显示任何附加提示文字。
        if (m.translate) { D2D1_ROUNDED_RECT badge{D2D1::RectF(x, l.pill_y + 20.0f, x + 34.0f, l.pill_y + 44.0f), 12.0f, 12.0f}; im->brush->SetColor(en_badge_bg()); im->rt->FillRoundedRectangle(badge, im->brush.Get()); draw_text(im, L"EN", x, l.pill_y + 20.0f, 34.0f, 24.0f, 12.0f, en_badge_text(), L"Segoe UI", DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER); x += 44.0f; }
        im->brush->SetColor(m.recording ? rec_red() : en_blue()); im->rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + 8.0f, l.pill_y + 32.0f), 8.0f, 8.0f), im->brush.Get()); x += 26.0f;
        if (m.recording) {
            float wx = x; float wy = l.pill_y + 32.0f;
            draw_wave_trace(im, wx, wy, m.wave, m.elapsed_ms);
            x = wx + kBars * (kBarW + kBarGap) + 10.0f;
            draw_text(im, wide_from_utf8(format_timer(m.elapsed_ms)), x, l.pill_y + 18.0f, 72.0f, 28.0f, 24.0f, text_col(), L"Cascadia Mono", DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
        } else {
            std::string hint = m.translate ? "正在直译…" : "正在整理…";
            draw_text(im, wide_from_utf8(hint), x, l.pill_y + 18.0f, 116.0f, 28.0f, 13.0f, text_dim(), L"Microsoft YaHei UI", DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_LEADING);
            x += 126.0f;
            draw_text(im, wide_from_utf8(format_timer(m.elapsed_ms)), x, l.pill_y + 18.0f, 72.0f, 28.0f, 24.0f, text_col(), L"Cascadia Mono", DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
        }
        if (m.show_cancel) { im->brush->SetColor(btn_bg()); im->rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(l.cancel_x + kCancelSize / 2, l.cancel_y + kCancelSize / 2), kCancelSize / 2, kCancelSize / 2), im->brush.Get()); float cx = l.cancel_x + kCancelSize / 2, cy = l.cancel_y + kCancelSize / 2; float d = 6.0f; im->brush->SetColor(btn_x()); im->rt->DrawLine(D2D1::Point2F(cx - d, cy - d), D2D1::Point2F(cx + d, cy + d), im->brush.Get(), 2.4f); im->rt->DrawLine(D2D1::Point2F(cx - d, cy + d), D2D1::Point2F(cx + d, cy - d), im->brush.Get(), 2.4f); }
    } else {
        D2D1_COLOR_F c = m.error ? warn_col() : text_col(); draw_text(im, wide_from_utf8(m.message.empty() ? "Echo" : m.message), l.pill_x + 16.0f, l.pill_y + 14.0f, l.pill_w - 32.0f, 36.0f, 15.0f, c, L"Microsoft YaHei UI", DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER);
    } HRESULT hr = im->rt->EndDraw(); if (hr == D2DERR_RECREATE_TARGET) { return; }
    im->bitmap->CopyPixels(nullptr, (UINT)(im->width * 4), (UINT)(im->width * im->height * 4), (BYTE*)im->bits);
    HDC screen = GetDC(nullptr); POINT ptDst{0, 0}; SIZE size{im->width, im->height}; POINT ptSrc{0, 0}; BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA}; RECT rc{}; GetWindowRect(im->hwnd, &rc); ptDst.x = rc.left; ptDst.y = rc.top;
    UpdateLayeredWindow(im->hwnd, screen, &ptDst, &size, im->mem_dc, &ptSrc, 0, &blend, ULW_ALPHA); ReleaseDC(nullptr, screen); }

static LRESULT CALLBACK capsule_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    CapsuleWindow::Impl* im = nullptr; if (msg == WM_NCCREATE) { auto* cs = (CREATESTRUCTW*)lp; im = (CapsuleWindow::Impl*)cs->lpCreateParams; SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)im); im->hwnd = hwnd; } else im = (CapsuleWindow::Impl*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!im) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_NCHITTEST: { POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}; ScreenToClient(hwnd, &pt); RECT rc{}; GetClientRect(hwnd, &rc); float s = im->scale; Layout l = layout_for(im->model); float dx = (float)pt.x / s, dy = (float)pt.y / s; if (im->model.recording && im->model.show_cancel && dx >= l.cancel_x - 4 && dx <= l.cancel_x + kCancelSize + 4 && dy >= l.cancel_y - 4 && dy <= l.cancel_y + kCancelSize + 4) return HTCLIENT; return HTTRANSPARENT; }
        case WM_LBUTTONDOWN: { float s = im->scale; Layout l = layout_for(im->model); float dx = (float)GET_X_LPARAM(lp) / s, dy = (float)GET_Y_LPARAM(lp) / s; if (im->model.show_cancel && dx >= l.cancel_x - 4 && dx <= l.cancel_x + kCancelSize + 4 && dy >= l.cancel_y - 4 && dy <= l.cancel_y + kCancelSize + 4) { if (im->on_cancel) im->on_cancel(); return 0; } break; }
        case WM_TIMER: if (wp == kFrameTimer) { render(im); return 0; } break;
        case WM_ERASEBKGND: return 1;
        case WM_DESTROY: im->hwnd = nullptr; return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}



CapsuleWindow::~CapsuleWindow() { destroy(); }
bool CapsuleWindow::create(HINSTANCE instance, std::function<void()> on_cancel) { if (impl_) return true; impl_ = new Impl(); impl_->instance = instance; impl_->on_cancel = std::move(on_cancel);
    D2D1_FACTORY_OPTIONS opts{}; if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), &opts, reinterpret_cast<void**>(impl_->d2d.GetAddressOf())))) return false; ensure_stroke(impl_); if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(impl_->dwrite.GetAddressOf())))) return false; if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(impl_->wic.GetAddressOf())))) return false;
    WNDCLASSEXW wc{}; wc.cbSize = sizeof(wc); wc.lpfnWndProc = capsule_proc; wc.hInstance = instance; wc.lpszClassName = kClassName; wc.hCursor = LoadCursorW(nullptr, IDC_ARROW); RegisterClassExW(&wc); impl_->hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kClassName, L"echo-capsule", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, instance, impl_); if (!impl_->hwnd) return false; hwnd_ = impl_->hwnd; return true;
}
static bool position_and_show(CapsuleWindow::Impl* im, const CapsuleModel& m) {
    POINT cur{}; GetCursorPos(&cur); HMONITOR mon = MonitorFromPoint(cur, MONITOR_DEFAULTTONEAREST); MONITORINFO mi{}; mi.cbSize = sizeof(mi); if (!GetMonitorInfoW(mon, &mi)) return false;
    UINT dpi_x = 96, dpi_y = 96; typedef HRESULT (WINAPI* GetDpiForMonitorFn)(HMONITOR, int, UINT*, UINT*); HMODULE shcore = LoadLibraryW(L"shcore.dll"); if (shcore) { auto fn = (GetDpiForMonitorFn)GetProcAddress(shcore, "GetDpiForMonitor"); if (fn) fn(mon, 0, &dpi_x, &dpi_y); }
    float scale = (float)dpi_x / 96.0f; int w = (int)std::lround(kCanvasW * scale), h = (int)std::lround(kCanvasH * scale);
    int x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - w) / 2; int y = mi.rcWork.bottom - (int)std::lround(kMarginDip * scale) - h;
    im->model = m; if (!ensure_rt(im, w, h, scale)) return false;
    SetWindowPos(im->hwnd, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW); render(im); SetWindowPos(im->hwnd, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW); SetTimer(im->hwnd, kFrameTimer, 16, nullptr); im->visible = true; return true;
}
void CapsuleWindow::show(const CapsuleModel& model) { if (!impl_) return; if (!ensure_factories(impl_)) return; position_and_show(impl_, model); visible_ = true; }
void CapsuleWindow::update(const CapsuleModel& model) { if (!impl_) return; if (!visible_) { show(model); return; } impl_->model = model; render(impl_); }
void CapsuleWindow::hide() { if (!impl_ || !impl_->hwnd) return; KillTimer(impl_->hwnd, kFrameTimer); ShowWindow(impl_->hwnd, SW_HIDE); release_graphics(impl_); impl_->visible = false; visible_ = false; }
void CapsuleWindow::destroy() { if (!impl_) return; if (impl_->hwnd) { KillTimer(impl_->hwnd, kFrameTimer); DestroyWindow(impl_->hwnd); impl_->hwnd = nullptr; } if (impl_->dib) { if (impl_->mem_dc) SelectObject(impl_->mem_dc, impl_->old_bmp); DeleteObject(impl_->dib); } if (impl_->mem_dc) DeleteDC(impl_->mem_dc); delete impl_; impl_ = nullptr; hwnd_ = nullptr; visible_ = false; }

HICON make_tray_icon(bool alert) {
    const int S = 32; BITMAPINFO bi{}; bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); bi.bmiHeader.biWidth = S; bi.bmiHeader.biHeight = -S; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr; HDC dc = CreateCompatibleDC(nullptr); HBITMAP color = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0); if (!color) { DeleteDC(dc); return nullptr; } SelectObject(dc, color);
    struct C { float r, g, b; }; C badge = alert ? C{220, 38, 38} : C{37, 99, 235}; C dot = alert ? C{255, 255, 255} : C{255, 122, 104}; C white{255, 255, 255};
    for (int y = 0; y < S; ++y) for (int x = 0; x < S; ++x) { float fx = x + 0.5f, fy = y + 0.5f; float qx = std::fabs(fx - 16.0f) - (14.5f - 7.5f), qy = std::fabs(fy - 16.0f) - (14.5f - 7.5f); float outside = std::sqrt(std::max(qx, 0.0f) * std::max(qx, 0.0f) + std::max(qy, 0.0f) * std::max(qy, 0.0f)); float inside = std::min(std::max(qx, qy), 0.0f); bool in = outside + inside - 7.5f <= 0.0f; unsigned char* p = (unsigned char*)bits + (y * S + x) * 4; if (!in) { p[0] = p[1] = p[2] = p[3] = 0; continue; } float dist = std::sqrt((fx - 16.0f) * (fx - 16.0f) + (fy - 16.0f) * (fy - 16.0f)); C c = dist <= 3.2f ? dot : (std::fabs(dist - 8.4f) <= 1.7f ? white : badge); p[0] = (unsigned char)std::lround(c.b); p[1] = (unsigned char)std::lround(c.g); p[2] = (unsigned char)std::lround(c.r); p[3] = 255; }
    HBITMAP mask = CreateBitmap(S, S, 1, 1, nullptr); ICONINFO ii{}; ii.fIcon = TRUE; ii.hbmColor = color; ii.hbmMask = mask; HICON icon = CreateIconIndirect(&ii); DeleteObject(color); DeleteObject(mask); DeleteDC(dc); return icon;
}

} // namespace echo