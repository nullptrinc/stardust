// SPDX-License-Identifier: MIT
// Usage: tactile-ahap-test rhythm.ahap [--export]
#include <LunarTactile/FocusTactile.h>
#include <QCoreApplication>
#include <QJsonDocument>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QTimer>
#include <cstdio>

int main(int argc, char **argv) {
	QCoreApplication app(argc, argv);
	if (argc < 2) return 1;
	FocusTactilePattern pattern;
	if (!pattern.loadAhapFile(QString::fromLocal8Bit(argv[1]))) return 2;
	auto before = pattern.snapshot();
	for (const auto input : {"{", "{}", R"({"Version":1,"Pattern":[]})",
			R"({"Version":1,"Pattern":[{"Event":{"EventType":"AudioContinuous","Time":0}}]})",
			R"({"Version":1,"Pattern":[{"Event":{"EventType":"HapticTransient","Time":5}}]})"}) {
		if (pattern.loadAhap(input) || pattern.snapshot() != before) return 3;
	}
	if (argc == 3 && QByteArray(argv[2]) == "--export") {
		puts(QJsonDocument::fromVariant(before).toJson(QJsonDocument::Compact).constData());
		return 0;
	}
	registerFocusTactileTypes();
	QQmlEngine engine;
	QQmlComponent component(&engine);
	component.setData(R"(
		import LunarTactile 1.0
		FocusTactilePlayer {
			function load(path) { return pattern.loadAhapFile(path) }
			function schedule() { return playAt(FocusTactile.nowMs() + 180) }
		}
	)", QUrl());
	std::unique_ptr<QObject> root(component.create());
	auto *p = qobject_cast<FocusTactilePlayer *>(root.get());
	if (!p) { qCritical() << component.errors(); return 4; }
	QVariant ok;
	if (!QMetaObject::invokeMethod(p, "load", Q_RETURN_ARG(QVariant, ok),
			Q_ARG(QVariant, QVariant(QString::fromLocal8Bit(argv[1])))) || !ok.toBool() ||
			p->pattern()->snapshot() != before) return 5;
	qint64 deadline = 0;
	int stops = 0;
	QObject::connect(p, &FocusTactilePlayer::prepared, &app, [&] {
		if (!p->playAt(FocusTactile::nowMs() + 500) || !p->stop()) app.exit(6);
	});
	QObject::connect(p, &FocusTactilePlayer::stopped, &app, [&] {
		++stops;
		deadline = FocusTactile::nowMs() + 180;
		if (!QMetaObject::invokeMethod(p, "schedule", Q_RETURN_ARG(QVariant, ok)) ||
				!ok.toBool() || p->state() != FocusTactilePlayer::Scheduled) app.exit(7);
	});
	QObject::connect(p, &FocusTactilePlayer::started, &app, [&] {
		auto late = FocusTactile::nowMs() - deadline;
		printf("start acknowledgement %+lld ms relative to target\n", (long long)late);
		auto dispatch = p->lastDispatchMs() - deadline;
		printf("driver command %+lld ms relative to target\n", (long long)dispatch);
		if (dispatch < 0 || dispatch > late || late > 250 || stops != 1) app.exit(8);
	});
	QObject::connect(p, &FocusTactilePlayer::failed, &app, [&](int err, QString msg) {
		qCritical() << err << msg;
		app.exit(9);
	});
	QObject::connect(p, &FocusTactilePlayer::finished, &app, [&] {
		puts("AHAP finished");
		app.exit(0);
	});
	QTimer::singleShot(6500, &app, [&] { app.exit(10); });
	QTimer::singleShot(0, p, [&] { if (!p->prepare()) app.exit(11); });
	return app.exec();
}
