/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <functional>

#include <QDialog>
#include <QElapsedTimer>
#include <QMap>
#include <QSharedPointer>
#include <QTimer>

#include "gui/link_stats.h"

class EgressLive;
class LinkForm;
class LinkGraphs;
class QComboBox;
class QLabel;
class QPushButton;
class QTabWidget;

/* Changes the links of a network while it is on, and shows how busy they are. The changes are not kept when it
 * is turned off, because the topology stays as it is. */
class LinkDialog : public QDialog {
    Q_OBJECT
public:
    LinkDialog(const mcf_vm_manager &manager, const NetInfo &net, LinkStats *stats, QWidget *parent = nullptr);
    void choose(const QString &iface); /* the link at either end */
    QString networkId() const { return net.id; }
    /* Brings it up to date. Returns false if it cannot be, because the network has changed. */
    bool display(const NetInfo &net);
    ~LinkDialog() override; /* ends its recordings */

private:
    void record(); /* starts or ends one */
    void openRecording();
    QString recordedEnd() const; /* the end of the link where frames are recorded */
    void ask(const QString &request, const std::function<void(const QStringList &)> &done);
    void read();
    void change(const QStringList &words);
    void showState();
    void showBusy();
    void showGraphs();
    void showEgress();

    mcf_vm_manager manager;
    NetInfo net;
    QSharedPointer<const mcf_topology> topology;
    LinkStats *stats;
    QComboBox *link; /* the name of one end as data */
    QComboBox *range;
    QTabWidget *tabs;
    LinkGraphs *graphs;
    EgressLive *egress;
    QPushButton *pause;
    LinkForm *form;
    QLabel *state, *counts, *busy, *recorded;
    QPushButton *apply, *reset, *cable, *recorder, *opener;
    QMap<QString, QString> files; /* the last recording of each interface */
    QMap<QString, quint64> recording; /* those that go on now, and their frames */
    QStringList mine; /* those that this window started */
    QTimer timer;
    QMap<QString, QElapsedTimer> missing; /* since each host's VM last missed frames */
    int asked = 0; /* counts what was chosen or changed, to ignore answers that come too late */
    bool reading = false, filled = false, edited = false, working = false, down = false, off = false;
};
