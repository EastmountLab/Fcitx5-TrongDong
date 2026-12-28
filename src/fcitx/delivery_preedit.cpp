/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "addon.hpp"
#include "log.hpp"

namespace td::frontend {
bool Addon::applyPreedit(InputContext& ic, Context& s, const TdPlan& p) {
    if (!p.commit_len)
        return finishFcitxPlan(ic, s, p, false);
    if (!commitFcitx(ic, s, p, true, false)) {
        if (!isPrivate(ic))
            TD_DEBUG("preedit: commit cancelled; input context no longer editable");
        return false;
    }
    return finishFcitxPlan(ic, s, p, true);
}
} // namespace td::frontend
