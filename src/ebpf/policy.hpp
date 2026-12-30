/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "../codec-id.h"
#include "shm.h"
#include <cstdint>
#include <string>

namespace td {
struct AppKeymapPolicy {
    std::string app;
    uint8_t keymap = TD_EBPF_KEYMAP_UNSET;
    uint8_t codec = TD_EBPF_CODEC_UNSET;
};
} // namespace td
