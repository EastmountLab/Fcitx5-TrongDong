/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Output codec identifiers shared by the policy, the eBPF daemon and the
 * uinput routes.  Plain C so keymap-c.c and the inventory header can use the
 * same numeric values as td::Codec. */
#pragma once
#include <stdint.h>

enum td_codec_id {
    TD_CODEC_UNICODE = 0,
    TD_CODEC_TCVN3,
    TD_CODEC_VNI_WINDOWS,
    TD_CODEC_UNICODE_NFD,
    TD_CODEC_VIQR,
    TD_CODEC_VISCII,
    TD_CODEC_WINDOWS_1258,
    TD_CODEC_VPS,
    TD_CODEC_BKHCM1,
    TD_CODEC_BKHCM2,
    TD_CODEC_VIETWARE_FULL,
    TD_CODEC_VIETWARE_X,
    TD_CODEC_NCR_DECIMAL,
    TD_CODEC_NCR_HEX,
    TD_CODEC_C_UNICODE,
    TD_CODEC_C_UTF8_OCTAL,
    TD_CODEC_COUNT
};
