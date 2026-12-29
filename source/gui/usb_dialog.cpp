/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/usb_dialog.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>

enum { Remembered = 8 };

UsbDialog::UsbDialog(const QString &vm, bool running, QWidget *parent) : QDialog(parent)
{
    setObjectName("usbDialog");
    setWindowTitle(tr("USB drive for %1").arg(vm));
    auto *about = new QLabel(tr("Choose a folder of this computer. %1 gets a USB drive with a copy of its files. When you unplug the drive, "
                                "what was changed on it is copied back to the folder.").arg(vm));
    about->setWordWrap(true);
    folders = new QComboBox;
    folders->setObjectName("usbFolder");
    folders->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    folders->setMinimumContentsLength(36);
    folders->setPlaceholderText(tr("No folder chosen"));
    for (const QString &f : QSettings().value("usbFolders").toStringList())
        if (QFileInfo(f).isDir())
            folders->addItem(QDir::toNativeSeparators(f), f);
    folders->setCurrentIndex(folders->count() ? 0 : -1); /* the last one used */
    auto *browse = new QPushButton(tr("&Choose..."));
    browse->setAutoDefault(false);
    connect(browse, &QPushButton::clicked, this, [this] {
        const QString chosen = QFileDialog::getExistingDirectory(this, tr("Choose a folder for the USB drive"),
                                                                 folder().isEmpty() ? QDir::homePath() : folder());
        if (!chosen.isEmpty())
            addFolder(chosen);
    });
    auto *row = new QHBoxLayout;
    row->addWidget(folders, 1);
    row->addWidget(browse);
    auto *more = new QLabel(running ? tr("Ubuntu Desktop shows the drive in the dock and in Files. Click it to see your files. On a server, find it with <b>lsblk</b>, then mount it, for "
                                         "example with <b>sudo mount /dev/sdb1 /mnt</b>.") :
                                      tr("%1 is off, so it finds the drive when you start it.").arg(vm));
    more->setTextInteractionFlags(Qt::TextSelectableByMouse);
    more->setWordWrap(true);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    plug = buttons->addButton(tr("&Plug in"), QDialogButtonBox::AcceptRole);
    plug->setObjectName("usbPlug");
    connect(buttons, &QDialogButtonBox::accepted, this, &UsbDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(folders, &QComboBox::currentIndexChanged, this, [this] { plug->setEnabled(folders->currentIndex() >= 0); });
    plug->setEnabled(folders->currentIndex() >= 0);
    auto *layout = new QVBoxLayout(this);
    layout->setSpacing(12);
    layout->addWidget(about);
    layout->addLayout(row);
    layout->addWidget(more);
    layout->addWidget(buttons);
    resize(560, sizeHint().height());
}

QString UsbDialog::folder() const { return folders->currentData().toString(); }

void UsbDialog::addFolder(const QString &path)
{
    const QString clean = QDir::cleanPath(path);
    int index = folders->findData(clean);
    if (index < 0)
        folders->insertItem(index = 0, QDir::toNativeSeparators(clean), clean);
    folders->setCurrentIndex(index);
}

void UsbDialog::accept()
{
    QStringList all{folder()};
    for (int i = 0; i < folders->count() && all.size() < Remembered; i++)
        if (i != folders->currentIndex())
            all.append(folders->itemData(i).toString());
    QSettings().setValue("usbFolders", all);
    QDialog::accept();
}
