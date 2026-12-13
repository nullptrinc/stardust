// SPDX-License-Identifier: MIT
#include "FocusTactile.h"
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <cmath>

namespace {
constexpr int maxBytes = 256 * 1024;

int millis(QJsonValue v) {
	double seconds = v.toDouble(-1);
	return seconds >= 0 && seconds <= 60 ? qRound(seconds * 1000) : -1;
}

bool readEvent(FocusTactilePattern &pattern, QJsonObject event) {
	const auto type = event.value("EventType").toString();
	const bool kick = type == "HapticTransient";
	if (!kick && type != "HapticContinuous") return false;
	int at = millis(event.value("Time"));
	auto params = event.value("EventParameters");
	if (!params.isUndefined() && !params.isArray()) return false;
	if (event.contains("EventWaveformPath") || (kick && event.contains("EventDuration"))) return false;
	double intensity = 1, sharpness = .5;
	for (const auto param : params.toArray()) {
		auto obj = param.toObject();
		auto key = obj.value("ParameterID").toString();
		double value = obj.value("ParameterValue").toDouble(-1);
		if (value < 0 || value > 1) return false;
		if (key == "HapticIntensity") intensity = value;
		else if (key == "HapticSharpness") sharpness = value;
		else return false;
	}
	double hz = 190 + 25 * sharpness;
	return kick ? pattern.kick(at, intensity, hz) :
		pattern.continuous(at, millis(event.value("EventDuration")), intensity, hz);
}

bool readCurve(FocusTactilePattern &pattern, QJsonObject curve) {
	auto key = curve.value("ParameterID").toString();
	int offset = millis(curve.value("Time"));
	auto points = curve.value("ParameterCurveControlPoints").toArray();
	if (offset < 0 || points.isEmpty()) return false;
	for (const auto point : points) {
		auto obj = point.toObject();
		int time = millis(obj.value("Time"));
		double value = obj.value("ParameterValue").toDouble(-2);
		if (time < 0 || value < -1 || value > 1) return false;
		if (key == "HapticIntensityControl") {
			if (!pattern.intensityAt(offset + time, value)) return false;
		} else if (key == "HapticSharpnessControl") {
			if (!pattern.frequencyOffsetAt(offset + time, value * 25)) return false;
		} else return false;
	}
	return true;
}
}

bool FocusTactilePattern::loadAhapFile(const QString &path) {
	QFile file(path);
	if (!QFileInfo(path).isFile() || !file.open(QIODevice::ReadOnly)) return false;
	const auto bytes = file.read(maxBytes + 1);
	return file.error() == QFile::NoError && bytes.size() <= maxBytes &&
		loadAhap(QString::fromUtf8(bytes));
}

bool FocusTactilePattern::loadAhap(const QString &json) {
	if (json.size() > maxBytes) return false;
	const auto bytes = json.toUtf8();
	if (bytes.size() > maxBytes) return false;
	const auto root = QJsonDocument::fromJson(bytes).object();
	return readAhap(root, false);
}

QVariantMap FocusTactilePattern::ahapScore(const QJsonObject &root) {
	FocusTactilePattern score;
	return score.readAhap(root, true) ? score.snapshot() : QVariantMap{};
}

bool FocusTactilePattern::readAhap(const QJsonObject &root, bool extended) {
	FocusTactilePattern next;
	if (extended) next.limit_ = 60000;
	double version = root.value("Version").toDouble();
	if (version != 1 && version != 1.1) return false;
	// Commit once, after the entire document has validated. In particular a
	// failed import must not invalidate an already prepared player.

	for (const auto item : root.value("Pattern").toArray()) {
		auto row = item.toObject();
		if (row.size() != 1) return false;
		if (row.contains("Event")) {
			if (!readEvent(next, row.value("Event").toObject())) return false;
		} else if (row.contains("ParameterCurve")) {
			if (!readCurve(next, row.value("ParameterCurve").toObject())) return false;
		} else return false;
	}
	if (next.events_.isEmpty() || (!extended &&
		QJsonDocument::fromVariant(next.snapshot()).toJson(QJsonDocument::Compact).size() > 6000))
		return false;
	duration_ = 0;
	limit_ = next.limit_;
	events_.swap(next.events_);
	intensity_.swap(next.intensity_);
	frequency_.swap(next.frequency_);
	emit changed();
	return true;
}
