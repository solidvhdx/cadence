// Macro editor logic: action paths inside groups, the list edits and turning recorded input into actions.

#include "TestHarness.hpp"

#include "core/MacroEdit.hpp"
#include "core/MacroEngine.hpp"

#include <string>
#include <vector>

using namespace cadence::macro;

namespace {

Action K(uint16_t vk) { return Action{KeyAction{vk, PressMode::Press, 0, 0, true}}; }
Action W(uint32_t ms) { return Action{WaitAction{ms, ms}}; }
Action G(uint32_t repeat, std::vector<Action> inner) { return Action{GroupAction{repeat, std::move(inner)}}; }

uint16_t VkOf(const std::vector<Action>& list, ActionPath path) {
    const Action* a = ActionAt(list, path);
    const auto* k = a ? std::get_if<KeyAction>(&a->data) : nullptr;
    return k ? k->vk : 0;
}

// Keys of a flat list as a string, groups as [..], e.g. "AB[CD]E"
std::string Shape(const std::vector<Action>& list) {
    std::string s;
    for (const auto& a : list) {
        if (const auto* k = std::get_if<KeyAction>(&a.data)) s += static_cast<char>(k->vk);
        else if (const auto* g = std::get_if<GroupAction>(&a.data)) s += "[" + Shape(g->actions) + "]";
        else s += ".";
    }
    return s;
}

// A, B, [C, D], E
std::vector<Action> Sample() { return {K('A'), K('B'), G(2, {K('C'), K('D')}), K('E')}; }

RecordedEvent Key(uint16_t vk, bool down, uint32_t t) { return RecordedEvent{RecordedKind::Key, vk, down, 0, 0, t}; }
RecordedEvent Btn(uint16_t code, bool down, int32_t x, int32_t y, uint32_t t) {
    return RecordedEvent{RecordedKind::Button, code, down, x, y, t};
}

} // namespace

CADENCE_TEST(MacroEditPathsAndSelection) {
    const auto list = Sample();
    const auto rows = FlattenActions(list);
    CADENCE_REQUIRE(rows.size() == 6, "Group and its two actions are all rows");
    CADENCE_CHECK(rows[2].path == ActionPath{2} && rows[2].depth == 0, "Group row");
    CADENCE_CHECK(rows[3].path == (ActionPath{2, 0}) && rows[3].depth == 1, "First action inside the group is indented");
    CADENCE_CHECK(rows[5].path == ActionPath{3}, "Action after the group");
    CADENCE_CHECK(VkOf(list, {2, 1}) == 'D' && ActionAt(list, ActionPath{2, 2}) == nullptr && ActionAt(list, ActionPath{0, 0}) == nullptr,
                  "Paths resolve, invalid ones give nothing");

    const auto top = TopLevelSelection(list, {{3}, {2, 0}, {2}, {9}, {2}});
    CADENCE_CHECK(top == (std::vector<ActionPath>{{2}, {3}}), "Children of a selected group and invalid paths drop out, order is display order");
    CADENCE_CHECK(IsSiblingBlock(top), "Group and the next action are neighbours");
    CADENCE_CHECK(!IsSiblingBlock(TopLevelSelection(list, {{0}, {2}})), "A gap is not a block");
    CADENCE_CHECK(!IsSiblingBlock(TopLevelSelection(list, {{1}, {2, 0}})), "Different lists are not a block");
}

CADENCE_TEST(MacroEditInsertAndDelete) {
    auto list = Sample();
    auto sel = InsertActions(list, {{1}}, {K('X')});
    CADENCE_CHECK(sel && *sel == std::vector<ActionPath>{{2}} && Shape(list) == "ABX[CD]E", "Inserted after the selection");
    sel = InsertActions(list, {{3, 1}}, {K('Y'), K('Z')});
    CADENCE_CHECK(sel && *sel == (std::vector<ActionPath>{{3, 2}, {3, 3}}) && Shape(list) == "ABX[CDYZ]E", "Inserted inside the group after the selected child");
    sel = InsertActions(list, {}, {K('Q')});
    CADENCE_CHECK(sel && Shape(list) == "ABX[CDYZ]EQ", "Nothing selected: at the end");

    std::vector<Action> withEmpty{K('A'), G(1, {})};
    sel = InsertActions(withEmpty, {{1}}, {K('B')});
    CADENCE_CHECK(sel && *sel == (std::vector<ActionPath>{{1, 0}}) && Shape(withEmpty) == "A[B]", "Selected empty group gets filled");
    sel = InsertActions(withEmpty, {{1}}, {K('C')});
    CADENCE_CHECK(Shape(withEmpty) == "A[B]C", "A group with actions gets the new one after it");

    list = Sample();
    sel = DeleteActions(list, {{1}, {2}});
    CADENCE_CHECK(sel && Shape(list) == "AE" && *sel == std::vector<ActionPath>{{1}}, "Group deleted with its actions, next action selected");
    list = Sample();
    sel = DeleteActions(list, {{2, 0}, {2, 1}});
    CADENCE_CHECK(sel && Shape(list) == "AB[]E" && *sel == std::vector<ActionPath>{{2}}, "Emptied group gets selected");
    list = Sample();
    sel = DeleteActions(list, {{3}});
    CADENCE_CHECK(sel && Shape(list) == "AB[CD]" && *sel == std::vector<ActionPath>{{2}}, "Deleting the last selects the new last");
    CADENCE_CHECK(!DeleteActions(list, {{7}}), "Nothing valid selected: no change");
}

CADENCE_TEST(MacroEditMoveGroupDuplicate) {
    auto list = Sample();
    auto sel = MoveActions(list, {{1}}, true);
    CADENCE_CHECK(sel && Shape(list) == "BA[CD]E" && *sel == std::vector<ActionPath>{{0}}, "Moved up one");
    CADENCE_CHECK(!MoveActions(list, {{0}}, true) && Shape(list) == "BA[CD]E", "First action cannot move further up");
    sel = MoveActions(list, {{1}}, false);
    CADENCE_CHECK(sel && Shape(list) == "B[CD]AE" && *sel == std::vector<ActionPath>{{2}}, "Moving down steps over a whole group");

    list = Sample();
    sel = MoveActions(list, {{2, 0}}, true);
    CADENCE_CHECK(sel && Shape(list) == "ABC[D]E" && *sel == std::vector<ActionPath>{{2}}, "First in a group moves up out of it");
    sel = MoveActions(list, {{3, 0}}, false);
    CADENCE_CHECK(sel && Shape(list) == "ABC[]DE" && *sel == std::vector<ActionPath>{{4}}, "Last in a group moves down out of it");
    list = Sample();
    sel = MoveActions(list, {{0}, {1}}, false);
    CADENCE_CHECK(sel && Shape(list) == "[CD]ABE" && *sel == (std::vector<ActionPath>{{1}, {2}}), "A block moves together");
    CADENCE_CHECK(!MoveActions(list, {{0}, {2}}, true), "A selection with a gap does not move");

    list = Sample();
    sel = GroupActions(list, {{0}, {1}});
    CADENCE_CHECK(sel && Shape(list) == "[AB][CD]E" && *sel == std::vector<ActionPath>{{0}}, "Two actions grouped");
    const auto* g = std::get_if<GroupAction>(&list[0].data);
    CADENCE_CHECK(g && g->repeat == 1, "A new group runs once, so grouping changes nothing");
    sel = UngroupAction(list, {{1}});
    CADENCE_CHECK(sel && Shape(list) == "[AB]CDE" && *sel == (std::vector<ActionPath>{{1}, {2}}), "Ungroup puts the actions back in place");
    CADENCE_CHECK(!UngroupAction(list, {{3}}), "Only a group can be ungrouped");

    list = Sample();
    sel = DuplicateActions(list, {{2}});
    CADENCE_CHECK(sel && Shape(list) == "AB[CD][CD]E" && *sel == std::vector<ActionPath>{{3}}, "Duplicate goes right after");
    const auto copied = CopyActions(list, {{0}, {3}, {3, 1}});
    CADENCE_CHECK(Shape(copied) == "A[CD]", "Copy takes each selected action once");

    // Limits: nesting deeper than allowed and more actions than allowed are refused without changes
    std::vector<Action> deep{K('A')};
    for (int i = 0; i < kMaxGroupDepth; ++i) {
        auto r = GroupActions(deep, {{0}});
        CADENCE_REQUIRE(r.has_value(), "Grouping up to the depth limit works");
    }
    const std::string before = Shape(deep);
    CADENCE_CHECK(!GroupActions(deep, {{0}}) && Shape(deep) == before, "One level too deep is refused");
    std::vector<Action> many(kMaxActionsPerMacro - 1, W(1));
    CADENCE_CHECK(InsertActions(many, {}, {W(2)}).has_value() && many.size() == kMaxActionsPerMacro, "Up to the action limit");
    CADENCE_CHECK(!DuplicateActions(many, {{0}}) && many.size() == kMaxActionsPerMacro, "Past the action limit is refused");
}

CADENCE_TEST(MacroEditEstimate) {
    Macro m;
    m.actions = {W(100), Action{KeyAction{'A', PressMode::Press, 0, 50, true}}, G(3, {W(10), Action{MouseMoveAction{MoveMode::Absolute, 0, 0, 20}}}),
                 Action{WaitAction{100, 300}}};
    auto ms = EstimateRunMs(m);
    CADENCE_CHECK(ms && *ms == 100 + 50 + 3 * 30 + 200, "Waits, holds, glides and repeats add up");
    m.options.speed = 2.0;
    ms = EstimateRunMs(m);
    CADENCE_CHECK(ms && *ms == (100 + 50 + 90 + 200) / 2.0, "Speed divides the time");
    m.actions.push_back(G(0, {W(5)}));
    CADENCE_CHECK(!EstimateRunMs(m), "A group repeating until stopped has no end");
}

CADENCE_TEST(MacroRecordBuild) {
    // Tap A, hold Shift while tapping B, wait, then a click
    const std::vector<RecordedEvent> ev{
        Key('A', true, 1000), Key('A', false, 1080),
        Key(0x10, true, 1200), Key('B', true, 1250), Key('B', false, 1300), Key(0x10, false, 1400),
        Btn(kMouseLeft, true, 500, 400, 2000), Btn(kMouseLeft, false, 501, 400, 2060),
    };
    auto a = BuildRecording(ev, RecordOptions{});
    CADENCE_REQUIRE(a.size() == 9, "Press, wait, down, wait, press, wait, up, wait, click");
    const auto* tapA = std::get_if<KeyAction>(&a[0].data);
    CADENCE_CHECK(tapA && tapA->vk == 'A' && tapA->mode == PressMode::Press && tapA->holdMs == 80, "Tap becomes one press with its hold time");
    const auto* w1 = std::get_if<WaitAction>(&a[1].data);
    CADENCE_CHECK(w1 && w1->minMs == 120 && w1->maxMs == 120, "Wait counts from the release");
    const auto* shiftDown = std::get_if<KeyAction>(&a[2].data);
    CADENCE_CHECK(shiftDown && shiftDown->vk == 0x10 && shiftDown->mode == PressMode::Down, "A key held across others stays down / up");
    const auto* tapB = std::get_if<KeyAction>(&a[4].data);
    CADENCE_CHECK(tapB && tapB->vk == 'B' && tapB->mode == PressMode::Press && tapB->holdMs == 50, "Inner tap is one press");
    const auto* shiftUp = std::get_if<KeyAction>(&a[6].data);
    CADENCE_CHECK(shiftUp && shiftUp->mode == PressMode::Up, "Shift released");
    const auto* click = std::get_if<MouseButtonAction>(&a[8].data);
    CADENCE_CHECK(click && click->mode == PressMode::Press && click->move == MoveMode::Absolute && click->x == 500 && click->y == 400 &&
                      click->holdMs == 60, "Click at its position, a 1 px wobble is still a click");

    RecordOptions plain;
    plain.waits          = false;
    plain.clickPositions = false;
    a = BuildRecording(ev, plain);
    CADENCE_CHECK(a.size() == 5, "Without waits only the inputs remain");
    click = std::get_if<MouseButtonAction>(&a.back().data);
    CADENCE_CHECK(click && click->move == MoveMode::None, "Without positions the click happens wherever the cursor is");

    // Drag: down here, up there
    const std::vector<RecordedEvent> drag{Btn(kMouseLeft, true, 10, 10, 0), Btn(kMouseLeft, false, 300, 200, 400)};
    a = BuildRecording(drag, RecordOptions{});
    const auto* d0 = std::get_if<MouseButtonAction>(&a.front().data);
    const auto* d1 = std::get_if<MouseButtonAction>(&a.back().data);
    CADENCE_CHECK(a.size() == 3 && d0 && d0->mode == PressMode::Down && d1 && d1->mode == PressMode::Up && d1->x == 300 && d1->y == 200,
                  "A drag is down at the start, up at the end");

    // Ctrl+F10 started and stopped the recording: Ctrl / F10 releases at the start and the Ctrl press at the end vanish
    const std::vector<RecordedEvent> hotkeys{
        Key(0x11, false, 0), Key(0x79, false, 5), Key('W', true, 100), Key('W', true, 130), Key('W', false, 300), Key(0x11, true, 900),
    };
    a = BuildRecording(hotkeys, RecordOptions{});
    CADENCE_REQUIRE(a.size() == 1, "Only W remains, key repeat ignored");
    const auto* w = std::get_if<KeyAction>(&a[0].data);
    CADENCE_CHECK(w && w->vk == 'W' && w->mode == PressMode::Press && w->holdMs == 200, "Held W is one long press");

    // Scrolling and mouse movement
    const std::vector<RecordedEvent> mouse{
        RecordedEvent{RecordedKind::Move, 0, true, 5, 5, 0}, RecordedEvent{RecordedKind::Move, 0, true, 5, 5, 10},
        RecordedEvent{RecordedKind::Move, 0, true, 9, 7, 20}, RecordedEvent{RecordedKind::Wheel, kWheelDown, true, 9, 7, 30},
        RecordedEvent{RecordedKind::Wheel, kWheelRight, true, 50, 50, 40},
    };
    RecordOptions moves;
    moves.mouseMoves = true;
    a = BuildRecording(mouse, moves);
    size_t moveCount = 0, wheelCount = 0;
    for (const auto& act : a) {
        if (std::holds_alternative<MouseMoveAction>(act.data)) ++moveCount;
        if (const auto* wh = std::get_if<MouseWheelAction>(&act.data)) {
            ++wheelCount;
            CADENCE_CHECK(wheelCount == 1 ? (wh->delta == -120 && !wh->horizontal) : (wh->delta == 120 && wh->horizontal),
                          "Wheel direction and axis");
        }
    }
    CADENCE_CHECK(moveCount == 3 && wheelCount == 2, "Repeated positions are skipped, the second scroll moves there first");
    a = BuildRecording(mouse, RecordOptions{});
    moveCount = 0;
    for (const auto& act : a) moveCount += std::holds_alternative<MouseMoveAction>(act.data) ? 1 : 0;
    CADENCE_CHECK(moveCount == 2, "Without movement only the scroll positions are kept");

    // The clock wrapping around and going backwards never produces huge waits
    const std::vector<RecordedEvent> wrap{Key('A', true, 0xFFFFFFF0u), Key('A', false, 0x00000010u), Key('B', true, 5), Key('B', false, 6)};
    a = BuildRecording(wrap, RecordOptions{});
    const auto* wa = std::get_if<KeyAction>(&a[0].data);
    CADENCE_CHECK(wa && wa->holdMs == 32 && a.size() == 2, "Hold measured across the wrap, backwards step adds no wait");
}
