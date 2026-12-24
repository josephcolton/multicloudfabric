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
    void deviceClicked(const QString &name); /* only while the network is on */

protected:
    bool event(QEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

private:
    void arrange();
    QPoint corner() const; /* where the drawing starts */
    int deviceAt(const QPoint &at) const; /* one that can be tested, or -1 */

    NetInfo net;
    QMap<QString, QString> vms;
    QList<QPointF> spots; /* the middle of each device */
    QPointF cloud;
    QSize size;
    bool internet = false;
};
