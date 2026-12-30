/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/vms.h"

#include <QCoreApplication>

static void addName(const char *name, void *context)
{
    static_cast<QStringList *>(context)->append(QString::fromUtf8(name));
}

static QStringList listFolder(const mcf_vm_manager &manager, const char *folder)
{
    char path[MCF_PATH];
    QStringList names;
    if (mcf_path(path, "%s/%s", manager.home, folder))
        mcf_list_dir(path, addName, &names);
    names.sort();
    return names;
}

QList<VmInfo> readVms(mcf_vm_manager manager, const QSet<QString> &busy)
{
    QList<VmInfo> vms;
    for (const QString &name : listFolder(manager, "vms")) {
        char path[MCF_PATH];
        QByteArray id = name.toUtf8();
        if (!mcf_path(path, "%s/vms/%s/vm.conf", manager.home, id.constData()) || !mcf_exists(path))
            continue;
        VmInfo vm;
        vm.name = name;
        if (!mcf_vm_load(&manager, id.constData(), &vm.settings))
            vm.error = QString::fromUtf8(manager.message);
        else if (!busy.contains(name))
            vm.state = mcf_vm_get_state(&manager, id.constData());
        vm.away = vm.settings.store[0] && !mcf_exists(vm.settings.store);
        char folder[MCF_PATH];
        if (mcf_usb_folder(&manager, id.constData(), folder))
            vm.usb = QString::fromUtf8(folder);
        if (mcf_cd_file(&manager, id.constData(), folder))
            vm.disc = QString::fromUtf8(folder);
        vms.append(vm);
    }
    return vms;
}

bool vmAllows(const VmInfo &vm, bool busy, VmAction action)
{
    bool good = !busy && vm.error.isEmpty(), off = vm.state == MCF_VM_STOPPED;
    switch (action) {
    case VmAction::Start:
    case VmAction::Settings:
    case VmAction::Move:
    case VmAction::Image: return good && off;
    case VmAction::ShutDown: return good && vm.state == MCF_VM_RUNNING;
    case VmAction::PowerOff: return good && !off;
    case VmAction::Eject: return good && off && vm.settings.iso[0];
    case VmAction::Cd:
    case VmAction::Usb: return good && vm.state != MCF_VM_NOT_RESPONDING;
    case VmAction::Snapshots: return good;
    case VmAction::Reset: return good && off && vm.settings.base[0];
    case VmAction::Delete: return !busy && off; /* also when it is damaged */
    }
    return false;
}

QString usbText(const VmInfo *vm)
{
    return vm && !vm->usb.isEmpty() ? QCoreApplication::translate("Units", "Unplug the &USB drive")
                                    : QCoreApplication::translate("Units", "Plug in a &USB drive...");
}

QString gigabytes(unsigned megabytes)
{
    return QCoreApplication::translate("Units", "%1 GB").arg(megabytes / 1024.0, 0, 'g', 3);
}

QStringList readImages(const mcf_vm_manager &manager)
{
    QStringList names = listFolder(manager, "images");
    names.removeIf([](const QString &name) { return name.startsWith('.') || name.endsWith(".part"); });
    return names;
}

QString findProblems(mcf_vm_manager manager)
{
    if (!manager.qemu[0] || !manager.qemu_img[0])
        return QCoreApplication::translate("Problems",
#ifdef _WIN32
            "QEMU, the program that runs virtual machines, is not installed. Install it from "
            "https://www.qemu.org/download/#windows, then start MCFabric again."
#else
            "QEMU, the program that runs virtual machines, is not installed. On Ubuntu, run:\n"
            "sudo apt install qemu-system-x86 qemu-system-gui qemu-utils\n"
            "Then start MCFabric again."
#endif
        );
    if (!mcf_vm_test_accel(&manager, mcf_vm_default_accel()))
        return QCoreApplication::translate("Problems",
#ifdef _WIN32
            "Virtual machines cannot run at full speed on this computer yet.\n"
            "1. In \"Turn Windows features on or off\", turn on \"Windows Hypervisor Platform\", "
            "then restart the computer.\n"
            "2. If that does not help, turn on virtualization (Intel VT-x or AMD-V) in the "
            "computer's BIOS/UEFI settings."
#else
            "Virtual machines cannot run at full speed on this computer yet.\n"
            "1. On Ubuntu, run: sudo usermod -aG kvm $USER\nThen log out and in again.\n"
            "2. If that does not help, turn on virtualization (Intel VT-x or AMD-V) in the "
            "computer's BIOS/UEFI settings."
#endif
            ) + "\n\n" + QString::fromUtf8(manager.message).trimmed();
    return QString();
}
