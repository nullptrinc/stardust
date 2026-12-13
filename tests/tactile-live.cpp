// SPDX-License-Identifier: MIT
// On-device live modulation test. Plays one 1.8 s continuous event.
#include <LunarTactile/FocusTactile.h>
#include <QCoreApplication>
#include <QTimer>
#include <QDebug>
#include <cerrno>
#include <cstdio>

int main(int argc, char **argv) {
	QCoreApplication app(argc, argv);
	FocusTactile capabilities;
	FocusTactilePlayer p;
	if (!p.pattern()->continuous(0, 1800, .85, 205)) return 1;
	int starts = 0, applied = 0, rejected = 0;
	double last = 0;
	QObject::connect(&p, &FocusTactilePlayer::started, &app, [&] {
		++starts;
		if (!capabilities.liveAvailable() || p.adjust(-1, 0) || p.adjust(1, 0, 1001))
			app.exit(2);
		auto change = [&](int delay, double gain, int pitch, int ramp) {
			QTimer::singleShot(delay, &p, [&, gain, pitch, ramp] {
				printf("request at %lld ms: %.2f, %+d Hz, %d ms\n",
					(long long)(FocusTactile::nowMs() - p.lastDispatchMs()), gain, pitch, ramp);
				if (!p.adjust(gain, pitch, ramp)) app.exit(3);
			});
		};
		change(170, 1, 120, 10); // 325 Hz must be rejected without stopping.
		change(320, .15, 0, 30);
		change(700, 1, -25, 50);
		change(1120, 1, 0, 80);
		change(1450, 0, 0, 100);
	});
	QObject::connect(&p, &FocusTactilePlayer::adjustmentFailed, &app, [&](int err, QString msg) {
		qInfo() << "adjustment rejected" << err << msg;
		if (err != EINVAL || ++rejected != 1) app.exit(4);
	});
	QObject::connect(&p, &FocusTactilePlayer::adjusted, &app, [&](double ms) {
		printf("applied at %.2f ms\n", ms);
		if (ms <= last || ms >= 1800) app.exit(5);
		last = ms;
		++applied;
	});
	QObject::connect(&p, &FocusTactilePlayer::failed, &app, [&](int err, QString msg) {
		qCritical() << err << msg;
		app.exit(6);
	});
	QObject::connect(&p, &FocusTactilePlayer::finished, &app, [&] {
		printf("finished: starts=%d applied=%d rejected=%d\n", starts, applied, rejected);
		app.exit(starts == 1 && applied == 4 && rejected == 1 ? 0 : 7);
	});
	QTimer::singleShot(4000, &app, [&] { app.exit(8); });
	QTimer::singleShot(0, &p, [&] { if (!p.play()) app.exit(9); });
	return app.exec();
}
