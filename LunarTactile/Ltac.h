// SPDX-License-Identifier: MIT
#pragma once
#include <QJsonObject>
#include <QList>
#include <QVariantMap>

namespace Ltac {
struct Part { int offset; QVariantMap score; };
struct Document {
	QVariantMap score;
	int duration = 0;
	int blocks = 0;
	QList<Part> parts;
};
inline constexpr int MaxBytes = 1024 * 1024;
quint32 crc32c(QByteArrayView bytes);
QString library();
QString ringtones();
QString resolve(const QString &name);
bool decode(const QByteArray &bytes, Document &out, QString &error);
bool load(const QString &path, Document &out, QString &error);
bool compile(QJsonObject input, QByteArray &result, QString &error);
bool save(const QString &path, const QByteArray &bytes, QString &error);
}
