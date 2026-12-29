/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "wayland-keymap-monitor.hpp"
#include "auto-keymap/auto-keymap.hpp"
#if TD_HAVE_WAYLAND_KEYMAP
#include <wayland-client.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace td {
namespace {
using Clock = std::chrono::steady_clock;
struct Wayland {
    wl_display* display = nullptr;
    wl_registry* registry = nullptr;
    wl_seat* seat = nullptr;
    wl_keyboard* keyboard = nullptr;
    uint32_t seatCount = 0;
    std::string text;
    bool changed = false;
    std::optional<uint32_t> group;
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
    if (format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && size > 0U && size <= kAutoKeymapMaxSize &&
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
                state.group.reset();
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
    .modifiers = [](void* data, wl_keyboard*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t group) {
        static_cast<Wayland*>(data)->group = group;
    },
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

std::optional<uint32_t> WaylandKeymapMonitor::group() const {
    return state_ ? state_->group : std::nullopt;
}

std::optional<std::string> WaylandKeymapMonitor::take() {
    if (!state_ || !std::exchange(state_->changed, false))
        return std::nullopt;
    return state_->text;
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
std::optional<uint32_t> WaylandKeymapMonitor::group() const { return std::nullopt; }
std::optional<std::string> WaylandKeymapMonitor::take() { return std::nullopt; }
} // namespace td
#endif
