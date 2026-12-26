/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QIcon>
#include <QList>
#include <QPainter>
#include <QPointF>
#include <QString>

extern "C" {
#include "topology/topology.h"
}

/* A small picture of a device, or nothing for a backbone or region. */
QIcon deviceIcon(mcf_device_type type);

/* A picture of a network, for the map and for the editor. */
struct Drawing {
    enum { ColumnWidth = 196, RowHeight = 94, BoxWidth = 176, BoxHeight = 60, IconSize = 34, Margin = 12 };
    struct Box {
        QPointF middle;
        mcf_device_type type = MCF_HOST;
        QStringList lines; /* the first is its name */
        bool on = false, chosen = false, failed = false; /* failed: turned off by somebody */
    };
    struct Line {
        QPointF from, to;
        QString note;
        bool on = false, dashed = false, chosen = false, cut = false; /* on: frames can pass */
    };
    QList<Box> boxes;
    QList<Line> lines;

    void paint(QPainter &p, const QPalette &colors) const;
    /* Moves links between the same two devices apart, so that each can be seen. */
    static void spread(QList<Line> &lines);
    static int lineAt(const QList<Line> &lines, const QPointF &at); /* one close to this, or -1 */
    static QRectF boxAt(const QPointF &middle);
};

/* The device whose box stands for this one: for a region, its cloud. */
int drawnAs(const mcf_topology &t, int device);
/* Places for the middles of the devices, in the order of the topology: where its
 * file says if that has them all, or else routers above switches above hosts. */
QList<QPointF> placeDevices(const mcf_topology &t);
/* What to write beside a link: a router's address, or the subnet between two
 * routers. Addresses are written like 192.168.0.1/24. */
QString linkNote(const QString &routerAddress, const QString &otherRouterAddress);
/* A link's setting such as "vlan=10" or "trunk=10,20" in words, or nothing if it has none. */
QString vlanText(const QString &setting);
/* The note of a link, together with that. */
QString withVlans(const QString &note, const QString &setting);
