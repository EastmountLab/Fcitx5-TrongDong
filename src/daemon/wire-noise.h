/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include <linux/types.h>

/* Call only on a proven Wayland message boundary. Recognize a complete
 * wl_display.delete_id, or a completion immediately followed by delete_id
 * for that same non-keyboard object. Neither can change observer state.
 * Never classify a partial or mixed write as noise. */
static __inline int td_wire_noise(const __u32 *w, __u32 n, __u32 keyboard)
{
    const __u32 delete_id = (12U << 16) | 1U;
    if (n == 12U)
        return w[0] == 1U && w[1] == delete_id && w[2] > 1U &&
               w[2] != keyboard && w[2] < 0xff000000U;
    if (n == 24U)
        return w[0] > 1U && w[0] != keyboard && w[0] < 0xff000000U &&
               w[1] == (12U << 16) && w[3] == 1U &&
               w[4] == delete_id && w[5] == w[0];
    return 0;
}
