/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/link_stats.h"

#include <cmath>

#include <QFutureWatcher>
#include <QtConcurrent>

enum { ReadMs = 1000, Keep = 3600 /* samples */ };

static void keepLine(void *context, char *line)
{
    static_cast<QStringList *>(context)->append(QString::fromUtf8(line));
}

LinkStats::LinkStats(const mcf_vm_manager &m, QObject *parent) : QObject(parent), manager(m)
{
    connect(&timer, &QTimer::timeout, this, &LinkStats::read);
    timer.setTimerType(Qt::PreciseTimer);
}

void LinkStats::setManager(const mcf_vm_manager &m)
{
    manager = m;
    known.clear();
    home++;
}

void LinkStats::display(const QList<NetInfo> &now)
{
    QMap<QString, Network> next;
    for (const NetInfo &net : now) {
        next[net.id] = known.value(net.id);
        next[net.id].running = net.running;
    }
    known = next;
}

void LinkStats::start(const QString &network)
{
    if (!known.contains(network))
        return;
    known[network].wanted = true;
    if (!timer.isActive())
        timer.start(ReadMs);
    read();
}

void LinkStats::pause(bool on)
{
    if (stopped == on)
        return;
    stopped = on;
    read();
    emit changed();
}

void LinkStats::read()
{
    for (auto n = known.begin(); n != known.end() && !stopped; ++n) {
        if (!n->wanted || !n->running || n->reading)
            continue;
        n->reading = true;
        auto *watcher = new QFutureWatcher<QStringList>(this);
        connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, name = n.key(), from = home] {
            watcher->deleteLater();
            if (from != home || !known.contains(name))
                return;
            known[name].reading = false;
            take(name, watcher->result());
            emit changed();
        });
        watcher->setFuture(QtConcurrent::run([m = manager, id = n.key()]() mutable {
            QStringList lines;
            if (!mcf_lab_request(&m, id.toUtf8().constData(), "links", keepLine, &lines))
                lines.clear();
            return lines;
        }));
    }
}

/* Works out what happened since the counts before. */
void LinkStats::take(const QString &name, const QStringList &lines)
{
    if (lines.isEmpty() || !lines[0].startsWith("clock|"))
        return;
    const double time = lines[0].section('|', 1).toDouble() / 1e6;
    QList<Link> &all = known[name].links;
    QList<Link> now;
    for (const QString &line : lines) {
        const QStringList f = line.split('|');
        if (f.size() < 10 || (f[0] != "link" && f[0] != "path"))
            continue;
        const bool path = f[0] == "path";
        int i = 0, k = 0;
        while (i < now.size() && !(now[i].path == path && now[i].ends[0] == f[2] && now[i].ends[1] == f[1]))
            i++;
        if (i < now.size()) {
            k = 1; /* the way back of one that is already there */
        } else {
            Link l;
            l.path = path;
            l.ends[0] = f[1];
            l.ends[1] = f[2];
            for (Link &old : all)
                if (old.path == path && old.ends[0] == f[1] && old.ends[1] == f[2])
                    l = std::move(old);
            Sample s{time, {NAN, NAN}, {NAN, NAN}, {NAN, NAN}, {NAN, NAN}};
            l.samples.append(s);
            if (l.samples.size() > Keep)
                l.samples.removeFirst();
            now.append(l);
        }
        Link &l = now[i];
        Counts c{f[4].toULongLong(), f[5].toULongLong() + f[6].toULongLong(), f[7].toULongLong(), f[8].toULongLong()}, was = l.last[k];
        const double seconds = time - l.time;
        l.limit[k] = f[9].toDouble();
        l.cost[k] = f.size() > 10 ? f[10].toDouble() : -1;
        l.last[k] = c;
        /* Not at first, nor when it was started again and counts from 0. */
        if (l.time > 0 && seconds > 0 && c.passed >= was.passed && c.bytes >= was.bytes && c.lost >= was.lost && c.delayed >= was.delayed) {
            Sample &s = l.samples.last();
            s.bps[k] = float(double(c.bytes - was.bytes) * 8 / seconds);
            if (l.limit[k] > 0) /* a burst may pass at the edge of a second */
                s.used[k] = float(qMin(100.0, 100 * double(s.bps[k]) / l.limit[k]));
            if (c.passed > was.passed)
                s.delay[k] = float(double(c.delayed - was.delayed) / double(c.passed - was.passed) / 1000);
            s.lost[k] = float(double(c.lost - was.lost) / seconds);
        }
        if (k == 1)
            l.time = time;
    }
    all = now;
    known[name].clock = time;
}
