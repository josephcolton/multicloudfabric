/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QDialog>

#include "gui/vms.h"

class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QTableWidget;

/* The memory, processors and disks of a VM. Nothing is changed until save() is called. */
class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    explicit SettingsDialog(const VmInfo &vm, QWidget *parent = nullptr);
    void accept() override; /* asks first if a disk is to be deleted */

    struct Changes {
        unsigned memory, cpus;
        QList<unsigned> removed;              /* numbers of disks */
        QList<QPair<unsigned, unsigned>> added; /* numbers and GB */
    };
    Changes changes() const;
    static bool save(mcf_vm_manager &manager, const QByteArray &vm, const Changes &changes);

private:
    void addDisk();
    void removeDisk();
    void showDisks();
    unsigned chosen() const; /* the number of a disk that can be removed, or 0 */

    QString name;
    mcf_vm before, now;
    bool replaced[MCF_EXTRA_DISKS] = {}; /* an old disk was removed; a new one may have its number */
    QList<unsigned> numbers; /* of the disk in each row */
    QDoubleSpinBox *memory;
    QSpinBox *cpus, *size;
    QTableWidget *disks;
    QPushButton *add, *remove;
    QLabel *note;
};
