/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/cd_dialog.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QVBoxLayout>

enum { Remembered = 8 };

CdDialog::CdDialog(const QString &vm, const QString &disc, bool running, bool installing, QWidget *parent) : QDialog(parent), disc(disc)
{
    setObjectName("cdDialog");
    setWindowTitle(tr("CD and DVD drive of %1").arg(vm));
    auto *about = new QLabel(tr("Choose an ISO file, which is a copy of a CD or DVD. %1 can read it, but not change it.").arg(vm));
    about->setWordWrap(true);
    auto *now = new QLabel(disc.isEmpty() ? tr("The drive is empty.") : tr("In the drive: %1").arg(QDir::toNativeSeparators(disc)));
    now->setObjectName("cdNow");
    now->setTextFormat(Qt::PlainText);
    now->setWordWrap(true);
    files = new QComboBox;
    files->setObjectName("cdFile");
    files->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    files->setMinimumContentsLength(36);
    files->setPlaceholderText(tr("No file chosen"));
    for (const QString &f : QSettings().value("cdFiles").toStringList())
        if (f != disc && QFileInfo(f).isFile())
            files->addItem(QDir::toNativeSeparators(f), f);
    files->setCurrentIndex(files->count() ? 0 : -1); /* the last one used */
    auto *browse = new QPushButton(tr("&Choose..."));
    browse->setAutoDefault(false);
    connect(browse, &QPushButton::clicked, this, [this] {
        const QString near = !file().isEmpty() ? file() : !this->disc.isEmpty() ? this->disc : QString();
        const QString chosen = QFileDialog::getOpenFileName(this, tr("Choose a CD or DVD"),
            near.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::DownloadLocation) : QFileInfo(near).path(),
            tr("CDs and DVDs (*.iso);;All files (*)"));
        if (!chosen.isEmpty())
            addFile(chosen);
    });
    auto *row = new QHBoxLayout;
    row->addWidget(files, 1);
    row->addWidget(browse);
    auto *more = new QLabel(running ? tr("Ubuntu Desktop shows the disc in the dock and in Files. On a server, mount it with <b style=\"white-space:nowrap\">sudo mount /dev/%1 /mnt</b>.")
                                          .arg(installing ? "sr1" : "sr0") :
                                      tr("%1 is off, so it finds the disc when you start it.").arg(vm.toHtmlEscaped()));
    more->setTextInteractionFlags(Qt::TextSelectableByMouse);
    more->setWordWrap(true);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    insert = buttons->addButton(tr("&Insert"), QDialogButtonBox::AcceptRole);
    insert->setObjectName("cdInsert");
    auto *eject = buttons->addButton(tr("&Eject"), QDialogButtonBox::ActionRole);
    eject->setObjectName("cdEject");
    eject->setAutoDefault(false);
    eject->setVisible(!disc.isEmpty());
    connect(eject, &QPushButton::clicked, this, [this] {
        ejecting = true;
        QDialog::accept();
    });
    connect(buttons, &QDialogButtonBox::accepted, this, &CdDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(files, &QComboBox::currentIndexChanged, this, &CdDialog::showWhatIsPossible);
    showWhatIsPossible();
    auto *layout = new QVBoxLayout(this);
    layout->setSpacing(12);
    layout->addWidget(about);
    layout->addWidget(now);
    layout->addLayout(row);
    layout->addWidget(more);
    layout->addWidget(buttons);
    resize(560, sizeHint().height());
}

void CdDialog::showWhatIsPossible() { insert->setEnabled(files->currentIndex() >= 0); }

QString CdDialog::file() const { return ejecting ? QString() : files->currentData().toString(); }

void CdDialog::addFile(const QString &path)
{
    const QString clean = QDir::cleanPath(path);
    int index = files->findData(clean);
    if (index < 0)
        files->insertItem(index = 0, QDir::toNativeSeparators(clean), clean);
    files->setCurrentIndex(index);
}

void CdDialog::accept()
{
    QStringList all{file()};
    if (!disc.isEmpty() && disc != file()) /* it may be wanted again next */
        all.append(disc);
    for (int i = 0; i < files->count() && all.size() < Remembered; i++)
        if (i != files->currentIndex() && !all.contains(files->itemData(i).toString()))
            all.append(files->itemData(i).toString());
    QSettings().setValue("cdFiles", all);
    QDialog::accept();
}
