// SPDX-License-Identifier: MIT
#pragma once
#include "../LunarTactile/FocusTactile.h"
#include <QThread>

class FocusRingtone : public QObject {
    Q_OBJECT
    Q_PROPERTY(QStringList names READ names CONSTANT)
    Q_PROPERTY(bool playing READ playing NOTIFY playingChanged)
public:
    explicit FocusRingtone(QObject *parent = nullptr);
    ~FocusRingtone() override;
    QStringList names() const;
    bool playing() const { return active; }
    Q_INVOKABLE bool hasSync(const QString &id) const;
    Q_INVOKABLE void play(const QString &id, bool sync);
    Q_INVOKABLE void stop();
signals:
    void playingChanged();
    void failed(QString reason);
private:
    FocusTactilePlayer tactile;
    QThread *worker = nullptr;
    QByteArray samples;
    bool active = false;
    bool audioDone = false, tactileDone = false;
    void startAudio();
    void complete();
};
