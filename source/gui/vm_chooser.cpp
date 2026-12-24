/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/vm_chooser.h"

#include <QAbstractItemView>
#include <QSignalBlocker>
#include <QStandardItemModel>

VmChooser::VmChooser(QWidget *parent) : QComboBox(parent)
{
    setFocusPolicy(Qt::StrongFocus);
    /* Later, because the answer replaces this list. */
    connect(this, &QComboBox::activated, this, &VmChooser::choose, Qt::QueuedConnection);
}

void VmChooser::display(const QList<VmInfo> &vms, const QMap<QString, QString> &busy, const QString &place)
{
    /* The list is made anew only when it changes, and not while it is open. */
    QString now = place;
    for (const VmInfo &vm : vms)
        now += QString("|%1 %2 %3 %4").arg(vm.name, QString::fromUtf8(vm.settings.net)).arg(int(vm.state))
                   .arg(busy.contains(vm.name) || !vm.error.isEmpty());
    if (now == shown || view()->isVisible())
        return;
    shown = now;
    QSignalBlocker block(this);
    clear();
    here.clear();
    setEnabled(true);
    setToolTip(QString());
    addItem(tr("(none)"));
    names = QStringList(QString());
    for (const VmInfo &vm : vms) {
        QString at = QString::fromUtf8(vm.settings.net), text = vm.name;
        bool usable = vm.error.isEmpty() && vm.state == MCF_VM_STOPPED && !busy.contains(vm.name);
        bool isHere = vm.error.isEmpty() && at == place;
        if (!isHere && !usable)
            text = vm.error.isEmpty() ? tr("%1 - shut it down first").arg(vm.name) : tr("%1 - damaged").arg(vm.name);
        else if (!isHere && at.contains('/'))
            text = tr("%1 - now at %2").arg(vm.name, at);
        addItem(text);
        names.append(vm.name);
        if (isHere) {
            here = vm.name;
            setCurrentIndex(count() - 1);
            setEnabled(usable);
            if (!usable)
                setToolTip(tr("Shut down %1 to change this.").arg(vm.name));
        } else if (!usable) {
            static_cast<QStandardItemModel *>(model())->item(count() - 1)->setEnabled(false);
        }
    }
    insertSeparator(count());
    addItem(QIcon(":/icons/create.png"), tr("Create a virtual machine..."));
}

void VmChooser::choose(int row)
{
    bool create = row == count() - 1;
    QString vm = names.value(row);
    shown.clear(); /* so that a change that fails is not left showing */
    if (create) {
        setCurrentIndex(qMax(0, int(names.indexOf(here))));
        emit createWanted();
    } else if (vm != here) {
        emit vmChosen(vm);
    }
}
