/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QComboBox>

#include "gui/vms.h"

/* Chooses where the disks of a VM are kept: with all the others, or in another folder. */
class FolderBox : public QComboBox {
    Q_OBJECT
public:
    explicit FolderBox(const mcf_vm_manager &manager, QWidget *parent = nullptr);
    QString folder() const { return currentData().toString(); } /* empty: with the others */
    bool addFolder(const QString &folder); /* offers it, and chooses it */

private:
    void insert(int index, const QString &folder);
    void choose(int index);

    mcf_vm_manager manager;
    int before = 0;
};
