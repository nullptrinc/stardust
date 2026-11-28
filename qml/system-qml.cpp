/* SPDX-License-Identifier: MIT */
#include "system-qml.h"

#include <QSocketNotifier>
#include <QTimer>
#include <QtQml>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include "constellation.h"

SdSystemService::SdSystemService(QObject *parent) : QObject(parent) {}

SdSystemService::~SdSystemService() {
	for (const Request &request : std::as_const(requests_)) {
		delete request.timer;
	}
	delete notifier_;
	/* Requests are leased: they go with the connection. */
	cn_disconnect(client_);
}

/* A connection of its own, so requests die with this object, not the app. */
bool SdSystemService::connectBroker() {
	if (client_ && notifier_) {
		return true;
	}
	cn_disconnect(client_);
	client_ = cn_connect();
	if (!client_) {
		return false;
	}
	notifier_ = new QSocketNotifier(cn_fd(client_), QSocketNotifier::Read, this);
	connect(notifier_, &QSocketNotifier::activated, this, &SdSystemService::dispatch);
	return true;
}

int SdSystemService::send(const QString &text) {
	int id = ++last_id_;
	QByteArray line = text.trimmed().toUtf8();
	auto fail = [this, id](const QString &error, const QString &detail) {
		/* Later, like any answer, so handlers see the request number first. */
		QTimer::singleShot(0, this, [this, id, error, detail] { emit replied(id, false, error, detail); });
		return id;
	};
	char request_id[17], reply[CN_PATH_MAX];
	cn_object object;
	cn_request_id(request_id, sizeof(request_id));
	if (line.isEmpty() || !cn_request_init(&object, service_.toUtf8().constData(), request_id,
			line.constData()) || !cn_reply_path(object.path, reply, sizeof(reply))) {
		return fail(QStringLiteral("invalid"),
			QStringLiteral("one line of at most %1 bytes").arg(CN_COMMAND_MAX));
	}
	if (!connectBroker()) {
		return fail(QStringLiteral("unavailable"), QStringLiteral("no constellationd"));
	}
	/* Subscribe first, so a quick answer cannot slip past. */
	if (!cn_subscribe(client_, reply)) {
		QString detail = QString::fromLocal8Bit(strerror(errno));
		lost();
		return fail(QStringLiteral("unavailable"), detail);
	}
	if (!cn_publish(client_, &object)) {
		QString detail = QString::fromLocal8Bit(strerror(errno));
		bool denied = errno == EPERM;
		cn_unsubscribe(client_, reply);
		return fail(denied ? QStringLiteral("denied") : QStringLiteral("unavailable"), detail);
	}
	Request request;
	request.path = object.path;
	request.reply = reply;
	request.timer = new QTimer(this);
	request.timer->setSingleShot(true);
	connect(request.timer, &QTimer::timeout, this, [this, id] {
		finish(id, false, QStringLiteral("timeout"), QString());
	});
	request.timer->start(timeout_ * 1000);
	requests_.insert(id, request);
	emit pendingChanged();
	/* The answer may already wait inside the library. */
	QMetaObject::invokeMethod(this, &SdSystemService::dispatch, Qt::QueuedConnection);
	return id;
}

void SdSystemService::dispatch() {
	if (client_ && notifier_ && !cn_dispatch(client_, &SdSystemService::changed, this)) {
		fprintf(stderr, "stardust: SystemService: constellationd went away\n");
		lost();
	}
}

/* The broker is gone, and every request with it. */
void SdSystemService::lost() {
	delete notifier_;
	notifier_ = nullptr;
	cn_disconnect(client_);
	client_ = nullptr;
	const QList<int> ids = requests_.keys();
	for (int id : ids) {
		finish(id, false, QStringLiteral("unavailable"), QStringLiteral("constellationd went away"));
	}
}

void SdSystemService::changed(const cn_object *object, bool exists, void *data) {
	auto *self = static_cast<SdSystemService *>(data);
	static char text[CN_ANSWER_MAX + 1];
	if (!exists || !cn_reply_answer(object, text, sizeof(text))) {
		return;
	}
	for (auto it = self->requests_.cbegin(); it != self->requests_.cend(); ++it) {
		if (it->reply == object->path) {
			int id = it.key();
			/* Queued: finish() talks to the broker, and this runs inside cn_dispatch. */
			QString answer = QString::fromUtf8(text);
			QMetaObject::invokeMethod(self, [self, id, answer] { self->answered(id, answer); },
				Qt::QueuedConnection);
			return;
		}
	}
}

/* "ok [TEXT]" or "err CODE [DETAIL]"; TEXT may run over several lines. */
void SdSystemService::answered(int id, const QString &answer) {
	if (answer == QLatin1String("ok") || answer.startsWith(QLatin1String("ok ")) ||
			answer.startsWith(QLatin1String("ok\n"))) {
		finish(id, true, QString(), answer.mid(3));
		return;
	}
	QString rest = answer.startsWith(QLatin1String("err ")) ? answer.mid(4) : answer;
	qsizetype space = rest.indexOf(QLatin1Char(' '));
	finish(id, false, space < 0 ? rest : rest.left(space), space < 0 ? QString() : rest.mid(space + 1));
}

void SdSystemService::finish(int id, bool ok, const QString &error, const QString &text) {
	auto found = requests_.find(id);
	if (found == requests_.end()) {
		return;
	}
	Request request = *found;
	requests_.erase(found);
	request.timer->stop();
	request.timer->deleteLater();
	if (client_ && notifier_) {
		/* The service deletes its reply once the request goes. */
		cn_unsubscribe(client_, request.reply.constData());
		cn_delete(client_, request.path.constData());
		QMetaObject::invokeMethod(this, &SdSystemService::dispatch, Qt::QueuedConnection);
	}
	emit pendingChanged();
	emit replied(id, ok, error, text);
}

void registerSystemTypes() {
	qmlRegisterType<SdSystemService>("Stardust", 1, 0, "SystemService");
}
