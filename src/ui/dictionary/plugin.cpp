/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "plugin.hpp"
#include "editor.hpp"

fcitx::FcitxQtConfigUIWidget* DictionaryPlugin::create(const QString& key) {
    return key == QStringLiteral("dictionary-gui") ? new td::dictionary_ui::Editor : nullptr;
}
