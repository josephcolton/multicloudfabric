/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/move_dialog.h"

#include <QDialogButtonBox>
#include <QDir>
#include <QFutureWatcher>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrent>

enum { STEPS = 1000 };

MoveDialog::MoveDialog(const mcf_vm_manager &manager, const QString &folder, QWidget *parent, const QString &name)
    : QDialog(parent), vm(name)
{
    setObjectName("move");
    setWindowTitle(tr("Moving"));
    const QString to = folder.isEmpty() ? QString::fromUtf8(manager.home) : folder; /* back with the others */
    auto *about = new QLabel((vm.isEmpty() ? tr("Everything is copied to %1 and checked. Only then is it deleted from the old folder.") :
                              tr("The disks of %2 are copied to %1 and checked. Only then are they deleted from the old folder."))
                                 .arg(QDir::toNativeSeparators(to).toHtmlEscaped(), vm));
    about->setWordWrap(true);
    bar = new QProgressBar;
    bar->setRange(0, STEPS);
    bar->setAccessibleName(tr("How much is done"));
    state = new QLabel;
    state->setObjectName("moveState");
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    stop = buttons->button(QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::rejected, this, &MoveDialog::reject);
    auto *layout = new QVBoxLayout(this);
    layout->addWidget(about);
    layout->addWidget(bar);
    layout->addWidget(state);
    layout->addWidget(buttons);
    resize(480, sizeHint().height());

    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &MoveDialog::showProgress);
    timer->start(100);
    showProgress();

    using Result = QPair<bool, QString>;
    auto *watcher = new QFutureWatcher<Result>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
        finished = true;
        said = watcher->result().second;
        copied = size.load();
        QDialog::done(watcher->result().first ? Accepted : Rejected);
    });
    watcher->setFuture(QtConcurrent::run([this, m = manager, to = folder.toUtf8(), one = vm.toUtf8()]() mutable {
        const mcf_move_steps steps = {progress, use, this};
        bool ok = (one.isEmpty() ? mcf_move_home(&m, to.constData(), &steps) :
                                   mcf_move_vm(&m, one.constData(), to.constData(), &steps)) != 0;
        return Result(ok, QString::fromUtf8(m.message));
    }));
}

int MoveDialog::progress(void *context, int64_t done, int64_t total)
{
    auto *d = static_cast<MoveDialog *>(context);
    d->size = total;
    d->copied = done;
    return !d->cancel;
}

/* Called from the background thread. */
int MoveDialog::use(void *context, const char *folder)
{
    auto *d = static_cast<MoveDialog *>(context);
    if (d->vm.isEmpty()) {
        QSettings settings;
        settings.setValue("folder", QString::fromUtf8(folder));
        settings.sync();
        if (settings.status() != QSettings::NoError)
            return 0;
    }
    d->deleting = true;
    return 1;
}

void MoveDialog::showProgress()
{
    const double gb = 1 << 30;
    const qint64 all = size, now = copied;
    bar->setValue(all > 0 ? int(STEPS * double(now) / double(all)) : 0);
    stop->setEnabled(!cancel && !deleting);
    if (deleting)
        state->setText(tr("Deleting the old files..."));
    else if (cancel)
        state->setText(tr("Canceling..."));
    else if (all > 0)
        state->setText(tr("%1 of %2 GB copied and checked").arg(double(now) / 2 / gb, 0, 'f', 1).arg(double(all) / 2 / gb, 0, 'f', 1));
    else
        state->setText(tr("Looking at the files..."));
}

void MoveDialog::reject()
{
    if (!deleting)
        cancel = true;
    showProgress();
}
