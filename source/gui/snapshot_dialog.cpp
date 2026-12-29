/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/snapshot_dialog.h"

#include <QDateTime>
#include <QDialogButtonBox>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpressionValidator>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QtConcurrent>

SnapshotDialog::SnapshotDialog(const mcf_vm_manager &m, const VmInfo &v, QWidget *parent) : QDialog(parent), manager(m), vm(v)
{
    setObjectName("snapshots");
    setWindowTitle(tr("Snapshots of %1").arg(vm.name));
    auto *about = new QLabel(tr("A snapshot remembers everything on the disks. If something breaks later, go back to it."));
    about->setWordWrap(true);
    name = new QLineEdit;
    name->setObjectName("snapshotName");
    name->setMaxLength(MCF_SNAPSHOT_NAME - 1);
    name->setPlaceholderText(tr("Name, such as: Before the firewall lab"));
    name->setAccessibleName(tr("Name of the new snapshot"));
    name->setValidator(new QRegularExpressionValidator(QRegularExpression("[A-Za-z0-9][A-Za-z0-9 ._,()-]*"), name));
    take = new QPushButton(tr("&Take a snapshot"));
    take->setObjectName("snapshotTake");
    table = new QTableWidget(0, 2);
    table->setObjectName("snapshotList");
    table->setAccessibleName(tr("Snapshots"));
    table->setHorizontalHeaderLabels({tr("Snapshot"), tr("Taken")});
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table->verticalHeader()->hide();
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    restore = new QPushButton(tr("&Go back to it..."));
    restore->setObjectName("snapshotRestore");
    drop = new QPushButton(tr("&Delete..."));
    drop->setObjectName("snapshotDrop");
    drop->setToolTip(tr("Forget this snapshot. The virtual machine stays as it is now."));
    state = new QLabel;
    state->setObjectName("snapshotState");
    state->setWordWrap(true);
    auto *close = new QDialogButtonBox(QDialogButtonBox::Close);
    for (QPushButton *b : {restore, drop, close->button(QDialogButtonBox::Close)})
        b->setAutoDefault(false);

    auto *top = new QHBoxLayout;
    top->addWidget(name, 1);
    top->addWidget(take);
    auto *row = new QHBoxLayout;
    row->addWidget(restore);
    row->addWidget(drop);
    row->addStretch();
    row->addWidget(close);
    auto *layout = new QVBoxLayout(this);
    layout->addWidget(about);
    layout->addLayout(top);
    layout->addWidget(table, 1);
    layout->addWidget(state);
    layout->addLayout(row);
    resize(520, 380);

    connect(name, &QLineEdit::textChanged, this, &SnapshotDialog::showState);
    connect(table, &QTableWidget::itemSelectionChanged, this, &SnapshotDialog::showState);
    connect(close, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(take, &QPushButton::clicked, this, [this] {
        const QString wanted = name->text().trimmed();
        name->clear();
        emit takeWanted(vm.name, wanted);
    });
    connect(restore, &QPushButton::clicked, this, [this] {
        const QString to = chosen();
        const bool on = vm.state != MCF_VM_STOPPED;
        if (sure(tr("Go back to this snapshot?"), tr("Everything done in %1 since \"%2\" will be erased. This cannot be undone.").arg(vm.name, to) +
                 (on ? tr("\n\n%1 is on. It will be turned off and started again.").arg(vm.name) : QString())))
            emit restoreWanted(vm.name, to);
    });
    connect(drop, &QPushButton::clicked, this, [this] {
        const QString which = chosen();
        if (sure(tr("Delete this snapshot?"), tr("You can then no longer go back to \"%1\". %2 stays as it is now.").arg(which, vm.name)))
            emit deleteWanted(vm.name, which);
    });
    showState();
    read();
}

bool SnapshotDialog::sure(const QString &title, const QString &text)
{
    return QMessageBox::warning(this, title, text, QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Yes;
}

QString SnapshotDialog::chosen() const
{
    const QList<QTableWidgetItem *> items = table->selectedItems();
    return items.isEmpty() ? QString() : names.value(items[0]->row());
}

void SnapshotDialog::update(const VmInfo &now, const QString &what)
{
    const bool ended = !doing.isEmpty() && what.isEmpty();
    vm = now;
    doing = what;
    if (ended)
        read();
    showState();
}

void SnapshotDialog::read()
{
    if (reading) { /* the answer may be from before the last change */
        again = true;
        return;
    }
    reading = true;
    using Answer = QPair<QList<mcf_snapshot>, QString>;
    auto *watcher = new QFutureWatcher<Answer>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
        watcher->deleteLater();
        reading = false;
        if (std::exchange(again, false))
            read();
        else
            show(watcher->result().first, watcher->result().second);
    });
    watcher->setFuture(QtConcurrent::run([m = manager, id = vm.name.toUtf8()]() mutable {
        QList<mcf_snapshot> all(MCF_MAX_SNAPSHOTS);
        const int count = mcf_vm_snapshots(&m, id.constData(), all.data());
        all.resize(qMax(count, 0));
        return Answer(all, count < 0 ? QString::fromUtf8(m.message) : QString());
    }));
}

void SnapshotDialog::show(const QList<mcf_snapshot> &all, const QString &error)
{
    const QString was = chosen();
    names.clear();
    problem = error;
    table->clearSelection();
    table->setRowCount(int(all.size()));
    for (int r = 0; r < all.size(); r++) {
        const mcf_snapshot &s = all[all.size() - 1 - r]; /* the newest first */
        names.append(QString::fromUtf8(s.name));
        table->setItem(r, 0, new QTableWidgetItem(names.last()));
        table->setItem(r, 1, new QTableWidgetItem(QLocale().toString(QDateTime::fromSecsSinceEpoch(s.when), QLocale::ShortFormat)));
        if (names.last() == was)
            table->selectRow(r);
    }
    showState();
}

void SnapshotDialog::showState()
{
    const QString wanted = name->text().trimmed();
    const bool idle = doing.isEmpty() && vm.error.isEmpty(), off = vm.state == MCF_VM_STOPPED, used = names.contains(wanted),
               number = !wanted.isEmpty() && std::all_of(wanted.cbegin(), wanted.cend(), [](QChar c) { return c.isDigit(); });
    name->setEnabled(idle && off);
    take->setEnabled(idle && off && !wanted.isEmpty() && !used && !number);
    restore->setEnabled(idle && !chosen().isEmpty());
    drop->setEnabled(idle && off && !chosen().isEmpty());
    state->setText(!doing.isEmpty() ? doing : !problem.isEmpty() ? problem :
                   used ? tr("There is already a snapshot of this name. Choose another name.") :
                   number ? tr("A name needs at least one letter.") :
                   !off ? tr("%1 is on. Shut it down to take or delete a snapshot. You can go back to one now.").arg(vm.name) :
                   names.isEmpty() ? tr("There are no snapshots yet.") : QString());
}
