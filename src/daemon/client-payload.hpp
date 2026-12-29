/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <cstdint>
#include <span>

namespace td {

inline bool clientObjectKnown(std::span<const uint32_t> ids, uint32_t object) {
    for (const auto id : ids)
        if (id == object)
            return true;
    return false;
}

/* The observer's client parser only uses these four message shapes. The
 * returned value is a copy limit, not a frame length. Discarded payload
 * still consumes its full declared size, even across fragmented records. */
inline uint32_t clientPayloadLimit(uint32_t opcode, uint32_t size, uint32_t object,
                                   std::span<const uint32_t> seats,
                                   std::span<const uint32_t> wmBases,
                                   std::span<const uint32_t> surfaces,
                                   std::span<const uint32_t> toplevels) {
    switch (opcode) {
    case 0:
        // Keep the existing bind heuristic even on an unknown object.
        // header fields (8) + longest recognized interface (12) + IDs (8).
        return size >= 16U ? 28U : 0U;
    case 1:
        return size == 12U && (clientObjectKnown(surfaces, object) || clientObjectKnown(seats, object))
            ? 4U : 0U;
    case 2:
        return size == 16U && clientObjectKnown(wmBases, object) ? 8U : 0U;
    case 3:
        // Length word plus the largest app ID accepted by the parser.
        return size >= 12U && clientObjectKnown(toplevels, object) ? 131U : 0U;
    default:
        return 0U;
    }
}

} // namespace td
