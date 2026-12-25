/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "snapshot.hpp"
#include "text.hpp"

namespace td {
bool focused(const TdFrame& frame) { return (frame.flags & (TD_FOCUS | TD_SENSITIVE)) == TD_FOCUS; }
bool hasPreedit(const TdFrame& frame) { return (frame.flags & TD_PREEDIT) != 0; }
std::optional<string_view> view(TdBytes span, size_t max) {
    if (span.len == 0) {
        return string_view{};
    }
    if (span.len > max || !span.data) {
        return {};
    }
    const string_view text(span.data, span.len);
    if (text.find('\0') != text.npos || !utf8Valid(text)) {
        return {};
    }
    return text;
}
string_view application(const TdFrame& f) {
    const auto value = view(f.app, 1024);
    return value && !anyScalar(*value, control) ? *value : string_view{};
}
std::optional<Snapshot> snapshot(const TdFrame& f) {
    if (!focused(f) || !(f.flags & TD_SURROUNDING) || f.cursor != f.anchor) {
        return {};
    }
    const auto text = view(f.surrounding, maxSurround);
    if (text) {
        if (const auto at = byteAt(*text, f.cursor)) {
            return Snapshot{*text, *at, f.cursor, f.surrounding_revision};
        }
    }
    return {};
}

} // namespace td
