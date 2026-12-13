// SPDX-License-Identifier: MIT
#include "FocusTactile.h"
#include "Ltac.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTimer>
#include <cstdio>

static int fail(const QString &s) {
	fprintf(stderr, "ltac: %s\n", qPrintable(s));
	return 1;
}

int main(int argc, char **argv) {
	QCoreApplication app(argc, argv);
	auto args = app.arguments();
	const auto cmd = args.value(1);
	const auto path = args.value(2);
	if (cmd == "list" && args.size() == 2) {
		QStringList names;
		for (const auto &dir : {Ltac::library(), Ltac::ringtones()})
			names += QDir(dir).entryList({"*.ltac"}, QDir::Files);
		names.removeDuplicates();
		names.sort();
		for (const auto &file : names)
			puts(qPrintable(file.chopped(5)));
		return 0;
	}
	if (cmd == "compile" && (args.size() == 5 || args.size() == 7) && args[3] == "-o") {
		if (QFileInfo(path) == QFileInfo(args[4])) return fail("input and output must differ");
		QFile input(path);
		if (!input.open(QIODevice::ReadOnly)) return fail(input.errorString());
		auto bytes = input.read(Ltac::MaxBytes + 1);
		if (bytes.size() > Ltac::MaxBytes || input.error() != QFile::NoError) return fail("input too large or unreadable");
		auto root = QJsonDocument::fromJson(bytes).object();
		if (root.isEmpty()) return fail("expected AHAP or LunarTactile JSON");
		if (args.size() == 7) {
			if (args[5] != "--duration-ms") return fail("expected --duration-ms");
			root["durationMs"] = args[6].toInt();
		}
		QString error;
		QByteArray encoded;
		if (!Ltac::compile(root, encoded, error) || !Ltac::save(args[4], encoded, error))
			return fail(error);
		printf("%s: %lld bytes\n", qPrintable(args[4]), (long long)encoded.size());
		return 0;
	}
	if (cmd == "dump" && args.size() == 4 && args.last() == "--json") args.removeLast();
	if (args.size() == 3 && QStringList{"verify","inspect","dump","play"}.contains(cmd)) {
		Ltac::Document doc;
		QString error;
		if (!Ltac::load(path, doc, error)) return fail(error);
		if (cmd == "dump") {
			auto json = QJsonDocument::fromVariant(doc.score).toJson();
			fputs(json.constData(), stdout);
			return 0;
		}
		printf("%s: LTAC 1.0, CRC32C OK, %d ms, %d events, %d blocks, %d streams\n",
			qPrintable(path), doc.duration, int(doc.score.value("events").toList().size()),
			doc.blocks, int(doc.parts.size()));
		if (cmd == "inspect")
			for (const auto &part : doc.parts)
				printf("  +%d ms: %d events\n", part.offset, int(part.score.value("events").toList().size()));
		if (cmd != "play") return 0;
		FocusTactilePlayer player;
		if (!player.load(path)) return fail("cannot load player");
		QObject::connect(&player, &FocusTactilePlayer::failed, &app,
			[&](int, QString msg) { app.exit(fail(msg)); });
		QObject::connect(&player, &FocusTactilePlayer::finished, &app, [&] {
			puts("finished"); app.quit();
		});
		QObject::connect(&player, &FocusTactilePlayer::interrupted, &app, [&] { app.exit(fail("interrupted")); });
		QTimer::singleShot(0, &app, [&] { if (!player.play()) app.exit(1); });
		QTimer::singleShot(doc.duration + 5000, &app, [&] { app.exit(fail("timeout")); });
		return app.exec();
	}
	return fail("list | compile INPUT -o OUTPUT [--duration-ms N] | verify|inspect|dump|play NAME_OR_PATH");
}
