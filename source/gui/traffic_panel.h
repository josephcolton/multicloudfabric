/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QMap>
#include <QWidget>

#include "gui/networks.h"

class QLabel;
class QPushButton;
class QTableWidget;

/* What a traffic host sends and counts, and how fast, while the network is on. */
class TrafficPanel : public QWidget {
    Q_OBJECT
public:
    explicit TrafficPanel(QWidget *parent = nullptr);
    void display(const NetInfo &net, const QString &device); /* begins anew if it is another device */
    /* The answer to the request "traffic", or why there is none. */
    void take(const QStringList &lines, const QString &error);
    void complain(const QString &error); /* about what was wanted last */

signals:
    void wanted(const QString &request); /* such as "traffic|start|gen|web" */

private:
    struct Row {
        QString name; /* of a stream, or like "udp/5001" */
        QStringList words; /* as in a topology file */
        bool listens = false, on = false;
        double sent = 0, arrived = 0, packets = 0, delay = 0; /* until now; bytes, and all delays together */
        double sends = -1, arrives = -1, latency = -1; /* in the last second, or -1 */
    };
    void change(bool edit, bool listens);
    void fill();
    int chosen() const; /* a row, or -1 */

    NetInfo net;
    QString device;
    QList<Row> rows;
    QMap<QString, QString> notes; /* by name */
    double clock = 0;
    QString problem;
    QTableWidget *table;
    QLabel *state;
    QPushButton *addFlow, *addPort, *edit, *remove, *startAll, *stopAll;
};
