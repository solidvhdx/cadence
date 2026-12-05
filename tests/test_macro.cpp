// Macro core tests: data model, .cadmacro format, TGM / AMC import and the runner.
// Only portable code is used here, so these tests also run outside Windows.

#include "TestHarness.hpp"

#include "core/Macro.hpp"
#include "core/MacroFormat.hpp"
#include "core/MacroEngine.hpp"
#include "core/MacroImport.hpp"
#include "core/MacroRunner.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

using namespace cadence::macro;

namespace {

// ---------------------------------------------------------------------------
// Test doubles: a sink that records every input and a clock that only moves when told to
// ---------------------------------------------------------------------------
class FakeClock final : public MacroClock {
public:
    int64_t now = 1'000'000;
    std::optional<int64_t> stopAt;          // the first sleep reaching this time requests stop
    std::stop_source* stopSource = nullptr;
    uint64_t sleeps = 0;

    int64_t NowMicros() override { return now; }

    bool SleepUntil(int64_t deadline, std::stop_token stop) override {
        if (stop.stop_requested()) return false;
        ++sleeps;
        if (stopAt && deadline >= *stopAt && stopSource) {
            now = std::max(now, *stopAt);
            stopSource->request_stop();
            return false;
        }
        now = std::max(now, deadline);
        return true;
    }
};

class FakeSink final : public InputSink {
public:
    explicit FakeSink(FakeClock& clock) : m_clock(clock) {}

    std::vector<std::string> log;
    std::vector<int64_t>     times;        // clock time of each logged input
    int64_t                  inputCost = 0; // micros every input takes
    std::optional<ScreenPoint> cursor = ScreenPoint{0, 0};
    std::optional<WindowRect>  fgRect;
    std::set<uint16_t>         heldKeys;
    std::set<int>            heldButtons;

    bool MoveAbsolute(int32_t x, int32_t y) override {
        if (cursor) cursor = ScreenPoint{x, y};
        return Record(std::format("abs {},{}", x, y));
    }
    bool MoveRelative(int32_t dx, int32_t dy) override { return Record(std::format("rel {},{}", dx, dy)); }
    bool Button(MouseButtonId b, bool down) override {
        if (down) heldButtons.insert(static_cast<int>(b)); else heldButtons.erase(static_cast<int>(b));
        return Record(std::format("btn {} {}", static_cast<int>(b), down ? "down" : "up"));
    }
    bool Wheel(int32_t delta, bool horizontal) override { return Record(std::format("wheel {} {}", delta, horizontal ? "h" : "v")); }
    bool Key(uint16_t vk, bool down, bool scanCode) override {
        if (down) heldKeys.insert(vk); else heldKeys.erase(vk);
        return Record(std::format("key {} {}{}", vk, down ? "down" : "up", scanCode ? "" : " vk"));
    }
    bool Char(char32_t ch) override { return Record(std::format("char {}", static_cast<uint32_t>(ch))); }
    std::optional<ScreenPoint> CursorPos() override { return cursor; }
    std::optional<WindowRect>  ForegroundClientRect() override { return fgRect; }
    void ReleaseAll() override {
        for (const uint16_t vk : heldKeys) log.push_back(std::format("release key {}", vk));
        for (const int b : heldButtons) log.push_back(std::format("release btn {}", b));
        heldKeys.clear();
        heldButtons.clear();
        log.push_back("release-all");
    }

private:
    bool Record(std::string entry) {
        log.push_back(std::move(entry));
        times.push_back(m_clock.now);
        m_clock.now += inputCost;
        return true;
    }
    FakeClock& m_clock;
};

Action Wait(uint32_t lo, uint32_t hi) { return Action{WaitAction{lo, hi}}; }
Action Wait(uint32_t ms) { return Wait(ms, ms); }

Macro MacroWith(std::vector<Action> actions) {
    Macro m;
    m.name    = "test";
    m.actions = std::move(actions);
    return m;
}

bool Contains(const std::vector<std::string>& log, const std::string& entry) {
    return std::find(log.begin(), log.end(), entry) != log.end();
}

bool HasNote(const ImportResult& r, ImportNoteKind kind, std::string_view fragment) {
    return std::any_of(r.notes.begin(), r.notes.end(), [&](const ImportNote& n) {
        return n.kind == kind && n.text.find(fragment) != std::string::npos;
    });
}

// "rel -3,4" -> {-3, 4}
std::optional<std::pair<int, int>> ParseRel(std::string_view entry) {
    if (!entry.starts_with("rel ")) return std::nullopt;
    entry.remove_prefix(4);
    const size_t comma = entry.find(',');
    if (comma == std::string_view::npos) return std::nullopt;
    int x = 0;
    int y = 0;
    const auto rx = std::from_chars(entry.data(), entry.data() + comma, x);
    const auto ry = std::from_chars(entry.data() + comma + 1, entry.data() + entry.size(), y);
    if (rx.ec != std::errc{} || ry.ec != std::errc{}) return std::nullopt;
    return std::pair{x, y};
}

std::filesystem::path FreshDir(const char* name) {
    const auto dir = std::filesystem::temp_directory_path() / name;
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

// Every kind of action and trigger once, nested groups included
MacroProject SampleProject() {
    Macro a;
    a.id      = "alpha";
    a.name    = "Auto Farm";
    a.enabled = true;
    a.trigger = KeyTrigger{0x76, kModCtrl | kModShift, TriggerMode::Hold, true};
    a.options = MacroOptions{2.5, 120, 7, RetriggerPolicy::Restart};
    GroupAction inner;
    inner.repeat  = 2;
    inner.actions = {Action{KeyAction{0x45, PressMode::Press, kModAlt, 30, false}}, Wait(5)};
    GroupAction outer;
    outer.repeat  = 0;
    outer.actions = {Action{std::move(inner)}, Action{CommentAction{"line one\nline two"}}};
    a.actions = {
        Action{MouseMoveAction{MoveMode::Absolute, -1920, 1080, 250}},
        Action{MouseButtonAction{MouseButtonId::X2, PressMode::Press, MoveMode::Relative, 5, -5, 40}},
        Action{MouseWheelAction{-240, true}},
        Action{TextAction{"gg \xC3\xA9 \"quoted\" \\ back"}},
        Wait(50, 128),
        Action{std::move(outer)},
    };

    Macro b;
    b.id      = "beta";
    b.name    = "Rebirth";
    b.source  = "tgm3";
    b.trigger = ColorTrigger{1284, 61, false, 0x38D86A, 5, false, true};

    Macro c;
    c.id      = "gamma";
    c.name    = "Combo";
    c.trigger = MouseTrigger{MouseInput::WheelLeft, kModWin, TriggerMode::OnRelease, false};
    c.actions = {Action{MouseButtonAction{}}};

    MacroProject p;
    p.macros = {std::move(a), std::move(b), std::move(c)};
    return p;
}

// Trimmed copies of real TGM files: the same macro saved by TGM 2.92 and by TGM 3.051
constexpr std::string_view kTgm2Sample =
    R"({"FileType":"TGMacro Project","Version":"2.92 Build:0","Macros":[{"Name":"sodv1","Trigger":{"KeyPressMethod":2,"KeyboardKey":72,"MasterKey":17,"TriggerType":1},"Actions":[{"ActionType":1,"KeyPressMethod":0,"MouseKeyCode":1,"MousePositioning":0,"PixelPosition":{"x":1512,"y":576}},{"ActionType":3,"WaitFor":50},{"ActionType":1,"KeyPressMethod":0,"MouseKeyCode":1,"MousePositioning":0,"PixelPosition":{"x":1514,"y":574}},{"ActionType":3,"WaitFor":50}]}]})";

constexpr std::string_view kTgm3Sample = R"json({
    "FileType":"TGM Gaming Macro Project (TGMacro)",
    "Version":"3.051",
    "Macros":[
      {
        "MacroSettings":{
          "Enable":true,
          "LegacyMode":true,
          "InputLimit":120
        },
        "TriggerType":1,
        "TriggerMethod":2,
        "MacroName":"sodv1",
        "Enable":1,
        "TriggerKey":72,
        "TriggerKeyModifiers":[
          17
        ],
        "Actions":[
          {
            "ActionType":1,
            "Key":1,
            "ScrollAmount":60,
            "Pos":"1512;576"
          },
          {
            "ActionType":3,
            "WaitFor":50,
            "WaitFor2":128
          },
          {
            "ActionType":1,
            "Key":1,
            "ScrollAmount":60,
            "Pos":"1514;574"
          },
          {
            "ActionType":3,
            "WaitFor":50,
            "WaitFor2":128
          }
        ]
      }
    ]
  })json";

} // namespace

// ---------------------------------------------------------------------------
// Data model and .cadmacro format
// ---------------------------------------------------------------------------
CADENCE_TEST(MacroFormatRoundTrip) {
    const MacroProject original = SampleProject();
    const std::string text = SerializeProject(original);
    const auto parsed = DeserializeProject(text);
    CADENCE_REQUIRE(parsed.has_value(), "Serialized project parses again");
    CADENCE_CHECK(SerializeProject(*parsed) == text, "Second serialization is byte-identical");
    CADENCE_REQUIRE(parsed->macros.size() == 3, "All macros kept");

    const Macro& a = parsed->macros[0];
    CADENCE_CHECK(a.id == "alpha" && a.name == "Auto Farm" && a.enabled, "Identity and enabled state kept");
    const auto* kt = std::get_if<KeyTrigger>(&a.trigger);
    CADENCE_CHECK(kt && kt->vk == 0x76 && kt->modifiers == (kModCtrl | kModShift) && kt->mode == TriggerMode::Hold && kt->suppress,
                  "Key trigger kept");
    CADENCE_CHECK(a.options.speed == 2.5 && a.options.inputsPerSecond == 120 && a.options.maxRuns == 7 &&
                  a.options.retrigger == RetriggerPolicy::Restart, "Options kept");
    CADENCE_CHECK(CountActions(a.actions) == 10 && GroupDepth(a.actions) == 2, "Nested groups kept");
    const auto* move = std::get_if<MouseMoveAction>(&a.actions[0].data);
    CADENCE_CHECK(move && move->x == -1920 && move->y == 1080 && move->durationMs == 250, "Glide with negative coordinates kept");
    const auto* text4 = std::get_if<TextAction>(&a.actions[3].data);
    CADENCE_CHECK(text4 && text4->text == "gg \xC3\xA9 \"quoted\" \\ back", "Text with quotes, backslash and UTF-8 kept");
    const auto* wait = std::get_if<WaitAction>(&a.actions[4].data);
    CADENCE_CHECK(wait && wait->minMs == 50 && wait->maxMs == 128, "Random wait range kept");

    const auto* ct = std::get_if<ColorTrigger>(&parsed->macros[1].trigger);
    CADENCE_CHECK(ct && ct->rgb == 0x38D86A && ct->tolerance == 5 && !ct->whenMatches && ct->once && !ct->windowRelative,
                  "Color trigger kept");
    CADENCE_CHECK(parsed->macros[1].source == "tgm3", "Import source kept");
    const auto* mt = std::get_if<MouseTrigger>(&parsed->macros[2].trigger);
    CADENCE_CHECK(mt && mt->input == MouseInput::WheelLeft && mt->modifiers == kModWin && mt->mode == TriggerMode::OnRelease,
                  "Mouse trigger kept");

    // Window-relative ColorTrigger + pollHz + window-relative mouse actions round-trip
    MacroProject relProj;
    Macro rel;
    rel.id   = "rel-color";
    rel.name = "Window Color";
    ColorTrigger rct{};
    rct.x              = 1420;
    rct.y              = 910;
    rct.rgb            = 0xFF3B30;
    rct.tolerance      = 10;
    rct.whenMatches    = true;
    rct.once           = true;
    rct.windowRelative = true;
    rct.xPct           = 0.74;
    rct.yPct           = 0.84;
    rct.pollHz         = 120;
    rel.trigger = rct;
    MouseMoveAction relMv{};
    relMv.mode           = MoveMode::Absolute;
    relMv.x              = 500;
    relMv.y              = 300;
    relMv.windowRelative = true;
    relMv.xPct           = 0.25;
    relMv.yPct           = 0.75;
    MouseButtonAction relClick{};
    relClick.button         = MouseButtonId::Left;
    relClick.mode           = PressMode::Press;
    relClick.move           = MoveMode::Absolute;
    relClick.x              = 800;
    relClick.y              = 450;
    relClick.windowRelative = true;
    relClick.xPct           = 0.60;
    relClick.yPct           = 0.40;
    rel.actions = {Action{relMv}, Action{relClick}};
    relProj.macros.push_back(std::move(rel));
    const std::string relJson = SerializeProject(relProj);
    const auto relParsed = DeserializeProject(relJson);
    CADENCE_REQUIRE(relParsed.has_value() && relParsed->macros.size() == 1, "Window-relative color project parses");
    CADENCE_CHECK(SerializeProject(*relParsed) == relJson, "Window-relative color serialization is byte-identical");
    const auto* prct = std::get_if<ColorTrigger>(&relParsed->macros[0].trigger);
    CADENCE_CHECK(prct && prct->windowRelative && std::abs(prct->xPct - 0.74) < 0.001 &&
                  std::abs(prct->yPct - 0.84) < 0.001 && prct->rgb == 0xFF3B30 && prct->pollHz == 120,
                  "Window-relative xPct/yPct and 120 Hz pollHz preserved");
    const auto* pmv = std::get_if<MouseMoveAction>(&relParsed->macros[0].actions[0].data);
    const auto* pck = std::get_if<MouseButtonAction>(&relParsed->macros[0].actions[1].data);
    CADENCE_CHECK(pmv && pmv->windowRelative && std::abs(pmv->xPct - 0.25) < 0.001 && std::abs(pmv->yPct - 0.75) < 0.001,
                  "Window-relative MouseMoveAction preserved");
    CADENCE_CHECK(pck && pck->windowRelative && std::abs(pck->xPct - 0.60) < 0.001 && std::abs(pck->yPct - 0.40) < 0.001,
                  "Window-relative MouseButtonAction preserved");

    const auto empty = DeserializeProject(SerializeProject(MacroProject{}));
    CADENCE_CHECK(empty.has_value() && empty->macros.empty(), "Empty project round-trips");
}

CADENCE_TEST(MacroFormatRejectsBadInput) {
    const auto wrap = [](std::string_view macro) {
        return std::format(R"({{"format":"cadence-macros","version":1,"macros":[{}]}})", macro);
    };
    CADENCE_CHECK(!DeserializeProject("").has_value(), "Empty text rejected");
    CADENCE_CHECK(!DeserializeProject(R"({"format":"other","version":1,"macros":[]})").has_value(), "Foreign format tag rejected");
    const auto newer = DeserializeProject(R"({"format":"cadence-macros","version":99,"macros":[]})");
    CADENCE_CHECK(!newer && newer.error() == MacroFileError::NewerVersion, "Newer file version reported as such");
    CADENCE_CHECK(!DeserializeProject(wrap(R"({"actions":[{"type":"teleport"}]})")).has_value(), "Unknown action type rejected");
    CADENCE_CHECK(!DeserializeProject(wrap(R"({"actions":[{"type":"key","key":0}]})")).has_value(), "Key code 0 rejected");
    CADENCE_CHECK(!DeserializeProject(wrap(R"({"actions":[{"type":"key","key":65,"mods":["hyper"]}]})")).has_value(), "Unknown modifier rejected");
    CADENCE_CHECK(!DeserializeProject(wrap(R"({"trigger":{"type":"color","color":"green"}})")).has_value(), "Bad color rejected");

    std::string deep = R"({"type":"wait","min":1})";
    for (int i = 0; i < kMaxGroupDepth + 1; ++i) deep = std::format(R"({{"type":"group","actions":[{}]}})", deep);
    const auto tooDeep = DeserializeProject(wrap(std::format(R"({{"actions":[{}]}})", deep)));
    CADENCE_CHECK(!tooDeep && tooDeep.error() == MacroFileError::LimitExceeded, "Groups nested too deep rejected");

    std::string many;
    for (size_t i = 0; i <= kMaxActionsPerMacro; ++i) many += (i ? "," : "") + std::string(R"({"type":"comment"})");
    const auto tooMany = DeserializeProject(wrap(std::format(R"({{"actions":[{}]}})", many)));
    CADENCE_CHECK(!tooMany && tooMany.error() == MacroFileError::LimitExceeded, "Too many actions rejected");

    // Out-of-range numbers are clamped, odd strings cleaned, duplicate ids made unique
    const auto clamped = DeserializeProject(wrap(
        R"({"id":"same","name":"A\u0007b\u202Ec","options":{"speed":1000,"inputsPerSecond":-5},"actions":[)"
        R"({"type":"move","mode":"absolute","x":999999999,"y":-999999999},{"type":"wait","min":900000000,"max":5}]},)"
        R"({"id":"same","name":""})"));
    CADENCE_REQUIRE(clamped.has_value(), "Out-of-range values are clamped, not rejected");
    const Macro& m = clamped->macros[0];
    CADENCE_CHECK(m.name == "Abc", "Control and bidi characters removed from names");
    CADENCE_CHECK(m.options.speed == kMaxSpeed && m.options.inputsPerSecond == 0, "Options clamped");
    const auto* mv = std::get_if<MouseMoveAction>(&m.actions[0].data);
    CADENCE_CHECK(mv && mv->x == kMaxCoordinate && mv->y == -kMaxCoordinate, "Coordinates clamped");
    const auto* wt = std::get_if<WaitAction>(&m.actions[1].data);
    CADENCE_CHECK(wt && wt->minMs == kMaxWaitMs && wt->maxMs == kMaxWaitMs, "Wait clamped and max never below min");
    CADENCE_CHECK(clamped->macros[1].name == "Macro" && clamped->macros[1].id != clamped->macros[0].id, "Empty name filled, ids unique");

    CADENCE_CHECK(SanitizeText("ok\xFF" "ab", 64, false) == "ok\xEF\xBF\xBD" "ab", "Invalid UTF-8 becomes U+FFFD");
    CADENCE_CHECK(SanitizeText("\xC3\xA9\xC3\xA9", 3, false) == "\xC3\xA9", "Text is never cut inside a character");
}

CADENCE_TEST(MacroFileSaveLoad) {
    const auto dir  = FreshDir("cadence_macro_test");
    const auto path = dir / "macros" / "project.cadmacro";

    const MacroProject project = SampleProject();
    CADENCE_REQUIRE(SaveProjectFile(path, project).has_value(), "Project saved (folder created on the way)");
    std::filesystem::path tmp = path;
    tmp += ".tmp";
    CADENCE_CHECK(!std::filesystem::exists(tmp), "No temporary file left behind");
    const auto loaded = LoadProjectFile(path);
    CADENCE_REQUIRE(loaded.has_value(), "Saved project loads");
    CADENCE_CHECK(SerializeProject(*loaded) == SerializeProject(project), "Loaded project equals the saved one");

    const auto missing = LoadProjectFile(dir / "nope.cadmacro");
    CADENCE_CHECK(!missing && missing.error() == MacroFileError::NotFound, "Missing file reported as NotFound");

    const auto big = dir / "big.cadmacro";
    {
        std::ofstream f(big, std::ios::binary);
        f << std::string(static_cast<size_t>(kMaxMacroFileBytes) + 1, ' ');
    }
    const auto tooBig = LoadProjectFile(big);
    CADENCE_CHECK(!tooBig && tooBig.error() == MacroFileError::TooLarge, "Oversized file refused before reading");

    const auto bom = dir / "bom.cadmacro";
    {
        std::ofstream f(bom, std::ios::binary);
        f << "\xEF\xBB\xBF" << SerializeProject(project);
    }
    CADENCE_CHECK(LoadProjectFile(bom).has_value(), "A UTF-8 byte order mark is accepted");

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

// ---------------------------------------------------------------------------
// Import
// ---------------------------------------------------------------------------
CADENCE_TEST(MacroImportTgm2) {
    CADENCE_CHECK(DetectImportFormat(kTgm2Sample) == ImportFormat::Tgm2, "TGM 2 project recognised");
    const auto r = ImportMacros(kTgm2Sample, "file");
    CADENCE_REQUIRE(r.has_value(), "TGM 2 project imports");
    CADENCE_CHECK(r->format == ImportFormat::Tgm2 && r->sourceVersion == "2.92 Build:0", "Format and version reported");
    CADENCE_REQUIRE(r->project.macros.size() == 1, "One macro");
    const Macro& m = r->project.macros[0];
    CADENCE_CHECK(m.name == "sodv1" && m.source == "tgm2" && !m.enabled, "Name kept, macro starts switched off");
    const auto* t = std::get_if<KeyTrigger>(&m.trigger);
    CADENCE_CHECK(t && t->vk == 72 && t->modifiers == kModCtrl && t->mode == TriggerMode::Toggle, "Ctrl+H toggle trigger");
    CADENCE_REQUIRE(m.actions.size() == 4, "All actions imported");
    const auto* click = std::get_if<MouseButtonAction>(&m.actions[0].data);
    CADENCE_CHECK(click && click->button == MouseButtonId::Left && click->mode == PressMode::Press &&
                  click->move == MoveMode::Absolute && click->x == 1512 && click->y == 576, "Left click at its absolute position");
    const auto* wait = std::get_if<WaitAction>(&m.actions[1].data);
    CADENCE_CHECK(wait && wait->minMs == 50 && wait->maxMs == 50, "Fixed 50 ms wait");
    CADENCE_CHECK(r->notes.empty(), "Nothing approximated or skipped");
}

CADENCE_TEST(MacroImportTgm3) {
    CADENCE_CHECK(DetectImportFormat(kTgm3Sample) == ImportFormat::Tgm3, "TGM 3 project recognised");
    const auto r = ImportMacros(kTgm3Sample);
    CADENCE_REQUIRE(r.has_value(), "TGM 3 project imports");
    CADENCE_CHECK(r->format == ImportFormat::Tgm3 && r->sourceVersion == "3.051", "Format and version reported");
    const Macro& m = r->project.macros.at(0);
    CADENCE_CHECK(m.name == "sodv1" && m.source == "tgm3" && !m.enabled, "Name kept, macro starts switched off");
    const auto* t = std::get_if<KeyTrigger>(&m.trigger);
    CADENCE_CHECK(t && t->vk == 72 && t->modifiers == kModCtrl && t->mode == TriggerMode::Toggle, "Ctrl+H toggle trigger");
    CADENCE_CHECK(m.options.inputsPerSecond == 120, "Macro's own input limit kept");
    CADENCE_REQUIRE(m.actions.size() == 4, "All actions imported");
    const auto* wait = std::get_if<WaitAction>(&m.actions[1].data);
    CADENCE_CHECK(wait && wait->minMs == 50 && wait->maxMs == 50, "WaitFor is the wait; TGM shows the stored WaitFor2 nowhere");
    CADENCE_CHECK(HasNote(*r, ImportNoteKind::Info, "legacy mode"), "Legacy mode reported as ignored");

    // The same macro from both TGM versions turns into the same clicks
    const auto old = ImportMacros(kTgm2Sample);
    CADENCE_REQUIRE(old.has_value(), "TGM 2 sample imports");
    for (size_t i : {size_t{0}, size_t{2}}) {
        const auto* a = std::get_if<MouseButtonAction>(&old->project.macros[0].actions[i].data);
        const auto* b = std::get_if<MouseButtonAction>(&m.actions[i].data);
        CADENCE_CHECK(a && b && a->button == b->button && a->mode == b->mode && a->move == b->move && a->x == b->x && a->y == b->y,
                      "TGM 2 and TGM 3 clicks match");
    }
    CADENCE_CHECK(SerializeProject(old->project).find("\"trigger\": {\"type\":\"key\",\"key\":72,\"mods\":[\"ctrl\"],\"mode\":\"toggle\"") !=
                  std::string::npos, "Both versions give the same trigger");
}

CADENCE_TEST(MacroImportTgmEdgeCases) {
    // TGM 2: mouse and color triggers, every action type, unknown fields and types
    const auto r2 = ImportMacros(R"({"FileType":"TGMacro Project","Macros":[
        {"Name":"side","Trigger":{"TriggerType":0,"MouseKey":64,"KeyPressMethod":1,"MasterKey":91},"Actions":[
            {"ActionType":0,"MousePositioning":1,"PixelPosition":{"x":-3,"y":4}},
            {"ActionType":1,"KeyPressMethod":1,"MouseKeyCode":256},
            {"ActionType":1,"MouseKeyCode":3932,"MousePositioning":0,"PixelPosition":{"x":10,"y":20}},
            {"ActionType":2,"KeyPressMethod":0,"KeyboardKeyCode":65},
            {"ActionType":4,"Text":"hi"},
            {"ActionType":9},
            {"ActionType":2,"KeyboardKeyCode":0},
            {"ActionType":3,"WaitFor":10,"Shiny":true}]},
        {"Trigger":{"TriggerType":2,"PixelPosition":{"x":5,"y":6},"PixelColor":{"R":255,"G":0,"B":16},"IfMatches":1},"Actions":[]},
        {"Name":"nokey","Trigger":{"TriggerType":1,"KeyboardKey":999}}]})", "Fallback");
    CADENCE_REQUIRE(r2.has_value() && r2->project.macros.size() == 3, "Three macros imported");
    const Macro& side = r2->project.macros[0];
    const auto* mt = std::get_if<MouseTrigger>(&side.trigger);
    CADENCE_CHECK(mt && mt->input == MouseInput::X1 && mt->mode == TriggerMode::Hold && mt->modifiers == kModWin, "Side-button hold trigger with Win");
    CADENCE_REQUIRE(side.actions.size() == 7, "Unknown and broken actions skipped, the wheel split into move + scroll");
    const auto* rel = std::get_if<MouseMoveAction>(&side.actions[0].data);
    CADENCE_CHECK(rel && rel->mode == MoveMode::Relative && rel->x == -3 && rel->y == 4, "Relative move");
    const auto* x2 = std::get_if<MouseButtonAction>(&side.actions[1].data);
    CADENCE_CHECK(x2 && x2->button == MouseButtonId::X2 && x2->mode == PressMode::Down && x2->move == MoveMode::None,
                  "X2 down without a position stays put");
    const auto* toWheel = std::get_if<MouseMoveAction>(&side.actions[2].data);
    const auto* wheel = std::get_if<MouseWheelAction>(&side.actions[3].data);
    CADENCE_CHECK(toWheel && toWheel->x == 10 && wheel && wheel->delta == -120 && !wheel->horizontal, "Wheel back = one notch down");
    const auto* key = std::get_if<KeyAction>(&side.actions[4].data);
    CADENCE_CHECK(key && key->vk == 65 && key->holdMs == 1 && key->scanCode, "Key press held 1 ms like TGM");
    CADENCE_CHECK(std::holds_alternative<TextAction>(side.actions[5].data), "Text kept");
    CADENCE_CHECK(HasNote(*r2, ImportNoteKind::Dropped, "type 9") && HasNote(*r2, ImportNoteKind::Dropped, "unknown key") &&
                  HasNote(*r2, ImportNoteKind::Info, "Shiny"), "Skipped actions and unknown fields are reported");

    const Macro& color = r2->project.macros[1];
    const auto* ct = std::get_if<ColorTrigger>(&color.trigger);
    CADENCE_CHECK(ct && ct->x == 5 && ct->y == 6 && ct->rgb == 0xFF0010 && !ct->whenMatches && ct->tolerance == 0, "Color trigger");
    CADENCE_CHECK(color.name == "Fallback 2", "Unnamed macro named after the file");
    CADENCE_CHECK(std::holds_alternative<NoTrigger>(r2->project.macros[2].trigger), "Invalid trigger key leaves no trigger");

    // TGM 3: mouse VK trigger, unsupported color trigger and action types
    const auto r3 = ImportMacros(R"json({"FileType":"TGM Gaming Macro Project (TGMacro)","Version":"3.053","Macros":[
        {"MacroName":"m","TriggerType":1,"TriggerMethod":1,"TriggerKey":5,"Actions":[{"ActionType":7},{"ActionType":3,"WaitFor":80,"WaitFor2":20}]},
        {"MacroName":"c","TriggerType":2,"Actions":[]}]})json");
    CADENCE_REQUIRE(r3.has_value() && r3->project.macros.size() == 2, "TGM 3 edge cases import");
    const auto* vkMouse = std::get_if<MouseTrigger>(&r3->project.macros[0].trigger);
    CADENCE_CHECK(vkMouse && vkMouse->input == MouseInput::X1 && vkMouse->mode == TriggerMode::Hold, "VK_XBUTTON1 trigger becomes a mouse trigger");
    const auto& acts = r3->project.macros[0].actions;
    const auto* w = acts.empty() ? nullptr : std::get_if<WaitAction>(&acts[0].data);
    CADENCE_CHECK(acts.size() == 1 && w && w->minMs == 80 && w->maxMs == 80, "WaitFor2 never changes the wait");
    CADENCE_CHECK(r3->project.macros[0].options.inputsPerSecond == 120 && HasNote(*r3, ImportNoteKind::Info, "default limit"),
                  "Without own settings TGM's default limit applies");
    CADENCE_CHECK(HasNote(*r3, ImportNoteKind::Dropped, "Color triggers from TGM 3") && HasNote(*r3, ImportNoteKind::Dropped, "type 7"),
                  "Unsupported TGM 3 parts reported");

    // Not macros
    CADENCE_CHECK(!DetectImportFormat(R"({"FileType":"Spreadsheet"})").has_value(), "Other JSON not recognised");
    const auto other = ImportMacros("hello world");
    CADENCE_CHECK(!other && other.error() == ImportError::NotRecognized, "Plain text not recognised");
    const auto none = ImportMacros(R"({"FileType":"TGMacro Project","Macros":[]})");
    CADENCE_CHECK(!none && none.error() == ImportError::Empty, "Project without macros reported as empty");
    const auto broken = ImportMacros(R"({"FileType":"TGMacro Project"})");
    CADENCE_CHECK(!broken && broken.error() == ImportError::ParseFailed, "Project without macro list reported as damaged");

    // A Cadence file imports too, switched off
    MacroProject p = SampleProject();
    const auto own = ImportMacros(SerializeProject(p));
    CADENCE_CHECK(own.has_value() && own->format == ImportFormat::Cadence && !own->project.macros[0].enabled,
                  "Cadence files import switched off");
}

CADENCE_TEST(MacroImportAmc) {
    const std::string amc =
        "<Macro>\r\n<Name>recoil</Name>\r\nLeftDown 1\r\nMoveR 0 4\r\nDelay 10 ms\r\nMoveR -1 3\r\nLeftUp 1\r\n"
        "KeyDown A 1\r\n\r\n";
    CADENCE_CHECK(DetectImportFormat(amc) == ImportFormat::Amc, "AMC script recognised");
    const auto r = ImportMacros(amc, "recoil");
    CADENCE_REQUIRE(r.has_value() && r->project.macros.size() == 1, "AMC script imports");
    const Macro& m = r->project.macros[0];
    CADENCE_CHECK(m.name == "recoil" && m.source == "amc" && std::holds_alternative<NoTrigger>(m.trigger), "Named after the file, no trigger");
    CADENCE_REQUIRE(m.actions.size() == 5, "Five commands understood");
    const auto* down = std::get_if<MouseButtonAction>(&m.actions[0].data);
    CADENCE_CHECK(down && down->mode == PressMode::Down && down->move == MoveMode::None, "LeftDown");
    const auto* mv = std::get_if<MouseMoveAction>(&m.actions[1].data);
    CADENCE_CHECK(mv && mv->mode == MoveMode::Relative && mv->x == 0 && mv->y == 4, "MoveR is a relative move");
    const auto* wait = std::get_if<WaitAction>(&m.actions[2].data);
    CADENCE_CHECK(wait && wait->minMs == 10, "Delay");
    CADENCE_CHECK(HasNote(*r, ImportNoteKind::Dropped, "Skipped 2 AMC line(s)"), "Lines Cadence does not understand are reported");

    // Pathological unclosed '<' tags must be stripped in linear time, never O(N^2)
    std::string unclosed(100'000, '<');
    unclosed += "\nLeftDown 1\n";
    const auto t0 = std::chrono::steady_clock::now();
    const auto pathological = ImportMacros(unclosed, "stress");
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CADENCE_REQUIRE(pathological.has_value() && pathological->project.macros.size() == 1, "AMC with many unclosed '<' still imports");
    CADENCE_CHECK(pathological->project.macros[0].actions.size() == 1 && elapsedMs < 2000, "StripTagsLower stays linear on unclosed '<'");
}

// ---------------------------------------------------------------------------
// Runner
// ---------------------------------------------------------------------------
CADENCE_TEST(MacroRunnerSequence) {
    FakeClock clock;
    FakeSink sink(clock);
    MacroRunner runner(sink, clock);
    const int64_t start = clock.now;

    const Macro m = MacroWith({
        Action{MouseButtonAction{MouseButtonId::Left, PressMode::Press, MoveMode::Absolute, 100, 200, 0}},
        Wait(100),
        Action{KeyAction{0x41, PressMode::Press, kModCtrl | kModShift, 20, true}},
        Action{TextAction{"a\xC3\xA9\xF0\x9F\x98\x80\n"}},
        Action{MouseWheelAction{120, false}},
        Action{CommentAction{"ignored"}},
    });
    const RunResult r = runner.Run(m, 1, std::stop_token{});
    CADENCE_CHECK(r.end == RunEnd::Completed && r.loops == 1 && r.actions == 6 && r.failedInputs == 0, "Run completes once");

    const std::vector<std::string> expected = {
        "abs 100,200", "btn 0 down", "btn 0 up",
        "key 17 down", "key 16 down", "key 65 down", "key 65 up", "key 16 up", "key 17 up",
        "char 97", "char 233", "char 128512", "key 13 down vk", "key 13 up vk",
        "wheel 120 v", "release-all",
    };
    CADENCE_CHECK(sink.log == expected, "Inputs in order: modifiers around the key, Unicode text, Enter for a line break");
    CADENCE_CHECK(r.inputs == expected.size() - 1, "Every input counted");
    CADENCE_CHECK(sink.times.size() > 5 && sink.times[3] == start + 100'000 && sink.times[6] == start + 120'000,
                  "Wait and hold happen on schedule");
}

CADENCE_TEST(MacroRunnerStopReleasesHeld) {
    FakeClock clock;
    FakeSink sink(clock);
    std::stop_source stop;
    clock.stopSource = &stop;
    clock.stopAt     = clock.now + 500'000;
    MacroRunner runner(sink, clock);

    const Macro m = MacroWith({
        Action{KeyAction{0x57, PressMode::Down, 0, 0, true}},
        Action{MouseButtonAction{MouseButtonId::Right, PressMode::Down, MoveMode::None, 0, 0, 0}},
        Wait(10'000),
        Action{KeyAction{0x57, PressMode::Up, 0, 0, true}},
    });
    const RunResult r = runner.Run(m, 0, stop.get_token());
    CADENCE_CHECK(r.end == RunEnd::Stopped && r.loops == 0, "Stopped in the middle of the long wait");
    CADENCE_CHECK(clock.now == clock.stopAt, "Stop ends the wait at once, not after 10 s");
    CADENCE_CHECK(Contains(sink.log, "release key 87") && Contains(sink.log, "release btn 1") && sink.log.back() == "release-all",
                  "Held key and button released on stop");
    CADENCE_CHECK(sink.heldKeys.empty() && sink.heldButtons.empty(), "Nothing left held");

    FakeClock clock2;
    FakeSink sink2(clock2);
    std::stop_source already;
    already.request_stop();
    MacroRunner runner2(sink2, clock2);
    const RunResult r2 = runner2.Run(m, 1, already.get_token());
    CADENCE_CHECK(r2.end == RunEnd::Stopped && r2.inputs == 0 && sink2.log == std::vector<std::string>{"release-all"},
                  "A stopped token sends nothing");
}

CADENCE_TEST(MacroRunnerGroupsAndLoops) {
    FakeClock clock;
    FakeSink sink(clock);
    MacroRunner runner(sink, clock);

    GroupAction inner;
    inner.repeat  = 2;
    inner.actions = {Action{KeyAction{0x31, PressMode::Press, 0, 0, true}}};
    GroupAction outer;
    outer.repeat  = 3;
    outer.actions = {Action{std::move(inner)}, Action{KeyAction{0x32, PressMode::Press, 0, 0, true}}};
    Macro m = MacroWith({Action{std::move(outer)}});
    const RunResult r = runner.Run(m, 2, std::stop_token{});
    const auto count = [&](const char* entry) { return std::count(sink.log.begin(), sink.log.end(), std::string(entry)); };
    CADENCE_CHECK(r.loops == 2 && count("key 49 down") == 12 && count("key 50 down") == 6, "Nested repeats multiply per loop");

    FakeSink sink2(clock);
    MacroRunner runner2(sink2, clock);
    m.options.maxRuns = 3;
    CADENCE_CHECK(runner2.Run(m, 0, std::stop_token{}).loops == 3, "maxRuns ends an endless run");

    // An endless group without waits must not spin: every pass yields about 1 ms
    FakeClock clock3;
    FakeSink sink3(clock3);
    std::stop_source stop;
    clock3.stopSource = &stop;
    clock3.stopAt     = clock3.now + 50'000;
    MacroRunner runner3(sink3, clock3);
    GroupAction forever;
    forever.repeat  = 0;
    forever.actions = {Action{CommentAction{}}};
    const RunResult r3 = runner3.Run(MacroWith({Action{std::move(forever)}}), 1, stop.get_token());
    CADENCE_CHECK(r3.end == RunEnd::Stopped && clock3.sleeps >= 49 && clock3.sleeps <= 51, "Idle endless loop sleeps 1 ms per pass");

    FakeClock clock4;
    FakeSink sink4(clock4);
    std::stop_source stop4;
    clock4.stopSource = &stop4;
    clock4.stopAt     = clock4.now + 10'000;
    MacroRunner runner4(sink4, clock4);
    const RunResult r4 = runner4.Run(MacroWith({}), 0, stop4.get_token());
    CADENCE_CHECK(r4.end == RunEnd::Stopped && r4.loops >= 9 && r4.loops <= 11, "Endless run of an empty macro yields too");
}

CADENCE_TEST(MacroRunnerTimingAndLimit) {
    // A fixed schedule: 100 waits of 10 ms with 1 ms spent on each input still take 1 s
    {
        FakeClock clock;
        FakeSink sink(clock);
        sink.inputCost = 1'000;
        MacroRunner runner(sink, clock);
        GroupAction g;
        g.repeat  = 100;
        g.actions = {Action{KeyAction{0x41, PressMode::Down, 0, 0, true}}, Wait(10)};
        const int64_t start = clock.now;
        runner.Run(MacroWith({Action{std::move(g)}}), 1, std::stop_token{});
        CADENCE_CHECK(clock.now - start == 1'000'000, "Input time does not add to the waits");
    }
    // Speed 2 halves every wait and hold
    {
        FakeClock clock;
        FakeSink sink(clock);
        MacroRunner runner(sink, clock);
        Macro m = MacroWith({Wait(100), Action{KeyAction{0x41, PressMode::Press, 0, 50, true}}});
        m.options.speed = 2.0;
        const int64_t start = clock.now;
        runner.Run(m, 1, std::stop_token{});
        CADENCE_CHECK(clock.now - start == 75'000, "Speed 2 runs at double speed");
    }
    // Random waits stay inside their range and vary
    {
        FakeClock clock;
        FakeSink sink(clock);
        MacroRunner runner(sink, clock, 12345);
        GroupAction g;
        g.repeat  = 200;
        g.actions = {Wait(50, 128), Action{KeyAction{0x41, PressMode::Down, 0, 0, true}}};
        runner.Run(MacroWith({Action{std::move(g)}}), 1, std::stop_token{});
        bool inRange = sink.times.size() == 200;
        std::set<int64_t> gaps;
        for (size_t i = 1; i < sink.times.size(); ++i) {
            const int64_t gap = sink.times[i] - sink.times[i - 1];
            inRange = inRange && gap >= 50'000 && gap <= 128'000;
            gaps.insert(gap);
        }
        CADENCE_CHECK(inRange, "Every random wait within 50-128 ms");
        CADENCE_CHECK(gaps.size() > 30, "Random waits vary");
    }
    // Input limit: 10 per second spaces button and key inputs 100 ms apart
    {
        FakeClock clock;
        FakeSink sink(clock);
        MacroRunner runner(sink, clock);
        GroupAction g;
        g.repeat  = 5;
        g.actions = {Action{KeyAction{0x41, PressMode::Press, 0, 0, true}}};
        Macro m = MacroWith({Action{std::move(g)}});
        m.options.inputsPerSecond = 10;
        runner.Run(m, 1, std::stop_token{});
        bool spaced = sink.times.size() == 10;
        for (size_t i = 1; i < sink.times.size(); ++i) spaced = spaced && (sink.times[i] - sink.times[i - 1] >= 100'000);
        CADENCE_CHECK(spaced, "Limited inputs are at least 100 ms apart");
    }
}

CADENCE_TEST(MacroRunnerGlide) {
    FakeClock clock;
    FakeSink sink(clock);
    sink.cursor = ScreenPoint{0, 0};
    MacroRunner runner(sink, clock);
    const int64_t start = clock.now;
    runner.Run(MacroWith({Action{MouseMoveAction{MoveMode::Absolute, 100, 50, 80}}}), 1, std::stop_token{});
    CADENCE_CHECK(clock.now - start == 80'000, "Glide takes its duration");
    CADENCE_CHECK(sink.log.size() == 11 && sink.log[9] == "abs 100,50", "Ten steps ending exactly on the target");

    FakeClock clock2;
    FakeSink sink2(clock2);
    MacroRunner runner2(sink2, clock2);
    runner2.Run(MacroWith({Action{MouseMoveAction{MoveMode::Relative, -40, 7, 40}}}), 1, std::stop_token{});
    int sumX = 0;
    int sumY = 0;
    for (const auto& e : sink2.log) {
        if (const auto step = ParseRel(e)) {
            sumX += step->first;
            sumY += step->second;
        }
    }
    CADENCE_CHECK(sumX == -40 && sumY == 7, "Relative glide steps add up to the full distance");
}

// ---------------------------------------------------------------------------
// Engine (real threads, real time; short waits so the tests stay fast)
// ---------------------------------------------------------------------------
namespace {

class RealClock final : public MacroClock {
public:
    int64_t NowMicros() override {
        return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    bool SleepUntil(int64_t deadline, std::stop_token stop) override {
        std::mutex m;
        std::condition_variable_any cv;
        std::unique_lock lock(m);
        const std::chrono::steady_clock::time_point until{std::chrono::microseconds{deadline}};
        cv.wait_until(lock, stop, until, [] { return false; });
        return !stop.stop_requested();
    }
};

struct SharedLog {
    std::mutex               mtx;
    std::vector<std::string> events;

    void Add(std::string e) {
        std::scoped_lock lock(mtx);
        events.push_back(std::move(e));
    }
    size_t Count(const std::string& e) {
        std::scoped_lock lock(mtx);
        return static_cast<size_t>(std::count(events.begin(), events.end(), e));
    }
};

class SharedSink final : public InputSink {
public:
    explicit SharedSink(SharedLog& log) : m_log(log) {}
    bool MoveAbsolute(int32_t, int32_t) override { return true; }
    bool MoveRelative(int32_t, int32_t) override { return true; }
    bool Button(MouseButtonId, bool) override { return true; }
    bool Wheel(int32_t, bool) override { return true; }
    bool Key(uint16_t vk, bool down, bool) override {
        if (vk < m_heldKeys.size()) m_heldKeys[vk] = down;
        m_log.Add(std::format("key {} {}", vk, down ? "down" : "up"));
        return true;
    }
    bool Char(char32_t) override { return true; }
    std::optional<ScreenPoint> CursorPos() override { return std::nullopt; }
    void ReleaseAll() override {
        for (size_t vk = 0; vk < m_heldKeys.size(); ++vk) {
            if (m_heldKeys[vk]) {
                m_heldKeys[vk] = false;
                m_log.Add(std::format("key {} up", vk));
            }
        }
        m_log.Add("release-all");
    }

private:
    SharedLog&            m_log;
    std::array<bool, 256> m_heldKeys{};
};

template <typename Pred>
bool WaitFor(Pred pred) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < until) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return pred();
}

Macro EngineMacro(const char* id, Trigger trigger, std::vector<Action> actions, bool enabled = true) {
    Macro m;
    m.id      = id;
    m.name    = id;
    m.enabled = enabled;
    m.trigger = trigger;
    m.actions = std::move(actions);
    return m;
}

Action Tap(uint16_t vk) { return Action{KeyAction{vk, PressMode::Press, 0, 0, true}}; }

InputEvent KeyEv(uint16_t vk, bool down) { return InputEvent{InputDevice::Keyboard, vk, down}; }

} // namespace

CADENCE_TEST(MacroEngineTriggers) {
    SharedLog log;
    std::atomic<int> notifications{0};
    MacroEngine engine([&log] { return std::make_unique<SharedSink>(log); },
                       [] { return std::make_unique<RealClock>(); },
                       [&notifications] { ++notifications; });
    engine.SetMacros({
        EngineMacro("toggle", KeyTrigger{'H', kModCtrl, TriggerMode::Toggle, false}, {Tap('A'), Wait(2)}),
        EngineMacro("press", KeyTrigger{'H', 0, TriggerMode::OnPress, false}, {Tap('B')}),
        EngineMacro("hold", MouseTrigger{MouseInput::X1, 0, TriggerMode::Hold, false}, {Tap('C'), Wait(2)}),
        EngineMacro("release", KeyTrigger{'R', 0, TriggerMode::OnRelease, false}, {Tap('D')}),
        EngineMacro("off", KeyTrigger{'E', 0, TriggerMode::OnPress, false}, {Tap('E')}, false),
        EngineMacro("color", ColorTrigger{}, {Tap('F')}),
    });

    engine.OnInput(KeyEv('H', true));
    CADENCE_CHECK(engine.Enabled() == false && log.Count("key 66 down") == 0, "Nothing runs while macros are switched off");
    engine.OnInput(KeyEv('H', false));
    engine.SetEnabled(true);

    engine.OnInput(KeyEv('H', true));
    engine.OnInput(KeyEv('H', false));
    CADENCE_CHECK(WaitFor([&] { return log.Count("key 66 up") == 1 && !engine.IsRunning("press"); }), "Plain H runs the On-press macro once");
    CADENCE_CHECK(!engine.IsRunning("toggle"), "Ctrl+H macro not started by plain H");

    // Stale modifier dropped during UAC/lock screen is healed by SyncHeldModifiers
    engine.OnInput(KeyEv(0x11, true));
    engine.SyncHeldModifiers(0);
    engine.OnInput(KeyEv('H', true));
    engine.OnInput(KeyEv('H', false));
    CADENCE_CHECK(WaitFor([&] { return log.Count("key 66 up") == 2 && !engine.IsRunning("press"); }), "SyncHeldModifiers clears stale Ctrl");
    CADENCE_CHECK(!engine.IsRunning("toggle"), "Cleared Ctrl no longer misfires Ctrl+H");

    engine.OnInput(KeyEv(0x11, true));
    engine.OnInput(KeyEv('H', true));
    CADENCE_CHECK(WaitFor([&] { return log.Count("key 65 down") >= 3; }), "Ctrl+H starts the toggle macro and it loops");
    CADENCE_CHECK(log.Count("key 66 down") == 2, "With Ctrl held only the Ctrl+H macro fires");
    engine.OnInput(KeyEv('H', false));
    engine.OnInput(KeyEv(0x11, false));
    CADENCE_CHECK(engine.IsRunning("toggle") && engine.RunningCount() == 1, "Toggle keeps running after the keys are released");
    engine.OnInput(KeyEv(0x11, true));
    engine.OnInput(KeyEv('H', true));
    engine.OnInput(KeyEv('H', false));
    engine.OnInput(KeyEv(0x11, false));
    CADENCE_CHECK(WaitFor([&] { return !engine.IsRunning("toggle"); }), "Second Ctrl+H stops the toggle macro");
    CADENCE_CHECK(log.Count("key 65 down") == log.Count("key 65 up"), "Every pressed key was released");

    engine.OnInput(InputEvent{InputDevice::Mouse, kMouseX1, true});
    CADENCE_CHECK(WaitFor([&] { return log.Count("key 67 down") >= 2; }), "Holding X1 runs the Hold macro");
    engine.OnInput(InputEvent{InputDevice::Mouse, kMouseX1, false});
    CADENCE_CHECK(WaitFor([&] { return !engine.IsRunning("hold"); }), "Releasing X1 stops it");

    engine.OnInput(KeyEv('R', true));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CADENCE_CHECK(log.Count("key 68 down") == 0, "On-release macro waits for the release");
    engine.OnInput(KeyEv('R', false));
    CADENCE_CHECK(WaitFor([&] { return log.Count("key 68 up") == 1; }), "On-release macro runs once on release");

    engine.OnInput(KeyEv('E', true));
    engine.OnInput(KeyEv('E', false));
    CADENCE_CHECK(log.Count("key 69 down") == 0, "Switched-off macro ignores its trigger");
    CADENCE_CHECK(HasUsableTrigger(EngineMacro("x", ColorTrigger{}, {})) && !HasUsableTrigger(EngineMacro("y", NoTrigger{}, {})),
                  "Color triggers are usable while missing triggers do not start macros");

    engine.SetInputSuspended(true);
    engine.OnInput(KeyEv('H', true));
    engine.OnInput(KeyEv('H', false));
    engine.OnInput(KeyEv('R', true));
    engine.OnInput(KeyEv('R', false));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CADENCE_CHECK(log.Count("key 66 down") == 2 && log.Count("key 68 down") == 1, "Suspended input starts nothing");
    engine.SetInputSuspended(false);
    engine.OnInput(KeyEv('R', true));
    engine.SetInputSuspended(true);
    engine.OnInput(KeyEv('R', false));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CADENCE_CHECK(log.Count("key 68 down") == 1, "Release over Cadence does not fire an armed On-release macro");
    engine.SetInputSuspended(false);
    engine.OnInput(KeyEv(0x11, true));
    engine.OnInput(KeyEv('H', true));
    engine.OnInput(KeyEv('H', false));
    engine.OnInput(KeyEv(0x11, false));
    CADENCE_CHECK(WaitFor([&] { return engine.IsRunning("toggle"); }), "Toggle started in the game");
    engine.SetInputSuspended(true);
    engine.OnInput(KeyEv(0x11, true));
    engine.OnInput(KeyEv('H', true));
    engine.OnInput(KeyEv('H', false));
    engine.OnInput(KeyEv(0x11, false));
    CADENCE_CHECK(WaitFor([&] { return !engine.IsRunning("toggle"); }), "Its key still stops it while Cadence has focus");
    engine.SetInputSuspended(false);

    // Stopping everything, and edits stopping exactly the edited macro
    engine.OnInput(KeyEv(0x11, true));
    engine.OnInput(KeyEv('H', true));
    engine.OnInput(KeyEv('H', false));
    engine.OnInput(KeyEv(0x11, false));
    CADENCE_CHECK(WaitFor([&] { return engine.IsRunning("toggle"); }), "Toggle running again");
    engine.StopAll();
    CADENCE_CHECK(WaitFor([&] { return engine.RunningCount() == 0; }), "StopAll stops every macro");

    engine.Start("toggle", 0);
    CADENCE_CHECK(WaitFor([&] { return engine.IsRunning("toggle"); }), "Manual start");
    engine.SetMacros({EngineMacro("toggle", KeyTrigger{'H', kModCtrl, TriggerMode::Toggle, false}, {Tap('Z'), Wait(2)})});
    CADENCE_CHECK(!engine.IsRunning("toggle"), "Editing a running macro stops it before the change applies");
    CADENCE_CHECK(notifications.load() > 0, "Listener told about running changes");

    engine.Start("toggle", 1);
    CADENCE_CHECK(WaitFor([&] { return log.Count("key 90 up") == 1 && !engine.IsRunning("toggle"); }), "Manual single run");
    engine.SetEnabled(false);
}

CADENCE_TEST(MacroEngineRetriggerAndShutdown) {
    SharedLog log;
    {
        MacroEngine engine([&log] { return std::make_unique<SharedSink>(log); },
                           [] { return std::make_unique<RealClock>(); });
        Macro slow = EngineMacro("slow", KeyTrigger{'S', 0, TriggerMode::OnPress, false}, {Tap('S'), Wait(200)});
        Macro restart = EngineMacro("restart", KeyTrigger{'T', 0, TriggerMode::OnPress, false}, {Tap('T'), Wait(200)});
        restart.options.retrigger = RetriggerPolicy::Restart;
        Macro wheel = EngineMacro("wheel", MouseTrigger{MouseInput::WheelDown, 0, TriggerMode::Hold, false}, {Tap('W')});
        engine.SetMacros({slow, restart, wheel});
        engine.SetEnabled(true);

        engine.OnInput(KeyEv('S', true));
        engine.OnInput(KeyEv('S', false));
        CADENCE_CHECK(WaitFor([&] { return log.Count("key 83 down") == 1; }), "First press runs");
        engine.OnInput(KeyEv('S', true));
        engine.OnInput(KeyEv('S', false));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        CADENCE_CHECK(log.Count("key 83 down") == 1, "Ignore: a press while running does nothing");

        engine.OnInput(KeyEv('T', true));
        engine.OnInput(KeyEv('T', false));
        CADENCE_CHECK(WaitFor([&] { return log.Count("key 84 down") == 1; }), "Restart macro runs");
        engine.OnInput(KeyEv('T', true));
        engine.OnInput(KeyEv('T', false));
        CADENCE_CHECK(WaitFor([&] { return log.Count("key 84 down") == 2; }), "Restart: a press while running starts it over");

        engine.OnInput(InputEvent{InputDevice::Mouse, kWheelDown, true});
        engine.OnInput(InputEvent{InputDevice::Mouse, kWheelDown, false});
        CADENCE_CHECK(WaitFor([&] { return log.Count("key 87 up") == 1; }), "A wheel notch runs a Hold macro once");

        engine.Start("slow", 0);
        // Destroying the engine while a macro waits must stop and join it promptly
    }
    CADENCE_CHECK(log.Count("release-all") >= 4, "Every finished or stopped run released its input");
}

CADENCE_TEST(MacroEngineColorTrigger) {
    CADENCE_CHECK(SanitizeColorPollHz(30) == 30 && SanitizeColorPollHz(60) == 60 &&
                  SanitizeColorPollHz(120) == 120 && SanitizeColorPollHz(999) == 30,
                  "ColorTrigger pollHz sanitized to 30/60/120 Hz");
    CADENCE_CHECK(ColorDiffPercent(0xFF3B30, 0xFF3B30) == 0 && ColorDiffPercent(0x000000, 0xFFFFFF) == 100 &&
                  ColorDiffPercent(0x800000, 0x000000) == 50,
                  "ColorDiffPercent reports accurate channel difference percentage");
    CADENCE_CHECK(ColorWithinTolerance(0xFF3B30, 0xFF3B30, 0), "Exact color matches at 0% tolerance");
    CADENCE_CHECK(!ColorWithinTolerance(0xFE3B30, 0xFF3B30, 0), "1-unit channel diff fails at 0% tolerance");
    CADENCE_CHECK(ColorWithinTolerance(0xF04525, 0xFF3B30, 8), "Color within 8% (~20 channel units) matches");
    CADENCE_CHECK(!ColorWithinTolerance(0x803B30, 0xFF3B30, 10), "Large channel diff fails at 10% tolerance");
    CADENCE_CHECK(ColorWithinTolerance(0x000000, 0xFFFFFF, 100), "100% tolerance matches any color");

    // Verify MacroRunner resolves window-relative move & click actions against foreground client rect
    {
        FakeClock clock;
        FakeSink sink(clock);
        sink.fgRect = WindowRect{100, 200, 1000, 500};
        MouseMoveAction mv{};
        mv.mode           = MoveMode::Absolute;
        mv.x              = 1;
        mv.y              = 1;
        mv.windowRelative = true;
        mv.xPct           = 0.5;
        mv.yPct           = 0.25;
        MouseButtonAction clk{};
        clk.move           = MoveMode::Absolute;
        clk.x              = 2;
        clk.y              = 2;
        clk.windowRelative = true;
        clk.xPct           = 0.75;
        clk.yPct           = 0.50;
        MacroRunner runner(sink, clock, 42);
        std::stop_source ss;
        (void)runner.Run(MacroWith({Action{mv}, Action{clk}}), 1, ss.get_token());
        CADENCE_CHECK(Contains(sink.log, "abs 600,325") && Contains(sink.log, "abs 850,450"),
                      "Window-relative macro move and click resolve against foreground client rect");
    }

    class FakeScreenSampler final : public ScreenSampler {
    public:
        explicit FakeScreenSampler(std::atomic<uint32_t>& pixel) : m_pixel(pixel) {}
        std::optional<uint32_t> SampleRgb(const ColorSampleQuery&) override {
            return m_pixel.load(std::memory_order_acquire);
        }
    private:
        std::atomic<uint32_t>& m_pixel;
    };

    SharedLog log;
    std::atomic<uint32_t> pixel{0x000000};
    MacroEngine engine([&log] { return std::make_unique<SharedSink>(log); },
                       [] { return std::make_unique<RealClock>(); },
                       {},
                       [&pixel] { return std::make_unique<FakeScreenSampler>(pixel); });

    ColorTrigger matchOnce{};
    matchOnce.rgb         = 0xFF3B30;
    matchOnce.tolerance   = 5;
    matchOnce.whenMatches = true;
    matchOnce.once        = true;

    ColorTrigger differOnce{};
    differOnce.rgb         = 0x000000;
    differOnce.tolerance   = 2;
    differOnce.whenMatches = false;
    differOnce.once        = true;

    engine.SetMacros({
        EngineMacro("on_red", matchOnce, {Tap('A')}),
        EngineMacro("not_black", differOnce, {Tap('B')}),
    });
    engine.SetEnabled(true);

    // Initially black (0x000000): neither on_red nor not_black should fire
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    CADENCE_CHECK(log.Count("key 65 up") == 0 && log.Count("key 66 up") == 0, "Neither color trigger fires before change");

    // Suspend while changing to red: nothing should fire while Cadence has focus
    engine.SetInputSuspended(true);
    pixel.store(0xFF3B30, std::memory_order_release);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    CADENCE_CHECK(log.Count("key 65 up") == 0 && log.Count("key 66 up") == 0, "Suspended color watcher fires nothing");

    // Resume: both on_red (matches red) and not_black (differs from black) fire exactly once
    engine.SetInputSuspended(false);
    CADENCE_CHECK(WaitFor([&] { return log.Count("key 65 up") == 1 && log.Count("key 66 up") == 1; }),
                  "Match and Differ color triggers fire once when condition becomes true");

    // Staying red must NOT refire while once == true
    std::this_thread::sleep_for(std::chrono::milliseconds(90));
    CADENCE_CHECK(log.Count("key 65 up") == 1 && log.Count("key 66 up") == 1, "Once-per-change does not refire while steady");

    // Return to black, wait for watcher to observe reset, then go red again -> fires a second time
    pixel.store(0x000000, std::memory_order_release);
    std::this_thread::sleep_for(std::chrono::milliseconds(90));
    pixel.store(0xF83B30, std::memory_order_release); // within 5% tolerance of 0xFF3B30
    CADENCE_CHECK(WaitFor([&] { return log.Count("key 65 up") == 2 && log.Count("key 66 up") == 2; }),
                  "Leaving and re-entering target color within tolerance fires again");

    engine.SetEnabled(false);
}
