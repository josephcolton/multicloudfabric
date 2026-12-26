/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QDialog>

#include "gui/vms.h"

class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;

/* The snapshots of a VM. The main window does what is asked, and says how the VM is now. */
class SnapshotDialog : public QDialog {
    Q_OBJECT
public:
    SnapshotDialog(const mcf_vm_manager &manager, const VmInfo &vm, QWidget *parent = nullptr);
    void update(const VmInfo &vm, const QString &doing); /* 'doing': what is being done with it, or empty */

signals:
    void takeWanted(const QString &vm, const QString &snapshot);
    void restoreWanted(const QString &vm, const QString &snapshot);
    void deleteWanted(const QString &vm, const QString &snapshot);

private:
    void read();
    void show(const QList<mcf_snapshot> &all, const QString &error);
    void showState();
    QString chosen() const;
    bool sure(const QString &title, const QString &text);

    mcf_vm_manager manager;
    VmInfo vm;
    QString doing, problem;
    QStringList names;
    bool reading = false, again = false;
    QTableWidget *table;
    QLineEdit *name;
    QPushButton *take, *restore, *drop;
    QLabel *state;
};
