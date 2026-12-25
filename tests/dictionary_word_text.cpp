/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "word_text.hpp"

int main() {
    using namespace td::dictionary_ui;
    const auto words = parseWordText(QByteArray("\xef\xbb\xbf") +
        QStringLiteral("  tiếng \r\n\nđồng\r\ntiếng\r\n").toUtf8());
    if (!words || *words != QStringList{QStringLiteral("tiếng"), QStringLiteral("đồng")})
        return 1;
    if (parseWordText(serializeWordText(*words)) != words)
        return 2;
    if (parseWordText("hai từ") || parseWordText("\xc3") || parseWordText(QByteArray("a\0b", 3)))
        return 3;
    if (parseWordText(QByteArray(65536, 'a')) || parseWordText(QByteArray(td::maxConfig + 1, '\n')))
        return 4;
    if (parseWordText("") != std::optional<QStringList>{QStringList{}})
        return 5;
}
