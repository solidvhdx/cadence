#include "ui/MacroEditor.hpp"
#include "ui/MacroEditorLayout.hpp"
#include "ui/MacroText.hpp"
#include "ui/UiHelpers.hpp"

#include "core/MacroEngine.hpp"
#include "core/MacroRunner.hpp"
#include "core/MacroWin32.hpp"
#include "core/StringUtil.hpp"

#include <dwmapi.h>
#include <windowsx.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <format>
#include <variant>

// The editor window: lifecycle, input, text fields, key capture, list edits, undo, recorder and test run.
// Drawing and the layout of the controls are in MacroEditorRender.cpp.

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif

namespace cadence::ui {

using namespace editor;

namespace {

constexpr wchar_t kEditorClass[] = L"CadenceMacroEditor";
constexpr size_t  kMaxUndoSteps   = 100;
constexpr size_t  kMaxUndoActions = 200'000;  // all snapshots together, so big macros do not eat memory
constexpr size_t  kMaxRecorded    = 400'000;

// Survive between editor windows during one run of Cadence
std::vector<macro::Action> g_clipboard;
macro::RecordOptions       g_recordOptions;

bool IsModifierKey(WPARAM vk) noexcept {
    return vk == VK_CONTROL || vk == VK_SHIFT || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN || vk == VK_LCONTROL ||
           vk == VK_RCONTROL || vk == VK_LSHIFT || vk == VK_RSHIFT || vk == VK_LMENU || vk == VK_RMENU;
}

uint8_t ModifierBit(WPARAM vk) noexcept {
    switch (vk) {
        case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL: return macro::kModCtrl;
        case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT:       return macro::kModShift;
        case VK_MENU: case VK_LMENU: case VK_RMENU:          return macro::kModAlt;
        case VK_LWIN: case VK_RWIN:                          return macro::kModWin;
        default:                                             return 0;
    }
}

uint8_t HeldModifiers() noexcept {
    unsigned m = 0;
    if (GetKeyState(VK_CONTROL) < 0) m |= macro::kModCtrl;
    if (GetKeyState(VK_SHIFT) < 0) m |= macro::kModShift;
    if (GetKeyState(VK_MENU) < 0) m |= macro::kModAlt;
    if (GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0) m |= macro::kModWin;
    return static_cast<uint8_t>(m);
}

bool KeyHeld(int vk) noexcept { return (GetKeyState(vk) & 0x8000) != 0; }

bool WindowIsCadence(HWND hwnd) noexcept {
    if (!hwnd) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    return pid == GetCurrentProcessId();
}

// Letters, digits and a sign for the number fields; everything printable for text
bool CharAllowed(wchar_t ch, int kind, const std::wstring& text, size_t caret) noexcept {
    switch (kind) {
        case 1: return ch >= L'0' && ch <= L'9';
        case 2: return (ch >= L'0' && ch <= L'9') || (ch == L'-' && caret == 0 && text.find(L'-') == std::wstring::npos);
        case 3: return (ch >= L'0' && ch <= L'9') || ((ch == L'.' || ch == L',') && text.find(L'.') == std::wstring::npos);
        default: return ch >= 32 && ch != 127;
    }
}

} // namespace

// =============================================================================
// Lifecycle
// =============================================================================
MacroEditor::MacroEditor(MacroEditorHost host) : m_host(std::move(host)) {}

MacroEditor::~MacroEditor() {
    CancelPick();
    StopTest();
    if (m_hwnd) {
        HWND hwnd = m_hwnd;
        m_hwnd = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        DestroyWindow(hwnd);
    }
}

bool MacroEditor::Open(HINSTANCE instance, HICON bigIcon, HICON smallIcon, const macro::Macro& macro, bool isNew, bool topmost) {
    m_instance = instance;
    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc   = StaticWndProc;
    wc.hInstance     = instance;
    wc.hIcon         = bigIcon;
    wc.hIconSm       = smallIcon;
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kEditorClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    // Position on the cursor's monitor first so GetDpiForWindow returns the target monitor's DPI
    POINT cursor{};
    GetCursorPos(&cursor);
    RECT work{};
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST), &mi)) {
        work = mi.rcWork;
    } else {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    }

    m_hwnd = CreateWindowExW(WS_EX_APPWINDOW | (topmost ? WS_EX_TOPMOST : 0), kEditorClass, L"Cadence macro editor",
                             WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU, work.left, work.top,
                             static_cast<int>(kDefaultW), static_cast<int>(kDefaultH), nullptr, nullptr, instance, this);
    if (!m_hwnd) return false;

    const UINT winDpi = GetDpiForWindow(m_hwnd);
    m_dpi = winDpi > 0 ? static_cast<float>(winDpi) : 96.0f;
    const DWORD corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(m_hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
    const COLORREF border = RGB(36, 36, 44);
    DwmSetWindowAttribute(m_hwnd, DWMWA_BORDER_COLOR, &border, sizeof(border));

    // Centred on the target monitor's work area at its actual DPI, never larger than it
    const int availW = std::max(320, static_cast<int>(work.right - work.left) - 32);
    const int availH = std::max(240, static_cast<int>(work.bottom - work.top) - 32);
    const int w      = std::min(DipToPx(kDefaultW), availW);
    const int h      = std::min(DipToPx(kDefaultH), availH);
    SetWindowPos(m_hwnd, nullptr, work.left + (work.right - work.left - w) / 2, work.top + (work.bottom - work.top - h) / 2, w, h,
                 SWP_NOZORDER | SWP_NOACTIVATE);

    RECT rc{};
    GetClientRect(m_hwnd, &rc);
    m_wDip = PxToDip(rc.right - rc.left);
    m_hDip = PxToDip(rc.bottom - rc.top);
    if (!m_renderer.Initialize(m_hwnd, static_cast<uint32_t>(std::max(1L, rc.right - rc.left)),
                               static_cast<uint32_t>(std::max(1L, rc.bottom - rc.top)), m_dpi)) {
        DestroyWindow(m_hwnd);
        return false;
    }
    Load(macro, isNew);
    ShowWindow(m_hwnd, SW_SHOW);
    SetForegroundWindow(m_hwnd);
    return true;
}

void MacroEditor::Load(const macro::Macro& macro, bool isNew) {
    CancelPick();
    CancelEdit();
    CancelCapture();
    m_draft          = macro;
    m_isNew          = isNew;
    m_dirty          = false;
    m_undo.clear();
    m_redo.clear();
    m_savedUndoIndex = 0;
    m_savedReachable = true;
    m_selection.clear();
    m_anchor.reset();
    m_cursor.reset();
    m_listScroll = 0;
    RebuildRows();
    if (!m_draft.actions.empty()) {
        m_selection = {m_rows.front().path};
        m_anchor = m_cursor = m_rows.front().path;
    }
    if (m_hwnd) {
        const std::wstring title = (isNew ? std::wstring(L"New macro") : L"Edit macro - " + Utf8ToWide(m_draft.name)) + L" - Cadence";
        SetWindowTextW(m_hwnd, title.c_str());
        if (isNew) m_pendingFocus = "f_name";
    }
    m_colorPreviewHwnd = nullptr;
    m_liveRgb.reset();
    UpdateColorPreviewTimer();
    RequestRender();
}

void MacroEditor::BringToFront() {
    if (!m_hwnd) return;
    if (IsIconic(m_hwnd)) ShowWindow(m_hwnd, SW_RESTORE);
    SetForegroundWindow(m_hwnd);
}

void MacroEditor::SetTopmost(bool topmost) {
    if (m_hwnd) SetWindowPos(m_hwnd, topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void MacroEditor::RequestRender() {
    if (m_hwnd) InvalidateRect(m_hwnd, nullptr, FALSE);
}

bool MacroEditor::RequestClose() {
    if (!m_hwnd) return true;
    if (m_dialogOpen) return false;
    StopActivity();
    CommitEdit();
    CancelCapture();
    if (m_dirty) {
        const std::wstring name = m_draft.name.empty() ? std::wstring(L"this macro") : L"\"" + Utf8ToWide(m_draft.name) + L"\"";
        const std::wstring question = L"Save the changes to " + name + L"?";
        const std::weak_ptr<bool> alive = m_alive;
        m_dialogOpen = true;
        const int answer = MessageBoxW(m_hwnd, question.c_str(), L"Macro editor", MB_YESNOCANCEL | MB_ICONQUESTION);
        if (alive.expired() || !m_hwnd) return true; // MainWindow closed us while the modal dialog was up
        m_dialogOpen = false;
        if (answer == IDCANCEL) return false;
        if (answer == IDYES && !Save(false)) return false;
    }
    if (m_hwnd) DestroyWindow(m_hwnd);
    return true;
}

bool MacroEditor::Save(bool close) {
    if (Busy()) return false;
    CommitEdit();
    std::string name = macro::SanitizeText(m_draft.name, macro::kMaxNameBytes, false);
    const auto first = name.find_first_not_of(' ');
    name = (first == std::string::npos) ? std::string() : name.substr(first, name.find_last_not_of(' ') - first + 1);
    if (name.empty()) name = "Macro";
    m_draft.name = name;
    const auto id = m_host.onSave ? m_host.onSave(m_draft) : std::nullopt;
    if (!id) {
        ShowToast(L"Could not save: Cadence holds at most 256 macros", true);
        return false;
    }
    m_draft.id       = *id;
    m_isNew          = false;
    m_dirty          = false;
    m_savedUndoIndex = m_undo.size();
    m_savedReachable = true;
    // Keep the assigned id across all undo/redo snapshots so undoing past the first save never duplicates the macro
    for (auto& s : m_undo) s.draft.id = m_draft.id;
    for (auto& s : m_redo) s.draft.id = m_draft.id;
    if (m_hwnd) {
        const std::wstring title = L"Edit macro - " + Utf8ToWide(m_draft.name) + L" - Cadence";
        SetWindowTextW(m_hwnd, title.c_str());
    }
    if (close && m_hwnd) {
        StopActivity();
        DestroyWindow(m_hwnd);
        return true;
    }
    ShowToast(L"Saved");
    return true;
}

void MacroEditor::ShowToast(std::wstring text, bool warn) {
    m_toast      = std::move(text);
    m_toastWarn  = warn;
    m_toastUntil = GetTickCount64() + (warn ? 3600 : 2400);
    if (m_hwnd) SetTimer(m_hwnd, kTimerToast, 200, nullptr);
    RequestRender();
}

// =============================================================================
// Window procedure
// =============================================================================
LRESULT CALLBACK MacroEditor::StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MacroEditor* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self     = static_cast<MacroEditor*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->m_hwnd = hwnd;
    } else {
        self = reinterpret_cast<MacroEditor*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self && self->m_hwnd == hwnd) return self->WndProc(msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT MacroEditor::WndProc(UINT msg, WPARAM wParam, LPARAM lParam) {
    const HWND hwnd    = m_hwnd; // WM_NCDESTROY clears m_hwnd before the default handling
    const bool testing = m_testRunning.load() || m_countdown > 0;
    const bool locked  = testing || m_recording;
    switch (msg) {
        case WM_NCCALCSIZE:
            if (wParam == TRUE) {
                return 0;
            }
            break;

        case WM_NCHITTEST: {
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ScreenToClient(m_hwnd, &pt);
            const float x = PxToDip(pt.x);
            const float y = PxToDip(pt.y);
            if (!IsZoomed(m_hwnd)) {
                constexpr float b = 6.0f;
                const bool l = x < b, r = x > m_wDip - b, t = y < b, btm = y > m_hDip - b;
                if (t && l) return HTTOPLEFT;
                if (t && r) return HTTOPRIGHT;
                if (btm && l) return HTBOTTOMLEFT;
                if (btm && r) return HTBOTTOMRIGHT;
                if (l) return HTLEFT;
                if (r) return HTRIGHT;
                if (t) return HTTOP;
                if (btm) return HTBOTTOM;
            }
            if (y < kTitleH && x < m_wDip - 92.0f) return HTCAPTION;
            return HTCLIENT;
        }

        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            mmi->ptMinTrackSize = {DipToPx(kMinW), DipToPx(kMinH)};
            // Keep borderless WS_POPUP maximize inside the monitor's work area (never covering the taskbar)
            if (m_hwnd) {
                MONITORINFO mi{};
                mi.cbSize = sizeof(mi);
                if (GetMonitorInfoW(MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
                    mmi->ptMaxPosition = {mi.rcWork.left - mi.rcMonitor.left, mi.rcWork.top - mi.rcMonitor.top};
                    mmi->ptMaxSize     = {mi.rcWork.right - mi.rcWork.left, mi.rcWork.bottom - mi.rcWork.top};
                }
            }
            return 0;
        }

        case WM_SIZE:
            if (wParam != SIZE_MINIMIZED) {
                const uint32_t w = LOWORD(lParam);
                const uint32_t h = HIWORD(lParam);
                if (w > 0 && h > 0) {
                    m_wDip = PxToDip(static_cast<int>(w));
                    m_hDip = PxToDip(static_cast<int>(h));
                    m_renderer.Resize(w, h, m_dpi);
                    RequestRender();
                }
            }
            return 0;

        case WM_DPICHANGED: {
            const float newDpi = static_cast<float>(HIWORD(wParam));
            if (newDpi > 0.0f) m_dpi = newDpi;
            if (const auto* r = reinterpret_cast<const RECT*>(lParam)) {
                SetWindowPos(m_hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            }
            RECT rc{};
            GetClientRect(m_hwnd, &rc);
            const uint32_t w = static_cast<uint32_t>(std::max(1L, rc.right - rc.left));
            const uint32_t h = static_cast<uint32_t>(std::max(1L, rc.bottom - rc.top));
            m_wDip = PxToDip(static_cast<int>(w));
            m_hDip = PxToDip(static_cast<int>(h));
            m_renderer.Resize(w, h, m_dpi);
            RequestRender();
            return 0;
        }

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(m_hwnd, &ps);
            Render(hdc);
            EndPaint(m_hwnd, &ps);
            return 0;
        }

        case WM_ERASEBKGND:
            return 1;

        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT) {
                POINT pt{};
                GetCursorPos(&pt);
                ScreenToClient(m_hwnd, &pt);
                const float x = PxToDip(pt.x), y = PxToDip(pt.y);
                for (auto it = m_hits.rbegin(); it != m_hits.rend(); ++it) {
                    if (!PtInRectF(it->rect, x, y)) continue;
                    if (it->text) {
                        SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
                        return TRUE;
                    }
                    break;
                }
            }
            break;

        case WM_MOUSEMOVE:
            if (!m_trackingMouse) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, m_hwnd, 0};
                m_trackingMouse = TrackMouseEvent(&tme) != FALSE;
            }
            OnMouseMove(PxToDip(GET_X_LPARAM(lParam)), PxToDip(GET_Y_LPARAM(lParam)));
            return 0;

        case WM_MOUSELEAVE:
            m_trackingMouse = false;
            if (!m_hoverId.empty()) {
                m_hoverId.clear();
                RequestRender();
            }
            return 0;

        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
            OnLButtonDown(PxToDip(GET_X_LPARAM(lParam)), PxToDip(GET_Y_LPARAM(lParam)), msg == WM_LBUTTONDBLCLK);
            return 0;

        case WM_RBUTTONUP:
            if (!locked) OnRButtonUp(PxToDip(GET_X_LPARAM(lParam)), PxToDip(GET_Y_LPARAM(lParam)));
            return 0;

        case WM_MBUTTONDOWN:
            if (m_capture == Capture::Trigger) OnCaptureMouse(macro::MouseInput::Middle);
            return 0;

        case WM_XBUTTONDOWN:
            if (m_capture == Capture::Trigger) {
                OnCaptureMouse(GET_XBUTTON_WPARAM(wParam) == XBUTTON1 ? macro::MouseInput::X1 : macro::MouseInput::X2);
            }
            return TRUE;

        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL: {
            const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            if (m_capture == Capture::Trigger) {
                if (delta != 0) {
                    if (msg == WM_MOUSEWHEEL) OnCaptureMouse(delta > 0 ? macro::MouseInput::WheelUp : macro::MouseInput::WheelDown);
                    else OnCaptureMouse(delta > 0 ? macro::MouseInput::WheelRight : macro::MouseInput::WheelLeft);
                }
                return 0;
            }
            if (msg == WM_MOUSEHWHEEL || locked) return 0;
            m_wheelAccum += delta;
            const int notches = m_wheelAccum / WHEEL_DELTA;
            m_wheelAccum -= notches * WHEEL_DELTA;
            if (notches != 0) {
                POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                ScreenToClient(m_hwnd, &pt);
                OnWheel(PxToDip(pt.x), PxToDip(pt.y), notches);
            }
            return 0;
        }

        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            if (locked) return 0; // test run or recording: keyboard does not edit the macro
            if (OnKeyDown(wParam, msg == WM_SYSKEYDOWN)) return 0;
            break;

        case WM_KEYUP:
        case WM_SYSKEYUP:
            if (locked || OnKeyUp(wParam)) return 0;
            break;

        case WM_CHAR:
            if (!locked) OnChar(static_cast<wchar_t>(wParam));
            return 0;

        case WM_SYSCHAR:
            if (m_swallowSysChar || m_capture != Capture::None || locked) {
                m_swallowSysChar = false;
                return 0;
            }
            break;

        case WM_SYSCOMMAND:
            // Suppress Alt / Alt+Space system menu when plain Alt or right after capturing an Alt+<key>
            if ((wParam & 0xFFF0) == SC_KEYMENU && (lParam == 0 || m_swallowSysChar || m_capture != Capture::None)) {
                m_swallowSysChar = false;
                return 0;
            }
            break;

        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE) {
                CommitEdit();
                CancelCapture();
            }
            RequestRender();
            return 0;

        case WM_TIMER:
            if (wParam == kTimerCountdown) {
                if (--m_countdown <= 0) {
                    m_countdown = 0;
                    KillTimer(m_hwnd, kTimerCountdown);
                    StartTest();
                }
                RequestRender();
            } else if (wParam == kTimerSample) {
                if (m_recording && g_recordOptions.mouseMoves) {
                    POINT pt{};
                    if (GetCursorPos(&pt) && (!m_havePos || pt.x != m_lastPos.x || pt.y != m_lastPos.y)) {
                        m_havePos = true;
                        m_lastPos = pt;
                        if (!WindowIsCadence(WindowFromPoint(pt)) && m_recorded.size() < kMaxRecorded) {
                            m_recorded.push_back(macro::RecordedEvent{macro::RecordedKind::Move, 0, true, pt.x, pt.y,
                                                                      static_cast<uint32_t>(GetMessageTime())});
                        }
                    }
                }
            } else if (wParam == kTimerToast) {
                if (GetTickCount64() >= m_toastUntil) {
                    m_toast.clear();
                    KillTimer(m_hwnd, kTimerToast);
                    RequestRender();
                }
            } else if (wParam == kTimerColorPreview) {
                SampleLiveColorPreview();
            }
            return 0;

        case kMsgTestDone:
            if (m_testThread.joinable()) {
                m_testThread.join();
                const uint64_t failed = m_testFailedInputs.load(std::memory_order_acquire);
                if (failed > 0) {
                    ShowToast(L"Test run finished - Windows blocked some input (target may need admin)", true);
                } else {
                    ShowToast(L"Test run finished");
                }
            }
            m_testRunning = false;
            RequestRender();
            return 0;

        case WM_CLOSE:
            RequestClose();
            return 0;

        case WM_DESTROY:
            CancelPick();
            StopTest();
            if (m_recording) StopRecording(false);
            m_countdown = 0;
            KillTimer(m_hwnd, kTimerCountdown);
            KillTimer(m_hwnd, kTimerSample);
            KillTimer(m_hwnd, kTimerToast);
            KillTimer(m_hwnd, kTimerColorPreview);
            m_colorPreviewSampler.reset();
            m_renderer.Shutdown();
            return 0;

        case WM_NCDESTROY: {
            m_hwnd = nullptr;
            if (m_host.onClosed) m_host.onClosed();
            break;
        }

        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// =============================================================================
// Mouse
// =============================================================================
void MacroEditor::RegisterHit(D2D1_RECT_F rc, std::string id, std::function<void()> onClick, std::function<void(int)> onWheel, bool text) {
    m_hits.push_back(Hit{rc, std::move(id), std::move(onClick), std::move(onWheel), text});
}

void MacroEditor::OnMouseMove(float x, float y) {
    std::string hover;
    for (auto it = m_hits.rbegin(); it != m_hits.rend(); ++it) {
        if (PtInRectF(it->rect, x, y)) {
            hover = it->id;
            break;
        }
    }
    if (hover != m_hoverId) {
        m_hoverId = std::move(hover);
        RequestRender();
    }
}

void MacroEditor::OnLButtonDown(float x, float y, bool dbl) {
    const bool testing = m_testRunning.load() || m_countdown > 0;
    const bool rec     = m_recording;
    for (auto it = m_hits.rbegin(); it != m_hits.rend(); ++it) {
        if (!PtInRectF(it->rect, x, y)) continue;
        if (testing && it->id != "test_btn" && it->id != "close" && it->id != "min" && it->id != "max") return;
        if (rec && it->id != "t_rec" && it->id != "close" && it->id != "min" && it->id != "max") return;
        if (m_edit && it->id != m_edit->id) CommitEdit();
        if (m_capture != Capture::None && it->id != "trig_cap" && it->id != "i_key") CancelCapture();
        if (it->onClick) {
            m_dblClick = dbl;
            auto fn = it->onClick; // the handler may rebuild m_hits
            fn();
            m_dblClick = false;
        }
        return;
    }
    if (testing || rec) return;
    CommitEdit();
    CancelCapture();
    RequestRender();
}

void MacroEditor::OnRButtonUp(float x, float y) {
    for (auto it = m_hits.rbegin(); it != m_hits.rend(); ++it) {
        if (!PtInRectF(it->rect, x, y)) continue;
        if (it->id.starts_with("row_")) {
            // Commit any open inspector field BEFORE changing selection so edits land on the right row
            CommitEdit();
            CancelCapture();
            const size_t row = static_cast<size_t>(std::stoul(it->id.substr(4)));
            if (row < m_rows.size() && std::find(m_selection.begin(), m_selection.end(), m_rows[row].path) == m_selection.end()) {
                SelectRow(row, false, false);
            }
            ShowRowMenu();
        } else if (it->id == "list_bg") {
            CommitEdit();
            CancelCapture();
            ShowRowMenu();
        }
        return;
    }
}

void MacroEditor::OnWheel(float x, float y, int notches) {
    for (auto it = m_hits.rbegin(); it != m_hits.rend(); ++it) {
        if (!PtInRectF(it->rect, x, y)) continue;
        if (it->onWheel) {
            if (m_edit && m_edit->id == it->id) CommitEdit();
            auto fn = it->onWheel;
            fn(notches);
            return;
        }
        if (it->id.starts_with("row_") || it->id == "list_bg") break;
        return;
    }
    if (x > kPanelW && y > m_listTop && y < m_listBottom) {
        m_listScroll = std::max(0, m_listScroll - notches * 3); // clamped when the list is drawn
        RequestRender();
    }
}

// =============================================================================
// Keyboard
// =============================================================================
bool MacroEditor::OnKeyDown(WPARAM vk, bool sys) {
    if (m_capture != Capture::None) {
        if (vk == VK_ESCAPE) {
            CancelCapture();
            return true;
        }
        if (IsModifierKey(vk)) {
            m_captureModPressed = true;
            return true; // the key comes next, or the modifier alone on its release
        }
        if (vk == VK_PROCESSKEY || vk == VK_PACKET) return true;
        m_captureKeyDown = true;
        if (sys) m_swallowSysChar = true;
        FinishCapture(static_cast<uint16_t>(vk), false, macro::MouseInput::Left, HeldModifiers());
        return true;
    }
    if (m_edit) return EditKey(vk) || !sys;

    const bool alt   = KeyHeld(VK_MENU);
    const bool ctrl  = KeyHeld(VK_CONTROL) && !alt; // AltGr reports Ctrl+Alt; never treat it as Ctrl shortcut
    const bool shift = KeyHeld(VK_SHIFT);

    if (alt && !KeyHeld(VK_CONTROL) && (vk == VK_UP || vk == VK_DOWN)) {
        ApplyEdit([&](auto& a) { return macro::MoveActions(a, m_selection, vk == VK_UP); }, nullptr);
        return true;
    }
    if (sys) return false; // Alt+F4 and the like

    if (ctrl) {
        switch (vk) {
            case 'S': Save(false); return true;
            case 'Z': shift ? Redo() : Undo(); return true;
            case 'Y': Redo(); return true;
            case 'C': CopySelection(false); return true;
            case 'X': CopySelection(true); return true;
            case 'V': Paste(); return true;
            case 'D': ApplyEdit([&](auto& a) { return macro::DuplicateActions(a, m_selection); }, L"A macro holds at most 20000 actions"); return true;
            case 'G':
                if (shift) ApplyEdit([&](auto& a) { return macro::UngroupAction(a, m_selection); }, nullptr);
                else ApplyEdit([&](auto& a) { return macro::GroupActions(a, m_selection); }, L"Groups can be nested 16 levels deep");
                return true;
            case 'A':
                m_selection.clear();
                for (const auto& r : m_rows) m_selection.push_back(r.path);
                if (!m_rows.empty()) {
                    m_anchor = m_rows.front().path;
                    m_cursor = m_rows.back().path;
                } else {
                    m_anchor.reset();
                    m_cursor.reset();
                }
                RequestRender();
                return true;
            default: break;
        }
        return false;
    }
    switch (vk) {
        case VK_DELETE:
        case VK_BACK:
            ApplyEdit([&](auto& a) { return macro::DeleteActions(a, m_selection); }, nullptr);
            return true;
        case VK_UP:
        case VK_DOWN:
            MoveSelectionCursor(vk == VK_UP ? -1 : 1, shift);
            return true;
        case VK_HOME:
        case VK_END:
            if (!m_rows.empty()) SelectRow(vk == VK_HOME ? 0 : m_rows.size() - 1, shift, false);
            return true;
        case VK_PRIOR:
        case VK_NEXT:
            MoveSelectionCursor((vk == VK_PRIOR ? -1 : 1) * std::max(1, m_listRows - 1), shift);
            return true;
        case VK_INSERT:
            ShowAddMenu();
            return true;
        case VK_ESCAPE:
            if (m_picking) {
                CancelPick();
                return true;
            }
            m_selection.clear();
            m_anchor.reset();
            m_cursor.reset();
            RequestRender();
            return true;
        default:
            return false;
    }
}

bool MacroEditor::OnKeyUp(WPARAM vk) {
    if (m_capture == Capture::None) return false;
    if (IsModifierKey(vk) && !m_captureKeyDown && m_captureModPressed) {
        // A modifier pressed and released alone during capture is the key itself
        uint16_t key = static_cast<uint16_t>(vk); // Win keys stay left / right, like Raw Input reports them
        switch (ModifierBit(vk)) {
            case macro::kModCtrl:  key = VK_CONTROL; break;
            case macro::kModShift: key = VK_SHIFT; break;
            case macro::kModAlt:   key = VK_MENU; break;
            default: break;
        }
        FinishCapture(key, false, macro::MouseInput::Left, static_cast<uint8_t>(HeldModifiers() & ~ModifierBit(vk)));
    }
    return true;
}

void MacroEditor::OnChar(wchar_t ch) {
    if (!m_edit) return;
    if (ch == L'\r' || ch == L'\n' || ch == L'\t' || ch == 27 || ch == L'\b') return; // handled as keys
    if (KeyHeld(VK_CONTROL) && !KeyHeld(VK_MENU)) return;                                  // shortcuts, not text
    const int kind = static_cast<int>(m_edit->kind);
    // Validate against the post-clear state BEFORE clearing selectAll, so invalid keys never wipe the field
    const std::wstring emptyStr;
    const std::wstring& checkText = m_edit->selectAll ? emptyStr : m_edit->text;
    const size_t checkCaret       = m_edit->selectAll ? 0u : m_edit->caret;
    if (!CharAllowed(ch, kind, checkText, checkCaret)) return;
    if (m_edit->selectAll) {
        m_edit->text.clear();
        m_edit->caret     = 0;
        m_edit->selectAll = false;
    }
    if (m_edit->kind == FieldKind::Decimal && ch == L',') ch = L'.';
    EditInsert(std::wstring_view(&ch, 1));
}

// =============================================================================
// Text fields
// =============================================================================
void MacroEditor::BeginEdit(const char* id, const std::wstring& text, FieldKind kind, size_t maxChars, bool newlines,
                            std::function<void(const std::wstring&)> commit) {
    if (m_edit && m_edit->id == id) return;
    CommitEdit();
    TextEdit e;
    e.id        = id;
    e.text      = text;
    e.caret     = text.size();
    e.selectAll = true;
    e.kind      = kind;
    e.maxChars  = maxChars;
    e.newlines  = newlines;
    e.commit    = std::move(commit);
    m_edit      = std::move(e);
    m_editScroll = 0.0f;
    RequestRender();
}

void MacroEditor::CommitEdit() {
    if (!m_edit) return;
    TextEdit e = std::move(*m_edit);
    m_edit.reset();
    if (e.commit) e.commit(e.text);
    RequestRender();
}

void MacroEditor::CancelEdit() {
    if (!m_edit) return;
    m_edit.reset();
    RequestRender();
}

void MacroEditor::EditInsert(std::wstring_view s) {
    auto& e = *m_edit;
    if (e.selectAll) {
        e.text.clear();
        e.caret     = 0;
        e.selectAll = false;
    }
    const size_t room = e.maxChars > e.text.size() ? e.maxChars - e.text.size() : 0;
    const bool   cut  = s.size() > room;
    std::wstring add(s.substr(0, room));
    // Only strip a trailing high surrogate if truncation split a multi-unit paste; single WM_CHAR surrogates arrive one by one
    if (cut && !add.empty() && IS_HIGH_SURROGATE(add.back())) add.pop_back();
    e.text.insert(e.caret, add);
    e.caret += add.size();
    RequestRender();
}

bool MacroEditor::EditKey(WPARAM vk) {
    auto& e = *m_edit;
    const bool ctrl  = KeyHeld(VK_CONTROL) && !KeyHeld(VK_MENU); // AltGr is not a Ctrl shortcut
    const bool shift = KeyHeld(VK_SHIFT);
    const auto stepLeft = [&](size_t i) { return (i >= 2 && IS_LOW_SURROGATE(e.text[i - 1]) && IS_HIGH_SURROGATE(e.text[i - 2])) ? 2u : 1u; };
    const auto stepRight = [&](size_t i) {
        return (i + 1 < e.text.size() && IS_HIGH_SURROGATE(e.text[i]) && IS_LOW_SURROGATE(e.text[i + 1])) ? 2u : 1u;
    };

    switch (vk) {
        case VK_RETURN:
            if (shift && e.newlines) {
                EditInsert(L"↵"); // shown as a return arrow, saved as a new line
                return true;
            }
            CommitEdit();
            return true;
        case VK_TAB:
            CommitEdit();
            return true;
        case VK_ESCAPE:
            CancelEdit();
            return true;
        case VK_LEFT:
            if (e.selectAll) e.caret = 0;
            else if (e.caret > 0) e.caret -= stepLeft(e.caret);
            e.selectAll = false;
            break;
        case VK_RIGHT:
            if (e.selectAll) e.caret = e.text.size();
            else if (e.caret < e.text.size()) e.caret += stepRight(e.caret);
            e.selectAll = false;
            break;
        case VK_HOME:
            e.caret     = 0;
            e.selectAll = false;
            break;
        case VK_END:
            e.caret     = e.text.size();
            e.selectAll = false;
            break;
        case VK_BACK:
            if (e.selectAll) {
                e.text.clear();
                e.caret = 0;
            } else if (e.caret > 0) {
                const size_t n = stepLeft(e.caret);
                e.text.erase(e.caret - n, n);
                e.caret -= n;
            }
            e.selectAll = false;
            break;
        case VK_DELETE:
            if (e.selectAll) {
                e.text.clear();
                e.caret = 0;
            } else if (e.caret < e.text.size()) {
                e.text.erase(e.caret, stepRight(e.caret));
            }
            e.selectAll = false;
            break;
        default:
            if (!ctrl) return false;
            if (vk == 'A') {
                e.selectAll = true;
                break;
            }
            if (vk == 'C' || vk == 'X') {
                if (OpenClipboard(m_hwnd)) {
                    EmptyClipboard();
                    const size_t bytes = (e.text.size() + 1) * sizeof(wchar_t);
                    if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
                        if (void* dst = GlobalLock(mem)) {
                            std::memcpy(dst, e.text.c_str(), bytes);
                            GlobalUnlock(mem);
                            if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
                        } else {
                            GlobalFree(mem);
                        }
                    }
                    CloseClipboard();
                }
                if (vk == 'X') {
                    e.text.clear();
                    e.caret = 0;
                }
                e.selectAll = false;
                break;
            }
            if (vk == 'V') {
                std::wstring pasted;
                if (OpenClipboard(m_hwnd)) {
                    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
                        const size_t maxUnits = std::min<size_t>(GlobalSize(h) / sizeof(wchar_t), 8192);
                        if (const auto* src = static_cast<const wchar_t*>(GlobalLock(h))) {
                            pasted.assign(src, wcsnlen(src, maxUnits));
                            GlobalUnlock(h);
                        }
                    }
                    CloseClipboard();
                }
                const std::wstring baseText = e.selectAll ? std::wstring() : e.text;
                const size_t       basePos  = e.selectAll ? 0u : e.caret;
                std::wstring clean;
                const int kind = static_cast<int>(e.kind);
                for (wchar_t ch : pasted) {
                    if (ch == L'\r') continue;
                    if (ch == L'\n') {
                        if (e.newlines) clean += L'↵';
                        else if (e.kind == FieldKind::Text) clean += L' ';
                        continue;
                    }
                    if (ch == L'\t') {
                        if (e.kind == FieldKind::Text) clean += e.newlines ? L'\t' : L' ';
                        continue;
                    }
                    if (!CharAllowed(ch, kind, baseText + clean, basePos + clean.size())) continue;
                    clean += (e.kind == FieldKind::Decimal && ch == L',') ? L'.' : ch;
                }
                if (!clean.empty()) EditInsert(clean);
                break;
            }
            if (vk == 'S') {
                CommitEdit();
                Save(false);
                return true;
            }
            return false;
    }
    RequestRender();
    return true;
}

// =============================================================================
// Capturing keys and buttons
// =============================================================================
void MacroEditor::BeginCapture(Capture what) {
    CommitEdit();
    m_capture           = what;
    m_captureKeyDown    = false;
    m_captureModPressed = false;
    SetFocus(m_hwnd);
    RequestRender();
}

void MacroEditor::CancelCapture() {
    if (m_capture == Capture::None) return;
    m_capture           = Capture::None;
    m_captureKeyDown    = false;
    m_captureModPressed = false;
    RequestRender();
}

bool MacroEditor::OnCaptureMouse(macro::MouseInput input) {
    if (m_capture != Capture::Trigger) return false;
    FinishCapture(0, true, input, HeldModifiers());
    return true;
}

void MacroEditor::FinishCapture(uint16_t vk, bool isMouse, macro::MouseInput mouse, uint8_t mods) {
    const Capture what = m_capture;
    m_capture = Capture::None;
    if (what == Capture::Trigger) {
        if (isMouse) {
            SetTrigger(macro::MouseTrigger{mouse, mods, macro::TriggerMode::Toggle, false});
        } else if (vk > 0 && vk < 255) {
            SetTrigger(macro::KeyTrigger{vk, static_cast<uint8_t>(mods & ~ModifierBit(vk)), macro::TriggerMode::Toggle, false});
        }
    } else if (what == Capture::ActionKey && !isMouse && vk > 0 && vk < 255) {
        ModifySelected([&](macro::Action& a) {
            auto* k = std::get_if<macro::KeyAction>(&a.data);
            if (!k) return false;
            const uint8_t cleanMods = static_cast<uint8_t>(mods & ~ModifierBit(vk));
            if (k->vk == vk && k->modifiers == cleanMods) return false;
            k->vk        = vk;
            k->modifiers = cleanMods;
            return true;
        });
    }
    RequestRender();
}

void MacroEditor::SetTrigger(macro::Trigger trigger) {
    ModifyMacro([&](macro::Macro& m) {
        // Keep the mode the macro had
        if (const auto mode = TriggerModeOf(m)) {
            if (auto* k = std::get_if<macro::KeyTrigger>(&trigger)) k->mode = *mode;
            if (auto* t = std::get_if<macro::MouseTrigger>(&trigger)) t->mode = *mode;
        }
        auto sameTrigger = [](const macro::Trigger& a, const macro::Trigger& b) {
            if (a.index() != b.index()) return false;
            if (const auto* ka = std::get_if<macro::KeyTrigger>(&a)) {
                const auto& kb = std::get<macro::KeyTrigger>(b);
                return ka->vk == kb.vk && ka->modifiers == kb.modifiers && ka->mode == kb.mode && ka->suppress == kb.suppress;
            }
            if (const auto* ma = std::get_if<macro::MouseTrigger>(&a)) {
                const auto& mb = std::get<macro::MouseTrigger>(b);
                return ma->input == mb.input && ma->modifiers == mb.modifiers && ma->mode == mb.mode && ma->suppress == mb.suppress;
            }
            if (const auto* ca = std::get_if<macro::ColorTrigger>(&a)) {
                const auto& cb = std::get<macro::ColorTrigger>(b);
                return ca->x == cb.x && ca->y == cb.y && ca->useCursor == cb.useCursor &&
                       ca->windowRelative == cb.windowRelative && ca->xPct == cb.xPct && ca->yPct == cb.yPct &&
                       ca->rgb == cb.rgb && ca->tolerance == cb.tolerance && ca->whenMatches == cb.whenMatches &&
                       ca->once == cb.once && ca->pollHz == cb.pollHz;
            }
            return std::holds_alternative<macro::NoTrigger>(a);
        };
        if (sameTrigger(m.trigger, trigger)) return false;
        m.trigger = std::move(trigger);
        return true;
    });
}

// =============================================================================
// Menus
// =============================================================================
void MacroEditor::ShowTriggerMenu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    enum : UINT { kPress = 1, kLeft, kRight, kMiddle, kX1, kX2, kWUp, kWDown, kWLeft, kWRight, kColor, kNone };
    AppendMenuW(menu, MF_STRING, kPress, L"Press a key or mouse button...");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kLeft, L"Left click");
    AppendMenuW(menu, MF_STRING, kRight, L"Right click");
    AppendMenuW(menu, MF_STRING, kMiddle, L"Middle click");
    AppendMenuW(menu, MF_STRING, kX1, L"Mouse 4");
    AppendMenuW(menu, MF_STRING, kX2, L"Mouse 5");
    AppendMenuW(menu, MF_STRING, kWUp, L"Wheel up");
    AppendMenuW(menu, MF_STRING, kWDown, L"Wheel down");
    AppendMenuW(menu, MF_STRING, kWLeft, L"Wheel left");
    AppendMenuW(menu, MF_STRING, kWRight, L"Wheel right");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kColor, L"Color on screen (pick pixel)...");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kNone, L"No trigger (run from the list only)");
    POINT pt{};
    GetCursorPos(&pt);
    const std::weak_ptr<bool> alive = m_alive;
    m_dialogOpen = true;
    const UINT cmd = static_cast<UINT>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, m_hwnd, nullptr));
    DestroyMenu(menu);
    if (alive.expired() || !m_hwnd) return;
    m_dialogOpen = false;
    const auto mouse = [&](macro::MouseInput in) { SetTrigger(macro::MouseTrigger{in, HeldModifiers(), macro::TriggerMode::Toggle, false}); };
    switch (cmd) {
        case kPress:  BeginCapture(Capture::Trigger); break;
        case kLeft:   mouse(macro::MouseInput::Left); break;
        case kRight:  mouse(macro::MouseInput::Right); break;
        case kMiddle: mouse(macro::MouseInput::Middle); break;
        case kX1:     mouse(macro::MouseInput::X1); break;
        case kX2:     mouse(macro::MouseInput::X2); break;
        case kWUp:    mouse(macro::MouseInput::WheelUp); break;
        case kWDown:  mouse(macro::MouseInput::WheelDown); break;
        case kWLeft:  mouse(macro::MouseInput::WheelLeft); break;
        case kWRight: mouse(macro::MouseInput::WheelRight); break;
        case kColor:  PickColorTrigger(); break;
        case kNone:
            ModifyMacro([](macro::Macro& m) {
                if (std::holds_alternative<macro::NoTrigger>(m.trigger)) return false;
                m.trigger = macro::NoTrigger{};
                return true;
            });
            break;
        default: break;
    }
}

void MacroEditor::ShowAddMenu() {
    if (Busy()) return;
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    enum : UINT { kKey = 1, kClick, kMove, kWheel, kText, kWait, kGroup, kNote };
    AppendMenuW(menu, MF_STRING, kKey, L"Key press");
    AppendMenuW(menu, MF_STRING, kClick, L"Mouse click");
    AppendMenuW(menu, MF_STRING, kMove, L"Mouse move");
    AppendMenuW(menu, MF_STRING, kWheel, L"Scroll");
    AppendMenuW(menu, MF_STRING, kText, L"Type text");
    AppendMenuW(menu, MF_STRING, kWait, L"Wait");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kGroup, L"Repeat group");
    AppendMenuW(menu, MF_STRING, kNote, L"Note");
    POINT pt{};
    GetCursorPos(&pt);
    const std::weak_ptr<bool> alive = m_alive;
    m_dialogOpen = true;
    const UINT cmd = static_cast<UINT>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, m_hwnd, nullptr));
    DestroyMenu(menu);
    if (alive.expired() || !m_hwnd) return;
    m_dialogOpen = false;
    switch (cmd) {
        case kKey:
            if (AddAction(macro::Action{macro::KeyAction{'A', macro::PressMode::Press, 0, 0, true}})) {
                BeginCapture(Capture::ActionKey);
            }
            break;
        case kClick: (void)AddAction(macro::Action{macro::MouseButtonAction{}}); break;
        case kMove: {
            POINT cur{};
            GetCursorPos(&cur);
            (void)AddAction(macro::Action{macro::MouseMoveAction{macro::MoveMode::Absolute, cur.x, cur.y, 0}});
            break;
        }
        case kWheel: (void)AddAction(macro::Action{macro::MouseWheelAction{-120, false}}); break;
        case kText:
            if (AddAction(macro::Action{macro::TextAction{}})) m_pendingFocus = "i_text";
            break;
        case kWait:
            if (AddAction(macro::Action{macro::WaitAction{100, 100}})) m_pendingFocus = "i_wait";
            break;
        case kGroup: (void)AddAction(macro::Action{macro::GroupAction{2, {}}}); break;
        case kNote:
            if (AddAction(macro::Action{macro::CommentAction{}})) m_pendingFocus = "i_text";
            break;
        default: break;
    }
}

void MacroEditor::ShowRecordMenu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    const auto check = [](bool on) { return static_cast<UINT>(MF_STRING | (on ? MF_CHECKED : MF_UNCHECKED)); };
    AppendMenuW(menu, check(g_recordOptions.waits), 1, L"Record pauses between inputs");
    AppendMenuW(menu, check(g_recordOptions.clickPositions), 2, L"Record where clicks happen");
    AppendMenuW(menu, check(g_recordOptions.mouseMoves), 3, L"Record mouse movement");
    POINT pt{};
    GetCursorPos(&pt);
    const std::weak_ptr<bool> alive = m_alive;
    m_dialogOpen = true;
    const UINT cmd = static_cast<UINT>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, m_hwnd, nullptr));
    DestroyMenu(menu);
    if (alive.expired() || !m_hwnd) return;
    m_dialogOpen = false;
    if (cmd == 1) g_recordOptions.waits = !g_recordOptions.waits;
    if (cmd == 2) g_recordOptions.clickPositions = !g_recordOptions.clickPositions;
    if (cmd == 3) g_recordOptions.mouseMoves = !g_recordOptions.mouseMoves;
    RequestRender();
}

void MacroEditor::ShowRowMenu() {
    if (Busy()) return;
    const auto top   = macro::TopLevelSelection(m_draft.actions, m_selection);
    const bool any   = !top.empty();
    const bool block = macro::IsSiblingBlock(top);
    const bool group = top.size() == 1 && std::holds_alternative<macro::GroupAction>(macro::ActionAt(m_draft.actions, top[0])->data);
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    const auto item = [&](UINT id, const wchar_t* text, bool on) {
        AppendMenuW(menu, static_cast<UINT>(MF_STRING | (on ? MF_ENABLED : MF_GRAYED)), id, text);
    };
    item(1, L"Cut\tCtrl+X", any);
    item(2, L"Copy\tCtrl+C", any);
    item(3, L"Paste\tCtrl+V", !g_clipboard.empty());
    item(4, L"Duplicate\tCtrl+D", any);
    item(5, L"Delete\tDel", any);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    item(6, L"Group\tCtrl+G", block);
    item(7, L"Ungroup\tCtrl+Shift+G", group);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    item(8, L"Move up\tAlt+Up", block);
    item(9, L"Move down\tAlt+Down", block);
    POINT pt{};
    GetCursorPos(&pt);
    const std::weak_ptr<bool> alive = m_alive;
    m_dialogOpen = true;
    const UINT cmd = static_cast<UINT>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, m_hwnd, nullptr));
    DestroyMenu(menu);
    if (alive.expired() || !m_hwnd) return;
    m_dialogOpen = false;
    switch (cmd) {
        case 1: CopySelection(true); break;
        case 2: CopySelection(false); break;
        case 3: Paste(); break;
        case 4: ApplyEdit([&](auto& a) { return macro::DuplicateActions(a, m_selection); }, L"A macro holds at most 20000 actions"); break;
        case 5: ApplyEdit([&](auto& a) { return macro::DeleteActions(a, m_selection); }, nullptr); break;
        case 6: ApplyEdit([&](auto& a) { return macro::GroupActions(a, m_selection); }, L"Groups can be nested 16 levels deep"); break;
        case 7: ApplyEdit([&](auto& a) { return macro::UngroupAction(a, m_selection); }, nullptr); break;
        case 8: ApplyEdit([&](auto& a) { return macro::MoveActions(a, m_selection, true); }, nullptr); break;
        case 9: ApplyEdit([&](auto& a) { return macro::MoveActions(a, m_selection, false); }, nullptr); break;
        default: break;
    }
}

// =============================================================================
// Editing
// =============================================================================
bool MacroEditor::AddAction(macro::Action action) {
    const bool isGroup = std::holds_alternative<macro::GroupAction>(action.data);
    std::vector<macro::Action> items;
    items.push_back(std::move(action));
    return ApplyEdit([&](auto& a) { return macro::InsertActions(a, m_selection, std::move(items)); },
                     isGroup ? L"Action or group nesting limit reached" : L"A macro holds at most 20000 actions");
}

void MacroEditor::PushUndo(Snapshot snap) {
    if (m_savedReachable && m_undo.size() < m_savedUndoIndex) {
        m_savedReachable = false; // branched away from an earlier undone point
    }
    m_undo.push_back(std::move(snap));
    size_t total = 0;
    for (const auto& s : m_undo) total += macro::CountActions(s.draft.actions);
    while (m_undo.size() > 1 && (m_undo.size() > kMaxUndoSteps || total > kMaxUndoActions)) {
        total -= macro::CountActions(m_undo.front().draft.actions);
        m_undo.erase(m_undo.begin());
        if (m_savedUndoIndex > 0) --m_savedUndoIndex;
        else m_savedReachable = false;
    }
}

void MacroEditor::OnChanged() {
    m_dirty = true;
    m_redo.clear();
    RebuildRows();
    UpdateColorPreviewTimer();
    RequestRender();
}

bool MacroEditor::ModifyMacro(const std::function<bool(macro::Macro&)>& fn) {
    if (Busy()) return false;
    Snapshot before{m_draft, m_selection};
    if (!fn(m_draft)) {
        RequestRender();
        return false;
    }
    PushUndo(std::move(before));
    OnChanged();
    return true;
}

bool MacroEditor::ModifySelected(const std::function<bool(macro::Action&)>& fn) {
    if (Busy() || m_selection.size() != 1) return false;
    const macro::ActionPath path = m_selection.front();
    return ModifyMacro([&](macro::Macro& m) {
        macro::Action* a = macro::ActionAt(m.actions, path);
        if (!a) return false;
        try {
            return fn(*a);
        } catch (const std::bad_variant_access&) {
            return false; // a control drawn for another action was clicked before the next frame
        }
    });
}

bool MacroEditor::ApplyEdit(const std::function<std::optional<std::vector<macro::ActionPath>>(std::vector<macro::Action>&)>& edit,
                            const wchar_t* refused) {
    if (Busy()) return false;
    Snapshot before{m_draft, m_selection};
    auto next = edit(m_draft.actions);
    if (!next) {
        if (refused) ShowToast(refused, true);
        return false;
    }
    PushUndo(std::move(before));
    m_selection = std::move(*next);
    m_anchor.reset();
    m_cursor.reset();
    if (!m_selection.empty()) {
        m_anchor = m_selection.front();
        m_cursor = m_selection.back();
    }
    OnChanged();
    if (m_cursor) {
        if (const auto row = RowOf(*m_cursor)) EnsureRowVisible(*row);
    }
    return true;
}

void MacroEditor::Undo() {
    if (m_undo.empty() || Busy()) return;
    CancelEdit();
    const std::string keepId = m_draft.id;
    m_redo.push_back(Snapshot{std::move(m_draft), std::move(m_selection)});
    m_draft     = std::move(m_undo.back().draft);
    m_selection = std::move(m_undo.back().selection);
    if (!keepId.empty()) m_draft.id = keepId;
    m_undo.pop_back();
    m_dirty = !(m_savedReachable && m_undo.size() == m_savedUndoIndex);
    RebuildRows();
    m_anchor = m_selection.empty() ? std::nullopt : std::optional(m_selection.front());
    m_cursor = m_selection.empty() ? std::nullopt : std::optional(m_selection.back());
    if (m_cursor) {
        if (const auto row = RowOf(*m_cursor)) EnsureRowVisible(*row);
    }
    UpdateColorPreviewTimer();
    RequestRender();
}

void MacroEditor::Redo() {
    if (m_redo.empty() || Busy()) return;
    CancelEdit();
    const std::string keepId = m_draft.id;
    m_undo.push_back(Snapshot{std::move(m_draft), std::move(m_selection)});
    m_draft     = std::move(m_redo.back().draft);
    m_selection = std::move(m_redo.back().selection);
    if (!keepId.empty()) m_draft.id = keepId;
    m_redo.pop_back();
    m_dirty = !(m_savedReachable && m_undo.size() == m_savedUndoIndex);
    RebuildRows();
    m_anchor = m_selection.empty() ? std::nullopt : std::optional(m_selection.front());
    m_cursor = m_selection.empty() ? std::nullopt : std::optional(m_selection.back());
    if (m_cursor) {
        if (const auto row = RowOf(*m_cursor)) EnsureRowVisible(*row);
    }
    UpdateColorPreviewTimer();
    RequestRender();
}

void MacroEditor::RebuildRows() {
    m_rows = macro::FlattenActions(m_draft.actions);
    // Drop selected paths that no longer exist
    std::erase_if(m_selection, [&](const macro::ActionPath& p) { return macro::ActionAt(m_draft.actions, p) == nullptr; });
}

std::optional<size_t> MacroEditor::RowOf(const macro::ActionPath& path) const {
    // Rows are in path order, so a binary search finds it
    const auto it = std::lower_bound(m_rows.begin(), m_rows.end(), path,
                                     [](const macro::ActionRow& r, const macro::ActionPath& p) { return r.path < p; });
    if (it == m_rows.end() || it->path != path) return std::nullopt;
    return static_cast<size_t>(it - m_rows.begin());
}

macro::Action* MacroEditor::SelectedAction() {
    if (m_selection.size() != 1) return nullptr;
    return macro::ActionAt(m_draft.actions, m_selection.front());
}

void MacroEditor::SelectRow(size_t row, bool extend, bool toggle) {
    if (row >= m_rows.size()) return;
    const macro::ActionPath& path = m_rows[row].path;
    if (toggle) {
        const auto it = std::find(m_selection.begin(), m_selection.end(), path);
        if (it != m_selection.end()) m_selection.erase(it);
        else m_selection.push_back(path);
        m_anchor = path;
    } else if (extend && m_anchor) {
        const size_t a = RowOf(*m_anchor).value_or(row);
        m_selection.clear();
        for (size_t r = std::min(a, row); r <= std::max(a, row); ++r) m_selection.push_back(m_rows[r].path);
    } else {
        m_selection = {path};
        m_anchor    = path;
    }
    m_cursor = path;
    EnsureRowVisible(row);
    RequestRender();
}

void MacroEditor::FocusInspector() {
    const macro::Action* a = SelectedAction();
    if (!a) return;
    if (std::holds_alternative<macro::KeyAction>(a->data)) BeginCapture(Capture::ActionKey);
    else if (std::holds_alternative<macro::TextAction>(a->data) || std::holds_alternative<macro::CommentAction>(a->data)) m_pendingFocus = "i_text";
    else if (std::holds_alternative<macro::WaitAction>(a->data)) m_pendingFocus = "i_wait";
    else if (std::holds_alternative<macro::GroupAction>(a->data)) m_pendingFocus = "i_repeat";
    else if (std::holds_alternative<macro::MouseWheelAction>(a->data)) m_pendingFocus = "i_notches";
    else m_pendingFocus = "i_x";
    RequestRender();
}

void MacroEditor::MoveSelectionCursor(int delta, bool extend) {
    if (m_rows.empty()) return;
    std::optional<size_t> cur;
    if (m_cursor) cur = RowOf(*m_cursor);
    const int last = static_cast<int>(m_rows.size()) - 1;
    const int next = cur ? std::clamp(static_cast<int>(*cur) + delta, 0, last) : (delta > 0 ? 0 : last);
    if (!extend) m_anchor.reset();
    if (extend && !m_anchor && cur) m_anchor = m_rows[*cur].path;
    SelectRow(static_cast<size_t>(next), extend, false);
}

void MacroEditor::EnsureRowVisible(size_t row) {
    const int r = static_cast<int>(row);
    if (r < m_listScroll) m_listScroll = r;
    else if (r >= m_listScroll + m_listRows) m_listScroll = r - m_listRows + 1;
}

void MacroEditor::CopySelection(bool cut) {
    if (cut && Busy()) return;
    auto copied = macro::CopyActions(m_draft.actions, m_selection);
    if (copied.empty()) return;
    const size_t n = copied.size();
    g_clipboard = std::move(copied);
    if (cut) {
        ApplyEdit([&](auto& a) { return macro::DeleteActions(a, m_selection); }, nullptr);
    } else {
        ShowToast(n == 1 ? std::wstring(L"Copied 1 action") : std::format(L"Copied {} actions", n));
    }
}

void MacroEditor::Paste() {
    if (g_clipboard.empty() || Busy()) return;
    auto items = g_clipboard;
    ApplyEdit([&](auto& a) { return macro::InsertActions(a, m_selection, std::move(items)); },
              L"Paste did not fit (max 20000 actions or 16 group levels)");
}

void MacroEditor::CancelPick() {
    if (!m_picking) return;
    m_picking = false;
    ++m_pickGen;
    if (m_host.cancelPick) m_host.cancelPick();
    RequestRender();
}

void MacroEditor::UpdateColorPreviewTimer() {
    if (!m_hwnd) return;
    if (std::holds_alternative<macro::ColorTrigger>(m_draft.trigger) && !Busy()) {
        SetTimer(m_hwnd, kTimerColorPreview, 200, nullptr);
        SampleLiveColorPreview();
    } else {
        KillTimer(m_hwnd, kTimerColorPreview);
        m_liveRgb.reset();
    }
}

void MacroEditor::SampleLiveColorPreview() {
    const auto* ct = std::get_if<macro::ColorTrigger>(&m_draft.trigger);
    if (!ct || Busy()) return;
    if (!m_colorPreviewSampler) {
        m_colorPreviewSampler = std::make_unique<macro::Win32ScreenSampler>();
    }
    macro::ColorSampleQuery q{};
    q.useCursor = ct->useCursor;
    q.x         = ct->x;
    q.y         = ct->y;
    if (ct->windowRelative && !ct->useCursor) {
        HWND target = m_colorPreviewHwnd;
        if (!target || !IsWindow(target) || !IsWindowVisible(target) || WindowIsCadence(target)) {
            HWND fg = GetForegroundWindow();
            target  = (fg && !WindowIsCadence(fg)) ? fg : nullptr;
        }
        if (target) {
            RECT cr{};
            POINT origin{0, 0};
            if (GetClientRect(target, &cr) && ClientToScreen(target, &origin)) {
                const int32_t cw = cr.right - cr.left;
                const int32_t ch = cr.bottom - cr.top;
                if (cw > 0 && ch > 0) {
                    const double xp = std::isfinite(ct->xPct) ? std::clamp(ct->xPct, 0.0, 1.0) : 0.5;
                    const double yp = std::isfinite(ct->yPct) ? std::clamp(ct->yPct, 0.0, 1.0) : 0.5;
                    q.x = origin.x + static_cast<int32_t>(std::lround(xp * static_cast<double>(cw)));
                    q.y = origin.y + static_cast<int32_t>(std::lround(yp * static_cast<double>(ch)));
                }
            }
        }
    }
    const auto rgb = m_colorPreviewSampler->SampleRgb(q);
    if (!rgb) return;
    const uint8_t diff    = macro::ColorDiffPercent(*rgb, ct->rgb);
    const bool    matched = macro::ColorWithinTolerance(*rgb, ct->rgb, ct->tolerance);
    if (!m_liveRgb || *m_liveRgb != *rgb || m_liveDiffPct != diff || m_liveMatched != matched) {
        m_liveRgb     = *rgb;
        m_liveDiffPct = diff;
        m_liveMatched = matched;
        RequestRender();
    }
}

void MacroEditor::PickColorTrigger() {
    if (Busy() || !m_host.pickColor) return;
    CommitEdit();
    CancelCapture();
    const uint64_t            gen   = ++m_pickGen;
    const std::weak_ptr<bool> alive = m_alive;
    m_picking = true;
    ShowToast(L"Click any pixel on screen to capture its color. Esc cancels");
    m_host.pickColor(
        [this, alive, gen](POINT pt, HWND targetHwnd, uint32_t rgb, double xPct, double yPct) {
            if (alive.expired() || !m_picking || m_pickGen != gen) return;
            m_picking = false;
            if (targetHwnd && !WindowIsCadence(targetHwnd)) {
                m_colorPreviewHwnd = targetHwnd;
            }
            macro::ColorTrigger ct{};
            if (const auto* existing = std::get_if<macro::ColorTrigger>(&m_draft.trigger)) {
                ct = *existing;
            } else {
                ct.tolerance      = 8;
                ct.whenMatches    = true;
                ct.once           = true;
                ct.windowRelative = true;
                ct.pollHz         = 30;
            }
            ct.useCursor = false;
            ct.x         = pt.x;
            ct.y         = pt.y;
            ct.xPct      = std::clamp(xPct, 0.0, 1.0);
            ct.yPct      = std::clamp(yPct, 0.0, 1.0);
            ct.rgb       = rgb & 0xFFFFFFu;
            SetTrigger(ct);
            UpdateColorPreviewTimer();
            ShowToast(std::format(L"Captured #{:06X} at {}, {}", ct.rgb, pt.x, pt.y));
        },
        [this, alive, gen]() {
            if (alive.expired() || m_pickGen != gen) return;
            m_picking = false;
            UpdateColorPreviewTimer();
            RequestRender();
        });
}

void MacroEditor::PickPosition() {
    if (Busy() || m_selection.size() != 1 || !m_host.pickPoint) return;
    const macro::ActionPath  path  = m_selection.front();
    const uint64_t           gen   = ++m_pickGen;
    const std::weak_ptr<bool> alive = m_alive;
    m_picking = true;
    ShowToast(L"Click the spot on the screen. Esc cancels");
    m_host.pickPoint(
        [this, alive, path, gen](POINT pt, double xPct, double yPct) {
            if (alive.expired() || !m_picking || m_pickGen != gen) return;
            m_picking = false;
            const double cx = std::clamp(xPct, 0.0, 1.0);
            const double cy = std::clamp(yPct, 0.0, 1.0);
            (void)ModifyMacro([&](macro::Macro& m) {
                macro::Action* a = macro::ActionAt(m.actions, path);
                if (!a) return false;
                if (auto* b = std::get_if<macro::MouseButtonAction>(&a->data)) {
                    if (b->move == macro::MoveMode::Absolute && b->x == pt.x && b->y == pt.y &&
                        b->xPct == cx && b->yPct == cy) {
                        return false;
                    }
                    b->move = macro::MoveMode::Absolute;
                    b->x    = pt.x;
                    b->y    = pt.y;
                    b->xPct = cx;
                    b->yPct = cy;
                    return true;
                }
                if (auto* mv = std::get_if<macro::MouseMoveAction>(&a->data)) {
                    if (mv->mode == macro::MoveMode::Absolute && mv->x == pt.x && mv->y == pt.y &&
                        mv->xPct == cx && mv->yPct == cy) {
                        return false;
                    }
                    mv->mode = macro::MoveMode::Absolute;
                    mv->x    = pt.x;
                    mv->y    = pt.y;
                    mv->xPct = cx;
                    mv->yPct = cy;
                    return true;
                }
                return false;
            });
            ShowToast(std::format(L"Position {}, {} ({:.0f}%, {:.0f}%)", pt.x, pt.y, cx * 100.0, cy * 100.0));
        },
        [this, alive, gen]() {
            if (alive.expired() || m_pickGen != gen) return;
            m_picking = false;
            RequestRender();
        });
}

// =============================================================================
// Recorder
// =============================================================================
bool MacroEditor::CadenceHasFocus() const {
    return WindowIsCadence(GetForegroundWindow());
}

bool MacroEditor::HandleRawInput(bool isMouse, uint16_t code, bool isDown) {
    // Esc stops a test run, or its countdown, from anywhere
    if (!isMouse && code == VK_ESCAPE && isDown && (m_countdown > 0 || m_testRunning.load())) {
        StopTest();
        ShowToast(L"Test run stopped");
        return true;
    }

    // While capturing a trigger or action key in the editor, block MainWindow hotkeys & macro triggers
    if (m_capture != Capture::None) {
        return true;
    }

    const bool ctrlHeld = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;

    if (!m_recording) {
        // Ctrl+F10 starts recording from anywhere while the editor is open
        if (!isMouse && code == VK_F10 && isDown && ctrlHeld && !Busy() && !m_dialogOpen) {
            StartRecording();
            return true;
        }
        return false;
    }

    if (!isMouse) {
        if (code == VK_F10 && ctrlHeld) {
            if (isDown) StopRecording(true);
            return true; // Ctrl+F10 stops recording and is never part of it
        }
        if (!CadenceHasFocus()) RecordEvent(macro::RecordedKind::Key, code, isDown);
        return true;
    }
    const bool wheel = code >= macro::kWheelUp;
    if (wheel && !isDown) return true;
    const DWORD pos = GetMessagePos();
    const POINT pt{GET_X_LPARAM(pos), GET_Y_LPARAM(pos)};
    // Ignore button-downs / wheels over Cadence (like clicking Stop), but still allow button-ups of drags started outside
    if ((isDown || wheel) && WindowIsCadence(WindowFromPoint(pt))) return true;
    RecordEvent(wheel ? macro::RecordedKind::Wheel : macro::RecordedKind::Button, code, isDown);
    return true;
}

void MacroEditor::RecordEvent(macro::RecordedKind kind, uint16_t code, bool down) {
    if (m_recorded.size() >= kMaxRecorded) {
        StopRecording(true);
        ShowToast(L"Recording stopped: that is as much as a macro can hold", true);
        return;
    }
    const DWORD pos = GetMessagePos();
    m_recorded.push_back(macro::RecordedEvent{kind, code, down, GET_X_LPARAM(pos), GET_Y_LPARAM(pos),
                                              static_cast<uint32_t>(GetMessageTime())});
    RequestRender();
}

void MacroEditor::StartRecording() {
    if (Busy() || !m_hwnd) return;
    CommitEdit();
    CancelCapture();
    m_recording = true;
    m_recorded.clear();
    m_havePos = false;
    if (g_recordOptions.mouseMoves) SetTimer(m_hwnd, kTimerSample, 10, nullptr);
    ShowToast(L"Recording. Switch to your game, Ctrl+F10 stops");
}

void MacroEditor::StopRecording(bool keep) {
    if (!m_recording) return;
    CancelEdit();
    m_recording = false;
    if (m_hwnd) KillTimer(m_hwnd, kTimerSample);
    auto events = std::move(m_recorded);
    m_recorded.clear();
    if (!keep) return;
    auto actions = macro::BuildRecording(events, g_recordOptions);
    if (actions.empty()) {
        ShowToast(L"Nothing was recorded", true);
        return;
    }
    const size_t n = actions.size();
    if (ApplyEdit([&](auto& a) { return macro::InsertActions(a, m_selection, std::move(actions)); },
                  L"The recording does not fit: a macro holds at most 20000 actions")) {
        ShowToast(n == 1 ? std::wstring(L"Recorded 1 action") : std::format(L"Recorded {} actions", n));
    }
}

// =============================================================================
// Test run
// =============================================================================
void MacroEditor::ToggleTest() {
    if (m_testRunning.load() || m_countdown > 0) {
        StopTest();
        ShowToast(L"Test run stopped");
        return;
    }
    if (Busy()) return;
    CommitEdit();
    CancelCapture();
    if (m_draft.actions.empty()) {
        ShowToast(L"Add some actions first", true);
        return;
    }
    // Time to switch to the game: started right away the run would click and type into this window
    m_countdown = kTestCountdownSeconds;
    SetTimer(m_hwnd, kTimerCountdown, 1000, nullptr);
    RequestRender();
}

void MacroEditor::StartTest() {
    if (m_testThread.joinable()) m_testThread.join();
    m_testFailedInputs.store(0, std::memory_order_relaxed);
    m_testRunning = true;
    const HWND hwnd = m_hwnd;
    m_testThread = std::jthread([this, macroCopy = m_draft, hwnd](std::stop_token stop) {
        macro::Win32InputSink sink;
        macro::Win32MacroClock clock;
        macro::MacroRunner runner(sink, clock, GetTickCount64() * 0x9E3779B97F4A7C15ull);
        const auto res = runner.Run(macroCopy, 1, stop);
        m_testFailedInputs.store(res.failedInputs, std::memory_order_release);
        PostMessageW(hwnd, kMsgTestDone, 0, 0);
    });
    RequestRender();
}

void MacroEditor::StopTest() {
    if (m_countdown > 0) {
        m_countdown = 0;
        if (m_hwnd) KillTimer(m_hwnd, kTimerCountdown);
    }
    if (m_testThread.joinable()) {
        m_testThread.request_stop();
        m_testThread.join(); // the runner releases everything it holds before it returns
    }
    m_testRunning = false;
    RequestRender();
}

void MacroEditor::StopActivity() {
    CancelPick();
    if (m_recording) StopRecording(true);
    StopTest();
}

} // namespace cadence::ui
