#pragma once

#include "core/Types.hpp"
#include "ui/D2DRenderer.hpp"

#include <windows.h>

#include <string>

namespace cadence::ui {

struct MiniHudState {
    bool         visible     = false;
    HudCorner    corner      = HudCorner::TopRight;
    bool         active      = false;
    bool         armed       = false;
    bool         robloxMode  = false;
    std::wstring primaryText;   // e.g. L"30 LMB↔F · E 600ms" or L"IDLE"
    std::wstring badgeText;     // e.g. L"ROBLOX" or L"MACRO"
};

// Click-through, non-activating topmost status pill rendered natively via Direct2D.
class MiniHudWindow {
public:
    MiniHudWindow() = default;
    ~MiniHudWindow();

    MiniHudWindow(const MiniHudWindow&)            = delete;
    MiniHudWindow& operator=(const MiniHudWindow&) = delete;

    void Update(HINSTANCE hInstance, const MiniHudState& state);
    void Hide();
    void Destroy();

private:
    static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT WndProc(UINT msg, WPARAM wParam, LPARAM lParam);

    bool EnsureCreated(HINSTANCE hInstance);
    void RepositionAndResize(bool forceResize);
    void Render(HDC paintDc = nullptr);

    [[nodiscard]] int DipToPx(float dip) const noexcept { return static_cast<int>(dip * m_dpi / 96.0f + 0.5f); }

    HWND         m_hwnd   = nullptr;
    D2DRenderer  m_renderer;
    float        m_dpi    = 96.0f;
    float        m_wDip   = 180.0f;
    float        m_hDip   = 28.0f;
    bool         m_shown  = false;
    MiniHudState m_state{};
};

} // namespace cadence::ui
