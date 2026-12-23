// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "config/localized_option.hpp"
#include <string>
#include <vector>

#ifndef TD_ANDROID_CONFIG
#ifdef __ANDROID__
#define TD_ANDROID_CONFIG 1
#else
#define TD_ANDROID_CONFIG 0
#endif
#endif

#if TD_ANDROID_CONFIG
namespace td::config {
FCITX_CONFIGURATION(
    AndroidEditors,
    TooltipOption<std::vector<std::string>> profiles{
        this, "Profiles", "Per-application profiles", {}, {}, {},
        fcitx::ToolTipAnnotation{
            "One CSV row per app: package,mode,encoding. Leave either override empty to use the default."}};
    TooltipOption<std::vector<std::string>> rules{
        this, "Rules", "Macros and word rules", {}, {}, {},
        fcitx::ToolTipAnnotation{
            "Examples: macro | dc | được, accept | hừm, keep_raw | fcitx5."}};
    Option<std::vector<std::string>> words{this, "Words", "Dictionary words", {}};);

std::vector<std::string> androidLexiconRows(const std::vector<std::string>&);
std::vector<std::string> lexiconFromAndroidRows(const std::vector<std::string>&);
} // namespace td::config
#endif
