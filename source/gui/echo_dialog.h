/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <atomic>
#include <memory>

#include <QDialog>

#include "gui/networks.h"

class QComboBox;
class QPlainTextEdit;
class QPushButton;

/* Pings, or finds the way, from an echo host or router in a running network. */
class EchoDialog : public QDialog {
    Q_OBJECT
public:
    EchoDialog(const mcf_vm_manager &manager, const NetInfo &net, QWidget *parent = nullptr);
    ~EchoDialog() override;
    /* Pings from this device, or to it if it cannot send any. */
    void choose(const QString &device);
    QString networkId() const { return network; }

private:
    void test(bool trace);

    mcf_vm_manager manager;
    QString network;
    QComboBox *from, *to; /* with the names of devices as data */
    QPushButton *ping, *trace;
    QPlainTextEdit *result;
    std::shared_ptr<std::atomic<bool>> closed; /* outlives the dialog, for a test still running */
};
