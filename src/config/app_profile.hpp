/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "localized_option.hpp"
#include "policy/runtime.hpp"
#include <cstdint>
#include <fcitx-config/configuration.h>
#include <fcitx-config/enum.h>
#include <fcitx-config/option.h>
#include <string>
#include <vector>

namespace td::config {
enum class ProfileMode : uint8_t {
    Default,
    Preedit,
    Surrounding,
#if TD_WITH_EBPF
    Ebpf,
#endif
#if TD_WITH_UINPUT
    Uinput,
#endif
};
#if TD_WITH_EBPF && TD_WITH_UINPUT
FCITX_CONFIG_ENUM_NAME(ProfileMode, "Default", "Preedit", "Surrounding", "eBPF", "uinput")
#elif TD_WITH_EBPF
FCITX_CONFIG_ENUM_NAME(ProfileMode, "Default", "Preedit", "Surrounding", "eBPF")
#elif TD_WITH_UINPUT
FCITX_CONFIG_ENUM_NAME(ProfileMode, "Default", "Preedit", "Surrounding", "uinput")
#else
FCITX_CONFIG_ENUM_NAME(ProfileMode, "Default", "Preedit", "Surrounding")
#endif

enum class ProfileEncoding : uint8_t {
    Default,
    Unicode,
    Tcvn3,
    VniWindows,
    UnicodeNfd,
    Viqr,
    Viscii,
    Windows1258,
    Vps,
    Bkhcm1,
    Bkhcm2,
    VietwareFull,
    VietwareX,
    NcrDecimal,
    NcrHex,
    CUnicode,
    CUtf8Octal
};
FCITX_CONFIG_ENUM_NAME(ProfileEncoding, "Default", "Unicode", "TCVN3", "VNI Windows", "Unicode NFD",
                       "VIQR", "VISCII", "Windows 1258", "VPS", "BKHCM 1", "BKHCM 2",
                       "Vietware Full", "Vietware X", "NCR Decimal", "NCR Hex", "C Unicode Escape",
                       "C UTF-8 Octal")

#if TD_WITH_DIRECT
enum class ProfileFallback : uint8_t { Default, Passthrough, Preedit, Surrounding };
FCITX_CONFIG_ENUM_NAME(ProfileFallback, "Default", "Passthrough", "Preedit", "Surrounding")
#endif

#if TD_WITH_EBPF
enum class ProfileKeymap : uint8_t { Default, Auto, Extended };
FCITX_CONFIG_ENUM_NAME(ProfileKeymap, "Default", "Auto", "Extended")

enum class ProfileErase : uint8_t { Default, Scalar, Grapheme };
FCITX_CONFIG_ENUM_NAME(ProfileErase, "Default", "Scalar", "Grapheme")
#endif

enum class ProfileToggle : uint8_t { Default, Off, On };
FCITX_CONFIG_ENUM_NAME(ProfileToggle, "Default", "Off", "On")

enum class ProfileRestore : uint8_t { Default, Off, OnCommit, Immediate };
FCITX_CONFIG_ENUM_NAME(ProfileRestore, "Default", "Off", "OnCommit", "Immediate")

FCITX_CONFIGURATION(
    AppTypingProfile,
    TooltipEnum<ProfileToggle> suggestions{this,
                                           "Suggestions",
                                           "Word suggestions",
                                           ProfileToggle::Default,
                                           {},
                                           {},
                                           EnumTooltip{"Default uses the global setting."}};
    TooltipEnum<ProfileToggle> macrosAuto{this,
                                          "MacrosAuto",
                                          "Auto-expand macros",
                                          ProfileToggle::Default,
                                          {},
                                          {},
                                          EnumTooltip{"Default uses the global setting."}};
    TooltipEnum<ProfileRestore> restore{this,
                                        "Restore",
                                        "Restore invalid input",
                                        ProfileRestore::Default,
                                        {},
                                        {},
                                        EnumTooltip{"Default uses the global setting."}};);

#if TD_WITH_EBPF
FCITX_CONFIGURATION(
    EbpfProfile, TooltipEnum<ProfileKeymap> keymap{this,
                                                   "Keymap",
                                                   "eBPF Wayland keymap",
                                                   ProfileKeymap::Default,
                                                   {},
                                                   {},
                                                   EnumTooltip{"Default uses the global keymap."}};
    TooltipEnum<ProfileErase> erase{
        this,
        "Erase",
        "eBPF NFD erase unit",
        ProfileErase::Default,
        {},
        {},
        EnumTooltip{"Default deletes whole characters with their combining marks."}};);
#define TD_OPTIONAL_PROFILE_FIELDS Option<EbpfProfile> ebpf{this, "Ebpf", "eBPF"};
#else
#define TD_OPTIONAL_PROFILE_FIELDS
#endif

#if TD_WITH_DIRECT
#define TD_PROFILE_FALLBACK                                                                        \
    TooltipEnum<ProfileFallback> fallback{this,                                                    \
                                          "Fallback",                                              \
                                          "Fallback",                                              \
                                          ProfileFallback::Default,                                \
                                          {},                                                      \
                                          {},                                                      \
                                          EnumTooltip{"Default uses the global fallback."}};
#else
#define TD_PROFILE_FALLBACK
#endif
FCITX_CONFIGURATION(AppProfile, Option<std::string> appId{this, "AppId", "App ID", {}};
                    TooltipEnum<ProfileMode> mode{this,
                                                  "Mode",
                                                  "Mode",
                                                  ProfileMode::Default,
                                                  {},
                                                  {},
                                                  EnumTooltip{"Default uses the global mode."}};
                    TooltipEnum<ProfileEncoding> encoding{
                        this,
                        "Encoding",
                        "Encoding",
                        ProfileEncoding::Default,
                        {},
                        {},
                        EnumTooltip{"Default uses the global encoding."}};
                    Option<AppTypingProfile> typing{this, "Typing", "Typing"};
                    TD_PROFILE_FALLBACK TD_OPTIONAL_PROFILE_FIELDS);
#undef TD_PROFILE_FALLBACK
#undef TD_OPTIONAL_PROFILE_FIELDS
inline constexpr auto appProfileEditorPath = "app-profiles";
inline constexpr auto appProfileEditorUri = "fcitx://config/addon/trongdong/app-profiles";

FCITX_CONFIGURATION(
    AppProfilesSettings,
    OptionWithAnnotation<std::vector<AppProfile>, fcitx::ListDisplayOptionAnnotation> appProfiles{
        this,
        "AppProfiles",
        "Per-application profiles",
        {},
        {},
        {},
        fcitx::ListDisplayOptionAnnotation{"AppId"}};);
} // namespace td::config
