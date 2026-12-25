/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "../../policy/word_file.hpp"
#include <QByteArray>
#include <QStringList>
#include <optional>

namespace td::dictionary_ui {
std::optional<QStringList> parseWordText(const QByteArray& bytes);
QByteArray serializeWordText(const QStringList& words);
}
