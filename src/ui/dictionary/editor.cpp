/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "editor.hpp"
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMessageBox>
#include <QPushButton>
#include <QShortcut>
#include <QSortFilterProxyModel>
#include <QStringListModel>
#include <QVBoxLayout>
#include <algorithm>

namespace td::dictionary_ui {
namespace {
QString folded(const QString& text) {
    QString result;
    for (const auto c : text.toCaseFolded().normalized(QString::NormalizationForm_D)) {
        if (c.category() != QChar::Mark_NonSpacing)
            result += c == u'đ' ? QChar(u'd') : c;
    }
    return result;
}

class SearchFilter final : public QSortFilterProxyModel {
  public:
    using QSortFilterProxyModel::QSortFilterProxyModel;
    void setQuery(const QString& query) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        beginFilterChange();
#endif
        query_ = folded(query.trimmed());
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        endFilterChange(Direction::Rows);
#else
        invalidateFilter();
#endif
    }

  protected:
    bool filterAcceptsRow(int row, const QModelIndex& parent) const override {
        const auto value = sourceModel()->index(row, 0, parent).data().toString();
        return folded(value).contains(query_);
    }
    QString query_;
};
} // namespace

Editor::Editor()
    : model_(new QStringListModel(this)), filter_(new SearchFilter(this)),
      search_(new QLineEdit(this)), list_(new QListView(this)),
      add_(new QPushButton(this)), edit_(new QPushButton(this)),
      remove_(new QPushButton(this)), restoreButton_(new QPushButton(this)),
      import_(new QPushButton(this)), export_(new QPushButton(this)),
      summary_(new QLabel(this)) {
    resize(560, 440);
    setMinimumSize(420, 300);
    auto* layout = new QVBoxLayout(this);
    auto* actions = new QHBoxLayout;
    for (auto* button : {add_, edit_, remove_, restoreButton_})
        button->setAutoDefault(false);
    for (auto* button : {add_, edit_, remove_})
        actions->addWidget(button);
    actions->addStretch();
    actions->addWidget(restoreButton_);
    layout->addWidget(search_);
    layout->addLayout(actions);
    layout->addWidget(list_, 1);
    auto* files = new QHBoxLayout;
    files->addWidget(summary_, 1);
    for (auto* button : {import_, export_}) {
        button->setAutoDefault(false);
        files->addWidget(button);
    }
    layout->addLayout(files);
    filter_->setSourceModel(model_);
    list_->setModel(filter_);
    list_->setUniformItemSizes(true);
    list_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    list_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    search_->setClearButtonEnabled(true);
    connect(search_, &QLineEdit::textChanged, this, [this](const QString& query) {
        static_cast<SearchFilter*>(filter_)->setQuery(query);
        refresh();
    });
    connect(list_->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] { refresh(); });
    connect(list_, &QListView::doubleClicked, this, [this] { edit(); });
    connect(add_, &QPushButton::clicked, this, [this] { add(); });
    connect(edit_, &QPushButton::clicked, this, [this] { edit(); });
    connect(remove_, &QPushButton::clicked, this, [this] { remove(); });
    connect(restoreButton_, &QPushButton::clicked, this, [this] { restore(); });
    connect(new QShortcut(QKeySequence::Find, this), &QShortcut::activated, search_,
            qOverload<>(&QLineEdit::setFocus));
    auto* deleteKey = new QShortcut(QKeySequence::Delete, list_);
    deleteKey->setContext(Qt::WidgetShortcut);
    connect(deleteKey,
            &QShortcut::activated, this, [this] { remove(); });
    connect(import_, &QPushButton::clicked, this, [this] { importWords(); });
    connect(export_, &QPushButton::clicked, this, [this] { exportWords(); });
    load();
    search_->setFocus();
}

QString Editor::label(const char* en, const char* vi) const {
    return QString::fromUtf8(snapshot_.vietnamese ? vi : en);
}
QString Editor::title() { return label("Vietnamese dictionary", "Từ điển tiếng Việt"); }
QString Editor::icon() { return QStringLiteral("fcitx-trongdong"); }

void Editor::localize() {
    search_->setPlaceholderText(label("Search words", "Tìm từ"));
    search_->setAccessibleName(search_->placeholderText());
    list_->setAccessibleName(title());
    add_->setText(label("Add word…", "Thêm từ…"));
    edit_->setText(label("Edit…", "Sửa…"));
    remove_->setText(label("Delete", "Xóa"));
    import_->setText(label("Import…", "Nhập…"));
    export_->setText(label("Export…", "Xuất…"));
    restoreButton_->setText(label("Restore original", "Dùng lại từ điển gốc"));
}

void Editor::refresh() {
    const auto count = list_->selectionModel()->selectedRows().size();
    add_->setEnabled(loaded_ && !restore_);
    edit_->setEnabled(loaded_ && !restore_ && count == 1);
    remove_->setEnabled(loaded_ && !restore_ && count != 0);
    list_->setEnabled(loaded_ && !restore_);
    import_->setEnabled(loaded_ && !restore_);
    export_->setEnabled(loaded_ && !restore_);
    search_->setEnabled(loaded_ && !restore_);
    restoreButton_->setEnabled(loaded_ && !restore_ && snapshot_.edited);
    summary_->setText(restore_
        ? label("The original dictionary will be restored when you save.",
                "Từ điển gốc sẽ được khôi phục khi lưu.")
        : label("%1 of %2 words", "%1 / %2 từ").arg(filter_->rowCount()).arg(model_->rowCount()));
}

void Editor::load() {
    try {
        snapshot_ = dictionary_ui::load();
        loaded_ = true;
        restore_ = false;
        model_->setStringList(snapshot_.text.split(u'\n', Qt::SkipEmptyParts));
        localize();
        refresh();
        changed(false);
    } catch (const std::exception& error) {
        localize();
        refresh();
        notifyFailure(error.what());
    }
}

void Editor::save() {
    if (!loaded_)
        return;
    const auto words = model_->stringList();
    auto text = words.join(u'\n');
    if (!words.isEmpty())
        text += u'\n';
    try {
        if (!dictionary_ui::save(snapshot_, text, restore_)) {
            notifyFailure();
            return;
        }
    } catch (const std::exception& error) {
        notifyFailure(error.what());
        return;
    }
    load();
}

void Editor::setDirty() {
    refresh();
    changed(true);
}
void Editor::notifyFailure(const char* details) {
    auto message = label("Could not update the dictionary. Reopen the editor if it changed elsewhere.",
                         "Không thể cập nhật từ điển. Hãy mở lại nếu từ điển vừa thay đổi ở nơi khác.");
    if (details)
        message += QStringLiteral("\n\n") + QString::fromUtf8(details);
    QMessageBox::warning(this, title(), message);
}
} // namespace td::dictionary_ui
