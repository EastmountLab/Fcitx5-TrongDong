// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <fcitxqtconfiguiplugin.h>

class DictionaryPlugin final : public fcitx::FcitxQtConfigUIPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID FcitxQtConfigUIFactoryInterface_iid FILE "plugin.json")

  public:
    fcitx::FcitxQtConfigUIWidget* create(const QString& key) override;
};
