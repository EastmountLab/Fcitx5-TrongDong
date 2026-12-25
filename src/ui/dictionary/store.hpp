/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include <QString>

namespace td::dictionary_ui {
struct Snapshot {
    QString text;
    QString source;
    bool vietnamese = false;
    bool edited = false;
};

Snapshot load();
bool save(const Snapshot& original, const QString& text, bool restore);
}
