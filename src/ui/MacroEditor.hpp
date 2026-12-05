#pragma once

// The macro editor: a window of its own for one macro, with its name, trigger and playback options,
// the action list (add, edit, move, group, undo), a recorder and a test run.

#include "core/Macro.hpp"
#include "core/MacroEdit.hpp"
#include "core/Types.hpp"
#include "ui/D2DRenderer.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace cadence::macro {
class Win32ScreenSampler;
}

namespace cadence::ui {

struct MacroEditorHost {
    // Stores the macro and returns the id it got (new macros have none yet); nullopt when it could not be stored
    std::function<std::optional<std::string>(const macro::Macro&)> onSave;
    // The window is gone; called from its last message, so the owner must not delete the editor right there
    std::function<void()> onClosed;
    // Name of what already uses this key in Cadence (the macro would never see it), nullptr when free
    std::function<const wchar_t*(const HotkeyBinding&)> reservedBy;
    // The next left click anywhere on screen, for picking a position (screen px + window-relative %); 2nd fn is Esc
    std::function<void(std::function<void(POINT, double, double)>, std::function<void()>)> pickPoint;
    // The next left click anywhere on screen, capturing position, target HWND, RGB color (0xRRGGBB) and window-relative %
    std::function<void(std::function<void(POINT, HWND, uint32_t, double, double)>, std::function<void()>)> pickColor;
    std::function<void()>                                                                                  cancelPick;
};

class MacroEditor {
public:
    explicit MacroEditor(MacroEditorHost host);
    ~MacroEditor();
    MacroEditor(const MacroEditor&)            = delete;
    MacroEditor& operator=(const MacroEditor&) = delete;

    bool Open(HINSTANCE instance, HICON bigIcon, HICON smallIcon, const macro::Macro& macro, bool isNew, bool topmost);
    // Shows another macro in the open window (only when nothing is unsaved or running)
    void Load(const macro::Macro& macro, bool isNew);

    [[nodiscard]] HWND               Hwnd() const noexcept { return m_hwnd; }
    [[nodiscard]] const std::string& MacroId() const noexcept { return m_draft.id; }
    [[nodiscard]] bool               IsDirty() const noexcept { return m_dirty; }
    [[nodiscard]] bool               Busy() const noexcept { return m_recording || m_picking || m_countdown > 0 || m_testRunning.load(); }

    void BringToFront();
    void SetTopmost(bool topmost);

    // Every physical key and mouse button while the editor is open (from Cadence's raw input).
    // Returns true when the recorder or the test run used it, so it goes nowhere else.
    bool HandleRawInput(bool isMouse, uint16_t code, bool isDown);

    // Emergency stop: ends the test run and the recording
    void StopActivity();

    // Closes the window, asking first when there are unsaved changes. False when the user chose to stay.
    bool RequestClose();

private:
    // --- window
    static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT WndProc(UINT msg, WPARAM wParam, LPARAM lParam);
    void    RequestRender();
    [[nodiscard]] float PxToDip(int px) const noexcept { return static_cast<float>(px) * 96.0f / m_dpi; }
    [[nodiscard]] int   DipToPx(float dip) const noexcept { return static_cast<int>(dip * m_dpi / 96.0f + 0.5f); }

    // --- rendering (MacroEditorRender.cpp)
    void Render(HDC paintDc);
    void RenderTitlebar(float w);
    void RenderMacroPanel(float x0, float x1, float y0, float y1);
    void RenderToolbar(float x0, float x1, float y0);
    void RenderActionList(float x0, float x1, float y0, float y1);
    void RenderInspector(float x0, float x1, float y0, float y1);
    void RenderFooter(float w, float h);
    void RenderToast(float w, float h);

    // Widgets
    void Button(D2D1_RECT_F rc, std::wstring_view label, const char* id, std::function<void()> onClick, bool enabled = true,
                bool primary = false, bool danger = false);
    void IconButton(D2D1_RECT_F rc, const char* id, int icon, std::wstring_view tip, std::function<void()> onClick, bool enabled);
    void Segmented(D2D1_RECT_F rc, std::initializer_list<const wchar_t*> labels, int selected, std::string_view idPrefix,
                   std::function<void(int)> onPick, bool enabled = true);
    void Chip(D2D1_RECT_F rc, std::wstring_view label, bool on, const char* id, std::function<void()> onClick);
    // A text or number field. While edited the typed text is shown; otherwise `shown`.
    enum class FieldKind : uint8_t { Text, Unsigned, Signed, Decimal };
    void Field(D2D1_RECT_F rc, const char* id, const std::wstring& shown, const std::wstring& editText, FieldKind kind,
               size_t maxChars, std::function<void(const std::wstring&)> commit, std::function<void(int)> onWheel = nullptr,
               bool newlines = false, const wchar_t* placeholder = nullptr);
    void DrawIcon(int icon, float cx, float cy, D2D1_COLOR_F color);
    void Caption(float x, float y, float w, std::wstring_view text, D2D1_COLOR_F color);

    struct Hit {
        D2D1_RECT_F             rect{};
        std::string             id;
        std::function<void()>   onClick;
        std::function<void(int)> onWheel;
        bool                    text = false;
    };
    void RegisterHit(D2D1_RECT_F rc, std::string id, std::function<void()> onClick, std::function<void(int)> onWheel = nullptr,
                     bool text = false);
    [[nodiscard]] bool IsHovered(std::string_view id) const noexcept { return m_hoverId == id; }

    // --- input (MacroEditor.cpp)
    void OnMouseMove(float x, float y);
    void OnLButtonDown(float x, float y, bool dbl);
    void OnRButtonUp(float x, float y);
    void OnWheel(float x, float y, int notches);
    bool OnKeyDown(WPARAM vk, bool sys);
    bool OnKeyUp(WPARAM vk);
    void OnChar(wchar_t ch);
    bool OnCaptureMouse(macro::MouseInput input);

    // --- text editing
    struct TextEdit {
        std::string  id;
        std::wstring text;
        size_t       caret     = 0;
        bool         selectAll = true;
        FieldKind    kind      = FieldKind::Text;
        size_t       maxChars  = 64;
        bool         newlines  = false;
        std::function<void(const std::wstring&)> commit;
    };
    void BeginEdit(const char* id, const std::wstring& text, FieldKind kind, size_t maxChars, bool newlines,
                   std::function<void(const std::wstring&)> commit);
    void CommitEdit();
    void CancelEdit();
    bool EditKey(WPARAM vk);
    void EditInsert(std::wstring_view s);

    // --- capturing a key or button for the trigger or a key action
    enum class Capture : uint8_t { None, Trigger, ActionKey };
    void BeginCapture(Capture what);
    void FinishCapture(uint16_t vk, bool isMouse, macro::MouseInput mouse, uint8_t mods);
    void CancelCapture();

    // --- the macro and its actions
    void SetTrigger(macro::Trigger trigger);
    void ShowTriggerMenu();
    void ShowAddMenu();
    void ShowRecordMenu();
    void ShowRowMenu();
    bool AddAction(macro::Action action);
    bool ModifyMacro(const std::function<bool(macro::Macro&)>& fn);       // undoable
    bool ModifySelected(const std::function<bool(macro::Action&)>& fn); // single selection, undoable
    bool ApplyEdit(const std::function<std::optional<std::vector<macro::ActionPath>>(std::vector<macro::Action>&)>& edit,
                   const wchar_t* refused);
    struct Snapshot {
        macro::Macro                   draft;
        std::vector<macro::ActionPath> selection;
    };
    void PushUndo(Snapshot snap);
    void Undo();
    void Redo();
    void OnChanged();
    void RebuildRows();
    void SelectRow(size_t row, bool extend, bool toggle);
    void FocusInspector();   // double click on a row: straight to its main setting
    void MoveSelectionCursor(int delta, bool extend);
    void EnsureRowVisible(size_t row);
    [[nodiscard]] std::optional<size_t> RowOf(const macro::ActionPath& path) const;
    [[nodiscard]] macro::Action*        SelectedAction();
    void CopySelection(bool cut);
    void Paste();
    void PickPosition();
    void PickColorTrigger();
    void CancelPick();
    void UpdateColorPreviewTimer();
    void SampleLiveColorPreview();

    // --- recorder and test run
    void StartRecording();
    void StopRecording(bool keep);
    void RecordEvent(macro::RecordedKind kind, uint16_t code, bool down);
    void ToggleTest();
    void StartTest();
    void StopTest();
    [[nodiscard]] bool CadenceHasFocus() const;

    bool Save(bool close);
    void ShowToast(std::wstring text, bool warn = false);

    MacroEditorHost m_host;
    HWND            m_hwnd     = nullptr;
    HINSTANCE       m_instance = nullptr;
    D2DRenderer     m_renderer;
    float           m_dpi      = 96.0f;
    float           m_wDip     = 860.0f;
    float           m_hDip     = 580.0f;

    macro::Macro m_draft;
    bool         m_isNew = false;
    bool         m_dirty = false;

    std::vector<Hit> m_hits;
    std::string      m_hoverId;
    bool             m_trackingMouse = false;

    std::vector<macro::ActionRow>   m_rows;
    std::vector<macro::ActionPath>  m_selection;
    std::optional<macro::ActionPath> m_anchor;   // where a Shift range starts
    std::optional<macro::ActionPath> m_cursor;   // the row the arrow keys move from
    bool  m_dblClick   = false;
    int   m_wheelAccum = 0;
    int   m_listScroll = 0;
    float m_listTop    = 0.0f;
    float m_listBottom = 0.0f;
    int   m_listRows   = 1;     // rows that fit, from the last frame

    std::vector<Snapshot> m_undo;
    std::vector<Snapshot> m_redo;
    size_t                m_savedUndoIndex = 0;
    bool                  m_savedReachable = true;

    std::optional<TextEdit> m_edit;
    float                   m_editScroll = 0.0f;
    std::string             m_pendingFocus;   // the field to start editing as soon as it is drawn

    Capture m_capture           = Capture::None;
    bool    m_captureKeyDown    = false; // a non-modifier key went down during the capture
    bool    m_captureModPressed = false; // a modifier key went down during the capture
    bool    m_swallowSysChar    = false; // suppresses WM_SYSCHAR / SC_KEYMENU right after Alt+<key> capture

    bool                               m_recording = false;
    std::vector<macro::RecordedEvent>  m_recorded;
    bool                               m_havePos     = false;
    POINT                              m_lastPos{};

    int                   m_countdown = 0;
    std::atomic<bool>     m_testRunning{false};
    std::atomic<uint64_t> m_testFailedInputs{0};
    std::jthread          m_testThread;

    std::wstring m_toast;
    bool         m_toastWarn    = false;
    uint64_t     m_toastUntil   = 0;
    bool         m_dialogOpen   = false;
    bool         m_picking      = false;
    uint64_t     m_pickGen      = 0;
    std::unique_ptr<macro::Win32ScreenSampler> m_colorPreviewSampler;
    HWND                    m_colorPreviewHwnd = nullptr;
    std::optional<uint32_t> m_liveRgb;
    uint8_t                 m_liveDiffPct      = 0;
    bool                    m_liveMatched      = false;
    std::wstring m_tip;       // tooltip of the hovered toolbar button, drawn last
    D2D1_RECT_F  m_tipAnchor{};
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true); // callbacks from Cadence check it still exists
};

} // namespace cadence::ui
