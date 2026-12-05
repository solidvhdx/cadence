#pragma once

// Sizes, timers and messages shared by MacroEditor.cpp and MacroEditorRender.cpp

#include <windows.h>

namespace cadence::ui::editor {

inline constexpr float kTitleH     = 40.0f;
inline constexpr float kFooterH    = 56.0f;
inline constexpr float kPanelW     = 268.0f;  // macro settings on the left
inline constexpr float kToolbarH   = 44.0f;
inline constexpr float kInspectorH = 172.0f;  // the selected action, below the list
inline constexpr float kRowH       = 30.0f;
inline constexpr float kPad        = 16.0f;
inline constexpr float kIndent     = 18.0f;   // per group level
inline constexpr float kMinW       = 800.0f;
inline constexpr float kMinH       = 560.0f;
inline constexpr float kDefaultW   = 920.0f;
inline constexpr float kDefaultH   = 620.0f;

inline constexpr UINT_PTR kTimerCountdown    = 1;
inline constexpr UINT_PTR kTimerSample       = 2;  // cursor position while recording movement
inline constexpr UINT_PTR kTimerToast        = 3;
inline constexpr UINT_PTR kTimerColorPreview = 4;  // live pixel scanner while editing a ColorTrigger

inline constexpr UINT kMsgTestDone = WM_APP + 1;

inline constexpr int kTestCountdownSeconds = 3;

enum Icon : int { kIconUp, kIconDown, kIconGroup, kIconUngroup, kIconDuplicate, kIconDelete, kIconUndo, kIconRedo };

} // namespace cadence::ui::editor
