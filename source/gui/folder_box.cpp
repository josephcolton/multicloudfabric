/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/folder_box.h"

#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QSettings>

FolderBox::FolderBox(const mcf_vm_manager &m, QWidget *parent) : QComboBox(parent), manager(m)
{
    setObjectName("folder");
    setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    setMinimumContentsLength(20);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setToolTip(tr("Where its disks are stored. They grow as they fill, so a drive with plenty of space is best."));
    addItem(tr("Another folder..."));
    insert(0, QString());
    setCurrentIndex(0);
    for (const QString &f : QSettings().value("diskFolders").toStringList())
        if (mcf_vm_manager copy = manager; QFileInfo(f).isDir() && mcf_vm_check_store(&copy, f.toUtf8().constData()))
            insert(count() - 1, f);
    connect(this, &QComboBox::activated, this, &FolderBox::choose);
}

/* An empty name is the folder of all virtual machines. */
void FolderBox::insert(int index, const QString &path)
{
    const QString shown = QDir::toNativeSeparators(path.isEmpty() ? QString::fromUtf8(manager.home) : path);
    const qint64 free = mcf_free_disk(path.isEmpty() ? manager.home : path.toUtf8().constData());
    insertItem(index, free < 0 ? shown : tr("%1 (%2 GB free)").arg(shown).arg(free / 1024), path);
}

void FolderBox::choose(int index)
{
    if (index != count() - 1) {
        before = index;
        return;
    }
    setCurrentIndex(before);
    const QString chosen = QFileDialog::getExistingDirectory(this, tr("Choose a folder for its disks"), itemData(before).toString());
    if (!chosen.isEmpty())
        addFolder(chosen);
}

bool FolderBox::addFolder(const QString &chosen)
{
    const QString path = QDir::cleanPath(QDir(chosen).absolutePath());
    int index = path.compare(QDir::cleanPath(QString::fromUtf8(manager.home)), Qt::CaseInsensitive) ? findData(path) : 0;
    if (index < 0) {
        mcf_vm_manager copy = manager;
        if (!mcf_vm_check_store(&copy, path.toUtf8().constData())) {
            QMessageBox::warning(this, tr("Choose another folder"), QString::fromUtf8(copy.message));
            return false;
        }
        index = 1;
        insert(index, path);
        QSettings saved;
        QStringList all = saved.value("diskFolders").toStringList();
        all.removeAll(path);
        all.prepend(path);
        saved.setValue("diskFolders", all.mid(0, 5));
    }
    setCurrentIndex(index);
    before = index;
    return true;
}
