/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QWidget>

#include "gui/drawing.h"
#include "gui/networks.h"

/* Draws a network, with the internet at the top. */
class NetworkMap : public QWidget {
    Q_OBJECT
public:
    explicit NetworkMap(QWidget *parent = nullptr);
    /* 'vms' says which VM is at each interface. */
    void setNetwork(const NetInfo &net, const QMap<QString, QString> &vms);
    QSize sizeHint() const override { return size; }

signals:
    /* A device to open: pressed once, or twice while the network is off, unless it is a host. */
    void deviceClicked(const QString &name);
    void linkClicked(const QString &iface); /* one end of a link, while the network is on */
    /* The right button, at a device, or else with an empty name. */
    void menuWanted(const QString &name, const QPoint &at);
    void linkMenuWanted(const QString &iface, const QPoint &at); /* the same at a link */

protected:
    bool event(QEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

private:
    void arrange();
    QPoint corner() const; /* where the drawing starts */
    int deviceAt(const QPoint &at) const; /* or -1 */
    /* The internet's, and then those of the topology's links. */
    QList<Drawing::Line> lines() const;
    bool isOff(int device) const; /* or its cloud */
    int linkAt(const QPoint &at) const; /* one that can be changed, or -1 */
    QString nameAt(const QPoint &at) const; /* the same, or empty */
    void explain(const QPoint &at, const QPoint &onScreen); /* what a click does */

    NetInfo net;
    QMap<QString, QString> vms;
    QList<QPointF> spots; /* the middle of each device */
    QPointF cloud;
    QSize size;
    bool internet = false;
};
