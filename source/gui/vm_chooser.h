/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QComboBox>
#include <QMap>

#include "gui/vms.h"

/* The list from which a VM is chosen for a host, or a new one is made. */
class VmChooser : public QComboBox {
    Q_OBJECT
public:
    explicit VmChooser(QWidget *parent = nullptr);
    /* 'place' is the host, as in mcf_vm.net. 'busy' has the VMs being worked on. */
    void display(const QList<VmInfo> &vms, const QMap<QString, QString> &busy, const QString &place);

signals:
    void vmChosen(const QString &vm); /* another one, or none if it is empty */
    void createWanted();

private:
    void choose(int row);

    QString here; /* the VM that is there now */
    QStringList names;
    QString shown; /* what the list was last made from */
};
