// SPDX-License-Identifier: MIT
#include "Ringtone.h"
#include "../LunarTactile/Ltac.h"
#include <lunar-audio.h>
#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QtEndian>
#include <cstring>

namespace {
bool valid(const QString &name) {
    static const QRegularExpression id(R"(\A[A-Za-z0-9_-]{1,63}\z)");
    return id.match(name).hasMatch();
}
QString track(const QString &id) {
    return QDir(Ltac::ringtones()).filePath(id + ".ltac");
}

// The system ringtone assets use 48 kHz stereo PCM16. Skip RIFF metadata.
QByteArray readWave(const QString &id) {
    QFile f(QDir(RINGTONE_DIR).filePath(id + ".wav"));
    if (!f.open(QIODevice::ReadOnly) || f.size() < 44 || f.size() > 12 * 1024 * 1024) return {};
    auto bytes = f.readAll();
    const QByteArrayView data(bytes);
    if (data.size() < 44 || !data.startsWith("RIFF") || data.sliced(8,4) != "WAVE" ||
        qFromLittleEndian<quint32>(data.data()+4) != data.size()-8) return {};
    bool pcm = false;
    for (qsizetype pos = 12; pos <= data.size()-8;) {
        const auto tag = data.sliced(pos,4);
        const qsizetype size = qFromLittleEndian<quint32>(data.data()+pos+4);
        pos += 8;
        if (size > data.size()-pos) return {};
        if (tag == "fmt ") {
            if (size < 16 || data.sliced(pos,16) != QByteArray::fromHex("0100020080bb000000ee020004001000")) return {};
            pcm = true;
        } else if (tag == "data") {
            if (!pcm || size % 4 || size > 60000 * 192) return {};
            return bytes.mid(pos, size);
        }
        pos += size + (size & 1);
    }
    return {};
}
}

FocusRingtone::FocusRingtone(QObject *parent) : QObject(parent) {
    connect(&tactile, &FocusTactilePlayer::prepared, this, &FocusRingtone::startAudio);
    connect(&tactile, &FocusTactilePlayer::finished, this, &FocusRingtone::complete);
    connect(&tactile, &FocusTactilePlayer::interrupted, this, &FocusRingtone::complete);
    connect(&tactile, &FocusTactilePlayer::failed, this, [this](int, QString reason) {
        complete();
        emit failed(reason);
    });
}

FocusRingtone::~FocusRingtone() {
    stop();
    for (auto *thread : findChildren<QThread *>()) thread->wait();
}

QStringList FocusRingtone::names() const {
    QStringList result;
    for (const auto &file : QDir(RINGTONE_DIR).entryList({"*.wav"}, QDir::Files | QDir::NoSymLinks | QDir::CaseSensitive, QDir::Name)) {
        const auto id = file.chopped(4);
        if (valid(id)) result << id;
    }
    return result;
}

bool FocusRingtone::hasSync(const QString &id) const {
    return valid(id) && QFileInfo(track(id)).isFile();
}

void FocusRingtone::play(const QString &id, bool sync) {
    stop();
    if (!names().contains(id) || (samples = readWave(id)).isEmpty()) {
        emit failed("WAV: PCM16 stereo 48000 Hz");
        return;
    }
    active = true;
    audioDone = false;
    tactileDone = !sync || !hasSync(id);
    emit playingChanged();
    if (tactileDone) startAudio();
    else if (tactile.load(track(id))) tactile.prepare();
}

void FocusRingtone::complete() {
    tactileDone = true;
    if (!active) return;
    if (!worker && !audioDone) startAudio();
    else if (audioDone) stop();
}

void FocusRingtone::startAudio() {
    if (!active || worker) return;
    const auto origin = FocusTactile::nowMs() + 100;
    worker = QThread::create([this, origin, pcm = std::move(samples)] {
        auto *self = QThread::currentThread();
        lunar_stream *stream = nullptr;
        int rc = lunar_audio_open_for(&stream, LUNAR_RINGTONE);
        const auto delay = origin - FocusTactile::nowMs();
        if (!rc && delay > 0) QThread::msleep(delay);
        int16_t block[LUNAR_AUDIO_FRAMES][2];
        for (qsizetype pos = 0; !rc && pos < pcm.size() && !self->isInterruptionRequested(); pos += sizeof(block)) {
            const auto n = qMin<qsizetype>(sizeof(block), pcm.size()-pos);
            if (n < qsizetype(sizeof(block))) std::memset(block, 0, sizeof(block));
            qFromLittleEndian<qint16>(pcm.constData()+pos, n/2, block);
            rc = lunar_audio_write(stream, block);
        }
        if (stream && lunar_audio_close(stream)) rc = -1;
        QMetaObject::invokeMethod(this, [this, self, rc] {
            if (worker != self) return;
            worker = nullptr;
            audioDone = true;
            if (rc || tactileDone) stop();
            if (rc) emit failed("Ошибка воспроизведения рингтона");
        }, Qt::QueuedConnection);
    });
    worker->setParent(this);
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
    if (!tactileDone && !tactile.playAt(origin)) complete();
}

void FocusRingtone::stop() {
    if (!active) return;
    active = false;
    if (worker) worker->requestInterruption();
    worker = nullptr;
    tactile.release();
    emit playingChanged();
}
