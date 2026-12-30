/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "auto-keymap/auto-keymap.hpp"
#include "auto-keymap/codec-inventory.h"
#include "uinput/device.hpp"
#include "uinput/routes.hpp"
#include "uinput/sandbox.hpp"

#include <array>
#include <cassert>
#include <cstdlib>
#include <fcntl.h>
#include <memory>
#include <sys/wait.h>

using namespace td::uinput;

static std::string stock(const char* layout) {
    const std::unique_ptr<xkb_context, decltype(&xkb_context_unref)> ctx(
        xkb_context_new(XKB_CONTEXT_NO_ENVIRONMENT_NAMES), xkb_context_unref);
    const xkb_rule_names names{"evdev", "pc105", layout, "", ""};
    const std::unique_ptr<xkb_keymap, decltype(&xkb_keymap_unref)> map(
        xkb_keymap_new_from_names(ctx.get(), &names, XKB_KEYMAP_COMPILE_NO_FLAGS),
        xkb_keymap_unref);
    const std::unique_ptr<char, decltype(&std::free)> text(
        map ? xkb_keymap_get_as_string(map.get(), XKB_KEYMAP_FORMAT_TEXT_V1) : nullptr, std::free);
    return text ? text.get() : "";
}

int main() {
    const auto us = stock("us"), multiple = stock("us,de");
    if (us.empty() || multiple.empty())
        return 77;
    assert(findRoutes(us, {}).empty());
    assert(findRoutes(multiple, {}).empty());
    const auto generated = td::buildAutoKeymap(us);
    assert(!generated.text.empty());
    const auto routes = findRoutes(generated.text, {});
    assert(routes.size() == generated.keys.size() && routes.contains(U'ấ') &&
           routes.contains(U'Đ') && routes.contains(0x301U));
    assert(matchesPhysicalPress(routes, U't', KEY_T + 8, false));
    assert(matchesPhysicalPress(routes, U'T', KEY_T + 8, true));
    assert(!matchesPhysicalPress(routes, U'T', KEY_T + 8, false));
    assert(!matchesPhysicalPress(routes, U'ê', KEY_E + 8, false));
    assert(!matchesPhysicalPress(routes, U'i', KEY_T + 8, false));

    for (uint8_t codec = 0; codec < TD_CODEC_COUNT; ++codec) {
        const auto* inventory = td_codec_inventory(codec);
        assert(inventory && inventory->count > 0U && inventory->count <= TD_CODEC_INVENTORY_MAX);
        const auto map = td::buildAutoKeymap(us, static_cast<td::Codec>(codec));
        assert(!map.text.empty() && map.keys.size() == inventory->count);
        const auto codecRoutes = findRoutes(map.text, {}, static_cast<td::Codec>(codec));
        assert(codecRoutes.size() == inventory->count);
        for (uint32_t i = 0; i < inventory->count; ++i)
            assert(codecRoutes.contains(inventory->codepoints[i]));
    }
    const auto tcvnRoutes =
        findRoutes(td::buildAutoKeymap(us, td::Codec::Tcvn3).text, {}, td::Codec::Tcvn3);
    assert(tcvnRoutes.size() == 196 && tcvnRoutes.contains(0x00B5U) &&
           tcvnRoutes.contains(0x20ACU) && !tcvnRoutes.contains(0x1EA5U));
    assert(findRoutes(us, {}, td::Codec::Tcvn3).empty());
    assert(findRoutes(us, {}, td::Codec::Viqr).size() == 95);

    std::array<input_event, 64> out;
    const std::array keys{routes.at(U'ấ'), routes.at(U'a')};
    size_t n;
    assert(encodeBatch(2, keys, out, n));
    assert(n >= 12);
    assert(out[0].type == EV_KEY && out[0].code == KEY_BACKSPACE && out[0].value == 1);
    assert(out[3].type == EV_KEY && out[3].code == KEY_BACKSPACE && out[3].value == 1);
    assert(out[n - 2].type == EV_KEY && out[n - 2].code == KEY_A && out[n - 2].value == 0);
    assert(out[n - 1].type == EV_SYN);
    const std::array bad{Chord{KEY_POWER, 0}};
    assert(!encodeBatch(2, bad, out, n) && n == 0);
    const std::array ctrl{Chord{KEY_LEFTCTRL, 0}};
    assert(!encodeBatch(2, ctrl, out, n) && n == 0);
    const std::array badMods{Chord{KEY_A, 0x80}};
    assert(!encodeBatch(2, badMods, out, n) && n == 0);
    const std::array shortOut{Chord{KEY_A, 0}};
    assert(!encodeBatch(2, shortOut, {out.data(), 2}, n) && n == 0);

    int pipefd[2];
    assert(pipe(pipefd) == 0);
    const auto child = fork();
    assert(child >= 0);
    if (!child) {
        close(pipefd[0]);
        if (dup2(pipefd[1], inputFd) < 0 || !td::dropRuntimePrivileges() || !lockWorker())
            _exit(77);
        if (open("/dev/null", O_WRONLY) >= 0 || write(STDOUT_FILENO, "bad", 3) >= 0)
            _exit(1);
        _exit(write(inputFd, "ok", 2) == 2 ? 0 : 1);
    }
    close(pipefd[1]);
    char tagged[2];
    const auto nread = read(pipefd[0], tagged, sizeof(tagged));
    close(pipefd[0]);
    int status;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status));
    if (WEXITSTATUS(status) == 77)
        return 77;
    assert(WEXITSTATUS(status) == 0 && nread == 2 && tagged[0] == 'o' && tagged[1] == 'k');
}
