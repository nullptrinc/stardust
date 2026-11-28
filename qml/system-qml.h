/* SPDX-License-Identifier: MIT */
/*
 * SystemService: requests to a root service, lunar-settingsd by default,
 * for platform apps. Each send() is one Constellation request
 * (/blinks/request/SERVICE/ID, see "Requests" in constellation.h); the
 * answer comes back later as replied(), so a slow service never blocks the
 * QML thread. The service learns who asks from the broker, not from here.
 *
 *     SystemService {
 *         id: system
 *         onReplied: (request, ok, error, text) => console.log(request, ok, error, text)
 *     }
 *     system.send("bt power on")
 *
 * State to show comes from Constellation as well, as Blink objects under
 * /blinks/settings/. The commands are lunar-settingsd's.
 */
#pragma once

#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QString>

struct cn_client;
struct cn_object;
class QSocketNotifier;
class QTimer;

class SdSystemService : public QObject {
	Q_OBJECT
	/* The service asked; the default is lunar-settingsd's "settings". */
	Q_PROPERTY(QString service MEMBER service_ NOTIFY serviceChanged)
	/* Requests sent and not yet answered. */
	Q_PROPERTY(int pending READ pending NOTIFY pendingChanged)
	/* Seconds to wait for an answer before replied(..., "timeout", ...). */
	Q_PROPERTY(int timeout MEMBER timeout_ NOTIFY timeoutChanged)

public:
	explicit SdSystemService(QObject *parent = nullptr);
	~SdSystemService() override;
	int pending() const { return int(requests_.size()); }

	/* Sends one request line ("bt scan on"); returns its number, which
	 * replied() carries. Failures arrive through replied() as well. */
	Q_INVOKABLE int send(const QString &request);

signals:
	/* ok: the service said "ok"; error: its code ("denied", "invalid",
	 * "busy"... or "unavailable", "timeout" from here) when not; text: the
	 * rest of the answer, lines included. */
	void replied(int request, bool ok, const QString &error, const QString &text);
	void serviceChanged();
	void pendingChanged();
	void timeoutChanged();

private:
	struct Request {
		QByteArray path;  /* /blinks/request/SERVICE/ID */
		QByteArray reply; /* /blinks/reply/SERVICE/ID */
		QTimer *timer = nullptr;
	};
	bool connectBroker();
	void dispatch();
	void lost();
	static void changed(const cn_object *object, bool exists, void *data);
	void answered(int id, const QString &answer);
	void finish(int id, bool ok, const QString &error, const QString &text);

	QString service_ = QStringLiteral("settings");
	int timeout_ = 10;
	int last_id_ = 0;
	QHash<int, Request> requests_;
	cn_client *client_ = nullptr;
	QSocketNotifier *notifier_ = nullptr;
};

void registerSystemTypes();
