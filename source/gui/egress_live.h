/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QTimer>
#include <QWidget>

#include "gui/egress_panel.h"
#include "gui/networks.h"

/* The egress costs of a network that is on, as they grow. They can be changed too. */
class EgressLive : public QWidget {
    Q_OBJECT
public:
    explicit EgressLive(const mcf_vm_manager &manager, QWidget *parent = nullptr);
    void display(const NetInfo &net);
    void setInterfaces(const QStringList &names); /* only these, unless there are none */

protected:
    void showEvent(QShowEvent *event) override;

private:
    void read();
    /* Sends these one after the other, and then reads the costs. */
    void send(const QStringList &requests);
    void showRules();

    mcf_vm_manager manager;
    NetInfo net;
    QStringList only;
    QList<EgressRule> rules; /* all of the network */
    EgressPanel *panel;
    QTimer timer;
    int asked = 0; /* to ignore answers that come too late */
    bool waiting = false;
};
