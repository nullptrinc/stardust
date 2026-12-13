// SPDX-License-Identifier: MIT
#include "Ltac.h"
#include "FocusTactile.h"
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QtEndian>
#include <algorithm>
#include <cmath>

#ifndef LTAC_LIBRARY
#define LTAC_LIBRARY "/usr/share/stardust/tactile"
#endif

namespace Ltac {
namespace {
constexpr quint64 ns = 1000000; // nanoseconds per millisecond
constexpr int Header = 48, Block = 16, MaxMs = 60000;
constexpr quint16 Critical = 1, Profile = 2, Kick = 0x10, Continuous = 0x11,
	Level = 0x20, Pitch = 0x21, Index = 0xf0;
constexpr auto gainKey = "intensityMultiplier";
constexpr auto pitchKey = "frequencyOffsetHz";

template<typename T> void put(QByteArray &b, T value) {
	T encoded = qToLittleEndian(value);
	b.append(reinterpret_cast<const char *>(&encoded), sizeof(T));
}
template<typename T> T get(QByteArrayView b, qsizetype i) {
	return qFromLittleEndian<T>(b.data() + i);
}
void checksum(QByteArray &b, int pos) {
	qToLittleEndian(crc32c(b), b.data() + pos);
}
bool validCRC(QByteArray b, int pos) {
	quint32 expected = get<quint32>(b, pos);
	qToLittleEndian(quint32(0), b.data() + pos);
	return crc32c(b) == expected;
}
bool reject(QString &error, const QString &msg) {
	error = msg;
	return false;
}
int ms(quint64 t) {
	return t > MaxMs * ns || t % ns ? -1 : int(t / ns);
}
bool number(QJsonValue v, double lo, double hi) {
	return v.isDouble() && v.toDouble() >= lo && v.toDouble() <= hi;
}
struct Writer {
	QByteArray data = QByteArray(Header, 0), entries;
	quint64 count = 0;
	void block(quint16 type, const QByteArray &payload) {
		QByteArray row;
		put(row, type);
		put(row, Critical);
		put(row, quint32(0));
		put(row, quint64(payload.size()));
		row += payload;
		checksum(row, 4);
		data += row;
		data.append((8 - payload.size() % 8) % 8, char(0));
		++count;
	}
	QByteArray finish(int duration) {
		quint64 offset = data.size();
		QByteArray index;
		put(index, quint64(entries.size() / 16));
		block(Index, index + entries);
		QByteArray header("LTAC\x01\x00\x00\x00", 8);
		put(header, quint64(data.size()));
		put(header, quint64(duration) * ns);
		put(header, count);
		put(header, offset);
		data.replace(0, header.size(), header);
		checksum(data, 44);
		return data;
	}
};

double at(const QVariantList &points, int t) {
	auto a = points.first().toList();
	if (t <= a[0].toInt()) return a[1].toDouble();
	for (int i = 1; i < points.size(); ++i) {
		auto b = points[i].toList();
		if (t <= b[0].toInt())
			return a[1].toDouble() + (b[1].toDouble() - a[1].toDouble()) *
				(t - a[0].toInt()) / (b[0].toInt() - a[0].toInt());
		a = b;
	}
	return a[1].toDouble();
}

// Cut only in rests. Evaluate both edges so no segment depends on earlier state.
bool split(Document &doc, QString &error) {
	auto events = doc.score.value("events").toList();
	auto automation = doc.score.value("automation").toMap();
	int first = 0, origin = 0;
	while (first < events.size()) {
		int end = origin, limit = first, lastEnd = origin, budget = 0;
		for (int j = first; j < events.size() && j < first + 64; ++j) {
			auto event = events[j].toMap();
			int t = event["atMs"].toInt(), duration = event["durationMs"].toInt();
			budget += duration;
			if (t + duration - origin > 5000 || budget > 20000) break;
			end = qMax(end, t + duration);
			if (j + 1 == events.size() || events[j+1].toMap()["atMs"].toInt() - end >= 100) {
				limit = j + 1;
				lastEnd = end;
			}
		}
		if (limit == first || doc.parts.size() >= 16)
			return reject(error, "timeline requires a rest of at least 100 ms between streams");
		QVariantList local;
		for (int i = first; i < limit; ++i) {
			auto event = events[i].toMap();
			event["atMs"] = event["atMs"].toInt() - origin;
			local.append(event);
		}
		QVariantMap curves;
		for (auto it = automation.cbegin(); it != automation.cend(); ++it) {
			const auto pts = it.value().toList();
			QVariantList clipped;
			clipped.append(QVariant(QVariantList{0, at(pts, origin)}));
			for (const auto &raw : pts) {
				auto pt = raw.toList();
				const int t = pt[0].toInt();
				if (t > origin && t < lastEnd)
					clipped.append(QVariant(QVariantList{t-origin, pt[1]}));
			}
			clipped.append(QVariant(QVariantList{lastEnd-origin, at(pts, lastEnd)}));
			if (clipped.size() > 64) return reject(error, "curve exceeds 64 points per stream");
			curves.insert(it.key(), clipped);
		}
		QVariantMap part{{"events", local}, {"automation", curves}, {"profile", "dry+"}};
		if (QJsonDocument::fromVariant(part).toJson(QJsonDocument::Compact).size() > 6000)
			return reject(error, "stream exceeds Constellation message budget");
		doc.parts.append({origin, part});
		first = limit;
		if (first < events.size()) origin = events[first].toMap()["atMs"].toInt();
	}
	return true;
}
}

quint32 crc32c(QByteArrayView bytes) {
	quint32 crc = 0xffffffffu;
	for (unsigned char byte : bytes) {
		crc ^= byte;
		for (int i = 0; i < 8; ++i) crc = (crc >> 1) ^ ((crc & 1) ? 0x82f63b78u : 0u);
	}
	return ~crc;
}

QString ringtones() { return QString::fromUtf8(LTAC_RINGTONES); }
QString library() { return QString::fromUtf8(LTAC_LIBRARY); }
QString resolve(const QString &name) {
	if (name.contains('/') || (name.endsWith(".ltac") && QFileInfo(name).isFile())) return name;
	QString local = name.endsWith(".ltac") ? name : name + ".ltac";
	const auto track = QDir(ringtones()).filePath(local);
	return QFileInfo(track).isFile() ? track : QDir(library()).filePath(local);
}

bool compile(QJsonObject root, QByteArray &result, QString &error) {
	int duration = root.value("durationMs").toInt(-1);
	if (root.contains("durationMs") && (duration <= 0 || duration > MaxMs))
		return reject(error, "invalid durationMs");
	if (root.contains("Pattern")) {
		auto input = FocusTactilePattern::ahapScore(root);
		if (input.isEmpty()) return reject(error, "invalid or unsupported AHAP");
		root = QJsonObject::fromVariantMap(input);
	}
	if (root.contains("profile") && root["profile"].toString() != "dry+")
		return reject(error, "only dry+ is supported");
	const auto events = root.value("events").toArray();
	if (events.isEmpty() || events.size() > 1024) return reject(error, "invalid event count");
	Writer writer;
	QByteArray profile;
	put(profile, quint64(1));
	writer.block(Profile, profile);
	int end = 0, prev = -1;
	for (const auto raw : events) {
		auto e = raw.toObject();
		const bool kick = e["type"].toString() == "kick";
		if (!kick && e["type"].toString() != "continuous") return reject(error, "unknown event");
		int t = e["atMs"].toInt(-1);
		int len = e.contains("durationMs") ? e["durationMs"].toInt(-1) : (kick ? 30 : -1);
		auto hz = e.contains("hz") ? e.value("hz") : QJsonValue(205);
		auto gain = e.contains("intensity") ? e.value("intensity") : QJsonValue(1);
		if (t < 0 || t < prev || t > MaxMs || len < 30 || len > 5000 || len > MaxMs - t ||
				(kick && len != 30) || !number(hz,100,300) || !number(gain,0,1))
			return reject(error, "invalid timing, pitch or intensity");
		prev = t;
		end = qMax(end, t + len);
		put(writer.entries, t * ns);
		put(writer.entries, quint64(writer.data.size()));
		QByteArray body;
		put(body, t * ns);
		put(body, len * ns);
		put(body, quint16(qRound(hz.toDouble() * 128)));
		put(body, quint16(qRound(gain.toDouble() * 65535)));
		put(body, quint32(0));
		writer.block(kick ? Kick : Continuous, body);
	}
	if (root.contains("automation") && !root.value("automation").isObject())
		return reject(error, "invalid automation");
	const auto curves = root.value("automation").toObject();
	for (auto it = curves.begin(); it != curves.end(); ++it) {
		if (it.key() == "interpolation" && it.value().toString() == "linear") continue;
		if (it.key() == "timeBase" && it.value().toString() == "absoluteMs") continue;
		bool level = it.key() == gainKey;
		if (!level && it.key() != pitchKey) return reject(error, "unsupported automation");
		const auto points = it.value().toArray();
		if (points.isEmpty() || points.size() > 1024) return reject(error, "invalid point count");
		QByteArray body;
		put(body, quint64(points.size()));
		prev = -1;
		for (const auto point : points) {
			auto pair = point.toArray();
			int t = pair.size() == 2 ? pair[0].toInt(-1) : -1;
			if (t <= prev || t > MaxMs || !number(pair[1], level ? 0 : -200, level ? 1 : 200))
				return reject(error, "invalid control point");
			prev = t;
			end = qMax(end, t);
			put(body, t * ns);
			put(body, qint32(qRound(pair[1].toDouble() * 65536)));
			put(body, quint32(0));
		}
		writer.block(level ? Level : Pitch, body);
	}
	if (duration >= 0 && duration < end) return reject(error, "duration truncates timeline");
	auto bytes = writer.finish(qMax(duration, end));
	Document check;
	if (!decode(bytes, check, error)) return false;
	result = bytes;
	return true;
}

bool decode(const QByteArray &bytes, Document &out, QString &error) {
	if (bytes.size() < Header || bytes.size() > MaxBytes || !bytes.startsWith("LTAC") ||
			get<quint32>(bytes, 4) != 1 || get<quint32>(bytes, 40) ||
			get<quint64>(bytes, 8) != quint64(bytes.size()))
		return reject(error, "invalid LTAC header or version");
	if (!validCRC(bytes, 44)) return reject(error, "file CRC32C mismatch");
	Document doc;
	doc.duration = ms(get<quint64>(bytes, 16));
	auto count = get<quint64>(bytes, 24), index = get<quint64>(bytes, 32);
	if (doc.duration < 1 || count < 3 || count > 2048 || index >= quint64(bytes.size()) || index % 8)
		return reject(error, "invalid timeline or index offset");
	doc.blocks = int(count);
	qsizetype pos = Header;
	bool profile = false, indexed = false;
	QVariantList events;
	QVariantMap curves;
	QByteArray entries;
	int prev = -1;
	for (int n = 0; n < doc.blocks; ++n) {
		if (bytes.size() - pos < Block) return reject(error, "truncated TLV");
		auto type = get<quint16>(bytes, pos), flags = get<quint16>(bytes, pos+2);
		auto len = get<quint64>(bytes, pos+8);
		if ((flags & ~Critical) || len > quint64(bytes.size() - pos - Block))
			return reject(error, "invalid TLV length or flags");
		const auto size = Block + qsizetype(len);
		if (!validCRC(bytes.mid(pos, size), 4))
			return reject(error, QString("block %1 CRC32C mismatch").arg(n));
		const auto body = QByteArrayView(bytes).sliced(pos + Block, len);
		if (type == Profile) {
			if (profile || len != 8 || get<quint64>(body,0) != 1)
				return reject(error, "invalid playback profile");
			profile = true;
		} else if (type == Kick || type == Continuous) {
			if (len != 24 || events.size() >= 1024) return reject(error, "invalid event block");
			int t = ms(get<quint64>(body,0)), length = ms(get<quint64>(body,8));
			double hz = get<quint16>(body,16) / 128.;
			if (t < 0 || t < prev || length < 30 || length > 5000 || t + length > doc.duration ||
					(type == Kick && length != 30) || hz < 100 || hz > 300 || get<quint32>(body,20))
				return reject(error, "event out of range");
			prev = t;
			put(entries, t * ns);
			put(entries, quint64(pos));
			events.append(QVariantMap{{"type", type == Kick ? "kick" : "continuous"},
				{"atMs", t}, {"durationMs", length}, {"hz", hz},
				{"intensity", get<quint16>(body,18) / 65535.}});
		} else if (type == Level || type == Pitch) {
			const QString key = type == Level ? gainKey : pitchKey;
			if (curves.contains(key) || len < 24 || (len-8) % 16 || (len-8)/16 > 1024 ||
					get<quint64>(body,0) != (len-8)/16)
				return reject(error, "invalid curve block");
			QVariantList pts;
			int last = -1;
			for (qsizetype i = 8; i < body.size(); i += 16) {
				int t = ms(get<quint64>(body,i));
				double val = get<qint32>(body,i+8) / 65536.;
				if (t <= last || t > doc.duration || get<quint32>(body,i+12) ||
						(type == Level ? val < 0 || val > 1 : std::abs(val) > 200))
					return reject(error, "invalid curve point");
				pts.append(QVariant(QVariantList{t, val}));
				last = t;
			}
			curves.insert(key, pts);
		} else if (type == Index) {
			if (quint64(pos) != index || n != doc.blocks-1 || body.size() != 8 + entries.size() ||
					get<quint64>(body,0) != quint64(events.size()) || body.sliced(8) != entries)
				return reject(error, "event index mismatch");
			indexed = true;
		} else if (flags & Critical) return reject(error, "unsupported critical block");
		pos += size;
		while (pos % 8) {
			if (pos >= bytes.size() || bytes.at(pos++) != 0) return reject(error, "invalid padding");
		}
	}
	if (!indexed || !profile || events.isEmpty() || pos != bytes.size())
		return reject(error, "missing required block or trailing data");
	const auto pitch = curves.value(pitchKey).toList();
	if (!pitch.isEmpty()) {
		for (const auto &raw : events) {
			auto e = raw.toMap();
			int t = e["atMs"].toInt(), end = t + e["durationMs"].toInt();
			auto valid = [&](double offset) {
				double hz = e["hz"].toDouble() + offset;
				return hz >= 100 && hz <= 300;
			};
			if (!valid(at(pitch,t)) || !valid(at(pitch,end))) return reject(error, "pitch out of range");
			for (const auto &pt : pitch) {
				auto p = pt.toList();
				if (p[0].toInt() > t && p[0].toInt() < end && !valid(p[1].toDouble()))
					return reject(error, "pitch out of range");
			}
		}
	}
	doc.score = {{"profile","dry+"}, {"durationMs",doc.duration}, {"events",events}, {"automation",curves}};
	if (!split(doc, error)) return false;
	out = std::move(doc);
	return true;
}

bool load(const QString &path, Document &out, QString &error) {
	QFile f(resolve(path));
	if (!QFileInfo(f).isFile() || !f.open(QIODevice::ReadOnly)) return reject(error, "cannot open " + path);
	auto bytes = f.read(MaxBytes+1);
	if (f.error() != QFile::NoError) return reject(error, f.errorString());
	return decode(bytes, out, error);
}
bool save(const QString &path, const QByteArray &bytes, QString &error) {
	QSaveFile f(path);
	if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size() || !f.commit())
		return reject(error, f.errorString());
	return true;
}
}
