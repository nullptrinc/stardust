// SPDX-License-Identifier: MIT
#include "FocusTactile.h"
#include "Ltac.h"
#include "../qml/constellation-qml.h"
#include <QtQml>
#include <cerrno>
#include <utility>
#include <time.h>

bool FocusTactilePattern::add(int at, int duration, double level, double hz, bool kick) {
	if (at < 0 || at > limit_ || duration < 30 || duration > limit_ - at ||
			!(level >= 0 && level <= 1 && hz >= 100 && hz <= 300) || events_.size() >= (limit_ == 5000 ? 64 : 1024))
		return false;
	QVariantMap event{{"type", kick ? "kick" : "continuous"}, {"atMs", at},
		{"durationMs", duration}, {"intensity", level}, {"hz", hz}};
	int i = events_.size();
	while (i && events_.at(i - 1).toMap().value("atMs").toInt() > at) --i;
	events_.insert(i, event);
	emit changed();
	return true;
}

bool FocusTactilePattern::kick(int at, double intensity, double hz) {
	return add(at, 30, intensity, hz, true);
}

bool FocusTactilePattern::continuous(int at, int duration, double intensity, double hz) {
	return add(at, duration, intensity, hz, false);
}

bool FocusTactilePattern::point(QVariantList &curve, int at, double value) {
	if (at < 0 || at > limit_) return false;
	int i = 0;
	while (i < curve.size() && curve.at(i).toList().first().toInt() < at) ++i;
	QVariant pair = QVariantList{at, value};
	if (i < curve.size() && curve.at(i).toList().first().toInt() == at) curve[i] = pair;
	else if (curve.size() < (limit_ == 5000 ? 64 : 1024)) curve.insert(i, pair);
	else return false;
	emit changed();
	return true;
}

bool FocusTactilePattern::intensityAt(int at, double value) {
	return value >= 0 && value <= 1 && point(intensity_, at, value);
}

bool FocusTactilePattern::frequencyOffsetAt(int at, double hz) {
	return hz >= -200 && hz <= 200 && point(frequency_, at, hz);
}

void FocusTactilePattern::clear() {
	limit_ = 5000;
	duration_ = 0;
	events_.clear();
	intensity_.clear();
	frequency_.clear();
	emit changed();
}

QVariantMap FocusTactilePattern::snapshot() const {
	QVariantMap curves;
	if (!intensity_.isEmpty()) curves.insert("intensityMultiplier", intensity_);
	if (!frequency_.isEmpty()) curves.insert("frequencyOffsetHz", frequency_);
	QVariantMap result{{"events", events_}, {"automation", curves}, {"profile", "dry+"}};
	if (duration_) result.insert("durationMs", duration_);
	return result;
}

bool FocusTactilePattern::saveLtac(const QString &path) const {
	QByteArray bytes;
	QString error;
	return Ltac::compile(QJsonObject::fromVariantMap(snapshot()), bytes, error) &&
		Ltac::save(path, bytes, error);
}

struct FocusTactilePlayer::Private {
	QList<Ltac::Part> parts;
	QList<FocusTactilePlayer *> players;
	int ready = 0, finished = 0;
	qint64 origin = 0;
	QTimer tail;
	int duration = 0;
	FocusTactilePattern pattern;
	CnControl control;
	CnBlink status;
	State state = Idle;
	QString token, request;
	QSet<QString> adjustments;
	bool autoplay = false;
	qint64 deadline = 0, dispatch = 0;
};

FocusTactilePlayer::FocusTactilePlayer(QObject *parent) : QObject(parent), d(new Private) {
	d->control.setPath("/blinks/haptics/control");
	d->status.setPath("/blinks/haptics");
	d->status.componentComplete();
	connect(&d->pattern, &FocusTactilePattern::changed, this, [this] {
		d->parts.clear();
		release();
	});
	d->tail.setSingleShot(true);
	d->tail.setTimerType(Qt::PreciseTimer);
	connect(&d->tail, &QTimer::timeout, this, [this] {
		transition(Ready);
		emit finished();
	});
	connect(&d->control, &CnControl::failed, this,
		[this](QString id, int code, QString detail) {
			if (d->adjustments.remove(id)) {
				emit adjustmentFailed(code, detail);
				return;
			}
			if (id != d->request) return;
			if (code == ENOENT && (state() == Starting || state() == Scheduled)) {
				// An evicted player can transparently rebuild from its local score.
				d->token.clear();
				d->autoplay = true;
				submit("prepare", d->pattern.snapshot());
			} else error(code, detail);
		});
	connect(&d->control, &CnControl::replied, this,
		[this](QString id, QString result, QVariant data) {
			if (d->adjustments.remove(id)) {
				emit adjusted(data.toDouble() / 12.);
				return;
			}
			if (id != d->request) {
				if (result == "prepare") d->control.call("release", data);
				return;
			}
			d->request.clear();
			if (result == "prepare") {
				d->token = data.toString();
				bool playNow = std::exchange(d->autoplay, false);
				transition(Ready);
				emit prepared();
				if (playNow && state() == Ready) playAt(d->deadline);
			} else if (result == "start") {
				d->dispatch = data.toLongLong();
				d->deadline = 0;
				transition(Playing);
				emit started();
			} else if (result == "stopPlayer") {
				transition(Ready);
				emit stopped();
			}
		});
	connect(&d->status, &CnBlink::updated, this, [this] {
		if (!d->status.exists()) {
			if (state() != Idle) error(ENOTCONN, "Haptics service disconnected");
			return;
		}
		if (state() != Playing || !d->parts.isEmpty()) return;
		auto values = d->status.values();
		if (values.value("player").toString() == d->token) return;
		if (values.value("failed").toBool()) {
			error(EIO, "Haptic playback failed");
			return;
		}
		transition(Ready);
		if (values.value("step").toInt()) emit interrupted();
		else emit finished();
	});
}

FocusTactilePlayer::~FocusTactilePlayer() {
	if (!d->token.isEmpty()) d->control.call("release", d->token);
}

FocusTactilePattern *FocusTactilePlayer::pattern() { return &d->pattern; }
qint64 FocusTactilePlayer::lastDispatchMs() const { return d->dispatch; }
FocusTactilePlayer::State FocusTactilePlayer::state() const { return d->state; }

void FocusTactilePlayer::transition(State next) {
	if (d->state == next) return;
	d->state = next;
	emit stateChanged();
}

void FocusTactilePlayer::release() {
	d->tail.stop();
	for (auto *p : std::exchange(d->players, {})) {
		p->disconnect(this);
		p->release();
		p->deleteLater();
	}
	d->ready = d->finished = 0;
	d->autoplay = false;
	d->deadline = 0;
	d->request.clear();
	d->adjustments.clear();
	if (!d->token.isEmpty()) d->control.call("release", d->token);
	d->token.clear();
	transition(Idle);
}

void FocusTactilePlayer::error(int code, const QString &detail) {
	release();
	emit failed(code, detail);
}

bool FocusTactilePlayer::submit(const QString &command, const QVariant &data) {
	d->request = d->control.call(command, data);
	if (d->request.isEmpty()) {
		error(errno ? errno : EIO, "Haptics request rejected");
		return false;
	}
	transition(command == "prepare" ? Preparing : command == "startAt" ? Scheduled :
		command == "start" ? Starting : Stopping);
	return true;
}

bool FocusTactilePlayer::load(const QString &path) {
	Ltac::Document doc;
	QString reason;
	if (!Ltac::load(path, doc, reason)) {
		emit failed(EINVAL, reason);
		return false;
	}
	release();
	auto curves = doc.score.value("automation").toMap();
	d->pattern.limit_ = d->pattern.duration_ = doc.duration;
	d->pattern.events_ = doc.score.value("events").toList();
	d->pattern.intensity_ = curves.value("intensityMultiplier").toList();
	d->pattern.frequency_ = curves.value("frequencyOffsetHz").toList();
	emit d->pattern.changed();
	d->duration = doc.duration;
	d->parts = doc.parts;
	return true;
}

bool FocusTactilePlayer::ensureParts() {
	if (!d->pattern.duration_ || !d->parts.isEmpty()) return true;
	QByteArray bytes;
	QString reason;
	Ltac::Document doc;
	if (!Ltac::compile(QJsonObject::fromVariantMap(d->pattern.snapshot()), bytes, reason) ||
			!Ltac::decode(bytes, doc, reason)) {
		emit failed(EINVAL, reason);
		return false;
	}
	d->parts = doc.parts;
	d->duration = doc.duration;
	return true;
}

bool FocusTactilePlayer::prepareParts() {
	transition(Preparing);
	for (const auto &part : std::as_const(d->parts)) {
		auto *p = new FocusTactilePlayer(this);
		d->players.append(p);
		auto curves = part.score.value("automation").toMap();
		p->pattern()->events_ = part.score.value("events").toList();
		p->pattern()->intensity_ = curves.value("intensityMultiplier").toList();
		p->pattern()->frequency_ = curves.value("frequencyOffsetHz").toList();
		connect(p, &FocusTactilePlayer::failed, this, &FocusTactilePlayer::error);
		connect(p, &FocusTactilePlayer::prepared, this, [this] {
			if (state() != Preparing || ++d->ready != d->parts.size()) return;
			bool playNow = std::exchange(d->autoplay, false);
			transition(Ready);
			emit prepared();
			if (playNow && state() == Ready) playAt(d->deadline);
		});
		connect(p, &FocusTactilePlayer::started, this, [this,p] {
			if (p != d->players.first()) return;
			d->dispatch = p->lastDispatchMs();
			transition(Playing);
			emit started();
		});
		connect(p, &FocusTactilePlayer::adjusted, this, [this,offset=part.offset](double ms) {
			emit adjusted(offset + ms);
		});
		connect(p, &FocusTactilePlayer::adjustmentFailed, this, &FocusTactilePlayer::adjustmentFailed);
		connect(p, &FocusTactilePlayer::interrupted, this, [this] {
			release();
			emit interrupted();
		});
		connect(p, &FocusTactilePlayer::finished, this, [this] {
			if (++d->finished == d->players.size())
				d->tail.start(int(qMax<qint64>(0, d->origin + d->duration - FocusTactile::nowMs())));
		});
	}
	const auto players = d->players;
	for (auto *p : players) if (!p->prepare()) return false;
	return true;
}

bool FocusTactilePlayer::prepare() {
	if (!ensureParts()) return false;
	if (state() != Idle) return state() == Preparing || state() == Ready;
	if (!d->parts.isEmpty()) return prepareParts();
	return submit("prepare", d->pattern.snapshot());
}

bool FocusTactilePlayer::play() {
	return playAt(0);
}

qint64 FocusTactile::nowMs() {
	timespec t{};
	clock_gettime(CLOCK_MONOTONIC, &t);
	return qint64(t.tv_sec) * 1000 + t.tv_nsec / 1000000;
}

bool FocusTactilePlayer::playAt(qint64 when) {
	if (!ensureParts()) return false;
	if (state() == Stopping || when < 0 || when > FocusTactile::nowMs() + 60000) return false;
	if (when && (state() == Playing || state() == Starting)) return false;
	if (!d->parts.isEmpty()) {
		if (when && when + d->parts.last().offset > FocusTactile::nowMs() + 60000) return false;
		if (state() == Playing || state() == Scheduled || state() == Starting) release();
		d->deadline = when;
		if (state() != Ready) {
			d->autoplay = true;
			return prepare();
		}
		d->origin = qMax(when, FocusTactile::nowMs());
		d->finished = 0;
		transition(when > FocusTactile::nowMs() ? Scheduled : Starting);
		for (int i = 0; i < d->players.size(); ++i) {
			if (!d->players[i]->playAt(d->origin + d->parts[i].offset)) {
				release();
				return false;
			}
		}
		return true;
	}
	d->deadline = when;
	if (d->token.isEmpty()) {
		d->autoplay = true;
		return prepare();
	}
	if (when > FocusTactile::nowMs())
		return submit("startAt", d->token + "," + QString::number(when));
	return submit("start", d->token);
}

bool FocusTactilePlayer::adjust(double gain, int offset, int rampMs) {
	if (state() != Playing || !(gain >= 0 && gain <= 1) || offset < -200 || offset > 200 ||
			rampMs < 0 || rampMs > 1000 || d->adjustments.size() >= 4) return false;
	if (!d->parts.isEmpty()) {
		for (auto *p : std::as_const(d->players))
			if (p->state() == Playing) return p->adjust(gain, offset, rampMs);
		return false;
	}
	const QString data = QStringLiteral("%1,%2,%3,%4").arg(d->token)
		.arg(qRound(gain * 1000)).arg(offset + 200).arg(rampMs);
	const QString id = d->control.call("adjust", data);
	if (id.isEmpty()) return false;
	d->adjustments.insert(id);
	return true;
}

bool FocusTactilePlayer::stop() {
	if (state() == Preparing) {
		d->autoplay = false;
		return true;
	}
	if (state() != Playing && state() != Starting && state() != Scheduled) return false;
	if (!d->parts.isEmpty()) {
		release();
		emit stopped();
		return true;
	}
	return submit("stopPlayer", d->token);
}

FocusTactile::FocusTactile(QObject *parent) : QObject(parent) {
	auto status = new CnBlink(this);
	connect(status, &CnBlink::updated, this, [this, status] {
		bool next = status->exists() && status->values().value("engine").toBool();
		bool live = status->exists() && status->values().value("live").toBool();
		if (next == available_ && live == live_) return;
		live_ = live;
		available_ = next;
		emit availabilityChanged();
	});
	status->setPath("/blinks/haptics");
	status->componentComplete();
	connect(&player_, &FocusTactilePlayer::failed, this, &FocusTactile::failed);
}

bool FocusTactile::available() const { return available_; }

bool FocusTactile::play(const QString &path) {
	return player_.load(path) && player_.play();
}

bool FocusTactile::stop() { return player_.stop(); }

bool FocusTactile::tap(double level, double hz) {
	if (!(level >= 0 && level <= 1 && hz >= 100 && hz <= 300)) return false;
	player_.pattern()->clear();
	return player_.pattern()->kick(0, level, hz) && player_.play();
}

void registerFocusTactileTypes() {
	qmlRegisterSingletonType<FocusTactile>("LunarTactile", 1, 0, "FocusTactile",
		[](QQmlEngine *, QJSEngine *) -> QObject * { return new FocusTactile; });
	qmlRegisterType<FocusTactilePlayer>("LunarTactile", 1, 0, "FocusTactilePlayer");
	qmlRegisterUncreatableType<FocusTactilePattern>("LunarTactile", 1, 0,
		"FocusTactilePattern", "Use FocusTactilePlayer.pattern");
}
