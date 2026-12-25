/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "editor.hpp"
#include "word_text.hpp"
#include <QFileDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QStringListModel>

namespace td::dictionary_ui {
void Editor::importWords() {
    const auto path = QFileDialog::getOpenFileName(
        this, label("Import dictionary", "Nhập từ điển"), {},
        label("Word lists (*.txt);;All files (*)", "Danh sách từ (*.txt);;Tất cả tệp (*)"));
    if (path.isEmpty())
        return;
    QFile file(path);
    QByteArray bytes;
    if (file.open(QIODevice::ReadOnly))
        bytes = file.read(maxConfig + 1);
    if (file.error() != QFileDevice::NoError) {
        QMessageBox::warning(this, title(), file.errorString());
        return;
    }
    auto words = parseWordText(bytes);
    if (!words) {
        QMessageBox::warning(this, title(),
            label("Use a UTF-8 file up to 4 MiB with one word per line.",
                  "Dùng tệp UTF-8 tối đa 4 MiB, mỗi dòng một từ."));
        return;
    }
    QMessageBox choice(QMessageBox::Question, title(),
        label("Merge %1 imported words with the current list, or replace it?",
              "Gộp %1 từ vừa nhập vào danh sách hiện tại hay thay cả danh sách?")
            .arg(words->size()), QMessageBox::Cancel, this);
    auto* merge = choice.addButton(label("Merge", "Gộp"), QMessageBox::AcceptRole);
    auto* replace = choice.addButton(label("Replace", "Thay thế"), QMessageBox::DestructiveRole);
    choice.setDefaultButton(merge);
    choice.exec();
    if (choice.clickedButton() == merge) {
        words->append(model_->stringList());
        words->removeDuplicates();
        words->sort();
    } else if (choice.clickedButton() != replace) {
        return;
    }
    if (serializeWordText(*words).size() > static_cast<qsizetype>(maxConfig)) {
        QMessageBox::warning(this, title(),
            label("The resulting word list is larger than 4 MiB.",
                  "Danh sách từ sau khi nhập vượt quá 4 MiB."));
        return;
    }
    if (*words != model_->stringList()) {
        model_->setStringList(*words);
        search_->clear();
        setDirty();
    }
}

void Editor::exportWords() {
    QFileDialog dialog(this, label("Export dictionary", "Xuất từ điển"),
                       QStringLiteral("trongdong-dictionary.txt"),
                       label("Word lists (*.txt)", "Danh sách từ (*.txt)"));
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setDefaultSuffix(QStringLiteral("txt"));
    if (dialog.exec() != QDialog::Accepted)
        return;
    const auto bytes = serializeWordText(model_->stringList());
    QSaveFile file(dialog.selectedFiles().front());
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        QMessageBox::warning(this, title(), file.errorString());
}
}
