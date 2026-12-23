// SPDX-License-Identifier: GPL-3.0-or-later
#include "editors.hpp"

#if TD_ANDROID_CONFIG
#include "policy/text.hpp"
#include <stdexcept>

namespace td::config {
namespace {
std::string_view ruleField(std::string_view& rest) {
    const auto separator = rest.find(" | ");
    const auto part = rest.substr(0, separator);
    rest = separator == rest.npos ? std::string_view{} : rest.substr(separator + 3);
    return td::trim(part);
}
}

std::vector<std::string> androidLexiconRows(const std::vector<std::string>& rows) {
    auto result = rows;
    for (auto& row : result) {
        size_t at = 0;
        for (int i = 0; i < 2 && (at = row.find('\t', at)) != std::string::npos; ++i) {
            row.replace(at, 1, " | ");
            at += 3;
        }
    }
    return result;
}

std::vector<std::string> lexiconFromAndroidRows(const std::vector<std::string>& rows) {
    std::vector<std::string> result;
    for (std::string_view row : rows) {
        if (td::trim(row).empty())
            continue;
        const auto kind = ruleField(row);
        const bool expands = kind == "macro" || kind == "explicit";
        if (!expands && kind != "accept" && kind != "keep_raw")
            throw std::invalid_argument("Unknown Android word rule");
        const auto word = expands ? ruleField(row) : td::trim(row);
        if (word.empty() || word.find_first_of("\t\n\r") != word.npos)
            throw std::invalid_argument("Invalid Android word rule");
        auto& line = result.emplace_back(kind);
        line += '\t';
        line += word;
        if (expands) {
            line += '\t';
            line += row;
        }
    }
    return result;
}
}
#endif
