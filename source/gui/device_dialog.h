/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <atomic>
#include <functional>
#include <memory>

#include <QDialog>
#include <QTimer>

#include "gui/networks.h"
#include "gui/vms.h"

class FirewallPanel;
class HostPanel;
class RegionTable;
class ReplayPanel;
class TrafficPanel;
class QButtonGroup;
class QComboBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QStackedWidget;
class QTableWidget;
class QToolButton;

/* What can be done at a device. */
enum class Tool { Ping, Tcp, Trace, Routes, Arp, Macs, Traffic, Regions, Firewall, Replay };
QList<Tool> toolsOf(const mcf_device &d); /* none for a host, whose VM has its own */
QString toolText(Tool tool);
QIcon toolIcon(Tool tool);

/* A device in a network: pings and traceroutes from it and its tables, or the VM of a host. */
class DeviceDialog : public QDialog {
    Q_OBJECT
public:
    DeviceDialog(const mcf_vm_manager &manager, const NetInfo &net, QWidget *parent = nullptr);
    ~DeviceDialog() override;
    /* Shows this device, with the tool that was in use if it has that. */
    void choose(const QString &device);
    void choose(Tool tool);
    QString networkId() const { return net.id; }
    void loadMeasurements(const QString &folder); /* to replay them in this network */
    /* Brings it up to date. Returns 0 if it cannot be, because the network has changed. */
    bool display(const NetInfo &net, const QList<VmInfo> &vms, const QMap<QString, QString> &busy,
                 const std::function<VmView(const VmInfo &)> &describe);

signals:
    void startWanted(); /* the network */
    /* For the VM at a host interface, as in NetworkPage. */
    void vmChosen(const QString &iface, const QString &vm);
    void vmWanted(const QString &iface);
    void vmActionWanted(VmAction action, const QString &vm);
    void powerWanted(const QString &device, bool on);

private:
    struct TestPage {
        QWidget *page;
        QComboBox *to; /* with the names of devices, or addresses, as data */
        QComboBox *port; /* only for TCP */
        QPushButton *go;
        QPlainTextEdit *result;
    };
    TestPage makeTest(Tool tool);
    QWidget *makeTable();
    void showHost();
    void showDevice();
    void showTool();
    void test(const TestPage &with, Tool tool);
    /* Sends a request, and then calls 'done' with the answer, or with an error. */
    void ask(const QString &request, const std::function<void(const QStringList &, const QString &)> &done);
    /* The same for several, one after the other, until one goes wrong. */
    void askAll(const QStringList &requests, const std::function<void(const QStringList &, const QString &)> &done);
    void readTable();
    void fillTable(const QStringList &lines);
    void clearTable();
    bool routesByHand() const; /* whether this is a router whose routes can be changed */
    int chosenRoute() const;   /* a row of the table with a route that was set, or -1 */
    void showRouteButtons();
    void editRoute(int row);   /* or a new one if that is -1 */
    /* Changes routes or rules, and keeps them. */
    void changeAndKeep(const QStringList &requests, const std::function<void(const QString &error)> &done);
    void showRules(const QStringList &lines);
    QString name() const; /* of the device, or of the interface of a host */
    const mcf_device *current() const;
    bool hasTraffic(const mcf_device *d) const;
    int addressOwner(const QString &address) const; /* an interface, or -1 */
    int targetOwner(const QString &target) const;   /* the same, for the data of 'to' */

    mcf_vm_manager manager;
    NetInfo net;
    QList<VmInfo> vms;
    QMap<QString, QString> busy;
    std::function<VmView(const VmInfo &)> describe;
    QSharedPointer<const mcf_topology> topology;
    Tool tool = Tool::Ping;
    QComboBox *device;
    QLabel *picture;
    QWidget *tools;
    QButtonGroup *buttons;
    QStackedWidget *pages;
    TestPage ping, tcp, trace;
    QWidget *tablePage, *offNote; /* the note says that the network is off */
    HostPanel *hostPage;
    TrafficPanel *trafficPage;
    RegionTable *regionPage;
    FirewallPanel *firewallPage;
    ReplayPanel *replayPage;
    void readRegions();
    void showRegions(const QStringList &lines);
    QTableWidget *table;
    QLabel *about, *state;
    QString complaint; /* why the last change of a route did not work */
    QPushButton *clear, *turnOn, *power, *addRoute, *changeRoute, *dropRoute;
    QList<QStringList> shownRoutes; /* the network and next router of each row, or nothing if nobody has set it */
    QLabel *failed; /* says that the device is turned off */
    void showPower();
    QTimer timer; /* reads a table that changes */
    int asked = 0; /* counts what was chosen, to ignore answers that come too late */
    bool reading = false, picked = false; /* picked: the user has chosen a tool */
    std::shared_ptr<std::atomic<bool>> closed; /* outlives the dialog, for a test still running */
};
