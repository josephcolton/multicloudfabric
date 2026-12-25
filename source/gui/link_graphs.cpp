/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/link_graphs.h"

#include <QGridLayout>

#include "gui/graph.h"

static QString number(double v)
{
    return v > 0 && v < 0.05 ? QString("<0.1") : QString::number(v, 'f', v > 0 && v < 9.95 ? 1 : 0);
}

QString rateText(double bps)
{
    return bps >= 999.5e6 ? QObject::tr("%1 Gbps").arg(number(bps / 1e9)) : bps >= 999.5e3 ? QObject::tr("%1 Mbps").arg(number(bps / 1e6)) :
           bps >= 999.5 ? QObject::tr("%1 kbps").arg(number(bps / 1e3)) : QObject::tr("%1 bps").arg(qRound(bps));
}

QString percentText(double v) { return QObject::tr("%1%").arg(number(v)); }
QString delayText(double v) { return QObject::tr("%1 ms").arg(number(v)); }
QString countText(double v) { return number(v); }

QString deviceTitle(const NetInfo *net, const QString &end)
{
    const QString name = end.section('.', 0, 0);
    for (int d = 0; net && net->topology && d < net->topology->device_count; d++)
        if (name == QString::fromUtf8(net->topology->devices[d].name) && net->topology->devices[d].label[0])
            return QString::fromUtf8(net->topology->devices[d].label);
    return name;
}

LinkGraphs::LinkGraphs(int columns, QWidget *parent) : QWidget(parent)
{
    traffic = new Graph(tr("Traffic"), rateText);
    traffic->setObjectName("traffic");
    used = new Graph(tr("Saturation: how much of the bandwidth is used"), percentText, 100);
    delay = new Graph(tr("Latency: time on the link, one way"), delayText);
    delay->setToolTip(tr("The link's delay, and the time that frames wait for their turn when it is full"));
    lost = new Graph(tr("Lost frames per second"), countText);
    lost->setToolTip(tr("Lost on purpose, or dropped because the link was full, unplugged, or takes only smaller ones"));
    auto *layout = new QGridLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    int i = 0;
    for (Graph *g : {traffic, used, delay, lost}) {
        layout->addWidget(g, i / columns, i % columns);
        i++;
    }
}

void LinkGraphs::display(const NetInfo *net, const LinkStats::Link *l, double end, double span, const QString &instead)
{
    QList<Graph::Line> lines[4];
    for (int k = 0; l && k < 2; k++) {
        const QString name = QString::fromUtf8("%1 \u2192 %2").arg(deviceTitle(net, l->ends[k]), deviceTitle(net, l->ends[!k]));
        for (auto &all : lines)
            all.append({name, {}});
        for (const LinkStats::Sample &s : l->samples) {
            if (s.time < end - span)
                continue;
            const float values[4] = {s.bps[k], s.used[k], s.delay[k], s.lost[k]};
            for (int i = 0; i < 4; i++)
                lines[i][k].points.append({s.time, double(values[i])});
        }
    }
    const QString none = l ? QString() : instead;
    const bool limited = l && (l->limit[0] > 0 || l->limit[1] > 0);
    traffic->display(lines[0], end, span, l && l->limit[0] == l->limit[1] ? l->limit[0] : 0, none);
    used->display(lines[1], end, span, 0, !l || limited ? none : tr("This link has no bandwidth limit, so it cannot be full."));
    delay->display(lines[2], end, span, 0, none);
    lost->display(lines[3], end, span, 0, none);
}
