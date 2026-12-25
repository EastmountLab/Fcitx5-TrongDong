/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "store.hpp"
#include <fcitxqtconfiguiwidget.h>

class QLabel;
class QLineEdit;
class QListView;
class QPushButton;
class QSortFilterProxyModel;
class QStringListModel;

namespace td::dictionary_ui {
class Editor final : public fcitx::FcitxQtConfigUIWidget {
  public:
    Editor();
    QString title() override;
    QString icon() override;
    void load() override;
    void save() override;

  private:
    QString label(const char* en, const char* vi) const;
    void localize();
    void refresh();
    void add();
    void edit();
    void remove();
    void restore();
    void importWords();
    void exportWords();
    void setDirty();
    QString prompt(const QString& value = {});
    void notifyFailure(const char* details = nullptr);

    Snapshot snapshot_;
    bool loaded_ = false;
    bool restore_ = false;
    QStringListModel* model_;
    QSortFilterProxyModel* filter_;
    QLineEdit* search_;
    QListView* list_;
    QPushButton* add_;
    QPushButton* edit_;
    QPushButton* remove_;
    QPushButton* restoreButton_;
    QPushButton* import_;
    QPushButton* export_;
    QLabel* summary_;
};
}
