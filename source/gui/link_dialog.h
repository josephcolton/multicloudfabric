/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <functional>

#include <QDialog>
#include <QSharedPointer>
#include <QTimer>

#include "gui/networks.h"

class LinkForm;
class QComboBox;
class QLabel;
class QPushButton;

/* Changes the links of a network while it is on. The changes are not kept when it
 * is turned off, because the topology stays as it is. */
class LinkDialog : public QDialog {
    Q_OBJECT
public:
    LinkDialog(const mcf_vm_manager &manager, const NetInfo &net, QWidget *parent = nullptr);
    void choose(const QString &iface); /* the link at either end */
    QString networkId() const { return net.id; }
    /* Brings it up to date. Returns false if it cannot be, because the network has changed. */
    bool display(const NetInfo &net);

private:
    void ask(const QString &request, const std::function<void(const QStringList &)> &done);
    void read();
    void change(const QStringList &words);
    void showState();

    mcf_vm_manager manager;
    NetInfo net;
    QSharedPointer<const mcf_topology> topology;
    QComboBox *link; /* the name of one end as data */
    LinkForm *form;
    QLabel *state, *counts;
    QPushButton *apply, *reset, *cable;
    QTimer timer;
    int asked = 0; /* counts what was chosen or changed, to ignore answers that come too late */
    bool reading = false, filled = false, edited = false, working = false, down = false;
};
