/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QDialog>
#include <QList>
#include <QTimer>

#include "gui/networks.h"

class QLabel;
class QPushButton;
class QTableWidget;

struct TimedEvent {
    int id = 0;
    QStringList words; /* as in a topology file, such as "10s", "link", "r1.int2", "down" */
    QString state, note; /* only while the network is on: "waiting", "done", "failed" or "late" */
};

/* A list of timed events, which can be changed. */
class EventsPanel : public QWidget {
    Q_OBJECT
public:
    explicit EventsPanel(bool states, QWidget *parent = nullptr); /* with what became of each */
    void display(const QSharedPointer<const mcf_topology> &topology, const QList<TimedEvent> &events);
    void setUsable(bool on);

signals:
    void changed(int id, const QStringList &words); /* or a new one, if 'id' is 0 */
    void removed(int id);

private:
    void ask(bool edit);
    int chosen() const;
    void showButtons();

    bool states, usable = true;
    QSharedPointer<const mcf_topology> topology;
    QList<TimedEvent> events;
    QTableWidget *table;
    QPushButton *add, *edit, *remove;
};

/* The timed events of a network that is on: starts them, and shows what happens. */
class EventsDialog : public QDialog {
    Q_OBJECT
public:
    EventsDialog(const mcf_vm_manager &manager, const NetInfo &net, QWidget *parent = nullptr);
    QString networkId() const { return net.id; }
    /* Returns false if it has to be closed, because the network has changed. */
    bool display(const NetInfo &net);

signals:
    void acted(); /* something in the network was changed */

private:
    void read() { send({}); }
    void send(const QStringList &requests); /* one after the other, and then reads the events */
    void showState();

    mcf_vm_manager manager;
    NetInfo net;
    EventsPanel *panel;
    QLabel *state;
    QPushButton *start, *stop;
    QTimer timer;
    QString now, problem; /* now: "off", "running" or "done" */
    double seconds = 0;
    int asked = 0, count = 0, done = 0;
    bool waiting = false;
};
