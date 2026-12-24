/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QWidget>

#include "gui/networks.h"

/* Draws a topology: the internet at the top, then routers, switches and hosts. */
class NetworkMap : public QWidget {
    Q_OBJECT
public:
    explicit NetworkMap(QWidget *parent = nullptr);
    /* 'vms' says which VM is at each interface. */
    void setNetwork(const NetInfo &net, const QMap<QString, QString> &vms);
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    void arrange();
    double place(int device, int depth, const QMap<int, QList<int>> &below);
    QPointF center(int device) const;
    void drawDevice(QPainter &p, int device);

    NetInfo net;
    QMap<QString, QString> vms;
    QMap<int, QPoint> spots; /* device to its column, in half-columns, and row */
    double columns = 0;
    int rows = 0;
    bool internet = false;
};
