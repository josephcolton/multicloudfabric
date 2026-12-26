/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QWidget>

extern "C" {
#include "core/measurements.h"
}

class QDateTimeEdit;
class QLabel;
class QPushButton;
class QSlider;
class QSpinBox;

/* Replays measured delays between the regions of clouds, in a network that is on. */
class ReplayPanel : public QWidget {
    Q_OBJECT
public:
    explicit ReplayPanel(QWidget *parent = nullptr);
    void setUsable(bool on);
    void take(const QString &line); /* the answer to "replay" */
    void loading(); /* files are being read */
    void loaded(const mcf_measurements &what, const QString &error);
    void complain(const QString &error);

signals:
    void folderWanted(); /* asks for one */
    void wanted(const QString &request);

private:
    void showState();
    void showDuration();
    bool active() const { return state == "running" || state == "paused" || state == "done"; }

    bool usable = false, busy = false;
    QString state, problem, note, range; /* range: of the measurements that the times were set for */
    qint64 from = 0, to = 0; /* minutes, of what is replayed */
    QLabel *data, *duration, *now, *message;
    QPushButton *choose, *start, *pause, *stop;
    QDateTimeEdit *first, *last;
    QSpinBox *hour;
    QSlider *place;
};
