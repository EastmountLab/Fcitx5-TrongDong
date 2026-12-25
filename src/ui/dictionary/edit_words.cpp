/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "editor.hpp"
#include <QInputDialog>
#include <QLineEdit>
#include <QPushButton>
#include <QListView>
#include <QMessageBox>
#include <QSortFilterProxyModel>
#include <QStringListModel>
#include <algorithm>

namespace td::dictionary_ui {
QString Editor::prompt(const QString& value) {
    bool accepted = false;
    auto word = QInputDialog::getText(this, value.isEmpty() ? add_->text() : edit_->text(),
                                      label("Word", "Từ"), QLineEdit::Normal, value, &accepted);
    if (!accepted)
        return {};
    word = word.trimmed().normalized(QString::NormalizationForm_C);
    if (word == value)
        return {};
    if (word.isEmpty() || word.toUtf8().size() > 65535 ||
        std::any_of(word.begin(), word.end(), [](QChar c) {
            return c.isSpace() || c.category() == QChar::Other_Control;
        })) {
        QMessageBox::warning(this, title(), label("Enter a single word.", "Chỉ nhập một từ."));
        return {};
    }
    if (model_->stringList().contains(word)) {
        QMessageBox::information(this, title(), label("That word is already in the dictionary.",
                                                       "Từ này đã có trong từ điển."));
        return {};
    }
    return word;
}

void Editor::add() {
    if (auto word = prompt(); !word.isEmpty()) {
        auto words = model_->stringList();
        words.push_back(word);
        model_->setStringList(words);
        model_->sort(0);
        search_->clear();
        const auto added = filter_->mapFromSource(model_->index(model_->stringList().indexOf(word)));
        list_->setCurrentIndex(added);
        list_->scrollTo(added);
        setDirty();
    }
}

void Editor::edit() {
    const auto selection = list_->selectionModel()->selectedRows();
    if (selection.size() != 1)
        return;
    const auto index = filter_->mapToSource(selection.front());
    if (auto word = prompt(index.data().toString()); !word.isEmpty()) {
        model_->setData(index, word);
        model_->sort(0);
        setDirty();
    }
}

void Editor::remove() {
    if (!loaded_ || restore_)
        return;
    QList<int> rows;
    for (const auto& selected : list_->selectionModel()->selectedRows())
        rows.push_back(filter_->mapToSource(selected).row());
    if (rows.isEmpty())
        return;
    std::sort(rows.begin(), rows.end(), std::greater<>());
    for (int row : rows)
        model_->removeRow(row);
    setDirty();
}

void Editor::restore() {
    if (QMessageBox::question(this, title(),
            label("Discard your edits and restore the original dictionary when you save?",
                  "Bỏ các chỉnh sửa và dùng lại từ điển gốc khi lưu?")) != QMessageBox::Yes)
        return;
    restore_ = true;
    setDirty();
}
} // namespace td::dictionary_ui
