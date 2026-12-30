/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/usb_dialog.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>
#include <QtConcurrent>

enum { Remembered = 8, ManyFiles = 3000 };
static const qint64 MB = 1 << 20, GB = 1 << 30; /* and a GB is already much to copy */

QString amountDone(qint64 done, qint64 total)
{
    const bool big = total >= GB;
    const double unit = double(big ? GB : MB);
    return (big ? UsbDialog::tr("%1 of %2 GB") : UsbDialog::tr("%1 of %2 MB")).arg(double(done) / unit, 0, 'f', 1).arg(double(total) / unit, 0, 'f', 1);
}

UsbDialog::UsbDialog(const mcf_vm_manager &manager, const QString &vm, bool running, QWidget *parent) : QDialog(parent), manager(manager)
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
    size = new QLabel;
    size->setObjectName("usbSize");
    size->setWordWrap(true);
    size->setTextFormat(Qt::PlainText);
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
    connect(folders, &QComboBox::currentIndexChanged, this, &UsbDialog::measure);
    auto *layout = new QVBoxLayout(this);
    layout->setSpacing(12);
    layout->addWidget(about);
    layout->addLayout(row);
    layout->addWidget(size);
    layout->addWidget(more);
    layout->addWidget(buttons);
    measure();
    resize(560, sizeHint().height());
}

UsbDialog::~UsbDialog()
{
    if (stop)
        *stop = true;
}

void UsbDialog::say(const QString &about)
{
    size->setText(about);
    layout()->activate();
    resize(width(), qMax(height(), layout()->totalHeightForWidth(width())));
}

void UsbDialog::measure()
{
    if (stop)
        *stop = true;
    stop = std::make_shared<std::atomic<bool>>(false);
    plug->setEnabled(folders->currentIndex() >= 0);
    size->setText(plug->isEnabled() ? tr("Counting its files...") : QString());
    if (!plug->isEnabled())
        return;
    struct Result { bool ok; QString problem; mcf_usb_size size; };
    auto *watcher = new QFutureWatcher<Result>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, mine = stop] {
        watcher->deleteLater();
        if (*mine) /* another folder was chosen meanwhile */
            return;
        const Result r = watcher->result();
        plug->setEnabled(r.ok);
        if (!r.ok) {
            say(r.problem + ".");
            return;
        }
        const QString amount = r.size.bytes >= GB ? tr("%1 GB").arg(double(r.size.bytes) / double(GB), 0, 'f', 1) :
                               r.size.bytes >= MB ? tr("%1 MB").arg(r.size.bytes / MB) : tr("less than 1 MB");
        QString text = r.size.files == 0 ? tr("It has no files.") : r.size.files == 1 ? tr("It has 1 file: %1.").arg(amount) :
                                           tr("It has %L1 files: %2.").arg(r.size.files).arg(amount);
        if (r.size.bytes >= GB || r.size.files >= ManyFiles)
            text += " " + tr("This is a lot, so plugging in and unplugging can take several minutes each. If you do not need everything, "
                             "choose a smaller folder inside it.");
        say(text);
    });
    watcher->setFuture(QtConcurrent::run([m = manager, path = folder().toUtf8(), mine = stop]() mutable {
        mcf_progress progress{};
        progress.context = mine.get();
        progress.step = [](void *stop, int64_t, int64_t) { return int(!*static_cast<std::atomic<bool> *>(stop)); };
        mcf_usb_size size{};
        const bool ok = mcf_usb_measure(&m, path.constData(), &progress, &size) != 0;
        return Result{ok, QString::fromUtf8(m.message), size};
    }));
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
