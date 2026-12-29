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
class NameField;

/* A free place for a VM in a network. */
struct VmPlace {
    QString title, net; /* net is as in mcf_vm */
    bool internet;      /* can it be reached from there? */
};

/* Asks for a new VM's settings. It creates nothing itself. */
class NewVmDialog : public QDialog {
    Q_OBJECT
public:
    NewVmDialog(const mcf_vm_manager &manager, const QStringList &taken, const QList<VmPlace> &places,
                QWidget *parent = nullptr);

    mcf_vm settings() const;
    unsigned diskGb() const;
    QByteArray password() const; /* empty for none */
    bool startNow() const;
    void setInstaller(const QString &file);
    bool addFolder(const QString &folder); /* offers it for the disk, and chooses it */
    void setNetwork(const QString &net); /* chooses one of the places */

private:
    void browse();
    void chooseFolder(int index);
    void insertFolder(int index, const QString &folder);
    void update();
    QString problem() const; /* why it cannot be created yet */

    mcf_vm_manager manager;
    QStringList taken;
    bool memoryChosen = false;
    QList<VmPlace> places;
    NameField *name;
    QLineEdit *installer, *passwordEdit;
    QRadioButton *fromInstaller, *fromImage;
    QPushButton *browseButton, *create;
    QComboBox *image, *network, *folder;
    int folderBefore = 0;
    QDoubleSpinBox *memory;
    QSpinBox *cpus, *disk;
    QCheckBox *start;
    QLabel *passwordLabel, *networkNote, *message;
};
