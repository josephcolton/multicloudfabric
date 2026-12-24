/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <functional>

#include <QMap>
#include <QWidget>

#include "gui/networks.h"
#include "gui/vms.h"

class QLabel;
class QPushButton;
class QToolButton;
class VmChooser;

/* The VM at a host in a network, and all that can be done with it. It only
 * shows that. The main window does the work. */
class HostPanel : public QWidget {
    Q_OBJECT
public:
    explicit HostPanel(QWidget *parent = nullptr);
    void display(const NetInfo &net, const QString &iface, const QList<VmInfo> &vms, const QMap<QString, QString> &busy,
                 const std::function<VmView(const VmInfo &)> &describe);

signals:
    void vmChosen(const QString &vm); /* or none, if it is empty */
    void createWanted();
    void actionWanted(VmAction action, const QString &vm);

private:
    QString name; /* of the VM, or empty */
    VmChooser *chooser;
    QPushButton *create, *installed;
    QWidget *tools;
    QMap<VmAction, QToolButton *> buttons;
    QMap<VmAction, QAction *> others;
    QLabel *lamp, *state, *cable, *advice, *hint;
};
