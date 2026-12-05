<p align="center">
  <img src="resources/cadence_logo.png" alt="Cadence" width="84" />
</p>

<h1 align="center">Cadence</h1>

<p align="center">
  Fast, native Windows 11 autoclicker (CPS), key presser (KPS) and macro tool written in C++23 and Direct2D.<br />
  Made by Solid.
</p>

---

## Download & Usage

1. Go to the **Releases** page on the right side of this repo (or grab the latest build from the **Actions** tab under `Cadence-win64`).
2. Download `Cadence.exe`. No installer or extra DLLs needed.
3. Run `Cadence.exe`.
   - If Windows SmartScreen pops up (unsigned binary), click **More info** -> **Run anyway**.
   - If you want to use it in an elevated game or app, click **Run as Admin** inside the Settings tab.
4. Pick **Mouse CPS** or **Keyboard KPS**, set your speed, and press your hotkey (`F6` for mouse, `F7` for keyboard).
5. Press `F12` at any time for an instant emergency stop that releases all held keys/buttons.

Config and presets are saved automatically to `%APPDATA%\Cadence\config.json`, macros to `%APPDATA%\Cadence\macros.cadmacro`.

### Macros

Click the circling arrows in the title bar (or press `Ctrl+Tab`) to turn the window over to the macro side.

1. Press **New macro**, give it a trigger (any key or mouse button, with `Ctrl`/`Shift`/`Alt`/`Win` if you like) and add actions, or press **Record** (`Ctrl+F10`) and play.
2. **Test run** plays it once after 3 seconds, `Esc` stops it. **Save** puts it in the list.
3. Press `Home` (or **Enable Macros**) to arm all macros, then use their triggers in your game.

TGM Macro projects (`.tmacroproj`, `.tgm`) and AMC scripts (`.amc`) can be dropped onto the window to import them. Imported macros start switched off.

## What it does

- **Mouse CPS (0.5 to 500 CPS)**: Left/Right/Middle button, Single/Double/Triple/Custom Burst/Continuous Hold patterns, Dual-Input alternating (`LMB <-> Key`, e.g. `F`), press hold duration, optional Gaussian jitter and Natural drift (smooth tempo wave + brief micro-pauses), Follow Cursor or Locked coordinates (absolute Screen pixels or Window-% client-relative) with Multi-Point rotation (up to 8 spots), click radius, 1-frame UI hover settle, stop-on-mouse-move, and count/duration limits.
- **Keyboard KPS (0.5 to 500 KPS)**: Single keys, modifier chords (`Ctrl`/`Shift`/`Alt`), multi-key sequences (up to 12 keys), Hold Cycle (hold N ms, pause M ms, repeat), Continuous Hold, and optional Natural drift. Supports both ScanCode and VirtualKey dispatch.
- **Parallel CPS + KPS**: Optional independent mouse and keyboard channels so both engines can run at the same time with separate hotkeys and a combined `Stop All` control.
- **Roblox Mode & Frame-Safe Guard**: Optional target FPS indicator (`Off / 60 / 120 / 144 / 240 FPS`) with live frame-safe rate hints, optional Frame-Safe Guard enforcing `Hold >= 1 frame + 2 ms` and `Gap >= 1 frame + 2 ms` for polled input, and one-click Auto-Roblox target lock (desktop `RobloxPlayerBeta.exe` and Microsoft Store Roblox).
- **Mini-HUD, Audio Cue & Keep-Alive**: Optional click-through, non-activating topmost status pill (`TL / TR / BL / BR`) with live measured CPS/KPS rates, non-blocking start/stop/kill audio ticks, and optional idle Keep-Alive key tap while the target window is focused.
- **Timing**: Uses Windows 11 high-resolution waitable timers (`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`) combined with a self-calibrated QPC spin guard, Win11 power throttling override, and MMCSS (`Pro Audio`) while active. Sits at 0% CPU when idle.
- **Global Hotkeys**: Uses Raw Input (`RIDEV_INPUTSINK`) instead of global hooks, so mouse side buttons (`X1`, `X2`, `Middle`) and keyboard keys work without input lag. Synthetic `SendInput` events are filtered out.
- **Safety**: Automatically stops or arms when the Cadence window is focused/hovered, optional Target-Window Lock so it only fires inside a specific process, plus a global kill hotkey (`F12`).
- **Telemetry & Profiles**: Live measured CPS/KPS, P99 error, sparkline graph, system tray mode, built-in Roblox presets, global `Ctrl+1..9` profile quick-switching, and JSON profile import/export.
- **Macros**: Key presses with modifiers, mouse clicks and moves (Screen pixels, Window-% relative, or offset; jump or glide), scrolling, typed text, fixed or random waits, notes and repeat groups that can be nested. Supports keyboard, mouse, and live screen Color Triggers (window-relative or screen pixels, Match/Differ, tolerance, once-per-change, `30 / 60 / 120 Hz` polling, and a live pixel scanner in the editor) alongside Toggle, Hold, On press and On release modes, speed, input-per-second limit and run limit per macro. The editor has undo/redo, copy/paste, a recorder (pauses, click positions, mouse movement) and a test run. Triggers sleep while a Cadence window has focus.
- **Auto-Updater**: Checks GitHub Releases on startup via native WinHTTP and lets you update and restart in-app, postpone, or ignore updates (can also be toggled in Settings).

## Default Hotkeys

| Action | Key | Mode |
| --- | --- | --- |
| Mouse CPS | `F6` | Toggle |
| Keyboard KPS | `F7` | Hold |
| Emergency Kill | `F12` | Instant stop (clicker and macros) |
| Macros on / off | `Home` | Toggle |
| Quick-switch Profile | `Ctrl+1` to `Ctrl+9` | Slot switch |
| Record in the macro editor | `Ctrl+F10` | Start / stop |

You can rebind all of these in the UI to any key or mouse button (`Middle`, `X1`, `X2`).

## Build from Source

Needs Windows 10/11 (x64), Visual Studio (MSVC C++23), and CMake 3.28+. Zero third-party libraries.

```powershell
cmake -B build -A x64
cmake --build build --config Release --parallel
```

The binary ends up at `build\Release\Cadence.exe`.

To run the unit tests and timing benchmark:

```powershell
ctest --test-dir build -C Release --output-on-failure
.\build\Release\bench_timing.exe
```

Single tests run by name (`.\build\Release\test_core.exe --list` shows all of them).

Extra checks (all built into MSVC, also run by CI):

```powershell
# AddressSanitizer
cmake -B build-asan -A x64 -DCADENCE_ENABLE_ASAN=ON
cmake --build build-asan --config RelWithDebInfo --target test_core
ctest --test-dir build-asan -C RelWithDebInfo --output-on-failure

# libFuzzer for the JSON / config / release parsers and the macro file readers (.cadmacro, TGM, AMC)
cmake -B build-fuzz -A x64 -DCADENCE_BUILD_FUZZERS=ON
cmake --build build-fuzz --config RelWithDebInfo --target fuzz_json fuzz_config fuzz_macro
.\build-fuzz\RelWithDebInfo\fuzz_config.exe -max_total_time=60

# Static analysis (/analyze)
cmake -B build-analyze -A x64 -DCADENCE_ENABLE_ANALYZE=ON
cmake --build build-analyze --config Debug
```

## License

Free to use, modify, and share for non-commercial purposes. Selling or commercial use is not permitted. See [LICENSE](LICENSE) for details.
