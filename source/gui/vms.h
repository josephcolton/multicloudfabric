/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QIcon>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

extern "C" {
#include "virtualization/cd.h"
#include "virtualization/usb.h"
#include "virtualization/vm.h"
}

/* Reads the VMs and images. These can take a moment, so the windows call them
 * from background threads, each with its own copy of the manager. */
struct VmInfo {
    QString name, error; /* error: why its settings cannot be read */
    mcf_vm settings{};
    QString usb; /* the folder that is plugged in as a USB drive, or empty */
    QString disc; /* the file in its CD and DVD drive, or empty */
    mcf_vm_state state = MCF_VM_STOPPED;
    bool away = false; /* the folder of its disks was not found, as when its drive is unplugged */
};

/* What can be done with a VM, and whether it can be now. 'busy': something is
 * being done with it already. */
enum class VmAction { Start, ShutDown, PowerOff, Settings, Eject, Usb, Cd, Snapshots, Image, Move, Reset, Delete };
bool vmAllows(const VmInfo &vm, bool busy, VmAction action);
QString usbText(const VmInfo *vm); /* what the action for its USB drive would do */
QString gigabytes(unsigned megabytes);

/* How a VM is described to the user. */
struct VmView {
    QString state, facts, advice; /* what it is doing, came from, and needs next */
    QIcon lamp;
    bool installing = false; /* ask whether the installation is finished */
};

/* Does not contact the VMs in 'busy', which something else is working on. */
QList<VmInfo> readVms(mcf_vm_manager manager, const QSet<QString> &busy);
QStringList readImages(const mcf_vm_manager &manager);
/* What stops this computer from running VMs, or empty if nothing does. */
QString findProblems(mcf_vm_manager manager);
