/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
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
#include "config/app_profile.hpp"
#include "config/lexicon_editor.hpp"

namespace td::config {
FCITX_CONFIGURATION(
    AndroidEditors,
    OptionWithAnnotation<std::vector<AppProfile>, fcitx::ListDisplayOptionAnnotation> profiles{
        this, "Profiles", "Per-application profiles", {}, {}, {},
        fcitx::ListDisplayOptionAnnotation{"AppId"}};
    OptionWithAnnotation<std::vector<LexiconEntry>, fcitx::ListDisplayOptionAnnotation> rules{
        this, "Rules", "Macros and word rules", {}, {}, {},
        fcitx::ListDisplayOptionAnnotation{"Word"}};
    Option<std::vector<std::string>> words{this, "Words", "Dictionary words", {}};);

std::vector<std::string> androidLexiconOptionRows(const fcitx::RawConfig&);
} // namespace td::config
#endif
