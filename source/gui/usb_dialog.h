/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QDialog>
#include <QString>

class QComboBox;
class QPushButton;

/* Asks which folder a VM gets as a USB drive, and remembers the last ones. */
class UsbDialog : public QDialog {
    Q_OBJECT
public:
    explicit UsbDialog(const QString &vm, bool running, QWidget *parent = nullptr);
    QString folder() const;
    void addFolder(const QString &path); /* offers it, and chooses it */
    void accept() override;

private:
    QComboBox *folders;
    QPushButton *plug;
};
