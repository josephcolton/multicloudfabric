/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/egress_live.h"

#include <QFutureWatcher>
#include <QVBoxLayout>
#include <QtConcurrent>

enum { ReadMs = 1000 };

static void keepLine(void *context, char *line) { static_cast<QStringList *>(context)->append(QString::fromUtf8(line)); }

EgressLive::EgressLive(const mcf_vm_manager &m, QWidget *parent) : QWidget(parent), manager(m)
{
    panel = new EgressPanel(true);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(panel);
    connect(panel, &EgressPanel::changed, this, [this](const QString &from, const QString &before, const QString &to, const QString &price) {
        QStringList requests;
        if (!before.isEmpty() && before != to)
            requests.append(QString("egress|remove|%1|%2").arg(from, before));
        send(requests + QStringList(QString("egress|set|%1|%2|%3").arg(from, to, price)));
    });
    connect(panel, &EgressPanel::removed, this, [this](const QString &from, const QString &to) { send({QString("egress|remove|%1|%2").arg(from, to)}); });
    connect(panel, &EgressPanel::cleared, this, [this] { send({"egress|clear"}); });
    connect(&timer, &QTimer::timeout, this, &EgressLive::read);
    timer.start(ReadMs);
}

void EgressLive::display(const NetInfo &now)
{
    net = now;
    if (!net.running)
        rules.clear();
    showRules();
}

void EgressLive::setInterfaces(const QStringList &names)
{
    only = names;
    showRules();
}

void EgressLive::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    read();
}

void EgressLive::read()
{
    if (!waiting && net.running && isVisible())
        send({});
}

void EgressLive::send(const QStringList &requests)
{
    struct Answer {
        QStringList lines;
        QString error;
    };
    waiting = true;
    auto *watcher = new QFutureWatcher<Answer>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, id = ++asked] {
        watcher->deleteLater();
        if (id != asked)
            return;
        waiting = false;
        const Answer a = watcher->result();
        rules.clear();
        for (const QString &line : a.lines) {
            const QStringList f = line.split('|');
            if (f.size() == 6 && f[0] == "egress")
                rules.append({f[1], f[2], f[3].toDouble(), f[4].toDouble(), f[5].toDouble()});
        }
        showRules();
        if (!a.error.isEmpty() && net.running)
            panel->complain(a.error);
    });
    watcher->setFuture(QtConcurrent::run([m = manager, id = net.id.toUtf8(), requests]() mutable {
        Answer a;
        for (const QString &request : requests)
            if (a.error.isEmpty() && !mcf_lab_request(&m, id.constData(), request.toUtf8().constData(), nullptr, nullptr))
                a.error = QString::fromUtf8(m.message);
        if (!mcf_lab_request(&m, id.constData(), "egress", keepLine, &a.lines) && a.error.isEmpty())
            a.error = QString::fromUtf8(m.message);
        return a;
    }));
}

void EgressLive::showRules()
{
    QList<EgressSource> sources;
    QList<EgressRule> shown;
    for (int i = 0; net.topology && i < net.topology->iface_count; i++) {
        const mcf_topology &t = *net.topology;
        const mcf_iface &x = t.ifaces[i];
        const mcf_device_type type = t.devices[x.device].type;
        const QString name = ifaceName(t, i), label = QString::fromUtf8(t.devices[x.device].label);
        if ((type != MCF_HOST && type != MCF_TEST && type != MCF_ROUTER) || (x.link < 0 && !x.nat) || (!only.isEmpty() && !only.contains(name)))
            continue;
        const int peer = mcf_topology_peer(&t, i);
        QString other = peer < 0 ? tr("the internet") : QString::fromUtf8(t.devices[t.ifaces[peer].device].label);
        if (x.vlan)
            other = tr("%1, VLAN %2").arg(other).arg(x.vlan);
        sources.append({name, tr("%1 to %2").arg(label, other),
                        flowTargets(t, x.device)});
    }
    for (const EgressRule &r : std::as_const(rules))
        if (only.isEmpty() || only.contains(r.from))
            shown.append(r);
    panel->setUsable(net.running);
    panel->display(sources, shown, net.topology ? QString::fromUtf8(net.topology->currency) : QString());
    if (!net.running)
        panel->complain(tr("The network is off."));
}
