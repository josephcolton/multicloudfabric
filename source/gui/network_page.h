/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QWidget>

#include "gui/networks.h"
#include "gui/vms.h"

class NetworkMap;
class QLabel;
class QListWidget;
class QStackedWidget;
class QTableWidget;

/* The networks: a list, and a map and table of the chosen one. It only shows
 * them. The main window does the work. */
class NetworkPage : public QWidget {
    Q_OBJECT
public:
    explicit NetworkPage(QWidget *parent = nullptr);
    /* 'busy' says what is being done with some of the VMs and networks. */
    void display(const QList<NetInfo> &networks, const QList<VmInfo> &vms, const QMap<QString, QString> &busy);
    const NetInfo *selected() const;
    void select(const QString &id);

signals:
    void selectionChanged();
    void openWanted();
    void newWanted();
    void deviceClicked(const QString &name); /* on the map of the chosen network, to test it */
    void linkClicked(const QString &iface); /* the same for a link, named by one end */
    void menuWanted(const QString &name, const QPoint &at); /* no name: for the whole network */
    void linkMenuWanted(const QString &iface, const QPoint &at);
    /* The user chose a VM for a host interface, or none if 'vm' is empty. */
    void vmChosen(const QString &network, const QString &iface, const QString &vm);
    void vmWanted(const QString &network, const QString &iface); /* a new one there */

private:
    void showSelected();
    void showHosts(const NetInfo &net);

    QList<NetInfo> networks;
    QList<VmInfo> vms;
    QMap<QString, QString> busy;
    QString shown; /* what the table was last made from */
    QStackedWidget *pages;
    QListWidget *list;
    QLabel *title, *advice;
    NetworkMap *map;
    QTableWidget *table;
};

/* The name that work on a network has in 'busy'. No VM can have such a name. */
QString networkKey(const QString &id);
