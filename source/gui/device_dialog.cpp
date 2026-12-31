/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/device_dialog.h"

#include <QButtonGroup>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QStackedWidget>
#include <QTableWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtConcurrent>

#include "gui/drawing.h"
#include "gui/firewall_panel.h"
#include "gui/host_panel.h"
#include "gui/network_page.h"
#include "gui/cloud_catalog.h"
#include "gui/region_table.h"
#include "gui/replay_panel.h"
#include "gui/route_form.h"
#include "gui/traffic_panel.h"

enum { ToolIconSize = 48, DeviceIconSize = 40, ReadMs = 1000 };

QList<Tool> toolsOf(const mcf_device &d)
{
    if (d.type == MCF_HOST)
        return {};
    if (d.type == MCF_SWITCH || d.type == MCF_REGION)
        return {Tool::Macs};
    if (d.type == MCF_BACKBONE)
        return {Tool::Regions, Tool::Replay, Tool::Routes, Tool::Arp};
    if (d.type == MCF_TEST)
        return {Tool::Ping, Tool::Tcp, Tool::Trace, Tool::Traffic, Tool::Routes, Tool::Arp};
    return {Tool::Ping, Tool::Tcp, Tool::Trace, Tool::Routes, Tool::Firewall, Tool::Arp};
}

QString toolText(Tool tool)
{
    switch (tool) {
    case Tool::Ping: return DeviceDialog::tr("Ping");
    case Tool::Tcp: return DeviceDialog::tr("TCP ping");
    case Tool::Trace: return DeviceDialog::tr("Traceroute");
    case Tool::Routes: return DeviceDialog::tr("Routing table");
    case Tool::Arp: return DeviceDialog::tr("ARP table");
    case Tool::Macs: return DeviceDialog::tr("MAC address table");
    case Tool::Traffic: return DeviceDialog::tr("Traffic");
    case Tool::Regions: return DeviceDialog::tr("Regions");
    case Tool::Firewall: return DeviceDialog::tr("Firewall");
    case Tool::Replay: return DeviceDialog::tr("Replay");
    }
    return {};
}

static QString toolName(Tool tool)
{
    static const char *const names[] = {"ping", "tcp", "trace", "routes", "arp", "mac", "flows", "cloud", "firewall", "replay"};
    return names[int(tool)];
}

QIcon toolIcon(Tool tool) { return QIcon(QString(":/icons/%1.png").arg(toolName(tool))); }

static QString text(const char *s) { return QString::fromUtf8(s); }

/* With those that are off too, so that they replace what was there. */
static QStringList allSettings(QStringList settings)
{
    for (const char *off : {"delay=0ms", "jitter=0ms", "loss=0%", "bandwidth=unlimited", "mtu=1500"}) {
        const QString name = QString(off).section('=', 0, 0) + "=";
        if (std::none_of(settings.cbegin(), settings.cend(), [&](const QString &s) { return s.startsWith(name); }))
            settings.append(off);
    }
    return settings;
}

DeviceDialog::DeviceDialog(const mcf_vm_manager &m, const NetInfo &now, QWidget *parent)
    : QDialog(parent), manager(m), net(now), topology(now.topology),
      closed(std::make_shared<std::atomic<bool>>(false))
{
    picture = new QLabel;
    device = new QComboBox;
    device->setObjectName("device");
    device->setAccessibleName(tr("Device"));
    QFont big = device->font();
    big.setPointSizeF(big.pointSizeF() * 1.3);
    device->setFont(big);
    for (mcf_device_type type : {MCF_TEST, MCF_ROUTER, MCF_SWITCH, MCF_HOST, MCF_BACKBONE, MCF_REGION})
        for (int d = 0; d < topology->device_count; d++)
            if (const mcf_device &x = topology->devices[d]; x.type == type && type == MCF_HOST) {
                for (int i : hostIfaces(*topology)) /* each has its own VM */
                    if (topology->ifaces[i].device == d)
                        device->addItem(deviceIcon(type), hostTitle(*topology, i), ifaceName(*topology, i));
            } else if (x.type == type)
                device->addItem(deviceIcon(type), text(x.label[0] ? x.label : x.name), text(x.name));

    tools = new QWidget;
    auto *row = new QHBoxLayout(tools);
    row->setContentsMargins(0, 0, 0, 0);
    buttons = new QButtonGroup(this);
    for (Tool t : {Tool::Regions, Tool::Replay, Tool::Ping, Tool::Tcp, Tool::Trace, Tool::Traffic, Tool::Routes, Tool::Firewall, Tool::Arp, Tool::Macs}) {
        auto *b = new QToolButton;
        b->setObjectName(toolName(t));
        b->setText(toolText(t));
        b->setIcon(toolIcon(t));
        b->setIconSize(QSize(ToolIconSize, ToolIconSize));
        b->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
        b->setCheckable(true);
        b->setAutoRaise(true);
        b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        buttons->addButton(b, int(t));
        row->addWidget(b);
    }

    ping = makeTest(Tool::Ping);
    tcp = makeTest(Tool::Tcp);
    trace = makeTest(Tool::Trace);
    tablePage = makeTable();
    hostPage = new HostPanel;
    connect(hostPage, &HostPanel::vmChosen, this, [this](const QString &vm) { emit vmChosen(name(), vm); });
    connect(hostPage, &HostPanel::createWanted, this, [this] { emit vmWanted(name()); });
    connect(hostPage, &HostPanel::actionWanted, this, &DeviceDialog::vmActionWanted);
    trafficPage = new TrafficPanel;
    connect(trafficPage, &TrafficPanel::wanted, this, [this](const QString &request) {
        ask(request, [this](const QStringList &, const QString &error) {
            trafficPage->complain(error);
            reading = false;
            readTable();
        });
    });
    regionPage = new RegionTable(true);
    connect(regionPage, &RegionTable::cleared, this, [this] { ask("egress|clear", [this](const QStringList &, const QString &) { reading = false; readTable(); }); });
    connect(regionPage, &RegionTable::changed, this, [this](const RegionWay &way, const RegionWay &back) {
        QStringList requests;
        for (const RegionWay *w : {&way, &back})
            if (!w->from.isEmpty() && w->to != w->from && w->to != "internet") /* all settings, also those that are off now */
                requests.append(QStringList({"oneway", w->from, w->to, allSettings(w->settings).join('|')}).join('|'));
        if (way.price >= 0)
            requests.append(QString("egress|set|%1|%2|%3").arg(way.from, way.to).arg(way.price, 0, 'g', 10));
        askAll(requests, [this](const QStringList &, const QString &error) {
            reading = false;
            readTable();
            if (!error.isEmpty())
                regionPage->complain(error);
        });
    });
    connect(trafficPage, &TrafficPanel::momentsWanted, this, [this](const QString &stream, qint64 since) {
        ask(QString("traffic|window|%1|%2|%3").arg(name(), stream).arg(since), [this, stream](const QStringList &lines, const QString &error) {
            if (error.isEmpty())
                trafficPage->takeMoments(stream, lines);
        });
    });
    firewallPage = new FirewallPanel(true);
    const auto changeRules = [this](const QStringList &words) {
        changeAndKeep({"firewall|" + words.join('|')}, [this](const QString &error) { firewallPage->complain(error); });
    };
    connect(firewallPage, &FirewallPanel::added, this, [=, this](const QStringList &w) { changeRules(QStringList{"add", name(), "0"} + w); });
    connect(firewallPage, &FirewallPanel::changed, this, [=, this](int at, const QStringList &w) { changeRules(QStringList{"change", name(), QString::number(at)} + w); });
    connect(firewallPage, &FirewallPanel::removed, this, [=, this](int at) { changeRules({"remove", name(), QString::number(at)}); });
    connect(firewallPage, &FirewallPanel::moved, this, [=, this](int from, int to) { changeRules({"move", name(), QString::number(from), QString::number(to)}); });
    connect(firewallPage, &FirewallPanel::restChanged, this, [=, this](const QString &verdict) { changeRules({"otherwise", name(), verdict}); });
    replayPage = new ReplayPanel;
    connect(replayPage, &ReplayPanel::folderWanted, this, [this] {
        const QString before = QSettings().value("measurements").toString();
        const QString folder = QFileDialog::getExistingDirectory(this, tr("Choose the folder with the measurements"), before);
        if (!folder.isEmpty())
            loadMeasurements(folder);
    });
    connect(replayPage, &ReplayPanel::wanted, this, [this](const QString &request) {
        asked++; /* an answer on its way is from before */
        askAll({request, "replay"}, [this](const QStringList &lines, const QString &error) {
            reading = false;
            replayPage->complain(error);
            replayPage->take(lines.value(0));
        });
    });
    offNote = new QWidget;
    auto *off = new QHBoxLayout(offNote);
    off->setContentsMargins(0, 0, 0, 0);
    turnOn = new QPushButton(tr("Turn it &on"));
    turnOn->setObjectName("turnOn");
    turnOn->setAutoDefault(false);
    connect(turnOn, &QPushButton::clicked, this, &DeviceDialog::startWanted);
    off->addWidget(new QLabel(tr("The network is off.")));
    off->addWidget(turnOn);
    off->addStretch();
    offNote->setVisible(!net.running);
    pages = new QStackedWidget;
    for (QWidget *page : std::initializer_list<QWidget *>{ping.page, tcp.page, trace.page, tablePage, hostPage, trafficPage, regionPage, firewallPage, replayPage})
        pages->addWidget(page);

    auto *head = new QHBoxLayout;
    head->addWidget(picture);
    head->addWidget(device, 1);
    power = new QPushButton;
    power->setObjectName("power");
    power->setAutoDefault(false);
    connect(power, &QPushButton::clicked, this, [this] {
        power->setEnabled(false); /* until that is seen */
        emit powerWanted(name(), net.off.contains(name()));
    });
    head->addWidget(power);
    failed = new QLabel;
    failed->setObjectName("failed");
    failed->setWordWrap(true);
    failed->setStyleSheet("background: #fff3cd; color: #4d3800; padding: 4px;");
    auto *close = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(close, &QDialogButtonBox::rejected, this, &QDialog::reject);
    auto *layout = new QVBoxLayout(this);
    layout->addLayout(head);
    layout->addWidget(offNote);
    layout->addWidget(failed);
    layout->addWidget(tools);
    layout->addWidget(pages, 1);
    layout->addWidget(close);
    close->button(QDialogButtonBox::Close)->setAutoDefault(false);
    resize(820, 640);

    timer.setInterval(ReadMs);
    connect(&timer, &QTimer::timeout, this, &DeviceDialog::readTable);
    connect(device, &QComboBox::currentIndexChanged, this, &DeviceDialog::showDevice);
    connect(buttons, &QButtonGroup::idClicked, this, [this](int id) { choose(Tool(id)); });
    showDevice();
}

DeviceDialog::~DeviceDialog() { *closed = true; }

DeviceDialog::TestPage DeviceDialog::makeTest(Tool which)
{
    const bool way = which == Tool::Trace, connects = which == Tool::Tcp;
    const QString called = toolName(which);
    TestPage p{};
    const mcf_topology &t = *topology;
    p.page = new QWidget;
    p.to = new QComboBox;
    p.to->setObjectName(called + "To");
    p.to->setEditable(true);
    p.to->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    p.to->setInsertPolicy(QComboBox::NoInsert);
    for (int i = 0; i < t.iface_count; i++) {
        const mcf_iface &x = t.ifaces[i];
        const mcf_device &d = t.devices[x.device];
        if (d.type == MCF_HOST && !x.wildcard)
            p.to->addItem(deviceIcon(d.type), hostTitle(t, i), ifaceName(t, i));
        else if (x.address)
            p.to->addItem(deviceIcon(d.type), QString("%1 (%2)").arg(text(d.label), addressText(x.address)), addressText(x.address));
    }
    for (int i = 0; i < t.iface_count; i++) { /* the same with IPv6, where that is used */
        const mcf_iface &x = t.ifaces[i];
        const mcf_device &d = t.devices[x.device];
        const bool announced = std::any_of(t.ifaces, t.ifaces + t.iface_count, [&x](const mcf_iface &r) { return r.bits6 && r.lan == x.lan; });
        char ip[MCF_IP6_TEXT];
        mcf_ip6_format(ip, &x.address6);
        if (d.type == MCF_HOST && !x.wildcard && announced)
            p.to->addItem(deviceIcon(d.type), tr("%1 (its IPv6 address)").arg(hostTitle(t, i)), "ipv6:" + ifaceName(t, i));
        else if (x.bits6)
            p.to->addItem(deviceIcon(d.type), QString("%1 (%2)").arg(text(d.label), QString(ip)), QString(ip));
    }
    p.go = new QPushButton(way ? tr("&Trace the way") : connects ? tr("TCP &ping") : tr("&Ping"));
    p.go->setObjectName(called + "Go");
    p.go->setToolTip(way ? tr("Show every router on the way") :
                     connects ? tr("Measure four times how long the port takes to answer") : tr("Ask it to answer, four times"));
    p.result = new QPlainTextEdit;
    p.result->setObjectName(called + "Result");
    p.result->setAccessibleName(tr("Result"));
    p.result->setReadOnly(true);
    p.result->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    p.result->setPlaceholderText(way ? tr("Choose a device, then press Trace the way.") :
                                 connects ? tr("Choose a device and a port, then press TCP ping.") : tr("Choose a device, then press Ping."));

    auto *form = new QFormLayout;
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    form->addRow(tr("T&o, or an address:"), p.to);
    if (connects) {
        p.port = new QComboBox;
        p.port->setObjectName("tcpPort");
        p.port->setEditable(true);
        p.port->setInsertPolicy(QComboBox::NoInsert);
        p.port->addItems({"22 (SSH)", "80 (HTTP)", "443 (HTTPS)", "5201 (iperf3)"});
        p.port->setCurrentIndex(p.port->findText(QString("%1 ").arg(int(MCF_USUAL_PORT)), Qt::MatchStartsWith));
        p.port->setToolTip(tr("Choose a port, or type its number. A program must listen there."));
        form->addRow(tr("Po&rt:"), p.port);
    }
    auto *row = new QHBoxLayout;
    row->addLayout(form, 1);
    row->addWidget(p.go);
    auto *layout = new QVBoxLayout(p.page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addLayout(row);
    layout->addWidget(p.result, 1);
    connect(p.go, &QPushButton::clicked, this, [this, p, which] { test(p, which); });
    return p;
}

QWidget *DeviceDialog::makeTable()
{
    auto *page = new QWidget;
    about = new QLabel;
    about->setObjectName("about");
    about->setWordWrap(true);
    table = new QTableWidget;
    table->setObjectName("table");
    table->setEditTriggers(QTableWidget::NoEditTriggers);
    table->setSelectionBehavior(QTableWidget::SelectRows);
    table->setSelectionMode(QTableWidget::SingleSelection);
    table->setAlternatingRowColors(true);
    table->verticalHeader()->hide();
    table->horizontalHeader()->setHighlightSections(false);
    state = new QLabel;
    state->setObjectName("state");
    state->setWordWrap(true);
    clear = new QPushButton(tr("&Clear"));
    clear->setObjectName("clear");
    clear->setAutoDefault(false);
    clear->setToolTip(tr("Empty the table, to watch it fill again"));
    connect(clear, &QPushButton::clicked, this, &DeviceDialog::clearTable);
    auto *row = new QHBoxLayout;
    const auto button = [this](const QString &text, const char *name, auto then) {
        auto *b = new QPushButton(text);
        b->setObjectName(name);
        b->setAutoDefault(false);
        connect(b, &QPushButton::clicked, this, then);
        return b;
    };
    addRoute = button(tr("&Add a route..."), "addRoute", [this] { editRoute(-1); });
    changeRoute = button(tr("C&hange..."), "changeRoute", [this] { editRoute(chosenRoute()); });
    dropRoute = button(tr("Re&move"), "dropRoute", [this] {
        if (const int r = chosenRoute(); r >= 0)
            changeAndKeep({QStringList({"route", "remove", name(), shownRoutes[r][0]}).join('|')}, [this](const QString &error) { complaint = error; });
    });
    connect(table, &QTableWidget::itemSelectionChanged, this, &DeviceDialog::showRouteButtons);
    connect(table, &QTableWidget::cellDoubleClicked, this, [this] {
        if (chosenRoute() >= 0)
            editRoute(chosenRoute());
    });
    row->addWidget(state, 1);
    for (QPushButton *b : {addRoute, changeRoute, dropRoute})
        row->addWidget(b);
    row->addWidget(clear);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(about);
    layout->addWidget(table, 1);
    layout->addLayout(row);
    return page;
}

/* Whether a test host sends something, or another one sends to it. */
bool DeviceDialog::hasTraffic(const mcf_device *d) const
{
    const mcf_topology &t = *topology;
    const bool forwards = std::any_of(t.forwards, t.forwards + t.forward_count, [&](const mcf_forward &w) { return &t.devices[w.device] == d; });
    return forwards || std::any_of(t.streams, t.streams + t.stream_count, [&](const mcf_flow &flow) {
        const int to = targetOwner(text(flow.to));
        return &t.devices[flow.device] == d || (to >= 0 && &t.devices[t.ifaces[to].device] == d);
    });
}

QString DeviceDialog::name() const { return device->currentData().toString(); }

const mcf_device *DeviceDialog::current() const
{
    for (int d = 0; d < topology->device_count; d++)
        if (name() == text(topology->devices[d].name))
            return &topology->devices[d];
    for (int i : hostIfaces(*topology))
        if (name() == ifaceName(*topology, i))
            return &topology->devices[topology->ifaces[i].device];
    return nullptr;
}

void DeviceDialog::choose(const QString &wanted)
{
    int i = device->findData(wanted);
    for (int k = 0; i < 0 && k < device->count(); k++) /* a host is listed by its interface */
        if (device->itemData(k).toString().section('.', 0, -2) == wanted)
            i = k;
    if (i >= 0)
        device->setCurrentIndex(i);
}

bool DeviceDialog::display(const NetInfo &now, const QList<VmInfo> &machines, const QMap<QString, QString> &doing,
                           const std::function<VmView(const VmInfo &)> &how)
{
    if (now.topology != topology)
        return false;
    bool turned = now.running != net.running;
    net = now;
    vms = machines;
    busy = doing;
    describe = how;
    offNote->setVisible(!net.running);
    turnOn->setEnabled(!busy.contains(networkKey(net.id)));
    showPower();
    if (const mcf_device *d = current(); d && d->type == MCF_HOST)
        showHost();
    else if (turned) /* read its tables again */
        showTool();
    return true;
}

void DeviceDialog::showPower()
{
    const mcf_device *d = current();
    const bool off = net.off.contains(name());
    const QString title = device->currentText();
    power->setVisible(net.running && d && d->type != MCF_HOST);
    power->setEnabled(true);
    power->setText(off ? tr("Turn on") : tr("Turn off"));
    power->setToolTip(off ? QString() : tr("See what happens to the network when this fails"));
    failed->setVisible(net.running && off);
    failed->setText(tr("<b>%1 is turned off.</b> Nothing passes. Press Turn on to repair it.").arg(title.toHtmlEscaped()));
}

void DeviceDialog::showHost()
{
    pages->setCurrentWidget(hostPage);
    if (describe)
        hostPage->display(net, name(), vms, busy, describe);
}

void DeviceDialog::choose(Tool wanted)
{
    const mcf_device *d = current();
    picked = true;
    if (d && toolsOf(*d).contains(wanted))
        tool = wanted;
    showTool();
}

void DeviceDialog::showDevice()
{
    const mcf_device *d = current();
    if (!d)
        return;
    setWindowTitle(tr("%1 in %2").arg(device->currentText(), net.id));
    QIcon icon = deviceIcon(d->type);
    picture->setPixmap(icon.pixmap(DeviceIconSize, DeviceIconSize));
    picture->setVisible(!icon.isNull());
    showPower();
    const QList<Tool> has = toolsOf(*d);
    tools->setVisible(!has.isEmpty());
    for (QAbstractButton *b : buttons->buttons())
        b->setVisible(has.contains(Tool(buttons->id(b))));
    if (!has.isEmpty() && (!picked || !has.contains(tool)))
        tool = has.contains(Tool::Traffic) && hasTraffic(d) ? Tool::Traffic : has[0];
    /* Results are from the device before, and it is of little use to ping itself. */
    for (const TestPage &p : {ping, tcp, trace}) {
        p.result->clear();
        if (d->type != MCF_TEST && d->type != MCF_ROUTER)
            continue;
        int chosen = p.to->findText(p.to->currentText());
        QString to = p.to->itemData(chosen).toString();
        bool itself = chosen >= 0 && targetOwner(to) >= 0 && topology->devices[topology->ifaces[targetOwner(to)].device].name == name();
        if (!itself && p.to->property("chosen").toBool())
            continue;
        p.to->setProperty("chosen", true);
        /* Another test host if there is one; or a virtual machine, as only those have open ports. */
        const mcf_device_type best = p.port ? MCF_HOST : MCF_TEST;
        for (int pass = 0; pass < 2; pass++)
            for (int i = 0; i < p.to->count(); i++) {
                int owner = targetOwner(p.to->itemData(i).toString());
                const mcf_device *x = owner < 0 ? nullptr : &topology->devices[topology->ifaces[owner].device];
                if (x != d && (pass || (x && x->type == best))) {
                    p.to->setCurrentIndex(i);
                    pass = 2;
                    break;
                }
            }
    }
    showTool();
}

void DeviceDialog::showTool()
{
    const mcf_device *d = current();
    if (!d)
        return;
    asked++;
    reading = false;
    timer.stop();
    if (toolsOf(*d).isEmpty()) {
        showHost();
        return;
    }
    buttons->button(int(tool))->setChecked(true);
    if (tool == Tool::Ping || tool == Tool::Tcp || tool == Tool::Trace) {
        const TestPage &p = tool == Tool::Ping ? ping : tool == Tool::Tcp ? tcp : trace;
        pages->setCurrentWidget(p.page);
        p.go->setDefault(true);
        return;
    }
    if (tool == Tool::Regions) {
        pages->setCurrentWidget(regionPage);
        regionPage->setUsable(net.running);
        showRegions({});
        if (net.running) {
            timer.start();
            readTable();
        }
        return;
    }
    if (tool == Tool::Replay) {
        replayPage->setUsable(net.running);
        pages->setCurrentWidget(replayPage);
        if (net.running) {
            timer.start();
            readTable();
        }
        return;
    }
    if (tool == Tool::Traffic) {
        trafficPage->display(net, name());
        pages->setCurrentWidget(trafficPage);
        if (net.running) {
            timer.start();
            readTable();
        }
        return;
    }
    if (tool == Tool::Firewall) {
        firewallPage->complain(QString());
        firewallPage->setUsable(net.running);
        firewallPage->display(topology, {}, {{"allow"}});
        pages->setCurrentWidget(firewallPage);
        if (net.running) {
            timer.start();
            readTable();
        }
        return;
    }
    table->clear();
    table->setRowCount(0);
    table->setColumnCount(0);
    state->clear();
    shownRoutes.clear();
    complaint.clear();
    clear->setVisible(tool != Tool::Routes);
    for (QPushButton *b : {addRoute, changeRoute, dropRoute})
        b->setVisible(routesByHand());
    showRouteButtons();
    about->setText(routesByHand() ? tr("Where this router sends packets for each network. Add a route for every network that it is not linked to.") :
                   tool == Tool::Routes ? tr("Where this device sends packets for each network.") :
                   tool == Tool::Arp ? tr("The MAC address for each IP address nearby. Ping something to add to it.") :
                                       tr("Which MAC address is at each port. The switch learns this from passing traffic."));
    pages->setCurrentWidget(tablePage);
    timer.start();
    readTable();
}

/* --- Routes that are set by hand --------------------------------------------------- */

bool DeviceDialog::routesByHand() const
{
    const mcf_device *d = current();
    return tool == Tool::Routes && d && d->type == MCF_ROUTER && topology->routing == MCF_MANUAL;
}

int DeviceDialog::chosenRoute() const
{
    const int row = table->selectedItems().isEmpty() ? -1 : table->currentRow();
    return routesByHand() && row >= 0 && row < shownRoutes.size() && !shownRoutes[row].isEmpty() ? row : -1;
}

void DeviceDialog::showRouteButtons()
{
    addRoute->setEnabled(net.running);
    changeRoute->setEnabled(net.running && chosenRoute() >= 0);
    dropRoute->setEnabled(net.running && chosenRoute() >= 0);
}

void DeviceDialog::editRoute(int row)
{
    const QString router = name();
    QStringList words = shownRoutes.value(row), taken;
    const QString before = words.value(0);
    for (int i = 0; i < shownRoutes.size(); i++)
        if (i != row && !shownRoutes[i].isEmpty())
            taken.append(shownRoutes[i][0]);
    const QSharedPointer<const mcf_topology> t = topology;
    const QPointer<DeviceDialog> self(this);
    if (!askRoute(this, *t, router, taken, &words) || !self || router != name())
        return;
    QStringList requests{QStringList({"route", "add", router, words[0], words[1]}).join('|')};
    if (!before.isEmpty() && before != words[0])
        requests.append(QStringList({"route", "remove", router, before}).join('|'));
    changeAndKeep(requests, [this](const QString &error) { complaint = error; });
}

static const char *const keepChanges = "KEEP"; /* not a request, but what follows them */

void DeviceDialog::changeAndKeep(const QStringList &requests, const std::function<void(const QString &)> &done)
{
    asked++; /* an answer on its way is from before */
    reading = true;
    complaint.clear();
    askAll(requests + QStringList(keepChanges), [this, done](const QStringList &, const QString &error) {
        reading = false;
        done(error);
        readTable();
    });
}

/* --- Replay ----------------------------------------------------------------------- */

void DeviceDialog::loadMeasurements(const QString &folder)
{
    using Result = QPair<mcf_measurements, QString>;
    QSettings().setValue("measurements", folder);
    replayPage->loading();
    auto *watcher = new QFutureWatcher<Result>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
        watcher->deleteLater();
        replayPage->loaded(watcher->result().first, watcher->result().second);
        if (tool == Tool::Replay)
            readTable();
    });
    watcher->setFuture(QtConcurrent::run([m = manager, id = net.id, folder]() mutable {
        mcf_measurements found{};
        const bool ok = mcf_measurements_load(&m, id.toUtf8().constData(), folder.toUtf8().constData(), &found);
        return Result(found, ok ? QString() : QString::fromUtf8(m.message));
    }));
}

/* --- Firewall ------------------------------------------------------------------- */

void DeviceDialog::showRules(const QStringList &lines)
{
    QList<FirewallRule> rules;
    FirewallRule rest{{"allow"}};
    for (const QString &line : lines) {
        const QStringList p = line.split('|');
        if (p[0] == "rule" && p.size() == 7)
            rules.append(FirewallRule{p.mid(2, 4), p[6].toDouble()});
        if (p[0] == "otherwise" && p.size() == 3)
            rest = {{p[1]}, p[2].toDouble()};
    }
    firewallPage->display(topology, rules, rest);
}

int DeviceDialog::addressOwner(const QString &address) const
{
    for (int i = 0; i < topology->iface_count; i++)
        if (topology->ifaces[i].address && addressText(topology->ifaces[i].address) == address)
            return i;
    mcf_ip6 ip;
    if (mcf_ip6_read(address.toLatin1().constData(), &ip))
        for (int i = 0; i < topology->iface_count; i++)
            if (topology->ifaces[i].bits6 && mcf_ip6_same(&topology->ifaces[i].address6, &ip))
                return i;
    return -1;
}

int DeviceDialog::targetOwner(const QString &target) const
{
    int i = addressOwner(target);
    return i >= 0 ? i : mcf_topology_find(topology.data(), (target.startsWith("ipv6:") ? target.mid(5) : target).toUtf8().constData());
}

static void keepLine(void *context, char *line) { static_cast<QStringList *>(context)->append(QString::fromUtf8(line)); }

void DeviceDialog::ask(const QString &request, const std::function<void(const QStringList &, const QString &)> &done) { askAll({request}, done); }

void DeviceDialog::askAll(const QStringList &requests, const std::function<void(const QStringList &, const QString &)> &done)
{
    struct Answer {
        QStringList lines;
        QString error;
    };
    auto *watcher = new QFutureWatcher<Answer>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, done, id = asked] {
        watcher->deleteLater();
        if (id == asked)
            done(watcher->result().lines, watcher->result().error);
    });
    watcher->setFuture(QtConcurrent::run([m = manager, id = net.id, requests]() mutable {
        Answer a;
        for (const QString &request : requests)
            if (a.error.isEmpty() && request == keepChanges) {
                if (!mcf_lab_keep(&m, id.toUtf8().constData()))
                    a.error = QString::fromUtf8(m.message);
            } else if (a.error.isEmpty() && !mcf_lab_request(&m, id.toUtf8().constData(), request.toUtf8().constData(), keepLine, &a.lines))
                a.error = QString::fromUtf8(m.message);
        return a;
    }));
}

void DeviceDialog::readTable()
{
    if (reading) /* the one before has not been answered yet */
        return;
    reading = true;
    if (tool == Tool::Regions) {
        readRegions();
        return;
    }
    if (tool == Tool::Replay) {
        ask("replay", [this](const QStringList &lines, const QString &error) {
            reading = false;
            if (error.isEmpty())
                replayPage->take(lines.value(0));
            else
                replayPage->complain(error);
        });
        return;
    }
    if (tool == Tool::Traffic) {
        ask("traffic", [this](const QStringList &lines, const QString &error) {
            reading = false;
            trafficPage->take(lines, error);
        });
        return;
    }
    if (tool == Tool::Firewall) {
        ask("firewall|show|" + name(), [this](const QStringList &lines, const QString &error) {
            reading = false;
            if (error.isEmpty())
                showRules(lines);
            else
                firewallPage->complain(error);
        });
        return;
    }
    QString what = tool == Tool::Routes ? "routes" : tool == Tool::Arp ? "arp" : "macs";
    ask(what + "|" + name(), [this](const QStringList &lines, const QString &error) {
        reading = false;
        clear->setEnabled(error.isEmpty());
        if (error.isEmpty())
            fillTable(lines);
        else
            state->setText(error);
    });
}

void DeviceDialog::readRegions()
{
    askAll({"links", "egress"}, [this](const QStringList &lines, const QString &error) {
        reading = false;
        if (error.isEmpty())
            showRegions(lines);
        else
            regionPage->complain(error);
    });
}

/* The ways between the regions of this cloud, as in the topology, and as they are now if that is known. */
void DeviceDialog::showRegions(const QStringList &lines)
{
    const mcf_topology &t = *topology;
    QList<RegionWay> ways;
    QMap<QString, int> at;
    const auto region = [&t](int i) { return QString::fromUtf8(t.devices[t.ifaces[mcf_topology_peer(&t, i)].device].name); };
    for (int a = 0; a < t.iface_count; a++)
        for (int b = 0; name() == text(t.devices[t.ifaces[a].device].name) && b <= t.iface_count; b++) {
            if (b < t.iface_count && t.ifaces[b].device != t.ifaces[a].device)
                continue;
            const mcf_region_path &path = b < t.iface_count ? t.paths[t.ifaces[a].region][t.ifaces[b].region] : t.internet[t.ifaces[a].region];
            RegionWay w;
            w.from = region(a);
            w.to = b < t.iface_count ? region(b) : QString("internet");
            w.settings = a == b || b == t.iface_count ? QStringList() : settingsText(path.settings);
            w.price = path.has_price ? path.price : -1;
            at[w.from + "|" + w.to] = int(ways.size());
            ways.append(w);
        }
    for (const QString &line : lines) {
        const QStringList f = line.split('|');
        const int i = at.value(f.value(1) + "|" + f.value(2), -1);
        if (i < 0)
            continue;
        if (f[0] == "path" && f.size() > 7) {
            ways[i].settings = f[3] == "down" ? QStringList("down") : f[3].contains('=') ? f[3].split(' ') : QStringList();
            ways[i].bytes = f[7].toDouble();
        } else if (f[0] == "region" && f.size() == 6) {
            ways[i].price = f[3].toDouble();
            ways[i].bytes = f[4].toDouble();
            ways[i].cost = f[5].toDouble();
        }
    }
    regionPage->display(ways, text(t.currency));
}

void DeviceDialog::clearTable()
{
    asked++; /* an answer on its way is from before */
    reading = true;
    ask("forget|" + name(), [this](const QStringList &, const QString &error) {
        reading = false;
        if (error.isEmpty())
            readTable();
        else
            state->setText(error);
    });
}

static QString ageText(int seconds)
{
    return seconds < 60 ? DeviceDialog::tr("%1 s ago").arg(seconds) :
                          DeviceDialog::tr("%1 min ago").arg(seconds / 60);
}

void DeviceDialog::fillTable(const QStringList &lines)
{
    QStringList titles;
    QList<QStringList> rows;
    QList<int> owners; /* the interface that each row leads to, or -1 */
    const QList<QStringList> before = std::exchange(shownRoutes, {});
    const bool vlans = tool == Tool::Macs && lines.value(0) == "table|vlan";
    QString by = tool == Tool::Routes ? lines.value(0).section('|', 1) : QString();
    if (tool == Tool::Routes) {
        titles = {tr("Network"), tr("Next hop"), tr("Interface"), tr("Hop count")};
        if (by == "latency")
            titles.append(tr("Latency"));
        if (by == "throughput")
            titles.append(tr("Throughput"));
        if (by == "manual")
            titles[3] = tr("Set by");
    } else if (tool == Tool::Arp) {
        titles = {tr("IP address"), tr("MAC address"), tr("Device"), tr("Interface"), tr("Last heard")};
    } else {
        titles = {tr("Port"), tr("MAC address"), tr("Device"), tr("Last heard")};
        if (vlans)
            titles.insert(1, tr("VLAN"));
    }
    for (const QString &line : lines) {
        const QStringList p = line.split('|');
        if (p.size() != 6)
            continue;
        if (tool == Tool::Routes) {
            int owner = addressOwner(p[2]);
            QString via = p[2] == "direct" ? tr("(directly connected)") : p[2] == "internet" ? tr("(the internet)") :
                          owner < 0 ? p[2] : QString("%1 (%2)").arg(p[2], text(topology->devices[topology->ifaces[owner].device].label));
            QString to = p[1] == "0.0.0.0/0" ? tr("0.0.0.0/0 (everything else)") : p[1] == "::/0" ? tr("::/0 (everything else)") : p[1];
            const bool set = p[5] == "manual" || p[5] == "unusable";
            shownRoutes.append(set ? QStringList{p[1] == "0.0.0.0/0" ? QString("default") : p[1], p[2]} : QStringList());
            if (by == "manual")
                rows.append({to, via, p[3], p[5] == "unusable" ? tr("You, but it is cut off") : set ? tr("You") : tr("Automatic")});
            else
                rows.append(titles.size() == 5 ? QStringList{to, via, p[3], p[4], p[5]} : QStringList{to, via, p[3], p[4]});
            owners.append(owner);
            continue;
        }
        QByteArray named = p[5].toUtf8();
        int owner = p[5] == "-" ? -1 : mcf_topology_find(topology.data(), named.constData());
        QString who = owner < 0 ? tr("(unknown)") : text(topology->devices[topology->ifaces[owner].device].label);
        if (p[2] == "-")
            rows.append({p[1], tr("(asking...)"), "", p[3], ""});
        else if (tool == Tool::Arp)
            rows.append({p[1], p[2], who, p[3], ageText(p[4].toInt())});
        else
            rows.append(vlans ? QStringList{p[3], p[1], p[2], who, ageText(p[4].toInt())} : QStringList{p[3], p[2], who, ageText(p[4].toInt())});
        owners.append(owner);
    }

    table->setColumnCount(int(titles.size()));
    table->setHorizontalHeaderLabels(titles);
    table->setRowCount(int(rows.size()));
    int iconAt = tool == Tool::Routes ? 1 : vlans ? 3 : 2;
    for (int r = 0; r < rows.size(); r++)
        for (int c = 0; c < titles.size(); c++) {
            QTableWidgetItem *item = table->item(r, c);
            if (!item)
                table->setItem(r, c, item = new QTableWidgetItem);
            if (item->text() != rows[r][c])
                item->setText(rows[r][c]);
            if (c == iconAt)
                item->setIcon(owners[r] < 0 ? QIcon() : deviceIcon(topology->devices[topology->ifaces[owners[r]].device].type));
        }
    for (int c = 0; c < titles.size(); c++)
        table->horizontalHeader()->setSectionResizeMode(c, c == iconAt ? QHeaderView::Stretch : QHeaderView::ResizeToContents);
    if (shownRoutes != before) /* another one may be in the chosen row */
        table->clearSelection();
    showRouteButtons();
    state->setText(tool == Tool::Routes && !complaint.isEmpty() ? complaint :
                   tool == Tool::Routes ? (by == "manual" ? tr("Routes are set by hand in this network. They are kept when it is turned off.") :
                                           by == "latency" ? tr("This network chooses the way with the lowest latency.") :
                                           by == "throughput" ? tr("This network chooses the way with the highest throughput.") :
                                                                tr("This network chooses the way with the lowest hop count.")) :
                   !rows.isEmpty() ? QString() :
                   tool == Tool::Arp ? tr("Empty. Ping something from here, then look again.") :
                                       tr("Empty. Ping from a device linked to this switch, then look again."));
}

struct Lines {
    QPromise<QString> *promise;
    std::shared_ptr<std::atomic<bool>> closed;
};

static int addLine(void *context, const char *line)
{
    auto *lines = static_cast<Lines *>(context);
    lines->promise->addResult(QString::fromUtf8(line));
    return !*lines->closed;
}

void DeviceDialog::test(const TestPage &p, Tool which)
{
    int chosen = p.to->findText(p.to->currentText());
    QString target = chosen >= 0 ? p.to->itemData(chosen).toString() : p.to->currentText().trimmed();
    QString source = name();
    p.result->clear();
    int port = 0;
    if (p.port) {
        bool ok = false;
        port = p.port->currentText().section(' ', 0, 0, QString::SectionSkipEmpty).toInt(&ok);
        if (!ok || port < 1 || port > 65535) {
            p.result->setPlainText(tr("The port must be a number from 1 to 65535, such as 22."));
            return;
        }
    }
    for (QPushButton *go : {ping.go, tcp.go, trace.go})
        go->setEnabled(false);
    auto *watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcherBase::resultReadyAt, this, [this, watcher, source, result = p.result](int i) {
        if (name() == source) /* another may have been chosen meanwhile */
            result->appendPlainText(watcher->resultAt(i));
    });
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
        watcher->deleteLater();
        for (QPushButton *go : {ping.go, tcp.go, trace.go})
            go->setEnabled(true);
    });
    const mcf_lab_tool how = which == Tool::Trace ? MCF_TRACE : which == Tool::Tcp ? MCF_TCP_PING : MCF_PING;
    watcher->setFuture(QtConcurrent::run([m = manager, id = net.id, source, target, how, port, stop = closed]
                                         (QPromise<QString> &promise) mutable {
        Lines lines{&promise, stop};
        if (!mcf_lab_test(&m, id.toUtf8().constData(), source.toUtf8().constData(), target.toUtf8().constData(),
                          how, port, addLine, &lines))
            promise.addResult(QString::fromUtf8(m.message));
    }));
}
