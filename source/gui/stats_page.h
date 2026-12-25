/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QMap>
#include <QTimer>
#include <QWidget>

#include "gui/networks.h"

class Graph;
class QComboBox;
class QLabel;
class QPushButton;
class QTableWidget;

/* How busy each link of a network is. It starts to measure when it is first shown, and
 * goes on while other pages are, so that the effect of a change there can be seen here. */
class StatsPage : public QWidget {
    Q_OBJECT
public:
    explicit StatsPage(const mcf_vm_manager &manager, QWidget *parent = nullptr);
    void setManager(const mcf_vm_manager &manager);
    void display(const QList<NetInfo> &networks);
    void choose(const QString &network);

signals:
    void networkChosen(const QString &id);
    void linkWanted(const QString &iface); /* to change it */

protected:
    void showEvent(QShowEvent *event) override;

private:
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
        bool path = false;
        QList<Sample> samples;
    };

    void read();
    void take(const QString &network, const QStringList &lines);
    void showAll();
    void showGraphs();
    const NetInfo *current() const;
    const Link *selected() const;
    QString deviceTitle(const QString &end) const;

    mcf_vm_manager manager;
    QList<NetInfo> networks;
    QMap<QString, QList<Link>> links; /* by network */
    QMap<QString, double> clocks; /* when each was last read */
    QComboBox *network, *range;
    QLabel *state;
    QPushButton *pause, *change;
    QTableWidget *table;
    Graph *traffic, *used, *delay, *lost;
    QTimer timer;
    bool reading = false;
    int asked = 0;
};
