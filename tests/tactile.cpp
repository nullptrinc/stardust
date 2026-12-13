// SPDX-License-Identifier: MIT
// Headless integration test. Requires the broker and an RTP service or mock.
#include <LunarTactile/FocusTactile.h>
#include <QCoreApplication>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QTimer>
#include <QDebug>

int main(int argc, char **argv) {
	QCoreApplication app(argc, argv);
	registerFocusTactileTypes();
	QQmlEngine engine;
	QQmlComponent component(&engine);
	component.setData(R"(
		import LunarTactile 1.0
		FocusTactilePlayer {
			property bool supported: FocusTactile.available
			function buildPattern() {
				return pattern.kick(0, 0.6, 197) &&
					pattern.continuous(55, 120, 0.55, 205) &&
					pattern.intensityAt(0, 1) && pattern.intensityAt(175, 0.4) &&
					pattern.frequencyOffsetAt(0, -4) && pattern.frequencyOffsetAt(120, 0)
			}
		}
	)", QUrl());
	std::unique_ptr<QObject> root(component.create());
	auto *first = qobject_cast<FocusTactilePlayer *>(root.get());
	if (!first) { qCritical() << component.errors(); return 1; }
	QVariant valid;
	if (!QMetaObject::invokeMethod(first, "buildPattern", Q_RETURN_ARG(QVariant, valid))
			|| !valid.toBool()) return 2;
	FocusTactilePlayer other;
	if (other.pattern()->kick(-1) || other.pattern()->kick(0, 2) ||
			!other.pattern()->continuous(0, 200, .35, 202)) return 3;
	int prepares = 0, runs = 0;
	bool interrupted = false;
	for (auto *p : {first, &other}) {
		QObject::connect(p, &FocusTactilePlayer::failed, &app, [&](int err, QString msg) {
			qCritical() << err << msg;
			app.exit(4);
		});
	}
	QObject::connect(first, &FocusTactilePlayer::prepared, &app, [&] {
		++prepares;
		if (!first->play()) app.exit(5);
	});
	QObject::connect(first, &FocusTactilePlayer::started, &app, [&] {
		if (++runs == 2) QTimer::singleShot(35, &other, [&] { other.play(); });
	});
	QObject::connect(first, &FocusTactilePlayer::finished, &app, [&] {
		if (runs != 1 || !first->play()) app.exit(6);
	});
	QObject::connect(first, &FocusTactilePlayer::interrupted, &app, [&] {
		interrupted = true;
		first->release();
	});
	QObject::connect(&other, &FocusTactilePlayer::started, &app, [&] {
		QTimer::singleShot(50, &other, [&] {
			if (other.state() != FocusTactilePlayer::Playing || !other.stop()) app.exit(7);
		});
	});
	QObject::connect(&other, &FocusTactilePlayer::stopped, &app, [&] {
		qInfo() << "LunarTactile: prepares" << prepares << "starts" << runs
			<< "interrupted" << interrupted << "scoped stop acknowledged";
		app.exit(prepares == 1 && runs == 2 && interrupted && first->property("supported").toBool() ? 0 : 8);
	});
	QTimer::singleShot(4000, &app, [&] { app.exit(9); });
	QTimer::singleShot(0, first, [&] { if (!first->prepare()) app.exit(10); });
	return app.exec();
}
