/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "device.hpp"

#include <algorithm>
#include <cstring>
#include <linux/uinput.h>
#include <sys/ioctl.h>

namespace td::uinput {
bool createKeyboard(int fd) {
    unsigned version = 0;
    if (ioctl(fd, UI_GET_VERSION, &version) != 0 || version < 5 ||
        ioctl(fd, UI_SET_EVBIT, EV_KEY) != 0 || ioctl(fd, UI_SET_KEYBIT, KEY_BACKSPACE) != 0)
        return false;
    // udev recognises a keyboard only if this low keycode range is complete.
    // Left Ctrl is advertised for classification, not admitted by encodeBatch.
    for (const auto key : {uint16_t(KEY_ESC), uint16_t(KEY_TAB), uint16_t(KEY_ENTER),
                           uint16_t(KEY_LEFTCTRL), modifierKeys[0], modifierKeys[1], modifierKeys[2]})
        if (ioctl(fd, UI_SET_KEYBIT, key) != 0)
            return false;
    for (uint16_t key = KEY_1; key <= KEY_MAX; ++key)
        if (textKey(key) && ioctl(fd, UI_SET_KEYBIT, key) != 0)
            return false;
    uinput_setup setup{};
    setup.id = {BUS_VIRTUAL, 0, 0, 1};
    std::strcpy(setup.name, "TrongDong output keyboard");
    return ioctl(fd, UI_DEV_SETUP, &setup) == 0 && ioctl(fd, UI_DEV_CREATE) == 0;
}
bool encodeBatch(unsigned erase, std::span<const Chord> keys, std::span<input_event> output,
                 size_t& used) {
    used = 0;
    if (erase > maxErase || keys.size() > maxKeys || (!erase && keys.empty()) ||
        output.size() < 3 * erase + 9 * keys.size() ||
        !std::ranges::all_of(keys, [](const Chord& key) {
            return textKey(key.key) && (key.mods & ~(Shift | Level3 | Level5)) == 0;
        }))
        return false;
    auto event = [&](uint16_t type, uint16_t code, int32_t value) {
        auto& dst = output[used++];
        dst = {};
        dst.type = type;
        dst.code = code;
        dst.value = value;
    };
    auto chord = [&](Chord key) {
        for (size_t i = 0; i < modifierKeys.size(); ++i)
            if (key.mods & (1U << i))
                event(EV_KEY, modifierKeys[i], 1);
        event(EV_KEY, key.key, 1);
        event(EV_KEY, key.key, 0);
        for (size_t i = modifierKeys.size(); i-- > 0;)
            if (key.mods & (1U << i))
                event(EV_KEY, modifierKeys[i], 0);
        event(EV_SYN, SYN_REPORT, 0);
    };
    for (unsigned i = 0; i < erase; ++i)
        chord({KEY_BACKSPACE, 0});
    for (auto key : keys)
        chord(key);
    return true;
}
} // namespace td::uinput
