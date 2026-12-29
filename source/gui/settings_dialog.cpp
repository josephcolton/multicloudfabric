/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/settings_dialog.h"

#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QThread>

SettingsDialog::SettingsDialog(const VmInfo &vm, QWidget *parent)
    : QDialog(parent), name(vm.name), before(vm.settings), now(vm.settings)
{
    setObjectName("vmSettings");
    setWindowTitle(tr("Settings of %1").arg(name));
    memory = new QDoubleSpinBox;
    memory->setObjectName("memory");
    memory->setRange(0.5, 256);
    memory->setSingleStep(0.5);
    memory->setDecimals(1);
    memory->setSuffix(tr(" GB"));
    memory->setValue(before.memory / 1024.0);
    cpus = new QSpinBox;
    cpus->setObjectName("cpus");
    cpus->setRange(1, qMax(int(before.cpus), qBound(1, QThread::idealThreadCount(), 64)));
    cpus->setValue(int(before.cpus));

    disks = new QTableWidget(0, 2);
    disks->setObjectName("disks");
    disks->setAccessibleName(tr("Disks"));
    disks->setHorizontalHeaderLabels({tr("Name in Linux"), tr("Size")});
    disks->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    disks->verticalHeader()->hide();
    disks->setSelectionBehavior(QAbstractItemView::SelectRows);
    disks->setSelectionMode(QAbstractItemView::SingleSelection);
    disks->setEditTriggers(QAbstractItemView::NoEditTriggers);
    disks->setMinimumHeight(fontMetrics().lineSpacing() * 9);
    size = new QSpinBox;
    size->setObjectName("diskSize");
    size->setAccessibleName(tr("Size of the new disk"));
    size->setRange(1, 2000);
    size->setSuffix(tr(" GB"));
    size->setToolTip(tr("The most it can grow to. An empty disk takes almost no space."));
    add = new QPushButton(tr("&Add a disk"));
    add->setObjectName("diskAdd");
    remove = new QPushButton(tr("&Remove"));
    remove->setObjectName("diskRemove");
    for (QPushButton *b : {add, remove})
        b->setAutoDefault(false);
    auto *row = new QHBoxLayout;
    row->addWidget(size);
    row->addWidget(add);
    row->addStretch();
    row->addWidget(remove);
    note = new QLabel;
    note->setObjectName("diskNote");
    note->setWordWrap(true);
    note->setMinimumHeight(fontMetrics().lineSpacing() * 2); /* so that nothing moves */
    note->setAlignment(Qt::AlignTop | Qt::AlignLeft);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, this, &SettingsDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    auto *form = new QFormLayout(this);
    form->addRow(tr("&Memory:"), memory);
    form->addRow(tr("&Processors:"), cpus);
    form->addRow(tr("&Disks:"), disks);
    form->addRow(QString(), row);
    form->addRow(QString(), note);
    form->addRow(buttons);
    resize(460, sizeHint().height());

    connect(add, &QPushButton::clicked, this, &SettingsDialog::addDisk);
    connect(remove, &QPushButton::clicked, this, &SettingsDialog::removeDisk);
    connect(disks, &QTableWidget::itemSelectionChanged, this, [this] { remove->setEnabled(chosen()); });
    showDisks();
}

unsigned SettingsDialog::chosen() const
{
    const QList<QTableWidgetItem *> items = disks->selectedItems();
    const unsigned number = items.isEmpty() ? 1 : numbers.value(items[0]->row(), 1);
    return number > 1 ? number : 0;
}

void SettingsDialog::addDisk()
{
    for (unsigned &gb : now.extra)
        if (!gb) {
            gb = unsigned(size->value());
            break;
        }
    showDisks();
}

void SettingsDialog::removeDisk()
{
    if (const unsigned number = chosen()) {
        now.extra[number - 2] = 0;
        replaced[number - 2] = before.extra[number - 2] != 0;
    }
    showDisks();
}

void SettingsDialog::showDisks()
{
    bool full = true, fresh = false;
    numbers = {1};
    for (unsigned i = 0; i < MCF_EXTRA_DISKS; i++) {
        full = full && now.extra[i];
        fresh = fresh || (now.extra[i] && (!before.extra[i] || replaced[i]));
        if (now.extra[i])
            numbers.append(i + 2);
    }
    disks->clearSelection();
    disks->setRowCount(int(numbers.size()));
    for (int r = 0; r < numbers.size(); r++) {
        char device[12];
        mcf_vm_disk_device(&now, numbers[r], device);
        disks->setItem(r, 0, new QTableWidgetItem(QString::fromLatin1(device)));
        disks->setItem(r, 1, new QTableWidgetItem(r ? tr("%1 GB").arg(now.extra[numbers[r] - 2]) : tr("(holds the system)")));
    }
    add->setEnabled(!full);
    remove->setEnabled(false);
    note->setText(fresh ? tr("A new disk is empty. In the virtual machine, partition it, format it and mount it.") :
                  full ? tr("It has as many disks as it can have.") : QString());
}

SettingsDialog::Changes SettingsDialog::changes() const
{
    Changes c{unsigned(memory->value() * 1024), unsigned(cpus->value()), {}, {}};
    for (unsigned i = 0; i < MCF_EXTRA_DISKS; i++) {
        const bool gone = before.extra[i] && (!now.extra[i] || replaced[i]);
        if (gone)
            c.removed.append(i + 2);
        if (now.extra[i] && (!before.extra[i] || gone))
            c.added.append({i + 2, now.extra[i]});
    }
    return c;
}

void SettingsDialog::accept()
{
    QStringList gone;
    for (unsigned number : changes().removed) {
        char device[12];
        mcf_vm_disk_device(&before, number, device);
        gone.append(tr("%1 (%2 GB)").arg(QString::fromLatin1(device)).arg(before.extra[number - 2]));
    }
    if (gone.isEmpty() ||
        QMessageBox::warning(this, tr("Delete a disk?"),
            tr("Everything on %1 will be deleted, also from the snapshots of %2. This cannot be undone.\n\nIf %2 mounts it "
               "when it starts, remove its line from /etc/fstab first, or %2 may not start.").arg(gone.join(", "), name),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Yes)
        QDialog::accept();
}

bool SettingsDialog::save(mcf_vm_manager &m, const QByteArray &vm, const Changes &c)
{
    if (!mcf_vm_set_hardware(&m, vm.constData(), c.memory, c.cpus))
        return false;
    for (unsigned number : c.removed)
        if (!mcf_vm_remove_disk(&m, vm.constData(), number))
            return false;
    for (const auto &[number, gb] : c.added)
        if (!mcf_vm_add_disk(&m, vm.constData(), number, gb))
            return false;
    return true;
}
