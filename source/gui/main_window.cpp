/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/main_window.h"

#include <algorithm>
#include <atomic>

#include <QAction>
#include <QCloseEvent>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QProgressDialog>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStatusBar>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QTableWidget>
#include <QThread>
#include <QThreadPool>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtConcurrent>

#include "gui/cd_dialog.h"
#include "gui/device_dialog.h"
#include "gui/drawing.h"
#include "gui/egress_live.h"
#include "gui/events_panel.h"
#include "gui/network_editor.h"
#include "gui/link_dialog.h"
#include "gui/link_stats.h"
#include "gui/folder_box.h"
#include "gui/move_dialog.h"
#include "gui/network_page.h"
#include "gui/settings_dialog.h"
#include "gui/snapshot_dialog.h"
#include "gui/usb_dialog.h"
#include "gui/stats_page.h"
#include "gui/new_network_dialog.h"
#include "gui/new_vm_dialog.h"

enum Column { NameColumn, StateColumn, MemoryColumn, CpuColumn, NetworkColumn, ColumnCount };
enum { REFRESH_MS = 1500, ASK_AGAIN_MS = 10000, KEEP_ASKING_MS = 90000, SLOW_SHUTDOWN_MS = 60000, FORGET_SHUTDOWN_MS = 240000 };
enum { RECENT = 8, LOW_SPACE_GB = 10 };
static const char recentFiles[] = "recentFiles", recentNetworks[] = "recentNetworks";

/* Puts a file or network first in a list of recent ones, or takes it out. */
static void remember(const char *list, const QString &item, bool keep = true)
{
    QSettings settings;
    QStringList items = settings.value(list).toStringList();
    items.removeAll(item);
    if (keep)
        items.prepend(item);
    settings.setValue(list, QStringList(items.mid(0, RECENT)));
}

/* A round light whose shape also differs, for people who cannot see the color. */
static QIcon light(const QColor &color, bool filled)
{
    QPixmap picture(32, 32);
    picture.fill(Qt::transparent);
    QPainter p(&picture);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen); /* the white edge keeps it visible on a selected row */
    p.setBrush(Qt::white);
    p.drawEllipse(2, 2, 28, 28);
    p.setPen(QPen(color, 4));
    p.setBrush(filled ? QBrush(color) : Qt::NoBrush);
    p.drawEllipse(6, 6, 20, 20);
    return QIcon(picture);
}

/* Highlights the whole selected row. Windows 11's own style marks every cell
 * separately, on top of the text. */
class RowDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QStyleOptionViewItem cell = option;
        if (cell.state & QStyle::State_Selected) {
            painter->fillRect(cell.rect, cell.palette.highlight());
            cell.palette.setColor(QPalette::Text, cell.palette.highlightedText().color());
        }
        cell.state &= ~(QStyle::State_Selected | QStyle::State_HasFocus | QStyle::State_MouseOver);
        QStyledItemDelegate::paint(painter, cell, index);
    }
};

MainWindow::MainWindow(const mcf_vm_manager &m, bool folderFixed, QWidget *parent) : QMainWindow(parent), manager(m)
{
    setWindowTitle(tr("MCFabric"));
    /* The installer puts example networks here. */
    networkFolder = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + "/MCFabric";
    makeActions();
    folderAction->setVisible(!folderFixed);

    auto *welcome = new QWidget;
    auto *middle = new QVBoxLayout(welcome);
    auto *hello = new QLabel(tr("<h2>No virtual machines yet</h2><p>A virtual machine is a computer "
                                "inside your computer.<br>To make one, you need an installer, such "
                                "as the Ubuntu ISO file.</p>"));
    hello->setAlignment(Qt::AlignCenter);
    auto *first = new QPushButton(tr("Create a virtual machine..."));
    first->setObjectName("first");
    connect(first, &QPushButton::clicked, newAction, &QAction::trigger);
    middle->addStretch();
    middle->addWidget(hello);
    middle->addWidget(first, 0, Qt::AlignCenter);
    middle->addStretch();

    table = new QTableWidget(0, ColumnCount);
    table->setObjectName("table");
    table->setAccessibleName(tr("Virtual machines"));
    table->setHorizontalHeaderLabels({tr("Name"), tr("State"), tr("Memory"), tr("Processors"), tr("Network")});
    table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(NetworkColumn, QHeaderView::Stretch);
    table->horizontalHeader()->setMinimumSectionSize(100);
    table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    table->horizontalHeader()->setHighlightSections(false);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setShowGrid(false);
    table->setItemDelegate(new RowDelegate(table));
    table->setTabKeyNavigation(false);
    table->setContextMenuPolicy(Qt::ActionsContextMenu);
    table->addActions({startAction, shutDownAction, powerOffAction, settingsAction, ejectAction,
                       imageAction, moveAction, resetAction, deleteAction});
    connect(table, &QTableWidget::itemSelectionChanged, this, &MainWindow::updateActions);
    connect(table, &QTableWidget::cellDoubleClicked, startAction, &QAction::trigger);

    auto *panel = new QWidget;
    auto *details = new QVBoxLayout(panel);
    title = new QLabel;
    QFont big = title->font();
    big.setPointSizeF(big.pointSizeF() * 1.4);
    big.setBold(true);
    title->setFont(big);
    facts = new QLabel;
    facts->setObjectName("facts");
    facts->setWordWrap(true);
    advice = new QLabel;
    advice->setObjectName("advice");
    advice->setWordWrap(true);
    installed = new QPushButton(tr("The installation is finished"));
    installed->setObjectName("installed");
    connect(installed, &QPushButton::clicked, ejectAction, &QAction::trigger);
    details->addWidget(title);
    details->addWidget(facts);
    details->addWidget(advice);
    details->addWidget(installed, 0, Qt::AlignLeft);
    details->addStretch();
    panel->setMinimumHeight(210);

    auto *library = new QWidget;
    auto *both = new QVBoxLayout(library);
    both->setContentsMargins(0, 0, 0, 0);
    both->addWidget(table, 1);
    both->addWidget(panel);

    pages = new QStackedWidget;
    pages->addWidget(new QWidget); /* until the first reading is done */
    pages->addWidget(welcome);
    pages->addWidget(library);

    problems = new QLabel;
    problems->setObjectName("problems");
    problems->setWordWrap(true);
    problems->setTextInteractionFlags(Qt::TextBrowserInteraction);
    problems->setOpenExternalLinks(true);
    problems->setMargin(12);
    lowSpace = new QLabel;
    lowSpace->setObjectName("lowSpace");
    lowSpace->setWordWrap(true);
    lowSpace->setTextInteractionFlags(Qt::LinksAccessibleByMouse | Qt::LinksAccessibleByKeyboard);
    lowSpace->setMargin(12);
    connect(lowSpace, &QLabel::linkActivated, folderAction, &QAction::trigger);
    for (QLabel *warning : {problems, lowSpace}) {
        warning->setStyleSheet("background: #fff3cd; color: #4d3800; border: 1px solid #d9b84a;");
        warning->hide();
    }

    auto *all = new QWidget;
    auto *layout = new QVBoxLayout(all);
    layout->addWidget(problems);
    layout->addWidget(lowSpace);
    networkPage = new NetworkPage;
    connect(networkPage, &NetworkPage::openWanted, openAction, &QAction::trigger);
    connect(networkPage, &NetworkPage::deviceClicked, this, [this](const QString &name) { testNetwork(name); });
    connect(networkPage, &NetworkPage::linkClicked, this, &MainWindow::changeLink);
    connect(networkPage, &NetworkPage::menuWanted, this, &MainWindow::showMapMenu);
    connect(networkPage, &NetworkPage::linkMenuWanted, this, &MainWindow::showLinkMenu);
    connect(networkPage, &NetworkPage::newWanted, newNetAction, &QAction::trigger);
    connect(networkPage, &NetworkPage::selectionChanged, this, &MainWindow::updateActions);
    connect(networkPage, &NetworkPage::vmChosen, this, &MainWindow::plugIn);
    connect(networkPage, &NetworkPage::vmWanted, this, [this](const QString &id, const QString &iface) { newVm(id + "/" + iface); });
    tabs = new QTabWidget;
    tabs->setObjectName("tabs");
    tabs->setDocumentMode(true);
    tabs->addTab(pages, tr("Virtual machines"));
    tabs->addTab(networkPage, tr("Networks"));
    linkStats = new LinkStats(manager, this);
    statsPage = new StatsPage(linkStats);
    tabs->addTab(statsPage, tr("Statistics"));
    connect(statsPage, &StatsPage::networkChosen, networkPage, &NetworkPage::select);
    connect(statsPage, &StatsPage::linkWanted, this, &MainWindow::changeLink);
    connect(statsPage, &StatsPage::costsWanted, this, &MainWindow::showCosts);
    connect(networkPage, &NetworkPage::selectionChanged, this, [this] {
        if (const NetInfo *net = networkPage->selected())
            statsPage->choose(net->id);
    });
    connect(tabs, &QTabWidget::currentChanged, this, &MainWindow::fillToolbar);
    layout->addWidget(tabs, 1);
    setCentralWidget(all);
    where = new QLabel;
    statusBar()->addPermanentWidget(where);
    showSpace(mcf_free_disk(manager.home));
    resize(960, 680);

    connect(&timer, &QTimer::timeout, this, &MainWindow::refresh);
    timer.start(REFRESH_MS);
    connect(&repeat, &QTimer::timeout, this, [this] { askAgain(); });
    repeat.start(ASK_AGAIN_MS);
    tabs->setCurrentIndex(QSettings().value("page").toInt());
    fillToolbar();
    refresh();
    checkComputer(true);
}

MainWindow::~MainWindow()
{
    QThreadPool::globalInstance()->waitForDone();
}

void MainWindow::makeActions()
{
    auto add = [this](const QString &text, const char *id, const QString &tip, auto method) {
        auto *action = new QAction(text, this);
        action->setObjectName(id);
        action->setToolTip(tip);
        action->setStatusTip(tip);
        connect(action, &QAction::triggered, this, method);
        return action;
    };
    newAction = add(tr("&New..."), "new", tr("Create a virtual machine"), [this] { newVm(); });
    newAction->setShortcut(QKeySequence::New);
    auto addVm = [this, add](const QString &text, const char *id, const QString &tip, VmAction action) {
        return add(text, id, tip, [this, action] {
            if (const VmInfo *vm = selected())
                doVm(action, vm->name);
        });
    };
    startAction = addVm(tr("&Start"), "start", tr("Turn it on"), VmAction::Start);
    shutDownAction = addVm(tr("S&hut down"), "shutDown", tr("Ask it to shut down normally"), VmAction::ShutDown);
    powerOffAction = addVm(tr("&Power off"), "powerOff", tr("Cut its power, for when it does not respond"),
                           VmAction::PowerOff);
    settingsAction = addVm(tr("S&ettings..."), "settings", tr("Change its memory, processors and disks"), VmAction::Settings);
    ejectAction = addVm(tr("&Remove the installer"), "eject", tr("Take out the ISO file it was installed from"),
                        VmAction::Eject);
    usbAction = addVm(usbText(nullptr), "usb", tr("Give it a folder of this computer as a USB drive"), VmAction::Usb);
    cdAction = addVm(tr("&CD or DVD..."), "cd", tr("Put an ISO file in its CD and DVD drive, or take it out"), VmAction::Cd);
    snapshotsAction = addVm(tr("S&napshots..."), "snapshots", tr("Remember what is on its disks, and go back to it later"), VmAction::Snapshots);
    imageAction = addVm(tr("Save as an &image..."), "image",
                        tr("Make an image, from which new virtual machines can be made quickly"), VmAction::Image);
    moveAction = addVm(tr("&Move to another folder..."), "moveVm", tr("Keep its disks somewhere else, such as on another drive"), VmAction::Move);
    resetAction = addVm(tr("Go &back to the image..."), "reset", tr("Undo everything done in it"), VmAction::Reset);
    deleteAction = addVm(tr("&Delete..."), "delete", tr("Delete it and its disks"), VmAction::Delete);
    newNetAction = add(tr("New net&work..."), "newNet", tr("Create a network"), [this] { newNetwork(); });
    openAction = add(tr("&Open topology..."), "open", tr("Add a network described by a topology file"),
                     [this] { chooseTopology(); });
    openAction->setShortcut(QKeySequence::Open);
    startNetAction = add(tr("&Start"), "startNet", tr("Turn the network on"), [this] {
        if (const NetInfo *net = networkPage->selected())
            startNetwork(net->id);
    });
    startVmsAction = add(tr("Start &VMs"), "startVms", tr("Turn on all virtual machines of this network that are off"), [this] {
        if (const NetInfo *net = networkPage->selected())
            startVms(vmsFor(*net, VmAction::Start));
    });
    shutDownVmsAction = add(tr("Shut &down VMs"), "shutDownVms", tr("Ask all virtual machines of this network to shut down normally"),
                            [this] { shutDownAll(); });
    stopNetAction = add(tr("S&top"), "stopNet", tr("Turn the network off; its virtual machines keep running"),
                        [this] { stopNetwork(); });
    eventsAction = add(tr("&Timed events..."), "timedEvents", tr("Let links and devices fail, links change, or traffic start at set times"),
                       [this] { showEvents(); });
    editNetAction = add(tr("&Edit..."), "editNet", tr("Change the network by drawing it"),
                        [this] { editNetwork(); });
    exportNetAction = add(tr("Ex&port topology..."), "exportNet", tr("Save the network as a topology file, to share it or keep it"),
                        [this] { exportTopology(); });
    deleteNetAction = add(tr("&Delete..."), "deleteNet", tr("Delete the network"),
                          [this] { deleteNetwork(); });
    bar = addToolBar(tr("Actions"));
    bar->setMovable(false);
    setContextMenuPolicy(Qt::NoContextMenu); /* or the toolbar could be hidden by accident */

    recentMenu = new QMenu(tr("Open &recent"), this);
    recentMenu->setObjectName("recent");
    connect(recentMenu, &QMenu::aboutToShow, this, &MainWindow::fillRecent);
    fillRecent(); /* some systems do not open an empty menu */

    auto *file = menuBar()->addMenu(tr("&File"));
    file->addActions({newAction, newNetAction, openAction});
    file->addMenu(recentMenu);
    file->addAction(exportNetAction);
    file->addSeparator();
    folderAction = file->addAction(tr("&Keep virtual machines in another folder..."), this, [this] { chooseFolder(); });
    file->addSeparator();
    file->addAction(tr("E&xit"), this, &QWidget::close);
    auto *machine = menuBar()->addMenu(tr("&Machine"));
    machine->addActions({startAction, shutDownAction, powerOffAction});
    machine->addSeparator();
    machine->addActions({settingsAction, usbAction, cdAction, snapshotsAction, ejectAction, imageAction, moveAction, resetAction});
    machine->addSeparator();
    machine->addAction(deleteAction);
    auto *network = menuBar()->addMenu(tr("&Network"));
    network->addActions({newNetAction, openAction});
    network->addMenu(recentMenu);
    network->addSeparator();
    network->addActions({startNetAction, startVmsAction, shutDownVmsAction, stopNetAction});
    network->addSeparator();
    network->addAction(eventsAction);
    network->addSeparator();
    network->addActions({editNetAction, deleteNetAction});
    auto *help = menuBar()->addMenu(tr("&Help"));
    help->addAction(tr("&Check this computer"), this, [this] { checkComputer(false); });
    help->addAction(tr("&About MCFabric"), this, [this] {
        QMessageBox::about(this, tr("About MCFabric"),
            tr("<h3>MCFabric %1</h3><p>Virtual machines and networks for learning and research.</p>"
               "<p>Free software under the GNU General Public License, version 3 or later. "
               "It comes with no warranty.</p><p>It uses Qt, under the GNU LGPL, version 3, and other "
               "free libraries.</p>").arg(MCF_VERSION));
    });
}

/* Shows the actions of the visible page, and allows only those. */
void MainWindow::fillToolbar()
{
    bool vmPage = tabs->currentIndex() == 0;
    bar->clear();
    bar->addActions(vmPage ? QList<QAction *>{newAction} : QList<QAction *>{newNetAction, openAction});
    if (auto *button = qobject_cast<QToolButton *>(bar->widgetForAction(openAction))) {
        button->setMenu(recentMenu);
        button->setPopupMode(QToolButton::MenuButtonPopup);
    }
    bar->addSeparator();
    bar->addActions(vmPage ? QList<QAction *>{startAction, shutDownAction, powerOffAction}
                           : QList<QAction *>{startNetAction, startVmsAction, shutDownVmsAction, stopNetAction});
    bar->addSeparator();
    bar->addActions(vmPage ? QList<QAction *>{settingsAction, usbAction, snapshotsAction, deleteAction} : QList<QAction *>{eventsAction, editNetAction, deleteNetAction});
    updateActions();
}

/* --- Showing the VMs ------------------------------------------------------- */

void MainWindow::refresh()
{
    if (reading)
        return;
    reading = true;
    int asOf = changes;
    struct Reading { QList<VmInfo> vms; QList<NetInfo> networks; qint64 space; };
    auto *watcher = new QFutureWatcher<Reading>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, asOf] {
        reading = false;
        watcher->deleteLater();
        if (asOf != changes) { /* something began or ended meanwhile, so this is out of date */
            refresh();
            return;
        }
        QList<VmInfo> now = watcher->result().vms;
        networks = watcher->result().networks;
        showSpace(watcher->result().space);
        for (const VmInfo &vm : std::as_const(vms)) /* one being created has no files yet */
            if (busy.contains(vm.name) &&
                std::none_of(now.cbegin(), now.cend(), [&vm](const VmInfo &x) { return x.name == vm.name; }))
                now.append(vm);
        std::sort(now.begin(), now.end(), [](const VmInfo &a, const VmInfo &b) { return a.name < b.name; });
        display(now);
    });
    const QStringList names = busy.keys();
    QStringList busyNetworks;
    for (const NetInfo &net : std::as_const(networks))
        if (busy.contains(networkKey(net.id)))
            busyNetworks.append(net.id);
    watcher->setFuture(QtConcurrent::run([m = manager, names, before = networks, busyNetworks] {
        return Reading{readVms(m, QSet<QString>(names.begin(), names.end())),
                       readNetworks(m, before, busyNetworks), mcf_free_disk(m.home)};
    }));
}

QString MainWindow::stateText(const VmInfo &vm) const
{
    if (busy.contains(vm.name))
        return busy[vm.name];
    if (!vm.error.isEmpty())
        return tr("Damaged");
    if (vm.state == MCF_VM_STOPPED)
        return vm.away ? tr("Off, disks missing") : tr("Off");
    if (lostDisks.contains(vm.name))
        return vm.away ? tr("Disks missing") : tr("Needs a restart");
    if (shuttingDown.contains(vm.name))
        return tr("Shutting down...");
    return vm.state == MCF_VM_RUNNING ? tr("Running") : vm.state == MCF_VM_PAUSED ? tr("Paused")
                                                                                 : tr("Not responding");
}

void MainWindow::display(const QList<VmInfo> &now)
{
    const VmInfo *was = selected();
    QString chosen = was ? was->name : QString();
    vms = now;
    for (const VmInfo &vm : std::as_const(vms))
        if (!busy.contains(vm.name)) {
            if (vm.state == MCF_VM_STOPPED)
                lostDisks.remove(vm.name);
            else if (vm.away)
                lostDisks.insert(vm.name);
        }
    {
        QSignalBlocker block(table);
        table->setRowCount(int(vms.size()));
        for (int i = 0; i < vms.size(); i++) {
            const VmInfo &vm = vms[i];
            /* It has shut down, or refused to, as an installer does. */
            if (!busy.contains(vm.name) && shuttingDown.contains(vm.name) &&
                (vm.state == MCF_VM_STOPPED ||
                 QDateTime::currentMSecsSinceEpoch() - shuttingDown[vm.name] > FORGET_SHUTDOWN_MS))
                shuttingDown.remove(vm.name);
            const QString cells[ColumnCount] = {
                vm.name, stateText(vm), vm.error.isEmpty() ? gigabytes(vm.settings.memory) : QString(),
                vm.error.isEmpty() ? QString::number(vm.settings.cpus) : QString(),
                vm.error.isEmpty() ? placeText(vm.settings) : QString()};
            for (int c = 0; c < ColumnCount; c++) {
                if (!table->item(i, c))
                    table->setItem(i, c, new QTableWidgetItem);
                if (table->item(i, c)->text() != cells[c])
                    table->item(i, c)->setText(cells[c]);
            }
            table->item(i, StateColumn)->setIcon(describe(vm).lamp);
            if (vm.name == chosen && table->currentRow() != i)
                table->selectRow(i);
        }
        if (!vms.isEmpty() && !selected())
            table->selectRow(0);
    }
    pages->setCurrentIndex(vms.isEmpty() ? 1 : 2);
    networkPage->display(networks, vms, busy);
    linkStats->display(networks);
    statsPage->display(networks);
    if (const NetInfo *net = networkPage->selected())
        statsPage->choose(net->id);
    showInTester();
    if (snapshots) {
        const VmInfo *vm = findVm(snapshots->property("vm").toString());
        if (vm)
            snapshots->update(*vm, busy.value(vm->name));
        else
            snapshots->close();
    }
    if (!chooseNext.isEmpty()) {
        networkPage->select(chooseNext);
        if (networkPage->selected() && networkPage->selected()->id == chooseNext) {
            chooseNext.clear();
            if (editNext) /* later, because this waits until the editor is closed */
                QTimer::singleShot(0, this, [this] { editNetwork(); });
            editNext = false;
        }
    }
    if (const NetInfo *net = networkPage->selected(); net && net->id == testNext && net->running) {
        testNext.clear();
        QTimer::singleShot(0, this, [this] { testNetwork(testDevice); });
    }
    updateActions();
}

/* Brings the windows of a device and a link up to date, or closes them if their network was changed or removed. */
void MainWindow::showInTester()
{
    if (costs) {
        bool shown = false;
        for (const NetInfo &net : std::as_const(networks))
            if (net.id == costs->property("network").toString() && net.topology) {
                costList->display(net);
                shown = true;
            }
        if (!shown)
            costs->close();
    }
    if (timed) {
        bool shown = false;
        for (const NetInfo &net : std::as_const(networks))
            shown = shown || (net.id == timed->networkId() && timed->display(net));
        if (!shown) {
            timed->close();
            timed = nullptr;
        }
    }
    if (linker) {
        bool shown = false;
        for (const NetInfo &net : std::as_const(networks))
            shown = shown || (net.id == linker->networkId() && linker->display(net));
        if (!shown) {
            linker->close();
            linker = nullptr;
        }
    }
    if (!tester)
        return;
    for (const NetInfo &net : std::as_const(networks))
        if (net.id == tester->networkId() &&
            tester->display(net, vms, busy, [this](const VmInfo &vm) { return describe(vm); }))
            return;
    tester->close(); /* which deletes it a little later, since one of its buttons may have led here */
    tester = nullptr;
}

/* Where a VM's network cable goes, such as "Server Machine in small-lan". */
QString MainWindow::placeText(const mcf_vm &vm) const
{
    QString place = QString::fromUtf8(vm.net), id = place.section('/', 0, 0), iface = place.section('/', 1);
    if (place == "nat")
        return tr("Internet only");
    if (place == "none")
        return tr("Not connected");
    for (const NetInfo &net : networks)
        if (net.id == id && net.topology)
            for (int i : hostIfaces(*net.topology))
                if (ifaceName(*net.topology, i) == iface)
                    return tr("%1 in %2").arg(hostTitle(*net.topology, i), id);
    return tr("%1 (missing)").arg(place);
}

const VmInfo *MainWindow::findVm(const QString &name) const
{
    for (const VmInfo &vm : vms)
        if (vm.name == name)
            return &vm;
    return nullptr;
}

const VmInfo *MainWindow::selected() const
{
    int row = table ? table->currentRow() : -1;
    return row >= 0 && row < vms.size() ? &vms[row] : nullptr;
}

void MainWindow::selectVm(const QString &name)
{
    for (int i = 0; i < vms.size(); i++)
        if (vms[i].name == name)
            table->selectRow(i);
}

void MainWindow::updateActions()
{
    const NetInfo *net = networkPage->selected();
    bool netIdle = net && tabs->currentIndex() != 0 && !busy.contains(networkKey(net->id));
    startNetAction->setEnabled(netIdle && !net->running && net->topology);
    startVmsAction->setEnabled(netIdle && !vmsFor(*net, VmAction::Start).isEmpty());
    shutDownVmsAction->setEnabled(netIdle && !vmsFor(*net, VmAction::ShutDown).isEmpty());
    stopNetAction->setEnabled(netIdle && net->running);
    eventsAction->setEnabled(netIdle && net->running && net->topology);
    eventsAction->setToolTip(net && !net->running ? tr("Start the network first. To save timed events in it, press Edit.") :
                                                    tr("Let links and devices fail, links change, or traffic start at set times"));
    editNetAction->setEnabled(netIdle && net->topology);
    exportNetAction->setEnabled(netIdle && net->topology);
    deleteNetAction->setEnabled(netIdle && !net->running);
    deleteNetAction->setToolTip(net && net->running ? tr("Stop the network first. Then it can be deleted.") : tr("Delete the network"));
    const VmInfo *vm = tabs->currentIndex() == 0 ? selected() : nullptr;
    const QPair<QAction *, VmAction> actions[] = {
        {startAction, VmAction::Start}, {shutDownAction, VmAction::ShutDown}, {powerOffAction, VmAction::PowerOff},
        {settingsAction, VmAction::Settings}, {ejectAction, VmAction::Eject}, {usbAction, VmAction::Usb}, {cdAction, VmAction::Cd}, {snapshotsAction, VmAction::Snapshots},
        {imageAction, VmAction::Image}, {moveAction, VmAction::Move},
        {resetAction, VmAction::Reset}, {deleteAction, VmAction::Delete}};
    for (const auto &[action, what] : actions)
        action->setEnabled(vm && vmAllows(*vm, busy.contains(vm->name), what));
    usbAction->setText(usbText(vm));
    usbAction->setToolTip(vm && !vm->usb.isEmpty() ? tr("Copy what was changed on it back to %1").arg(QDir::toNativeSeparators(vm->usb)) :
                                                     tr("Give it a folder of this computer as a USB drive"));
    updateAdvice(selected());
}

/* Tells the user what this VM is and what to do next. */
void MainWindow::updateAdvice(const VmInfo *vm)
{
    VmView view = vm ? describe(*vm) : VmView();
    title->setText(vm ? vm->name : QString());
    facts->setText(view.facts);
    advice->setText(view.advice);
    installed->setVisible(view.installing);
}

VmView MainWindow::describe(const VmInfo &vm) const
{
    static const QIcon on = light(QColor("#2e9e4f"), true), off = light(QColor("#8a8a8a"), false),
                       odd = light(QColor("#d98b00"), true);
    VmView v;
    v.state = stateText(vm);
    v.lamp = !vm.error.isEmpty() || busy.contains(vm.name) || shuttingDown.contains(vm.name) || vm.away || lostDisks.contains(vm.name) ? odd :
             vm.state == MCF_VM_STOPPED ? off : vm.state == MCF_VM_RUNNING ? on : odd;
    if (!vm.error.isEmpty()) {
        v.advice = vm.error;
        return v;
    }
    const mcf_vm &s = vm.settings;
    QString iso = QFileInfo(QString::fromUtf8(s.iso)).fileName();
    v.facts = !iso.isEmpty() ? tr("Installer: %1").arg(iso) :
              s.base[0] ? tr("Made from the image %1").arg(QString::fromUtf8(s.base)) : QString();
    if (busy.contains(vm.name))
        return v;
    if (s.store[0])
        v.facts += (v.facts.isEmpty() ? "" : "\n") + tr("Its disks are in %1").arg(QDir::toNativeSeparators(QString::fromUtf8(s.store)));
    if (!vm.usb.isEmpty())
        v.facts += (v.facts.isEmpty() ? "" : "\n") + tr("USB drive: %1").arg(QDir::toNativeSeparators(vm.usb));
    if (!vm.disc.isEmpty())
        v.facts += (v.facts.isEmpty() ? "" : "\n") + tr("CD or DVD: %1").arg(QFileInfo(vm.disc).fileName());
    if (lostDisks.contains(vm.name)) {
        v.advice = vm.away ? tr("The drive with its disks is missing, so nothing is being saved. Plug it back in, then use Power off and Start.")
                           : tr("The drive with its disks was unplugged. It is back, but %1 cannot use it again until you restart it, and nothing "
                                "is being saved. Use Power off, then Start.").arg(vm.name);
        return v;
    }
    if (vm.away) {
        v.advice = tr("The folder with its disks was not found. If it is on another drive, connect that drive before you press Start.");
        return v;
    }
    if (shuttingDown.contains(vm.name)) {
        bool slow = QDateTime::currentMSecsSinceEpoch() - shuttingDown[vm.name] > SLOW_SHUTDOWN_MS;
        v.advice = slow ? tr("It is taking a long time to shut down. It may be waiting for an answer "
                             "in its window. If it is stuck, use Power off.")
                        : tr("It was asked to shut down.");
    } else if (vm.state == MCF_VM_STOPPED && s.iso[0]) {
        v.advice = tr("If you have not installed it yet, press Start and follow the installer in "
                      "the window that opens.\n\nOnce you have installed it, press the button "
                      "below. It then no longer needs the ISO file.");
        v.installing = true;
    } else if (vm.state == MCF_VM_STOPPED) {
        v.advice = tr("Press Start to turn it on.");
    } else if (vm.state == MCF_VM_RUNNING && s.iso[0]) {
        v.advice = tr("Follow the installer in the virtual machine's own window. You choose its host "
                      "name, user name and password there.\n\nAt the end, let it restart. If it asks "
                      "you to remove the installation medium, just press Enter.\n\nPress Ctrl+Alt+G to "
                      "free your mouse and keyboard if they are caught in that window.");
    } else if (vm.state == MCF_VM_RUNNING) {
        v.advice = tr("It is running in its own window. To turn it off, shut it down from inside, or "
                      "press Shut down here.");
    } else if (vm.state == MCF_VM_NOT_RESPONDING) {
        v.advice = tr("It does not answer. If this does not change in a minute, use Power off.");
    }
    if (!vm.usb.isEmpty() && vm.state == MCF_VM_STOPPED)
        v.advice += "\n\n" + tr("Its USB drive is still plugged in. Unplug it to copy what was changed on it back to the folder.");
    else if (!vm.usb.isEmpty() && vm.state == MCF_VM_RUNNING)
        v.advice += "\n\n" + tr("What is changed on the USB drive is copied to the folder when you unplug it. Eject or unmount it inside first.");
    return v;
}

/* --- Doing things ---------------------------------------------------------- */

void MainWindow::run(QString name, const QString &doing, Work work, std::function<void()> then)
{
    if (busy.contains(name))
        return;
    busy[name] = doing;
    changes++;
    display(QList<VmInfo>(vms));
    using Result = QPair<bool, QString>;
    auto *watcher = new QFutureWatcher<Result>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, name, then] {
        Result result = watcher->result();
        watcher->deleteLater();
        busy.remove(name);
        changes++;
        refresh(); /* shows the result */
        if (!result.first) {
            auto *box = new QMessageBox(QMessageBox::Warning, tr("MCFabric"), result.second,
                                        QMessageBox::Ok, this);
            box->setAttribute(Qt::WA_DeleteOnClose);
            box->open();
        } else if (then) {
            then();
        }
    });
    watcher->setFuture(QtConcurrent::run([m = manager, work]() mutable {
        bool ok = work(m);
        return Result(ok, ok ? QString() : QString::fromUtf8(m.message));
    }));
}

void MainWindow::newVm(const QString &wanted)
{
    QStringList names = busy.keys();
    for (const VmInfo &vm : std::as_const(vms))
        names.append(vm.name);
    QList<VmPlace> places;
    for (const NetInfo &net : std::as_const(networks)) {
        if (!net.topology)
            continue;
        const mcf_topology &t = *net.topology;
        bool internet = std::any_of(t.ifaces, t.ifaces + t.iface_count, [](const mcf_iface &x) { return x.nat; });
        for (int iface : hostIfaces(t)) {
            QString place = net.id + "/" + ifaceName(t, iface);
            if (place == wanted || std::none_of(vms.cbegin(), vms.cend(), [&](const VmInfo &vm) {
                    return vm.error.isEmpty() && place == QString::fromUtf8(vm.settings.net); }))
                places.append({tr("%1, as %2").arg(net.id, hostTitle(t, iface)), place, internet});
        }
    }
    NewVmDialog dialog(manager, names, places, this);
    dialog.setNetwork(wanted);
    if (dialog.exec() == QDialog::Accepted)
        createVm(dialog.settings(), dialog.diskGb(), dialog.password(), dialog.startNow());
}

void MainWindow::createVm(const mcf_vm &settings, unsigned diskGb, const QByteArray &password, bool start)
{
    QString name = QString::fromUtf8(settings.name);
    /* Show it at once; the next reading replaces this. */
    VmInfo vm;
    vm.name = name;
    vm.settings = settings;
    if (!vm.settings.net[0])
        qstrncpy(vm.settings.net, "nat", sizeof vm.settings.net);
    QList<VmInfo> more = vms;
    QString place = QString::fromUtf8(settings.net), old; /* the one whose host it takes */
    for (VmInfo &other : more)
        if (other.error.isEmpty() && place.contains('/') && place == QString::fromUtf8(other.settings.net)) {
            old = other.name;
            qstrncpy(other.settings.net, "nat", sizeof other.settings.net);
        }
    more.append(vm);
    display(more);
    selectVm(name);
    run(name, tr("Creating..."), [settings, diskGb, password, was = old.toUtf8()](mcf_vm_manager &m) {
        mcf_vm copy = settings;
        if (!was.isEmpty() && !mcf_vm_set_net(&m, was.constData(), "nat"))
            return false;
        if (mcf_vm_create(&m, &copy, diskGb, password.isEmpty() ? nullptr : password.constData()))
            return true;
        mcf_vm_manager other = m; /* keeps the reason in m */
        if (!was.isEmpty())
            mcf_vm_set_net(&other, was.constData(), settings.net);
        return false;
    }, [this, name, start] {
        if (start)
            startVm(name);
    });
}

void MainWindow::startVms(const QStringList &names)
{
    const QString who = names.size() == 1 ? names[0] : tr("These %1 virtual machines").arg(names.size());
    QStringList off; /* networks */
    unsigned memory = 0;
    for (const QString &name : names)
        if (const VmInfo *vm = findVm(name)) {
            memory += vm->settings.memory;
            QString id = QString::fromUtf8(vm->settings.net).section('/', 0, 0);
            for (const NetInfo &net : std::as_const(networks))
                if (net.id == id && !net.running && net.topology && !busy.contains(networkKey(id)) && !off.contains(id))
                    off.append(id);
        }
    if (!off.isEmpty()) { /* only one, because the buttons are for one VM or one network */
        auto answer = QMessageBox::question(this, tr("Start the network too?"),
            names.size() == 1 ? tr("%1 is connected to the network %2, which is off. Start the network too?\n\nWithout it, "
                                   "%1 has no network connection until you start it.").arg(who, off[0]) :
                                tr("The network %1 is off. Start it too?\n\nWithout it, its virtual machines have no "
                                   "network connection until you start it.").arg(off[0]),
            QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel, QMessageBox::Yes);
        if (answer == QMessageBox::Cancel)
            return;
        if (answer == QMessageBox::Yes)
            startNetwork(off[0]);
    }
    qint64 free = mcf_free_memory();
    if (free >= 0 && free < memory &&
        QMessageBox::warning(this, tr("Not much memory left"),
            (names.size() == 1 ? tr("%1 uses %2 of memory, but this computer has only %3 free. Everything may become "
                                    "very slow.\n\nClose other programs first, or give it less memory in Settings.") :
                                 tr("%1 use %2 of memory, but this computer has only %3 free. Everything may become "
                                    "very slow.\n\nClose other programs first, or start only some of them."))
                .arg(who, gigabytes(memory), gigabytes(unsigned(free))),
            QMessageBox::Ignore | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Ignore)
        return;
    for (const QString &name : names) {
        const VmInfo *vm = findVm(name); /* it may have changed while a question was open */
        if (vm && vmAllows(*vm, busy.contains(name), VmAction::Start))
            run(name, tr("Starting..."), [name](mcf_vm_manager &m) {
                return mcf_vm_start(&m, name.toUtf8().constData(), 0) != 0;
            });
    }
}

QStringList MainWindow::vmsFor(const NetInfo &net, VmAction action) const
{
    QStringList names;
    for (const VmInfo &vm : vms)
        if (vm.error.isEmpty() && QString::fromUtf8(vm.settings.net).startsWith(net.id + "/") &&
            vmAllows(vm, busy.contains(vm.name), action))
            names.append(vm.name);
    return names;
}

void MainWindow::shutDownAll()
{
    const NetInfo *net = networkPage->selected();
    if (!net)
        return;
    const QStringList names = vmsFor(*net, VmAction::ShutDown);
    if (names.isEmpty() || QMessageBox::question(this, tr("Shut down all?"),
            tr("Shut down %1?\n\nSave your work in them first. The network stays on.").arg(names.join(", ")),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Yes) != QMessageBox::Yes)
        return;
    for (const QString &name : names)
        doVm(VmAction::ShutDown, name);
}

void MainWindow::doVm(VmAction action, const QString &name)
{
    const VmInfo *vm = findVm(name);
    if (!vm || !vmAllows(*vm, busy.contains(name), action))
        return;
    switch (action) {
    case VmAction::Start: startVm(name); break;
    case VmAction::ShutDown: shutDown(name); break;
    case VmAction::PowerOff: powerOff(name); break;
    case VmAction::Settings: editSettings(name); break;
    case VmAction::Eject: ejectInstaller(name); break;
    case VmAction::Usb: plugOrUnplug(name); break;
    case VmAction::Cd: changeDisc(name); break;
    case VmAction::Snapshots: showSnapshots(name); break;
    case VmAction::Image: saveImage(name); break;
    case VmAction::Move: moveVm(name); break;
    case VmAction::Reset: resetVm(name); break;
    case VmAction::Delete: deleteVm(name); break;
    }
}

void MainWindow::shutDown(QString name)
{
    shuttingDown[name] = QDateTime::currentMSecsSinceEpoch();
    run(name, tr("Shutting down..."), [name](mcf_vm_manager &m) {
        return mcf_vm_shutdown(&m, name.toUtf8().constData(), 0) != 0;
    });
}

/* A VM that is still starting ignores the request to shut down. */
void MainWindow::askAgain()
{
    for (const VmInfo &vm : std::as_const(vms)) {
        qint64 since = QDateTime::currentMSecsSinceEpoch() - shuttingDown.value(vm.name);
        if (vm.state != MCF_VM_RUNNING || busy.contains(vm.name) || since < ASK_AGAIN_MS / 2 ||
            since > KEEP_ASKING_MS)
            continue;
        (void)QtConcurrent::run([m = manager, name = vm.name.toUtf8()]() mutable {
            mcf_vm_shutdown(&m, name.constData(), 0);
        });
    }
}

void MainWindow::powerOff(QString name)
{
    if (QMessageBox::warning(this, tr("Power off %1?").arg(name),
            tr("This is like pulling the plug: anything not saved in %1 is lost, and its disk could be "
               "damaged. Use Shut down instead if it still responds.").arg(name),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
        return;
    run(name, tr("Powering off..."), [name](mcf_vm_manager &m) {
        return mcf_vm_stop(&m, name.toUtf8().constData()) != 0;
    });
}

void MainWindow::editSettings(QString name)
{
    const VmInfo *vm = findVm(name);
    if (!vm)
        return;
    SettingsDialog dialog(*vm, this);
    if (dialog.exec() == QDialog::Accepted)
        run(name, tr("Changing..."), [id = name.toUtf8(), changes = dialog.changes()](mcf_vm_manager &m) {
            return SettingsDialog::save(m, id, changes);
        });
}

void MainWindow::ejectInstaller(QString name)
{
    run(name, tr("Changing..."), [name](mcf_vm_manager &m) {
        return mcf_vm_eject(&m, name.toUtf8().constData()) != 0;
    });
}

void MainWindow::saveImage(QString name)
{
    bool ok = false, more = false;
    if (const VmInfo *vm = findVm(name))
        more = std::any_of(std::begin(vm->settings.extra), std::end(vm->settings.extra), [](unsigned gb) { return gb != 0; });
    QString image = QInputDialog::getText(this, tr("Save %1 as an image").arg(name),
        tr("New virtual machines can be made from the image, with everything now in %1,\n"
           "including its users and host name. This can take several minutes.%2\n\nName of the image:")
            .arg(name, more ? tr("\n\nOnly the disk with the system is saved. If %1 mounts its other disks when it starts,\n"
                                 "remove their lines from /etc/fstab first.").arg(name) : QString()),
        QLineEdit::Normal, name, &ok).trimmed();
    if (ok && !image.isEmpty())
        run(name, tr("Saving an image..."), [name, image](mcf_vm_manager &m) {
            return mcf_image_save(&m, name.toUtf8().constData(), image.toUtf8().constData()) != 0;
        });
}

void MainWindow::changeDisc(QString name)
{
    const VmInfo *vm = findVm(name);
    if (!vm)
        return;
    CdDialog dialog(name, vm->disc, vm->state != MCF_VM_STOPPED, vm->settings.iso[0], this);
    if (dialog.exec() == QDialog::Accepted)
        changeDisc(name, dialog.file(), false);
}

/* Without a file, takes out the disc. */
void MainWindow::changeDisc(QString name, const QString &file, bool anyway)
{
    auto in_use = std::make_shared<int>(0);
    run(name, file.isEmpty() ? tr("Ejecting...") : tr("Inserting..."), [=](mcf_vm_manager &m) {
        const QByteArray id = name.toUtf8();
        const int ok = file.isEmpty() ? mcf_cd_eject(&m, id.constData(), anyway, in_use.get()) :
                                        mcf_cd_insert(&m, id.constData(), file.toUtf8().constData(), anyway, in_use.get());
        return ok || *in_use; /* that is a question here */
    }, [=] {
        if (!*in_use)
            return;
        QMessageBox ask(QMessageBox::Warning, tr("CD or DVD"), tr("%1 is still using its disc.").arg(name), QMessageBox::Retry | QMessageBox::Cancel, this);
        ask.setInformativeText(tr("Close the programs that use it, and eject it there, or type sudo umount and the name of the folder where you mounted it. "
                                  "Nothing on the disc can be lost if you eject it anyway, but those programs may show errors."));
        ask.addButton(QMessageBox::Ignore)->setText(tr("Eject &anyway"));
        ask.setDefaultButton(QMessageBox::Retry);
        const int chosen = ask.exec();
        if (chosen != QMessageBox::Cancel)
            changeDisc(name, file, chosen == QMessageBox::Ignore);
    });
}

/* Results are freed with their last user. */
static std::shared_ptr<mcf_usb_result> newUsbResult()
{
    return {new mcf_usb_result{}, [](mcf_usb_result *r) { mcf_usb_free(r); delete r; }};
}

void MainWindow::copyUsb(const QString &name, const QString &doing, bool canCancel,
                         std::function<void(mcf_vm_manager &, mcf_progress *)> work, std::function<void()> then)
{
    enum { Steps = 1000, ShowAfterMs = 1000, UpdateMs = 500 };
    struct Copying { std::atomic<qint64> done{0}, total{0}; std::atomic<bool> cancel{false}; };
    if (busy.contains(name))
        return;
    auto copying = std::make_shared<Copying>();
    auto *window = new QProgressDialog(doing, canCancel ? tr("Cancel") : QString(), 0, 0, this);
    window->setObjectName("usbProgress");
    window->setWindowTitle(tr("USB drive for %1").arg(name));
    window->setMinimumDuration(INT_MAX); /* shown below, because its own guess of the time is wrong while files are counted */
    window->setAutoClose(false);
    window->setAutoReset(false);
    window->setMinimumWidth(420);
    if (canCancel)
        connect(window, &QProgressDialog::canceled, this, [copying] { copying->cancel = true; });
    QTimer::singleShot(ShowAfterMs, window, [window, copying] {
        if (!copying->cancel)
            window->show();
    });
    auto *update = new QTimer(window);
    connect(update, &QTimer::timeout, this, [this, window, copying, name, doing] {
        const qint64 done = copying->done, total = copying->total;
        const QString text = copying->cancel ? tr("Canceling...") : total > 0 ? doing + " " + amountDone(qMin(done, total), total) : doing;
        if (busy.value(name) != text) {
            busy[name] = text;
            display(QList<VmInfo>(vms));
        }
        if (copying->cancel)
            return;
        window->setLabelText(total < 0 ? tr("Waiting until the files of another USB drive are copied...") :
                             total == 0 ? tr("Looking at the files...") : text);
        window->setMaximum(total > 0 ? Steps : 0);
        if (total > 0)
            window->setValue(int(Steps * double(qMin(done, total)) / double(total)));
    });
    update->start(UpdateMs);
    run(name, doing, [work, copying](mcf_vm_manager &m) {
        mcf_progress progress{};
        progress.context = copying.get();
        progress.step = [](void *context, int64_t done, int64_t total) {
            auto *c = static_cast<Copying *>(context);
            c->done = done;
            c->total = total;
            return int(!c->cancel);
        };
        work(m, &progress);
        return true; /* what went wrong is up to the caller */
    }, [window, update, then] {
        update->stop();
        window->hide();
        window->deleteLater();
        then();
    });
}

void MainWindow::plugOrUnplug(QString name)
{
    const VmInfo *vm = findVm(name);
    if (!vm)
        return;
    if (!vm->usb.isEmpty()) {
        unplug(name, MCF_USB_NORMAL);
        return;
    }
    UsbDialog dialog(manager, name, vm->state != MCF_VM_STOPPED, this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    auto result = newUsbResult();
    auto problem = std::make_shared<QString>();
    copyUsb(name, tr("Plugging in..."), true, [=, folder = dialog.folder().toUtf8()](mcf_vm_manager &m, mcf_progress *progress) {
        if (!mcf_usb_plug(&m, name.toUtf8().constData(), folder.constData(), progress, result.get()))
            *problem = QString::fromUtf8(m.message);
    }, [=] {
        if (result->canceled)
            return;
        if (!problem->isEmpty())
            QMessageBox::warning(this, tr("USB drive"), *problem);
        else if (result->skipped)
            QMessageBox::information(this, tr("USB drive"), tr("The USB drive is ready, but %1 could not be put on it, such as %2. A USB drive cannot "
                "hold files of 4 GB or more, some special names, or files that cannot be read.")
                    .arg(result->skipped == 1 ? tr("1 file") : tr("%1 files").arg(result->skipped)).arg(QDir::toNativeSeparators(QString::fromUtf8(result->first))));
    });
}

void MainWindow::unplug(QString name, mcf_usb_way way)
{
    auto result = newUsbResult();
    auto problem = std::make_shared<QString>();
    copyUsb(name, tr("Unplugging..."), false, [=](mcf_vm_manager &m, mcf_progress *progress) {
        if (!mcf_usb_unplug(&m, name.toUtf8().constData(), way, progress, result.get()))
            *problem = QString::fromUtf8(m.message);
    }, [=] {
        if (problem->isEmpty()) {
            if (way != MCF_USB_DISCARD)
                showUnplugged(name, result);
            return;
        }
        QMessageBox ask(QMessageBox::Warning, tr("USB drive"), *problem + ".", QMessageBox::Cancel, this);
        if (result->in_use) {
            ask.setInformativeText(tr("On Ubuntu Desktop, press the eject button beside the drive in Files. On a server, type sudo umount and "
                                      "the name of the folder where you mounted it."));
            ask.addButton(QMessageBox::Retry);
            ask.setDefaultButton(QMessageBox::Retry);
            ask.addButton(QMessageBox::Ignore)->setText(tr("Unplug &anyway"));
        } else {
            ask.addButton(QMessageBox::Retry);
            ask.setDefaultButton(QMessageBox::Retry);
            ask.addButton(QMessageBox::Discard)->setText(tr("&Throw its files away..."));
        }
        const int chosen = ask.exec();
        if (chosen == QMessageBox::Retry)
            unplug(name, way);
        else if (chosen == QMessageBox::Ignore)
            unplug(name, MCF_USB_ANYWAY);
        else if (chosen == QMessageBox::Discard &&
                 QMessageBox::warning(this, tr("Throw its files away?"),
                     tr("Everything that was changed on the USB drive of %1 and not copied to the folder yet will be lost. The folder itself stays as it is.").arg(name),
                     QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Yes)
            unplug(name, MCF_USB_DISCARD);
    });
}

/* Says what was copied, and asks about files that were deleted in the VM. */
void MainWindow::showUnplugged(const QString &name, std::shared_ptr<mcf_usb_result> r)
{
    enum { Shown = 8 };
    const QString folder = QDir::toNativeSeparators(QString::fromUtf8(r->folder));
    QStringList text{r->written == 0 ? tr("The USB drive is unplugged. No files had to be copied to %1.").arg(folder) :
                     r->written == 1 ? tr("The USB drive is unplugged. 1 file was copied to %1.").arg(folder) :
                                       tr("The USB drive is unplugged. %1 files were copied to %2.").arg(r->written).arg(folder)};
    if (r->careful)
        text.append(tr("It was not unmounted in %1, so some files may not be complete, and none in the folder were replaced.").arg(name));
    if (r->renamed)
        text.append(tr("Some files were changed in the folder too, or could not be replaced. Both are kept: the ones from the drive have \"(from %1)\" in "
                       "their names. There are %2.").arg(name).arg(r->renamed));
    if (!r->gone.count) {
        QMessageBox::information(this, tr("USB drive"), text.join("\n\n"));
        return;
    }
    QStringList names;
    for (int i = 0; i < r->gone.count && i < Shown; i++)
        names.append(QDir::toNativeSeparators(QString::fromUtf8(r->gone.items[i].path)));
    if (r->gone.count > Shown)
        names.append(tr("and %1 more").arg(r->gone.count - Shown));
    text.append(tr("These were deleted on the drive, but are still in the folder:\n%1").arg(names.join("\n")));
    text.append(tr("Delete them in the folder too?"));
    QMessageBox ask(QMessageBox::Question, tr("USB drive"), text.join("\n\n"), QMessageBox::Yes | QMessageBox::No, this);
    ask.button(QMessageBox::Yes)->setText(tr("&Delete them"));
    ask.button(QMessageBox::No)->setText(tr("&Keep them"));
    ask.setDefaultButton(QMessageBox::No);
    ask.setEscapeButton(QMessageBox::No);
    if (ask.exec() == QMessageBox::Yes)
        mcf_usb_delete_gone(r.get());
}

void MainWindow::showSnapshots(const QString &name)
{
    const VmInfo *vm = findVm(name);
    if (!vm)
        return;
    if (snapshots) {
        if (snapshots->property("vm").toString() == name) {
            snapshots->raise();
            snapshots->activateWindow();
            return;
        }
        snapshots->close();
    }
    auto *dialog = new SnapshotDialog(manager, *vm, this);
    dialog->setProperty("vm", name);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &SnapshotDialog::takeWanted, this, [this](const QString &id, const QString &snapshot) {
        run(id, tr("Taking a snapshot..."), [=](mcf_vm_manager &m) {
            return mcf_vm_snapshot_take(&m, id.toUtf8().constData(), snapshot.toUtf8().constData()) != 0;
        });
    });
    connect(dialog, &SnapshotDialog::restoreWanted, this, [this](const QString &id, const QString &snapshot) {
        run(id, tr("Going back..."), [=](mcf_vm_manager &m) {
            /* What cutting its power would damage is replaced at once. */
            const QByteArray vm = id.toUtf8();
            const bool on = mcf_vm_get_state(&m, vm.constData()) != MCF_VM_STOPPED;
            QList<mcf_snapshot> all(MCF_MAX_SNAPSHOTS);
            const int count = mcf_vm_snapshots(&m, vm.constData(), all.data());
            if (count < 0)
                return false;
            if (std::none_of(all.cbegin(), all.cbegin() + count, [&](const mcf_snapshot &s) { return snapshot == s.name; }))
                return mcf_vm_fail(&m, "'%s' has no snapshot of that name any more", vm.constData()) != 0;
            return (!on || mcf_vm_stop(&m, vm.constData())) && mcf_vm_snapshot_restore(&m, vm.constData(), snapshot.toUtf8().constData()) &&
                   (!on || mcf_vm_start(&m, vm.constData(), 0));
        });
    });
    connect(dialog, &SnapshotDialog::deleteWanted, this, [this](const QString &id, const QString &snapshot) {
        run(id, tr("Deleting a snapshot..."), [=](mcf_vm_manager &m) {
            return mcf_vm_snapshot_delete(&m, id.toUtf8().constData(), snapshot.toUtf8().constData()) != 0;
        });
    });
    snapshots = dialog;
    dialog->update(*vm, busy.value(name));
    dialog->QDialog::show();
}

void MainWindow::moveVm(QString name)
{
    const VmInfo *vm = findVm(name);
    if (!vm)
        return;
    const QString store = QString::fromUtf8(vm->settings.store),
                  now = QDir::toNativeSeparators(store.isEmpty() ? QString::fromUtf8(manager.home) : QFileInfo(store).path());
    QDialog ask(this);
    ask.setObjectName("moveVm");
    ask.setWindowTitle(tr("Move %1").arg(name));
    auto *about = new QLabel(tr("The disks of %1 are in %2. Its settings and image stay with the others.").arg(name, now.toHtmlEscaped()));
    about->setWordWrap(true);
    auto *folder = new FolderBox(manager);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    auto *go = buttons->addButton(tr("&Move"), QDialogButtonBox::AcceptRole);
    connect(buttons, &QDialogButtonBox::accepted, &ask, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &ask, &QDialog::reject);
    const auto check = [folder, go, was = store.isEmpty() ? QString() : QFileInfo(store).path()] {
        go->setEnabled(folder->currentIndex() != folder->count() - 1 && folder->folder().compare(was, Qt::CaseInsensitive));
    };
    connect(folder, &QComboBox::currentIndexChanged, &ask, check);
    check();
    auto *form = new QFormLayout(&ask);
    form->addRow(about);
    form->addRow(tr("Move &to:"), folder);
    form->addRow(buttons);
    ask.resize(520, ask.sizeHint().height());
    if (ask.exec() != QDialog::Accepted)
        return;
    MoveDialog dialog(manager, folder->folder(), this, name);
    const bool moved = dialog.exec() == QDialog::Accepted;
    refresh();
    if (!moved)
        QMessageBox::warning(this, tr("Not moved"), dialog.message());
    else if (!dialog.message().isEmpty())
        QMessageBox::information(this, tr("Moved"), tr("Note: %1.").arg(dialog.message()));
}

void MainWindow::resetVm(QString name)
{
    if (QMessageBox::warning(this, tr("Go back to the image?"),
            tr("Everything done in %1 since it was created will be erased, also on its other disks, and its snapshots too. This cannot be undone.").arg(name),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Yes)
        run(name, tr("Erasing changes..."), [name](mcf_vm_manager &m) {
            return mcf_vm_reset(&m, name.toUtf8().constData()) != 0;
        });
}

void MainWindow::deleteVm(QString name)
{
    QString left;
    if (const VmInfo *vm = findVm(name); vm && vm->settings.store[0] && !mcf_exists(vm->settings.store))
        left = "\n\n" + tr("Its disks are in %1, which was not found. If that is on a drive that is not connected, they will "
                           "stay there.").arg(QDir::toNativeSeparators(QString::fromUtf8(vm->settings.store)));
    if (QMessageBox::warning(this, tr("Delete %1?").arg(name),
            tr("%1 and everything on its disks will be deleted. This cannot be undone.").arg(name) + left,
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Yes)
        run(name, tr("Deleting..."), [name](mcf_vm_manager &m) {
            return mcf_vm_delete(&m, name.toUtf8().constData()) != 0;
        });
}

/* --- Networks -------------------------------------------------------------- */

void MainWindow::newNetwork()
{
    QStringList names;
    for (const NetInfo &net : std::as_const(networks))
        names.append(net.id);
    NewNetworkDialog dialog(manager, names, this);
    if (dialog.exec() == QDialog::Accepted)
        createNetwork(dialog.network(), dialog.topology(), dialog.draw());
}

void MainWindow::createNetwork(const QString &name, const QByteArray &topology, bool edit)
{
    tabs->setCurrentIndex(1);
    run(networkKey(name), tr("Creating..."), [name, topology](mcf_vm_manager &m) {
        return mcf_lab_save(&m, name.toUtf8().constData(), topology.constData()) != 0;
    }, [this, name, edit] {
        remember(recentNetworks, name);
        chooseNext = name;
        editNext = edit;
    });
}

QByteArray MainWindow::networkText(const QString &id) const
{
    QFile file(QString("%1/networks/%2/active.topology").arg(QString::fromUtf8(manager.home), id));
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

void MainWindow::editNetwork()
{
    const NetInfo *net = networkPage->selected();
    if (!net || !editNetAction->isEnabled())
        return;
    const QString id = net->id;
    if (net->running) {
        if (QMessageBox::question(this, tr("Turn the network off?"),
                tr("The network %1 is on. It can only be changed while it is off.\n\nTurn it off and edit it?").arg(id),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Yes) == QMessageBox::Yes)
            run(networkKey(id), tr("Stopping..."), [id](mcf_vm_manager &m) {
                return mcf_lab_stop(&m, id.toUtf8().constData()) != 0;
            }, [this, id] {
                chooseNext = id;
                editNext = true;
            });
        return;
    }
    QMap<QString, QString> at;
    for (const VmInfo &vm : std::as_const(vms))
        if (QString place = QString::fromUtf8(vm.settings.net); vm.error.isEmpty() && place.startsWith(id + "/"))
            at[place.mid(id.size() + 1)] = vm.name;
    /* Read again, since this may be newer than what is shown. */
    QByteArray text = networkText(id);
    auto t = QSharedPointer<mcf_topology>::create();
    mcf_vm_manager m = manager;
    if (!mcf_lab_load(&m, id.toUtf8().constData(), t.data())) { /* from its folder, where its metrics and egress files are */
        QMessageBox::warning(this, tr("MCFabric"), QString::fromUtf8(m.message));
        return;
    }
    remember(recentNetworks, id);
    NetworkEditor editor(id, Design::read(QString::fromUtf8(text), *t), at,
        [this, id](const Design &design, const Design &before) { return saveDesign(id, design, before); }, this);
    editor.exec();
    refresh();
    if (editor.startWanted()) {
        QByteArray now = networkText(id); /* it may have got its test hosts just now */
        startNetwork(id, mcf_topology_parse(t.data(), now.constData()) && hasTestHosts(*t));
    }
}

/* Replaces a network, and takes its VMs along when their hosts were renamed. */
QString MainWindow::saveDesign(const QString &id, const Design &design, const Design &before)
{
    mcf_vm_manager m = manager;
    const QMap<QString, QString> moves = design.moves(before);
    struct Move { QByteArray vm; QString to; };
    QList<Move> affected;
    for (const VmInfo &vm : readVms(manager, {})) {
        QString place = QString::fromUtf8(vm.settings.net);
        if (!vm.error.isEmpty() || !place.startsWith(id + "/") || !moves.contains(place.mid(id.size() + 1)))
            continue;
        if (vm.state != MCF_VM_STOPPED)
            return tr("Shut down %1 first, because its host was renamed or removed.").arg(vm.name);
        QString to = moves[place.mid(id.size() + 1)];
        affected.append({vm.name.toUtf8(), to.isEmpty() ? "nat" : id + "/" + to});
    }
    if (!mcf_lab_save(&m, id.toUtf8().constData(), design.text().constData()))
        return QString::fromUtf8(m.message);
    bool ok = true;
    for (const Move &move : std::as_const(affected)) /* first, because two may trade places */
        ok = mcf_vm_set_net(&m, move.vm.constData(), "nat") && ok;
    for (const Move &move : std::as_const(affected))
        ok = mcf_vm_set_net(&m, move.vm.constData(), move.to.toUtf8().constData()) && ok;
    if (!ok)
        QMessageBox::warning(this, tr("MCFabric"), tr("The network was saved, but a virtual machine could not be "
            "connected again. Choose it again in the list of hosts.\n\n%1").arg(QString::fromUtf8(m.message)));
    return QString();
}

void MainWindow::exportTopology()
{
    const NetInfo *net = networkPage->selected();
    if (!net)
        return;
    QByteArray text = networkText(net->id);
    if (net->topology->metrics_count || net->topology->prices_count) /* one file has to be enough */
        text = Design::read(QString::fromUtf8(text), *net->topology).text();
    QString file = QFileDialog::getSaveFileName(this, tr("Export the topology of %1").arg(net->id),
        QDir(topologyFolder()).filePath(net->id + ".topology"), tr("Topology files (*.topology)"));
    if (file.isEmpty())
        return;
    QSaveFile out(file);
    if (!out.open(QIODevice::WriteOnly) || out.write(text) != text.size() || !out.commit())
        QMessageBox::warning(this, tr("MCFabric"), tr("%1 could not be written: %2")
                                 .arg(QDir::toNativeSeparators(file), out.errorString()));
    else {
        QSettings().setValue("topologyFolder", QFileInfo(file).absolutePath());
        remember(recentFiles, QFileInfo(file).absoluteFilePath());
    }
}

/* The folder last opened from or saved to, or else the one for topology files. */
QString MainWindow::topologyFolder() const
{
    QString last = QSettings().value("topologyFolder").toString();
    if (!last.isEmpty() && QDir(last).exists())
        return last;
    return QDir().mkpath(networkFolder) ? networkFolder : QDir::homePath();
}

/* The networks here, those used last first, and then the files opened or saved. */
void MainWindow::fillRecent()
{
    recentMenu->clear();
    QStringList here;
    for (const NetInfo &net : std::as_const(networks))
        here.append(net.id);
    QStringList order;
    for (const QString &id : QSettings().value(recentNetworks).toStringList() + here)
        if (here.contains(id) && !order.contains(id) && order.size() < RECENT)
            order.append(id);
    for (const QString &id : std::as_const(order))
        recentMenu->addAction(id, this, [this, id] {
            tabs->setCurrentIndex(1);
            networkPage->select(id);
            remember(recentNetworks, id);
        });
    const QStringList files = QSettings().value(recentFiles).toStringList();
    if (!order.isEmpty() && !files.isEmpty())
        recentMenu->addSeparator();
    for (const QString &file : files) {
        QString text = tr("File %1").arg(QDir::toNativeSeparators(file));
        recentMenu->addAction(text.replace('&', "&&"), this, [this, file] {
            if (QFile::exists(file)) {
                openNetwork(file);
                return;
            }
            remember(recentFiles, file, false);
            QMessageBox::warning(this, tr("MCFabric"), tr("%1 is no longer there. It was taken off the list.")
                                     .arg(QDir::toNativeSeparators(file)));
        });
    }
    if (recentMenu->isEmpty())
        recentMenu->addAction(tr("Nothing yet"))->setEnabled(false);
}

void MainWindow::chooseTopology()
{
    QString file = QFileDialog::getOpenFileName(this, tr("Open a topology file"),
        topologyFolder(), tr("Topology files (*.topology);;All files (*)"));
    if (file.isEmpty())
        return;
    QSettings().setValue("topologyFolder", QFileInfo(file).absolutePath());
    openNetwork(file);
}

void MainWindow::openNetwork(const QString &file)
{
    char id[MCF_NAME];
    QByteArray path = file.toUtf8();
    mcf_vm_manager copy = manager;
    if (!mcf_lab_id(&copy, path.constData(), id)) {
        QMessageBox::warning(this, tr("MCFabric"), QString::fromUtf8(copy.message));
        return;
    }
    QString name = QString::fromUtf8(id);
    tabs->setCurrentIndex(1);
    for (const NetInfo &net : std::as_const(networks))
        if (net.id == name) {
            if (net.running) {
                networkPage->select(name);
                QMessageBox::information(this, tr("The network is on"),
                    tr("The network %1 is on. To use a changed topology file, stop the network, then open "
                       "the file again.").arg(name));
                return;
            }
            if (QMessageBox::question(this, tr("Replace %1?").arg(name),
                    tr("There is already a network called %1. Replace it with this file?\n\nVirtual machines "
                       "stay connected to hosts that have the same name in the new file.").arg(name),
                    QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Yes) != QMessageBox::Yes)
                return;
            break;
        }
    run(networkKey(name), tr("Opening..."), [path](mcf_vm_manager &m) {
        char ignored[MCF_NAME];
        return mcf_lab_open(&m, path.constData(), ignored) != 0;
    }, [this, name, file] {
        remember(recentFiles, QFileInfo(file).absoluteFilePath());
        remember(recentNetworks, name);
        chooseNext = name;
    });
}

void MainWindow::startNetwork(QString id, bool test, const QString &device)
{
    remember(recentNetworks, id);
    run(networkKey(id), tr("Starting..."), [id](mcf_vm_manager &m) {
        return mcf_lab_run(&m, id.toUtf8().constData()) != 0;
    }, [this, id, test, device] {
        if (test) {
            testNext = id;
            testDevice = device;
        }
    });
}

void MainWindow::stopNetwork()
{
    const NetInfo *net = networkPage->selected();
    if (!net)
        return;
    QString id = net->id;
    run(networkKey(id), tr("Stopping..."), [id](mcf_vm_manager &m) {
        return mcf_lab_stop(&m, id.toUtf8().constData()) != 0;
    });
}

void MainWindow::testNetwork(const QString &device, std::optional<Tool> tool)
{
    const NetInfo *net = networkPage->selected();
    if (!net || !net->topology)
        return;
    const mcf_topology &t = *net->topology;
    bool host = std::any_of(t.devices, t.devices + t.device_count, [&device](const mcf_device &d) {
        return d.type == MCF_HOST && device == QString::fromUtf8(d.name); });
    if (!net->running && !host) { /* a host's VM can be chosen without the network */
        startNetwork(net->id, true, device);
    } else {
        if (tester && tester->networkId() != net->id)
            delete tester;
        if (!tester) {
            tester = new DeviceDialog(manager, *net, this);
            tester->setAttribute(Qt::WA_DeleteOnClose);
            const QString id = net->id;
            connect(tester, &DeviceDialog::startWanted, this, [this, id] { startNetwork(id); });
            connect(tester, &DeviceDialog::vmChosen, this, [this, id](const QString &iface, const QString &vm) { plugIn(id, iface, vm); });
            connect(tester, &DeviceDialog::vmWanted, this, [this, id](const QString &iface) { newVm(id + "/" + iface); });
            connect(tester, &DeviceDialog::vmActionWanted, this, &MainWindow::doVm);
            connect(tester, &DeviceDialog::powerWanted, this, [this, id](const QString &name, bool on) {
                askNetwork(id, QString("power|%1|%2").arg(name, on ? "on" : "off"));
            });
            showInTester();
        }
        if (!device.isEmpty())
            tester->choose(device);
        if (tool)
            tester->choose(*tool);
        tester->show();
        tester->raise();
        tester->activateWindow();
    }
}

void MainWindow::changeLink(const QString &iface)
{
    const NetInfo *net = networkPage->selected();
    if (!net || !net->topology || !net->running)
        return;
    if (linker && linker->networkId() != net->id)
        delete linker;
    if (!linker) {
        linker = new LinkDialog(manager, *net, linkStats, this);
        linker->setAttribute(Qt::WA_DeleteOnClose);
    }
    linker->choose(iface);
    linker->show();
    linker->raise();
    linker->activateWindow();
}

/* All egress costs of a network, in a window that stays open beside this one. */
void MainWindow::showCosts()
{
    const NetInfo *net = networkPage->selected();
    if (!net || !net->topology)
        return;
    delete costs;
    costs = new QDialog(this);
    costs->setObjectName("costs");
    costs->setAttribute(Qt::WA_DeleteOnClose);
    costs->setProperty("network", net->id);
    costs->setWindowTitle(tr("Egress costs of %1").arg(net->id));
    costList = new EgressLive(manager);
    costList->display(*net);
    auto *layout = new QVBoxLayout(costs);
    layout->addWidget(costList);
    costs->resize(680, 420);
    costs->show();
}

void MainWindow::showEvents()
{
    const NetInfo *net = networkPage->selected();
    if (!net || !net->topology || !net->running)
        return;
    if (timed && timed->networkId() != net->id)
        delete timed;
    if (!timed) {
        timed = new EventsDialog(manager, *net, this);
        timed->setAttribute(Qt::WA_DeleteOnClose);
        connect(timed, &EventsDialog::acted, this, [this] {
            changes++; /* what is being read now is already old */
            refresh();
        });
    }
    timed->show();
    timed->raise();
    timed->activateWindow();
}

void MainWindow::showMapMenu(const QString &device, const QPoint &at)
{
    const NetInfo *net = networkPage->selected();
    if (!net)
        return;
    auto *menu = new QMenu(this);
    menu->setObjectName("mapMenu");
    menu->setAttribute(Qt::WA_DeleteOnClose);
    for (int d = 0; net->topology && d < net->topology->device_count; d++) {
        const mcf_device &x = net->topology->devices[d];
        if (device.isEmpty() || device != QString::fromUtf8(x.name))
            continue;
        QString label = QString::fromUtf8(x.label);
        const QList<Tool> tools = net->running ? toolsOf(x) : QList<Tool>();
        for (Tool tool : tools)
            menu->addAction(toolIcon(tool), toolText(tool) + "...", this, [this, device, tool] { testNetwork(device, tool); });
        if (tools.isEmpty())
            menu->addAction(deviceIcon(x.type), (net->running || x.type == MCF_HOST ? tr("Open %1...") : tr("Turn on and open %1...")).arg(label).replace('&', "&&"),
                            this, [this, device] { testNetwork(device); });
        if (net->running && x.type != MCF_HOST) {
            const auto power = [&](QMenu *where, const mcf_device &which) {
                const QString name = QString::fromUtf8(which.name);
                const bool off = net->off.contains(name);
                where->addAction((off ? tr("Turn %1 on") : tr("Turn %1 off")).arg(QString::fromUtf8(which.label)).replace('&', "&&"), this,
                                 [this, id = net->id, name, off] { askNetwork(id, QString("power|%1|%2").arg(name, off ? "on" : "off")); });
            };
            menu->addSeparator();
            power(menu, x);
            if (x.type == MCF_BACKBONE) {
                auto *regions = menu->addMenu(tr("Turn a region off or on"));
                regions->setObjectName("regionPower");
                for (int r = 0; r < net->topology->device_count; r++)
                    if (r != d && drawnAs(*net->topology, r) == d)
                        power(regions, net->topology->devices[r]);
            }
        }
        for (QAction *action : menu->actions())
            action->setEnabled(!busy.contains(networkKey(net->id)));
        for (int i : hostIfaces(*net->topology))
            for (const VmInfo &vm : std::as_const(vms)) {
                if (net->topology->ifaces[i].device != d || !vm.error.isEmpty() ||
                    net->id + "/" + ifaceName(*net->topology, i) != QString::fromUtf8(vm.settings.net))
                    continue;
                const std::tuple<const char *, QString, VmAction> choices[] = {
                    {"start", tr("Start %1"), VmAction::Start}, {"shutdown", tr("Shut down %1"), VmAction::ShutDown},
                    {"poweroff", tr("Power off %1..."), VmAction::PowerOff}, {"settings", tr("Settings of %1..."), VmAction::Settings}};
                menu->addSeparator();
                for (const auto &[icon, text, what] : choices)
                    menu->addAction(QIcon(QString(":/icons/%1.png").arg(icon)), text.arg(vm.name), this,
                                    [this, action = what, name = vm.name] { doVm(action, name); })
                        ->setEnabled(vmAllows(vm, busy.contains(vm.name), what));
            }
        menu->addSeparator();
    }
    menu->addActions({startNetAction, startVmsAction, shutDownVmsAction, stopNetAction, eventsAction, editNetAction});
    if (device.isEmpty()) /* beside a device, "Delete" would seem to mean the device */
        menu->addActions({exportNetAction, deleteNetAction});
    menu->popup(at);
}

void MainWindow::showLinkMenu(const QString &iface, const QPoint &at)
{
    const NetInfo *net = networkPage->selected();
    if (!net)
        return;
    const bool cut = net->cut.contains(iface);
    auto *menu = new QMenu(this);
    menu->setObjectName("linkMenu");
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->addAction(QIcon(":/icons/link.png"), tr("Link settings..."), this, [this, iface] { changeLink(iface); });
    menu->addAction(cut ? tr("Plug the cable in") : tr("Unplug the cable"), this,
                    [this, id = net->id, iface, cut] { askNetwork(id, QString("link|%1|%2").arg(iface, cut ? "up" : "down")); });
    menu->popup(at);
}

void MainWindow::askNetwork(const QString &id, const QString &request)
{
    auto *watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
        watcher->deleteLater();
        if (!watcher->result().isEmpty()) {
            auto *box = new QMessageBox(QMessageBox::Warning, tr("MCFabric"), watcher->result(), QMessageBox::Ok, this);
            box->setAttribute(Qt::WA_DeleteOnClose);
            box->open();
        }
        changes++; /* what is being read now is already old */
        refresh();
    });
    watcher->setFuture(QtConcurrent::run([m = manager, id, request]() mutable {
        return mcf_lab_request(&m, id.toUtf8().constData(), request.toUtf8().constData(), nullptr, nullptr) ?
               QString() : QString::fromUtf8(m.message);
    }));
}

void MainWindow::deleteNetwork()
{
    const NetInfo *net = networkPage->selected();
    if (!net)
        return;
    QString id = net->id;
    QString text = tr("Delete the network %1?").arg(id);
    if (!net->topology || net->topology->device_count)
        text += tr("\n\nThis cannot be undone. To keep a copy, export its topology first.\n\nIts virtual machines "
                   "and your own topology files are not deleted.");
    if (QMessageBox::question(this, tr("Delete %1?").arg(id), text,
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
        return;
    run(networkKey(id), tr("Deleting..."), [id](mcf_vm_manager &m) {
        return mcf_lab_delete(&m, id.toUtf8().constData()) != 0;
    });
}

/* Connects a VM to a host interface, or only empties that if 'vm' is empty.
 * The VM that was there gets plain internet access. */
void MainWindow::plugIn(QString network, QString iface, QString vm)
{
    QString place = network + "/" + iface, old;
    for (const VmInfo &other : std::as_const(vms))
        if (other.error.isEmpty() && place == QString::fromUtf8(other.settings.net))
            old = other.name;
    if (vm == old)
        return;
    run(vm.isEmpty() ? old : vm, tr("Connecting..."), [=](mcf_vm_manager &m) {
        QByteArray was = old.toUtf8();
        if (!old.isEmpty() && !mcf_vm_set_net(&m, was.constData(), "nat"))
            return false;
        if (vm.isEmpty() || mcf_lab_attach(&m, network.toUtf8().constData(), iface.toUtf8().constData(),
                                           vm.toUtf8().constData()))
            return true;
        mcf_vm_manager other = m; /* keeps the reason in m */
        if (!old.isEmpty())
            mcf_vm_set_net(&other, was.constData(), place.toUtf8().constData());
        return false;
    });
}

void MainWindow::showSpace(qint64 freeMegabytes)
{
    const QString text = tr("Virtual machines and networks are kept in %1 (%2 GB free)")
                             .arg(QDir::toNativeSeparators(QString::fromUtf8(manager.home))).arg(freeMegabytes / 1024);
    if (where->text() != text)
        where->setText(text);
    const bool low = freeMegabytes >= 0 && freeMegabytes < LOW_SPACE_GB * 1024;
    if (low) {
        QString warning = tr("<b>The disk is almost full.</b> Only %1 GB are free where your virtual machines are kept. "
                             "If it fills up, they stop, and what is on them can be damaged.").arg(freeMegabytes / 1024.0, 0, 'f', 1);
        if (folderAction->isVisible())
            warning += " " + tr("<a href=\"move\">Move them to another disk...</a>");
        if (lowSpace->text() != warning)
            lowSpace->setText(warning);
    }
    lowSpace->setVisible(low);
}

QString MainWindow::useFolder(const QString &folder)
{
    mcf_vm_manager other;
    if (!busy.isEmpty())
        return tr("MCFabric is still working on %1. Try again when that is done.").arg(busy.keys().join(", "));
    if (!mcf_vm_manager_open(&other, folder.toUtf8().constData()))
        return QString::fromUtf8(other.message);
    manager = other;
    linkStats->setManager(manager);
    QSettings().setValue("folder", folder);
    networks.clear();
    shuttingDown.clear();
    changes++;
    display({});
    refresh();
    showSpace(mcf_free_disk(manager.home));
    return QString();
}

/* Whether VMs, images or networks are kept in a folder. */
static bool isInUse(const QString &folder)
{
    for (const char *part : {"/vms", "/images", "/networks"})
        for (const QFileInfo &x : QDir(folder + part).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot))
            if (x.suffix() != "lock")
                return true;
    return false;
}

void MainWindow::chooseFolder()
{
    const QString folder = QFileDialog::getExistingDirectory(this,
        tr("Choose a folder on a disk with plenty of space"), QString::fromUtf8(manager.home));
    if (!folder.isEmpty())
        offerFolder(folder);
}

void MainWindow::offerFolder(const QString &chosen)
{
    const QString now = QDir::cleanPath(QString::fromUtf8(manager.home));
    QString folder = QDir::cleanPath(chosen);
    /* Not among other files, such as all that is on a disk. */
    if (!isInUse(folder) && QFileInfo(folder) != QFileInfo(now) && !QDir(folder).isEmpty())
        folder = QDir(folder).filePath("MCFabric");
    const QString shown = QDir::toNativeSeparators(folder);
    if (QFileInfo(folder) == QFileInfo(now)) {
        QMessageBox::information(this, tr("MCFabric"), tr("Virtual machines are kept in %1 already.").arg(shown));
        return;
    }
    const bool other = isInUse(folder);
    int files = 0;
    mcf_vm_manager m = manager;
    const double gb = double(mcf_move_size(&m, &files)) / (1 << 30);
    if (files && !other) {
        QMessageBox box(QMessageBox::Question, tr("Move your virtual machines?"),
                        tr("Move all your virtual machines, images and networks (%1 GB) to %2?").arg(gb, 0, 'f', 1).arg(shown),
                        QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel, this);
        box.setInformativeText(tr("If you leave them, MCFabric starts with nothing in the new folder. To see them "
                                  "again, choose the old folder."));
        box.button(QMessageBox::Yes)->setText(tr("&Move them"));
        box.button(QMessageBox::No)->setText(tr("&Leave them"));
        box.setDefaultButton(QMessageBox::Yes);
        const int answer = box.exec();
        if (answer == QMessageBox::Yes)
            moveTo(folder);
        if (answer != QMessageBox::No)
            return;
    }
    const QString problem = useFolder(folder);
    if (!problem.isEmpty())
        QMessageBox::warning(this, tr("MCFabric"), problem);
    else if (other)
        QMessageBox::information(this, tr("Folder changed"),
            tr("MCFabric now shows the virtual machines that were already in %1.\n\nThose in the old folder were not "
               "moved. To see them, choose the old folder again.").arg(shown));
    else
        QMessageBox::information(this, tr("Folder changed"), tr("Virtual machines are now kept in %1.").arg(shown));
}

void MainWindow::moveTo(const QString &folder)
{
    QStringList on = busy.keys();
    for (const VmInfo &vm : std::as_const(vms))
        if (vm.state != MCF_VM_STOPPED && !on.contains(vm.name))
            on.append(vm.name);
    for (const NetInfo &net : std::as_const(networks))
        if (net.running)
            on.append(tr("the network %1").arg(net.id));
    if (!on.isEmpty()) {
        QMessageBox::information(this, tr("Turn everything off first"),
            tr("Virtual machines and networks can be moved only while they are off. These are not: %1.").arg(on.join(", ")));
        return;
    }
    timer.stop(); /* so that nothing reads the files that are being moved */
    MoveDialog dialog(manager, folder, this);
    const bool moved = dialog.exec() == QDialog::Accepted;
    timer.start(REFRESH_MS);
    const QString problem = moved ? useFolder(folder) : QString();
    if (!moved || !problem.isEmpty())
        QMessageBox::warning(this, tr("Not moved"), problem.isEmpty() ? dialog.message() : problem);
    else
        QMessageBox::information(this, tr("Everything was moved"),
            tr("Your virtual machines and networks are now in %1.").arg(QDir::toNativeSeparators(folder)) +
            (dialog.message().isEmpty() ? QString() : "\n\n" + tr("Note: %1.").arg(dialog.message())));
}

void MainWindow::checkComputer(bool quietly)
{
    auto *watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, quietly] {
        QString text = watcher->result();
        watcher->deleteLater();
        static const QRegularExpression link("(https://[^\\s,]+)");
        problems->setText(text.toHtmlEscaped().replace(link, "<a href=\"\\1\">\\1</a>").replace('\n', "<br>"));
        problems->setVisible(!text.isEmpty());
        if (quietly || !text.isEmpty())
            return;
        QMessageBox::information(this, tr("Check this computer"),
            tr("This computer is ready to run virtual machines.\n\nFree memory: %1\nFree disk space: %2 GB")
                .arg(gigabytes(unsigned(qMax<qint64>(0, mcf_free_memory()))))
                .arg(mcf_free_disk(manager.home) / 1024));
    });
    watcher->setFuture(QtConcurrent::run(findProblems, manager));
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    QStringList running;
    for (const VmInfo &vm : std::as_const(vms))
        if (vm.state != MCF_VM_STOPPED)
            running.append(vm.name);
    for (const NetInfo &net : std::as_const(networks))
        if (net.running)
            running.append(networkKey(net.id));
    if (!busy.isEmpty()) {
        QMessageBox::information(this, tr("Please wait"),
            tr("MCFabric is still working on %1. Close it when that is done.").arg(busy.keys().join(", ")));
        event->ignore();
        return;
    }
    if (!running.isEmpty() &&
        QMessageBox::question(this, tr("Close MCFabric?"),
            tr("These will keep running: %1.\n\nMCFabric will find them when you open it again.").arg(running.join(", ")),
            QMessageBox::Close | QMessageBox::Cancel, QMessageBox::Close) != QMessageBox::Close) {
        event->ignore();
        return;
    }
    QSettings().setValue("page", tabs->currentIndex());
    timer.stop();
    event->accept();
}
