/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <atomic>
#include <memory>

#include <QDialog>
#include <QString>

extern "C" {
#include "virtualization/usb.h"
}

class QComboBox;
class QLabel;
class QPushButton;

/* Such as "1.2 of 2.7 GB". */
QString amountDone(qint64 done, qint64 total);

/* Asks which folder a VM gets as a USB drive, and remembers the last ones. */
class UsbDialog : public QDialog {
    Q_OBJECT
public:
    UsbDialog(const mcf_vm_manager &manager, const QString &vm, bool running, QWidget *parent = nullptr);
    ~UsbDialog() override;
    QString folder() const;
    void addFolder(const QString &path); /* offers it, and chooses it */
    void accept() override;

private:
    void say(const QString &about); /* the size, in a window that is high enough */
    void measure(); /* counts the files of the folder in the background */

    mcf_vm_manager manager;
    std::shared_ptr<std::atomic<bool>> stop; /* ends the counting */
    QComboBox *folders;
    QLabel *size;
    QPushButton *plug;
};
