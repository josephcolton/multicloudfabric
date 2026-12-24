/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QDialog>
#include <QSharedPointer>

extern "C" {
#include "core/lab.h"
}

class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;

/* Asks for a small network: hosts on one switch, and a router. It only makes
 * the text of a topology file, and writes nothing itself. */
class NewNetworkDialog : public QDialog {
    Q_OBJECT
public:
    /* The file will go in 'folder'. 'taken' has the names of the networks. */
    NewNetworkDialog(const mcf_vm_manager &manager, const QStringList &taken, const QString &folder,
                     QWidget *parent = nullptr);

    QString file() const;
    QByteArray topology() const;
    void addHost(const QString &name = QString());

private:
    void update();
    QString problem(); /* why it cannot be created yet */
    QLineEdit *cell(int row, int column) const;

    mcf_vm_manager manager;
    QStringList taken;
    QString folder;
    QSharedPointer<mcf_topology> parsed; /* large, so it is kept between checks */
    QLineEdit *name, *address;
    QCheckBox *dhcp, *internet;
    QLabel *range, *message;
    QTableWidget *hosts;
    QPushButton *create;
};
