/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <atomic>

#include <QDialog>

extern "C" {
#include "core/move.h"
}

class QLabel;
class QProgressBar;
class QPushButton;

/* Moves everything to another folder, or only the disks of one VM, and shows how far it is. exec()
 * returns whether it worked. When everything is moved, the new folder is remembered in the settings
 * before anything is deleted from the old one. */
class MoveDialog : public QDialog {
    Q_OBJECT
public:
    MoveDialog(const mcf_vm_manager &manager, const QString &folder, QWidget *parent = nullptr, const QString &vm = QString());
    QString message() const { return said; } /* why it failed, or what could not be deleted */
    void reject() override; /* cancels, and waits until that is done */

private:
    void showProgress();
    static int progress(void *context, int64_t done, int64_t total);
    static int use(void *context, const char *folder);

    std::atomic<qint64> copied{0}, size{0}; /* bytes */
    std::atomic<bool> cancel{false}, deleting{false};
    const QString vm;
    bool finished = false;
    QString said;
    QLabel *state;
    QProgressBar *bar;
    QPushButton *stop;
};
