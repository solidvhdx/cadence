#pragma once

#include "core/ConfigManager.hpp"
#include "core/EngineController.hpp"
#include "core/HotkeyManager.hpp"
#include "core/Macro.hpp"
#include "core/MacroEngine.hpp"
#include "core/ProfileManager.hpp"
#include "core/Types.hpp"
#include "core/UpdateChecker.hpp"
#include "ui/AudioCue.hpp"
#include "ui/D2DRenderer.hpp"
#include "ui/MacroEditor.hpp"
#include "ui/MiniHudWindow.hpp"

#include <shellapi.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace cadence::ui {

enum class ViewTab : uint8_t {
    Controls = 0,
    Telemetry = 1,
    Settings = 2
};

enum class MacroTab : uint8_t {
    List     = 0,
    Settings = 1
};

class MainWindow {
public:
    MainWindow();
    ~MainWindow();

    MainWindow(const MainWindow&)            = delete;
    MainWindow& operator=(const MainWindow&) = delete;

    bool Create(HINSTANCE hInstance, bool previewUpdate = false);
    int  RunMessageLoop();

    [[nodiscard]] HWND Handle() const noexcept { return m_hwnd; }

private:
    enum class DragSlider : uint8_t {
        None = 0,
        MainRate,
        Jitter
    };

    enum class CaptureKind : uint8_t {
        None = 0,
        ModeHotkey,
        CpsAltKey,
        KpsTargetKey,
        KpsSeqAppend,
        PanicHotkey,
        MacroToggleHotkey,
        KeepAliveKey
    };

    enum class PickKind : uint8_t {
        None = 0,
        LockedCoords,
        LockedCoordsAdd,
        TargetWindow
    };

    struct HitItem {
        D2D1_RECT_F           rect{};
        std::string           id;
        std::function<void()> onClick;
        bool                  isSlider   = false;
        DragSlider            sliderKind = DragSlider::None;
        bool                  isPopover  = false;
        bool                  isModal    = false;
    };

    static constexpr UINT WM_APP_STATE_CHANGED    = WM_APP + 1;
    static constexpr UINT WM_APP_TRAY_ICON        = WM_APP + 2;
    static constexpr UINT WM_APP_UPDATE_AVAILABLE = WM_APP + 3;
    static constexpr UINT WM_APP_UPDATE_DONE      = WM_APP + 4;
    static constexpr UINT WM_APP_MACRO_STATE      = WM_APP + 5;
    static constexpr UINT WM_APP_EDITOR_CLOSED    = WM_APP + 6;
    static constexpr UINT_PTR kTimerAnim        = 1;
    static constexpr UINT_PTR kTimerTelemetry   = 2;
    static constexpr UINT_PTR kTimerKeepAlive   = 3;
    static constexpr UINT_PTR kTimerKeepAliveUp = 4;

    static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT WndProc(UINT msg, WPARAM wParam, LPARAM lParam);

    // Lifecycle & Window management
    void ApplyWindowChrome();
    void UpdateWindowSizeForLayout(bool force = false);
    float ComputeDesiredHeightDip() const noexcept;
    void SetAlwaysOnTop(bool onTop);
    void InitTrayIcon();
    void UpdateTrayIconState();
    void RemoveTrayIcon();
    void ShowFromTray();
    void HideToTray();
    void ShowTrayContextMenu();
    HICON CreateAppIcon(int sizePx, uint32_t coreArgb);
    static bool IsProcessElevated() noexcept;
    void RestartAsAdministrator();

    // State & Persistence
    void EnsureUniqueHotkeys();
    void ShowToast(std::wstring text, bool isDanger = true);
    void PanicStopAll(); // Emergency Kill: stops the clicker, stops every macro and switches the macros off
    void SyncEngineAndHotkeys();
    void SaveConfigNow();
    void ApplyConfigChange(bool resizeWindow = false); // Sync engine + hotkeys, save and redraw after a settings edit
    void RequestRender();
    void StartAnimTimer();
    void UpdateTelemetryTimer();
    void UpdateKeepAliveTimer();
    void HandleKeepAliveTick();
    void UpdateMiniHud();
    void StepAnimations();
    bool TryQuickSwitchProfile(uint16_t vk);

    // Rendering (Precision Craft)
    void Render(HDC paintDc = nullptr);
    void RenderTitlebar(float w);
    void RenderModeAndTabs(float w, float& y);
    void RenderControlsTab(float w, float& y);
    void RenderCpsControls(float w, float& y);
    void RenderKpsControls(float w, float& y);
    void RenderTelemetryTab(float w, float& y);
    void RenderSettingsTab(float w, float& y);
    void RenderFooter(float w, float h);
    void RenderProfilePopover();
    void RenderUpdateModal(float w, float h);
    void RenderToast(float w, float h);
    void RenderFace(float w, float h);

    // Macro side (MainWindowMacros.cpp): the window flips between the autoclicker and the macros
    void  FlipSide();
    void  CaptureFlipFaces();   // draws both sides once into snapshots, the flip then only scales pictures
    void  AdvanceFlip();        // time based, so the flip takes the same time at any frame rate
    void  RenderFlipFrame(float w, float h);
    void  RenderMacroHeader(float w, float& y);
    void  RenderMacroList(float w, float& y);
    void  RenderMacroSettings(float w, float& y);
    void  RenderMacroFooter(float w, float h);
    void  LoadMacros();
    void  SaveMacros();
    void  ApplyMacroChange();
    void  SetMacrosEnabled(bool enabled);
    void  UpdatePanicFallback();
    bool  OnMacroRawInput(bool isMouse, uint16_t code, bool isDown);
    void  OnMacroStateChanged();
    void  ImportMacroDialog();
    void  ImportMacroFiles(const std::vector<std::filesystem::path>& files);
    void  ExportMacrosDialog(std::optional<size_t> index);
    void  ShowMacroMenu(size_t index);
    void  OpenMacroEditor(std::optional<size_t> index);   // nullopt: a new macro
    std::optional<std::string> StoreEditedMacro(const macro::Macro& edited);
    [[nodiscard]] const wchar_t* ReservedBy(const HotkeyBinding& binding) const noexcept;
    void  RunMacroOnceWhenAway(const std::string& id);
    void  HandleRButtonUp(float dipX, float dipY);
    [[nodiscard]] std::vector<size_t> VisibleMacroIndices() const;
    [[nodiscard]] static std::filesystem::path MacroFilePath();

    // Reusable widgets (MainWindowWidgets.cpp)
    void DrawStepperRow(float w, float& y, const wchar_t* label, const std::wstring& value, std::string_view idPrefix,
                        std::function<void()> onDec, std::function<void()> onInc);
    float DrawModifierChip(float rightX, float y, const wchar_t* label, bool on, const char* id, bool* field);
    void DrawSettingToggle(float w, float& y, const wchar_t* title, const wchar_t* subtitle, bool* field, const char* id,
                           bool resizeOnToggle = false);

    // Auto-Update
    void StartUpdateCheckAsync();
    void StartUpdateDownloadAsync();
    void CancelUpdateDownload();
    void StopUpdateWorkers(); // Cancels and reaps the update threads (bounded wait, never blocks shutdown for long)

    // Hit-testing & Input
    void RegisterHit(D2D1_RECT_F rc, std::string id, std::function<void()> onClick, bool isPopover = false, bool isModal = false);
    void RegisterSlider(D2D1_RECT_F rc, std::string id, DragSlider kind);
    bool IsHovered(std::string_view id) const noexcept { return m_hoverId == id; }
    void UpdateSliderFromX(DragSlider kind, float dipX);
    void HandleMouseMove(float dipX, float dipY);
    void HandleLButtonDown(float dipX, float dipY);
    void HandleLButtonUp();
    void HandleMouseWheel(int delta);
    void HandleCharInput(wchar_t ch);
    void HandleKeyDown(WPARAM vk);
    void CommitRateEdit();
    void CommitProfileName();
    void BeginKeyCapture(CaptureKind kind);
    void BeginGlobalPick(PickKind kind);
    void ExportActiveProfileDialog();
    void ImportProfileDialog();

    // Coordinate conversion
    [[nodiscard]] float PxToDip(int px) const noexcept { return static_cast<float>(px) * 96.0f / m_dpi; }
    [[nodiscard]] int   DipToPx(float dip) const noexcept { return static_cast<int>(dip * m_dpi / 96.0f + 0.5f); }
    [[nodiscard]] D2D1_COLOR_F ActiveAccent(bool hover = false) const noexcept;

    HINSTANCE m_hInstance       = nullptr;
    HWND      m_hwnd            = nullptr;
    HICON     m_iconBig         = nullptr;
    HICON     m_iconSmallIdle   = nullptr;
    HICON     m_iconSmallActive = nullptr;
    HICON     m_iconSmallArmed  = nullptr;
    float     m_dpi             = 96.0f;
    float     m_widthDip        = ThemeTokens::kWindowWidth;
    float     m_heightDip       = 488.0f;
    float     m_profileBtnLeft  = 110.0f;
    float     m_profileBtnRight = 200.0f;
    bool      m_trayAdded          = false;
    bool      m_inTray             = false;
    bool      m_trackingMouse      = false;
    bool      m_isElevated         = false;
    UINT      m_msgTaskbarCreated  = 0;

    // Core subsystems (completely decoupled from UI)
    AppConfig                       m_config{};
    std::unique_ptr<ProfileManager> m_profiles;
    EngineController                m_engine;
    HotkeyManager                   m_hotkeys;
    D2DRenderer                     m_renderer;
    MiniHudWindow                   m_miniHud;
    AudioCue                        m_audioCue;
    KeyboardInputEngine             m_keepAliveKeyboard;
    bool                            m_keepAliveKeyDown = false;
    uint64_t                        m_lastKeepAliveMs  = 0;
    bool                            m_wasAnyActive     = false;
    TelemetrySnapshot               m_telemetry{};

    // UI transient state
    ViewTab      m_tab            = ViewTab::Controls;
    bool         m_advancedOpen   = false;
    bool         m_profileOpen    = false;
    int          m_profileScroll  = 0;
    int          m_settingsScroll = 0;
    float        m_settingsMaxScroll = 0.0f;
    PickKind     m_pickKind     = PickKind::None;
    CaptureKind  m_captureKind  = CaptureKind::None;
    DragSlider   m_dragSlider   = DragSlider::None;
    bool         m_editingRate  = false;
    std::wstring m_rateEditBuf;
    bool         m_namingProfile = false;
    bool         m_systemDialogOpen = false; // File/message dialogs: mode hotkeys must not start the engine into them
    std::wstring m_profileNameBuf;

    D2D1_RECT_F m_mainSliderRc{};
    D2D1_RECT_F m_jitterSliderRc{};

    std::string          m_hoverId;
    std::vector<HitItem> m_hits;

    // Auto-update state. The worker threads only touch UpdateShared (kept alive by shared_ptr), so a worker that
    // is still stuck in a network call at shutdown can be detached safely after a short bounded wait.
    enum class UpdateStage : uint8_t {
        Idle = 0,
        Connecting,
        Downloading,
        Installing
    };

    enum class UpdateOutcome : uint8_t {
        None = 0,
        Applied,
        Failed,
        Cancelled
    };

    struct UpdateShared {
        std::mutex                 mtx;
        HWND                       hwnd = nullptr;
        std::optional<ReleaseInfo> found;

        std::atomic<uint64_t>      attemptId{0};
        std::atomic<uint8_t>       stage{0};
        std::atomic<uint64_t>      bytesDownloaded{0};
        std::atomic<uint64_t>      bytesTotal{0};

        UpdateOutcome              outcome          = UpdateOutcome::None;
        std::optional<UpdateError> error;
        uint64_t                   outcomeAttemptId = 0;

        // Running worker counts (guarded by mtx); cv is notified whenever a worker finishes
        std::condition_variable    cv;
        int                        activeChecks    = 0;
        int                        activeDownloads = 0;
    };
    std::shared_ptr<UpdateShared>      m_updateShared;
    std::jthread                       m_updateCheckThread;
    std::jthread                       m_updateDownloadThread;
    std::shared_ptr<std::atomic<bool>> m_updateCancelToken;
    std::optional<ReleaseInfo>         m_availableUpdate;
    bool                          m_updateModalOpen   = false;
    bool                          m_updateDownloading = false;
    bool                          m_updatePreviewOnly = false;
    uint64_t                      m_updateAttemptId   = 0;
    float                         m_updateProgVisual  = 0.0f;
    float                         m_updateAnimPhase   = 0.0f;
    std::string                   m_updateNotesTag;    // Release whose notes are cached in m_updateNotesText
    std::wstring                  m_updateNotesText;   // Plain-text excerpt of the release notes for the modal

    // Persistence feedback
    std::wstring m_startupNotice;           // Shown once after the window appears (e.g. damaged config was backed up)
    bool         m_saveErrorShown = false;  // Avoids repeating the "could not save" toast on every edit

    // Smooth animation states (0 FPS when settled!)
    float        m_modeAnimT   = 0.0f; // 0 = CPS, 1 = KPS
    float        m_jitterAnimT = 1.0f;
    float        m_toastMs     = 0.0f;
    bool         m_toastDanger = true;
    std::wstring m_toastText;
    bool         m_animActive  = false;

    // Macros
    macro::MacroProject                 m_macroProject;
    std::unique_ptr<macro::MacroEngine> m_macroEngine;
    std::unique_ptr<MacroEditor>        m_editor;
    WPARAM                              m_editorGeneration = 0; // a late "closed" message never closes a newer editor
    bool         m_macrosEnabled       = false;
    bool         m_macroSide           = false;  // which side is showing (switches halfway through a flip)
    bool         m_flipping            = false;
    bool         m_flipSwapped         = false;
    bool         m_flipToMacros        = false;
    float        m_flipT               = 0.0f;   // 0..1 through the flip
    std::chrono::steady_clock::time_point m_flipStart{};
    bool         m_flipSnapshots       = false;  // both sides captured: frames only scale the pictures
    float        m_swapIconAngle       = 0.0f;   // the arrows turn half a circle per flip
    float        m_swapIconStartAngle  = 0.0f;
    MacroTab     m_macroTab            = MacroTab::List;
    std::wstring m_macroSearch;
    bool         m_searchFocused       = false;
    int          m_macroScroll         = 0;
    std::string  m_pendingRunId;                 // "Run once" waits until Cadence loses focus
    uint64_t     m_pendingRunSinceMs   = 0;
    bool         m_macroSaveErrorShown = false;
    bool         m_inputBlockedShown   = false;
};

} // namespace cadence::ui
