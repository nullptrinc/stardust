// SPDX-License-Identifier: MIT
#pragma once
#include <QObject>
#include <QVariantMap>
#include <memory>

class FocusTactilePattern : public QObject {
	Q_OBJECT
public:
	using QObject::QObject;
	Q_INVOKABLE bool kick(int atMs = 0, double intensity = 1, double hz = 205);
	Q_INVOKABLE bool continuous(int atMs, int durationMs, double intensity = 1, double hz = 205);
	Q_INVOKABLE bool intensityAt(int atMs, double multiplier);
	Q_INVOKABLE bool frequencyOffsetAt(int atMs, double hz);
	Q_INVOKABLE bool loadAhap(const QString &json);
	Q_INVOKABLE bool loadAhapFile(const QString &path);
	Q_INVOKABLE void clear();
	QVariantMap snapshot() const;
	Q_INVOKABLE bool saveLtac(const QString &path) const;
	static QVariantMap ahapScore(const QJsonObject &root);
signals:
	void changed();
private:
	friend class FocusTactilePlayer;
	bool readAhap(const QJsonObject &root, bool extended);
	int limit_ = 5000, duration_ = 0;
	bool add(int at, int duration, double level, double hz, bool kick);
	bool point(QVariantList &curve, int at, double value);
	QVariantList events_, intensity_, frequency_;
};

class FocusTactilePlayer : public QObject {
	Q_OBJECT
	Q_PROPERTY(FocusTactilePattern* pattern READ pattern CONSTANT)
	Q_PROPERTY(State state READ state NOTIFY stateChanged)
	Q_PROPERTY(qint64 lastDispatchMs READ lastDispatchMs NOTIFY started)
public:
	enum State { Idle, Preparing, Ready, Starting, Playing, Stopping, Scheduled };
	Q_ENUM(State)
	explicit FocusTactilePlayer(QObject *parent = nullptr);
	~FocusTactilePlayer() override;
	FocusTactilePattern *pattern();
	State state() const;
	qint64 lastDispatchMs() const;
	Q_INVOKABLE bool load(const QString &path);
	Q_INVOKABLE bool prepare();
	Q_INVOKABLE bool play();
	Q_INVOKABLE bool playAt(qint64 monotonicMs);
	Q_INVOKABLE bool adjust(double gain, int frequencyOffsetHz, int rampMs = 20);
	Q_INVOKABLE bool stop();
	Q_INVOKABLE void release();
signals:
	void stateChanged();
	void prepared();
	void started();
	void finished();
	void interrupted();
	void stopped();
	void adjusted(double effectiveMs);
	void adjustmentFailed(int code, const QString &detail);
	void failed(int code, const QString &detail);
private:
	struct Private;
	std::unique_ptr<Private> d;
	bool ensureParts();
	bool prepareParts();
	bool submit(const QString &command, const QVariant &data);
	void transition(State state);
	void error(int code, const QString &detail);
};

class FocusTactile : public QObject {
	Q_OBJECT
	Q_PROPERTY(bool available READ available NOTIFY availabilityChanged)
	Q_PROPERTY(bool liveAvailable READ liveAvailable NOTIFY availabilityChanged)
public:
	explicit FocusTactile(QObject *parent = nullptr);
	bool available() const;
	bool liveAvailable() const { return live_; }
	Q_INVOKABLE static qint64 nowMs();
	Q_INVOKABLE bool play(const QString &path);
	Q_INVOKABLE bool stop();
	Q_INVOKABLE bool tap(double intensity = 1, double hz = 205);
signals:
	void availabilityChanged();
	void failed(int code, const QString &detail);
private:
	bool available_ = false, live_ = false;
	FocusTactilePlayer player_;
};

void registerFocusTactileTypes();
