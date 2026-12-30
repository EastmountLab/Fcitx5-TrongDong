/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include "policy/runtime.hpp"
#include "policy/text.hpp"

#include <string>
#include <string_view>

namespace td::frontend {

// Shared conversion and validation for frontends that apply a TdPlan through
// their own text-edit API.  The frontend remains responsible for transport,
// async completion, and mirroring its surrounding snapshot.
inline std::u32string planText(const TdPlan& plan) {
    std::u32string result;
    result.reserve(plan.commit_len);
    for (size_t at = 0; at < plan.commit_len;) {
        const auto scalar = scalarAt({plan.commit, plan.commit_len}, at);
        if (!scalar)
            return {};
        result.push_back(static_cast<char32_t>(scalar->first));
        at += scalar->second;
    }
    return result;
}

inline std::string utf8Text(std::u32string_view text) {
    std::string result;
    for (const auto scalar : text) {
        if (scalar <= 0x7f) {
            result.push_back(static_cast<char>(scalar));
        } else if (scalar <= 0x7ff) {
            result.push_back(static_cast<char>(0xc0 | (scalar >> 6)));
            result.push_back(static_cast<char>(0x80 | (scalar & 0x3f)));
        } else if (scalar <= 0xffff) {
            result.push_back(static_cast<char>(0xe0 | (scalar >> 12)));
            result.push_back(static_cast<char>(0x80 | ((scalar >> 6) & 0x3f)));
            result.push_back(static_cast<char>(0x80 | (scalar & 0x3f)));
        } else if (scalar <= 0x10ffff) {
            result.push_back(static_cast<char>(0xf0 | (scalar >> 18)));
            result.push_back(static_cast<char>(0x80 | ((scalar >> 12) & 0x3f)));
            result.push_back(static_cast<char>(0x80 | ((scalar >> 6) & 0x3f)));
            result.push_back(static_cast<char>(0x80 | (scalar & 0x3f)));
        } else {
            return {};
        }
    }
    return result;
}

class EditSink {
  public:
    virtual ~EditSink() = default;
    virtual bool apply(uint32_t erase, uint32_t eraseAfter, std::u32string_view text) = 0;
};

inline bool applyPlan(EditSink& sink, const TdPlan& plan) {
    if (plan.commit_len > sizeof(plan.commit) || plan.preedit_len > sizeof(plan.preedit) ||
        plan.suggestions_len > sizeof(plan.suggestions))
        return false;
    const auto text = planText(plan);
    if (plan.commit_len && text.empty())
        return false;
    return sink.apply(plan.erase, plan.erase_after, text);
}

} // namespace td::frontend
