/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/replay_panel.h"

#include <QDateTimeEdit>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QTimeZone>
#include <QVBoxLayout>

extern "C" {
#include "network/replay.h"
}

/* Times are shown as they are in the names of files, whatever time zone that is. */
static QDateTime timeOf(qint64 minutes) { return QDateTime::fromSecsSinceEpoch(minutes * 60, QTimeZone::utc()); }
static QString words(qint64 minutes) { return QLocale().toString(timeOf(minutes), "ddd d MMM yyyy, HH:mm"); }
static QString stamp(qint64 minutes)
{
    char text[MCF_REPLAY_TIME];
    mcf_replay_time(text, minutes);
    return QString::fromUtf8(text);
}
static qint64 minutesOf(const QDateTimeEdit *e) { return e->dateTime().toSecsSinceEpoch() / 60; }
static qint64 read(const QString &text) { return mcf_replay_minutes(text.toUtf8().constData()); }

ReplayPanel::ReplayPanel(QWidget *parent) : QWidget(parent)
{
    const auto button = [](const QString &text, const char *name, const QString &tip) {
        auto *b = new QPushButton(text);
        b->setObjectName(name);
        b->setToolTip(tip);
        b->setAutoDefault(false);
        return b;
    };
    const auto label = [](const char *name) {
        auto *l = new QLabel;
        l->setObjectName(name);
        l->setWordWrap(true);
        return l;
    };
    const auto time = [](const char *name) {
        auto *e = new QDateTimeEdit;
        e->setObjectName(name);
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
        e->setTimeZone(QTimeZone::utc());
#else
        e->setTimeSpec(Qt::UTC);
#endif
        e->setDisplayFormat("d MMM yyyy  HH:mm");
        e->setCalendarPopup(true);
        return e;
    };
    auto *about = new QLabel(tr("Repeats delays that were measured between regions, one hour after the other. Only the delays change."));
    about->setWordWrap(true);
    data = label("replayData");
    choose = button(tr("&Choose measurements..."), "replayChoose",
                    tr("A folder with a file for each hour, such as summary-20250202-0500.metrics"));
    first = time("replayFrom");
    last = time("replayTo");
    hour = new QSpinBox;
    hour->setObjectName("replayHour");
    hour->setRange(1, MCF_MOST_HOUR_MS / 1000);
    hour->setValue(60);
    hour->setSuffix(tr(" seconds"));
    hour->setToolTip(tr("Only the measurements go faster. Programs and TCP still need as long as always to react."));
    duration = label("replayDuration");
    start = button(tr("&Start"), "replayStart", tr("Give the paths between regions the measured delays"));
    pause = button(tr("&Pause"), "replayPause", tr("Stay at this hour"));
    stop = button(tr("S&top"), "replayStop", tr("Give the paths the delays that they had before"));
    now = label("replayNow");
    QFont big = now->font();
    big.setPointSizeF(big.pointSizeF() * 1.3);
    now->setFont(big);
    place = new QSlider(Qt::Horizontal);
    place->setObjectName("replayPlace");
    place->setAccessibleName(tr("Hour"));
    place->setToolTip(tr("Drag it to go on from another hour"));
    message = label("replayMessage");

    auto *top = new QHBoxLayout;
    top->addWidget(data, 1);
    top->addWidget(choose, 0, Qt::AlignTop);
    auto *form = new QFormLayout;
    form->addRow(tr("&From:"), first);
    form->addRow(tr("T&o:"), last);
    form->addRow(tr("A measured &hour lasts:"), hour);
    auto *row = new QHBoxLayout;
    for (QPushButton *b : {start, pause, stop})
        row->addWidget(b);
    row->addWidget(duration, 1);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(10);
    layout->addWidget(about);
    layout->addLayout(top);
    layout->addLayout(form);
    layout->addLayout(row);
    layout->addWidget(now);
    layout->addWidget(place);
    layout->addWidget(message);
    layout->addStretch();

    connect(choose, &QPushButton::clicked, this, &ReplayPanel::folderWanted);
    connect(start, &QPushButton::clicked, this, [this] {
        emit wanted(QString("replay|start|%1|%2|%3").arg(stamp(minutesOf(first)), stamp(minutesOf(last))).arg(hour->value() * 1000));
    });
    connect(pause, &QPushButton::clicked, this, [this] { emit wanted(state == "paused" ? "replay|continue" : "replay|pause"); });
    connect(stop, &QPushButton::clicked, this, [this] { emit wanted("replay|stop"); });
    connect(place, &QSlider::sliderReleased, this, [this] { emit wanted("replay|jump|" + stamp(from + place->value() * 60)); });
    connect(place, &QSlider::actionTriggered, this, [this] { /* with keys, or a click beside it */
        if (!place->isSliderDown() && place->sliderPosition() != place->value())
            emit wanted("replay|jump|" + stamp(from + place->sliderPosition() * 60));
    });
    connect(place, &QSlider::sliderMoved, this, [this](int at) { now->setText(tr("Go to %1").arg(words(from + at * 60))); });
    for (QDateTimeEdit *e : {first, last})
        connect(e, &QDateTimeEdit::dateTimeChanged, this, &ReplayPanel::showDuration);
    connect(hour, &QSpinBox::valueChanged, this, &ReplayPanel::showDuration);
    showState();
}

void ReplayPanel::setUsable(bool on)
{
    usable = on;
    if (!on) {
        state.clear();
        range.clear();
    }
    showState();
}

void ReplayPanel::complain(const QString &error)
{
    problem = error;
    showState();
}

void ReplayPanel::loading()
{
    busy = true;
    problem.clear();
    showState();
}

void ReplayPanel::loaded(const mcf_measurements &m, const QString &error)
{
    busy = false;
    problem = error;
    if (error.isEmpty()) {
        QStringList all{tr("Read %1 files. Round trips take from %2 to %3 ms.").arg(m.files).arg(m.least_ms).arg(m.most_ms)};
        if (m.gaps)
            all.append(tr("There are gaps of more than an hour. The delays before a gap stay until it ends."));
        if (m.kept)
            all.append(tr("%1 values are missing. The one before stays.").arg(m.kept));
        note = all.join(' ');
        range.clear(); /* show the new times */
    }
    showState();
}

void ReplayPanel::take(const QString &line)
{
    const QStringList p = line.split('|');
    if (p.size() != 13)
        return;
    state = p[1];
    if (state != "none") {
        const qint64 a = read(p[2]), b = read(p[3]);
        from = read(p[4]);
        to = read(p[5]);
        data->setText(tr("<b>%1</b> to <b>%2</b>").arg(words(a), words(b)) +
                      (p[12] == "0" ? QString() : " " + tr("%1 pairs of regions are not in the measurements, and keep their delay.").arg(p[12])));
        if (range != p[2] + p[3]) {
            range = p[2] + p[3];
            for (QDateTimeEdit *e : {first, last}) {
                e->setDateTimeRange(timeOf(a), timeOf(b));
                e->setDateTime(timeOf(e == first ? (active() ? from : a) : active() ? to : b));
            }
            if (active())
                hour->setValue(qMax(1, int(p[6].toLongLong() / 1000)));
        }
        if (active() && !place->isSliderDown()) {
            const QSignalBlocker block(place);
            place->setRange(0, int((to - from) / 60));
            place->setValue(int((read(p[9]) - from) / 60));
            now->setText(state == "done" ? tr("Finished. The delays of the last hour stay until you press Stop.") :
                         tr("%1  (%2 of %3)").arg(words(read(p[9])), p[7], p[8]) + (state == "paused" ? tr(" - paused") : QString()));
        }
    }
    showState();
}

void ReplayPanel::showDuration()
{
    const qint64 hours = (minutesOf(last) - minutesOf(first)) / 60 + 1, seconds = hours * hour->value();
    const bool good = hours > 0;
    duration->setText(active() || range.isEmpty() ? QString() : !good ? tr("\"To\" must be after \"From\".") :
                      seconds < 60 ? tr("This takes %1 seconds.").arg(seconds) :
                      seconds < 5400 ? tr("This takes %1 minutes.").arg((seconds + 30) / 60) :
                      seconds < 172800 ? tr("This takes %1 hours.").arg(double(seconds) / 3600, 0, 'f', 1) :
                                         tr("This takes %1 days.").arg(double(seconds) / 86400, 0, 'f', 1));
    start->setEnabled(usable && !busy && !active() && !range.isEmpty() && good);
}

void ReplayPanel::showState()
{
    const bool there = usable && !range.isEmpty(), idle = there && !active() && !busy;
    if (range.isEmpty())
        data->setText(tr("No measurements yet."));
    choose->setEnabled(usable && !busy && !active());
    for (QWidget *w : std::initializer_list<QWidget *>{first, last, hour})
        w->setEnabled(idle);
    pause->setEnabled(usable && (state == "running" || state == "paused"));
    pause->setText(state == "paused" ? tr("&Continue") : tr("&Pause"));
    stop->setEnabled(usable && active());
    now->setVisible(usable && active());
    place->setVisible(usable && active());
    message->setText(!problem.isEmpty() ? problem : busy ? tr("Reading the files...") : note);
    message->setStyleSheet(problem.isEmpty() ? QString() : "background: #fff3cd; color: #4d3800; padding: 4px;");
    showDuration();
}
