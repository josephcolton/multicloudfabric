/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <optional>

#include <functional>
#include <memory>

#include <QMainWindow>
#include <QMap>
#include <QPointer>
#include <QSet>
#include <QTimer>

#include "gui/networks.h"
#include "gui/vms.h"

class QAction;
class QLabel;
class QMenu;
class QPushButton;
class QStackedWidget;
class QTableWidget;
class QTabWidget;
class QToolBar;
class Design;
class DeviceDialog;
class EgressLive;
class EventsDialog;
class LinkDialog;
class LinkStats;
enum class Tool;
class NetworkPage;
class SnapshotDialog;
class StatsPage;

/* The virtual machines and networks, and what can be done with them. */
class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    /* folderFixed: the folder was set from outside, so it cannot be changed here. */
    explicit MainWindow(const mcf_vm_manager &manager, bool folderFixed = true, QWidget *parent = nullptr);
    ~MainWindow() override;

    /* Creates a VM as described, and starts it if asked. */
    void createVm(const mcf_vm &settings, unsigned diskGb, const QByteArray &password, bool start);
    void selectVm(const QString &name);
    /* Adds a network from a topology file, replacing a stopped one of that name. */
    void openNetwork(const QString &file);
    /* Adds a network, given the text of a topology file, and may open the editor. */
    void createNetwork(const QString &name, const QByteArray &topology, bool edit);
    /* Keeps VMs in another folder from now on. Returns what went wrong, if anything. */
    QString useFolder(const QString &folder);
    /* The same for a folder that the user chose, but offers to move everything there. */
    void offerFolder(const QString &chosen);
    /* Warns if the disk that holds the VMs is almost full. */
    void showSpace(qint64 freeMegabytes);

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    using Work = std::function<bool(mcf_vm_manager &)>;

    void makeActions();
    void fillToolbar();
    void refresh();
    void display(const QList<VmInfo> &now);
    void showInTester();
    void updateActions();
    void updateAdvice(const VmInfo *vm);
    /* Runs work on a VM or network in the background, with a note of what it is doing. The
     * name is a copy, because one from the list disappears when that is updated. */
    void run(QString name, const QString &doing, Work work, std::function<void()> then = {});
    const VmInfo *selected() const;
    QString stateText(const VmInfo &vm) const;

    void newVm(const QString &place = QString()); /* and which host it is for */
    void startVm(const QString &name) { startVms({name}); }
    void startVms(const QStringList &names); /* all at the same time */
    QStringList vmsFor(const NetInfo &net, VmAction action) const; /* its VMs that this can be done with */
    void shutDownAll();
    void shutDown(QString name);
    void askAgain();
    void powerOff(QString name);
    void editSettings(QString name);
    void ejectInstaller(QString name);
    void saveImage(QString name);
    void plugOrUnplug(QString name);
    void changeDisc(QString name);
    void changeDisc(QString name, const QString &file, bool anyway);
    /* Runs work that copies a USB drive, and shows how far it is. */
    void copyUsb(const QString &name, const QString &doing, bool canCancel,
                 std::function<void(mcf_vm_manager &, mcf_progress *)> work, std::function<void()> then);
    void unplug(QString name, mcf_usb_way way);
    void showUnplugged(const QString &name, std::shared_ptr<mcf_usb_result> result);
    void showSnapshots(const QString &name);
    void moveVm(QString name);
    void resetVm(QString name);
    void deleteVm(QString name);
    void doVm(VmAction action, const QString &name); /* one of these, if it is possible now */
    const VmInfo *findVm(const QString &name) const;
    VmView describe(const VmInfo &vm) const;
    void newNetwork();
    void chooseTopology();
    QString topologyFolder() const; /* where the file windows start */
    void fillRecent();
    void startNetwork(QString id, bool test = false, const QString &device = QString()); /* and open the window of a device */
    void stopNetwork();
    void deleteNetwork();
    void editNetwork();
    void exportTopology();
    QByteArray networkText(const QString &id) const;
    QString saveDesign(const QString &id, const Design &design, const Design &before);
    /* Opens the window of a device, and turns the network on first if it is off. */
    void testNetwork(const QString &device = QString(), std::optional<Tool> tool = std::nullopt);
    void changeLink(const QString &iface);
    void showCosts();
    void showEvents();
    void showMapMenu(const QString &device, const QPoint &at);
    void showLinkMenu(const QString &iface, const QPoint &at);
    void askNetwork(const QString &id, const QString &request); /* and shows what changed */
    void plugIn(QString network, QString iface, QString vm);
    QString placeText(const mcf_vm &vm) const;
    void checkComputer(bool quietly);
    void chooseFolder();
    void moveTo(const QString &folder);

    mcf_vm_manager manager;
    QList<VmInfo> vms;
    QList<NetInfo> networks;
    QMap<QString, QString> busy;         /* VM, or networkKey(), to what is being done */
    QMap<QString, qint64> shuttingDown;  /* VM to when it was asked */
    QSet<QString> lostDisks; /* VMs whose drive was unplugged while they ran. They cannot go on, even if it is back */
    QTimer timer, repeat;
    QString networkFolder;
    QString chooseNext; /* a network to select once it is listed */
    bool editNext = false; /* and to edit then */
    QString testNext; /* a network to test once it is on */
    QString testDevice; /* and the device to test, if one was chosen */
    bool reading = false;
    int changes = 0; /* counts every start and end of an entry in busy */

    QPointer<DeviceDialog> tester; /* stays open beside this window */
    QPointer<QDialog> costs; /* the same */
    EgressLive *costList; /* in that */
    QPointer<LinkDialog> linker; /* the same */
    QPointer<EventsDialog> timed; /* the same */
    QPointer<SnapshotDialog> snapshots; /* the same */
    QTabWidget *tabs;
    NetworkPage *networkPage;
    StatsPage *statsPage;
    LinkStats *linkStats;
    QToolBar *bar;
    QMenu *recentMenu;
    QStackedWidget *pages;
    QTableWidget *table;
    QLabel *title, *facts, *advice, *problems, *lowSpace, *where;
    QPushButton *installed;
    QAction *newAction, *startAction, *shutDownAction, *powerOffAction, *settingsAction,
            *ejectAction, *usbAction, *cdAction, *snapshotsAction, *imageAction, *moveAction, *resetAction, *deleteAction, *folderAction, *openAction, *newNetAction,
            *editNetAction, *exportNetAction, *eventsAction,
            *startNetAction, *startVmsAction, *shutDownVmsAction, *stopNetAction, *deleteNetAction;
};
