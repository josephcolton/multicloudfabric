/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

extern "C" {
#include "virtualization/vm.h"
}

/* Reads the VMs and images. These can take a moment, so the windows call them
 * from background threads, each with its own copy of the manager. */
struct VmInfo {
    QString name, error; /* error: why its settings cannot be read */
    mcf_vm settings{};
    mcf_vm_state state = MCF_VM_STOPPED;
};

/* Does not contact the VMs in 'busy', which something else is working on. */
QList<VmInfo> readVms(mcf_vm_manager manager, const QSet<QString> &busy);
QStringList readImages(const mcf_vm_manager &manager);
/* What stops this computer from running VMs, or empty if nothing does. */
QString findProblems(mcf_vm_manager manager);
