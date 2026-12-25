/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "store.hpp"
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVariant>
#include <QSet>
#include <stdexcept>

namespace td::dictionary_ui {
namespace {
const QString uri = QStringLiteral("fcitx://config/addon/trongdong/dictionary-model");

QDBusMessage request(const QString& method, QVariantList args) {
    auto message = QDBusMessage::createMethodCall(
        QStringLiteral("org.fcitx.Fcitx5"), QStringLiteral("/controller"),
        QStringLiteral("org.fcitx.Fcitx.Controller1"), method);
    message.setArguments(std::move(args));
    auto reply = QDBusConnection::sessionBus().call(message, QDBus::Block, 3000);
    if (reply.type() == QDBusMessage::ErrorMessage)
        throw std::runtime_error(reply.errorMessage().toStdString());
    return reply;
}

QSet<QString> wordSet(const QString& text) {
    const auto words = text.split(u'\n', Qt::SkipEmptyParts);
    return {words.begin(), words.end()};
}
} // namespace

Snapshot load() {
    const auto reply = request(QStringLiteral("GetConfig"), {uri});
    if (reply.arguments().isEmpty())
        throw std::runtime_error("Fcitx returned no dictionary");
    const auto value = reply.arguments().front().value<QDBusVariant>().variant();
    const auto map = qdbus_cast<QVariantMap>(value);
    if (!map.contains(QStringLiteral("Source")) || !map.contains(QStringLiteral("Text")))
        throw std::runtime_error("Fcitx returned an incomplete dictionary");
    return {map.value(QStringLiteral("Text")).toString(),
            map.value(QStringLiteral("Source")).toString(),
            map.value(QStringLiteral("Language")).toString() == QStringLiteral("Vi"),
            map.value(QStringLiteral("Edited")).toString() == QStringLiteral("True")};
}

bool save(const Snapshot& original, const QString& text, bool restore) {
    const auto now = load();
    if (original.source != now.source || original.text != now.text || original.edited != now.edited)
        return false;
    QVariantMap data{{QStringLiteral("Source"), original.source},
                     {QStringLiteral("Before"), original.text},
                     {QStringLiteral("Text"), text},
                     {QStringLiteral("Restore"), restore ? QStringLiteral("True") : QStringLiteral("False")}};
    request(QStringLiteral("SetConfig"), {uri, QVariant::fromValue(QDBusVariant(data))});
    const auto actual = load();
    return actual.source == now.source &&
           (restore ? !actual.edited : wordSet(actual.text) == wordSet(text));
}
}
