/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QWidget>

#include "gui/link_stats.h"

class LinkGraphs;
class QComboBox;
class QLabel;
class QPushButton;
class QTableWidget;

/* How busy each link of a network is. It starts to measure when it is first shown, and
 * goes on while other pages are, so that the effect of a change there can be seen here. */
class StatsPage : public QWidget {
    Q_OBJECT
public:
    explicit StatsPage(LinkStats *stats, QWidget *parent = nullptr);
    void display(const QList<NetInfo> &networks);
    void choose(const QString &network);

signals:
    void networkChosen(const QString &id);
    void linkWanted(const QString &iface); /* to change it */
    void costsWanted(); /* of the whole network */

protected:
    void showEvent(QShowEvent *event) override;

private:
    void showAll();
    void showGraphs();
    const NetInfo *current() const;
    int selected() const; /* a row of the table, or -1 */

    LinkStats *stats;
    QList<NetInfo> networks;
    QComboBox *network, *range;
    QLabel *state;
    QPushButton *pause, *change, *costs;
    QTableWidget *table;
    LinkGraphs *graphs;
};
