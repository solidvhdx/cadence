#include "ui/MiniHudWindow.hpp"
#include "ui/Theme.hpp"

#include <dwmapi.h>

#include <algorithm>
#include <cmath>

namespace cadence::ui {

namespace {

constexpr const wchar_t* kHudClassName = L"CadenceMiniHudWindow";

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif

} // namespace

MiniHudWindow::~MiniHudWindow() {
    Destroy();
}

void MiniHudWindow::Destroy() {
    if (m_hwnd) {
        HWND h = m_hwnd;
        m_hwnd = nullptr;
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        DestroyWindow(h);
    }
    m_shown = false;
}

void MiniHudWindow::Hide() {
    if (m_hwnd && m_shown) {
        ShowWindow(m_hwnd, SW_HIDE);
        m_shown = false;
    }
}

bool MiniHudWindow::EnsureCreated(HINSTANCE hInstance) {
    if (m_hwnd) return true;
    if (!hInstance) return false;

    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = StaticWndProc;
    wc.hInstance     = hInstance;
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kHudClassName;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    constexpr DWORD exStyle = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    m_hwnd = CreateWindowExW(exStyle, kHudClassName, L"", WS_POPUP, 0, 0, 180, 28, nullptr, nullptr, hInstance, this);
    if (!m_hwnd) return false;

    const UINT dpi = GetDpiForWindow(m_hwnd);
    m_dpi = dpi > 0 ? static_cast<float>(dpi) : 96.0f;

    const DWORD corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(m_hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
    const COLORREF border = RGB(48, 48, 58);
    DwmSetWindowAttribute(m_hwnd, DWMWA_BORDER_COLOR, &border, sizeof(border));
    SetLayeredWindowAttributes(m_hwnd, 0, 232, LWA_ALPHA);

    if (!m_renderer.Initialize(m_hwnd, static_cast<uint32_t>(std::max(1, DipToPx(m_wDip))),
                               static_cast<uint32_t>(std::max(1, DipToPx(m_hDip))), m_dpi)) {
        Destroy();
        return false;
    }
    return true;
}

void MiniHudWindow::Update(HINSTANCE hInstance, const MiniHudState& state) {
    if (!state.visible) {
        m_state.visible = false;
        Hide();
        return;
    }

    const bool forceResize = !m_shown ||
                             m_state.corner != state.corner ||
                             m_state.badgeText != state.badgeText;
    const bool changed = forceResize ||
                         m_state.active != state.active ||
                         m_state.armed != state.armed ||
                         m_state.robloxMode != state.robloxMode ||
                         m_state.primaryText != state.primaryText;

    m_state = state;
    if (!EnsureCreated(hInstance)) return;

    if (changed) {
        RepositionAndResize(forceResize);
        if (!m_shown) {
            ShowWindow(m_hwnd, SW_SHOWNOACTIVATE);
            m_shown = true;
        }
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }
}

void MiniHudWindow::RepositionAndResize(bool forceResize) {
    if (!m_hwnd) return;
    const float textW  = m_renderer.MeasureTextWidth(m_state.primaryText, TextStyle::MonoSmall);
    const float badgeW = m_state.badgeText.empty() ? 0.0f
                       : (m_renderer.MeasureTextWidth(m_state.badgeText, TextStyle::MonoSmall) + 18.0f);
    const float desiredW = std::clamp(std::ceil(28.0f + textW + badgeW + 14.0f), 112.0f, 360.0f);
    if (!forceResize && desiredW <= m_wDip && (m_wDip - desiredW) <= 18.0f) {
        return; // Keep pill width steady while live rate digits update
    }
    m_wDip = desiredW;
    m_hDip = 28.0f;

    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int pxW    = std::max(1, DipToPx(m_wDip));
    const int pxH    = std::max(1, DipToPx(m_hDip));
    const int margin = DipToPx(14.0f);

    int x = work.right - pxW - margin;
    int y = work.top + margin;
    switch (m_state.corner) {
        case HudCorner::TopLeft:
            x = work.left + margin;
            y = work.top + margin;
            break;
        case HudCorner::TopRight:
            x = work.right - pxW - margin;
            y = work.top + margin;
            break;
        case HudCorner::BottomLeft:
            x = work.left + margin;
            y = work.bottom - pxH - margin;
            break;
        case HudCorner::BottomRight:
            x = work.right - pxW - margin;
            y = work.bottom - pxH - margin;
            break;
    }

    SetWindowPos(m_hwnd, HWND_TOPMOST, x, y, pxW, pxH, SWP_NOACTIVATE);
    m_renderer.Resize(static_cast<uint32_t>(pxW), static_cast<uint32_t>(pxH), m_dpi);
}

void MiniHudWindow::Render(HDC paintDc) {
    if (!m_renderer.BeginFrame()) return;
    m_renderer.Clear(ThemeTokens::kBgCanvas);

    const float cy = m_hDip * 0.5f;
    const D2D1_COLOR_F dotCol = m_state.active ? ThemeTokens::kEmerald
                              : (m_state.armed ? ThemeTokens::kAmber : ThemeTokens::kTextMuted);
    m_renderer.FillCircle(14.0f, cy, 3.5f, dotCol);

    const float textW = m_renderer.MeasureTextWidth(m_state.primaryText, TextStyle::MonoSmall);
    const float tx    = 24.0f;
    m_renderer.DrawText(m_state.primaryText, {tx, 0.0f, tx + textW + 4.0f, m_hDip}, TextStyle::MonoSmall,
                        m_state.active ? ThemeTokens::kTextPrimary : ThemeTokens::kTextSecondary);

    if (!m_state.badgeText.empty()) {
        const float sepX = tx + textW + 8.0f;
        m_renderer.DrawLine(sepX, 7.0f, sepX, m_hDip - 7.0f, ThemeTokens::kHairlineStrong);
        const D2D1_COLOR_F badgeCol = m_state.robloxMode ? ThemeTokens::kEmerald : ThemeTokens::kAccentMacroText;
        m_renderer.DrawText(m_state.badgeText, {sepX + 8.0f, 0.0f, m_wDip - 8.0f, m_hDip}, TextStyle::MonoSmall, badgeCol);
    }

    m_renderer.EndFrame(paintDc);
}

LRESULT CALLBACK MiniHudWindow::StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MiniHudWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<MiniHudWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->m_hwnd = hwnd;
    } else {
        self = reinterpret_cast<MiniHudWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->WndProc(msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT MiniHudWindow::WndProc(UINT msg, WPARAM wParam, LPARAM lParam) {
    const HWND hwnd = m_hwnd;
    switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_NCHITTEST:
            return HTTRANSPARENT;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            Render(dc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DPICHANGED: {
            const float newDpi = static_cast<float>(HIWORD(wParam));
            if (newDpi > 0.0f) m_dpi = newDpi;
            RepositionAndResize(true);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_DESTROY:
            m_renderer.Shutdown();
            m_shown = false;
            return 0;
        case WM_NCDESTROY:
            m_hwnd  = nullptr;
            m_shown = false;
            break;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace cadence::ui
