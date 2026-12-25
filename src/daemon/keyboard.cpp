/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "keyboard.hpp"
#include "fcitx/log.hpp"
#include "x11.hpp"
#include "wayland-observer.hpp"
#include "fd-source.hpp"
#include "ebpf/unicode-table.h"
#include "ebpf/keymap-c.h"
#include "x11-keymap.hpp"
#include "keymap.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include <ctime>
#include <linux/input-event-codes.h>
#include <xcb/xcb.h>

namespace td {
    namespace {

        struct FocusTarget {
            xcb_window_t  window      = XCB_WINDOW_NONE;
            xcb_window_t  root        = XCB_WINDOW_NONE;
            xcb_keycode_t backspace   = 0;
            uint16_t      modifiers   = 0;
            uint8_t       xiExtension = 0;
        };

        bool targetForX11(xcb_connection_t* conn, FocusTarget& target) {
            target.window = focusedWindow(conn);
            target.root   = rootWindow(conn);
            if (target.window == XCB_WINDOW_NONE || target.root == XCB_WINDOW_NONE)
                return false;
            // The focused window only identifies the receiver's X11 event target.
            // We resolve the receiving socket and its PID from the AF_UNIX peer inode,
            // not via XRes or the untrusted _NET_WM_PID property.
            const auto                                                               extension = xcb_query_extension(conn, 15, "XInputExtension");
            const std::unique_ptr<xcb_query_extension_reply_t, decltype(&std::free)> ext(xcb_query_extension_reply(conn, extension, nullptr), &std::free);
            if (ext && (ext->present != 0U))
                target.xiExtension = ext->major_opcode;

            // Respect the X server's keymap rather than assuming an evdev+8 mapping.
            const auto*                                                                   setup = xcb_get_setup(conn);
            const auto                                                                    min   = setup->min_keycode;
            const auto                                                                    count = static_cast<uint8_t>(setup->max_keycode - min + 1);
            const std::unique_ptr<xcb_get_keyboard_mapping_reply_t, decltype(&std::free)> map(
                xcb_get_keyboard_mapping_reply(conn, xcb_get_keyboard_mapping(conn, min, count), nullptr), &std::free);
            if (!map || (map->keysyms_per_keycode == 0U))
                return false;
            auto* syms = xcb_get_keyboard_mapping_keysyms(map.get());
            for (unsigned i = 0; i < count && (target.backspace == 0U); ++i)
                for (unsigned j = 0; j < map->keysyms_per_keycode; ++j)
                    if (syms[(i * map->keysyms_per_keycode) + j] == 0xFF08U) { // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
                        target.backspace = static_cast<xcb_keycode_t>(min + i);
                        break;
                    }
            if (target.backspace == 0U)
                return false;
            const std::unique_ptr<xcb_query_pointer_reply_t, decltype(&std::free)> pointer(xcb_query_pointer_reply(conn, xcb_query_pointer(conn, target.root), nullptr),
                                                                                           &std::free);
            if (pointer)
                target.modifiers = pointer->mask;
            return true;
        }

        bool isXwayland(pid_t pid) {
            std::error_code ec;
            const auto      executable = std::filesystem::read_symlink("/proc/" + std::to_string(pid) + "/exe", ec);
            if (ec)
                return false;
            const auto base = executable.filename().string();
            return base == "Xwayland" || base == "XWayland";
        }

        uint32_t monotonicMilliseconds() {
            struct timespec ts{};
            clock_gettime(CLOCK_MONOTONIC, &ts);
            return static_cast<uint32_t>((static_cast<uint64_t>(ts.tv_sec) * 1000U) + (ts.tv_nsec / 1000000U));
        }

    } // namespace

    EbpfKeyboard& EbpfKeyboard::instance() {
        // Never destroyed: the singletons are constructed in dependency order
        // (keyboard -> observer -> fd-source) and would otherwise be destroyed
        // in reverse while the keyboard's shutdown() still calls into them.
        static EbpfKeyboard* backend = new EbpfKeyboard();
        return *backend;
    }

    EbpfKeyboard::EbpfKeyboard() : worker_(&EbpfKeyboard::run, this) {}

    EbpfKeyboard::~EbpfKeyboard() {
        shutdown();
    }

    void EbpfKeyboard::setRebindPolicy(int preset, const std::vector<std::string>& keys) {
        EbpfFdSource::instance().setRebindPolicy(preset, keys);
    }

    void EbpfKeyboard::setKeymapPolicy(uint32_t defaultMode,
                                       const std::vector<std::pair<std::string, uint8_t>>& apps,
                                       uint32_t layout) {
        EbpfFdSource::instance().setKeymapPolicy(defaultMode, apps, layout);
    }

    uint8_t EbpfKeyboard::keymapModeFor(uint64_t clientInode) {
        return EbpfFdSource::instance().keymapModeForInode(clientInode);
    }

    void EbpfKeyboard::setActive(bool active) {
        EbpfFdSource::instance().setActive(active);
        if (!active)
            cancelAll();
    }

    void EbpfKeyboard::shutdown() {
        {
            std::scoped_lock lock(mutex_);
            if (stopped_)
                return;
            stopped_ = true;
            for (const auto& item : jobs_)
                cancelled_.insert(item.id);
            jobs_.clear();
        }
        cv_.notify_all();
        if (worker_.joinable())
            worker_.join();
        EbpfWaylandObserver::instance().stop();
        EbpfFdSource::instance().stop();
    }

    bool EbpfKeyboard::available() {
        /* The backend runs only inside trongdongd: the addon holds no
         * capability and never starts the transport, the observer or the fd
         * source. This process is the daemon (or a test that links the
         * backend directly). */
        {
            std::scoped_lock lock(mutex_);
            if (stopped_) {
                cancelled_.clear();
                stopped_ = false;
                worker_  = std::thread(&EbpfKeyboard::run, this);
            }
        }
        const int transport = transport_.initialize();
        if (transport != 0) {
            reportUnavailable("SOCKMAP transport", -transport, "needs CAP_BPF, CAP_NET_ADMIN and kernel.unprivileged_bpf_disabled=0");
            return false;
        }
        EbpfFdSource::instance().setSocketRegistrar([this](int fd, uint64_t key) { return transport_.registerSocket(fd, key) == 0; },
                                                         [this](uint64_t key) { transport_.unregisterSocket(key); });
        /* The shim negotiates keymap extension as soon as an application
         * creates its wl_keyboard, so the fd source must be listening before
         * the rest of the backend is considered ready.  A bind/listen failure
         * is fatal for readiness: advertising a backend that cannot receive
         * keymap metadata would silently break typing. */
        if (!EbpfFdSource::instance().start()) {
            reportUnavailable("fd source", EADDRINUSE, "another process owns the eBPF fd-source socket");
            return false;
        }
        const int observer = EbpfWaylandObserver::instance().start();
        if (observer != 0) {
            EbpfFdSource::instance().stop();
            reportUnavailable("wire observer", -observer, "needs CAP_BPF/CAP_PERFMON and kernel.perf_event_paranoid<=1");
            return false;
        }
        return true;
    }

    void EbpfKeyboard::reportUnavailable(const char* component, int error, const char* requirement) {
        // available() runs on every replacement; report the first failure only.
        // The latch is spent only when the warning is actually visible: the
        // trongdong category defaults to NoLog, and a latch spent while logging is
        // off would silence the diagnostic for the rest of the process.
        if (!tdLog().checkLogLevel(fcitx::LogLevel::Warn))
            return;
        if (unavailableLogged_.exchange(true))
            return;
        TD_WARN(std::string("ebpf: ") + component + " unavailable (" + std::strerror(error) + "); " + requirement);
    }

    uint64_t EbpfKeyboard::nextRequestId() {
        return nextId_.fetch_add(1, std::memory_order_relaxed);
    }

    bool EbpfKeyboard::capture(Work& work) {
        if (std::getenv("WAYLAND_DISPLAY") != nullptr) {
            if (!EbpfWaylandObserver::instance().focused(work.wl))
                return false;
            if (!isXwayland(work.wl.pid)) {
                if (work.expectedFocusGeneration != 0U && EbpfWaylandObserver::instance().focusGeneration() != work.expectedFocusGeneration)
                    return false;
                work.wayland = true;
                return true;
            }
            // XWayland is only the Wayland-side relay; resolve the recipient
            // X11 connection and its application PID through AF_UNIX peer inodes.
        }
        work.wayland = false;
        const std::unique_ptr<xcb_connection_t, decltype(&xcb_disconnect)> conn(xcb_connect(nullptr, nullptr), &xcb_disconnect);
        if (!conn || (xcb_connection_has_error(conn.get()) != 0))
            return false;
        FocusTarget target{};
        if (!targetForX11(conn.get(), target))
            return false;
        work.x11FocusWindow = target.window;
        xcb_window_t window = target.window;
        for (unsigned depth = 0; depth < 64 && window != XCB_WINDOW_NONE; ++depth) {
            if (EbpfWaylandObserver::instance().focusedX11(window, target.root, target.xiExtension, work.x11)) {
                if (work.expectedFocusGeneration != 0U && EbpfWaylandObserver::instance().focusGeneration() != work.expectedFocusGeneration)
                    return false;
                return true;
            }
            if (window == target.root)
                break;
            const xcb_window_t parent = parentWindow(conn.get(), window);
            if (parent == window)
                break;
            window = parent;
        }
        return false;
    }

    bool EbpfKeyboard::emitAsync(uint64_t requestId, size_t count, std::u32string text, Completion done,
                                 uint64_t expectedFocusGeneration, uint32_t keymapMode) {
        if ((requestId == 0U) || (count == 0U && text.empty()) || !done || !available())
            return false;
        Work work{};
        work.id                      = requestId;
        work.epoch                   = cancelEpoch_.load(std::memory_order_acquire);
        work.count                   = count;
        work.text                    = std::move(text);
        work.expectedFocusGeneration = expectedFocusGeneration;
        work.done                    = std::move(done);
        if (!capture(work))
            return false;
        work.keymapMode = keymapMode == 2U ? 2U : (keymapMode == 1U ? 1U : keymapModeFor(work.wl.clientInode));
        {
            std::scoped_lock lock(mutex_);
            if (stopped_)
                return false;
            jobs_.push_back(std::move(work));
        }
        cv_.notify_one();
        return true;
    }

    void EbpfKeyboard::cancel(uint64_t requestId) {
        if (requestId == 0U)
            return;
        std::scoped_lock lock(mutex_);
        if (activeRequestId_ != requestId && std::ranges::none_of(jobs_, [requestId](const Work& work) { return work.id == requestId; }))
            return;
        cancelled_.insert(requestId);
        cv_.notify_all();
    }

    bool EbpfKeyboard::cancelled(const Work& work) {
        std::scoped_lock lock(mutex_);
        return stopped_ || work.epoch != cancelEpoch_.load(std::memory_order_acquire) || cancelled_.contains(work.id);
    }

    void EbpfKeyboard::cancelAll() {
        std::scoped_lock lock(mutex_);
        cancelEpoch_.fetch_add(1, std::memory_order_acq_rel);
        jobs_.clear();
        cancelled_.clear();
        cv_.notify_all();
    }

    bool EbpfKeyboard::waitForNativeDrain(uint64_t clientInode) {
        // The observer tracks compositor sends, client reads and stream
        // message boundaries in the kernel.  A drained connection is one
        // where the client has read every byte the compositor sent and the
        // stream ends on a protocol message boundary.  Bounded so a busy
        // client cannot stall the burst; failing here aborts the replacement
        // instead of corrupting it.
        constexpr int kDrainBudgetMs = 50;
        for (int waited = 0; waited <= kDrainBudgetMs; ++waited) {
            if (EbpfWaylandObserver::instance().nativeDrained(clientInode))
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }

    // A streaming client (video player, animated page) has compositor traffic in
    // its queue most of the time, so a single drain window can miss the gap.
    // Poll for a gap a few times before giving up; no keys are re-sent, so a
    // retry cannot duplicate input.
    bool EbpfKeyboard::waitForNativeDrainRetry(uint64_t clientInode) {
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (waitForNativeDrain(clientInode))
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
        }
        return false;
    }

    bool EbpfKeyboard::emitWayland(const Work& work, size_t& applied) {
        auto& observer = EbpfWaylandObserver::instance();
        if (cancelled(work) || !observer.stillFocused(work.wl)) {
            return false;
        }
        // The shim registered the client socket in the daemon's SOCKHASH
        // registry.  No application FD is retained or duplicated here.
        auto&          fdSource  = EbpfFdSource::instance();
        const uint64_t targetKey = fdSource.keyForInode(work.wl.clientInode);
        if (targetKey == 0U) {
            TD_WARN("ebpf: no registered socket for pid " + std::to_string(work.wl.pid) + "; the shim did not report it");
            return false;
        }
        if (transport_.setTargetKey(targetKey) != 0) {
            return false;
        }
        const uint32_t keymapBase = fdSource.keymapBase(work.wl.clientInode);
        const bool     keymapReady = fdSource.keymapReady(work.wl.clientInode);
        TD_DEBUG("ebpf: emitWayland pid=" + std::to_string(work.wl.pid) + " clientInode=" + std::to_string(work.wl.clientInode) +
                    " socketInode=" + std::to_string(work.wl.socketInode) + " keymapBase=" + std::to_string(keymapBase) +
                    " keymapMode=" + std::to_string(work.keymapMode) + " serial=" + std::to_string(work.wl.serial));
        const uint32_t serial = work.wl.serial;
        if (serial == 0U) {
            return false;
        }
        // Validate the whole burst before touching the client: failing after the
        // backspaces would leave the old text deleted and the new text missing.
        // Codepoints outside the static Unicode table abort the replacement
        // here, before any backspace is sent — the alternative (allocating
        // keycodes dynamically) would need a fresh wl_keyboard.keymap event
        // per new codepoint, which the shim cannot deliver reliably (the
        // client's control buffer has no room for another SCM_RIGHTS fd).
        if (!work.text.empty() && !keymapReady) {
            TD_WARN("ebpf: keymap was not installed; cannot type text");
            return false;
        }
        std::vector<uint32_t> composeKeys;
        if (work.keymapMode == 2U) {
            if (!composeKeysyms(work.text, composeKeys) || composeKeys.empty()) {
                TD_WARN("ebpf: compose cannot represent requested text");
                return false;
            }
            const auto& compose = composeKeymap();
            for (const uint32_t sym : composeKeys) {
                if (!compose.keys.contains(sym)) {
                    TD_WARN("ebpf: compose keymap lacks keysym " + std::to_string(sym));
                    return false;
                }
            }
        } else {
            for (const char32_t codepoint : work.text) {
                if (td_ebpf_unicode_index(static_cast<uint32_t>(codepoint)) < 0) {
                    TD_WARN("ebpf: keymap cannot represent requested character");
                    return false;
                }
            }
        }

        if (!waitForNativeDrainRetry(work.wl.clientInode)) {
            TD_WARN("ebpf: client receive queue did not drain; skipping injection");
            return false;
        }
        // The whole burst travels as one skb (chunked only past ~8 KB so a long
        // paste cannot exceed the socket buffer): a single verdict decides the
        // batch, the byte order inside the buffer is the order the client
        // observes, and no compositor event can land between two of our keys.
        // Backspaces first, then the text; each key is press+release with its
        // shift announce in the same chunk so the client can never apply a key
        // before its modifier state.
        std::vector<unsigned char> burst;
        std::vector<size_t>        keyEnds;
        const size_t keyCount = work.keymapMode == 2U ? composeKeys.size() : work.text.size();
        burst.reserve((work.count + keyCount) * (2 * kWaylandKeyEventBytes) + 28U + keyCount * 28U + 64U);
        keyEnds.reserve(work.count + keyCount);
        {
            std::array<unsigned char, 28> clear{};
            transport_.encodeWaylandModifiers(work.wl.keyboard, serial, 0, 0, 0, 0, clear.data());
            burst.insert(burst.end(), clear.begin(), clear.end());
        }
        auto appendKey = [&](uint32_t keycode, uint32_t mods) {
            if (mods != 0U) {
                std::array<unsigned char, 28> mod{};
                transport_.encodeWaylandModifiers(work.wl.keyboard, serial, mods, 0U, 0U, 0U, mod.data());
                burst.insert(burst.end(), mod.begin(), mod.end());
            }
            const uint32_t                                   now = monotonicMilliseconds();
            std::array<unsigned char, kWaylandKeyEventBytes> press{};
            std::array<unsigned char, kWaylandKeyEventBytes> release{};
            encodeWaylandKeyEvent(work.wl.keyboard, serial, now, keycode, true, press);
            encodeWaylandKeyEvent(work.wl.keyboard, serial, now, keycode, false, release);
            burst.insert(burst.end(), press.begin(), press.end());
            burst.insert(burst.end(), release.begin(), release.end());
            if (mods != 0U) {
                std::array<unsigned char, 28> mod{};
                transport_.encodeWaylandModifiers(work.wl.keyboard, serial, 0U, 0U, 0U, 0U, mod.data());
                burst.insert(burst.end(), mod.begin(), mod.end());
            }
            keyEnds.push_back(burst.size());
        };
        for (size_t i = 0; i < work.count; ++i)
            appendKey(KEY_BACKSPACE, 0U);
        if (work.keymapMode == 2U) {
            const auto& compose = composeKeymap();
            for (const uint32_t sym : composeKeys) {
                const auto it = compose.keys.find(sym);
                if (it == compose.keys.end()) {
                    TD_WARN("ebpf: compose keymap lacks keysym " + std::to_string(sym));
                    return false;
                }
                TD_DEBUG("ebpf: compose keysym=" + std::to_string(sym) + " evdev=" + std::to_string(it->second.keycode) + " mods=" + std::to_string(it->second.mods));
                appendKey(it->second.keycode, it->second.mods);
            }
        } else for (const char32_t codepoint : work.text) {
            // ASCII is typable through the stock keymap: clients that ignore
            // keycodes outside their built-in evdev table (Chromium) still
            // accept these. The keycode and shift level come from the active
            // keymap (recorded when the shim extended it), not a fixed table.
            uint32_t asciiEvdev = 0;
            int      asciiShift = 0;
            fdSource.asciiLookup(work.wl.clientInode, static_cast<uint32_t>(codepoint), asciiEvdev, asciiShift);
            if (asciiEvdev != 0U) {
                TD_DEBUG("ebpf: key U+" + std::to_string(static_cast<uint32_t>(codepoint)) + " ascii evdev=" + std::to_string(asciiEvdev) + " shift=" + std::to_string(asciiShift));
                appendKey(asciiEvdev, asciiShift != 0 ? 1U : 0U);
                continue;
            }
            const int index = td_ebpf_unicode_index(static_cast<uint32_t>(codepoint));
            if (index < 0) {
                TD_WARN("ebpf: keymap cannot represent requested character");
                return false;
            }
            // Clients that ignore keycodes beyond their built-in evdev table
            // (Chromium) accept the rebound in-range codes instead; the
            // rebound key's level-2 (Shift) carries the uppercase form.
            int            rebindShift = 0;
            const uint32_t rebindEvdev = fdSource.rebindLookup(work.wl.clientInode, static_cast<uint32_t>(codepoint), &rebindShift);
            // Extended keycodes work for most Wayland clients.  Clients that
            // ignore keycodes outside their own table (Chromium/Electron) can
            // opt into the rebind keymap per application.
            if (work.keymapMode != 1U && keymapBase != 0U && index >= 0) {
                TD_DEBUG("ebpf: key U+" + std::to_string(static_cast<uint32_t>(codepoint)) + " extended evdev=" + std::to_string(keymapBase - 8U + static_cast<uint32_t>(index)));
                appendKey(keymapBase - 8U + static_cast<uint32_t>(index), 0U);
                continue;
            }
            if (rebindEvdev != 0U) {
                TD_DEBUG("ebpf: key U+" + std::to_string(static_cast<uint32_t>(codepoint)) + " rebind evdev=" + std::to_string(rebindEvdev) + " shift=" + std::to_string(rebindShift));
                appendKey(rebindEvdev, rebindShift != 0 ? 1U : 0U);
                continue;
            }
            if (keymapBase != 0U && index >= 0) {
                TD_DEBUG("ebpf: key U+" + std::to_string(static_cast<uint32_t>(codepoint)) + " extended evdev=" + std::to_string(keymapBase - 8U + static_cast<uint32_t>(index)));
                appendKey(keymapBase - 8U + static_cast<uint32_t>(index), 0U);
                continue;
            }
        }
        // Send in bounded chunks: one verdict per chunk, retried only when the
        // kernel counter shows the chunk was not delivered.
        auto partialApplied = [&keyEnds](size_t bytes) {
            size_t count = 0;
            for (const size_t end : keyEnds)
                if (end <= bytes)
                    ++count;
            return count;
        };
        constexpr size_t kChunkBytes = 8192U;
        size_t           sent        = 0;
        size_t           keyIndex    = 0;
        while (sent < burst.size()) {
            if (cancelled(work) || !observer.stillFocused(work.wl)) {
                applied = partialApplied(sent);
                return false;
            }
            // End each chunk on a complete key group (optional shift announce,
            // press, release, optional shift clear) so a cancellation or focus
            // change between chunks never leaves a press without its release.
            size_t chunkEnd = sent;
            while (keyIndex < keyEnds.size() && keyEnds[keyIndex] <= sent + kChunkBytes) {
                chunkEnd = keyEnds[keyIndex];
                ++keyIndex;
            }
            if (chunkEnd == sent) {
                if (keyIndex >= keyEnds.size())
                    break;
                chunkEnd = keyEnds[keyIndex++];
            }
            const size_t chunk = chunkEnd - sent;
            bool         ok    = false;
            for (int attempt = 0; attempt < 4 && !ok; ++attempt) {
                if (cancelled(work)) {
                    applied = partialApplied(sent);
                    return false;
                }
                const int before = transport_.redirectFailures();
                if (transport_.emitBytes(burst.data() + sent, chunk) != 0) { // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
                    applied = partialApplied(sent);
                    return false;
                }
                const int after = transport_.redirectFailures();
                if (before < 0 || after < 0 || after == before)
                    ok = true;
                else
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (!ok) {
                applied = partialApplied(sent);
                return false;
            }
            observer.noteInjectedBytes(work.wl.clientInode, chunk);
            sent = chunkEnd;
        }
        applied = keyEnds.size();
        return true;
    }

    bool EbpfKeyboard::emitX11(const Work& work, size_t& applied) {
        const std::unique_ptr<xcb_connection_t, decltype(&xcb_disconnect)> conn(xcb_connect(nullptr, nullptr), &xcb_disconnect);
        if (!conn || (xcb_connection_has_error(conn.get()) != 0))
            return false;
        FocusTarget target{};
        if (!targetForX11(conn.get(), target) || target.window != work.x11FocusWindow || target.root != work.x11.root ||
            !EbpfWaylandObserver::instance().stillFocusedX11(work.x11))
            return false;
        const uint64_t targetKey = EbpfFdSource::instance().keyForInode(work.x11.clientInode);
        if (targetKey == 0U) {
            TD_WARN("ebpf: no registered X11 socket for pid " + std::to_string(work.x11.pid));
            return false;
        }
        if (transport_.setTargetKey(targetKey) != 0)
            return false;
        auto focusOk = [&] {
            return focusedWindow(conn.get()) == work.x11FocusWindow && EbpfWaylandObserver::instance().stillFocusedX11(work.x11) &&
                (work.wl.keyboard == 0 || EbpfWaylandObserver::instance().stillFocused(work.wl));
        };
        if (cancelled(work) || !focusOk())
            return false;
        xcb_key_press_event_t press{};
        press.response_type   = XCB_KEY_PRESS;
        press.detail          = target.backspace;
        press.sequence        = work.x11.sequence;
        press.root            = target.root;
        press.event           = work.x11.window;
        press.state           = target.modifiers;
        press.same_screen     = 1;
        auto release          = press;
        release.response_type = XCB_KEY_RELEASE;
        auto emitPair         = [&](uint32_t keycode, bool useXi) -> bool {
            if (useXi && work.x11.extension != 0U && !work.x11.xiEvent.empty()) {
                auto event = work.x11.xiEvent;
                if (event.size() < 32)
                    return false;
                const uint16_t keyPress   = 2;
                const uint16_t keyRelease = 3;
                const uint32_t now        = monotonicMilliseconds();
                std::memcpy(event.data() + 16, &keycode, sizeof(keycode));  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
                std::memcpy(event.data() + 12, &now, sizeof(now));          // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
                std::memcpy(event.data() + 8, &keyPress, sizeof(keyPress)); // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
                if (transport_.emitBytes(event.data(), event.size()) != 0)
                    return false;
                std::memcpy(event.data() + 8, &keyRelease, sizeof(keyRelease)); // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
                return transport_.emitBytes(event.data(), event.size()) == 0;
            }
            press.detail = release.detail = static_cast<xcb_keycode_t>(keycode);
            press.time = release.time = monotonicMilliseconds();
            const std::array<xcb_key_press_event_t, 2> pair{press, release};
            return transport_.emitBytes(pair.data(), sizeof(pair)) == 0;
        };
        for (size_t i = 0; i < work.count; ++i) {
            if (cancelled(work) || !focusOk())
                return false;
            if (!emitPair(target.backspace, true))
                return false;
            ++applied;
        }
        constexpr size_t kMaxBatch = 8U;
        for (size_t offset = 0; offset < work.text.size();) {
            if (cancelled(work) || !focusOk())
                return false;
            size_t                chunk = std::min(kMaxBatch, work.text.size() - offset);
            std::vector<uint32_t> spares;
            spares.reserve(chunk);
            for (uint32_t candidate = kX11UnicodeFirstKeycode; candidate <= kX11UnicodeLastKeycode && spares.size() < chunk; ++candidate) {
                if (x11KeycodeFree(conn.get(), candidate))
                    spares.push_back(candidate);
            }
            if (spares.empty()) {
                TD_WARN("ebpf: no free X11 keycodes for text");
                return false;
            }
            chunk = spares.size();
            std::vector<uint32_t> codepoints;
            codepoints.reserve(chunk);
            for (size_t i = 0; i < chunk; ++i)
                codepoints.push_back(static_cast<uint32_t>(work.text[offset + i]));
            bool contiguous = true;
            for (size_t i = 1; i < spares.size(); ++i)
                if (spares[i] != spares[0] + i) {
                    contiguous = false;
                    break;
                }
            bool bound = false;
            if (contiguous) {
                bound = setX11UnicodeKeycodes(conn.get(), spares[0], codepoints.data(), codepoints.size());
            } else {
                bound = true;
                for (size_t i = 0; i < chunk; ++i)
                    if (!setX11UnicodeKeycode(conn.get(), spares[i], codepoints[i])) {
                        bound = false;
                        break;
                    }
            }
            std::vector<uint32_t> zeros(chunk, 0U);
            auto                  restore = [&] {
                if (contiguous)
                    (void)restoreX11Keycodes(conn.get(), spares[0], zeros.data(), zeros.size());
                else
                    for (const uint32_t spare : spares)
                        (void)restoreX11Keycode(conn.get(), spare, 0U);
            };
            if (!bound) {
                restore();
                return false;
            }
            // The server broadcasts MappingNotify for the batch; give the
            // client a moment to consume it before the synthetic keys arrive.
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            if (!waitForNativeDrain(work.x11.clientInode)) {
                restore();
                return false;
            }
            for (size_t i = 0; i < chunk; ++i) {
                if (cancelled(work) || !focusOk()) {
                    restore();
                    return false;
                }
                if (!emitPair(spares[i], false)) {
                    restore();
                    return false;
                }
                ++applied;
            }
            // Let the client consume the synthetic keys before restoring the
            // temporary bindings, otherwise a late MappingNotify could race
            // the key translation.
            if (!waitForNativeDrain(work.x11.clientInode)) {
                restore();
                return false;
            }
            restore();
            offset += chunk;
        }
        return true;
    }

    int EbpfKeyboard::execute(const Work& work, size_t& applied) {
        applied = 0;
        if (cancelled(work))
            return -ECANCELED;
        std::scoped_lock lock(transportMutex_);
        const bool       ok     = work.wayland ? emitWayland(work, applied) : emitX11(work, applied);
        int              result = 0;
        if (!ok) {
            if (cancelled(work))
                result = applied != 0U ? -EINPROGRESS : -ECANCELED;
            else
                result = applied != 0U ? -EINPROGRESS : -ENOTCONN;
        }
        // Keep the target registered after the burst: the SOCKMAP ingress
        // redirect is pumped asynchronously by sk_psock_backlog, so removing
        // the map entry right away frees skbs still queued in psock->ingress_msg
        // and silently drops the tail of the burst. Clear only when focus moved.
        if (work.wayland && !EbpfWaylandObserver::instance().stillFocused(work.wl))
            transport_.clearTarget();
        return result;
    }

    void EbpfKeyboard::run() {
        while (true) {
            Work item;
            {
                std::unique_lock lock(mutex_);
                // Bounded wait: an idle worker must still reap dead clients —
                // a client that exits without another emit would otherwise
                // keep its Wayland connection alive and its window stuck.
                cv_.wait_for(lock, std::chrono::seconds(1), [&] { return stopped_ || !jobs_.empty(); });
                if (stopped_)
                    return;
                if (jobs_.empty()) {
                    if (!transport_.targetAlive())
                        transport_.clearTarget();
                    continue;
                }
                item = std::move(jobs_.front());
                jobs_.pop_front();
                activeRequestId_ = item.id;
            }
            size_t    applied = 0;
            const int result  = execute(item, applied);
            {
                std::scoped_lock lock(mutex_);
                cancelled_.erase(item.id);
                activeRequestId_ = 0;
            }
            bool stopped = false;
            {
                std::scoped_lock lock(mutex_);
                stopped = stopped_;
            }
            if (!stopped && item.done)
                item.done(result, applied);
            // A dead client's socket must not keep the Wayland connection
            // alive: release the SOCKMAP reference and the duplicate fd as
            // soon as the peer hangs up, or the window cannot be destroyed.
            if (!transport_.targetAlive())
                transport_.clearTarget();
        }
    }
} // namespace td
