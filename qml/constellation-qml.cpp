/* SPDX-License-Identifier: MIT */
#include "constellation-qml.h"

#include <QMetaType>
#include <QJsonDocument>
#include <QJsonValue>
#include <QSocketNotifier>
#include <QTimer>
#include <QtQml>
#include <cerrno>
#include <cstdio>
#include "constellation.h"

static constexpr int RETRY_MSEC = 2000;

CnHub *CnHub::instance() {
	static CnHub *hub = new CnHub;
	return hub;
}

CnHub::CnHub() {
	retry_ = new QTimer(this);
	retry_->setInterval(RETRY_MSEC);
	connect(retry_, &QTimer::timeout, this, &CnHub::connectBroker);
	connectBroker();
}

void CnHub::connectBroker() {
	bool ok = client_ ? cn_reconnect(client_) : (client_ = cn_connect()) != nullptr;
	if (!ok) {
		retry_->start();
		return;
	}
	/* Includes paths watched while the broker was away. */
	for (const QString &path : blinks_.uniqueKeys()) {
		cn_subscribe(client_, path.toUtf8().constData());
	}
	for (const QString &path : lists_.uniqueKeys()) {
		cn_subscribe(client_, path.toUtf8().constData());
	}
	retry_->stop();
	listen();
}

void CnHub::listen() {
	delete notifier_;
	notifier_ = new QSocketNotifier(cn_fd(client_), QSocketNotifier::Read, this);
	connect(notifier_, &QSocketNotifier::activated, this, &CnHub::dispatch);
	/* Requests may have queued events inside the library already. */
	QMetaObject::invokeMethod(this, &CnHub::dispatch, Qt::QueuedConnection);
}

void CnHub::lost() {
	delete notifier_;
	notifier_ = nullptr;
	const QList<CnBlink *> all = blinks_.values();
	for (CnBlink *blink : all) {
		cn_object object;
		cn_object_init(&object, blink->path().toUtf8().constData());
		blink->apply(&object, false);
	}
	const QList<CnList *> lists = lists_.values();
	for (CnList *list : lists) {
		cn_object object; cn_object_init(&object, list->path().toUtf8().constData());
		list->apply(&object, false);
	}
	const auto pending = pending_;
	pending_.clear();
	for (auto it = pending.constBegin(); it != pending.constEnd(); ++it) {
		it.value()->complete(it.key(), nullptr);
	}
	retry_->start();
}

void CnHub::changed(const cn_object *object, bool exists, void *data) {
	auto *hub = static_cast<CnHub *>(data);
	for (CnBlink *blink : hub->blinks_.values(QString::fromUtf8(object->path))) {
		blink->apply(object, exists);
	}
	QString path = QString::fromUtf8(object->path);
	for (const QString &prefix : hub->lists_.uniqueKeys()) {
		if (path.startsWith(prefix)) {
			for (CnList *list : hub->lists_.values(prefix)) list->apply(object, exists);
		}
	}
}

void CnHub::replied(const char *id, const cn_object *object, void *data) {
	auto *hub = static_cast<CnHub *>(data);
	QString key = QString::fromUtf8(id);
	CnControl *control = hub->pending_.take(key);
	if (control) {
		control->complete(key, object);
	}
}

void CnHub::dispatch() {
	const cn_callbacks callbacks = { .changed = &CnHub::changed, .replied = &CnHub::replied };
	if (client_ && notifier_ && !cn_dispatch_events(client_, &callbacks, this)) {
		fprintf(stderr, "stardust: constellationd went away\n");
		lost();
	}
}

QString CnHub::call(CnControl *control, const QString &path, const QString &message,
		const QVariant &data) {
	if (!client_ || !notifier_ || path.isEmpty() || message.isEmpty()) {
		return {};
	}
	QString id = QStringLiteral("qml-%1").arg(next_id_++);
	cn_object request;
	QByteArray encoded_path = path.toUtf8();
	cn_object_init(&request, encoded_path.constData());
	cn_set_string(&request, "msg", message.toUtf8().constData());
	cn_set_string(&request, "id", id.toUtf8().constData());
	if (data.isValid() && !data.isNull()) {
		QByteArray encoded;
		if (data.metaType().id() == QMetaType::QVariantMap ||
				data.metaType().id() == QMetaType::QVariantList) {
			encoded = QJsonDocument::fromVariant(data).toJson(QJsonDocument::Compact);
		} else {
			encoded = data.toString().toUtf8();
		}
		if (encoded.contains('\0')) return {};
		if ((path == QStringLiteral("/blinks/haptics/control") &&
				(message == QStringLiteral("pattern") || message == QStringLiteral("prepare"))) ||
				(path == QStringLiteral("/blinks/ir/control") && message == QStringLiteral("transmit"))) {
			if (!cn_json_data(&request, encoded.constData())) return {};
		} else {
			if (encoded.size() >= CN_VALUE_MAX) return {};
			cn_set_string(&request, "dat", encoded.constData());
		}
	}
	if (!cn_call(client_, &request)) {
		return {};
	}
	pending_.insert(id, control);
	QMetaObject::invokeMethod(this, &CnHub::dispatch, Qt::QueuedConnection);
	return id;
}

bool CnHub::cancel(CnControl *control, const QString &id) {
	if (!client_ || pending_.value(id) != control || !cn_cancel(client_, id.toUtf8().constData())) {
		return false;
	}
	pending_.remove(id);
	return true;
}

void CnHub::abandon(CnControl *control) {
	const auto ids = pending_.keys(control);
	for (const QString &id : ids) {
		if (client_) {
			cn_cancel(client_, id.toUtf8().constData());
		}
		pending_.remove(id);
	}
}

void CnHub::watch(CnBlink *blink, const QString &path) {
	bool first = !blinks_.contains(path);
	blinks_.insert(path, blink);
	if (!client_ || !notifier_) {
		return;
	}
	if (first) {
		if (!cn_subscribe(client_, path.toUtf8().constData())) {
			fprintf(stderr, "stardust: cannot watch %s\n", qPrintable(path));
		}
		QMetaObject::invokeMethod(this, &CnHub::dispatch, Qt::QueuedConnection);
	} else {
		/* Another object already has the current state; fetch it for this one. */
		cn_object object;
		int found = cn_fetch(client_, path.toUtf8().constData(), &object);
		if (found >= 0) {
			blink->apply(&object, found > 0);
		}
	}
}

void CnHub::unwatch(CnBlink *blink, const QString &path) {
	blinks_.remove(path, blink);
	if (!blinks_.contains(path) && client_ && notifier_) {
		cn_unsubscribe(client_, path.toUtf8().constData());
	}
}

void CnHub::watch(CnList *list, const QString &prefix) {
	bool first = !lists_.contains(prefix);
	lists_.insert(prefix, list);
	if (first && client_ && notifier_) {
		cn_subscribe(client_, prefix.toUtf8().constData());
		QMetaObject::invokeMethod(this, &CnHub::dispatch, Qt::QueuedConnection);
	}
}

void CnHub::unwatch(CnList *list, const QString &prefix) {
	lists_.remove(prefix, list);
	if (!lists_.contains(prefix) && client_ && notifier_) cn_unsubscribe(client_, prefix.toUtf8().constData());
}

bool CnHub::publish(const QString &path, const QVariantMap &values) {
	if (!client_ || !notifier_) {
		return false;
	}
	cn_object object;
	cn_object_init(&object, path.toUtf8().constData());
	for (auto it = values.begin(); it != values.end(); ++it) {
		QByteArray name = it.key().toUtf8();
		const QVariant &value = it.value();
		switch (value.metaType().id()) {
		case QMetaType::UnknownType:
		case QMetaType::Nullptr:
			cn_set_removed(&object, name.constData());
			break;
		case QMetaType::Bool:
			cn_set_bool(&object, name.constData(), value.toBool());
			break;
		case QMetaType::Int:
		case QMetaType::UInt:
		case QMetaType::LongLong:
		case QMetaType::ULongLong:
		case QMetaType::Double:
		case QMetaType::Float:
			cn_set_number(&object, name.constData(), value.toDouble());
			break;
		default:
			cn_set_string(&object, name.constData(), value.toString().toUtf8().constData());
		}
	}
	bool ok = cn_publish(client_, &object);
	QMetaObject::invokeMethod(this, &CnHub::dispatch, Qt::QueuedConnection);
	return ok;
}

CnBlink::CnBlink(QObject *parent) : QObject(parent) {}

CnList::CnList(QObject *parent) : QObject(parent) {}
CnList::~CnList() { if (complete_ && !path_.isEmpty()) CnHub::instance()->unwatch(this, path_); }
void CnList::setPath(const QString &path) {
	if (path == path_) return;
	if (complete_ && !path_.isEmpty()) CnHub::instance()->unwatch(this, path_);
	path_ = path.endsWith('/') ? path : path + '/'; values_.clear(); emit pathChanged(); emit updated();
	if (complete_ && !path_.isEmpty()) CnHub::instance()->watch(this, path_);
}
void CnList::componentComplete() { complete_ = true; if (!path_.isEmpty()) CnHub::instance()->watch(this, path_); }
QVariantList CnList::objects() const {
	QVariantList result; for (auto it = values_.constBegin(); it != values_.constEnd(); ++it) result.append(it.value()); return result;
}
void CnList::apply(const cn_object *object, bool exists) {
	QString path = QString::fromUtf8(object->path);
	if (!path.startsWith(path_)) { if (!exists) { values_.clear(); emit updated(); } return; }
	if (!exists) values_.remove(path);
	else {
		QVariantMap values; values.insert(QStringLiteral("path"), path);
		for (int i = 0; i < object->count; i++) {
			const cn_attr &attr = object->attrs[i]; QString name = QString::fromUtf8(attr.name);
			if (attr.type == CN_NUMBER) values.insert(name, cn_get_number(object, attr.name, 0));
			else if (attr.type == CN_BOOL) values.insert(name, cn_get_bool(object, attr.name, false));
			else values.insert(name, QString::fromUtf8(attr.value));
		}
		values_.insert(path, values);
	}
	emit updated();
}

CnBlink::~CnBlink() {
	if (complete_ && !path_.isEmpty()) {
		CnHub::instance()->unwatch(this, path_);
	}
}

void CnBlink::setPath(const QString &path) {
	if (path == path_) {
		return;
	}
	if (complete_ && !path_.isEmpty()) {
		CnHub::instance()->unwatch(this, path_);
	}
	path_ = path;
	emit pathChanged();
	if (complete_ && !path_.isEmpty()) {
		CnHub::instance()->watch(this, path_);
	}
}

void CnBlink::componentComplete() {
	complete_ = true;
	if (!path_.isEmpty()) {
		CnHub::instance()->watch(this, path_);
	}
}

bool CnBlink::publish(const QVariantMap &values) {
	return !path_.isEmpty() && CnHub::instance()->publish(path_, values);
}

CnControl::CnControl(QObject *parent) : QObject(parent) {}

CnControl::~CnControl() {
	CnHub::instance()->abandon(this);
}

void CnControl::setPath(const QString &path) {
	if (path != path_) {
		path_ = path;
		emit pathChanged();
	}
}

QString CnControl::call(const QString &message, const QVariant &data) {
	QString id = CnHub::instance()->call(this, path_, message, data);
	if (!id.isEmpty()) {
		pending_.insert(id);
	}
	return id;
}

bool CnControl::cancel(const QString &id) {
	if (!pending_.contains(id) || !CnHub::instance()->cancel(this, id)) {
		return false;
	}
	pending_.remove(id);
	return true;
}

static QVariant decodeData(const char *text) {
	QByteArray encoded(text ? text : "");
	QJsonParseError error;
	QJsonDocument document = QJsonDocument::fromJson(encoded, &error);
	return error.error == QJsonParseError::NoError && !document.isNull() ?
		document.toVariant() : QVariant(QString::fromUtf8(encoded));
}

void CnControl::complete(const QString &id, const cn_object *response) {
	pending_.remove(id);
	if (!response) {
		emit failed(id, ENOTCONN, QStringLiteral("constellationd disconnected"));
		return;
	}
	const cn_attr *error = cn_find_attr(response, "err");
	if (error) {
		emit failed(id, int(cn_get_int(response, "err", EIO)),
			QString::fromUtf8(cn_get(response, "errstr", "operation failed")));
		return;
	}
	emit replied(id, QString::fromUtf8(cn_get(response, "res", "")),
		decodeData(cn_get(response, "dat", "")));
}

void CnBlink::apply(const cn_object *object, bool exists) {
	QVariantMap values;
	for (int i = 0; exists && i < object->count; i++) {
		const cn_attr &attr = object->attrs[i];
		QString name = QString::fromUtf8(attr.name);
		if (attr.type == CN_NUMBER) {
			values.insert(name, cn_get_number(object, attr.name, 0));
		} else if (attr.type == CN_BOOL) {
			values.insert(name, cn_get_bool(object, attr.name, false));
		} else {
			values.insert(name, QString::fromUtf8(attr.value));
		}
	}
	if (exists == exists_ && values == values_) {
		return;
	}
	exists_ = exists;
	values_ = values;
	emit updated();
}

CnBattery::CnBattery(QObject *parent) : CnBlink(parent) {
	setPath(QStringLiteral(CN_NAMESPACE "power/battery"));
}

void registerConstellationTypes() {
	qmlRegisterType<CnBlink>("Constellation", 1, 0, "Blink");
	qmlRegisterType<CnBattery>("Constellation", 1, 0, "Battery");
	qmlRegisterType<CnControl>("Constellation", 1, 0, "Control");
	qmlRegisterType<CnList>("Constellation", 1, 0, "BlinkList");
}
