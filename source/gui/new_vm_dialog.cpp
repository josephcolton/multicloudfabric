/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/new_vm_dialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRadioButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardPaths>
#include <QThread>
#include <QVBoxLayout>

#include "gui/name_field.h"

NewVmDialog::NewVmDialog(const mcf_vm_manager &m, const QStringList &names, const QList<VmPlace> &free,
                         QWidget *parent)
    : QDialog(parent), manager(m), taken(names), places(free)
{
    setWindowTitle(tr("New virtual machine"));
    auto *form = new QFormLayout;
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    name = new NameField(manager, taken, tr("for example: server1"));
    form->addRow(tr("&Name:"), name);

    fromInstaller = new QRadioButton(tr("&Install from an ISO file"));
    fromInstaller->setObjectName("fromInstaller");
    fromInstaller->setChecked(true);
    form->addRow(tr("Start with:"), fromInstaller);
    installer = new QLineEdit;
    installer->setObjectName("installer");
    installer->setPlaceholderText(tr("the file you downloaded, such as ubuntu-desktop.iso"));
    installer->setAccessibleName(tr("Installer ISO file"));
    browseButton = new QPushButton(tr("&Browse..."));
    auto *row = new QHBoxLayout;
    row->addWidget(installer);
    row->addWidget(browseButton);
    form->addRow(QString(), row);

    fromImage = new QRadioButton(tr("&Copy a ready-made image"));
    fromImage->setObjectName("fromImage");
    image = new QComboBox;
    image->setObjectName("image");
    image->setAccessibleName(tr("Image"));
    image->addItems(readImages(manager));
    form->addRow(QString(), fromImage);
    form->addRow(QString(), image);
    passwordEdit = new QLineEdit;
    passwordEdit->setObjectName("password");
    passwordEdit->setEchoMode(QLineEdit::Password);
    passwordEdit->setPlaceholderText(tr("only for cloud images; the user is \"ubuntu\""));
    passwordLabel = new QLabel(tr("&Password:"));
    passwordLabel->setBuddy(passwordEdit);
    form->addRow(passwordLabel, passwordEdit);
    if (!image->count()) { /* nothing to choose, so do not show the choice */
        form->setRowVisible(fromImage, false);
        form->setRowVisible(image, false);
        form->setRowVisible(passwordEdit, false);
    }

    network = new QComboBox;
    network->setObjectName("network");
    network->addItem(tr("Only the internet"));
    for (const VmPlace &place : std::as_const(places))
        network->addItem(place.title);
    network->setToolTip(tr("Where its network cable goes. You can change this later, while it is off."));
    form->addRow(tr("Ne&twork:"), network);
    networkNote = new QLabel;
    networkNote->setObjectName("networkNote");
    networkNote->setWordWrap(true);
    networkNote->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred); /* the whole width */
    networkNote->setMinimumHeight(fontMetrics().lineSpacing() * 2); /* so that nothing moves */
    networkNote->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    form->addRow(QString(), networkNote);

    memory = new QDoubleSpinBox;
    memory->setObjectName("memory");
    memory->setRange(0.5, 256);
    memory->setSingleStep(0.5);
    memory->setDecimals(1);
    memory->setValue(4);
    memory->setSuffix(tr(" GB"));
    form->addRow(tr("&Memory:"), memory);
    cpus = new QSpinBox;
    cpus->setObjectName("cpus");
    cpus->setRange(1, qBound(1, QThread::idealThreadCount(), 64));
    cpus->setValue(2);
    form->addRow(tr("P&rocessors:"), cpus);
    disk = new QSpinBox;
    disk->setObjectName("disk");
    disk->setRange(5, 2000);
    disk->setValue(25);
    disk->setSuffix(tr(" GB"));
    disk->setToolTip(tr("The most it can grow to. An empty disk takes almost no space."));
    form->addRow(tr("&Disk:"), disk);
    folder = new QComboBox;
    folder->setObjectName("folder");
    folder->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    folder->setMinimumContentsLength(20);
    folder->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    folder->setToolTip(tr("Where its disks are stored. They grow as they fill, so a drive with plenty of space is best."));
    folder->addItem(tr("Another folder..."));
    insertFolder(0, QString());
    folder->setCurrentIndex(0);
    for (const QString &f : QSettings().value("diskFolders").toStringList())
        if (mcf_vm_manager m = manager; QFileInfo(f).isDir() && mcf_vm_check_store(&m, f.toUtf8().constData()))
            insertFolder(folder->count() - 1, f);
    form->addRow(tr("St&ore it in:"), folder);
    start = new QCheckBox(tr("&Start it now"));
    start->setObjectName("start");
    start->setChecked(true);
    form->addRow(QString(), start);

    message = new QLabel;
    message->setObjectName("message");
    message->setWordWrap(true);
    message->setMinimumHeight(fontMetrics().lineSpacing() * 3);
    message->setAlignment(Qt::AlignTop | Qt::AlignLeft);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    create = buttons->addButton(tr("Cr&eate"), QDialogButtonBox::AcceptRole);
    create->setObjectName("create");
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(message);
    layout->addWidget(buttons);
    /* Only now, because a button outside a window cannot be its default. */
    buttons->button(QDialogButtonBox::Cancel)->setAutoDefault(false);
    create->setDefault(true);

    connect(browseButton, &QPushButton::clicked, this, &NewVmDialog::browse);
    connect(name, &NameField::changed, this, &NewVmDialog::update);
    connect(installer, &QLineEdit::textChanged, this, &NewVmDialog::update);
    connect(network, &QComboBox::currentIndexChanged, this, &NewVmDialog::update);
    connect(fromInstaller, &QRadioButton::toggled, this, &NewVmDialog::update);
    connect(folder, &QComboBox::activated, this, &NewVmDialog::chooseFolder);
    connect(memory, &QDoubleSpinBox::valueChanged, this, [this] { memoryChosen = true; });
    update();
    resize(560, sizeHint().height());
}

void NewVmDialog::browse()
{
    QSettings saved;
    QString folder = saved.value("installerFolder",
        QStandardPaths::writableLocation(QStandardPaths::DownloadLocation)).toString();
    QString file = QFileDialog::getOpenFileName(this, tr("Choose an installer"), folder,
                                                tr("Installers (*.iso);;All files (*)"));
    if (file.isEmpty())
        return;
    saved.setValue("installerFolder", QFileInfo(file).absolutePath());
    setInstaller(file);
}

/* An empty name is the folder of all virtual machines. */
void NewVmDialog::insertFolder(int index, const QString &path)
{
    const QString shown = QDir::toNativeSeparators(path.isEmpty() ? QString::fromUtf8(manager.home) : path);
    const qint64 free = mcf_free_disk(path.isEmpty() ? manager.home : path.toUtf8().constData());
    folder->insertItem(index, free < 0 ? shown : tr("%1 (%2 GB free)").arg(shown).arg(free / 1024), path);
}

void NewVmDialog::chooseFolder(int index)
{
    if (index != folder->count() - 1) {
        folderBefore = index;
        return;
    }
    folder->setCurrentIndex(folderBefore);
    const QString chosen = QFileDialog::getExistingDirectory(this, tr("Choose a folder for its disks"),
                                                             folder->itemData(folderBefore).toString());
    if (!chosen.isEmpty())
        addFolder(chosen);
}

bool NewVmDialog::addFolder(const QString &chosen)
{
    const QString path = QDir::cleanPath(QDir(chosen).absolutePath());
    int index = path.compare(QDir::cleanPath(QString::fromUtf8(manager.home)), Qt::CaseInsensitive) ? folder->findData(path) : 0;
    if (index < 0) {
        mcf_vm_manager m = manager;
        if (!mcf_vm_check_store(&m, path.toUtf8().constData())) {
            QMessageBox::warning(this, tr("Choose another folder"), QString::fromUtf8(m.message));
            return false;
        }
        index = 1;
        insertFolder(index, path);
        QSettings saved;
        QStringList all = saved.value("diskFolders").toStringList();
        all.removeAll(path);
        all.prepend(path);
        saved.setValue("diskFolders", all.mid(0, 5));
    }
    folder->setCurrentIndex(index);
    folderBefore = index;
    return true;
}

void NewVmDialog::setInstaller(const QString &file)
{
    fromInstaller->setChecked(true);
    installer->setText(QDir::toNativeSeparators(file));
}

void NewVmDialog::setNetwork(const QString &net)
{
    for (int i = 0; i < places.size(); i++)
        if (places[i].net == net)
            network->setCurrentIndex(i + 1);
}

void NewVmDialog::update()
{
    bool iso = fromInstaller->isChecked();
    installer->setEnabled(iso);
    browseButton->setEnabled(iso);
    image->setEnabled(!iso);
    passwordEdit->setEnabled(!iso);
    passwordLabel->setEnabled(!iso);
    if (iso && !memoryChosen) { /* a server needs less than a desktop */
        QSignalBlocker block(memory);
        memory->setValue(QFileInfo(installer->text()).fileName().contains("server", Qt::CaseInsensitive) ? 2 : 4);
    }
    int place = network->currentIndex() - 1;
    networkNote->setText(place < 0 ? places.isEmpty() ? tr("To put it in a network, make the network first.") : QString() :
                         !places[place].internet ? tr("This network has no internet, so nothing can be downloaded during "
                                                      "the installation.") :
                                                   tr("If the network is off, MCFabric offers to turn it on too."));
    QString file = installer->text().trimmed();
    markWrong(installer, iso && !file.isEmpty() && !QFileInfo(file).isFile());
    QString text = problem();
    create->setEnabled(text.isEmpty());
    message->setText(text);
}

QString NewVmDialog::problem() const
{
    QString id = name->text();
    if (id.isEmpty())
        return tr("Give the virtual machine a name. This is only its name in MCFabric; you choose "
                  "the host name when you install it.");
    if (name->isWrong())
        return tr("Change the name shown in red.");
    if (!fromInstaller->isChecked())
        return QString();
    QFileInfo file(installer->text().trimmed());
    if (installer->text().trimmed().isEmpty())
        return tr("Choose the ISO file to install from. You can download one from ubuntu.com.");
    if (!file.isFile())
        return tr("There is no such file: %1").arg(installer->text());
    if (file.absoluteFilePath().toUtf8().size() >= MCF_PATH)
        return tr("The path to that file is too long. Move it to a folder nearer the top.");
    return QString();
}

mcf_vm NewVmDialog::settings() const
{
    mcf_vm vm{};
    qstrncpy(vm.name, name->text().toUtf8().constData(), sizeof vm.name);
    if (fromInstaller->isChecked())
        qstrncpy(vm.iso, QFileInfo(installer->text().trimmed()).absoluteFilePath().toUtf8().constData(),
                 sizeof vm.iso);
    else
        qstrncpy(vm.base, image->currentText().toUtf8().constData(), sizeof vm.base);
    if (int place = network->currentIndex() - 1; place >= 0)
        qstrncpy(vm.net, places[place].net.toUtf8().constData(), sizeof vm.net);
    qstrncpy(vm.store, folder->currentData().toString().toUtf8().constData(), sizeof vm.store);
    vm.memory = unsigned(memory->value() * 1024);
    vm.cpus = unsigned(cpus->value());
    return vm;
}

unsigned NewVmDialog::diskGb() const { return unsigned(disk->value()); }
bool NewVmDialog::startNow() const { return start->isChecked(); }

QByteArray NewVmDialog::password() const
{
    return fromInstaller->isChecked() ? QByteArray() : passwordEdit->text().toUtf8();
}
