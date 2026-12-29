/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "auto-keymap.hpp"
#include <utility>
#if TD_HAVE_AUTO_KEYMAP
#include "ebpf/unicode-table.h"
#include <wayland-client.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <xkbcommon/xkbcommon.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <poll.h>
#include <regex>
#include <sys/stat.h>
#include <tuple>
#include <unistd.h>

namespace td {
namespace {
constexpr unsigned selector = 32U | 128U, shift = 1U, locks = 2U | 16U;
constexpr unsigned wireLimit = 767U;
constexpr size_t maxKeymapSize = 1U << 20;
constexpr std::array masks{0U, 1U, 32U, 33U, 128U, 129U, 160U, 161U};
constexpr std::array rare{421U, 423U, 432U, 184U, 185U, 186U, 187U, 188U, 189U, 120U, 204U};
constexpr std::array modifiers{29U, 42U, 54U, 56U, 58U, 69U, 97U, 100U, 125U, 126U};
#include "auto-keymap-data.inc"

using Clock = std::chrono::steady_clock;
struct Wayland {
    wl_display* display = nullptr;
    wl_registry* registry = nullptr;
    wl_seat* seat = nullptr;
    wl_keyboard* keyboard = nullptr;
    uint32_t seatCount = 0;
    std::string text;
    bool changed = false;
    ~Wayland() {
        if (keyboard)
            wl_keyboard_destroy(keyboard);
        if (seat)
            wl_seat_destroy(seat);
        if (registry)
            wl_registry_destroy(registry);
        if (display)
            wl_display_disconnect(display);
    }
};

void keymap(void* data, wl_keyboard*, uint32_t format, int fd, uint32_t size) {
    auto& state = *static_cast<Wayland*>(data);
    struct stat info{};
    if (format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && size > 0U && size <= maxKeymapSize &&
        fstat(fd, &info) == 0 && S_ISREG(info.st_mode) &&
        info.st_size >= static_cast<off_t>(size)) {
        std::string text(size, '\0');
        size_t read = 0;
        while (read < size) {
            const auto n = pread(fd, text.data() + read, size - read, static_cast<off_t>(read));
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                break;
            read += static_cast<size_t>(n);
        }
        if (read == size && text.back() == '\0' && text.find('\0') == size - 1U) {
            text.pop_back();
            if (text != state.text) {
                state.text = std::move(text);
                state.changed = true;
            }
        }
    }
    close(fd);
}
const wl_keyboard_listener keyboardListener{
    .keymap = keymap,
    .enter = [](void*, wl_keyboard*, uint32_t, wl_surface*, wl_array*) {},
    .leave = [](void*, wl_keyboard*, uint32_t, wl_surface*) {},
    .key = [](void*, wl_keyboard*, uint32_t, uint32_t, uint32_t, uint32_t) {},
    .modifiers = [](void*, wl_keyboard*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {},
    .repeat_info = nullptr
    // Bind seat v1: repeat_info and newer keyboard events cannot be sent.
};
const wl_seat_listener seatListener{
    .capabilities =
        [](void* data, wl_seat* seat, uint32_t capabilities) {
            auto& state = *static_cast<Wayland*>(data);
            if (!state.keyboard && (capabilities & WL_SEAT_CAPABILITY_KEYBOARD)) {
                state.keyboard = wl_seat_get_keyboard(seat);
                if (state.keyboard)
                    wl_keyboard_add_listener(state.keyboard, &keyboardListener, data);
            }
        },
    .name = nullptr};
const wl_registry_listener registryListener{
    .global =
        [](void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t) {
            if (std::string_view(interface) != wl_seat_interface.name)
                return;
            auto& state = *static_cast<Wayland*>(data);
            if (++state.seatCount != 1U)
                return;
            state.seat =
                static_cast<wl_seat*>(wl_registry_bind(registry, name, &wl_seat_interface, 1));
            if (state.seat)
                wl_seat_add_listener(state.seat, &seatListener, data);
        },
    .global_remove = [](void*, wl_registry*, uint32_t) {}};

bool roundtrip(wl_display* display, Clock::time_point deadline) {
    auto* callback = wl_display_sync(display);
    if (!callback)
        return false;
    bool done = false;
    static constexpr wl_callback_listener listener{
        .done = [](void* data, wl_callback*, uint32_t) { *static_cast<bool*>(data) = true; }};
    wl_callback_add_listener(callback, &listener, &done);
    while (!done && Clock::now() < deadline) {
        if (wl_display_prepare_read(display) != 0) {
            if (wl_display_dispatch_pending(display) < 0)
                break;
            continue;
        }
        const int flushed = wl_display_flush(display);
        if (flushed < 0 && errno != EAGAIN) {
            wl_display_cancel_read(display);
            break;
        }
        pollfd fd{wl_display_get_fd(display),
                  static_cast<short>(POLLIN | (flushed < 0 ? POLLOUT : 0)), 0};
        const auto left =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
        const int polled = poll(&fd, 1, static_cast<int>(std::max<int64_t>(0, left.count())));
        if (polled <= 0 || !(fd.revents & POLLIN)) {
            wl_display_cancel_read(display);
            if ((polled < 0 && errno == EINTR) || (polled > 0 && (fd.revents & POLLOUT)))
                continue;
            break;
        }
        if (wl_display_read_events(display) < 0 || wl_display_dispatch_pending(display) < 0)
            break;
    }
    wl_callback_destroy(callback);
    return done;
}

struct Block {
    size_t start, end;
    std::string_view body;
};
struct Key {
    unsigned code{};
    std::string name;
    std::optional<Block> block;
    std::vector<xkb_keysym_t> values;
    std::array<unsigned, 256> level{}, consumed{};
    unsigned affected{};
    int kind = -1;
};
struct Slot {
    unsigned kind, index, mask, level;
};
void set(xkb_state* state, unsigned mask) {
    xkb_state_update_mask(state, mask & ~locks, 0, mask & locks, 0, 0, 0);
}
std::string modName(unsigned mask) {
    constexpr std::array names{"Shift", "Lock", "Control", "Mod1", "Mod2", "Mod3", "Mod4", "Mod5"};
    std::string text;
    for (unsigned bit = 0; bit < names.size(); ++bit)
        if (mask & (1U << bit)) {
            if (!text.empty())
                text += '+';
            text += names[bit];
        }
    return text.empty() ? "none" : text;
}
const Position* position(unsigned code) {
    const auto it = std::ranges::find(tdPositions, code, &Position::code);
    return it == std::end(tdPositions) ? nullptr : it;
}
int distance(char home, unsigned code) {
    const auto* from = position(code);
    const auto it = std::ranges::find(tdPositions, home, &Position::label);
    const auto* to = it == std::end(tdPositions) ? nullptr : it;
    const int dx = (from ? from->x : 26) - (to ? to->x : 26);
    const int dy = (from ? from->y : 12) - (to ? to->y : 8);
    return dx * dx + dy * dy;
}
bool allowed(unsigned code) { return std::ranges::binary_search(tdAccepted, code); }
bool borrowed(unsigned code, const std::vector<xkb_keysym_t>& values) {
    if (std::ranges::find(rare, code) == rare.end() || values.empty())
        return false;
    return std::ranges::all_of(values, [](auto s) {
        return (s >= XKB_KEY_XF86Launch0 && s <= XKB_KEY_XF86LaunchF) || s == XKB_KEY_XF86Word ||
               s == XKB_KEY_XF86Excel || s == XKB_KEY_XF86SpellCheck || s == XKB_KEY_F19;
    });
}
} // namespace

struct WaylandKeymapMonitor::State : Wayland {};

WaylandKeymapMonitor::WaylandKeymapMonitor() = default;
WaylandKeymapMonitor::~WaylandKeymapMonitor() = default;

bool WaylandKeymapMonitor::start() {
    stop();
    // Never take ownership of an inherited Wayland connection.
    if (std::getenv("WAYLAND_SOCKET") || !std::getenv("WAYLAND_DISPLAY"))
        return false;
    auto state = std::make_unique<State>();
    state->display = wl_display_connect(nullptr);
    if (!state->display)
        return false;
    state->registry = wl_display_get_registry(state->display);
    if (!state->registry)
        return false;
    wl_registry_add_listener(state->registry, &registryListener, state.get());
    const auto deadline = Clock::now() + std::chrono::milliseconds(600);
    // Enumerate the seat, then wait for keyboard capability and keymap.
    for (int i = 0; i < 3; ++i)
        if (!roundtrip(state->display, deadline))
            return false;
    if (state->seatCount != 1U || !state->keyboard)
        return false;
    state_ = std::move(state);
    return true;
}

void WaylandKeymapMonitor::stop() {
    state_.reset();
}

int WaylandKeymapMonitor::fd() const {
    return state_ ? wl_display_get_fd(state_->display) : -1;
}

bool WaylandKeymapMonitor::dispatch() {
    if (!state_)
        return false;
    auto* display = state_->display;
    // One worker owns the connection. Called only after poll reports it
    // readable; do not perform a synchronous roundtrip on updates.
    while (wl_display_prepare_read(display) != 0)
        if (wl_display_dispatch_pending(display) < 0)
            return false;
    return wl_display_read_events(display) >= 0 && wl_display_dispatch_pending(display) >= 0;
}

std::optional<std::string> WaylandKeymapMonitor::take() {
    if (!state_ || !std::exchange(state_->changed, false))
        return std::nullopt;
    return state_->text;
}

WaylandKeymap buildAutoKeymap(std::string_view input) {
    if (input.empty() || input.size() > maxKeymapSize || input.find('\0') != input.npos)
        return {};
    const std::unique_ptr<xkb_context, decltype(&xkb_context_unref)> context(
        xkb_context_new(static_cast<xkb_context_flags>(XKB_CONTEXT_NO_DEFAULT_INCLUDES |
                                                       XKB_CONTEXT_NO_ENVIRONMENT_NAMES)),
        xkb_context_unref);
    if (!context)
        return {};
    const std::unique_ptr<xkb_keymap, decltype(&xkb_keymap_unref)> stock(
        xkb_keymap_new_from_buffer(context.get(), input.data(), input.size(),
                                   XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS),
        xkb_keymap_unref);
    if (!stock || xkb_keymap_num_layouts(stock.get()) != 1U)
        return {};
    const std::unique_ptr<char, decltype(&std::free)> serial(
        xkb_keymap_get_as_string(stock.get(), XKB_KEYMAP_FORMAT_TEXT_V1), std::free);
    const std::unique_ptr<xkb_state, decltype(&xkb_state_unref)> state(xkb_state_new(stock.get()),
                                                                       xkb_state_unref);
    if (!serial || !state || std::char_traits<char>::length(serial.get()) > maxKeymapSize)
        return {};
    std::string result(serial.get());
    const auto typeAt = result.find("xkb_types");
    const auto typeEnd = result.find("\n};", typeAt);
    const auto symbolsAt = result.find("xkb_symbols");
    const auto symbolsEnd = result.find("\n};", symbolsAt);
    if (typeEnd == result.npos || symbolsEnd == result.npos || typeEnd >= symbolsAt ||
        result.find("TD_AUTO_") != result.npos)
        return {};
    const std::string symbols = result.substr(symbolsAt, symbolsEnd - symbolsAt);
    std::map<std::string, Block> blocks;
    const std::regex keyRx(R"rx(\bkey\s+<([^>]+)>\s*\{)rx");
    for (std::sregex_iterator it(symbols.begin(), symbols.end(), keyRx), end; it != end; ++it) {
        const auto start = static_cast<size_t>(it->position());
        const auto open = start + static_cast<size_t>(it->length());
        size_t cursor = open;
        unsigned depth = 1;
        while (cursor < symbols.size() && depth) {
            const char c = symbols[cursor++];
            if (c == '{')
                ++depth;
            if (c == '}')
                --depth;
        }
        size_t last = cursor;
        while (last < symbols.size() && (symbols[last] == '\t' || symbols[last] == ' '))
            ++last;
        if (depth || last >= symbols.size() || symbols[last] != ';')
            return {};
        blocks.emplace((*it)[1], Block{start, last + 1U,
                                       std::string_view(symbols).substr(open, cursor - open - 1U)});
    }
    auto used = 0U;
    const std::regex modRx(R"rx(modifier_map\s+(Mod[35])\s*\{([^}]+)\})rx");
    for (std::sregex_iterator it(symbols.begin(), symbols.end(), modRx), end; it != end; ++it) {
        auto defs = (*it)[2].str();
        for (const auto* label : {"<LVL3>", "<LVL5>"})
            if (const auto p = defs.find(label); p != defs.npos)
                defs.erase(p, 6);
        if (defs.find_first_not_of(" \t\r\n,") != defs.npos)
            used |= (*it)[1] == "Mod3" ? 32U : 128U;
    }
    for (unsigned c = 9; c <= wireLimit + 8 && used != selector; ++c) {
        const auto* name = xkb_keymap_key_get_name(stock.get(), c);
        if (!name || std::string_view(name) == "LVL3" || std::string_view(name) == "LVL5")
            continue;
        set(state.get(), 0);
        xkb_state_update_key(state.get(), c, XKB_KEY_DOWN);
        used |= xkb_state_serialize_mods(state.get(), XKB_STATE_MODS_EFFECTIVE) & selector;
        xkb_state_update_key(state.get(), c, XKB_KEY_UP);
        for (unsigned l = 0; l < xkb_keymap_num_levels_for_key(stock.get(), c, 0); ++l) {
            const xkb_keysym_t* vals = nullptr;
            const auto n = xkb_keymap_key_get_syms_by_level(stock.get(), c, 0, l, &vals);
            for (int i = 0; i < n; ++i) {
                if (vals[i] >= XKB_KEY_ISO_Level3_Shift && vals[i] <= XKB_KEY_ISO_Level3_Lock)
                    used |= 128U;
                if (vals[i] >= XKB_KEY_ISO_Level5_Shift && vals[i] <= XKB_KEY_ISO_Level5_Lock)
                    used |= 32U;
            }
        }
    }
    const unsigned free = selector & ~used;
    std::vector<Key> keys;
    std::vector<Slot> slots;
    WaylandKeymap out;
    auto rankNative = [](unsigned mask) { return std::pair{std::popcount(mask), mask}; };
    const std::regex sideEffect(
        R"rx(\b(actions?|virtualmods|overlay|radiogroup|behavior|groupsRedirect|groupsClamp|groupsWrap)\b)rx",
        std::regex::icase);
    for (unsigned c = 9; c <= wireLimit + 8; ++c) {
        const auto* name = xkb_keymap_key_get_name(stock.get(), c);
        if (!name || !allowed(c - 8))
            continue;
        Key key{};
        key.code = c;
        key.name = name;
        if (key.name == "LVL3" || key.name == "LVL5")
            continue;
        if (const auto it = blocks.find(key.name); it != blocks.end())
            key.block = it->second;
        const auto levels = xkb_keymap_num_levels_for_key(stock.get(), c, 0);
        bool safe = key.block && levels > 0U && levels <= 32U &&
                    xkb_keymap_num_layouts_for_key(stock.get(), c) == 1U &&
                    std::ranges::find(modifiers, c - 8) == modifiers.end() &&
                    !std::regex_search(key.block->body.begin(), key.block->body.end(), sideEffect);
        for (unsigned l = 0; safe && l < levels; ++l) {
            const xkb_keysym_t* vals = nullptr;
            const auto n = xkb_keymap_key_get_syms_by_level(stock.get(), c, 0, l, &vals);
            if (n > 1)
                safe = false;
            key.values.push_back(n == 1 ? vals[0] : 0U);
        }
        const auto idx = static_cast<unsigned>(keys.size());
        const bool unmapped = !key.block && levels == 0;
        if (unmapped || (safe && borrowed(c - 8, key.values)))
            key.kind = unmapped ? 2 : 3;
        if (safe) {
            for (unsigned m = 0; m < 256U; ++m)
                if (!(m & free)) {
                    set(state.get(), m);
                    key.level[m] = xkb_state_key_get_level(state.get(), c, 0);
                    key.consumed[m] =
                        xkb_state_key_get_consumed_mods2(state.get(), c, XKB_CONSUMED_MODE_XKB) &
                        255U & ~free;
                    key.affected |= key.consumed[m];
                }
            for (unsigned bit = 1; bit < 256; bit <<= 1U)
                if (!(bit & free))
                    for (unsigned m = 0; m < 256; ++m)
                        if (!(m & free) && key.level[m] != key.level[m ^ bit])
                            key.affected |= bit;
        }
        for (const auto m : masks) {
            if (!(m & free)) {
                set(state.get(), m);
                const auto cp = xkb_state_key_get_utf32(state.get(), c);
                if (cp != 0 && std::ranges::binary_search(td_ebpf_unicode_codepoints, cp)) {
                    auto [it, inserted] = out.keys.try_emplace(cp, KeymapRoute{c - 8, m});
                    if (!inserted && rankNative(m) < rankNative(it->second.mods))
                        it->second = {c - 8, m};
                } else if (safe && (m & selector) && key.level[m] < key.values.size() &&
                           !key.values[key.level[m]] && key.level[m] != key.level[0] &&
                           key.level[m] != key.level[1])
                    slots.push_back({0, idx, m, key.level[m]});
            } else if (safe && !(m & ~(key.affected | free))) {
                slots.push_back({1, idx, m, m});
            }
            if ((key.kind == 2 && (m & selector)) || key.kind == 3)
                slots.push_back({static_cast<unsigned>(key.kind), idx, m, m});
        }
        keys.push_back(std::move(key));
    }
    struct Change {
        unsigned kind, level, cp;
    };
    std::map<unsigned, std::vector<Change>> changes;
    for (const auto& target : tdTargets) {
        if (out.keys.contains(target.cp))
            continue;
        if (slots.empty())
            return {};
        auto score = [&](const Slot& slot) {
            const auto code = keys[slot.index].code - 8U;
            const int d = slot.kind == 3
                              ? static_cast<int>(std::ranges::find(rare, code) - rare.begin())
                              : distance(target.home, code);
            return std::tuple{slot.kind,
                              position(code) == nullptr,
                              d,
                              (slot.mask & shift) != (target.upper ? 1U : 0U),
                              std::popcount(slot.mask),
                              code};
        };
        const auto selected = *std::ranges::min_element(slots, {}, score);
        changes[selected.index].push_back({selected.kind, selected.level, target.cp});
        out.keys[target.cp] = {keys[selected.index].code - 8U, selected.mask};
        std::erase_if(slots, [&](const auto& slot) {
            return slot.index == selected.index &&
                   (slot.kind == selected.kind ? slot.level == selected.level
                                               : (slot.kind >= 2) != (selected.kind >= 2));
        });
    }

    std::string typeText, additions;
    std::map<size_t, std::pair<size_t, std::string>, std::greater<>> edits;
    std::map<unsigned, std::vector<unsigned>> filled;
    std::vector<unsigned> intentional;
    for (const auto& [index, assignments] : changes) {
        const auto& key = keys[index];
        const auto code = key.code;
        const auto type = "TD_AUTO_" + std::to_string(code);
        auto values = key.values;
        auto affected = key.affected;
        std::map<unsigned, unsigned> extra;
        const bool override = assignments.front().kind >= 2U;
        if (override) {
            values = {0U};
            affected = shift | selector;
            intentional.push_back(code);
        }
        for (const auto& a : assignments) {
            const auto sym = xkb_utf32_to_keysym(a.cp);
            if (!sym)
                return {};
            if (a.kind == 0) {
                values[a.level] = sym;
                filled[code].push_back(a.level);
            } else {
                if (!override)
                    affected |= free;
                extra[a.level] = static_cast<unsigned>(values.size());
                values.push_back(sym);
            }
        }
        typeText += "\n type \"" + type + "\" { modifiers=" + modName(affected) + ';';
        for (unsigned m = 0; m < 256U; ++m)
            if (!(m & ~affected)) {
                const auto old = m & ~free;
                unsigned level = 0;
                const auto it = extra.find(m & (selector | shift));
                if (it != extra.end() && (override || (m & free)))
                    level = it->second;
                else if (!override)
                    level = key.level[old];
                if (level >= values.size())
                    return {};
                typeText += " map[" + modName(m) + "]= " + std::to_string(level + 1U) + ';';
                if (const auto preserve = override ? 0U : (old & affected & ~key.consumed[old]))
                    typeText += " preserve[" + modName(m) + "]=" + modName(preserve) + ';';
            }
        typeText += " };";
        std::string replacement =
            "key <" + key.name + "> { type=\"" + type +
            "\", repeat=" + (xkb_keymap_key_repeats(stock.get(), code) ? "yes" : "no") + ", [ ";
        for (size_t i = 0; i < values.size(); ++i) {
            if (i)
                replacement += ", ";
            char buf[128]{};
            if (!values[i])
                replacement += "NoSymbol";
            else if (xkb_keysym_get_name(values[i], buf, sizeof(buf)) <= 0)
                return {};
            else
                replacement += buf;
        }
        replacement += " ] };";
        if (key.block)
            edits[key.block->start] = {key.block->end, std::move(replacement)};
        else
            additions += "\n " + replacement;
    }
    auto rewritten = symbols;
    for (const auto& [at, edit] : edits)
        rewritten.replace(at, edit.first - at, edit.second);
    result.replace(symbolsAt, symbolsEnd - symbolsAt, rewritten + additions);
    result.insert(typeEnd, typeText);
    const std::unique_ptr<xkb_keymap, decltype(&xkb_keymap_unref)> compiled(
        xkb_keymap_new_from_string(context.get(), result.c_str(), XKB_KEYMAP_FORMAT_TEXT_V1,
                                   XKB_KEYMAP_COMPILE_NO_FLAGS),
        xkb_keymap_unref);
    if (!compiled)
        return {};
    const std::unique_ptr<xkb_state, decltype(&xkb_state_unref)> check(
        xkb_state_new(compiled.get()), xkb_state_unref);
    if (!check)
        return {};
    for (unsigned m = 0; m < 256U; ++m)
        if (!(m & free)) {
            set(state.get(), m);
            set(check.get(), m);
            for (unsigned c = 9; c <= wireLimit + 8; ++c) {
                if (std::ranges::find(intentional, c) != intentional.end())
                    continue;
                const auto original = xkb_state_key_get_one_sym(state.get(), c);
                const auto patched = xkb_state_key_get_one_sym(check.get(), c);
                if (original != patched) {
                    const auto it = filled.find(c);
                    if (original || it == filled.end() ||
                        std::ranges::find(it->second, xkb_state_key_get_level(state.get(), c, 0)) ==
                            it->second.end())
                        return {};
                } else if ((xkb_state_key_get_consumed_mods2(state.get(), c,
                                                             XKB_CONSUMED_MODE_XKB) &
                            ~free) != (xkb_state_key_get_consumed_mods2(check.get(), c,
                                                                        XKB_CONSUMED_MODE_XKB) &
                                       ~free))
                    return {};
            }
        }
    for (const auto& [cp, route] : out.keys) {
        set(check.get(), route.mods);
        if (xkb_state_key_get_utf32(check.get(), route.keycode + 8) != cp)
            return {};
    }
    out.text = std::move(result);
    return out;
}
} // namespace td
#else
namespace td {
struct WaylandKeymapMonitor::State {};
WaylandKeymapMonitor::WaylandKeymapMonitor() = default;
WaylandKeymapMonitor::~WaylandKeymapMonitor() = default;
bool WaylandKeymapMonitor::start() { return false; }
void WaylandKeymapMonitor::stop() {}
int WaylandKeymapMonitor::fd() const { return -1; }
bool WaylandKeymapMonitor::dispatch() { return false; }
std::optional<std::string> WaylandKeymapMonitor::take() { return std::nullopt; }
WaylandKeymap buildAutoKeymap(std::string_view) { return {}; }
} // namespace td
#endif
