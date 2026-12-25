/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QList>
#include <QMap>
#include <QPointF>
#include <QWidget>

#include "gui/networks.h"

class Graph;
class QLabel;
class QPushButton;
class QTableWidget;

/* What a test host sends and counts, and how fast, while the network is on. */
class TrafficPanel : public QWidget {
    Q_OBJECT
public:
    explicit TrafficPanel(QWidget *parent = nullptr);
    void display(const NetInfo &net, const QString &device); /* begins anew if it is another device */
    /* The answer to the request "traffic", or why there is none. */
    void take(const QStringList &lines, const QString &error);
    void complain(const QString &error); /* about what was wanted last */
    /* The answer to 'momentsWanted'. */
    void takeMoments(const QString &name, const QStringList &lines);

signals:
    void wanted(const QString &request); /* such as "traffic|start|gen|web" */
    /* How the window of a TCP stream went since a time in microseconds. */
    void momentsWanted(const QString &name, qint64 since);

private:
    enum Kind { Sends, Listens, Forwards };
    struct Row {
        Kind kind = Sends;
        QString name; /* of a stream, or like "udp/5001" */
        QStringList words; /* as in a topology file */
        bool on = false;
        double sent = 0, arrived = 0, packets = 0, delay = 0; /* until now; bytes, and all delays together */
        double sends = -1, arrives = -1, latency = -1; /* in the last second, or -1 */
    };
    void change(bool edit, Kind kind);
    void fill();
    int chosen() const; /* a row, or -1 */
    QString shown() const; /* the TCP stream in the graph: the chosen one, or else the first; or empty */
    void draw();

    NetInfo net;
    QString device;
    QList<Row> rows;
    QMap<QString, QString> notes; /* by name */
    double clock = 0;
    QString problem;
    QString graphed; /* the stream that the points are of */
    QList<QPointF> window, threshold;
    qint64 latest = 0; /* the time of the last point */
    Graph *graph;
    QTableWidget *table;
    QLabel *state;
    QPushButton *addFlow, *addPort, *addForward, *edit, *remove, *startAll, *stopAll;
};
