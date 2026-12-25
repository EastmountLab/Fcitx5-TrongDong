/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "word_text.hpp"
#include <QStringDecoder>
#include <algorithm>

namespace td::dictionary_ui {
std::optional<QStringList> parseWordText(const QByteArray& bytes) {
    if (bytes.size() > static_cast<qsizetype>(maxConfig))
        return std::nullopt;
    QStringDecoder utf8(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    const QString text = utf8(bytes);
    if (utf8.hasError())
        return std::nullopt;
    QStringList words;
    for (const auto& line : QStringView(text).split(u'\n')) {
        const auto word = line.trimmed().toString().normalized(QString::NormalizationForm_C);
        if (word.isEmpty())
            continue;
        if (word.toUtf8().size() > 65535 ||
            std::any_of(word.begin(), word.end(), [](QChar c) {
                return c.isSpace() || c.category() == QChar::Other_Control;
            }))
            return std::nullopt;
        words.append(word);
    }
    words.removeDuplicates();
    words.sort();
    return words;
}

QByteArray serializeWordText(const QStringList& words) {
    if (words.isEmpty())
        return {};
    return words.join(u'\n').toUtf8() + '\n';
}
}
