/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
package org.fcitx.fcitx5.android.plugin.trongdong;

import android.app.Activity;
import android.app.AlertDialog;
import android.os.Bundle;

public final class PluginInfoActivity extends Activity {
    @Override protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        new AlertDialog.Builder(this)
            .setTitle("Trống Đồng")
            .setMessage("Bộ gõ tiếng Việt cho Fcitx5 Android.")
            .setPositiveButton(android.R.string.ok, (dialog, button) -> finish())
            .setOnDismissListener(dialog -> finish())
            .show();
    }
}
