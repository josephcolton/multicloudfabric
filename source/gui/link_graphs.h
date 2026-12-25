/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QWidget>

#include "gui/link_stats.h"

class Graph;

QString rateText(double bps);
QString percentText(double v);
QString delayText(double ms);
QString countText(double v);
/* What to call the device or region at an end of a link. */
QString deviceTitle(const NetInfo *net, const QString &end);

/* The traffic, saturation, latency and lost frames of one link. */
class LinkGraphs : public QWidget {
    Q_OBJECT
public:
    explicit LinkGraphs(int columns, QWidget *parent = nullptr);
    /* The last 'span' seconds until 'end'. Without a link, it says 'instead'. */
    void display(const NetInfo *net, const LinkStats::Link *link, double end, double span, const QString &instead);

private:
    Graph *traffic, *used, *delay, *lost;
};
