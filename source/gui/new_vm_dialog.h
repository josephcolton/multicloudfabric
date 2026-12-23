/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QDialog>

#include "gui/vms.h"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QRadioButton;
class QSpinBox;

/* Asks for a new VM's settings. It creates nothing itself. */
class NewVmDialog : public QDialog {
    Q_OBJECT
public:
    NewVmDialog(const mcf_vm_manager &manager, const QStringList &taken, QWidget *parent = nullptr);

    mcf_vm settings() const;
    unsigned diskGb() const;
    QByteArray password() const; /* empty for none */
    bool startNow() const;
    void setInstaller(const QString &file);

private:
    void browse();
    void update();
    QString problem() const; /* why it cannot be created yet */

    mcf_vm_manager manager;
    QStringList taken;
    bool memoryChosen = false;
    QLineEdit *name, *installer, *passwordEdit;
    QRadioButton *fromInstaller, *fromImage;
    QPushButton *browseButton, *create;
    QComboBox *image;
    QDoubleSpinBox *memory;
    QSpinBox *cpus, *disk;
    QCheckBox *start;
    QLabel *passwordLabel, *message;
};
