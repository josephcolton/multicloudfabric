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
class QRadioButton;
class QTableWidget;
class NameField;

/* Asks for a small network: hosts on one switch, and a router. It only makes
 * the text of a topology file, and writes nothing itself. */
class NewNetworkDialog : public QDialog {
    Q_OBJECT
public:
    /* 'taken' has the names of the networks. */
    NewNetworkDialog(const mcf_vm_manager &manager, const QStringList &taken, QWidget *parent = nullptr);

    QString network() const; /* its name */
    bool draw() const; /* start with an empty drawing */
    QByteArray topology() const;
    void addHost(const QString &name = QString());

private:
    void update();
    QString problem(); /* why it cannot be created yet */
    QString settingsProblem(QLineEdit **wrongField);
    QLineEdit *cell(int row, int column) const;

    mcf_vm_manager manager;
    QStringList taken;
    QSharedPointer<mcf_topology> parsed; /* large, so it is kept between checks */
    NameField *name;
    QLineEdit *address;
    QCheckBox *dhcp, *internet;
    QLabel *range, *message;
    QTableWidget *hosts;
    QPushButton *create;
    QRadioButton *empty;
    QWidget *details; /* the settings of a small network */
};
