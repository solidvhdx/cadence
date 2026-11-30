#include "core/MacroEdit.hpp"

#include "core/MacroEngine.hpp"

#include <algorithm>
#include <cstdlib>
#include <iterator>
#include <unordered_map>

namespace cadence::macro {

namespace {

void FlattenInto(const std::vector<Action>& list, ActionPath& prefix, int depth, std::vector<ActionRow>& out) {
    for (size_t i = 0; i < list.size(); ++i) {
        prefix.push_back(i);
        out.push_back(ActionRow{prefix, depth});
        if (const auto* g = std::get_if<GroupAction>(&list[i].data); g && depth < kMaxGroupDepth) {
            FlattenInto(g->actions, prefix, depth + 1, out);
        }
        prefix.pop_back();
    }
}

// The list that holds the children of the group at `prefix` (the macro's own list for an empty prefix)
std::vector<Action>* ListAt(std::vector<Action>& actions, std::span<const size_t> prefix) noexcept {
    std::vector<Action>* list = &actions;
    for (const size_t idx : prefix) {
        if (idx >= list->size()) return nullptr;
        auto* g = std::get_if<GroupAction>(&(*list)[idx].data);
        if (!g) return nullptr;
        list = &g->actions;
    }
    return list;
}

bool IsAncestor(const ActionPath& a, const ActionPath& b) noexcept {
    return a.size() < b.size() && std::equal(a.begin(), a.end(), b.begin());
}

ActionPath Parent(const ActionPath& p) {
    return ActionPath(p.begin(), p.end() - 1);
}

std::vector<ActionPath> Run(const ActionPath& prefix, size_t start, size_t count) {
    std::vector<ActionPath> out;
    out.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        ActionPath p = prefix;
        p.push_back(start + i);
        out.push_back(std::move(p));
    }
    return out;
}

bool Fits(const std::vector<Action>& actions) {
    return CountActions(actions) <= kMaxActionsPerMacro && GroupDepth(actions) <= kMaxGroupDepth;
}

// Inserts into the list at `prefix` before index `at`; the working copy is committed only if it stays in limits
std::optional<std::vector<ActionPath>> InsertAt(std::vector<Action>& actions, std::vector<Action> work, const ActionPath& prefix,
                                                size_t at, std::vector<Action> items) {
    auto* list = ListAt(work, prefix);
    if (!list || at > list->size() || items.empty()) return std::nullopt;
    const size_t n = items.size();
    list->insert(list->begin() + static_cast<std::ptrdiff_t>(at), std::make_move_iterator(items.begin()),
                 std::make_move_iterator(items.end()));
    if (!Fits(work)) return std::nullopt;
    actions = std::move(work);
    return Run(prefix, at, n);
}

std::optional<double> ListMs(const std::vector<Action>& list, int depth) {
    if (depth > kMaxGroupDepth) return 0.0;
    double total = 0.0;
    for (const auto& action : list) {
        if (const auto* w = std::get_if<WaitAction>(&action.data)) {
            total += (static_cast<double>(w->minMs) + static_cast<double>(std::max(w->minMs, w->maxMs))) / 2.0;
        } else if (const auto* k = std::get_if<KeyAction>(&action.data)) {
            if (k->mode == PressMode::Press) total += k->holdMs;
        } else if (const auto* b = std::get_if<MouseButtonAction>(&action.data)) {
            if (b->mode == PressMode::Press) total += b->holdMs;
        } else if (const auto* m = std::get_if<MouseMoveAction>(&action.data)) {
            total += m->durationMs;
        } else if (const auto* g = std::get_if<GroupAction>(&action.data)) {
            if (g->repeat == 0) return std::nullopt;
            const auto inner = ListMs(g->actions, depth + 1);
            if (!inner) return std::nullopt;
            total += *inner * static_cast<double>(g->repeat);
        }
    }
    return total;
}

std::optional<MouseButtonId> ButtonFromCode(uint16_t code) noexcept {
    switch (code) {
        case kMouseLeft:   return MouseButtonId::Left;
        case kMouseRight:  return MouseButtonId::Right;
        case kMouseMiddle: return MouseButtonId::Middle;
        case kMouseX1:     return MouseButtonId::X1;
        case kMouseX2:     return MouseButtonId::X2;
        default:           return std::nullopt;
    }
}

// Milliseconds from a to b on a clock that may wrap; going backwards counts as no time
uint32_t Elapsed(uint32_t from, uint32_t to) noexcept {
    const uint32_t d = to - from;
    return d >= 0x80000000u ? 0u : d;
}

} // namespace

std::vector<ActionRow> FlattenActions(const std::vector<Action>& actions) {
    std::vector<ActionRow> rows;
    rows.reserve(actions.size());
    ActionPath prefix;
    FlattenInto(actions, prefix, 0, rows);
    return rows;
}

Action* ActionAt(std::vector<Action>& actions, std::span<const size_t> path) noexcept {
    if (path.empty()) return nullptr;
    auto* list = ListAt(actions, path.first(path.size() - 1));
    if (!list || path.back() >= list->size()) return nullptr;
    return &(*list)[path.back()];
}

const Action* ActionAt(const std::vector<Action>& actions, std::span<const size_t> path) noexcept {
    return ActionAt(const_cast<std::vector<Action>&>(actions), path);
}

std::vector<ActionPath> TopLevelSelection(const std::vector<Action>& actions, std::vector<ActionPath> selection) {
    std::sort(selection.begin(), selection.end());
    selection.erase(std::unique(selection.begin(), selection.end()), selection.end());
    std::vector<ActionPath> kept;
    for (auto& p : selection) {
        if (!ActionAt(actions, p)) continue;
        // Sorted, a group comes right before everything inside it: only the last kept path can contain p
        if (!kept.empty() && IsAncestor(kept.back(), p)) continue;
        kept.push_back(std::move(p));
    }
    return kept;
}

bool IsSiblingBlock(const std::vector<ActionPath>& topLevel) noexcept {
    if (topLevel.empty()) return false;
    const ActionPath& first = topLevel.front();
    for (size_t i = 0; i < topLevel.size(); ++i) {
        const ActionPath& p = topLevel[i];
        if (p.size() != first.size() || !std::equal(first.begin(), first.end() - 1, p.begin())) return false;
        if (p.back() != first.back() + i) return false;
    }
    return true;
}

std::optional<std::vector<ActionPath>> InsertActions(std::vector<Action>& actions, const std::vector<ActionPath>& selection,
                                                     std::vector<Action> items) {
    const auto top = TopLevelSelection(actions, selection);
    if (top.empty()) return InsertAt(actions, actions, {}, actions.size(), std::move(items));
    const ActionPath& last = top.back();
    const auto* group = std::get_if<GroupAction>(&ActionAt(actions, last)->data);
    if (top.size() == 1 && group && group->actions.empty()) {
        return InsertAt(actions, actions, last, 0, std::move(items)); // fill the selected empty group
    }
    return InsertAt(actions, actions, Parent(last), last.back() + 1, std::move(items));
}

std::optional<std::vector<ActionPath>> DeleteActions(std::vector<Action>& actions, const std::vector<ActionPath>& selection) {
    const auto top = TopLevelSelection(actions, selection);
    if (top.empty()) return std::nullopt;
    auto work = actions;
    // From the end, so removing one never shifts the position of the next
    for (auto it = top.rbegin(); it != top.rend(); ++it) {
        auto* list = ListAt(work, Parent(*it));
        list->erase(list->begin() + static_cast<std::ptrdiff_t>(it->back()));
    }
    // Select what now sits where the first removed action was, else the group it was in
    const ActionPath prefix = Parent(top.front());
    const auto* list = ListAt(work, prefix);
    std::vector<ActionPath> next;
    if (list && !list->empty()) {
        ActionPath p = prefix;
        p.push_back(std::min(top.front().back(), list->size() - 1));
        next.push_back(std::move(p));
    } else if (!prefix.empty()) {
        next.push_back(prefix);
    }
    actions = std::move(work);
    return next;
}

std::optional<std::vector<ActionPath>> MoveActions(std::vector<Action>& actions, const std::vector<ActionPath>& selection, bool up) {
    const auto top = TopLevelSelection(actions, selection);
    if (!IsSiblingBlock(top)) return std::nullopt;
    auto work = actions;
    const ActionPath prefix = Parent(top.front());
    auto* list = ListAt(work, prefix);
    const size_t a = top.front().back();
    const size_t b = top.back().back();
    const size_t n = b - a + 1;
    const auto begin = [&](size_t i) { return list->begin() + static_cast<std::ptrdiff_t>(i); };

    std::vector<ActionPath> next;
    if (up && a > 0) {
        std::rotate(begin(a - 1), begin(a), begin(b + 1));
        next = Run(prefix, a - 1, n);
    } else if (!up && b + 1 < list->size()) {
        std::rotate(begin(a), begin(b + 1), begin(b + 2));
        next = Run(prefix, a + 1, n);
    } else if (!prefix.empty()) {
        // Already at the edge of its group: step out of the group, before or after it
        const ActionPath grand = Parent(prefix);
        const size_t     g     = prefix.back();
        std::vector<Action> block(std::make_move_iterator(begin(a)), std::make_move_iterator(begin(b + 1)));
        list->erase(begin(a), begin(b + 1));
        auto* outer = ListAt(work, grand);
        const size_t at = up ? g : g + 1;
        outer->insert(outer->begin() + static_cast<std::ptrdiff_t>(at), std::make_move_iterator(block.begin()),
                      std::make_move_iterator(block.end()));
        next = Run(grand, at, n);
    } else {
        return std::nullopt;
    }
    actions = std::move(work);
    return next;
}

std::optional<std::vector<ActionPath>> GroupActions(std::vector<Action>& actions, const std::vector<ActionPath>& selection) {
    const auto top = TopLevelSelection(actions, selection);
    if (!IsSiblingBlock(top)) return std::nullopt;
    auto work = actions;
    const ActionPath prefix = Parent(top.front());
    auto* list = ListAt(work, prefix);
    const auto first = list->begin() + static_cast<std::ptrdiff_t>(top.front().back());
    const auto last  = list->begin() + static_cast<std::ptrdiff_t>(top.back().back() + 1);
    GroupAction group;
    group.repeat = 1; // grouping alone changes nothing about how the macro runs
    group.actions.assign(std::make_move_iterator(first), std::make_move_iterator(last));
    const auto pos = list->erase(first, last);
    list->insert(pos, Action{std::move(group)});
    if (!Fits(work)) return std::nullopt;
    actions = std::move(work);
    return std::vector<ActionPath>{top.front()};
}

std::optional<std::vector<ActionPath>> UngroupAction(std::vector<Action>& actions, const std::vector<ActionPath>& selection) {
    const auto top = TopLevelSelection(actions, selection);
    if (top.size() != 1) return std::nullopt;
    auto work = actions;
    auto* group = std::get_if<GroupAction>(&ActionAt(work, top.front())->data);
    if (!group) return std::nullopt;
    std::vector<Action> children = std::move(group->actions);
    const ActionPath prefix = Parent(top.front());
    const size_t     at     = top.front().back();
    auto* list = ListAt(work, prefix);
    list->erase(list->begin() + static_cast<std::ptrdiff_t>(at));
    const size_t n = children.size();
    list->insert(list->begin() + static_cast<std::ptrdiff_t>(at), std::make_move_iterator(children.begin()),
                 std::make_move_iterator(children.end()));
    std::vector<ActionPath> next = Run(prefix, at, n);
    if (n == 0 && at < list->size()) next = Run(prefix, at, 1);
    actions = std::move(work);
    return next;
}

std::optional<std::vector<ActionPath>> DuplicateActions(std::vector<Action>& actions, const std::vector<ActionPath>& selection) {
    const auto top = TopLevelSelection(actions, selection);
    if (top.empty()) return std::nullopt;
    auto copies = CopyActions(actions, top);
    const ActionPath& last = top.back();
    return InsertAt(actions, actions, Parent(last), last.back() + 1, std::move(copies));
}

std::vector<Action> CopyActions(const std::vector<Action>& actions, const std::vector<ActionPath>& selection) {
    std::vector<Action> out;
    for (const auto& p : TopLevelSelection(actions, selection)) out.push_back(*ActionAt(actions, p));
    return out;
}

std::optional<double> EstimateRunMs(const Macro& macro) {
    const auto ms = ListMs(macro.actions, 0);
    if (!ms) return std::nullopt;
    return *ms / std::clamp(macro.options.speed, kMinSpeed, kMaxSpeed);
}

std::vector<Action> BuildRecording(std::span<const RecordedEvent> events, const RecordOptions& options) {
    const size_t n = events.size();

    // Pair every press with its release. Releases of keys held before the start and presses that
    // were never released take no part.
    std::vector<bool>   use(n, true);
    std::vector<size_t> partner(n, n);
    std::unordered_map<uint32_t, size_t> open;
    for (size_t i = 0; i < n; ++i) {
        const auto& e = events[i];
        if (e.kind == RecordedKind::Move) {
            use[i] = options.mouseMoves;
            continue;
        }
        if (e.kind == RecordedKind::Wheel) continue;
        if (e.kind == RecordedKind::Button && !ButtonFromCode(e.code)) {
            use[i] = false;
            continue;
        }
        if (e.kind == RecordedKind::Key && (e.code == 0 || e.code > 254)) {
            use[i] = false;
            continue;
        }
        const uint32_t key = (static_cast<uint32_t>(e.kind) << 16) | e.code;
        if (e.down) {
            if (open.contains(key)) {
                use[i] = false; // a second press without a release in between (key repeat)
            } else {
                open.emplace(key, i);
            }
        } else if (const auto it = open.find(key); it != open.end()) {
            partner[it->second] = i;
            partner[i]          = it->second;
            open.erase(it);
        } else {
            use[i] = false;
        }
    }
    for (const auto& entry : open) use[entry.second] = false;

    std::vector<Action> out;
    std::vector<bool>   done(n, false);
    bool     haveTime = false;
    uint32_t lastTime = 0;
    bool     havePos  = false;
    int32_t  lastX = 0, lastY = 0;

    const auto waitUntil = [&](uint32_t t) {
        if (haveTime && options.waits) {
            const uint32_t d = std::min(Elapsed(lastTime, t), kMaxWaitMs);
            if (d > 0) out.push_back(Action{WaitAction{d, d}});
        }
        haveTime = true;
        lastTime = t;
    };
    const auto near = [](const RecordedEvent& a, const RecordedEvent& b) {
        return std::abs(static_cast<int64_t>(a.x) - b.x) <= 3 && std::abs(static_cast<int64_t>(a.y) - b.y) <= 3;
    };
    const auto clampXY = [](int32_t v) { return std::clamp(v, -kMaxCoordinate, kMaxCoordinate); };

    for (size_t i = 0; i < n && out.size() < kMaxActionsPerMacro; ++i) {
        if (!use[i] || done[i]) continue;
        const auto& e = events[i];
        switch (e.kind) {
            case RecordedKind::Move: {
                if (havePos && e.x == lastX && e.y == lastY) break;
                waitUntil(e.timeMs);
                out.push_back(Action{MouseMoveAction{MoveMode::Absolute, clampXY(e.x), clampXY(e.y), 0}});
                havePos = true;
                lastX = e.x;
                lastY = e.y;
                break;
            }
            case RecordedKind::Wheel: {
                waitUntil(e.timeMs);
                if (options.clickPositions && (!havePos || e.x != lastX || e.y != lastY)) {
                    out.push_back(Action{MouseMoveAction{MoveMode::Absolute, clampXY(e.x), clampXY(e.y), 0}});
                    havePos = true;
                    lastX = e.x;
                    lastY = e.y;
                }
                const bool forward    = (e.code == kWheelUp || e.code == kWheelRight);
                const bool horizontal = (e.code == kWheelLeft || e.code == kWheelRight);
                if (e.code >= kWheelUp && e.code <= kWheelRight) {
                    out.push_back(Action{MouseWheelAction{forward ? 120 : -120, horizontal}});
                }
                break;
            }
            case RecordedKind::Key:
            case RecordedKind::Button: {
                const bool isKey = (e.kind == RecordedKind::Key);
                PressMode  mode  = e.down ? PressMode::Down : PressMode::Up;
                uint32_t   hold  = 0;
                waitUntil(e.timeMs);
                if (e.down) {
                    // One press when nothing else happened before the release (and a click did not drag)
                    const size_t j = partner[i];
                    bool alone = !isKey && options.clickPositions ? near(e, events[j]) : true;
                    for (size_t k = i + 1; alone && k < j; ++k) {
                        if (use[k] && !done[k]) alone = false;
                    }
                    if (alone) {
                        mode    = PressMode::Press;
                        hold    = std::min(Elapsed(e.timeMs, events[j].timeMs), kMaxHoldMs);
                        done[j] = true;
                    }
                }
                if (isKey) {
                    out.push_back(Action{KeyAction{e.code, mode, 0, hold, true}});
                } else {
                    MouseButtonAction b;
                    b.button = *ButtonFromCode(e.code);
                    b.mode   = mode;
                    b.holdMs = hold;
                    if (options.clickPositions) {
                        b.move = MoveMode::Absolute;
                        b.x    = clampXY(e.x);
                        b.y    = clampXY(e.y);
                        havePos = true;
                        lastX = e.x;
                        lastY = e.y;
                    }
                    out.push_back(Action{b});
                }
                if (mode == PressMode::Press) lastTime = events[partner[i]].timeMs; // the next wait starts at the release
                break;
            }
        }
    }
    if (out.size() > kMaxActionsPerMacro) out.resize(kMaxActionsPerMacro);
    return out;
}

} // namespace cadence::macro
