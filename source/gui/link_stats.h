/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QMap>
#include <QObject>
#include <QTimer>

#include "gui/networks.h"

/* Measures how busy the links of networks are, once a second. It begins with a network
 * when that is first wanted, and then goes on until the program closes. */
class LinkStats : public QObject {
    Q_OBJECT
public:
    /* What the network has counted for one direction until some moment. */
    struct Counts {
        quint64 passed = 0, lost = 0, bytes = 0, delayed = 0;
    };
    /* One second of both directions. */
    struct Sample {
        double time;
        float bps[2], used[2], delay[2], lost[2]; /* NaN if there is none */
    };
    struct Link {
        QString ends[2]; /* such as "client.int1", or regions */
        Counts last[2];
        double time = 0; /* of these */
        double limit[2] = {0, 0}; /* in bits per second, or 0 */
        double cost[2] = {-1, -1}; /* of what left here so far, or -1 if it has no price */
        bool path = false;
        QList<Sample> samples;
    };

    explicit LinkStats(const mcf_vm_manager &manager, QObject *parent = nullptr);
    void setManager(const mcf_vm_manager &manager);
    void display(const QList<NetInfo> &networks);
    void start(const QString &network);
    void pause(bool on);
    bool paused() const { return stopped; }
    QList<Link> links(const QString &network) const { return known.value(network).links; }
    double clock(const QString &network) const { return known.value(network).clock; } /* when it was last read */

signals:
    void changed(); /* there are new measurements, or it was paused or continued */

private:
    struct Network {
        QList<Link> links;
        double clock = 0;
        bool running = false, wanted = false, reading = false;
    };
    void read();
    void take(const QString &network, const QStringList &lines);

    mcf_vm_manager manager;
    QMap<QString, Network> known;
    QTimer timer;
    int home = 0; /* counts the folders used, to ignore answers from the one before */
    bool stopped = false;
};
