/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Uses the windows as a person would, without showing them. VMs are created
 * with the real qemu-img, but are not started. With a folder as argument, it
 * also saves pictures of the windows there. After it, the names of tests can
 * follow, to run only those: "network" needs "newVmForm" before it. */
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDoubleSpinBox>
#include <QDateTimeEdit>
#include <QDir>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QRadioButton>
#include <QSettings>
#include <QSpinBox>
#include <QSlider>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimeZone>
#include <QToolTip>
#include <QToolButton>
#include <QProgressDialog>
#include <QTemporaryDir>
#include <QtTest>

#include "gui/cloud_catalog.h"
#include "gui/device_dialog.h"
#include "gui/event_form.h"
#include "gui/events_panel.h"
#include "gui/firewall_panel.h"
#include "gui/link_dialog.h"
#include "gui/main_window.h"
#include "gui/network_editor.h"
#include "gui/network_map.h"
#include "gui/network_page.h"
#include "gui/new_network_dialog.h"
#include "gui/new_vm_dialog.h"
#include "gui/cd_dialog.h"
#include "gui/usb_dialog.h"
#include "gui/route_form.h"

extern "C" {
#include "core/move.h"
#include "platform/net.h"
}

static QString pictures;

static void picture(QWidget &w, const char *name)
{
    if (!pictures.isEmpty())
        QVERIFY(w.grab().save(pictures + "/" + name + ".png"));
}

/* Presses a button in the next message box, and returns what it said. */
static void answer(QMessageBox::StandardButton button, QString *said)
{
    auto *timer = new QTimer(qApp);
    QObject::connect(timer, &QTimer::timeout, [=] {
        for (QWidget *w : QApplication::topLevelWidgets())
            if (auto *box = qobject_cast<QMessageBox *>(w); box && box->isVisible()) {
                *said = box->text();
                timer->stop();
                timer->deleteLater();
                if (!box->button(button))
                    qFatal("unexpected message: %s", qPrintable(*said));
                box->button(button)->click();
                return;
            }
    });
    timer->start(20);
}

/* The same for two that come after each other. */
static void answerBoth(QMessageBox::StandardButton first, QMessageBox::StandardButton second, QString *said, QString *then)
{
    said->clear();
    answer(first, said);
    auto *timer = new QTimer(qApp);
    QObject::connect(timer, &QTimer::timeout, [=] {
        if (said->isEmpty())
            return;
        timer->stop();
        timer->deleteLater();
        answer(second, then);
    });
    timer->start(10);
}

class TestGui : public QObject {
    Q_OBJECT
    QTemporaryDir home;
    mcf_vm_manager manager;
    QString iso;

    template <typename T> T *find(QWidget &w, const char *name)
    {
        T *found = w.findChild<T *>(name);
        if (!found)
            qFatal("there is no %s", name);
        return found;
    }

    /* Answers the next form of this name; 'fill' changes it first. */
    void form(const char *name, std::function<void(QDialog &)> fill)
    {
        auto *timer = new QTimer(qApp);
        connect(timer, &QTimer::timeout, this, [=] {
            auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!d || d->objectName() != name)
                return;
            timer->stop();
            timer->deleteLater();
            fill(*d);
            QTest::mouseClick(find<QPushButton>(*d, "flowOk"), Qt::LeftButton);
        });
        timer->start(50);
    }

private slots:
    void initTestCase()
    {
        QSettings().clear(); /* an earlier test may have failed */
        QVERIFY(home.isValid() && mcf_net_start());
        QVERIFY2(mcf_vm_manager_open(&manager, home.path().toUtf8().constData()), manager.message);
        if (!manager.qemu[0] || !manager.qemu_img[0])
            QSKIP("QEMU is not installed");
        iso = home.filePath("ubuntu-server.iso");
        QFile file(iso);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write("not a real installer") > 0);
    }

    void newVmForm()
    {
        NewVmDialog d(manager, {"taken"}, {{"lan, as Server", "lan/server.int1", false}});
        auto *note = find<QLabel>(d, "nameNote");
        auto *use = find<QPushButton>(d, "useName");
        auto *name = find<QLineEdit>(d, "name");
        auto *installer = find<QLineEdit>(d, "installer");
        auto *create = find<QPushButton>(d, "create");
        auto *message = find<QLabel>(d, "message");
        auto *memory = find<QDoubleSpinBox>(d, "memory");
        QVERIFY(!create->isEnabled() && message->text().contains("name"));
        QVERIFY(name->styleSheet().isEmpty() && note->text().isEmpty()); /* not red before anything is typed */
        QTest::keyClicks(name, "My Server");
        QVERIFY(!create->isEnabled() && message->text().contains("red") && name->styleSheet().contains("color"));
        QCOMPARE(note->text(), "No capital letters. No spaces.");
        d.show();
        picture(d, "new-red");
        QCOMPARE(use->text(), "Use my-server");
        QTest::mouseClick(use, Qt::LeftButton);
        QVERIFY(name->text() == "my-server" && name->styleSheet().isEmpty() && !use->isVisible());
        for (auto [bad, good] : {std::pair("web_1", "web-1"), {"-a-", "a"}, {"con", "con-2"}, {"taken", "taken-2"},
                                 {"Taken", "taken-2"}, {"\u00e9", ""}, {"a", nullptr}}) {
            name->setText(QString::fromUtf8(bad));
            QVERIFY(note->text().isEmpty() == !good && use->isVisible() == (good && *good));
            if (good && *good)
                QCOMPARE(use->text(), QString("Use %1").arg(good));
        }
        name->clear();
        QTest::keyClicks(name, "server1");
        QVERIFY(!create->isEnabled() && message->text().contains("ISO"));
        QTest::keyClicks(installer, "no-such-file.iso");
        QVERIFY(!create->isEnabled() && message->text().contains("no such file") && !installer->styleSheet().isEmpty());
        QCOMPARE(memory->value(), 4.0);
        d.setInstaller(iso);
        QVERIFY(create->isEnabled() && message->text().isEmpty() && installer->styleSheet().isEmpty());
        QCOMPARE(memory->value(), 2.0); /* a server needs less */
        mcf_vm vm = d.settings();
        QCOMPARE(QString(vm.name), "server1");
        QCOMPARE(QString(vm.net), "");
        find<QComboBox>(d, "network")->setCurrentIndex(1);
        QCOMPARE(QString(d.settings().net), "lan/server.int1");
        QVERIFY(find<QLabel>(d, "networkNote")->text().contains("no internet"));
        QCOMPARE(QString(vm.iso), iso);
        QCOMPARE(vm.memory, 2048u);
        QCOMPARE(vm.cpus, 2u);
        QCOMPARE(d.diskGb(), 25u);
        QVERIFY(d.startNow() && d.password().isEmpty() && !vm.base[0]);
        d.show();
        picture(d, "new");
        QVERIFY(create->isDefault()); /* Enter creates it, rather than cancelling */
    }

    void newNetworkForm()
    {
        NewNetworkDialog d(manager, {"taken"});
        d.show();
        auto *name = find<QLineEdit>(d, "name");
        auto *address = find<QLineEdit>(d, "address");
        auto *dhcp = find<QCheckBox>(d, "dhcp");
        auto *hosts = find<QTableWidget>(d, "newHosts");
        auto *create = find<QPushButton>(d, "create");
        auto *message = find<QLabel>(d, "message");
        auto *range = find<QLabel>(d, "range");
        auto host = [&](int row, int column) { return qobject_cast<QLineEdit *>(hosts->cellWidget(row, column)); };
        auto refused = [&](const char *why) {
            if (!create->isEnabled() && message->text().contains(why))
                return true;
            qWarning("it says: %s", qPrintable(message->text()));
            return false;
        };
        QVERIFY(refused("name"));
        name->setText("My LAN");
        QVERIFY(refused("red") && find<QPushButton>(d, "useName")->text() == "Use my-lan");
        name->setText("taken");
        QVERIFY(refused("red") && find<QLabel>(d, "nameNote")->text().contains("already used"));
        name->setText("my-lan");
        QVERIFY(create->isEnabled() && d.network() == "my-lan" && !d.draw());
        QVERIFY(range->text().contains("192.168.0.128") && range->text().contains("192.168.0.254"));

        /* Mistakes, including text that has a meaning in the file. */
        for (const char *bad : {"", "192.168.0.1", "192.168.0.300/24", "192.168.0.1/24|nat", "10.0.0.1/24#"}) {
            address->setText(bad);
            QVERIFY(refused("like 192.168.0.1/24") && !address->styleSheet().isEmpty());
        }
        address->setText("192.168.0.0/24");
        QVERIFY(refused("network or broadcast") && !message->text().contains("line "));
        address->setText("192.168.0.1/24");
        for (const char *bad : {"a|b", "a#b", "[links]", "-iface", "a b", "a.b"}) {
            host(0, 0)->setText(bad);
            QVERIFY(refused("can only have letters") && !host(0, 0)->styleSheet().isEmpty() && address->styleSheet().isEmpty());
        }
        host(0, 0)->setText("Server"); /* the same, except for its case */
        QVERIFY(refused("already a device"));
        host(0, 0)->setText("client");
        host(1, 1)->setText("192.168.0.300");
        QVERIFY(refused("reserved address of server"));
        host(1, 1)->setText("192.168.0.150");
        QVERIFY(refused("inside the DHCP range") && !range->text().isEmpty());
        host(1, 1)->setText("192.168.7.10");
        QVERIFY(refused("not in a subnet"));
        host(1, 1)->setText("192.168.0.10");
        QVERIFY(create->isEnabled());

        /* Adding and removing hosts. */
        QTest::mouseClick(find<QPushButton>(d, "addHost"), Qt::LeftButton);
        QVERIFY(hosts->rowCount() == 3 && refused("every host"));
        host(2, 0)->setText("other");
        QVERIFY(create->isEnabled());
        QVERIFY(create->isDefault()); /* Enter creates it, rather than cancelling */
        picture(d, "new-network");
        QTest::mouseClick(qobject_cast<QPushButton *>(hosts->cellWidget(0, 2)), Qt::LeftButton);
        QTRY_COMPARE(hosts->rowCount(), 2);
        QCOMPARE(host(0, 0)->text(), "server");

        auto t = QSharedPointer<mcf_topology>::create();
        QVERIFY2(mcf_topology_parse(t.data(), d.topology().constData()), t->error);
        int lan = mcf_topology_find(t.data(), "r1.int2"), server = mcf_topology_find(t.data(), "server");
        QVERIFY(lan >= 0 && t->ifaces[lan].dhcp && mcf_topology_find(t.data(), "r1.int1") >= 0);
        QVERIFY(server >= 0 && t->ifaces[server].lan == t->ifaces[lan].lan);
        QCOMPARE(t->ifaces[mcf_topology_find(t.data(), "other")].lan, t->ifaces[lan].lan);
        QCOMPARE(t->reservation_count, 1);
        QCOMPARE(t->reservations[0].address, 0xC0A8000Au);

        /* Without DHCP or the internet. */
        dhcp->setChecked(false);
        find<QCheckBox>(d, "internet")->setChecked(false);
        QVERIFY(create->isEnabled() && range->text().isEmpty() && !host(0, 1)->isEnabled());
        QVERIFY2(mcf_topology_parse(t.data(), d.topology().constData()), t->error);
        QVERIFY(mcf_topology_find(t.data(), "r1.int1") < 0 && t->reservation_count == 0);
        QVERIFY(!t->ifaces[mcf_topology_find(t.data(), "r1.int2")].dhcp);

        /* An empty drawing needs only a name. */
        address->setText("nonsense");
        QVERIFY(!create->isEnabled());
        find<QRadioButton>(d, "empty")->setChecked(true);
        QVERIFY(create->isEnabled() && d.draw() && !address->isEnabled());
        QVERIFY(mcf_topology_parse(t.data(), d.topology().constData()) && !t->device_count);
    }

    /* What the topology reader says about a design, which must also survive
     * being saved and read again. */
    static QString check(const Design &d, mcf_topology *t)
    {
        if (!mcf_topology_parse(t, d.text().constData()))
            return QString("%1\n%2").arg(t->error, QString::fromUtf8(d.text()));
        QByteArray again = Design::read(QString::fromUtf8(d.text()), *t).text();
        return again == d.text() ? QString() : "it changed:\n" + QString::fromUtf8(d.text() + "\nto\n" + again);
    }

    void design()
    {
        auto t = QSharedPointer<mcf_topology>::create();
        Design d;
        auto ip = [&](int device, int n = 0) { return d.find(device)->ifaces.value(n).address; };
        int r1 = d.add(MCF_ROUTER, {100, 100}), s1 = d.add(MCF_SWITCH, {100, 200});
        int e1 = d.add(MCF_TEST, {100, 300}), h1 = d.add(MCF_HOST, {300, 300}), r2 = d.add(MCF_ROUTER, {300, 100});
        QCOMPARE(d.find(r2)->name, "r2");
        QCOMPARE(d.find(e1)->label, "Test Host 1");
        for (auto [a, b] : {std::pair(r1, s1), {s1, e1}, {h1, s1}, {r1, r2}})
            QCOMPARE(d.connect(a, b), QString());
        QCOMPARE(ip(r1), "192.168.0.1/24");
        QCOMPARE(ip(e1), "192.168.0.10/24");
        QCOMPARE(ip(r1, 1), "10.0.0.1/30");
        QCOMPARE(ip(r2), "10.0.0.2/30");
        QVERIFY(d.find(r1)->ifaces[0].dhcp && !d.find(r1)->ifaces[1].dhcp && !d.find(r2)->ifaces[0].dhcp);
        QCOMPARE(check(d, t.data()), QString());

        /* The settings of the whole network are read again, too. */
        for (mcf_routing_mode way : {MCF_BY_HOPS, MCF_BY_LATENCY, MCF_BY_THROUGHPUT, MCF_MANUAL}) {
            Design whole = d;
            whole.routing = way;
            whole.mtu = 1400;
            whole.setLink(whole.links[0].id, "mtu", "1300");
            QCOMPARE(check(whole, t.data()), QString());
            Design same = Design::read(whole.text(), *t);
            QVERIFY(same.routing == way && same.mtu == 1400 && same.text() == whole.text());
            QVERIFY(t->links[0].settings.mtu == 1300 && t->links[1].settings.mtu == 1400);
        }

        /* What cannot be linked, which changes nothing. */
        QByteArray before = d.text();
        QVERIFY(d.connect(s1, s1).contains("two different"));
        QVERIFY(d.connect(e1, r2).contains("already has a link"));
        QVERIFY(d.connect(r1, s1).contains("loop"));
        QCOMPARE(d.text(), before);

        /* A test host linked before its router, whose subnet is already in use. */
        int s2 = d.add(MCF_SWITCH, {300, 200}), e2 = d.add(MCF_TEST, {500, 300});
        QCOMPARE(d.connect(s2, e2) + d.connect(s2, r2), QString());
        QCOMPARE(ip(r2, 1), "192.168.1.1/24");
        QCOMPARE(ip(e2), "192.168.1.10/24");

        /* Changing the router's address takes the others along. */
        d.iface({h1, "int1"})->reserved = "192.168.0.20";
        d.setAddress({r1, "int1"}, "172.16.5.1/24");
        QCOMPARE(ip(e1), "172.16.5.10/24");
        QCOMPARE(d.iface({h1, "int1"})->reserved, "172.16.5.20");
        QCOMPARE(check(d, t.data()), QString());
        QCOMPARE(t->reservation_count, 1);
        d.iface({e1, "int1"})->address = "172.16.9.9/24";
        QVERIFY(d.problem().contains("same subnet") && !d.problem().contains("line"));
        d.iface({e1, "int1"})->address = "172.16.5.10|nat";
        QVERIFY(d.problem().contains("needs an address"));
        d.iface({e1, "int1"})->address = "172.16.5.10/24";

        /* Joining two networks leaves one subnet and one DHCP server. */
        QCOMPARE(d.connect(s1, s2), QString());
        QCOMPARE(check(d, t.data()), QString());
        QVERIFY(ip(e2).startsWith("172.16.5.") && ip(r2, 1).startsWith("172.16.5."));

        /* A copy is not affected by later changes. */
        Design copy = d;
        d.setInternet(r1, true);
        d.setAddress({r1, "int1"}, "10.1.1.1/24");
        QVERIFY(copy.text() != d.text() && !copy.text().contains("nat") && copy.text().contains("172.16.5.1/24"));
        /* Removing a device removes its links, and its routers' interfaces to it. */
        d.remove(s1);
        QCOMPARE(d.find(r1)->ifaces.size(), 2); /* to r2, and the internet */
        d.find(h1)->name = "web";
        d.remove(e1);
        QCOMPARE(d.moves(copy), (QMap<QString, QString>{{"host1.int1", "web.int1"}}));
        d.remove(h1);
        QCOMPARE(d.moves(copy), (QMap<QString, QString>{{"host1.int1", ""}}));

        /* Splitting a network with two routers gives each part its own subnet. */
        Design split;
        int left = split.add(MCF_ROUTER, {}), joint = split.add(MCF_SWITCH, {}), right = split.add(MCF_ROUTER, {}),
            second = split.add(MCF_SWITCH, {}), friendly = split.add(MCF_TEST, {});
        for (auto [a, b] : {std::pair(left, joint), {joint, second}, {second, right}, {second, friendly}})
            QCOMPARE(split.connect(a, b), QString());
        QVERIFY(split.find(right)->ifaces[0].address == "192.168.0.2/24" && !split.find(right)->ifaces[0].dhcp);
        QVERIFY(split.connect(left, second).contains("loop"));
        split.remove(split.links[1].id);
        QCOMPARE(split.find(right)->ifaces[0].address, "192.168.1.1/24");
        QCOMPARE(split.find(friendly)->ifaces[0].address, "192.168.1.10/24");
        QVERIFY(split.find(left)->ifaces[0].dhcp && split.find(right)->ifaces[0].dhcp);
        QCOMPARE(check(split, t.data()), QString());

        /* The examples keep their meaning. */
        for (const char *name : {"small-lan", "small-network", "three-routers"}) {
            QFile file(QString(EXAMPLES "/%1.topology").arg(name));
            QVERIFY(file.open(QIODevice::ReadOnly));
            QByteArray text = file.readAll();
            QVERIFY(mcf_topology_parse(t.data(), text.constData()));
            Design example = Design::read(QString::fromUtf8(text), *t);
            auto u = QSharedPointer<mcf_topology>::create();
            QCOMPARE(check(example, u.data()), QString());
            QVERIFY(t->device_count == u->device_count && t->link_count == u->link_count &&
                    t->reservation_count == u->reservation_count && !strcmp(t->name, u->name));
            for (int i = 0; i < t->iface_count; i++) {
                const mcf_iface &x = t->ifaces[i];
                if (mcf_is_switch(t.data(), x.device))
                    continue; /* its ports may get other numbers */
                int k = mcf_topology_find(u.data(), ifaceName(*t, i).toUtf8().constData());
                QVERIFY(k >= 0);
                const mcf_iface &y = u->ifaces[k];
                QVERIFY(x.address == y.address && x.mask == y.mask && x.first == y.first && x.last == y.last &&
                        x.dhcp == y.dhcp && x.nat == y.nat && x.gateway == y.gateway && !memcmp(x.mac, y.mac, 6));
            }
        }
        /* Settings that the editor does not show are kept. */
        QByteArray rare = "[global]\nversion=1\nname=X\n[routers]\nr1|R\n-iface|a|address=10.0.0.1/24|dhcp=server|"
            "range=10.0.0.50-10.0.0.60|mac=02:00:00:00:00:07\n[test-hosts]\ne|E\n-iface|x|address=10.0.0.9/24|"
            "gateway=10.0.0.8\n[links]\nr1.a|e.x|rtt=10ms|queue=300ms|bandwidth=5mbps\n";
        QVERIFY(mcf_topology_parse(t.data(), rare.constData()));
        Design kept = Design::read(rare, *t);
        for (const char *part : {"range=10.0.0.50-10.0.0.60", "mac=02:00:00:00:00:07", "gateway=10.0.0.8",
                                 "|rtt=10ms|queue=300ms|bandwidth=5mbps"})
            QVERIFY(kept.text().contains(part));
        kept.setLink(kept.links[0].id, "delay", "7ms");
        QVERIFY(kept.text().contains("|queue=300ms|bandwidth=5mbps|delay=7ms\n"));

        /* Whatever is drawn, in any order, it is a network that works. */
        const int ROUNDS = qEnvironmentVariableIsSet("MCF_ROUNDS") ? qEnvironmentVariableIntValue("MCF_ROUNDS") : 60;
        QRandomGenerator random(5);
        for (int round = 0; round < ROUNDS; round++) {
            Design x;
            for (int step = 0; step < 60; step++) {
                auto any = [&] { return x.devices[random.bounded(int(x.devices.size()))].id; };
                int what = x.devices.size() < 3 ? 0 : random.bounded(20);
                if (what < 5) {
                    static const mcf_device_type types[] = {MCF_ROUTER, MCF_SWITCH, MCF_HOST, MCF_TEST, MCF_BACKBONE};
                    const int made = x.add(types[random.bounded(5)], {int(random.bounded(900)), int(random.bounded(900))});
                    if (x.find(made)->type == MCF_BACKBONE)
                        for (int n = 0; n < 3; n++)
                            x.addRegion(made, random.bounded(4) ? CloudCatalog::regions()[random.bounded(int(CloudCatalog::regions().size()))] : QString("own.r%1").arg(random.bounded(9)));
                } else if (what < 15) {
                    const int one = any(), other = any();
                    QString region;
                    for (int id : {one, other})
                        if (const auto &regions = x.find(id)->ifaces; x.find(id)->type == MCF_BACKBONE && !regions.isEmpty())
                            region = regions[random.bounded(int(regions.size()))].name;
                    x.connect(one, other, region);
                } else if (what == 15) {
                    x.remove(any());
                } else if (what == 16 && !x.links.isEmpty()) {
                    x.remove(x.links[random.bounded(int(x.links.size()))].id);
                } else {
                    int id = any();
                    const Design::Device *device = std::as_const(x).find(id);
                    if (device->type != MCF_ROUTER || device->ifaces.isEmpty())
                        continue;
                    Design::Iface i = device->ifaces[random.bounded(int(device->ifaces.size()))];
                    if (what == 17)
                        x.setInternet(id, random.bounded(2));
                    else if (!i.nat && what == 18)
                        x.setDhcp({id, i.name}, random.bounded(2));
                    else if (!i.nat) /* a new subnet for each, big enough for all */
                        x.setAddress({id, i.name}, QString("10.%1.%2.%3/24").arg(100 + round % 100).arg(step).arg(1 + random.bounded(254)));
                }
                QString wrong = check(x, t.data());
                if (!wrong.isEmpty())
                    qWarning("round %d, step %d, action %d", round, step, what);
                QCOMPARE(wrong, QString());
            }
        }
    }

    /* Routers get IPv6 addresses that fit each other, also while the drawing changes. */
    static QString subnet4(const Design &d, int router) { return d.find(router)->ifaces[0].address.section('.', 0, 2) + ".0/24"; }

    void ipv6()
    {
        auto t = QSharedPointer<mcf_topology>::create();
        Design d;
        auto ip = [&](int device, int n = 0) { return d.find(device)->ifaces.value(n).address6; };
        auto change = [&](const std::function<void()> &how) { const Design before = d; how(); d.tidyIpv6(before); };
        const int r1 = d.add(MCF_ROUTER, {100, 100}), r2 = d.add(MCF_ROUTER, {300, 100}), s1 = d.add(MCF_SWITCH, {100, 200});
        const int h1 = d.add(MCF_HOST, {100, 300});
        for (auto [a, b] : {std::pair(r1, s1), {r1, r2}, {h1, s1}})
            QCOMPARE(d.connect(a, b), QString());
        QVERIFY(!d.hasIpv6() && !d.text().contains("address6"));
        d.setIpv6(true);
        QCOMPARE((QStringList{ip(r1), ip(r1, 1), ip(r2)}), (QStringList{"fd00:1::1/64", "fd00:2::1/64", "fd00:2::2/64"}));
        QCOMPARE(check(d, t.data()), QString());
        QCOMPARE(Design::read(d.text(), *t).text(), d.text());
        /* The other end of a link follows, and keeps the end of its address. */
        d.setAddress6({r2, "int1"}, "2001:db8:5::77/64");
        QCOMPARE(ip(r1, 1), "2001:db8:5::1/64");
        d.setAddress6({r2, "int1"}, "2001:db8:5::1/64");
        QCOMPARE(ip(r1, 1), "2001:db8:5::2/64");
        d.setAddress6({r2, "int1"}, "2001:db8:5::/6"); /* a mistake changes nothing else */
        QCOMPARE(ip(r1, 1), "2001:db8:5::2/64");
        QVERIFY(check(d, t.data()).contains("not a valid IPv6 address"));
        d.setAddress6({r2, "int1"}, "2001:db8:5::1/64");
        /* A new network gets a prefix that is free, and a new router on an old one joins it. */
        int r3 = 0;
        change([&] { r3 = d.add(MCF_ROUTER, {500, 100}); });
        change([&] { QCOMPARE(d.connect(r2, r3), QString()); });
        QCOMPARE((QStringList{ip(r2, 1), ip(r3)}), (QStringList{"fd00:2::1/64", "fd00:2::2/64"}));
        change([&] { QCOMPARE(d.connect(r3, s1), QString()); });
        QCOMPARE((QStringList{ip(r1), ip(r3, 1)}), (QStringList{"fd00:1::1/64", "fd00:1::2/64"}));
        QCOMPARE(check(d, t.data()), QString());
        /* A network in two parts needs two prefixes, and VLANs have their own. */
        const int s2 = d.add(MCF_SWITCH, {500, 200});
        change([&] {
            const int cable = std::find_if(d.links.cbegin(), d.links.cend(), [&](const Design::Link &l) {
                return l.end[0].device == r3 && l.end[1].device == s1; })->id;
            for (Design::Link &l : d.links)
                if (l.id == cable)
                    l.end[1].device = s2;
            QCOMPARE(d.addVlan({r1, "int1"}, 10), QString());
        });
        QCOMPARE(check(d, t.data()), QString());
        QVERIFY(ip(r3, 1) != ip(r1) && !ip(r3, 1).isEmpty() && d.iface({r1, "int1.10"})->address6.startsWith("fd00:"));
        /* Where somebody has left one out, new ones get none either. */
        d.setAddress6({r1, "int1"}, QString());
        const int r4 = d.add(MCF_ROUTER, {700, 100});
        change([&] { QCOMPARE(d.connect(r3, r4), QString()); });
        QVERIFY(ip(r4).isEmpty() && check(d, t.data()).isEmpty());
        d.setIpv6(false);
        QVERIFY(!d.hasIpv6() && !d.text().contains("address6"));

        /* Test hosts get one too, behind the routers', and routes by hand lead to IPv6 networks. */
        {
            Design e;
            const int a = e.add(MCF_ROUTER, {100, 100}), b = e.add(MCF_ROUTER, {300, 100}), x = e.add(MCF_TEST, {100, 200}), y = e.add(MCF_TEST, {300, 200});
            for (auto [one, two] : {std::pair(x, a), {a, b}, {b, y}})
                QCOMPARE(e.connect(one, two), QString());
            e.setIpv6(true);
            QCOMPARE(e.find(x)->ifaces[0].address6, "fd00:1::10/64");
            QCOMPARE(e.find(a)->ifaces[0].address6, "fd00:1::1/64");
            /* Firewall rules can be for either address of a network, and follow it. */
            QCOMPARE(check(e, t.data()), QString());
            QCOMPARE(otherNetwork(*t, "fd00:1::/64"), subnet4(e, a));
            QCOMPARE(otherNetwork(*t, subnet4(e, a)), "fd00:1::/64");
            QVERIFY(otherNetwork(*t, "fd00:99::/64").isEmpty());
            Design ruled = e;
            ruled.rules.append(ruled.rule(a, {"block", "fd00:1::/64", "any", "tcp/80"}));
            ruled.rules.append(ruled.rule(a, {"allow", subnet4(e, a), "test2", "any"}));
            ruled.setAddress6({a, "int1"}, "fd00:66::1/64");
            ruled.tidyRules();
            QCOMPARE(check(ruled, t.data()), QString());
            const QString four = subnet4(e, a);
            QVERIFY2(ruled.text().contains(QString("-rule|block|fd00:66::/64|any|tcp/80\n-rule|allow|%1|test2|any\n").arg(four).toUtf8()), ruled.text().constData());
            QCOMPARE(Design::read(ruled.text(), *t).text(), ruled.text());
            QCOMPARE(check(e, t.data()), QString());
            {
                QTimer::singleShot(200, qApp, [=] {
                    auto *form = QApplication::activeModalWidget();
                    const auto *only = form->findChild<QLabel *>("ruleOnly");
                    auto *from = form->findChild<QComboBox *>("ruleFrom");
                    if (only->isVisible() || from->findData("fd00:1::/64") < 0)
                        qFatal("the form does not start as it should");
                    from->setCurrentIndex(from->findData(four));
                    picture(*form, "ipv6-rule");
                    if (only->text() != "This rule is only for IPv4. For IPv6, add one with fd00:1::/64." || !only->isVisible())
                        qFatal("the form does not say that the rule is for IPv4: %s", qPrintable(only->text()));
                    from->setEditText("fd00:77::5");
                    if (only->text() != "This rule is only for IPv6.")
                        qFatal("the form does not say that the rule is for IPv6");
                    QTest::mouseClick(form->findChild<QPushButton *>("ruleOk"), Qt::LeftButton);
                });
                QStringList words;
                QVERIFY(askRule(nullptr, *t, firewallPlaces(*t), &words));
                QCOMPARE(words, (QStringList{"allow", "fd00:77::5", "any", "any"}));
            }
            e.routing = MCF_MANUAL;
            QCOMPARE(check(e, t.data()), QString());
            e.fillRoutes(*t);
            QCOMPARE(e.routes.size(), 4);
            QCOMPARE(check(e, t.data()), QString());
            QVERIFY(e.text().contains("-route|fd00:3::/64|fd00:2::2\n") && Design::read(e.text(), *t).text() == e.text());
            /* They follow the addresses, and go with them. */
            Design moved = e;
            moved.setAddress6({b, "int1"}, "fd00:77::5/64");
            moved.setAddress6({b, "int2"}, "fd00:88::1/64");
            moved.tidyRoutes();
            QCOMPARE(check(moved, t.data()), QString());
            QVERIFY(moved.text().contains("-route|fd00:88::/64|fd00:77::5\n") && moved.find(y)->ifaces[0].address6 == "fd00:88::10/64");
            moved.setIpv6(false);
            moved.tidyRoutes();
            QCOMPARE(moved.routes.size(), 2);
            QCOMPARE(check(moved, t.data()), QString());
            /* So do the regions of a cloud, also one with the internet, and what is linked to them follows. */
            {
                Design c;
                const int cloud = c.add(MCF_BACKBONE, {300, 100}), one = c.add(MCF_TEST, {100, 200}), two = c.add(MCF_TEST, {300, 200});
                QCOMPARE(c.addRegion(cloud, "aws.us-east-1"), QString());
                QCOMPARE(c.addRegion(cloud, "gcp.us-east1"), QString());
                QCOMPARE(c.connect(one, cloud, "aws.us-east-1"), QString());
                QCOMPARE(c.connect(two, cloud, "gcp.us-east1"), QString());
                c.iface({cloud, "gcp.us-east1"})->nat = true;
                c.setIpv6(true);
                const auto region = [&](const char *name) { return c.iface({cloud, name})->address6; };
                QCOMPARE((QStringList{region("aws.us-east-1"), region("gcp.us-east1"), c.find(one)->ifaces[0].address6, c.find(two)->ifaces[0].address6}),
                         (QStringList{"fd00:1::1/64", "fd00:2::1/64", "fd00:1::10/64", "fd00:2::10/64"}));
                Design grown = c;
                QCOMPARE(grown.addRegion(cloud, "azure.eastus"), QString());
                grown.tidyIpv6(c);
                QCOMPARE(grown.iface({cloud, "azure.eastus"})->address6, "fd00:3::1/64");
                grown.setAddress6({cloud, "gcp.us-east1"}, "fd00:44::1/64");
                QCOMPARE(grown.find(two)->ifaces[0].address6, "fd00:44::10/64");
                grown.setEgress({one, "int1"}, QString(), "fd00:44::/64", "0.5");
                QCOMPARE(check(grown, t.data()), QString());
                QVERIFY(t->egress_count == 1 && Design::read(grown.text(), *t).text() == grown.text());
                grown.setIpv6(false);
                QVERIFY(!grown.text().contains("address6"));

                Design now = c;
                NetworkEditor editor("clouds", c, {}, [&](const Design &next, const Design &) { now = next; return QString(); });
                editor.resize(1100, 700);
                editor.show();
                find<NetworkCanvas>(editor, "canvas")->select(cloud);
                QTRY_VERIFY(editor.findChild<QToolButton *>("region-aws.us-east-1"));
                QTest::qWait(100); /* the panel is made anew */
                find<QToolButton>(editor, "region-aws.us-east-1")->click();
                QTest::qWait(100); /* and makes room for it */
                auto *field = find<QLineEdit>(editor, "address6-aws.us-east-1");
                QCOMPARE(field->text(), "fd00:1::1/64");
                picture(editor, "ipv6-cloud");
                field->setFocus();
                field->selectAll();
                QTest::keyClicks(field, "fd00:7::1/64");
                QTest::keyClick(field, Qt::Key_Return);
                QTRY_VERIFY(find<QPushButton>(editor, "save")->isEnabled());
                QTest::mouseClick(find<QPushButton>(editor, "save"), Qt::LeftButton);
                QCOMPARE(now.iface({cloud, "aws.us-east-1"})->address6, "fd00:7::1/64");
                QCOMPARE(now.find(one)->ifaces[0].address6, "fd00:7::10/64");
            }
            /* Test hosts by themselves have a prefix, too, and take that of a router that comes later. */
            Design late = e;
            const int c = late.add(MCF_TEST, {500, 200}), s = late.add(MCF_SWITCH, {500, 100});
            const auto step = [&](int one, int two) { const Design was = late; const QString why = late.connect(one, two); late.tidyIpv6(was); return why; };
            late.setIpv6(true);
            QCOMPARE(step(c, s), QString());
            QCOMPARE(late.find(c)->ifaces[0].address6, "fd00:4::10/64");
            QCOMPARE(step(b, s), QString());
            QCOMPARE(late.find(b)->ifaces[2].address6, "fd00:4::1/64");
            QCOMPARE(check(late, t.data()), QString());

            Design now;
            NetworkEditor w("lab", e, {}, [&](const Design &next, const Design &) { now = next; return QString(); });
            w.show();
            auto *canvas = find<NetworkCanvas>(w, "canvas");
            canvas->select(a);
            QTRY_VERIFY(w.findChild<QToolButton *>("route-fd00:3::/64"));
            QCOMPARE(find<QToolButton>(w, "route-fd00:3::/64")->text(), "fd00:3::/64 through Router 2");
            QStringList offered;
            fillRoute("10.0.0.2", "::/0", "fd00:2::2", &offered); /* an IPv4 address is refused first */
            QTest::mouseClick(find<QPushButton>(w, "change-route-fd00:3::/64"), Qt::LeftButton);
            QTRY_VERIFY(w.findChild<QToolButton *>("route-::/0"));
            QCOMPARE(find<QToolButton>(w, "route-::/0")->text(), "Everything else by IPv6 through Router 2");
            QVERIFY(offered.contains("Router 2 (fd00:2::2)") && offered.contains("Everything else by IPv6 (default route)"));
            picture(w, "ipv6-routes");
            canvas->select(x);
            QTRY_VERIFY(w.findChild<QLineEdit *>("address6-int1"));
            QCOMPARE(find<QLineEdit>(w, "address6-int1")->text(), "fd00:1::10/64");
            form("flowForm", [this](QDialog &f) {
                auto *six = find<QCheckBox>(f, "flowSix");
                QVERIFY(six->isEnabled() && !six->isChecked());
                six->setChecked(true);
                find<QComboBox>(f, "flowTo")->setEditText("10.0.2.10"); /* of the other kind */
                QTest::mouseClick(find<QPushButton>(f, "flowOk"), Qt::LeftButton);
                QVERIFY(f.isVisible() && find<QLabel>(f, "flowWrong")->text().startsWith("This is an IPv4 address."));
                find<QComboBox>(f, "flowTo")->setCurrentIndex(0);
                find<QSpinBox>(f, "flowSize")->setValue(70);
                QTest::mouseClick(find<QPushButton>(f, "flowOk"), Qt::LeftButton);
                QVERIFY(f.isVisible() && find<QLabel>(f, "flowWrong")->text() == "IPv6 packets need a size of at least 84.");
                find<QSpinBox>(f, "flowSize")->setValue(find<QSpinBox>(f, "flowSize")->minimum());
                picture(f, "ipv6-flow");
            });
            QTest::mouseClick(find<QPushButton>(w, "addFlow"), Qt::LeftButton);
            QTRY_VERIFY(w.findChild<QToolButton *>("flow-stream1"));
            QCOMPARE(find<QToolButton>(w, "flow-stream1")->text(), "UDP to Test Host 2 by IPv6, port 5001, 1.0 Mbps");
            QTest::mouseClick(find<QPushButton>(w, "save"), Qt::LeftButton);
            QCOMPARE(check(now, t.data()), QString());
            QVERIFY(t->stream_count == 1 && t->streams[0].six && Design::read(now.text(), *t).text() == now.text());
            QVERIFY(now.text().contains("-route|::/0|fd00:2::2\n"));
        }

        /* The same in the window. */
        Design last;
        NetworkEditor w("my-net", d, {}, [&](const Design &now, const Design &) { last = now; return QString(); });
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        find<NetworkCanvas>(w, "canvas")->select(r4);
        find<NetworkCanvas>(w, "canvas")->select(0); /* the network itself */
        QTRY_VERIFY(w.findChild<QCheckBox *>("ipv6") && !find<QCheckBox>(w, "ipv6")->isChecked());
        QTest::mouseClick(find<QCheckBox>(w, "ipv6"), Qt::LeftButton, {}, QPoint(8, find<QCheckBox>(w, "ipv6")->height() / 2));
        QTRY_VERIFY(find<QCheckBox>(w, "ipv6")->isChecked() && find<QPushButton>(w, "save")->isEnabled());
        picture(w, "ipv6-network");
        find<NetworkCanvas>(w, "canvas")->select(r4);
        QTRY_VERIFY(w.findChild<QLineEdit *>("address6-int1"));
        auto *address = find<QLineEdit>(w, "address6-int1");
        QVERIFY(address->isVisible() && address->text().startsWith("fd00:"));
        picture(w, "ipv6-router");
        address->setFocus();
        address->selectAll();
        QTest::keyClicks(address, "fd00:abcx::9/64"); /* there is no x */
        QTest::keyClick(address, Qt::Key_Return);
        QTest::mouseClick(find<QPushButton>(w, "save"), Qt::LeftButton);
        QCOMPARE(last.find(r4)->ifaces[0].address6, "fd00:abc::9/64");
        QVERIFY(last.text().contains("fd00:abc::1/64")); /* the other end */
    }

    void editor()
    {
        QString said;
        Design last;
        int saves = 0;
        QString refusal;
        NetworkEditor w("my-net", Design(), {}, [&](const Design &d, const Design &) {
            saves += refusal.isEmpty();
            last = d;
            return refusal;
        });
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        auto *canvas = find<NetworkCanvas>(w, "canvas");
        auto *save = find<QPushButton>(w, "save");
        auto *link = find<QPushButton>(w, "link");
        auto *message = find<QLabel>(w, "editorMessage");
        auto press = [&](const char *name) { QTest::mouseClick(find<QPushButton>(w, name), Qt::LeftButton); };
        auto drag = [&](QPoint from, QPoint to) {
            QTest::mousePress(canvas, Qt::LeftButton, {}, from);
            QTest::mouseMove(canvas, (from + to) / 2);
            QTest::mouseMove(canvas, to);
            QTest::mouseRelease(canvas, Qt::LeftButton, {}, to);
        };
        auto drop = [&](mcf_device_type type, QPoint at) {
            QMimeData data;
            data.setData(NetworkCanvas::mime, QByteArray::number(int(type)));
            QDragEnterEvent enter(at, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(canvas, &enter);
            QVERIFY(enter.isAccepted());
            QDropEvent event(at, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(canvas, &event);
        };
        QVERIFY(!save->isEnabled());

        /* Draw a small network: devices, then links between them. */
        const QPoint router(300, 60), other(520, 60), sw(300, 180), echo(200, 300), host(400, 300);
        drop(MCF_ROUTER, router);
        drop(MCF_ROUTER, other);
        drop(MCF_SWITCH, sw);
        drop(MCF_TEST, echo);
        press("addHost"); /* it finds its own place */
        QVERIFY(save->isEnabled() && canvas->selected());
        QCOMPARE(find<QLineEdit>(w, "name")->text(), "host1");
        QTest::keyClick(canvas, Qt::Key_Right); /* and moves with the keyboard */
        press("undo");
        QPoint placed = canvas->freeSpot();
        press("undo"); /* the host itself */
        QVERIFY(canvas->freeSpot() != placed && !canvas->selected());
        press("redo");
        QCOMPARE(canvas->freeSpot(), placed);
        QTest::mouseClick(link, Qt::LeftButton);
        drag(router, sw);
        drag(sw, echo);
        QTest::mouseClick(canvas, Qt::LeftButton, {}, router); /* two clicks do the same */
        QTest::mouseClick(canvas, Qt::LeftButton, {}, other);
        drag(sw, router);
        QVERIFY(message->text().contains("loop"));
        QTest::keyClick(&w, Qt::Key_Escape); /* ends linking, and does not close */
        QVERIFY(!link->isChecked() && w.isVisible());

        /* The settings of a router. A field takes effect when it is left. */
        QTest::mouseClick(canvas, Qt::LeftButton, {}, router);
        QTRY_VERIFY(w.findChild<QToolButton *>("box-int1") && w.findChild<QToolButton *>("box-int2"));
        QVERIFY(!find<QLineEdit>(w, "address-int1")->isVisible()); /* in a box that is closed */
        QTest::mouseClick(find<QToolButton>(w, "box-int1"), Qt::LeftButton);
        auto *address = find<QLineEdit>(w, "address-int1");
        QVERIFY(address->isVisible() && !find<QLineEdit>(w, "address-int2")->isVisible());
        QVERIFY(find<QToolButton>(w, "box-int1")->text().contains("Switch 1"));
        QCOMPARE(address->text(), "192.168.0.1/24");
        QVERIFY(find<QCheckBox>(w, "dhcp-int1")->isChecked() && !find<QCheckBox>(w, "internet")->isChecked());
        address->setFocus();
        address->selectAll();
        QTest::keyClicks(address, "10.7.0.1/24|x"); /* the last two are not accepted */
        QTest::keyClick(address, Qt::Key_Return);
        QVERIFY(w.isVisible());
        QTRY_VERIFY(find<QLineEdit>(w, "address-int1") != address);
        QCOMPARE(find<QLineEdit>(w, "address-int1")->text(), "10.7.0.1/24");
        QVERIFY(find<QLineEdit>(w, "address-int1")->isVisible()); /* the box stays open */
        picture(w, "editor-router");
        QTest::mouseClick(find<QCheckBox>(w, "internet"), Qt::LeftButton, {}, QPoint(8, 8));
        QTest::mouseClick(canvas, Qt::LeftButton, {}, echo);
        QTRY_VERIFY(w.findChild<QLineEdit *>("address-int1"));
        QCOMPARE(find<QLineEdit>(w, "address-int1")->text(), "10.7.0.10/24");
        picture(w, "editor");

        /* The settings of a link, chosen by a click on its line. */
        QTest::mouseClick(canvas, Qt::LeftButton, {}, QPoint(410, 60));
        QTRY_VERIFY(w.findChild<QDoubleSpinBox *>("delay"));
        find<QDoubleSpinBox>(w, "delay")->setValue(50);
        QTRY_COMPARE(find<QDoubleSpinBox>(w, "delay")->value(), 50.0);
        find<QDoubleSpinBox>(w, "loss")->setValue(1.5);
        QCOMPARE(find<QDoubleSpinBox>(w, "mtu")->value(), 1500.0);
        find<QDoubleSpinBox>(w, "mtu")->setValue(1300);
        QTRY_COMPARE(find<QDoubleSpinBox>(w, "mtu")->value(), 1300.0);
        picture(w, "editor-link");

        /* Two links between the same devices are apart, and each can be removed:
         * from its box, from its own settings, or with the Delete key, also while
         * linking. */
        auto routerLinks = [&] { return w.findChildren<QToolButton *>(QRegularExpression("^box-")).size(); };
        for (int way = 0; way < 3; way++) {
            QTest::mouseClick(link, Qt::LeftButton);
            drag(router, other);
            drag(other, other); /* chooses nothing */
            if (way == 0) {
                QTest::mouseClick(link, Qt::LeftButton);
                QTest::mouseClick(canvas, Qt::LeftButton, {}, other);
                QTRY_COMPARE(routerLinks(), 2);
                picture(w, "editor-double");
                auto *unlink = w.findChildren<QPushButton *>(QRegularExpression("^unlink-")).last();
                QTest::mouseClick(find<QToolButton>(w, "box-int2"), Qt::LeftButton);
                QTest::mouseClick(unlink, Qt::LeftButton);
            } else {
                QTest::mouseClick(canvas, Qt::LeftButton, {}, QPoint(410, 70)); /* the lower one */
                QVERIFY(canvas->selected());
                if (way == 1) {
                    QTRY_VERIFY(w.findChild<QPushButton *>("unlink"));
                    QTest::mouseClick(find<QPushButton>(w, "unlink"), Qt::LeftButton);
                    QTRY_VERIFY(!canvas->selected());
                } else {
                    QTest::keyClick(canvas, Qt::Key_Delete);
                }
                QTest::mouseClick(link, Qt::LeftButton);
            }
            QTest::mouseClick(canvas, Qt::LeftButton, {}, other);
            QTRY_COMPARE(routerLinks(), 1);
        }

        /* The network's own settings. */
        QTest::mouseClick(canvas, Qt::LeftButton, {}, QPoint(600, 400));
        QTRY_VERIFY(w.findChild<QComboBox *>("routing"));
        for (int way : {2, 1}) { /* throughput, then latency */
            auto *routing = find<QComboBox>(w, "routing");
            QCOMPARE(routing->count(), 4);
            routing->setCurrentIndex(way);
            emit routing->activated(way);
            QTRY_VERIFY(w.findChild<QComboBox *>("routing") != routing);
            QTRY_COMPARE(find<QComboBox>(w, "routing")->currentIndex(), way);
        }
        QCOMPARE(find<QSpinBox>(w, "networkMtu")->value(), 1500);
        find<QSpinBox>(w, "networkMtu")->setValue(1450);
        QTRY_COMPARE(find<QSpinBox>(w, "networkMtu")->value(), 1450);
        picture(w, "editor-network");
        for (const char *name : {"addRouter", "addSwitch", "addHost", "addTest", "link"})
            QVERIFY(!find<QPushButton>(w, name)->icon().pixmap(28, 28).isNull());

        /* Dragging moves a device, as one step. */
        drag(sw, sw + QPoint(60, 40));
        QTest::mouseClick(canvas, Qt::LeftButton, {}, sw + QPoint(60, 40));
        QVERIFY(canvas->selected());

        /* Saving, also with what is still being typed. */
        refusal = "no space";
        press("save");
        QVERIFY(message->text().contains("no space") && save->isEnabled() && !saves);
        refusal.clear();
        auto *label = find<QLineEdit>(w, "label");
        label->setFocus();
        label->selectAll();
        QTest::keyClicks(label, "Lab Switch");
        QTest::keySequence(&w, QKeySequence::Save);
        QVERIFY(saves == 1 && !save->isEnabled());
        QByteArray text = last.text();
        for (const char *part : {"s1|Lab Switch\n", "|nat\n", "routing=latency\n", "address=10.7.0.1/24|dhcp=server",
                                 "|delay=50ms|loss=1.5%|mtu=1300\n", "mtu=1450\n", "s1|360|220\n", "host1|"})
            QVERIFY2(text.contains(part), text.constData());

        /* A mistake prevents saving, and is explained. */
        QTRY_VERIFY(find<QLineEdit>(w, "name")->text() == "s1");
        auto *name = find<QLineEdit>(w, "name");
        name->setFocus();
        name->selectAll();
        QTest::keyClicks(name, "r1");
        QTest::mouseClick(canvas, Qt::LeftButton, {}, other); /* leaving the field applies it */
        QTRY_VERIFY(message->text().contains("already a device") && !save->isEnabled());
        press("undo");
        QVERIFY(message->text().isEmpty() && !save->isEnabled()); /* as it was saved */

        /* Closing asks about changes. */
        QTest::mouseClick(canvas, Qt::LeftButton, {}, echo);
        QTest::keyClick(canvas, Qt::Key_Delete);
        QVERIFY(!canvas->selected() && save->isEnabled());
        answer(QMessageBox::Cancel, &said);
        press("close");
        QVERIFY(said.contains("Save the changes") && w.isVisible());
        answer(QMessageBox::Save, &said);
        press("close");
        QVERIFY(!w.isVisible() && saves == 2 && !last.text().contains("test1") && !w.startWanted());
    }

    void library()
    {
        QString said;
        MainWindow w(manager);
        w.show();
        auto *table = find<QTableWidget>(w, "table");
        auto *first = find<QPushButton>(w, "first");
        QTRY_VERIFY(first->isVisible());
        picture(w, "empty");

        /* The first button opens the form, which creates the VM. */
        QTimer::singleShot(300, [this, &w] {
            auto *d = qobject_cast<NewVmDialog *>(QApplication::activeModalWidget());
            if (!d)
                qFatal("the form did not open");
            QTest::keyClicks(find<QLineEdit>(*d, "name"), "server1");
            d->setInstaller(iso);
            find<QCheckBox>(*d, "start")->setChecked(false);
            QTest::mouseClick(find<QPushButton>(*d, "create"), Qt::LeftButton);
        });
        QTest::mouseClick(first, Qt::LeftButton);
        QCOMPARE(table->rowCount(), 1); /* shown at once */
        QCOMPARE(table->item(0, 1)->text(), "Creating...");
        QTRY_COMPARE_WITH_TIMEOUT(table->item(0, 1)->text(), "Off", 20000);
        mcf_vm vm;
        QVERIFY(mcf_vm_load(&manager, "server1", &vm));
        QCOMPARE(QString(vm.iso), iso);
        QCOMPARE(vm.memory, 2048u);
        QVERIFY(find<QAction>(w, "start")->isEnabled() && find<QAction>(w, "eject")->isEnabled());
        QVERIFY(!find<QAction>(w, "shutDown")->isEnabled() && !find<QAction>(w, "reset")->isEnabled());

        /* A second one, made elsewhere, appears by itself. */
        mcf_vm other{};
        qstrcpy(other.name, "desktop1");
        qstrcpy(other.iso, iso.toUtf8().constData());
        other.memory = 128; /* or a busy computer adds a warning about memory */
        QVERIFY(mcf_vm_create(&manager, &other, 5, nullptr));
        QTRY_COMPARE_WITH_TIMEOUT(table->rowCount(), 2, 5000);
        QCOMPARE(table->item(table->currentRow(), 0)->text(), "server1"); /* still selected */
        picture(w, "library");

        /* "The installation is finished" takes out the installer. */
        QTest::mouseClick(find<QPushButton>(w, "installed"), Qt::LeftButton);
        QTRY_VERIFY(!find<QPushButton>(w, "installed")->isVisible() && find<QAction>(w, "start")->isEnabled());
        QVERIFY(mcf_vm_load(&manager, "server1", &vm) && !vm.iso[0]);

        /* A missing installer is explained. */
        w.selectVm("desktop1");
        QVERIFY(QFile::rename(iso, iso + "2"));
        answer(QMessageBox::Ok, &said);
        find<QAction>(w, "start")->trigger();
        QTRY_VERIFY(said.contains("is missing"));
        QVERIFY(QFile::rename(iso + "2", iso));
        QTRY_VERIFY(find<QAction>(w, "delete")->isEnabled());

        /* Deleting asks first. */
        answer(QMessageBox::Cancel, &said);
        find<QAction>(w, "delete")->trigger();
        QVERIFY(said.contains("cannot be undone") && mcf_vm_load(&manager, "desktop1", &vm));
        answer(QMessageBox::Yes, &said);
        find<QAction>(w, "delete")->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(table->rowCount(), 1, 5000);
        QVERIFY(!mcf_vm_load(&manager, "desktop1", &vm));

        /* Broken settings are shown, not hidden. */
        QFile conf(home.filePath("vms/server1/vm.conf"));
        QVERIFY(conf.open(QIODevice::WriteOnly) && conf.write("nonsense\n") > 0);
        conf.close();
        QTRY_COMPARE_WITH_TIMEOUT(table->item(0, 1)->text(), "Damaged", 5000);
        QVERIFY(find<QLabel>(w, "advice")->text().contains("line 1"));
        QVERIFY(!find<QAction>(w, "start")->isEnabled());

        /* Another folder has other VMs, and is remembered. */
        QTemporaryDir second;
        QCOMPARE(w.useFolder(second.path()), QString());
        QTRY_VERIFY(table->rowCount() == 0 && first->isVisible());
        QCOMPARE(QSettings().value("folder").toString(), second.path());
        QVERIFY(w.useFolder(second.path() + QString("/long").repeated(200)).contains("too long"));
        QCOMPARE(QSettings().value("folder").toString(), second.path());
        QCOMPARE(w.useFolder(home.path()), QString());
        QTRY_COMPARE_WITH_TIMEOUT(table->rowCount(), 1, 5000);
        QSettings().clear();
    }

    /* Moves all that is kept, and warns when the disk is almost full. */
    void moveFolder()
    {
        QTemporaryDir place;
        const QString from = place.filePath("old"), disk = place.filePath("disk"), to = disk + "/MCFabric";
        mcf_vm_manager m;
        QVERIFY(QDir().mkpath(disk) && mcf_vm_manager_open(&m, from.toUtf8().constData()));
        QFile photo(disk + "/photo.jpg");
        QVERIFY(photo.open(QIODevice::WriteOnly) && photo.write("x") == 1);
        photo.close();
        mcf_vm vm{};
        qstrcpy(vm.name, "server1");
        qstrcpy(vm.iso, iso.toUtf8().constData());
        QVERIFY2(mcf_vm_create(&m, &vm, 5, nullptr), m.message);

        QString said;
        MainWindow w(m, false);
        w.show();
        auto *table = find<QTableWidget>(w, "table");
        QTRY_COMPARE_WITH_TIMEOUT(table->rowCount(), 1, 5000);
        w.createNetwork("lab", "[global]\nversion=1\nname=Lab\n[routers]\nr1|R\n-iface|int1|address=10.0.0.1/24\n", false);
        auto *page = w.findChild<NetworkPage *>();
        QTRY_VERIFY(page->selected() && find<QAction>(w, "startNet")->isEnabled());

        /* It must be off. */
        find<QAction>(w, "startNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(page->selected()->running && find<QAction>(w, "stopNet")->isEnabled(), 15000);
        QStringList heard;
        const auto reply = [&heard](QList<QMessageBox::StandardButton> with) { /* to one message after another */
            auto *timer = new QTimer(qApp);
            heard.clear();
            QObject::connect(timer, &QTimer::timeout, [=, &heard]() mutable {
                if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                    heard.append(box->text());
                    const auto button = with.takeFirst();
                    if (with.isEmpty()) {
                        timer->stop();
                        timer->deleteLater();
                    }
                    box->button(button)->click();
                }
            });
            timer->start(50);
        };
        reply({QMessageBox::Yes, QMessageBox::Ok});
        w.offerFolder(disk);
        QVERIFY(heard.value(0).contains("Move all") && heard[0].contains(QDir::toNativeSeparators(to)) && heard.value(1).contains("the network lab"));
        QVERIFY(QFile::exists(from + "/vms/server1/vm.conf") && !QFile::exists(to));
        find<QAction>(w, "stopNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(find<QAction>(w, "startNet")->isEnabled(), 15000);

        reply({QMessageBox::Cancel});
        w.offerFolder(disk);
        QVERIFY(QFile::exists(from + "/vms/server1/vm.conf") && !QFile::exists(to));

        reply({QMessageBox::Yes, QMessageBox::Ok});
        w.offerFolder(disk);
        QVERIFY2(heard.value(1).contains("are now in"), qPrintable(heard.join("; ")));
        QVERIFY(!QFile::exists(from + "/vms") && QFile::exists(to + "/vms/server1/disk.qcow2") && QFile::exists(disk + "/photo.jpg"));
        QCOMPARE(QSettings().value("folder").toString(), to);
        QTRY_VERIFY(table->rowCount() == 1 && table->item(0, 1)->text() == "Off");
        page->select("lab");
        QTRY_VERIFY(page->selected() && find<QAction>(w, "startNet")->isEnabled());
        find<QAction>(w, "startNet")->trigger(); /* it works in the new place */
        QTRY_VERIFY_WITH_TIMEOUT(page->selected()->running && find<QAction>(w, "stopNet")->isEnabled(), 15000);
        find<QAction>(w, "stopNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(find<QAction>(w, "startNet")->isEnabled(), 15000);

        /* Leaving them begins with nothing, and choosing their folder shows them again. */
        reply({QMessageBox::No, QMessageBox::Ok});
        w.offerFolder(from);
        QTRY_VERIFY(table->rowCount() == 0 && QFile::exists(to + "/vms/server1/vm.conf"));
        reply({QMessageBox::Ok});
        w.offerFolder(to);
        QVERIFY(heard.value(0).contains("already"));
        QTRY_COMPARE_WITH_TIMEOUT(table->rowCount(), 1, 5000);

        auto *low = find<QLabel>(w, "lowSpace");
        w.showSpace(3 * 1024);
        QVERIFY(low->isVisible() && low->text().contains("3.0 GB") && low->text().contains("href"));
        picture(w, "low-space");
        w.showSpace(300 * 1024);
        QVERIFY(!low->isVisible());
        QTest::qWait(100);
        QSettings().clear();
    }

    void network()
    {
        QString said;
        QVERIFY(QDir(home.filePath("vms/server1")).removeRecursively()); /* damaged by the test above */
        for (const char *name : {"desktop1", "web1"}) {
            mcf_vm vm{};
            qstrcpy(vm.name, name);
            qstrcpy(vm.iso, iso.toUtf8().constData());
            vm.memory = 128;
            QVERIFY2(mcf_vm_create(&manager, &vm, 5, nullptr), manager.message);
        }
        auto netOf = [this](const char *name) {
            mcf_vm vm;
            return mcf_vm_load(&manager, name, &vm) ? QString(vm.net) : QString("?");
        };
        MainWindow w(manager);
        w.show();
        auto *tabs = find<QTabWidget>(w, "tabs");
        auto *list = find<QListWidget>(w, "networks");
        auto *hosts = find<QTableWidget>(w, "hosts");
        auto *vms = find<QTableWidget>(w, "table");
        QTRY_COMPARE(vms->rowCount(), 2);
        tabs->setCurrentIndex(1);
        QVERIFY(find<QPushButton>(w, "openFirst")->isVisible());
        QVERIFY(find<QAction>(w, "open")->isEnabled() && !find<QAction>(w, "startNet")->isEnabled());
        QVERIFY(!find<QAction>(w, "delete")->isEnabled()); /* belongs to the other page */
        picture(w, "no-networks");

        /* The form creates a network, which can be started and removed. */
        QTimer::singleShot(300, [this] {
            auto *d = qobject_cast<NewNetworkDialog *>(QApplication::activeModalWidget());
            if (!d)
                qFatal("the form did not open");
            QTest::keyClicks(find<QLineEdit>(*d, "name"), "my-lan");
            QTest::mouseClick(find<QPushButton>(*d, "create"), Qt::LeftButton);
        });
        QTest::mouseClick(find<QPushButton>(w, "createFirst"), Qt::LeftButton);
        QTRY_COMPARE(list->count(), 1);
        QTRY_VERIFY(list->item(0)->text() == "my-lan\nOff" && hosts->rowCount() == 2);
        QTRY_VERIFY(find<QAction>(w, "startNet")->isEnabled());
        find<QAction>(w, "startNet")->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(list->item(0)->text(), "my-lan\nRunning", 15000);
        find<QAction>(w, "stopNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(find<QAction>(w, "deleteNet")->isEnabled(), 15000);
        answer(QMessageBox::Yes, &said);
        find<QAction>(w, "deleteNet")->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(list->count(), 0, 5000);
        answer(QMessageBox::Ok, &said);
        w.createNetwork("broken", "nonsense\n", false);
        QTRY_VERIFY(said.contains("line 1"));
        QVERIFY(!QFile::exists(home.filePath("networks/broken/active.topology")));

        /* An empty drawing opens the editor. Hosts keep their VMs when renamed. */
        auto edit = [this](std::function<void(NetworkEditor &)> what) {
            QTimer::singleShot(300, [what] {
                auto *e = qobject_cast<NetworkEditor *>(QApplication::activeModalWidget());
                if (!e)
                    qFatal("the editor did not open");
                what(*e);
                e->reject();
            });
        };
        auto type = [this](NetworkEditor &e, const char *field, const char *text) {
            auto *f = find<QLineEdit>(e, field);
            f->setFocus();
            f->selectAll();
            QTest::keyClicks(f, text);
            QTest::mouseClick(find<QPushButton>(e, "save"), Qt::LeftButton);
        };
        bool edited = false;
        QTimer::singleShot(300, [&] {
            auto *d = qobject_cast<NewNetworkDialog *>(QApplication::activeModalWidget());
            if (!d)
                qFatal("the form did not open");
            find<QLineEdit>(*d, "name")->setText("drawn");
            find<QRadioButton>(*d, "empty")->setChecked(true);
            auto *wait = new QTimer(qApp); /* for the editor, which opens by itself */
            QObject::connect(wait, &QTimer::timeout, [&, wait] {
                auto *e = qobject_cast<NetworkEditor *>(QApplication::activeModalWidget());
                if (!e)
                    return;
                wait->deleteLater();
                wait->stop();
                QTest::mouseClick(find<QPushButton>(*e, "addHost"), Qt::LeftButton);
                QTest::mouseClick(find<QPushButton>(*e, "addHost"), Qt::LeftButton);
                QTest::mouseClick(find<QPushButton>(*e, "save"), Qt::LeftButton);
                edited = true;
                e->reject();
            });
            wait->start(50);
            QTest::mouseClick(find<QPushButton>(*d, "create"), Qt::LeftButton);
        });
        find<QAction>(w, "newNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(edited, 10000);
        QTRY_VERIFY(hosts->rowCount() == 2 && find<QAction>(w, "editNet")->isEnabled());
        QVERIFY(mcf_lab_attach(&manager, "drawn", "host2", "web1"));
        QTRY_VERIFY(w.findChild<QComboBox *>("host2.int1") && find<QComboBox>(w, "host2.int1")->currentText() == "web1");
        edit([&](NetworkEditor &e) {
            auto *canvas = find<NetworkCanvas>(e, "canvas");
            canvas->select(2);
            type(e, "name", "web");
        });
        find<QAction>(w, "editNet")->trigger();
        QCOMPARE(netOf("web1"), "drawn/web.int1");
        edit([&](NetworkEditor &e) {
            find<NetworkCanvas>(e, "canvas")->select(2);
            QTest::mouseClick(find<QPushButton>(e, "remove"), Qt::LeftButton);
            QTest::mouseClick(find<QPushButton>(e, "save"), Qt::LeftButton);
        });
        find<QAction>(w, "editNet")->trigger();
        QCOMPARE(netOf("web1"), "nat");
        QTRY_VERIFY(hosts->rowCount() == 1 && find<QAction>(w, "deleteNet")->isEnabled());
        /* The right mouse button on the list has a menu, with which it can be deleted. */
        emit list->customContextMenuRequested(list->visualItemRect(list->item(0)).center());
        auto *listMenu = find<QMenu>(w, "mapMenu");
        QVERIFY(listMenu->isVisible() && listMenu->actions().contains(find<QAction>(w, "exportNet")));
        picture(*listMenu, "network-menu");
        answer(QMessageBox::Yes, &said);
        QVERIFY(listMenu->actions().contains(find<QAction>(w, "deleteNet")));
        listMenu->close();
        find<QAction>(w, "deleteNet")->trigger();
        QVERIFY(said.contains("cannot be undone"));
        QTRY_COMPARE_WITH_TIMEOUT(list->count(), 0, 5000);

        /* A mistake in the file is explained, with its line. */
        QFile bad(home.filePath("bad.topology"));
        QVERIFY(bad.open(QIODevice::WriteOnly) && bad.write("[global]\nversion=1\nname=Bad\n[hosts]\n-iface|int1\n") > 0);
        bad.close();
        answer(QMessageBox::Ok, &said);
        w.openNetwork(bad.fileName());
        QTRY_VERIFY(said.contains("line 5"));
        QCOMPARE(list->count(), 0);

        w.openNetwork(EXAMPLES "/small-network.topology");
        QTRY_COMPARE(list->count(), 1);
        QTRY_VERIFY(list->item(0)->text() == "small-network\nOff" && hosts->rowCount() == 3);
        auto box = [&](const char *name) { return find<QComboBox>(w, name); };
        auto choose = [&](const char *host, const QString &vm) {
            QComboBox *b = box(host);
            for (int i = 0; i < b->count(); i++)
                if (b->itemText(i).startsWith(vm)) {
                    b->setCurrentIndex(i);
                    emit b->activated(i);
                    return;
                }
            qFatal("%s is not offered", qPrintable(vm));
        };
        choose("server.int1", "web1");
        QTRY_COMPARE(netOf("web1"), "small-network/server.int1");
        QTRY_VERIFY(box("server.int1")->currentText() == "web1" && box("server.int1")->isEnabled());
        QCOMPARE(vms->item(1, 4)->text(), "Server Machine in small-network");

        /* Moving a VM, and replacing one with another. */
        choose("client.int1", "web1");
        QTRY_COMPARE(netOf("web1"), "small-network/client.int1");
        QTRY_VERIFY(box("client.int1")->currentText() == "web1" && box("client.int1")->isEnabled());
        choose("client.int1", "desktop1");
        QTRY_COMPARE(netOf("desktop1"), "small-network/client.int1");
        QCOMPARE(netOf("web1"), "nat");

        /* A new VM can be put at a free host from the beginning. */
        QTRY_VERIFY(box("client.int1")->currentText() == "desktop1");
        QTimer::singleShot(300, [this] {
            auto *d = qobject_cast<NewVmDialog *>(QApplication::activeModalWidget());
            if (!d)
                qFatal("the form did not open");
            auto *network = find<QComboBox>(*d, "network");
            QCOMPARE(network->count(), 3); /* the internet, and two free hosts */
            find<QLineEdit>(*d, "name")->setText("web2");
            d->setInstaller(iso);
            find<QCheckBox>(*d, "start")->setChecked(false);
            network->setCurrentIndex(network->findText("small-network, as Server Machine"));
            QCoreApplication::processEvents();
            auto *note = find<QLabel>(*d, "networkNote");
            if (note->width() < 300 || note->height() < note->heightForWidth(note->width()))
                qFatal("the note about the network is cut off");
            picture(*d, "new-in-network");
            QTest::mouseClick(find<QPushButton>(*d, "create"), Qt::LeftButton);
        });
        find<QAction>(w, "new")->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(netOf("web2"), "small-network/server.int1", 10000);
        QTRY_VERIFY(box("server.int1")->currentText() == "web2" && box("server.int1")->isEnabled());
        mcf_vm same{};
        qstrcpy(same.name, "web3");
        qstrcpy(same.iso, iso.toUtf8().constData());
        qstrcpy(same.net, "small-network/server.int1");
        QVERIFY(!mcf_vm_create(&manager, &same, 5, nullptr) && QString(manager.message).contains("already there"));
        QVERIFY(mcf_vm_delete(&manager, "web2"));
        QTRY_COMPARE_WITH_TIMEOUT(vms->rowCount(), 2, 5000);
        QTRY_VERIFY(box("client.int1")->currentText() == "desktop1" && box("client.int1")->isEnabled());
        choose("client.int1", "(none)");
        QTRY_COMPARE(netOf("desktop1"), "nat");
        QTRY_VERIFY(box("client.int1")->currentText() == "(none)");
        choose("client.int1", "desktop1");
        QTRY_COMPARE(netOf("desktop1"), "small-network/client.int1");
        QTRY_VERIFY(find<QAction>(w, "startNet")->isEnabled());

        find<QAction>(w, "startNet")->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(list->item(0)->text(), "small-network\nRunning", 15000);
        QVERIFY(mcf_lab_running(&manager, "small-network"));
        QCOMPARE(hosts->item(0, 2)->text(), "Not connected");
        QVERIFY(!find<QAction>(w, "deleteNet")->isEnabled() && !find<QAction>(w, "startNet")->isEnabled());
        QVERIFY(find<QAction>(w, "deleteNet")->toolTip().contains("Stop"));
        picture(w, "network");
        answer(QMessageBox::Ok, &said); /* it cannot be replaced while it is on */
        w.openNetwork(EXAMPLES "/small-network.topology");
        QVERIFY(said.contains("is on"));

        find<QAction>(w, "stopNet")->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(list->item(0)->text(), "small-network\nOff", 15000);
        QVERIFY(!mcf_lab_running(&manager, "small-network"));
        QTRY_VERIFY(find<QAction>(w, "deleteNet")->isEnabled());
        answer(QMessageBox::Yes, &said); /* replacing keeps the VMs in place */
        w.openNetwork(EXAMPLES "/small-network.topology");
        QVERIFY(said.contains("already"));
        QTRY_VERIFY(find<QAction>(w, "deleteNet")->isEnabled());
        QCOMPARE(netOf("desktop1"), "small-network/client.int1");

        w.openNetwork(EXAMPLES "/multi-cloud-relay.topology");
        QTRY_COMPARE_WITH_TIMEOUT(list->count(), 2, 10000);
        QTRY_VERIFY(list->currentRow() == 0 && find<QAction>(w, "startNet")->isEnabled());
        picture(w, "clouds");

        /* Recent ones: the networks here, and then the files they came from. */
        auto recent = [&w, this] {
            auto *menu = find<QMenu>(w, "recent");
            emit menu->aboutToShow();
            return menu->actions();
        };
        QCOMPARE(recent().size(), 5); /* with a line between */
        QCOMPARE(recent()[0]->text(), "multi-cloud-relay");
        QVERIFY(recent()[3]->text().endsWith("multi-cloud-relay.topology"));
        tabs->setCurrentIndex(0);
        recent()[1]->trigger();
        QVERIFY(tabs->currentIndex() == 1 && list->currentRow() == 1);
        QCOMPARE(recent()[0]->text(), "small-network");
        answer(QMessageBox::Cancel, &said);
        recent()[4]->trigger(); /* a file is opened again */
        QVERIFY(said.contains("already"));
        QString gone = home.filePath("gone.topology");
        QSettings().setValue("recentFiles", QStringList(gone));
        answer(QMessageBox::Ok, &said);
        recent()[3]->trigger();
        QVERIFY(said.contains("no longer there"));
        QCOMPARE(recent().size(), 2);

        /* A network of test hosts needs no virtual machines, and can test itself. */
        w.openNetwork(EXAMPLES "/three-routers.topology");
        QTRY_COMPARE_WITH_TIMEOUT(list->count(), 3, 10000);
        QTRY_VERIFY(list->currentRow() == 2 && find<QAction>(w, "startNet")->isEnabled());
        QVERIFY(!hosts->isVisible());
        QVERIFY(find<QLabel>(w, "networkAdvice")->text().contains("Press Start"));
        /* The editor saves, starts the network and opens the test window. */
        bool tested = false, done = false;
        edit([&](NetworkEditor &e) {
            auto *start = find<QPushButton>(e, "start");
            QVERIFY(start->text().contains("test") && start->isEnabled());
            auto *canvas = find<NetworkCanvas>(e, "canvas");
            const QPoint place = canvas->freeSpot(), s1 = placeDevices(*w.findChild<NetworkPage *>()->selected()->topology)[3].toPoint();
            QTest::mouseClick(find<QPushButton>(e, "addHost"), Qt::LeftButton);
            QTest::mouseClick(find<QPushButton>(e, "link"), Qt::LeftButton);
            QTest::mouseClick(canvas, Qt::LeftButton, {}, place);
            QTest::mouseClick(canvas, Qt::LeftButton, {}, s1);
            QTest::mouseClick(start, Qt::LeftButton);
        });
        auto *wait = new QTimer(qApp);
        QObject::connect(wait, &QTimer::timeout, [&, wait] {
            auto *d = w.findChild<DeviceDialog *>();
            if (!d || !d->isVisible())
                return;
            wait->stop();
            wait->deleteLater();
            tested = true;
            auto *result = find<QPlainTextEdit>(*d, "pingResult");
            auto *ping = find<QPushButton>(*d, "pingGo");
            auto *to = find<QComboBox>(*d, "pingTo");
            QCOMPARE(find<QComboBox>(*d, "device")->count(), 10); /* every device */
            QCOMPARE(find<QComboBox>(*d, "device")->currentText(), "Test Host 1");
            QVERIFY(find<QToolButton>(*d, "ping")->isChecked() && !find<QToolButton>(*d, "mac")->isVisible());
            QCOMPARE(to->currentText(), "Test Host 2 (10.0.2.10)");
            QTest::mouseClick(ping, Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(ping->isEnabled(), 10000);
            QCOMPARE(result->toPlainText().count("Reply from 10.0.2.10"), 4);
            picture(*d, "device-ping");
            QTest::mouseClick(find<QToolButton>(*d, "trace"), Qt::LeftButton);
            QVERIFY(!ping->isVisible());
            result = find<QPlainTextEdit>(*d, "traceResult");
            to = find<QComboBox>(*d, "traceTo");
            QCOMPARE(to->currentText(), "Test Host 2 (10.0.2.10)");
            QTest::mouseClick(find<QPushButton>(*d, "traceGo"), Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(ping->isEnabled(), 10000);
            QVERIFY(result->toPlainText().contains(QRegularExpression("1  10.0.1.1 .*\n 2  10.0.12.2 .*\n 3  10.0.2.10 ")));
            picture(*d, "device-trace");
            to->setEditText("10.0.9.9");
            QTest::mouseClick(find<QPushButton>(*d, "traceGo"), Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(ping->isEnabled(), 10000);
            QVERIFY(result->toPlainText().contains("no way to that network"));
            d->reject();
            done = true;
        });
        wait->start(50);
        find<QAction>(w, "editNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(tested && done, 40000);
        picture(w, "three-routers");
        /* Clicking a device on the map does the same, from that device. */
        QTRY_VERIFY(!w.findChild<DeviceDialog *>());
        auto *map = find<NetworkMap>(w, "map");
        auto spot = [&](const char *name) {
            const NetInfo *net = w.findChild<NetworkPage *>()->selected();
            const QList<QPointF> at = placeDevices(*net->topology);
            QRectF all = Drawing::boxAt(at[0]);
            for (const QPointF &p : at)
                all |= Drawing::boxAt(p);
            QPoint corner(qMax(0, (map->width() - map->sizeHint().width()) / 2), qMax(0, (map->height() - map->sizeHint().height()) / 2));
            for (int i = 0; i < at.size(); i++)
                if (!strcmp(net->topology->devices[i].name, name))
                    return corner + (at[i] - all.topLeft()).toPoint() + QPoint(Drawing::Margin, Drawing::Margin);
            qFatal("%s is not on the map", name);
        };
        auto click = [&](const char *name) { QTest::mouseClick(map, Qt::LeftButton, {}, spot(name)); };
        auto menuAt = [&](const char *name) {
            QContextMenuEvent event(QContextMenuEvent::Mouse, spot(name), map->mapToGlobal(spot(name)));
            QApplication::sendEvent(map, &event);
            return qobject_cast<QMenu *>(QApplication::activePopupWidget());
        };
        click("test3");
        auto *tester = w.findChild<DeviceDialog *>();
        QVERIFY(tester && find<QComboBox>(*tester, "device")->currentText() == "Test Host 3");
        auto *table = find<QTableWidget>(*tester, "table");
        auto *clear = find<QPushButton>(*tester, "clear");
        auto cell = [table](int row, int column) {
            QTableWidgetItem *item = table->item(row, column);
            return item ? item->text() : QString();
        };
        auto use = [&](const char *tool) { QTest::mouseClick(find<QToolButton>(*tester, tool), Qt::LeftButton); };
        click("r1"); /* the same window */
        QCOMPARE(w.findChildren<DeviceDialog *>().size(), 1);
        QCOMPARE(find<QComboBox>(*tester, "device")->currentText(), "Router 1");
        QString target = find<QComboBox>(*tester, "pingTo")->currentText();
        QVERIFY(target.startsWith("Test Host "));
        QTest::mouseClick(find<QPushButton>(*tester, "pingGo"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(find<QPushButton>(*tester, "pingGo")->isEnabled(), 10000);
        QCOMPARE(find<QPlainTextEdit>(*tester, "pingResult")->toPlainText().count("Reply from "), 4);
        /* A TCP ping goes to a virtual machine at first. Other devices have no open ports. */
        use("tcp");
        auto *tcpGo = find<QPushButton>(*tester, "tcpGo");
        auto *tcpResult = find<QPlainTextEdit>(*tester, "tcpResult");
        auto *port = find<QComboBox>(*tester, "tcpPort"), *tcpTo = find<QComboBox>(*tester, "tcpTo");
        QCOMPARE(tcpTo->currentText(), "Host 1");
        QCOMPARE(port->currentText(), "22 (SSH)");
        picture(*tester, "device-tcp");
        for (const char *wrong : {"", "0", "65536", "ssh"}) {
            port->setEditText(wrong);
            QTest::mouseClick(tcpGo, Qt::LeftButton);
            QVERIFY(tcpGo->isEnabled() && tcpResult->toPlainText().contains("from 1 to 65535"));
        }
        port->setEditText("443");
        tcpTo->setCurrentIndex(tcpTo->findText("Test Host 2", Qt::MatchStartsWith));
        QTest::mouseClick(tcpGo, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(tcpGo->isEnabled(), 15000);
        QCOMPARE(tcpResult->toPlainText().count(QRegularExpression("Reply from 10\\.0\\.2\\.10:443 in [0-9.]+ ms: closed")), 4);
        QVERIFY(!tcpResult->toPlainText().contains("did not answer")); /* a closed port is an answer */
        /* Its routing table: three networks of its own, and three behind the others. */
        use("routes");
        QTRY_COMPARE(table->rowCount(), 6);
        QVERIFY(!clear->isVisible() && table->columnCount() == 4);
        QCOMPARE(cell(0, 0) + cell(0, 1) + cell(0, 2) + cell(0, 3), "10.0.1.0/24(directly connected)int10");
        QCOMPARE(cell(3, 0) + cell(3, 1) + cell(3, 2) + cell(3, 3), "10.0.2.0/2410.0.12.2 (Router 2)int21");
        QVERIFY(find<QLabel>(*tester, "state")->text().contains("hop count"));
        picture(*tester, "device-routes");
        /* The ARP table fills with a ping, and can be cleared. */
        use("arp");
        QTRY_VERIFY(table->columnCount() == 5 && table->rowCount() > 0);
        QVERIFY(clear->isVisible() && cell(0, 0).startsWith("10.0.1") && cell(0, 1).startsWith("02:4d:43:"));
        QVERIFY(cell(0, 2).startsWith("Test Host") || cell(0, 2).startsWith("Router"));
        picture(*tester, "device-arp");
        QTest::mouseClick(clear, Qt::LeftButton);
        QTRY_COMPARE(table->rowCount(), 0);
        QVERIFY(find<QLabel>(*tester, "state")->text().startsWith("Empty"));
        /* The same table of another device, which updates by itself. */
        click("test1");
        QVERIFY(find<QToolButton>(*tester, "arp")->isChecked());
        QTest::mouseClick(clear, Qt::LeftButton);
        QTRY_VERIFY(find<QLabel>(*tester, "state")->text().startsWith("Empty") && !table->rowCount());
        const auto keep = [](void *, const char *) { return 1; };
        QVERIFY(mcf_lab_test(&manager, "three-routers", "test1", "10.0.2.10", MCF_PING, 0, keep, nullptr));
        QTRY_COMPARE_WITH_TIMEOUT(table->rowCount(), 1, 10000);
        QCOMPARE(cell(0, 0) + cell(0, 2), "10.0.1.1Router 1");
        /* A switch has one table, and a host none. */
        click("s1");
        QVERIFY(find<QToolButton>(*tester, "mac")->isChecked() && !find<QToolButton>(*tester, "ping")->isVisible());
        QTRY_VERIFY(table->columnCount() == 4 && table->rowCount() == 2);
        QStringList seen{cell(0, 2), cell(1, 2)};
        QVERIFY(seen.contains("Router 1") && seen.contains("Test Host 1") && cell(0, 0) != cell(1, 0));
        picture(*tester, "device-mac");
        QTest::mouseClick(clear, Qt::LeftButton);
        QTRY_COMPARE(table->rowCount(), 0);
        /* A host has a virtual machine, which can be created and changed while the network is on. */
        click("host1");
        auto *hostVm = find<QComboBox>(*tester, "hostVm");
        auto *hostCreate = find<QPushButton>(*tester, "hostCreate");
        auto *hostStart = find<QToolButton>(*tester, "host-start");
        auto *hostSettings = find<QToolButton>(*tester, "host-settings");
        auto *hostState = find<QLabel>(*tester, "hostState");
        auto pick = [](QComboBox *b, const QString &text) {
            for (int i = 0; i < b->count(); i++)
                if (b->itemText(i).startsWith(text)) {
                    b->setCurrentIndex(i);
                    emit b->activated(i);
                    return;
                }
            qFatal("%s is not offered", qPrintable(text));
        };
        QVERIFY(hostCreate->isVisible() && !hostStart->isVisible() && !find<QToolButton>(*tester, "ping")->isVisible());
        QCOMPARE(hostVm->currentText(), "(none)");
        picture(*tester, "host-empty");
        auto fillForm = [this](const char *name, bool cancel) {
            QTimer::singleShot(300, [this, name, cancel] {
                auto *d = qobject_cast<NewVmDialog *>(QApplication::activeModalWidget());
                if (!d)
                    qFatal("the form did not open");
                if (!find<QComboBox>(*d, "network")->currentText().contains("three-routers, as Host 1"))
                    qFatal("the form is not for this host");
                find<QLineEdit>(*d, "name")->setText(name);
                d->setInstaller(iso);
                find<QCheckBox>(*d, "start")->setChecked(false);
                if (cancel)
                    d->reject();
                else
                    QTest::mouseClick(find<QPushButton>(*d, "create"), Qt::LeftButton);
            });
        };
        QVERIFY(!find<QAction>(w, "startVms")->isEnabled()); /* there are none */
        QVERIFY(!find<QAction>(w, "shutDownVms")->isEnabled());
        fillForm("inhost", false);
        QTest::mouseClick(hostCreate, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(netOf("inhost"), "three-routers/host1.int1", 10000);
        QTRY_VERIFY_WITH_TIMEOUT(hostStart->isVisible() && hostStart->isEnabled(), 5000);
        QVERIFY(!hostCreate->isVisible() && hostSettings->isEnabled() && !find<QToolButton>(*tester, "host-shutdown")->isEnabled());
        QCOMPARE(hostVm->currentText(), "inhost");
        QCOMPARE(hostState->text(), "inhost: Off");
        QVERIFY(find<QAction>(w, "startVms")->isEnabled());
        QVERIFY(find<QLabel>(*tester, "hostCable")->text().contains("Not connected"));
        QCOMPARE(find<QAction>(w, "stopNet")->isEnabled(), true); /* the network stayed on */
        picture(*tester, "host-off");
        /* Its settings, and the installer. */
        QTimer::singleShot(300, [] {
            auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!d || !d->windowTitle().contains("inhost"))
                qFatal("the settings did not open");
            d->findChild<QDoubleSpinBox *>()->setValue(1);
            d->accept();
        });
        QTest::mouseClick(hostSettings, Qt::LeftButton);
        QTRY_VERIFY(find<QLabel>(*tester, "hostCable")->text().startsWith("1 GB of memory"));
        QTRY_VERIFY(find<QPushButton>(*tester, "hostInstalled")->isVisible());
        QTest::mouseClick(find<QPushButton>(*tester, "hostInstalled"), Qt::LeftButton);
        QTRY_VERIFY(!find<QPushButton>(*tester, "hostInstalled")->isVisible() && hostStart->isEnabled());
        if (qEnvironmentVariableIsSet("MCF_TEST_START")) { /* opens a window of QEMU, so only when asked */
            find<QAction>(w, "startVms")->trigger();
            QTRY_COMPARE_WITH_TIMEOUT(hostState->text(), "inhost: Running", 20000);
            QVERIFY(!find<QAction>(w, "startVms")->isEnabled());
            QTRY_VERIFY(find<QAction>(w, "shutDownVms")->isEnabled());
            answer(QMessageBox::Yes, &said);
            find<QAction>(w, "shutDownVms")->trigger();
            QVERIFY(said.contains("Shut down inhost?"));
            QTRY_VERIFY(hostState->text().contains("hutting down"));
            QVERIFY(!hostStart->isEnabled() && !hostSettings->isEnabled() && !hostVm->isEnabled());
            QTRY_VERIFY(find<QLabel>(*tester, "hostCable")->text().contains("Connected"));
            picture(*tester, "host-on");
            QTRY_VERIFY(find<QToolButton>(*tester, "host-poweroff")->isEnabled());
            answer(QMessageBox::Yes, &said);
            QTest::mouseClick(find<QToolButton>(*tester, "host-poweroff"), Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(hostStart->isEnabled(), 20000);
        }
        /* Another one instead, from the window or from the table; or a new one instead. */
        pick(hostVm, "web1");
        QTRY_COMPARE(netOf("web1"), "three-routers/host1.int1");
        QCOMPARE(netOf("inhost"), "nat");
        QTRY_VERIFY(hostVm->currentText() == "web1" && hostVm->isEnabled());
        fillForm("cancelled", true);
        pick(hostVm, "Create a virtual machine");
        QTRY_VERIFY(!QApplication::activeModalWidget() && hostVm->currentText() == "web1");
        QTest::qWait(400);
        QCOMPARE(netOf("web1"), "three-routers/host1.int1");
        QTRY_VERIFY(box("host1.int1")->isEnabled());
        fillForm("second", false);
        pick(box("host1.int1"), "Create a virtual machine");
        QTRY_COMPARE_WITH_TIMEOUT(netOf("second"), "three-routers/host1.int1", 10000);
        QCOMPARE(netOf("web1"), "nat");
        QTRY_VERIFY(hostState->text() == "second: Off" && hostStart->isEnabled());
        QMenu *hostMenu = menuAt("host1");
        QVERIFY(hostMenu && hostMenu->actions()[0]->text() == "Open Host 1..." && hostMenu->actions()[2]->text() == "Start second");
        QVERIFY(hostMenu->actions()[2]->isEnabled() && !hostMenu->actions()[3]->isEnabled());
        hostMenu->close();
        for (const char *name : {"second", "inhost"}) {
            pick(hostVm, name);
            QTRY_VERIFY(hostState->text().startsWith(name) && hostStart->isEnabled());
            answer(QMessageBox::Yes, &said);
            for (QAction *a : find<QToolButton>(*tester, "host-more")->menu()->actions())
                if (a->text().contains("Delete"))
                    a->trigger();
            QTRY_COMPARE_WITH_TIMEOUT(netOf(name), "?", 5000);
            QTRY_VERIFY(hostCreate->isVisible() && hostVm->isEnabled());
        }
        click("r1");
        QVERIFY(find<QToolButton>(*tester, "ping")->isVisible());
        /* A link can be changed while the network is on: here, from Router 1 to its switch. */
        const QPoint wire = (spot("r1") + spot("s1")) / 2;
        QTest::mouseClick(map, Qt::LeftButton, {}, wire);
        auto *linker = w.findChild<LinkDialog *>();
        QVERIFY(linker && find<QComboBox>(*linker, "link")->currentText().contains("Router 1"));
        QVERIFY(find<QComboBox>(*linker, "link")->currentText().contains("Switch 1"));
        auto *delay = find<QDoubleSpinBox>(*linker, "delay"), *loss = find<QDoubleSpinBox>(*linker, "loss");
        auto *use_ = find<QPushButton>(*linker, "apply"), *cable = find<QPushButton>(*linker, "cable");
        auto now = [this] {
            QStringList lines;
            auto keepLines = [](void *all, char *line) { static_cast<QStringList *>(all)->append(line); };
            mcf_lab_request(&manager, "three-routers", "links", keepLines, &lines);
            return lines.filter("link|s1.").filter("|r1.").value(0).section('|', 3, 3);
        };
        QTRY_VERIFY(delay->isEnabled() && delay->value() == 0 && !use_->isEnabled());
        QCOMPARE(now(), "no impairment");
        delay->setValue(25);
        find<QDoubleSpinBox>(*linker, "bandwidth")->setValue(10);
        QCOMPARE(find<QDoubleSpinBox>(*linker, "mtu")->value(), 1500.0);
        find<QDoubleSpinBox>(*linker, "mtu")->setValue(1300);
        QTest::qWait(1500); /* what was typed stays until it is used */
        QVERIFY(delay->value() == 25 && use_->isEnabled() && now() == "no impairment");
        picture(*linker, "link");
        QTest::mouseClick(use_, Qt::LeftButton);
        QTRY_COMPARE(now(), "delay=25ms bandwidth=10mbps mtu=1300");
        QTRY_VERIFY(delay->isEnabled() && !use_->isEnabled() && delay->value() == 25);
        const auto noLine = [](void *, const char *) { return 1; };
        QTRY_VERIFY(find<QLabel>(*linker, "linkCounts")->text().contains("delivered"));
        QTest::mouseClick(cable, Qt::LeftButton);
        QTRY_COMPARE(now(), "down");
        QTRY_VERIFY(find<QLabel>(*linker, "linkState")->text().contains("unplugged") && !delay->isEnabled() && cable->isEnabled());
        QVERIFY(!mcf_lab_test(&manager, "three-routers", "test1", "10.0.1.1", MCF_TRACE, 0, noLine, nullptr));
        picture(*linker, "link-unplugged");
        QTest::mouseClick(cable, Qt::LeftButton);
        QTRY_COMPARE(now(), "delay=25ms bandwidth=10mbps mtu=1300");
        QTRY_VERIFY(delay->isEnabled() && delay->value() == 25);
        /* Changes made elsewhere, such as by a script, are shown too; and all can be undone. */
        QVERIFY(mcf_lab_request(&manager, "three-routers", "link|r1.int1|loss=2%", nullptr, nullptr));
        QTRY_COMPARE_WITH_TIMEOUT(loss->value(), 2.0, 5000);
        QTest::mouseClick(find<QPushButton>(*linker, "reset"), Qt::LeftButton);
        QTRY_COMPARE(now(), "no impairment");
        QTRY_VERIFY(delay->isEnabled() && delay->value() == 0 && loss->value() == 0);
        /* Its traffic can be recorded, for Wireshark. */
        auto *record = find<QPushButton>(*linker, "record");
        QVERIFY(record->isEnabled() && !find<QPushButton>(*linker, "openRecording")->isEnabled());
        const QDir tapes(home.filePath("tapes")); /* not in the real documents */
        QSettings().setValue("recordingFolder", tapes.path());
        QTest::mouseClick(record, Qt::LeftButton);
        QTRY_VERIFY(find<QLabel>(*linker, "recorded")->text().contains("Recording: 0 frames"));
        QVERIFY(mcf_lab_test(&manager, "three-routers", "test1", "10.0.1.1", MCF_PING, 0, noLine, nullptr));
        QTRY_VERIFY(!find<QLabel>(*linker, "recorded")->text().contains(": 0 frames"));
        picture(*linker, "link-recording");
        QTest::mouseClick(record, Qt::LeftButton);
        QTRY_VERIFY(find<QLabel>(*linker, "recorded")->text().startsWith("Saved in") && record->isEnabled());
        const QStringList tape = tapes.entryList({"three-routers s1.*.pcap", "three-routers r1.*.pcap"});
        QVERIFY(tape.size() == 1 && QFileInfo(tapes.filePath(tape[0])).size() > 24 + 8 * (16 + 42));
        QVERIFY(find<QPushButton>(*linker, "openRecording")->isEnabled());
        /* Closing the window ends a recording. One that is full ends by itself. */
        QVERIFY(mcf_lab_request(&manager, "three-routers", ("capture|r2.int1|" + home.filePath("full.pcap") + "|300").toUtf8().constData(), nullptr, nullptr));
        QVERIFY(mcf_lab_test(&manager, "three-routers", "test2", "10.0.2.1", MCF_PING, 0, noLine, nullptr));
        QVERIFY(QFileInfo(home.filePath("full.pcap")).size() < 500);
        QVERIFY(!mcf_lab_request(&manager, "three-routers", "capture|r2.int1", nullptr, nullptr));
        /* The statistics begin when their page is opened, and see what a link does. */
        auto *stats = find<QTableWidget>(w, "statsLinks");
        QCOMPARE(stats->rowCount(), 0);
        QVERIFY(mcf_lab_request(&manager, "three-routers", "link|r1.int1|delay=25ms|bandwidth=1mbps", nullptr, nullptr));
        tabs->setCurrentIndex(2);
        QCOMPARE(find<QComboBox>(w, "statsNetwork")->currentText(), "three-routers");
        QTRY_VERIFY(stats->rowCount() >= 9);
        int limited = -1;
        for (int i = 0; i < stats->rowCount(); i++)
            if (stats->item(i, 2)->text() != "no limit")
                limited = limited < 0 ? i : 1000;
        QVERIFY(limited >= 0 && limited < 1000 && stats->item(limited, 0)->text().contains("Router 1") && stats->item(limited, 0)->text().contains("Switch 1"));
        stats->selectRow(limited);
        QTRY_COMPARE(stats->item(limited, 1)->text(), "0 bps");
        QCOMPARE(stats->item(limited, 3)->text(), "-"); /* no frames, no latency */
        QVERIFY(mcf_lab_test(&manager, "three-routers", "test1", "10.0.1.1", MCF_PING, 0, noLine, nullptr));
        QTRY_VERIFY(stats->item(limited, 3)->text().startsWith("2") && stats->item(limited, 3)->text().endsWith(" ms"));
        QVERIFY(stats->item(limited, 1)->text() != "0 bps" && stats->item(limited, 2)->text().endsWith("%"));
        QTRY_VERIFY(find<QWidget>(*find<QWidget>(w, "statsGraphs"), "traffic")->accessibleDescription().contains("highest"));
        picture(w, "statistics");
        find<QPushButton>(w, "statsPause")->click();
        QVERIFY(find<QLabel>(w, "statsState")->text().startsWith("Paused"));
        find<QPushButton>(w, "statsPause")->click();
        linker->choose("r2.int1");
        find<QPushButton>(w, "statsChange")->click();
        QVERIFY(find<QComboBox>(*linker, "link")->currentText().contains("Switch 1"));
        /* The window of the link has the same graphs, with what was measured before. */
        linker->choose("r1.int1");
        find<QTabWidget>(*linker, "linkTabs")->setCurrentIndex(1);
        auto *curve = find<QWidget>(*find<QWidget>(*linker, "linkGraphs"), "traffic");
        QTRY_VERIFY(curve->accessibleDescription().contains("bps") && !curve->accessibleDescription().contains("highest 0 bps"));
        picture(*linker, "link-statistics");
        find<QPushButton>(*linker, "linkPause")->click();
        QVERIFY(find<QPushButton>(w, "statsPause")->isChecked() && find<QLabel>(w, "statsState")->text().startsWith("Paused"));
        find<QPushButton>(*linker, "linkPause")->click();
        QVERIFY(!find<QPushButton>(w, "statsPause")->isChecked());
        find<QTabWidget>(*linker, "linkTabs")->setCurrentIndex(0);
        QVERIFY(mcf_lab_request(&manager, "three-routers", "link|r1.int1|reset", nullptr, nullptr));
        QTRY_COMPARE(stats->item(limited, 2)->text(), "no limit");
        tabs->setCurrentIndex(1);
        /* A host that asks its router a lot and never takes the answers is too busy. */
        linker->choose("host1.int1");
        QVERIFY(find<QComboBox>(*linker, "link")->currentText().contains("Host 1"));
        auto *busy = find<QLabel>(*linker, "linkBusy");
        QVERIFY(!busy->isVisible());
        QTest::qWait(1700);
        QVERIFY(!find<QLabel>(*tester, "hostCable")->text().contains("missed"));
        mcf_socket plug = mcf_net_connect_file((home.path() + "/networks/three-routers/host1.int1.sock").toUtf8().constData());
        QVERIFY(plug != MCF_NO_SOCKET);
        const QByteArray question = QByteArray::fromHex("0000002a" "ffffffffffff" "020000000032" "0806"
                                                        "0001080006040001" "020000000032" "0a000132" "000000000000" "0a000101").repeated(1000);
        qsizetype sent = 0;
        QTimer asking;
        connect(&asking, &QTimer::timeout, this, [&] {
            for (int n, i = 0; i < 20 && (n = mcf_net_send(plug, question.constData() + sent, size_t(question.size() - sent))) > 0; i++)
                sent = (sent + n) % question.size();
        });
        asking.start(5);
        QTRY_VERIFY_WITH_TIMEOUT(busy->isVisible(), 20000);
        QVERIFY(busy->text().contains("Too busy: Host 1."));
        QTRY_VERIFY(find<QLabel>(*linker, "linkCounts")->text().contains("too busy to take"));
        picture(*linker, "link-busy");
        asking.stop();
        mcf_net_close(plug);
        QTRY_VERIFY_WITH_TIMEOUT(!busy->isVisible(), 10000);
        QVERIFY(find<QLabel>(*linker, "linkCounts")->text().contains("too busy to take")); /* what happened stays */
        /* The right button has a menu, also at a switch. */
        QMenu *menu = menuAt("test2");
        QVERIFY(menu && menu->actions()[0]->text() == "Ping..." && menu->actions()[1]->text() == "TCP ping..." && menu->actions()[3]->text() == "Traffic..." && menu->actions()[4]->text() == "Routing table...");
        menu->actions()[4]->trigger();
        menu->close();
        QCOMPARE(find<QComboBox>(*tester, "device")->currentText(), "Test Host 2");
        QTRY_COMPARE(table->rowCount(), 2);
        QCOMPARE(cell(1, 0) + cell(1, 1) + cell(1, 3), "0.0.0.0/0 (everything else)10.0.2.1 (Router 2)-");
        menu = menuAt("s1");
        QVERIFY(menu && menu->actions()[0]->text() == "MAC address table..." && menu->actions()[1]->isSeparator());
        menu->close();
        /* While the network is off, one click only explains, and two turn it on. */
        find<QAction>(w, "stopNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(find<QAction>(w, "startNet")->isEnabled(), 15000);
        /* The window stays open, and says so. A host's virtual machine needs no network to be chosen. */
        auto *turnOn = find<QPushButton>(*tester, "turnOn");
        QTRY_VERIFY(turnOn->isVisible() && turnOn->isEnabled());
        QVERIFY(!delay->isEnabled() && find<QLabel>(*linker, "linkState")->text().contains("off"));
        linker->close();
        QTRY_VERIFY(!w.findChild<LinkDialog *>());
        QTest::mouseClick(map, Qt::LeftButton, {}, wire);
        QVERIFY(!w.findChild<LinkDialog *>() && QToolTip::text().contains("Press Edit"));
        tester->close();
        QTRY_VERIFY(!w.findChild<DeviceDialog *>());
        click("host1");
        tester = w.findChild<DeviceDialog *>();
        QVERIFY(tester && find<QPushButton>(*tester, "hostCreate")->isVisible());
        QVERIFY(find<QAction>(w, "startNet")->isEnabled());
        QTest::mouseClick(find<QPushButton>(*tester, "turnOn"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(find<QAction>(w, "stopNet")->isEnabled(), 15000);
        QVERIFY(w.findChild<DeviceDialog *>() == tester && !find<QPushButton>(*tester, "turnOn")->isVisible());
        find<QAction>(w, "stopNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(find<QAction>(w, "startNet")->isEnabled(), 15000);
        tester->close();
        QTRY_VERIFY(!w.findChild<DeviceDialog *>());
        click("test3");
        QVERIFY(QToolTip::text().contains("Double-click") && find<QAction>(w, "startNet")->isEnabled());
        menu = menuAt("test3");
        QVERIFY(menu && menu->actions()[0]->text() == "Turn on and open Test Host 3...");
        menu->close();
        QTest::mouseDClick(map, Qt::LeftButton, {}, spot("test3"));
        QTRY_VERIFY_WITH_TIMEOUT(w.findChild<DeviceDialog *>(), 15000);
        QCOMPARE(find<QComboBox>(*w.findChild<DeviceDialog *>(), "device")->currentText(), "Test Host 3");
        /* Editing a network that is on turns it off first. */
        edited = false;
        QTimer::singleShot(0, [&] { answer(QMessageBox::Yes, &said); });
        auto *again = new QTimer(qApp);
        QObject::connect(again, &QTimer::timeout, [&, again] {
            if (auto *e = qobject_cast<NetworkEditor *>(QApplication::activeModalWidget())) {
                again->stop();
                again->deleteLater();
                edited = true;
                e->reject();
            }
        });
        again->start(50);
        QTRY_VERIFY(find<QAction>(w, "editNet")->isEnabled());
        find<QAction>(w, "editNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(edited, 15000);
        QVERIFY(said.contains("only be changed while it is off") && !mcf_lab_running(&manager, "three-routers"));
        QTRY_VERIFY_WITH_TIMEOUT(find<QAction>(w, "deleteNet")->isEnabled(), 15000);

        for (int left = 2; left >= 0; left--) {
            QTRY_VERIFY(find<QAction>(w, "deleteNet")->isEnabled());
            answer(QMessageBox::Yes, &said);
            find<QAction>(w, "deleteNet")->trigger();
            QTRY_COMPARE_WITH_TIMEOUT(list->count(), left, 5000);
        }
        QCOMPARE(netOf("desktop1"), "nat");
        QVERIFY(!QDir(home.filePath("networks/small-network")).exists());
        QVERIFY(find<QPushButton>(w, "openFirst")->isVisible());
    }

    /* Test hosts, in the editor and while their network is on. */
    void traffic()
    {
        /* Renaming a device takes the traffic to it along, and removing it ends that. */
        auto t = QSharedPointer<mcf_topology>::create();
        Design d;
        const int s1 = d.add(MCF_SWITCH, {100, 100}), a = d.add(MCF_TEST, {100, 200}), b = d.add(MCF_TEST, {300, 200}), h = d.add(MCF_HOST, {500, 200});
        for (int x : {a, b, h})
            QCOMPARE(d.connect(s1, x), QString());
        QVERIFY(d.find(a)->ifaces[0].address != d.find(b)->ifaces[0].address);
        QCOMPARE(d.find(a)->label, "Test Host 1");
        d.find(a)->flows = {d.flow({"one", "test2", "udp", "rate=2mbps"}), d.flow({"two", "host1.int1", "icmp"}), d.flow({"three", "192.168.0.77", "udp"})};
        QCOMPARE(check(d, t.data()), QString());
        QVERIFY(t->stream_count == 3 && t->listener_count == 4);
        d.find(b)->name = "sink";
        d.find(h)->name = "pc";
        QVERIFY(d.text().contains("-send|one|sink|udp|rate=2mbps\n-send|two|pc.int1|icmp\n-send|three|192.168.0.77|udp\n-listen|udp|5001\n-listen|tcp|5001\n"));
        QCOMPARE(check(d, t.data()), QString());
        QCOMPARE(Design::read(d.text(), *t).text(), d.text());
        d.remove(h);
        QVERIFY(d.find(a)->flows.size() == 2 && !d.text().contains("|two|"));
        QCOMPARE(check(d, t.data()), QString());

        /* Files from before there were test hosts, and what is saved then. */
        const QByteArray old = "[global]\nversion=1\n[echo-hosts]\na|A\n-iface|int1|address=10.0.0.1/24\n[traffic-hosts]\nb|B\n"
                               "-iface|int1|address=10.0.0.2/24\n-send|x|a|udp\n[links]\na.int1|b.int1\n";
        QVERIFY(mcf_topology_parse(t.data(), old.constData()));
        const Design modern = Design::read(old, *t);
        QVERIFY(modern.devices[0].type == MCF_TEST && modern.devices[1].type == MCF_TEST && modern.devices[1].flows.size() == 1);
        QVERIFY(modern.text().count("-hosts]") == 1 && modern.text().contains("[test-hosts]\na|A\n"));
        QCOMPARE(check(modern, t.data()), QString());

        /* The editor's panel has a box for each. */
        NetworkEditor e("my-net", d, {}, [](const Design &, const Design &) { return QString(); });
        e.show();
        find<NetworkCanvas>(e, "canvas")->select(a);
        QTRY_VERIFY(e.findChild<QToolButton *>("flow-one"));
        form("flowForm", [this](QDialog &f) {
            QVERIFY(find<QComboBox>(f, "flowTo")->findText("Test Host 2") >= 0 && find<QComboBox>(f, "flowTo")->findText("Test Host 1") < 0);
            QCOMPARE(find<QLineEdit>(f, "flowName")->text(), "stream1");
            QVERIFY(!find<QCheckBox>(f, "flowSix")->isEnabled()); /* this network has no IPv6 */
            find<QDoubleSpinBox>(f, "flowRate")->setValue(0.5);
            find<QDoubleSpinBox>(f, "flowTotal")->setValue(12.5);
            find<QSpinBox>(f, "flowFrom")->setValue(7000);
            picture(f, "flow-form");
        });
        QTest::mouseClick(find<QPushButton>(e, "addFlow"), Qt::LeftButton);
        QTRY_VERIFY(e.findChild<QToolButton *>("flow-stream1"));
        QCOMPARE(find<QToolButton>(e, "flow-stream1")->text(), "UDP to Test Host 2, port 5001, 500 kbps, 12.5 MB in total");
        find<QToolButton>(e, "flow-stream1")->setChecked(true);
        picture(e, "editor-traffic");
        form("flowForm", [this](QDialog &f) {
            QVERIFY(find<QDoubleSpinBox>(f, "flowTotal")->value() == 12.5 && find<QSpinBox>(f, "flowFrom")->value() == 7000);
            find<QComboBox>(f, "flowKind")->setCurrentIndex(1);
            QVERIFY(!find<QSpinBox>(f, "flowPort")->isEnabled());
        });
        QTest::mouseClick(find<QPushButton>(e, "change-flow-stream1"), Qt::LeftButton);
        QTRY_COMPARE(find<QToolButton>(e, "flow-stream1")->text(), "ICMP to Test Host 2, 500 kbps, 12.5 MB in total");
        form("flowForm", [this](QDialog &f) {
            find<QComboBox>(f, "flowKind")->setCurrentIndex(2);
            QVERIFY(find<QDoubleSpinBox>(f, "flowRate")->text() == "as fast as it can" && find<QSpinBox>(f, "flowPort")->isEnabled());
            find<QComboBox>(f, "flowControl")->setCurrentIndex(1);
            picture(f, "flow-tcp");
        });
        QTest::mouseClick(find<QPushButton>(e, "change-flow-stream1"), Qt::LeftButton);
        QTRY_COMPARE(find<QToolButton>(e, "flow-stream1")->text(), "TCP Reno to Test Host 2, port 5001, as fast as it can, 12.5 MB in total");
        form("listenerForm", [this](QDialog &f) {
            find<QComboBox>(f, "flowKind")->setCurrentIndex(1);
            find<QSpinBox>(f, "flowPort")->setValue(8080);
        });
        QTest::mouseClick(find<QPushButton>(e, "addListener"), Qt::LeftButton);
        QTRY_VERIFY(e.findChild<QToolButton *>("listener-tcp-8080"));
        QTest::mouseClick(find<QPushButton>(e, "drop-flow-stream1"), Qt::LeftButton);
        QTRY_VERIFY(!e.findChild<QToolButton *>("flow-stream1"));
        e.hide();

        /* A port that goes on to another device, whose name can change. */
        form("forwardForm", [this](QDialog &f) {
            find<QSpinBox>(f, "flowPort")->setValue(8081);
            picture(f, "forward-form");
        });
        QTest::mouseClick(find<QPushButton>(e, "addForward"), Qt::LeftButton);
        QTRY_VERIFY(e.findChild<QToolButton *>("forward-tcp-8081"));
        QCOMPARE(find<QToolButton>(e, "forward-tcp-8081")->text(), "TCP port 8081 goes on to Test Host 2, port 80");
        form("forwardForm", [this](QDialog &f) { find<QSpinBox>(f, "forwardToPort")->setValue(81); });
        find<QToolButton>(e, "forward-tcp-8081")->setChecked(true);
        QTest::mouseClick(find<QPushButton>(e, "change-forward-tcp-8081"), Qt::LeftButton);
        QTRY_VERIFY(find<QToolButton>(e, "forward-tcp-8081")->text().endsWith("port 81"));
        d.find(a)->forwards = {d.forward({"udp", "53", "sink", "5353"})};
        d.find(b)->name = "renamed";
        QVERIFY(d.text().contains("-forward|udp|53|renamed|5353\n"));
        QCOMPARE(check(d, t.data()), QString());
        QVERIFY(t->forward_count == 1 && Design::read(d.text(), *t).text() == d.text());
        d.remove(b);
        QVERIFY(d.find(a)->forwards.isEmpty() && !check(d, t.data()).contains("device"));

        /* A real network: 5 Mbps and a TCP stream through a link of 10. */
        QString said;
        MainWindow w(manager);
        w.show();
        w.openNetwork(EXAMPLES "/cross-traffic.topology");
        QTRY_VERIFY(w.findChild<NetworkPage *>()->selected() && find<QAction>(w, "startNet")->isEnabled());
        find<QAction>(w, "startNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(find<QAction>(w, "stopNet")->isEnabled(), 15000);
        QTRY_VERIFY(w.findChild<NetworkPage *>()->selected()->running);
        picture(w, "traffic-map");
        emit w.findChild<NetworkPage *>()->deviceClicked("video");
        auto *dialog = w.findChild<DeviceDialog *>();
        QVERIFY(dialog && find<QToolButton>(*dialog, "flows")->isVisible() && find<QToolButton>(*dialog, "flows")->isChecked());
        auto *table = find<QTableWidget>(*dialog, "trafficTable");
        auto cell = [table](int row, int column) { return table->item(row, column) ? table->item(row, column)->text() : QString(); };
        QTRY_COMPARE(table->rowCount(), 1);
        QCOMPARE(cell(0, 1), "UDP to Consumer, port 5001, 5.0 Mbps");
        QCOMPARE(cell(0, 6), "0 B"); /* nothing begins by itself */
        QTest::mouseClick(find<QPushButton>(*dialog, "switch-film"), Qt::LeftButton);
        QTRY_VERIFY(cell(0, 2) == "5.0 Mbps");
        QTRY_VERIFY(find<QLabel>(*dialog, "trafficState")->text().contains("nothing listens at that port"));
        QTest::mouseClick(find<QPushButton>(*dialog, "trafficStart"), Qt::LeftButton);
        QTRY_VERIFY(!find<QLabel>(*dialog, "trafficState")->text().contains("nothing listens"));
        QTRY_VERIFY(cell(0, 3).endsWith("Mbps") && cell(0, 5).endsWith(" ms"));
        /* One more, added while it is on. */
        form("flowForm", [this](QDialog &f) {
            auto *to = find<QComboBox>(f, "flowTo");
            to->setCurrentIndex(to->findText("Router 2"));
            find<QComboBox>(f, "flowKind")->setCurrentIndex(1);
            find<QLineEdit>(f, "flowName")->setText("extra");
            find<QCheckBox>(f, "flowAuto")->setChecked(true);
        });
        QTest::mouseClick(find<QPushButton>(*dialog, "trafficSend"), Qt::LeftButton);
        QTRY_COMPARE(table->rowCount(), 2);
        QTRY_VERIFY(cell(1, 2).endsWith("Mbps") || cell(1, 2).endsWith("kbps"));
        QTest::qWait(3000);
        picture(*dialog, "device-traffic");
        table->selectRow(1);
        QTest::mouseClick(find<QPushButton>(*dialog, "trafficRemove"), Qt::LeftButton);
        QTRY_COMPARE(table->rowCount(), 1);
        /* It can relay too: what the other one sends here goes on to the consumer. */
        form("forwardForm", [this](QDialog &f) {
            auto *to = find<QComboBox>(f, "flowTo");
            to->setCurrentIndex(to->findText("Consumer"));
            find<QSpinBox>(f, "forwardToPort")->setValue(6000);
        });
        QTest::mouseClick(find<QPushButton>(*dialog, "trafficForward"), Qt::LeftButton);
        QTRY_COMPARE(table->rowCount(), 2);
        QCOMPARE(cell(0, 1), "TCP port 8080 goes on to Consumer, port 6000");
        QVERIFY(mcf_lab_request(&manager, "cross-traffic", "traffic|send|bulk|hop|video|tcp|port=8080|start=auto", nullptr, nullptr));
        QTRY_VERIFY_WITH_TIMEOUT(cell(0, 2).endsWith("Mbps") && cell(0, 6).endsWith("MB"), 20000);
        picture(*dialog, "device-relay");
        QTest::mouseClick(find<QPushButton>(*dialog, "switch-tcp/8080"), Qt::LeftButton);
        QTRY_COMPARE(find<QPushButton>(*dialog, "switch-tcp/8080")->text(), "Start");
        QVERIFY(mcf_lab_request(&manager, "cross-traffic", "traffic|remove|bulk|hop", nullptr, nullptr));
        /* TCP takes what is left, and its window is drawn. */
        QVERIFY(!find<QWidget>(*dialog, "windowGraph")->isVisible());
        dialog->choose("bulk");
        QTRY_COMPARE(table->rowCount(), 2);
        QCOMPARE(cell(0, 1), "TCP CUBIC to Consumer, port 6000, as fast as it can");
        auto *graph = find<QWidget>(*dialog, "windowGraph");
        QTRY_VERIFY(graph->isVisible() && graph->accessibleDescription().contains("copy: window: now"));
        QTRY_VERIFY(find<QLabel>(*dialog, "trafficState")->text().contains("congestion avoidance") || find<QLabel>(*dialog, "trafficState")->text().contains("recovery"));
        QTest::qWait(12000);
        picture(*dialog, "device-tcp-window");
        dialog->choose("sink");
        QTRY_COMPARE(table->rowCount(), 2);
        QVERIFY(!graph->isVisible());
        QTRY_VERIFY(cell(0, 1) == "Listens at UDP port 5001" && cell(0, 3).endsWith("Mbps"));
        picture(*dialog, "device-consumer");
        QTest::mouseClick(find<QPushButton>(*dialog, "trafficStop"), Qt::LeftButton);
        QTRY_COMPARE(find<QPushButton>(*dialog, "switch-udp/5001")->text(), "Start");
        /* Its other tools are those of a test host. */
        dialog->choose(Tool::Routes);
        QTRY_COMPARE(find<QTableWidget>(*dialog, "table")->rowCount(), 2);
        find<QAction>(w, "stopNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(find<QAction>(w, "deleteNet")->isEnabled(), 15000);
        answer(QMessageBox::Yes, &said);
        find<QAction>(w, "deleteNet")->trigger();
        QTRY_VERIFY(!w.findChild<DeviceDialog *>());
        QTRY_VERIFY(!w.findChild<NetworkPage *>()->selected());
    }

    /* What traffic costs: in the editor, and while it grows. */
    void egress()
    {
        auto form = [this](const QString &to, double price, bool shot) {
            auto *timer = new QTimer(qApp);
            connect(timer, &QTimer::timeout, this, [=] {
                auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                if (!d || d->objectName() != "egressForm")
                    return;
                timer->stop();
                timer->deleteLater();
                auto *box = find<QComboBox>(*d, "egressTo");
                const int i = box->findText(to);
                box->setCurrentIndex(i);
                if (i < 0) {
                    box->setEditText("nonsense");
                    QTest::mouseClick(find<QPushButton>(*d, "egressOk"), Qt::LeftButton);
                    QVERIFY(find<QLabel>(*d, "egressWrong")->isVisible());
                    box->setEditText(to);
                }
                find<QDoubleSpinBox>(*d, "egressPrice")->setValue(price);
                if (shot)
                    picture(*d, "egress-form");
                QTest::mouseClick(find<QPushButton>(*d, "egressOk"), Qt::LeftButton);
            });
            timer->start(50);
        };
        /* Costs follow the devices that they name. */
        auto t = QSharedPointer<mcf_topology>::create();
        Design d;
        const int s1 = d.add(MCF_SWITCH, {100, 100}), a = d.add(MCF_TEST, {100, 200}), b = d.add(MCF_TEST, {300, 200}), r = d.add(MCF_ROUTER, {500, 200});
        for (int x : {a, b, r})
            QCOMPARE(d.connect(s1, x), QString());
        const Design::End from{a, "int1"};
        d.setEgress(from, "", "default", "0.09");
        d.setEgress(from, "", "test2", "0.01"); /* before the default */
        d.setEgress(from, "", "10.0.0.0/8", "0.02");
        d.setInternet(r, true);
        d.setEgress({r, "int2"}, "", "default", "0.08");
        d.currency = "EUR";
        d.find(b)->name = "sink";
        QVERIFY(d.text().contains("test1.int1|sink|0.01\ntest1.int1|10.0.0.0/8|0.02\ntest1.int1|default|0.09\nr1.int2|default|0.08\n"));
        QCOMPARE(check(d, t.data()), QString());
        QVERIFY(t->egress_count == 4 && Design::read(d.text(), *t).text() == d.text());
        d.setEgress(from, "10.0.0.0/8", "10.1.0.0/16", "0.03");
        QVERIFY(d.text().contains("|10.1.0.0/16|0.03\n") && !d.text().contains("10.0.0.0/8"));
        d.setEgress(from, "10.1.0.0/16", "sink2", "1");
        d.removeEgress(from, "sink2");
        d.setInternet(r, false);
        d.remove(b);
        QVERIFY(d.egress.size() == 1 && d.egressTo(d.egress[0]) == "default");
        QCOMPARE(check(d, t.data()), QString());

        /* The editor, at a link. */
        NetworkEditor e("my-net", d, {}, [](const Design &, const Design &) { return QString(); });
        e.show();
        int link = 0;
        for (const Design::Link &l : std::as_const(d.links))
            if (l.end[0].device == a || l.end[1].device == a)
                link = l.id;
        find<NetworkCanvas>(e, "canvas")->select(link);
        QTRY_VERIFY(e.findChild<QTableWidget *>("egressTable"));
        QCOMPARE(find<QTableWidget>(e, "egressTable")->item(0, 1)->text(), "Everywhere else");
        form("Router 1", 0.5, true);
        QTest::mouseClick(find<QPushButton>(e, "egressAdd"), Qt::LeftButton);
        QTRY_VERIFY(e.findChild<QTableWidget *>("egressTable") && find<QTableWidget>(e, "egressTable")->rowCount() == 2);
        QCOMPARE(find<QTableWidget>(e, "egressTable")->item(0, 1)->text() + find<QTableWidget>(e, "egressTable")->item(0, 2)->text(), "Router 10.5 EUR");
        picture(e, "editor-egress");
        e.hide();

        /* A real network: the same amount to three places. */
        QString said;
        MainWindow w(manager);
        w.show();
        w.openNetwork(EXAMPLES "/egress-costs.topology");
        QTRY_VERIFY(w.findChild<NetworkPage *>()->selected() && find<QAction>(w, "startNet")->isEnabled());
        find<QAction>(w, "startNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(find<QAction>(w, "stopNet")->isEnabled(), 15000);
        QTRY_VERIFY(w.findChild<NetworkPage *>()->selected()->running);
        emit w.findChild<NetworkPage *>()->linkClicked("app.int1");
        auto *linker = w.findChild<LinkDialog *>();
        QVERIFY(linker);
        find<QTabWidget>(*linker, "linkTabs")->setCurrentIndex(2);
        auto *table = find<QTableWidget>(*linker, "egressTable");
        QTRY_COMPARE(table->rowCount(), 3);
        auto cell = [table](int row, int column) { return table->item(row, column)->text(); };
        QCOMPARE(cell(0, 0) + cell(0, 1) + cell(0, 2) + cell(0, 4), "App to Switch 1" "Same Region" "0.01 USD" "0.0000 USD");
        QVERIFY(mcf_lab_request(&manager, "egress-costs", "traffic|start", nullptr, nullptr));
        QTest::qWait(4000);
        QTRY_VERIFY(cell(0, 3).endsWith("MB") && cell(2, 4) != "0.0000 USD");
        picture(*linker, "link-egress");
        /* A price for the customer alone, from now on. */
        form("Customer", 0.5, false);
        QTest::mouseClick(find<QPushButton>(*linker, "egressAdd"), Qt::LeftButton);
        QTRY_COMPARE(table->rowCount(), 4);
        QCOMPARE(cell(2, 1) + cell(3, 1), "CustomerEverywhere else");
        QTRY_VERIFY(cell(2, 3).endsWith("MB"));
        form("10.0.0.12", 0.25, false);
        table->selectRow(1);
        QTest::mouseClick(find<QPushButton>(*linker, "egressEdit"), Qt::LeftButton);
        QTRY_COMPARE(cell(2, 1), "10.0.0.12");
        table->selectRow(2);
        QTest::mouseClick(find<QPushButton>(*linker, "egressRemove"), Qt::LeftButton);
        QTRY_COMPARE(table->rowCount(), 3);
        /* The whole network, from the statistics. */
        find<QTabWidget>(w, "tabs")->setCurrentIndex(2);
        auto *stats = find<QTableWidget>(w, "statsLinks");
        QTRY_VERIFY(stats->rowCount() == 4 && stats->item(0, 5)->text().endsWith("USD") && stats->item(1, 5)->text() == "-");
        find<QPushButton>(w, "statsCosts")->click();
        auto *costs = find<QDialog>(w, "costs");
        QTRY_VERIFY(find<QLabel>(*costs, "egressTotal")->text().contains("USD"));
        QTRY_COMPARE(find<QTableWidget>(*costs, "egressTable")->rowCount(), 3);
        QVERIFY(mcf_lab_request(&manager, "egress-costs", "traffic|stop", nullptr, nullptr));
        QTest::mouseClick(find<QPushButton>(*costs, "egressClear"), Qt::LeftButton);
        QTRY_VERIFY(find<QLabel>(*costs, "egressTotal")->text().contains("0.0000 USD"));
        find<QAction>(w, "stopNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(find<QAction>(w, "deleteNet")->isEnabled(), 15000);
        answer(QMessageBox::Yes, &said);
        find<QAction>(w, "deleteNet")->trigger();
        QTRY_VERIFY(!w.findChild<QDialog *>("costs") && !w.findChild<LinkDialog *>());
    }

    /* A cloud with its regions: in the editor, on the map, and while it is on. */
    void cloud()
    {
        /* What is known of the big clouds. */
        QCOMPARE(CloudCatalog::regions().size(), 104);
        QCOMPARE(CloudCatalog::place("aws.us-east-1"), "N. Virginia");
        QCOMPARE(CloudCatalog::settings("aws.us-east-1", "aws.us-east-2"), QStringList({"delay=5.9ms", "bandwidth=5mbps"}));
        QVERIFY(CloudCatalog::price("aws.us-east-1", "aws.us-east-2") == 0.01 && CloudCatalog::price("aws.us-east-1", "gcp.us-east1") == 0.09);
        QVERIFY(CloudCatalog::price("gcp.us-central1", "gcp.europe-west1") == 0.05 && CloudCatalog::price("aws.us-east-1", "internet") == 0.09);
        QVERIFY(CloudCatalog::price("aws.us-east-1", "my.lab") == 0.09 && CloudCatalog::price("my.lab", "aws.us-east-1") < 0);

        auto t = QSharedPointer<mcf_topology>::create();
        Design d;
        const int c = d.add(MCF_BACKBONE, {300, 60}), a = d.add(MCF_TEST, {100, 200}), b = d.add(MCF_TEST, {300, 200}), h = d.add(MCF_HOST, {500, 200}),
                  s = d.add(MCF_SWITCH, {500, 300}), r = d.add(MCF_ROUTER, {700, 60});
        QVERIFY(d.connect(a, c).contains("Add a region"));
        QCOMPARE(d.addRegion(c, "aws.us-east-1"), QString());
        QCOMPARE(d.connect(a, c), QString()); /* there is only one to choose */
        QCOMPARE(d.addRegion(c, "gcp.us-central1"), QString());
        QVERIFY(d.addRegion(c, "aws.US-east-1").contains("already") && d.addRegion(c, "a b").contains("letters") && d.addRegion(c, "internet").contains("letters"));
        QCOMPARE(d.addRegion(c, "my.lab"), QString());
        QVERIFY(d.connect(b, c).contains("Choose a region") && d.connect(r, c, "my.lab").contains("not yet to routers"));
        QCOMPARE(d.connect(b, c, "gcp.us-central1"), QString());
        QCOMPARE(d.connect(s, c, "gcp.us-central1"), QString());
        QCOMPARE(d.connect(h, s), QString());
        QVERIFY(d.connect(r, s).contains("its own router") && d.links.size() == 4);
        QCOMPARE(check(d, t.data()), QString());
        QVERIFY(d.dhcpFor({h, "int1"}) && d.dhcpFor({h, "int1"})->name == "gcp.us-central1"); /* through the switch */
        QVERIFY(d.find(b)->ifaces[0].address.section('.', 0, 2) == d.iface({c, "gcp.us-central1"})->address.section('.', 0, 2));
        QVERIFY(d.way(c, "aws.us-east-1", "gcp.us-central1").price == "0.09" && d.way(c, "gcp.us-central1", "aws.us-east-1").price != "0.09");
        d.setWay(c, {"aws.us-east-1", "gcp.us-central1", {"delay=20ms", "loss=1%"}, "0.05"});
        d.iface({c, "my.lab"})->nat = true;
        QCOMPARE(check(d, t.data()), QString());
        QVERIFY(d.text().contains("-oneway|aws.us-east-1|gcp.us-central1|delay=20ms|loss=1%\n") && d.text().contains("aws.us-east-1|gcp.us-central1|0.05\n"));
        QCOMPARE(Design::read(d.text(), *t).text(), d.text());
        for (int wait : {0, 2500, -1}) {
            Design other = d;
            other.reroute = wait;
            QCOMPARE(check(other, t.data()), QString());
            QVERIFY(t->reroute_ms == wait && Design::read(other.text(), *t).reroute == wait);
        }
        QCOMPARE(check(d, t.data()), QString());
        d.setAddress({c, "gcp.us-central1"}, "10.9.0.1/24"); /* and its hosts move along */
        QVERIFY(d.find(b)->ifaces[0].address.startsWith("10.9.0."));
        d.removeRegion(c, "gcp.us-central1");
        QVERIFY(!d.text().contains("gcp.") && d.links.size() == 2);
        QCOMPARE(check(d, t.data()), QString());

        /* A file that refers to metrics and egress files is read with what they mean. */
        QVERIFY(mcf_topology_load(t.data(), EXAMPLES "/multi-cloud-relay.topology"));
        QFile file(EXAMPLES "/multi-cloud-relay.topology");
        QVERIFY(file.open(QIODevice::ReadOnly));
        const Design relay = Design::read(QString::fromUtf8(file.readAll()), *t);
        QVERIFY(relay.devices[0].type == MCF_BACKBONE && relay.devices[0].ifaces.size() == 3 && relay.links.size() == 3);
        QCOMPARE(relay.way(relay.devices[0].id, "aws.ap-south-2", "gcp.me-central1").price, "0.1093");
        auto same = QSharedPointer<mcf_topology>::create();
        QCOMPARE(check(relay, same.data()), QString());
        QVERIFY(same->reservation_count == 3 && !same->metrics_count);
        for (int x = 0; x < 3; x++)
            for (int y = 0; y < 3; y++)
                QVERIFY(same->paths[x][y].settings.delay_us == t->paths[x][y].settings.delay_us && same->paths[x][y].price == t->paths[x][y].price);

        /* The editor's panel. */
        Design small;
        const int id = small.add(MCF_BACKBONE, {300, 60}), left = small.add(MCF_TEST, {150, 200}), right = small.add(MCF_TEST, {450, 200});
        NetworkEditor e("my-net", small, {}, [](const Design &, const Design &) { return QString(); });
        e.show();
        auto *canvas = find<NetworkCanvas>(e, "canvas");
        canvas->select(id);
        for (const char *name : {"aws.us-east-1  -  N. Virginia", "azure.westeurope", "gcp.asia-east1"}) {
            QTRY_VERIFY(e.findChild<QComboBox *>("regionName"));
            QTest::qWait(50);
            find<QComboBox>(e, "regionName")->setEditText(name);
            QTest::mouseClick(find<QPushButton>(e, "addRegion"), Qt::LeftButton);
            QTRY_VERIFY(e.findChild<QToolButton *>("region-" + QString(name).section(' ', 0, 0)));
        }
        QTRY_COMPARE(find<QTableWidget>(e, "ways")->rowCount(), 12); /* three regions to each other, themselves and the internet */
        auto pickRegion = [this](int row) {
            auto *timer = new QTimer(qApp);
            connect(timer, &QTimer::timeout, this, [=] {
                auto *form = qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
                if (!form)
                    return;
                timer->stop();
                timer->deleteLater();
                form->setTextValue(form->comboBoxItems()[row]);
                form->accept();
            });
            timer->start(50);
        };
        pickRegion(0);
        emit canvas->linkWanted(left, id);
        pickRegion(1);
        emit canvas->linkWanted(id, right);
        canvas->select(id);
        QTRY_VERIFY(e.findChild<QTableWidget *>("ways"));
        QTest::qWait(100);
        auto wayForm = [this](double delay, double price, bool shot) {
            auto *timer = new QTimer(qApp);
            connect(timer, &QTimer::timeout, this, [=] {
                auto *form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                if (!form || form->objectName() != "wayForm")
                    return;
                timer->stop();
                timer->deleteLater();
                find<QDoubleSpinBox>(*form, "delay")->setValue(delay);
                find<QDoubleSpinBox>(*form, "wayPrice")->setValue(price);
                find<QCheckBox>(*form, "wayBoth")->setChecked(true);
                if (shot)
                    picture(*form, "way-form");
                QTest::mouseClick(find<QPushButton>(*form, "wayOk"), Qt::LeftButton);
            });
            timer->start(50);
        };
        find<QTableWidget>(e, "ways")->selectRow(1);
        const QString row = find<QTableWidget>(e, "ways")->item(1, 1)->text();
        wayForm(33, 0.07, true);
        QTest::mouseClick(find<QPushButton>(e, "wayEdit"), Qt::LeftButton);
        QTRY_VERIFY(e.findChild<QTableWidget *>("ways") && find<QTableWidget>(e, "ways")->item(1, 2)->text() == "33ms");
        QCOMPARE(find<QTableWidget>(e, "ways")->item(1, 1)->text() + find<QTableWidget>(e, "ways")->item(1, 4)->text(), row + "0.07 USD");
        QCOMPARE(find<QTableWidget>(e, "ways")->item(4, 2)->text(), "33ms"); /* and back */
        picture(e, "editor-cloud");
        e.hide();

        /* Real traffic across it. */
        QString said;
        MainWindow w(manager);
        w.show();
        w.openNetwork(EXAMPLES "/three-clouds.topology");
        QTRY_VERIFY(w.findChild<NetworkPage *>()->selected() && find<QAction>(w, "startNet")->isEnabled());
        find<QAction>(w, "startNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(find<QAction>(w, "stopNet")->isEnabled(), 15000);
        QTRY_VERIFY(w.findChild<NetworkPage *>()->selected()->running);
        picture(w, "cloud-map");
        emit w.findChild<NetworkPage *>()->deviceClicked("clouds");
        auto *dialog = w.findChild<DeviceDialog *>();
        QVERIFY(dialog && find<QToolButton>(*dialog, "cloud")->isChecked());
        auto *ways = find<QTableWidget>(*dialog, "ways");
        QTRY_COMPARE(ways->rowCount(), 12);
        QVERIFY(mcf_lab_request(&manager, "three-clouds", "traffic|start", nullptr, nullptr));
        QTRY_VERIFY_WITH_TIMEOUT(find<QLabel>(*dialog, "wayTotal")->text().contains("0.00"), 10000);
        QTest::qWait(4000);
        picture(*dialog, "device-cloud");
        /* A way can be changed while it is on. */
        ways->selectRow(1);
        wayForm(44, 0.5, false);
        QTest::mouseClick(find<QPushButton>(*dialog, "wayEdit"), Qt::LeftButton);
        QTRY_VERIFY(ways->item(1, 2)->text() == "44ms" && ways->item(1, 4)->text() == "0.5 USD" && ways->item(4, 2)->text() == "44ms");
        dialog->choose(Tool::Routes);
        QTRY_VERIFY(find<QTableWidget>(*dialog, "table")->rowCount() >= 3);
        /* It can be edited, which keeps everything. */
        find<QAction>(w, "stopNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(find<QAction>(w, "deleteNet")->isEnabled(), 15000);
        QVERIFY(find<QAction>(w, "editNet")->isEnabled() && find<QAction>(w, "exportNet")->isEnabled());
        answer(QMessageBox::Yes, &said);
        find<QAction>(w, "deleteNet")->trigger();
        QTRY_VERIFY(!w.findChild<NetworkPage *>()->selected());
        /* So can one whose data is in files of its own. */
        w.openNetwork(EXAMPLES "/multi-cloud-relay.topology");
        QTRY_VERIFY(w.findChild<NetworkPage *>()->selected() && find<QAction>(w, "editNet")->isEnabled());
        bool opened = false;
        QTimer::singleShot(500, [&] {
            if (auto *editor = qobject_cast<NetworkEditor *>(QApplication::activeModalWidget())) {
                opened = true;
                editor->reject();
            }
        });
        find<QAction>(w, "editNet")->trigger();
        QVERIFY(opened);
        answer(QMessageBox::Yes, &said);
        find<QAction>(w, "deleteNet")->trigger();
        QTRY_VERIFY(!w.findChild<NetworkPage *>()->selected());
    }

    /* A device is turned off and a cable unplugged, from the map and from their windows. */
    void failures()
    {
        QString said;
        MainWindow w(manager);
        w.show();
        w.openNetwork(EXAMPLES "/three-routers.topology");
        auto *page = w.findChild<NetworkPage *>();
        QTRY_VERIFY(page->selected() && find<QAction>(w, "startNet")->isEnabled());
        find<QAction>(w, "startNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(page->selected()->running && find<QAction>(w, "stopNet")->isEnabled(), 15000);
        const auto press = [&](const char *menu, const QString &item) {
            auto *m = find<QMenu>(w, menu);
            for (QAction *action : m->actions())
                if (action->text() == item) {
                    action->trigger();
                    m->close();
                    return true;
                }
            return false;
        };
        const auto routes = [this](const char *device) {
            QStringList lines;
            mcf_lab_request(&manager, "three-routers", QByteArray("routes|").append(device).constData(), [](void *context, char *line) {
                static_cast<QStringList *>(context)->append(line); }, &lines);
            return lines.join('\n');
        };
        QVERIFY(routes("r1").contains("route|10.0.2.0/24|10.0.12.2|"));
        emit page->linkMenuWanted("r1.int2", {200, 200});
        QVERIFY(press("linkMenu", "Unplug the cable"));
        QTRY_VERIFY(page->selected()->cut.contains("r1.int2"));
        QTRY_VERIFY(routes("r1").contains("route|10.0.2.0/24|10.0.13.2|")); /* the other way */
        QTRY_VERIFY(!w.findChild<QMenu *>("linkMenu"));
        picture(w, "map-unplugged");
        emit page->linkMenuWanted("r1.int2", {200, 200});
        QVERIFY(press("linkMenu", "Plug the cable in"));
        QTRY_VERIFY(page->selected()->cut.isEmpty() && routes("r1").contains("route|10.0.2.0/24|10.0.12.2|"));

        emit page->deviceClicked("r2");
        auto *d = w.findChild<DeviceDialog *>();
        QVERIFY(d);
        auto *power = find<QPushButton>(*d, "power");
        auto *failed = find<QLabel>(*d, "failed");
        QVERIFY(power->isVisible() && power->text() == "Turn off" && !failed->isVisible());
        QTest::mouseClick(power, Qt::LeftButton);
        QTRY_VERIFY(failed->isVisible() && failed->text().contains("Router 2 is turned off") && power->text() == "Turn on");
        QTRY_VERIFY(!routes("r1").contains("10.0.2.0/24"));
        picture(*d, "device-off");
        picture(w, "map-off");
        d->choose("r1"); /* the others are on */
        QVERIFY(!failed->isVisible() && power->text() == "Turn off");
        emit page->linkClicked("r1.int2"); /* nothing passes, but its cable is in */
        auto *link = w.findChild<LinkDialog *>();
        QVERIFY(link);
        QTRY_VERIFY(find<QLabel>(*link, "linkState")->text().contains("turned off"));
        QVERIFY(find<QPushButton>(*link, "cable")->text().contains("Un"));
        emit page->menuWanted("r2", {200, 200});
        QVERIFY(press("mapMenu", "Turn Router 2 on"));
        QTRY_VERIFY(page->selected()->off.isEmpty() && routes("r1").contains("route|10.0.2.0/24|10.0.12.2|"));

        find<QAction>(w, "stopNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(find<QAction>(w, "deleteNet")->isEnabled(), 15000);
        answer(QMessageBox::Yes, &said);
        find<QAction>(w, "deleteNet")->trigger();
        QTRY_VERIFY(!page->selected());
    }

    /* Timed events: in a design, in the editor, and in a running network. */
    void events()
    {
        auto t = QSharedPointer<mcf_topology>::create();
        QVERIFY(mcf_topology_load(t.data(), EXAMPLES "/failures.topology"));
        QFile file(EXAMPLES "/failures.topology");
        QVERIFY(file.open(QIODevice::ReadOnly));
        Design d = Design::read(QString::fromUtf8(file.readAll()), *t);
        QCOMPARE(check(d, t.data()), QString());
        QVERIFY(d.events.size() == 6 && t->event_count == 6 && d.text().contains("10s|link|r1.int2|down\n") && d.text().contains("reroute=2000ms"));
        QCOMPARE(eventText(*t, {"link", "r1.int2", "down"}), "Unplug the cable: Router 1 to Router 2");
        QCOMPARE(eventText(*t, {"link", "r2.int2", "delay=100ms", "loss=1%", "bandwidth=unlimited", "mtu=1500"}),
                 "Change the link: Router 1 to Router 2: delay 100 ms, loss 1%, no bandwidth limit");
        QCOMPARE(eventText(*t, {"power", "r3", "off"}), "Turn off Router 3");
        QCOMPARE(eventText(*t, {"traffic", "stop", "client"}), "Stop all traffic of Client");
        QVERIFY(eventText(*t, {"traffic", "start", "client", "video"}).startsWith("Start Client: UDP to Server"));
        /* They follow what they are about, and go with it. */
        d.eventsAtStart = true;
        for (Design::Device &x : d.devices)
            if (x.name == "r1" || x.name == "client")
                x.name += "-new";
        QCOMPARE(check(d, t.data()), QString());
        QVERIFY(t->events_at_start && d.text().contains("10s|link|r1-new.int2|down\n") && d.text().contains("0s|traffic|start|client-new\n"));
        QCOMPARE(Design::read(d.text(), *t).text(), d.text());
        for (const Design::Device &x : QList<Design::Device>(d.devices))
            if (x.name == "r3" || x.name == "client-new")
                d.remove(x.id);
        d.tidyEvents();
        QVERIFY(d.events.size() == 3);
        QCOMPARE(check(d, t.data()), QString());
        /* A link between switches is named by its port, which can change. */
        Design s;
        const int a = s.add(MCF_SWITCH, {100, 100}), b = s.add(MCF_SWITCH, {300, 100}), h = s.add(MCF_HOST, {100, 200}), c = s.add(MCF_SWITCH, {500, 100});
        QVERIFY(s.connect(h, a).isEmpty() && s.connect(a, b).isEmpty() && s.connect(b, c).isEmpty());
        QCOMPARE(check(s, t.data()), QString());
        for (const char *name : {"s1.int2", "s3.int1"})
            s.events.append(s.event({"1s", "link", name, "down"}, *t));
        QVERIFY(s.events[0].about == s.links[1].id && s.events[1].about == s.links[2].id);
        QCOMPARE(check(s, t.data()), QString());
        for (int i = 0; i < 2; i++)
            QCOMPARE(t->ifaces[mcf_topology_find(t.data(), QByteArray(t->events[i].what).split('|')[1].constData())].link, i + 1);
        s.remove(h);
        s.tidyEvents();
        QCOMPARE(check(s, t.data()), QString());
        for (int i = 0; i < 2; i++)
            QCOMPARE(t->ifaces[mcf_topology_find(t.data(), QByteArray(t->events[i].what).split('|')[1].constData())].link, i);

        /* The form. */
        const auto fill = [this](const std::function<void(QDialog &)> &how) {
            auto *timer = new QTimer(qApp);
            connect(timer, &QTimer::timeout, this, [=] {
                auto *form = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                if (!form || form->objectName() != "eventForm")
                    return;
                timer->stop();
                timer->deleteLater();
                how(*form);
                QTest::mouseClick(find<QPushButton>(*form, "eventOk"), Qt::LeftButton);
            });
            timer->start(50);
        };
        const auto pick = [this](QDialog &form, const char *box, const QString &text) {
            auto *b = find<QComboBox>(form, box);
            QVERIFY2(b->findText(text) >= 0, qPrintable(text));
            b->setCurrentIndex(b->findText(text));
        };
        QVERIFY(mcf_topology_load(t.data(), EXAMPLES "/failures.topology"));
        QStringList words;
        fill([&](QDialog &form) {
            find<QDoubleSpinBox>(form, "eventTime")->setValue(2.5);
            pick(form, "eventKind", "Turn a device off");
            pick(form, "eventTarget", "Router 2");
        });
        QVERIFY(askEvent(nullptr, *t, &words));
        QCOMPARE(words.join('|'), "2.5s|power|r2|off");
        /* Each event of the file comes back as it was. */
        for (int i = 0; i < t->event_count; i++) {
            const QStringList was = QStringList(eventTime(t->events[i].at_ms)) + QString(t->events[i].what).split('|');
            words = was;
            fill([](QDialog &) {});
            QVERIFY(askEvent(nullptr, *t, &words));
            if (i == 4) /* with all settings, not only those that change */
                QCOMPARE(words.join('|'), "35s|link|r1.int2|delay=100ms|jitter=0ms|loss=1%|bandwidth=20mbps|mtu=1500");
            else
                QCOMPARE(words, was);
        }
        fill([&](QDialog &form) {
            pick(form, "eventKind", "Change a link");
            pick(form, "eventTarget", "Router 2 to Router 3");
            find<QDoubleSpinBox>(form, "delay")->setValue(70);
            picture(form, "event-form");
        });
        words = QStringList{"5s", "link", "r1.int2", "up"};
        QVERIFY(askEvent(nullptr, *t, &words));
        QVERIFY(words.join('|').startsWith("5s|link|r2.int3|delay=70ms|"));

        /* The editor. */
        file.seek(0);
        NetworkEditor e("my-net", Design::read(QString::fromUtf8(file.readAll()), *t), {}, [](const Design &x, const Design &) {
            auto now = QSharedPointer<mcf_topology>::create();
            return mcf_topology_parse(now.data(), x.text().constData()) && now->event_count == 6 && now->events_at_start ? QString() : QString("wrong"); });
        e.show();
        QTRY_VERIFY(e.findChild<QPushButton *>("editEvents") && find<QPushButton>(e, "editEvents")->text().contains("(6)"));
        bool shown = false;
        auto *wait = new QTimer(qApp);
        connect(wait, &QTimer::timeout, this, [&, wait] {
            auto *list = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!list || list->objectName() != "editorEvents")
                return;
            wait->stop();
            wait->deleteLater();
            auto *table = find<QTableWidget>(*list, "events");
            QCOMPARE(table->rowCount(), 6);
            fill([&](QDialog &form) { find<QDoubleSpinBox>(form, "eventTime")->setValue(15); });
            QTest::mouseClick(find<QPushButton>(*list, "eventAdd"), Qt::LeftButton);
            QCOMPARE(table->rowCount(), 7);
            QCOMPARE(table->item(2, 0)->text(), "15 s"); /* in the order of time */
            table->selectRow(0);
            QTest::mouseClick(find<QPushButton>(*list, "eventRemove"), Qt::LeftButton);
            QCOMPARE(table->rowCount(), 6);
            find<QCheckBox>(*list, "eventsAuto")->setChecked(true);
            picture(*list, "editor-events");
            shown = true;
            list->reject();
        });
        wait->start(50);
        QTest::mouseClick(find<QPushButton>(e, "editEvents"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(shown, 10000);
        QTest::mouseClick(find<QPushButton>(e, "save"), Qt::LeftButton);
        QCOMPARE(find<QLabel>(e, "editorMessage")->text(), QString());
        e.hide();

        /* While the network is on. */
        QString said;
        MainWindow w(manager);
        w.show();
        w.openNetwork(EXAMPLES "/failures.topology");
        auto *page = w.findChild<NetworkPage *>();
        QTRY_VERIFY(page->selected() && find<QAction>(w, "startNet")->isEnabled());
        QVERIFY(!find<QAction>(w, "timedEvents")->isEnabled());
        find<QAction>(w, "startNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(find<QAction>(w, "timedEvents")->isEnabled(), 15000);
        find<QAction>(w, "timedEvents")->trigger();
        auto *live = w.findChild<EventsDialog *>();
        QVERIFY(live);
        auto *table = find<QTableWidget>(*live, "events");
        auto *state = find<QLabel>(*live, "eventsState");
        auto *start = find<QPushButton>(*live, "eventsStart"), *stop = find<QPushButton>(*live, "eventsStop");
        QTRY_VERIFY(table->rowCount() == 6 && start->isEnabled() && !stop->isEnabled());
        fill([&](QDialog &form) {
            find<QDoubleSpinBox>(form, "eventTime")->setValue(1);
            pick(form, "eventKind", "Turn a device off");
            pick(form, "eventTarget", "Router 3");
        });
        QTest::mouseClick(find<QPushButton>(*live, "eventAdd"), Qt::LeftButton);
        QTRY_VERIFY(table->rowCount() == 7 && table->item(1, 1)->text() == "Turn off Router 3");
        QTest::mouseClick(start, Qt::LeftButton);
        QTRY_VERIFY(state->text().contains("Running") && stop->isEnabled());
        QTRY_VERIFY(table->item(1, 2)->text() == "Done" && table->item(2, 2)->text().isEmpty());
        QTRY_VERIFY(page->selected()->off.contains("r3")); /* the map shows it */
        QTRY_VERIFY(state->text().contains("2 of 7"));
        picture(*live, "events-live");
        QTest::mouseClick(stop, Qt::LeftButton);
        QTRY_VERIFY(page->selected()->off.isEmpty() && !stop->isEnabled() && table->item(1, 2)->text().isEmpty());
        table->selectRow(1);
        QTest::mouseClick(find<QPushButton>(*live, "eventRemove"), Qt::LeftButton);
        QTRY_COMPARE(table->rowCount(), 6);
        picture(w, "networks-toolbar");
        find<QAction>(w, "stopNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(find<QAction>(w, "deleteNet")->isEnabled(), 15000);
        QTRY_VERIFY(!start->isEnabled() && state->text().contains("off"));
        answer(QMessageBox::Yes, &said);
        find<QAction>(w, "deleteNet")->trigger();
        QTRY_VERIFY(!page->selected() && !w.findChild<EventsDialog *>());
    }

    /* Fills in the form for a route, which must refuse the first attempt if that is wrong. */
    static void fillRoute(const QString &wrongVia, const QString &to, const QString &via, QStringList *offered = nullptr)
    {
        auto *timer = new QTimer(qApp);
        connect(timer, &QTimer::timeout, [=] {
            auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!d || d->objectName() != "routeForm")
                return;
            timer->stop();
            timer->deleteLater();
            auto *a = d->findChild<QComboBox *>("routeTo"), *b = d->findChild<QComboBox *>("routeVia");
            auto *ok = d->findChild<QPushButton *>("routeOk");
            for (int i = 0; offered && i < a->count(); i++)
                offered->append(a->itemText(i));
            for (int i = 0; offered && i < b->count(); i++)
                offered->append(b->itemText(i));
            a->setCurrentIndex(a->findData(to));
            if (a->currentIndex() < 0)
                a->setEditText(to);
            if (!wrongVia.isEmpty()) {
                b->setEditText(wrongVia);
                QTest::mouseClick(ok, Qt::LeftButton);
                if (!d->isVisible() || !d->findChild<QLabel *>("routeWrong")->isVisible())
                    qFatal("a wrong route was accepted");
                picture(*d, "route-form");
            }
            b->setCurrentIndex(b->findData(via));
            if (b->currentIndex() < 0)
                b->setEditText(via);
            QTest::mouseClick(ok, Qt::LeftButton);
        });
        timer->start(20);
    }

    /* Routes that are set by hand: in a design, in the editor, and in a running network. */
    void routes()
    {
        auto t = QSharedPointer<mcf_topology>::create();
        QVERIFY(mcf_topology_load(t.data(), EXAMPLES "/missing-route.topology"));
        QFile file(EXAMPLES "/missing-route.topology");
        QVERIFY(file.open(QIODevice::ReadOnly));
        Design d = Design::read(QString::fromUtf8(file.readAll()), *t);
        QCOMPARE(check(d, t.data()), QString());
        QVERIFY(d.routing == MCF_MANUAL && d.routes.size() == 7);
        const auto id = [&d](const char *name) {
            for (const Design::Device &x : std::as_const(d.devices))
                if (x.name == name)
                    return x.id;
            return 0;
        };

        /* They follow the addresses of routers. */
        Design moved = d;
        moved.setAddress({id("r2"), "int1"}, "172.20.0.1/16");
        moved.setAddress({id("r2"), "int3"}, "10.7.0.1/30");
        moved.tidyRoutes();
        QCOMPARE(check(moved, t.data()), QString());
        QVERIFY(moved.routes.size() == 7 && moved.text().contains("-route|172.20.0.0/16|10.7.0.1\n") && moved.text().contains("-route|10.0.3.0/24|10.7.0.2\n"));

        /* Those through a link that is gone, or to a network that is gone, go too. */
        Design less = d;
        less.remove(less.links.last().id);
        less.tidyRoutes();
        QCOMPARE(check(less, t.data()), QString());
        QCOMPARE(less.routes.size(), 3); /* between Router 1 and Router 2, and to Router 3's own network */
        less = d;
        less.remove(id("r3"));
        less.tidyRoutes();
        QCOMPARE(check(less, t.data()), QString());
        QCOMPARE(less.routes.size(), 2);

        /* All that are needed. */
        QVERIFY(mcf_topology_parse(t.data(), d.text().constData()));
        Design full = d;
        full.fillRoutes(*t);
        QCOMPARE(check(full, t.data()), QString());
        QVERIFY(full.routes.size() == 8 && full.text().contains("-route|10.0.1.0/24|10.0.23.1\n"));

        /* The editor. */
        {
            Design last;
            NetworkEditor w("lab", d, {}, [&](const Design &now, const Design &) { last = now; return QString(); });
            w.show();
            auto *canvas = find<NetworkCanvas>(w, "canvas");
            canvas->select(0);
            emit canvas->selectionChanged();
            QTRY_VERIFY(w.findChild<QPushButton *>("fillRoutes"));
            picture(w, "editor-manual");
            canvas->select(id("r3"));
            emit canvas->selectionChanged();
            QTRY_VERIFY(w.findChild<QPushButton *>("addRoute") && !w.findChild<QPushButton *>("fillRoutes"));
            QStringList offered;
            fillRoute("10.0.99.1", "10.0.1.0/24", "10.0.23.1", &offered);
            QTest::mouseClick(find<QPushButton>(w, "addRoute"), Qt::LeftButton);
            QTRY_VERIFY(w.findChild<QToolButton *>("route-10.0.1.0/24"));
            QCOMPARE(offered, QStringList({"10.0.1.0/24 (Test Host 1)", "Everything else (default route)", "Router 2 (10.0.23.1)"}));
            QCOMPARE(find<QToolButton>(w, "route-10.0.1.0/24")->text(), "10.0.1.0/24 through Router 2");
            QTest::mouseClick(find<QToolButton>(w, "route-10.0.1.0/24"), Qt::LeftButton);
            picture(w, "editor-routes");
            fillRoute("", "default", "10.0.23.1");
            QTest::mouseClick(find<QPushButton>(w, "change-route-10.0.1.0/24"), Qt::LeftButton);
            QTRY_VERIFY(w.findChild<QToolButton *>("route-default"));
            QTest::mouseClick(find<QPushButton>(w, "drop-route-10.0.2.0/24"), Qt::LeftButton);
            QTRY_VERIFY(!w.findChild<QToolButton *>("route-10.0.2.0/24"));
            QTest::mouseClick(find<QPushButton>(w, "save"), Qt::LeftButton);
            QCOMPARE(last.routes.size(), 7);
            QVERIFY2(last.text().contains("-route|default|10.0.23.1\n") && !last.text().contains("-route|10.0.2.0/24|10.0.23.1"), last.text().constData());
            canvas->select(0);
            emit canvas->selectionChanged();
            QTRY_VERIFY(w.findChild<QPushButton *>("clearRoutes"));
            QTest::mouseClick(find<QPushButton>(w, "clearRoutes"), Qt::LeftButton);
            QTRY_VERIFY(!find<QPushButton>(w, "clearRoutes")->isEnabled());
            QTest::mouseClick(find<QPushButton>(w, "save"), Qt::LeftButton);
            QVERIFY(last.routes.isEmpty());
            w.close();
        }

        /* A running network. */
        QString said;
        MainWindow w(manager);
        w.show();
        w.openNetwork(EXAMPLES "/missing-route.topology");
        auto *page = w.findChild<NetworkPage *>();
        QTRY_VERIFY(page->selected() && find<QAction>(w, "startNet")->isEnabled());
        find<QAction>(w, "startNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(page->selected()->running && find<QAction>(w, "stopNet")->isEnabled(), 15000);
        emit page->deviceClicked("r3");
        QPointer<DeviceDialog> dialog = w.findChild<DeviceDialog *>();
        QVERIFY(dialog);
        dialog->choose(Tool::Routes);
        auto *table = find<QTableWidget>(*dialog, "table");
        auto *add = find<QPushButton>(*dialog, "addRoute"), *edit = find<QPushButton>(*dialog, "changeRoute"), *drop = find<QPushButton>(*dialog, "dropRoute");
        QTRY_COMPARE(table->rowCount(), 4);
        QVERIFY(add->isVisible() && add->isEnabled() && !edit->isEnabled() && !drop->isEnabled());
        QCOMPARE(table->horizontalHeaderItem(3)->text(), "Set by");
        QCOMPARE(table->item(0, 3)->text(), "Automatic");
        QCOMPARE(table->item(2, 3)->text(), "You");
        table->selectRow(0); /* its own network */
        QVERIFY(!edit->isEnabled() && !drop->isEnabled());
        const auto keep = [](void *, const char *) { return 1; };
        QVERIFY(!mcf_lab_test(&manager, "missing-route", "test3", "10.0.1.10", MCF_PING, 0, keep, nullptr));
        const auto kept = [this](const char *route) {
            QFile now(QString::fromUtf8(manager.home) + "/networks/missing-route/active.topology");
            return now.open(QIODevice::ReadOnly) && now.readAll().contains(route);
        };
        fillRoute("10.0.23.2", "10.0.1.0/24", "10.0.23.1");
        QTest::mouseClick(add, Qt::LeftButton);
        QTRY_COMPARE(table->rowCount(), 5);
        QVERIFY(mcf_lab_test(&manager, "missing-route", "test3", "10.0.1.10", MCF_PING, 0, keep, nullptr));
        QVERIFY(kept("-route|10.0.1.0/24|10.0.23.1"));
        picture(*dialog, "device-manual");
        table->selectRow(2);
        QVERIFY(edit->isEnabled() && drop->isEnabled());
        fillRoute("", "default", "10.0.23.1");
        QTest::mouseClick(edit, Qt::LeftButton);
        QTRY_VERIFY(table->rowCount() == 5 && table->item(4, 0)->text().startsWith("0.0.0.0/0"));
        table->selectRow(4);
        QTest::mouseClick(drop, Qt::LeftButton);
        QTRY_COMPARE(table->rowCount(), 4);
        QTRY_VERIFY(!kept("-route|default") && !kept("-route|10.0.1.0/24|10.0.23.1") && kept("# Three routers in a row."));
        QTest::qWait(1500); /* the window stays open, although the file has changed */
        QVERIFY(dialog && dialog->isVisible());
        dialog->choose("test1"); /* no routes can be set there, nor at Router 1 for another tool */
        QTRY_COMPARE(table->rowCount(), 2);
        QVERIFY(!add->isVisible());

        find<QAction>(w, "stopNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(find<QAction>(w, "deleteNet")->isEnabled(), 15000);
        answer(QMessageBox::Yes, &said);
        find<QAction>(w, "deleteNet")->trigger();
        QTRY_VERIFY(!page->selected());
    }

    /* Fills in the form for a firewall rule, given texts or names. */
    static void fillRule(const QStringList &words, const QString &wrongService = QString())
    {
        auto *timer = new QTimer(qApp);
        connect(timer, &QTimer::timeout, [=] {
            auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!d || d->objectName() != "ruleForm")
                return;
            timer->stop();
            timer->deleteLater();
            const char *const boxes[] = {"ruleAction", "ruleFrom", "ruleTo", "ruleWhat"};
            auto *ok = d->findChild<QPushButton *>("ruleOk");
            for (int i = 0; i < 4; i++) {
                auto *box = d->findChild<QComboBox *>(boxes[i]);
                if (i == 3 && !wrongService.isEmpty()) {
                    box->setEditText(wrongService);
                    QTest::mouseClick(ok, Qt::LeftButton);
                    if (!d->isVisible() || !d->findChild<QLabel *>("ruleWrong")->isVisible())
                        qFatal("a wrong rule was accepted");
                    picture(*d, "rule-form");
                }
                box->setCurrentIndex(box->findData(words[i]));
                if (box->currentIndex() < 0)
                    box->setEditText(words[i]);
            }
            QTest::mouseClick(ok, Qt::LeftButton);
        });
        timer->start(20);
    }

    /* Firewalls: in a design, in the editor, and in a running network. */
    void firewall()
    {
        auto t = QSharedPointer<mcf_topology>::create();
        QVERIFY(mcf_topology_load(t.data(), EXAMPLES "/firewall.topology"));
        QFile file(EXAMPLES "/firewall.topology");
        QVERIFY(file.open(QIODevice::ReadOnly));
        Design d = Design::read(QString::fromUtf8(file.readAll()), *t);
        QCOMPARE(check(d, t.data()), QString());
        QVERIFY(d.rules.size() == 2 && d.devices[0].otherwise == "block");
        const int r1 = d.devices[0].id, web = 3 + d.devices[0].id - 1;
        QCOMPARE(d.find(web)->name, "web");
        QCOMPARE(serviceText("tcp/80") + serviceText("udp/5000-5010") + serviceText("tcp/8080"), "Web (TCP 80)UDP ports 5000-5010TCP port 8080");

        /* Rules follow names and addresses, and go with their device. A network's address stays. */
        Design x = d;
        x.find(web)->name = "www";
        x.setAddress({r1, "office"}, "10.9.0.1/24");
        x.tidyRules();
        QCOMPARE(check(x, t.data()), QString());
        QVERIFY(x.text().contains("-rule|allow|any|www|tcp/80\n-rule|allow|10.9.0.0/24|any|any\n-otherwise|block\n"));
        x.remove(web);
        x.remove(x.links.first().id); /* the office */
        x.tidyRules();
        QCOMPARE(check(x, t.data()), QString());
        QVERIFY(x.rules.size() == 1 && x.text().contains("-rule|allow|10.9.0.0/24|any|any\n"));

        /* The editor. */
        {
            Design last;
            NetworkEditor w("lab", d, {}, [&](const Design &now, const Design &) { last = now; return QString(); });
            w.show();
            auto *canvas = find<NetworkCanvas>(w, "canvas");
            canvas->select(r1);
            emit canvas->selectionChanged();
            QTRY_VERIFY(w.findChild<QToolButton *>("firewall"));
            QCOMPARE(find<QToolButton>(w, "firewall")->text(), "Firewall: 2 rule(s)");
            QTest::mouseClick(find<QToolButton>(w, "firewall"), Qt::LeftButton);
            const auto text = [&w, this](int row) { auto *i = find<QTableWidget>(w, "rules")->item(row, 1); return i ? i->text() : QString(); };
            QCOMPARE(text(0), "Anyone to Web Server: Web (TCP 80)");
            fillRule({"reject", "visitor", "internet", "tcp/25"}, "tcp/99999");
            QTest::mouseClick(find<QPushButton>(w, "ruleAdd"), Qt::LeftButton);
            QTRY_COMPARE(text(2), "Visitor to Internet: TCP port 25");
            picture(w, "editor-firewall");
            find<QTableWidget>(w, "rules")->selectRow(2);
            QVERIFY(find<QPushButton>(w, "ruleUp")->isEnabled() && !find<QPushButton>(w, "ruleDown")->isEnabled());
            QTest::mouseClick(find<QPushButton>(w, "ruleUp"), Qt::LeftButton);
            QTRY_COMPARE(text(1), "Visitor to Internet: TCP port 25");
            find<QTableWidget>(w, "rules")->selectRow(0);
            QTest::mouseClick(find<QPushButton>(w, "ruleDrop"), Qt::LeftButton);
            QTRY_COMPARE(text(0), "Visitor to Internet: TCP port 25");
            auto *rest = find<QComboBox>(w, "otherwise");
            rest->setCurrentIndex(0);
            emit rest->activated(0);
            QTRY_VERIFY(find<QComboBox>(w, "otherwise") != rest);
            QTest::mouseClick(find<QPushButton>(w, "save"), Qt::LeftButton);
            QVERIFY2(last.text().contains("-rule|reject|visitor|internet|tcp/25\n-rule|allow|10.0.1.0/24|any|any\n") && !last.text().contains("-otherwise"), last.text().constData());
            w.close();
        }

        /* A running network. */
        QString said;
        MainWindow w(manager);
        w.show();
        w.openNetwork(EXAMPLES "/firewall.topology");
        auto *page = w.findChild<NetworkPage *>();
        QTRY_VERIFY(page->selected() && find<QAction>(w, "startNet")->isEnabled());
        find<QAction>(w, "startNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(page->selected()->running && find<QAction>(w, "stopNet")->isEnabled(), 15000);
        emit page->deviceClicked("r1");
        QPointer<DeviceDialog> dialog = w.findChild<DeviceDialog *>();
        QVERIFY(dialog);
        dialog->choose(Tool::Firewall);
        auto *panel = dialog->findChild<FirewallPanel *>();
        auto *table = find<QTableWidget>(*panel, "rules");
        auto *up = find<QPushButton>(*panel, "ruleUp");
        const auto cell = [table](int row, int column) { return table->item(row, column) ? table->item(row, column)->text() : QString(); };
        QTRY_COMPARE(table->rowCount(), 2);
        QCOMPARE(cell(1, 0) + cell(1, 1) + cell(1, 2) + cell(1, 3) + cell(1, 4), "Allow10.0.1.0/24 (Office PC)AnyoneEverything0");
        QTRY_COMPARE(find<QComboBox>(*panel, "otherwise")->currentText(), "Block");
        const auto keep = [](void *, const char *) { return 1; };
        const auto reaches = [&](const char *from, const char *to, int port) {
            return mcf_lab_test(&manager, "firewall", from, to, port ? MCF_TCP_PING : MCF_PING, port, keep, nullptr) != 0;
        };
        QVERIFY(reaches("visitor", "web", 80) && reaches("pc", "web", 0));
        QTRY_VERIFY(cell(0, 4).toInt() >= 8 && cell(1, 4).toInt() >= 8); /* there and back */
        fillRule({"allow", "visitor", "web", "icmp"});
        QTest::mouseClick(find<QPushButton>(*panel, "ruleAdd"), Qt::LeftButton);
        QTRY_COMPARE(table->rowCount(), 3);
        QVERIFY(reaches("visitor", "web", 0));
        picture(*dialog, "device-firewall");
        table->selectRow(2);
        QTest::mouseClick(up, Qt::LeftButton);
        QTRY_VERIFY(cell(1, 1) == "Visitor" && table->currentRow() == 1 && !table->selectedItems().isEmpty()); /* it stays chosen */
        QTest::mouseClick(up, Qt::LeftButton);
        QTRY_COMPARE(cell(0, 1), "Visitor");
        fillRule({"block", "any", "web", "any"});
        QTest::mouseClick(find<QPushButton>(*panel, "ruleEdit"), Qt::LeftButton);
        QTRY_COMPARE(cell(0, 0), "Block");
        QVERIFY(!reaches("pc", "web", 80));
        table->selectRow(0);
        QTest::mouseClick(find<QPushButton>(*panel, "ruleDrop"), Qt::LeftButton);
        QTRY_COMPARE(table->rowCount(), 2);
        QVERIFY(reaches("pc", "web", 80));
        auto *rest = find<QComboBox>(*panel, "otherwise");
        rest->setCurrentIndex(2);
        emit rest->activated(2);
        const auto kept = [this](const char *line) {
            QFile now(QString::fromUtf8(manager.home) + "/networks/firewall/active.topology");
            return now.open(QIODevice::ReadOnly) && now.readAll().contains(line);
        };
        QTRY_VERIFY(kept("-rule|allow|10.0.1.0/24|any|any\n-otherwise|reject\n"));
        QVERIFY(kept("# A small company."));
        QVERIFY(dialog && dialog->isVisible());

        find<QAction>(w, "stopNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(find<QAction>(w, "deleteNet")->isEnabled(), 15000);
        QVERIFY(!find<QPushButton>(*panel, "ruleAdd")->isEnabled());
        answer(QMessageBox::Yes, &said);
        find<QAction>(w, "deleteNet")->trigger();
        QTRY_VERIFY(!page->selected());
    }

    void disks()
    {
        mcf_vm vm{}, got{};
        mcf_snapshot all[MCF_MAX_SNAPSHOTS];
        char device[12];
        const auto file = [this](const char *name) { return QFileInfo(home.path() + "/vms/store/" + name); };
        qstrcpy(vm.name, "store");
        qstrcpy(vm.iso, iso.toUtf8().constData());
        QVERIFY2(mcf_vm_create(&manager, &vm, 1, nullptr), manager.message);
        QVERIFY(mcf_vm_load(&manager, "store", &got) && QString(got.disk_type) == "scsi" && !got.extra[0]);
        QVERIFY(!mcf_vm_add_disk(&manager, "store", 0, 0) && !mcf_vm_add_disk(&manager, "store", 1, 1) && !mcf_vm_add_disk(&manager, "store", 6, 1));
        QVERIFY(!mcf_vm_add_disk(&manager, "nobody", 0, 1) && !mcf_vm_remove_disk(&manager, "store", 1) && !mcf_vm_remove_disk(&manager, "store", 2));
        QVERIFY(mcf_vm_snapshot_take(&manager, "store", "alone"));

        /* In the window: two disks are added, and nothing is changed before OK. */
        MainWindow w(manager);
        w.show();
        find<QTabWidget>(w, "tabs")->setCurrentIndex(0);
        QTRY_VERIFY((w.selectVm("store"), find<QTableWidget>(w, "table")->currentRow() >= 0 && find<QTableWidget>(w, "table")->item(find<QTableWidget>(w, "table")->currentRow(), 0)->text() == "store"));
        QString said;
        const auto open = [&](std::function<void(QDialog &)> work) {
            QTRY_VERIFY(find<QAction>(w, "settings")->isEnabled());
            bool done = false;
            QTimer::singleShot(300, [&] {
                auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                if (!d || d->objectName() != "vmSettings")
                    qFatal("the settings did not open");
                work(*d);
                done = true;
            });
            find<QAction>(w, "settings")->trigger();
            QVERIFY(done);
        };
        const auto text = [this](QDialog &d) {
            auto *t = find<QTableWidget>(d, "disks");
            QStringList rows;
            for (int r = 0; r < t->rowCount(); r++)
                rows.append(t->item(r, 0)->text() + " " + t->item(r, 1)->text());
            return rows.join(", ");
        };
        const auto press = [this](QDialog &d, const char *button) { QTest::mouseClick(find<QPushButton>(d, button), Qt::LeftButton); };
        const auto disk = [&](unsigned i) { return mcf_vm_load(&manager, "store", &got) ? got.extra[i] : 999u; };
        open([&](QDialog &d) {
            QCOMPARE(text(d), "/dev/sda (holds the system)");
            press(d, "diskAdd");
            find<QSpinBox>(d, "diskSize")->setValue(3);
            press(d, "diskAdd");
            QCOMPARE(text(d), "/dev/sda (holds the system), /dev/sdb 1 GB, /dev/sdc 3 GB");
            QVERIFY(find<QLabel>(d, "diskNote")->text().contains("empty") && !find<QPushButton>(d, "diskRemove")->isEnabled());
            picture(d, "settings-disks");
            d.reject();
        });
        QVERIFY(disk(0) == 0 && !file("disk2.qcow2").exists());
        open([&](QDialog &d) {
            press(d, "diskAdd");
            find<QSpinBox>(d, "diskSize")->setValue(3);
            press(d, "diskAdd");
            d.accept(); /* asks nothing */
        });
        QTRY_VERIFY(disk(0) == 1 && disk(1) == 3 && file("disk2.qcow2").exists() && file("disk3.qcow2").exists());

        /* Snapshots hold all disks, except those added later. */
        QVERIFY2(mcf_vm_snapshot_take(&manager, "store", "three"), manager.message);
        QVERIFY(mcf_vm_add_disk(&manager, "store", 0, 2) && disk(2) == 2);
        QVERIFY(mcf_vm_add_disk(&manager, "store", 5, 1) && !mcf_vm_add_disk(&manager, "store", 5, 1) && !mcf_vm_add_disk(&manager, "store", 0, 1));
        const auto qemuImg = [&](QStringList args) {
            QProcess p;
            p.setWorkingDirectory(home.path() + "/vms/store");
            p.start(QString::fromUtf8(manager.qemu_img), args);
            return p.waitForFinished() ? QString::fromUtf8(p.readAllStandardOutput()) : QString();
        };
        QVERIFY(qemuImg({"snapshot", "-l", "disk2.qcow2"}).contains("three") && qemuImg({"snapshot", "-l", "disk3.qcow2"}).contains("three"));
        QVERIFY(!qemuImg({"snapshot", "-l", "disk4.qcow2"}).contains("three"));
        QVERIFY2(mcf_vm_snapshot_restore(&manager, "store", "three"), manager.message);
        QVERIFY2(mcf_vm_snapshot_restore(&manager, "store", "alone"), manager.message);
        QVERIFY2(mcf_vm_snapshot_delete(&manager, "store", "three"), manager.message);
        QVERIFY(!qemuImg({"snapshot", "-l", "disk2.qcow2"}).contains("three") && mcf_vm_snapshots(&manager, "store", all) == 1);
        /* One that was interrupted leaves a snapshot only on the others. It can be taken again. */
        qemuImg({"snapshot", "-c", "again", "disk2.qcow2"});
        QVERIFY2(mcf_vm_snapshot_take(&manager, "store", "again"), manager.message);
        QCOMPARE(qemuImg({"snapshot", "-l", "disk2.qcow2"}).count("again"), 1);

        /* The names close up when a disk is removed, but each keeps its file. A new one can take the place. */
        QTRY_VERIFY(find<QAction>(w, "settings")->isEnabled());
        QTest::qWait(2500); /* until the window has read this */
        open([&](QDialog &d) {
            QVERIFY(!find<QPushButton>(d, "diskAdd")->isEnabled());
            auto *t = find<QTableWidget>(d, "disks");
            t->selectRow(0);
            QVERIFY(!find<QPushButton>(d, "diskRemove")->isEnabled());
            t->selectRow(1);
            press(d, "diskRemove");
            QCOMPARE(text(d), "/dev/sda (holds the system), /dev/sdb 3 GB, /dev/sdc 2 GB, /dev/sdd 1 GB");
            answer(QMessageBox::Cancel, &said);
            d.accept();
            QVERIFY(d.isVisible() && said.contains("/dev/sdb (1 GB)") && said.contains("fstab"));
            find<QSpinBox>(d, "diskSize")->setValue(7);
            press(d, "diskAdd");
            answer(QMessageBox::Yes, &said);
            d.accept();
        });
        QTRY_VERIFY(disk(0) == 7);
        QVERIFY(disk(1) == 3 && !qemuImg({"snapshot", "-l", "disk2.qcow2"}).contains("again"));
        QVERIFY(mcf_vm_remove_disk(&manager, "store", 2) && !file("disk2.qcow2").exists() && disk(0) == 0);
        mcf_vm_disk_device(&got, 3, device);
        QCOMPARE(QString(device), "/dev/sdb");

        /* A missing file is explained, and an image remembers the type of its disk. */
        QVERIFY(QFile::rename(file("disk3.qcow2").filePath(), file("away").filePath()));
        QVERIFY(!mcf_vm_start(&manager, "store", 1) && QString(manager.message).contains("disk 3 of 'store' is missing"));
        QVERIFY(QFile::rename(file("away").filePath(), file("disk3.qcow2").filePath()));
        QVERIFY2(mcf_image_save(&manager, "store", "saved"), manager.message);
        QCOMPARE(readImages(manager), QStringList("saved.qcow2"));
        mcf_vm copy{};
        qstrcpy(copy.name, "store2");
        qstrcpy(copy.base, "saved");
        QVERIFY2(mcf_vm_create(&manager, &copy, 1, nullptr), manager.message);
        QVERIFY(mcf_vm_load(&manager, "store2", &got) && QString(got.disk_type) == "scsi" && !got.extra[1]);
        QVERIFY(mcf_vm_add_disk(&manager, "store2", 0, 1) && mcf_vm_reset(&manager, "store2") && mcf_vm_delete(&manager, "store2"));
        /* The settings of an older version, which has only the other type. */
        QFile conf(file("vm.conf").filePath());
        QVERIFY(conf.open(QIODevice::ReadOnly));
        QByteArray old = conf.readAll();
        conf.close();
        QVERIFY(old.contains("disk-type=scsi") && conf.open(QIODevice::WriteOnly) && conf.write(old.replace("disk-type=scsi", "")) > 0);
        conf.close();
        QVERIFY(mcf_vm_load(&manager, "store", &got) && QString(got.disk_type) == "virtio");
        mcf_vm_disk_device(&got, 1, device);
        QCOMPARE(QString(device), "/dev/vda");
        QVERIFY(mcf_vm_delete(&manager, "store") && !QFileInfo::exists(home.path() + "/vms/store"));
        QFile image(home.path() + "/images/saved.qcow2");
        QVERIFY(image.setPermissions(QFile::ReadOwner | QFile::WriteOwner) && image.remove());
    }

    void folders()
    {
        QTemporaryDir drive;
        const QString chosen = QDir::cleanPath(drive.path()) + "/other, drive";
        QVERIFY(QDir().mkpath(chosen));
        /* The form offers a folder, remembers it, and refuses one that cannot be used. */
        QString said;
        {
            NewVmDialog d(manager, {}, {});
            auto *folder = find<QComboBox>(d, "folder");
            QVERIFY(folder->count() == 2 && folder->currentIndex() == 0 && folder->currentText().contains("GB free"));
            QCOMPARE(QString(d.settings().store), "");
            answer(QMessageBox::Ok, &said);
            QVERIFY(!d.addFolder(home.path() + "/vms") && said.contains("outside") && folder->count() == 2);
            QVERIFY(d.addFolder(home.path()) && folder->currentIndex() == 0); /* the usual one */
#ifdef _WIN32
            answer(QMessageBox::Ok, &said);
            QVERIFY(!d.addFolder(drive.path() + QString::fromUtf8("/caf\u00e9")) && said.contains("accented"));
#endif
            QVERIFY(d.addFolder(chosen) && d.addFolder(chosen) && folder->count() == 3);
            QCOMPARE(QString(d.settings().store), chosen);
            find<QLineEdit>(d, "name")->setText("web1");
            d.setInstaller(iso);
            picture(d, "new-folder");
        }
        NewVmDialog again(manager, {}, {});
        QVERIFY(find<QComboBox>(again, "folder")->count() == 3 && find<QComboBox>(again, "folder")->currentIndex() == 0);
        QVERIFY(find<QComboBox>(again, "folder")->itemText(1).contains("other, drive"));

        /* An image, and a VM made from it there. */
        mcf_vm vm{}, got{};
        mcf_snapshot all[MCF_MAX_SNAPSHOTS];
        qstrcpy(vm.name, "far1");
        qstrcpy(vm.iso, iso.toUtf8().constData());
        /* Folders that do not exist yet, written as Windows does. */
        const QString deep = QDir::toNativeSeparators(drive.path() + "/not/yet");
        qstrcpy(vm.store, deep.toUtf8().constData());
        QVERIFY2(mcf_vm_create(&manager, &vm, 1, nullptr) && QFileInfo::exists(drive.path() + "/not/yet/far1/disk.qcow2"), manager.message);
        QVERIFY(mcf_vm_delete(&manager, "far1") && !QFileInfo::exists(drive.path() + "/not/yet/far1"));
        qstrcpy(vm.store, chosen.toUtf8().constData());
        QVERIFY2(mcf_vm_create(&manager, &vm, 1, nullptr), manager.message);
        const auto there = [&](const char *name) { return QFileInfo::exists(chosen + "/" + name); };
        QVERIFY(there("far1/disk.qcow2") && !QFileInfo::exists(home.path() + "/vms/far1/disk.qcow2"));
        QVERIFY2(mcf_image_save(&manager, "far1", "farimage"), manager.message);
        mcf_vm second{};
        qstrcpy(second.name, "far2");
        qstrcpy(second.base, "farimage");
        qstrcpy(second.accel, "tcg"); /* works on every computer */
        qstrcpy(second.store, (chosen + "/").toUtf8().constData());
        QVERIFY2(mcf_vm_create(&manager, &second, 1, nullptr), manager.message);
        QVERIFY(mcf_vm_load(&manager, "far2", &got));
        QCOMPARE(QString(got.store), chosen + "/far2");
        QVERIFY2(mcf_vm_add_disk(&manager, "far2", 0, 1) && there("far2/disk2.qcow2"), manager.message);
        QVERIFY2(mcf_vm_snapshot_take(&manager, "far2", "one") && mcf_vm_snapshot_restore(&manager, "far2", "one"), manager.message);
        QCOMPARE(mcf_vm_snapshots(&manager, "far2", all), 1);
        QVERIFY2(mcf_image_save(&manager, "far2", "farimage2"), manager.message); /* reads its image too */
        QVERIFY2(mcf_vm_reset(&manager, "far2") && mcf_vm_snapshots(&manager, "far2", all) == 0, manager.message);
        QVERIFY2(mcf_vm_start(&manager, "far2", 1) && mcf_vm_stop(&manager, "far2"), manager.message);

        /* Moving it back, away again, and what goes wrong. */
        struct Story { int64_t stopAt = 0, last = 0, total = 0; int uses = 0; } story;
        const auto move = [&](const QString &to, int64_t stopAt = 0) {
            story = {stopAt, 0, 0, 0};
            const mcf_move_steps steps = {
                [](void *c, int64_t done, int64_t total) { auto *s = static_cast<Story *>(c); s->last = done; s->total = total; return int(!s->stopAt || done < s->stopAt); },
                [](void *c, const char *) { return ++static_cast<Story *>(c)->uses; }, &story};
            return mcf_move_vm(&manager, "far2", to.isEmpty() ? nullptr : to.toUtf8().constData(), &steps) != 0;
        };
        const auto close = [&](const char *name) { return QFileInfo::exists(home.path() + "/vms/far2/" + name); };
        const auto works = [&](int snapshots) {
            return mcf_vm_snapshots(&manager, "far2", all) == snapshots && mcf_vm_start(&manager, "far2", 1) && mcf_vm_stop(&manager, "far2");
        };
        QVERIFY(mcf_vm_snapshot_take(&manager, "far2", "kept"));
        QVERIFY(!move(chosen) && QString(manager.message).contains("there already") && there("far2/disk2.qcow2"));
        QVERIFY2(move(QString()) && !manager.message[0] && story.uses == 1 && story.last == story.total, manager.message);
        QVERIFY(close("disk.qcow2") && close("disk2.qcow2") && !there("far2") && there("far1/disk.qcow2"));
        QVERIFY2(works(1), manager.message);
        QVERIFY(!move(home.path()) && QString(manager.message).contains("there already"));
        for (int part = 1; part < 6; part++) { /* canceled while copying or checking either disk */
            QVERIFY(!move(chosen, part * 190000) && QString(manager.message).contains("canceled") && !story.uses);
            QVERIFY(close("disk.qcow2") && close("disk2.qcow2") && !there("far2"));
        }
        QVERIFY(QDir().mkpath(chosen + "/far2"));
        QVERIFY(!move(chosen) && QString(manager.message).contains("already a folder") && there("far2"));
        QVERIFY(QDir().rmdir(chosen + "/far2") && works(1));
        QVERIFY2(mcf_vm_start(&manager, "far2", 1), manager.message);
        QVERIFY(!move(chosen) && QString(manager.message).contains("is running") && mcf_vm_stop(&manager, "far2") && !there("far2"));
        {   /* In the window. */
            MainWindow w(manager);
            w.show();
            find<QTabWidget>(w, "tabs")->setCurrentIndex(0);
            auto *table = find<QTableWidget>(w, "table");
            QTRY_VERIFY((w.selectVm("far2"), table->currentRow() >= 0 && table->item(table->currentRow(), 0)->text() == "far2"));
            QTRY_VERIFY(find<QAction>(w, "moveVm")->isEnabled());
            QTimer::singleShot(300, [&] {
                auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                if (!d || d->objectName() != "moveVm")
                    qFatal("the window for moving did not open");
                QPushButton *go = nullptr;
                for (auto *b : d->findChildren<QPushButton *>())
                    if (b->text() == "&Move")
                        go = b;
                auto *folder = find<QComboBox>(*d, "folder");
                QVERIFY(go && !go->isEnabled()); /* it is there now */
                folder->setCurrentIndex(1);
                QVERIFY(go->isEnabled());
                picture(*d, "move-vm");
                QTest::mouseClick(go, Qt::LeftButton);
            });
            find<QAction>(w, "moveVm")->trigger();
            QVERIFY(there("far2/disk.qcow2") && !close("disk.qcow2"));
            QTRY_VERIFY(find<QAction>(w, "start")->isEnabled());

            /* Its drive is unplugged. Here the settings name another folder instead, because Windows
             * does not let a folder in use disappear. */
            const auto setStore = [&](const QString &from, const QString &to) {
                QFile conf(home.path() + "/vms/far2/vm.conf");
                if (!conf.open(QIODevice::ReadOnly))
                    return false;
                const QByteArray text = conf.readAll().replace(("store=" + from).toUtf8(), ("store=" + to).toUtf8());
                conf.close();
                return conf.open(QIODevice::WriteOnly) && conf.write(text) == text.size();
            };
            const QString missing = drive.path() + "/unplugged";
            const auto state = [&] { return table->item(table->currentRow(), 1)->text(); };
            const auto says = [&](const char *text) {
                for (auto *label : w.findChildren<QLabel *>())
                    if (label->isVisible() && label->text().contains(text))
                        return true;
                return false;
            };
            const auto off = qScopeGuard([this] { mcf_vm_stop(&manager, "far2"); }); /* also after a failure */
            QVERIFY(setStore(chosen, missing));
            QTRY_COMPARE(state(), "Off, disks missing");
            QVERIFY(says("connect that drive") && setStore(missing, chosen));
            QTRY_COMPARE(state(), "Off");
            QVERIFY2(mcf_vm_start(&manager, "far2", 1), manager.message);
            QTRY_COMPARE(state(), "Running");
            QVERIFY(setStore(chosen, missing));
            QTRY_COMPARE(state(), "Disks missing");
            QVERIFY(says("nothing is being saved") && find<QAction>(w, "powerOff")->isEnabled());
            picture(w, "disks-missing");
            QVERIFY(setStore(missing, chosen));
            QTRY_COMPARE(state(), "Needs a restart");
            QVERIFY(says("It is back") && mcf_vm_stop(&manager, "far2"));
            QTRY_COMPARE(state(), "Off");
        }
        QVERIFY2(works(1), manager.message);
        const QString other = drive.path() + "/third/deeper";
        QVERIFY2(move(other) && QFileInfo::exists(other + "/far2/disk2.qcow2") && !there("far2") && works(1), manager.message);
        QVERIFY2(move(chosen) && works(1), manager.message);
        QVERIFY2(mcf_vm_reset(&manager, "far2") && works(0), manager.message);

        /* A folder that is there already is never used, nor deleted. */
        QVERIFY(QDir().mkpath(chosen + "/mine"));
        QFile mine(chosen + "/mine/disk.qcow2");
        QVERIFY(mine.open(QIODevice::WriteOnly) && mine.write("x") == 1);
        mine.close();
        mcf_vm third{};
        qstrcpy(third.name, "mine");
        qstrcpy(third.iso, iso.toUtf8().constData());
        qstrcpy(third.store, chosen.toUtf8().constData());
        QVERIFY(!mcf_vm_create(&manager, &third, 1, nullptr) && QString(manager.message).contains("already a folder"));
        QVERIFY(mine.size() == 1 && !QFileInfo::exists(home.path() + "/vms/mine"));

        /* The drive is not connected. */
        const QString away = drive.path() + "/away";
        QVERIFY(QDir().rename(chosen, away));
        QVERIFY(!mcf_vm_start(&manager, "far2", 1) && QString(manager.message).contains("connect it"));
        QVERIFY(mcf_vm_snapshots(&manager, "far2", all) < 0 && !mcf_vm_reset(&manager, "far2") && !mcf_vm_add_disk(&manager, "far2", 0, 1) && !mcf_vm_remove_disk(&manager, "far2", 2));
        QVERIFY(mcf_vm_load(&manager, "far2", &got) && got.extra[0] == 1);
        QVERIFY(QDir().rename(away, chosen));

        /* Deleting: with a file that is not ours, after damage to the settings, and without the drive. */
        QFile note(chosen + "/far2/note.txt");
        QVERIFY(note.open(QIODevice::WriteOnly));
        note.close();
        QVERIFY(!mcf_vm_delete(&manager, "far2") && QString(manager.message).contains("did not create") && note.exists());
        QVERIFY(note.remove());
        QFile conf(home.path() + "/vms/far2/vm.conf");
        QVERIFY(conf.open(QIODevice::Append) && conf.write("nonsense=1\n") > 0);
        conf.close();
        QVERIFY(!mcf_vm_load(&manager, "far2", &got));
        QVERIFY2(mcf_vm_delete(&manager, "far2") && !there("far2") && there("far1/disk.qcow2"), manager.message);
        MainWindow w(manager);
        w.show();
        find<QTabWidget>(w, "tabs")->setCurrentIndex(0);
        auto *table = find<QTableWidget>(w, "table");
        QTRY_VERIFY((w.selectVm("far1"), table->currentRow() >= 0 && table->item(table->currentRow(), 0)->text() == "far1"));
        QTRY_VERIFY(find<QAction>(w, "delete")->isEnabled());
        QVERIFY(QDir().rename(chosen, away));
        answer(QMessageBox::Yes, &said);
        find<QAction>(w, "delete")->trigger();
        QVERIFY(said.contains("was not found") && said.contains("stay there"));
        QTRY_VERIFY(!QFileInfo::exists(home.path() + "/vms/far1"));
        QVERIFY(QFileInfo::exists(away + "/far1/disk.qcow2"));
        for (const char *name : {"farimage", "farimage2"}) {
            QFile image(home.path() + "/images/" + name + ".qcow2");
            QVERIFY(image.setPermissions(QFile::ReadOwner | QFile::WriteOwner) && image.remove());
        }
        QSettings().remove("diskFolders");
    }

    void usb()
    {
        QTemporaryDir outside;
        const QString shared = QDir::cleanPath(outside.path()) + "/shared";
        const auto write = [](const QString &path, const char *text) {
            QFile f(path);
            return f.open(QIODevice::WriteOnly) && f.write(text) == qint64(strlen(text));
        };
        QVERIFY(QDir().mkpath(shared) && write(shared + "/a.txt", "before") && write(shared + "/b.txt", "before"));
        mcf_vm vm{};
        qstrcpy(vm.name, "stick");
        qstrcpy(vm.iso, iso.toUtf8().constData());
        qstrcpy(vm.accel, "tcg"); /* works on every computer */
        QVERIFY2(mcf_vm_create(&manager, &vm, 1, nullptr) && mcf_vm_eject(&manager, "stick") && mcf_vm_start(&manager, "stick", 1), manager.message);
        const auto off = qScopeGuard([this] { mcf_vm_stop(&manager, "stick"); }); /* also after a failure */
        const QString drive = home.path() + "/vms/stick/usb.img";
        const auto setMounted = [&](bool on) { /* as Linux does while it uses the drive */
            QFile f(drive);
            return f.open(QIODevice::ReadWrite) && f.seek(2048 * 512 + 65) && f.putChar(on ? 1 : 0);
        };

        MainWindow w(manager);
        w.show();
        find<QTabWidget>(w, "tabs")->setCurrentIndex(0);
        auto *table = find<QTableWidget>(w, "table");
        auto *action = find<QAction>(w, "usb");
        QTRY_VERIFY((w.selectVm("stick"), table->currentRow() >= 0 && table->item(table->currentRow(), 0)->text() == "stick"));
        const auto plug = [&] {
            QTRY_VERIFY(action->isEnabled() && action->text().startsWith("Plug in"));
            QTimer::singleShot(300, [&] {
                auto *d = qobject_cast<UsbDialog *>(QApplication::activeModalWidget());
                if (!d)
                    qFatal("the window for USB drives did not open");
                d->addFolder(shared);
                auto *size = find<QLabel>(*d, "usbSize");
                if (!QTest::qWaitFor([&] { return size->text().contains("2 files"); }))
                    qFatal("the files were not counted");
                picture(*d, "usb");
                QTest::mouseClick(find<QPushButton>(*d, "usbPlug"), Qt::LeftButton);
            });
            action->trigger();
            QTRY_VERIFY_WITH_TIMEOUT(action->isEnabled() && action->text().startsWith("Unplug"), 15000);
        };
        const auto offered = [this] {
            UsbDialog d(manager, "x", true);
            return d.folder();
        };
        QString said;

        /* A folder that cannot be used, and then one that can. */
        {
            UsbDialog d(manager, "stick", true);
            d.addFolder(home.path());
            auto *button = find<QPushButton>(d, "usbPlug");
            auto *size = find<QLabel>(d, "usbSize");
            d.show();
            QTRY_VERIFY(size->text().contains("outside it") && !button->isEnabled());
            QTRY_VERIFY(size->height() >= size->heightForWidth(size->width())); /* all of it can be read */
            picture(d, "usb-refused");
            d.addFolder(shared);
            QVERIFY(button->isEnabled()); /* no need to wait for the counting */
            QTRY_COMPARE(size->text(), QString("It has 2 files: less than 1 MB."));
            QVERIFY(QDir().mkpath(outside.path() + "/many"));
            for (int i = 0; i < 3000; i++)
                QVERIFY(write(outside.path() + "/many/" + QString::number(i), "x"));
            d.addFolder(outside.path() + "/many");
            QTRY_VERIFY(size->text().contains("000 files") && size->text().contains("This is a lot"));
            QTRY_VERIFY(size->height() >= size->heightForWidth(size->width()));
            picture(d, "usb-many");
        }

        /* Canceled while it waits for another drive. */
        {
            mcf_lock *lock = mcf_lock_take((home.path() + "/usb.lock").toUtf8().constData());
            QVERIFY(lock);
            const auto release = qScopeGuard([lock] { mcf_lock_release(lock); });
            QTRY_VERIFY(action->isEnabled() && action->text().startsWith("Plug in"));
            QTimer::singleShot(300, [&] {
                auto *d = qobject_cast<UsbDialog *>(QApplication::activeModalWidget());
                if (!d)
                    qFatal("the window for USB drives did not open");
                d->addFolder(shared);
                QTest::mouseClick(find<QPushButton>(*d, "usbPlug"), Qt::LeftButton);
            });
            action->trigger();
            QProgressDialog *progress = nullptr;
            QTRY_VERIFY((progress = w.findChild<QProgressDialog *>("usbProgress")) && progress->isVisible() && progress->labelText().startsWith("Waiting"));
            picture(*progress, "usb-waiting");
            QTest::mouseClick(progress->findChild<QPushButton *>(), Qt::LeftButton);
            QTRY_VERIFY(action->isEnabled() && !w.findChild<QProgressDialog *>("usbProgress"));
            QVERIFY(action->text().startsWith("Plug in") && !QFileInfo::exists(drive) && !QApplication::activeModalWidget());
        }
        plug();
        QVERIFY(QFileInfo::exists(drive));
        QCOMPARE(offered(), shared);
        picture(w, "usb-plugged");

        QVERIFY(setMounted(true)); /* refused, and then done anyway */
        answer(QMessageBox::Cancel, &said);
        action->trigger();
        QTRY_VERIFY(said.contains("still using"));
        QTRY_VERIFY(action->isEnabled() && action->text().startsWith("Unplug"));
        QString then;
        answerBoth(QMessageBox::Ignore, QMessageBox::Ok, &said, &then);
        action->trigger();
        QTRY_VERIFY(then.contains("not unmounted"));
        QVERIFY(!QFileInfo::exists(drive));

        /* The folder is away. Then its drive is thrown away. */
        plug();
        QVERIFY(QDir().rename(shared, shared + "2"));
        answer(QMessageBox::Cancel, &said);
        action->trigger();
        QTRY_VERIFY(said.contains("was not found"));
        QTRY_VERIFY(action->isEnabled() && QFileInfo::exists(drive));
        QVERIFY(QDir().rename(shared + "2", shared));

        /* Files deleted in the VM. An empty drive is made from an empty folder. */
        QVERIFY(QDir().mkpath(outside.path() + "/empty"));
        {
            mcf_fat_list none{};
            const char *where;
            FILE *f = fopen(drive.toUtf8().constData(), "r+b");
            QVERIFY(f && !mcf_fat_write(f, qint64(1) << 32, outside.path().toUtf8().constData(), &none, &where, nullptr) && fclose(f) == 0);
        }
        answer(QMessageBox::Yes, &said);
        action->trigger();
        QTRY_VERIFY(said.contains("These were deleted") && said.contains("a.txt"));
        QTRY_VERIFY(!QFileInfo::exists(shared + "/a.txt") && !QFileInfo::exists(shared + "/b.txt"));
        QTRY_VERIFY(action->isEnabled() && action->text().startsWith("Plug in"));
        QVERIFY2(mcf_vm_stop(&manager, "stick") && mcf_vm_delete(&manager, "stick"), manager.message);
        QSettings().remove("usbFolders");
    }

    void cd()
    {
        QTemporaryDir outside;
        const QString one = QDir::cleanPath(outside.path()) + "/one, first.iso", two = QDir::cleanPath(outside.path()) + "/two.iso";
        const auto write = [](const QString &path, const QByteArray &start, const QByteArray &mark) {
            QFile f(path);
            return f.open(QIODevice::WriteOnly) && f.write(start + QByteArray(32769 - start.size(), '\0') + mark + QByteArray(4096, '\0')) > 0;
        };
        QVERIFY(write(one, "", "CD001") && write(two, "", "BEA01"));
        mcf_vm vm{};
        qstrcpy(vm.name, "player");
        qstrcpy(vm.iso, iso.toUtf8().constData());
        qstrcpy(vm.accel, "tcg"); /* works on every computer */
        QVERIFY2(mcf_vm_create(&manager, &vm, 1, nullptr) && mcf_vm_eject(&manager, "player"), manager.message);
        const auto off = qScopeGuard([this] { mcf_vm_stop(&manager, "player"); }); /* also after a failure */
        const auto inDrive = [this] {
            char path[MCF_PATH];
            return mcf_cd_file(&manager, "player", path) ? QString::fromUtf8(path) : QString();
        };

        /* What is not a disc is refused, with the reason. */
        const QString wrong = outside.path() + "/wrong.bin";
        const auto refusal = [&](const QString &file) {
            return mcf_cd_insert(&manager, "player", file.toUtf8().constData(), 0, nullptr) ? QString() : QString::fromUtf8(manager.message);
        };
        QVERIFY(write(wrong, "", "hello") && refusal(wrong).contains("Choose an ISO file"));
        QVERIFY(write(wrong, QByteArray::fromHex("00ffffffffffffffffffff00"), "") && refusal(wrong).contains("BIN and CUE"));
        QVERIFY(refusal(outside.path()).contains("USB drive") && refusal(outside.path() + "/none.iso").contains("there is no file"));
        QVERIFY(!mcf_cd_eject(&manager, "player", 0, nullptr) && QString(manager.message).contains("no disc"));

        MainWindow w(manager);
        w.show();
        find<QTabWidget>(w, "tabs")->setCurrentIndex(0);
        auto *table = find<QTableWidget>(w, "table");
        auto *action = find<QAction>(w, "cd");
        QTRY_VERIFY((w.selectVm("player"), table->currentRow() >= 0 && table->item(table->currentRow(), 0)->text() == "player"));
        const auto use = [&](const QString &file, const char *image) { /* no file: eject */
            QTRY_VERIFY(action->isEnabled());
            QTimer::singleShot(300, [&, file, image] {
                auto *d = qobject_cast<CdDialog *>(QApplication::activeModalWidget());
                if (!d)
                    qFatal("the window for discs did not open");
                if (!file.isEmpty())
                    d->addFile(file);
                if (image)
                    picture(*d, image);
                QTest::mouseClick(find<QPushButton>(*d, file.isEmpty() ? "cdEject" : "cdInsert"), Qt::LeftButton);
            });
            action->trigger();
            QTRY_COMPARE_WITH_TIMEOUT(inDrive(), file, 15000);
            QTRY_VERIFY(action->isEnabled());
        };
        /* While it is off. The disc must be there when it starts. */
        use(one, "cd-off");
        QVERIFY(QFile::rename(one, one + "2") && !mcf_vm_start(&manager, "player", 1) && QString(manager.message).contains("eject it"));
        QVERIFY(QFile::rename(one + "2", one));
        QVERIFY2(mcf_vm_start(&manager, "player", 1), manager.message);
        /* While it runs: another one, none, and one again. */
        use(two, nullptr);
        QTRY_VERIFY(find<QLabel>(w, "facts")->text().contains("two.iso"));
        picture(w, "cd-inserted");
        use(QString(), "cd-running");
        QTRY_VERIFY(!find<QLabel>(w, "facts")->text().contains("two.iso"));
        use(one, nullptr);
        {
            CdDialog d("x", one, true, false); /* offers the one before, not the one that is in */
            QCOMPARE(d.file(), two);
        }
        QVERIFY2(mcf_vm_stop(&manager, "player") && mcf_vm_delete(&manager, "player"), manager.message);
        QVERIFY(!QFileInfo::exists(home.path() + "/vms/player") && QFileInfo::exists(one));
        QSettings().remove("cdFiles");
    }

    void snapshots()
    {
        mcf_vm vm{};
        mcf_snapshot all[MCF_MAX_SNAPSHOTS];
        qstrcpy(vm.name, "broken");
        qstrcpy(vm.iso, iso.toUtf8().constData());
        vm.memory = 128;
        const bool real = qEnvironmentVariableIsSet("MCF_VM_TEST"); /* opens a window of QEMU */
        QVERIFY2(mcf_vm_create(&manager, &vm, 1, nullptr), manager.message);
        QCOMPARE(mcf_vm_snapshots(&manager, "broken", all), 0);
        for (const char *bad : {"", " a", "a ", "-a", "12", "a\"b", "a\nb", "\u00e9", "1234567890123456789012345678901234567890123456789012345678901a"})
            QVERIFY2(!mcf_vm_snapshot_take(&manager, "broken", bad) && QString(manager.message).contains("not a valid name"), bad);
        QVERIFY(!mcf_vm_snapshot_take(&manager, "nobody", "a") && !mcf_vm_snapshot_restore(&manager, "broken", "a") && !mcf_vm_snapshot_delete(&manager, "broken", "a"));
        QVERIFY(mcf_vm_snapshots(&manager, "nobody", all) < 0);

        MainWindow w(manager);
        w.show();
        find<QTabWidget>(w, "tabs")->setCurrentIndex(0);
        w.selectVm("broken");
        QTRY_VERIFY(find<QAction>(w, "snapshots")->isEnabled() && find<QAction>(w, "start")->isEnabled());
        find<QAction>(w, "snapshots")->trigger();
        QPointer<QDialog> dialog = w.findChild<QDialog *>("snapshots");
        QVERIFY(dialog);
        auto *name = find<QLineEdit>(*dialog, "snapshotName");
        auto *take = find<QPushButton>(*dialog, "snapshotTake"), *back = find<QPushButton>(*dialog, "snapshotRestore"), *drop = find<QPushButton>(*dialog, "snapshotDrop");
        auto *list = find<QTableWidget>(*dialog, "snapshotList");
        auto *state = find<QLabel>(*dialog, "snapshotState");
        QTRY_COMPARE(state->text(), "There are no snapshots yet.");
        QVERIFY(!take->isEnabled() && !back->isEnabled() && !drop->isEnabled());
        QTest::keyClicks(name, "12");
        QVERIFY(!take->isEnabled() && state->text().contains("letter"));
        name->clear();
        QTest::keyClicks(name, "Before the \"firewall lab"); /* the quote is not accepted */
        QCOMPARE(name->text(), "Before the firewall lab");
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        QTest::mouseClick(take, Qt::LeftButton);
        QTRY_COMPARE(list->rowCount(), 1);
        QVERIFY(name->text().isEmpty());
        QTest::keyClicks(name, "Before the firewall lab");
        QTRY_VERIFY(!take->isEnabled() && state->text().contains("already"));
        name->clear();
        QTRY_VERIFY(name->isEnabled());
        QTest::keyClicks(name, "Second");
        QTRY_VERIFY(take->isEnabled());
        QTest::mouseClick(take, Qt::LeftButton);
        QTRY_COMPARE(list->rowCount(), 2);
        QCOMPARE(list->item(0, 0)->text(), "Second"); /* the newest first */
        QCOMPARE(mcf_vm_snapshots(&manager, "broken", all), 2);
        QVERIFY(QString(all[0].name) == "Before the firewall lab" && qAbs(all[0].when - now) < 60);
        QVERIFY(!mcf_vm_snapshot_take(&manager, "broken", "Second") && QString(manager.message).contains("already"));

        QString said;
        list->selectRow(1);
        QTRY_VERIFY(back->isEnabled() && drop->isEnabled());
        picture(*dialog, "snapshots");
        answer(QMessageBox::Cancel, &said);
        QTest::mouseClick(back, Qt::LeftButton);
        QVERIFY(said.contains("\"Before the firewall lab\" will be erased") && !said.contains("is on"));
        answer(QMessageBox::Yes, &said);
        QTest::mouseClick(back, Qt::LeftButton);
        QTRY_VERIFY(!back->isEnabled());
        QTRY_VERIFY(back->isEnabled() && list->rowCount() == 2); /* newer ones stay */
        list->selectRow(0);
        answer(QMessageBox::Yes, &said);
        QTest::mouseClick(drop, Qt::LeftButton);
        QTRY_COMPARE(list->rowCount(), 1);
        QCOMPARE(list->item(0, 0)->text(), "Before the firewall lab");

        if (real) {
            QVERIFY2(mcf_vm_start(&manager, "broken", 0), manager.message);
            QTRY_VERIFY_WITH_TIMEOUT(state->text().contains("is on"), 5000);
            list->selectRow(0);
            QVERIFY(!name->isEnabled() && !drop->isEnabled() && back->isEnabled());
            QVERIFY(mcf_vm_snapshots(&manager, "broken", all) == 1 && !mcf_vm_snapshot_take(&manager, "broken", "x"));
            answer(QMessageBox::Yes, &said);
            QTest::mouseClick(back, Qt::LeftButton);
            QVERIFY(said.contains("started again"));
            QTRY_VERIFY(!back->isEnabled());
            QTRY_VERIFY_WITH_TIMEOUT(back->isEnabled(), 20000);
            QCOMPARE(mcf_vm_get_state(&manager, "broken"), MCF_VM_RUNNING);
            QVERIFY(mcf_vm_stop(&manager, "broken"));
        }
        QVERIFY(mcf_vm_delete(&manager, "broken"));
        QTRY_VERIFY(!dialog); /* it goes with its VM */
    }

    void vlans()
    {
        auto t = QSharedPointer<mcf_topology>::create();
        QVERIFY(mcf_topology_load(t.data(), EXAMPLES "/vlans.topology"));
        QFile file(EXAMPLES "/vlans.topology");
        QVERIFY(file.open(QIODevice::ReadOnly));
        const Design example = Design::read(QString::fromUtf8(file.readAll()), *t);
        QCOMPARE(check(example, t.data()), QString());
        QCOMPARE(example.vlansInUse(), QList<int>({10, 20}));
        const QByteArray text = example.text();
        QVERIFY(text.contains("-iface|int1\n-iface|int1.10|address=10.0.10.1/24|dhcp=server\n") && text.contains("s1.intX|s2.intX|trunk=10,20\n"));

        /* One switch, two test hosts and a router. Everybody gets addresses that fit when VLANs change. */
        Design d;
        d.title = "Mine";
        const int r = d.add(MCF_ROUTER, {300, 60}), s = d.add(MCF_SWITCH, {300, 180}), a = d.add(MCF_TEST, {150, 300}), b = d.add(MCF_TEST, {450, 300});
        for (const int other : {r, a, b})
            QCOMPARE(d.connect(s, other), QString());
        const int up = d.links[0].id, toA = d.links[1].id, toB = d.links[2].id;
        const auto address = [&d](int device, const char *iface) { const Design::Iface *i = d.iface({device, iface}); return i ? i->address : QString("none"); };
        QCOMPARE(address(r, "int1"), "192.168.0.1/24");
        d.setVlans(toB, "vlan=20");
        QCOMPARE(check(d, t.data()), QString());
        QCOMPARE(d.addVlan({r, "int1"}, 20), QString());
        QCOMPARE(check(d, t.data()), QString());
        QVERIFY(address(r, "int1.20") == "192.168.1.1/24" && address(b, "int1") == "192.168.1.11/24" && address(a, "int1") == "192.168.0.10/24");
        QVERIFY(d.findLink(up)->vlans() == "trunk=all" && d.iface({r, "int1.20"})->dhcp);
        QVERIFY(!d.addVlan({r, "int1"}, 20).isEmpty() && !d.addVlan({r, "int1"}, 1).isEmpty());
        QCOMPARE(d.addVlan({r, "int1"}, 10), QString());
        QVERIFY(d.find(r)->ifaces[1].name == "int1.10" && d.find(r)->ifaces[2].name == "int1.20");
        d.setVlans(toA, "vlan=10");
        QCOMPARE(address(a, "int1"), "192.168.2.10/24");
        d.setAddress({r, "int1.10"}, "10.9.0.1/16");
        QCOMPARE(address(a, "int1"), "10.9.2.10/16");
        QCOMPARE(check(d, t.data()), QString());
        d.setVlans(toA, "vlan=20"); /* where Test Host 2 is already */
        QCOMPARE(check(d, t.data()), QString());
        QVERIFY(address(a, "int1").startsWith("192.168.1.") && address(a, "int1") != address(b, "int1"));

        /* A second cable for another VLAN is no loop, but in the same one it is. */
        const int s2 = d.add(MCF_SWITCH, {600, 180});
        QCOMPARE(d.connect(s, s2), QString());
        QVERIFY(!d.connect(s, s2).isEmpty());
        d.setVlans(d.links.last().id, "vlan=10");
        QCOMPARE(d.connect(s, s2), QString());
        QCOMPARE(check(d, t.data()), QString());
        d.setVlans(d.links.last().id, "trunk=1,10");
        QVERIFY2(d.problem().contains("makes a loop"), qPrintable(d.problem()));
        d.remove(d.links.last().id);

        /* Costs and rules follow a VLAN's interface. A link takes its VLANs along. */
        d.setEgress({r, "int1.20"}, QString(), "default", "0.1");
        d.rules.append(d.rule(r, {"allow", "192.168.1.0/24", "any", "any"}));
        d.setAddress({r, "int1.20"}, "10.20.0.1/24");
        QCOMPARE(check(d, t.data()), QString());
        QVERIFY2(d.text().contains("r1.int1.20|default|0.1\n") && d.text().contains("-rule|allow|10.20.0.0/24|any|any\n"), d.text().constData());
        d.setVlans(up, "trunk=10");
        QCOMPARE(check(d, t.data()), QString());
        QCOMPARE(d.addVlan({r, "int1"}, 30), QString());
        QCOMPARE(d.findLink(up)->vlans(), "trunk=10,30");
        d.removeVlan({r, "int1.20"});
        QVERIFY(d.egress.isEmpty());
        d.remove(up);
        QVERIFY(d.find(r)->ifaces.isEmpty());
        QCOMPARE(check(d, t.data()), QString());

        /* The editor: the same by hand, beginning with a plain network. */
        Design plain, last;
        plain.title = "Mine";
        const int pr = plain.add(MCF_ROUTER, {300, 60}), ps = plain.add(MCF_SWITCH, {300, 180}), pa = plain.add(MCF_TEST, {150, 300}), pb = plain.add(MCF_HOST, {450, 300});
        for (const int other : {pr, pa, pb})
            QCOMPARE(plain.connect(ps, other), QString());
        const auto named = [](const char *start, int id) { return QString("%1-%2").arg(start).arg(id); };
        {
            NetworkEditor w("lab", plain, {}, [&](const Design &now, const Design &) { last = now; return QString(); });
            w.show();
            auto *canvas = find<NetworkCanvas>(w, "canvas");
            const auto select = [canvas](int id) {
                canvas->select(id);
                emit canvas->selectionChanged();
            };
            const QString vlanA = named("vlan", plain.links[1].id), vlanB = named("vlan", plain.links[2].id), upper = named("carries", plain.links[0].id);
            select(ps);
            QTRY_VERIFY(w.findChild<QSpinBox *>(vlanA));
            QVERIFY(!w.findChild<QComboBox *>(named("carries", plain.links[1].id)) && w.findChild<QComboBox *>(upper)); /* a test host has only one */
            w.findChild<QSpinBox *>(vlanA)->setValue(10);
            QTRY_COMPARE(w.findChild<QToolButton *>("box-test1")->text(), "Link to Test Host 1  -  VLAN 10");
            select(plain.links[2].id);
            QTRY_VERIFY(w.findChild<QSpinBox *>(vlanB));
            w.findChild<QSpinBox *>(vlanB)->setValue(20);
            picture(w, "editor-vlan-link");
            select(pr);
            QTRY_VERIFY(w.findChild<QSpinBox *>("newVlan-int1"));
            QCOMPARE(find<QSpinBox>(w, "newVlan-int1")->value(), 10);
            QTest::mouseClick(find<QPushButton>(w, "addVlan-int1"), Qt::LeftButton);
            QTRY_VERIFY(w.findChild<QToolButton *>("box-int1.10"));
            QTRY_COMPARE(find<QSpinBox>(w, "newVlan-int1")->value(), 20);
            QTest::mouseClick(find<QPushButton>(w, "addVlan-int1"), Qt::LeftButton);
            QTRY_VERIFY(w.findChild<QToolButton *>("box-int1.20"));
            QCOMPARE(find<QToolButton>(w, "box-int1.20")->text(), "int1.20  VLAN 20  -  192.168.2.1");
            picture(w, "editor-vlan-router");
            auto *carries = w.findChild<QComboBox *>(upper);
            QCOMPARE(carries->currentIndex(), 1);
            carries->setCurrentIndex(2);
            emit carries->activated(2);
            const QString list = named("vlans", plain.links[0].id);
            QTRY_VERIFY(w.findChild<QLineEdit *>(list));
            QCOMPARE(w.findChild<QLineEdit *>(list)->text(), "10, 20");
            w.findChild<QLineEdit *>(list)->setText("10");
            emit w.findChild<QLineEdit *>(list)->editingFinished();
            const auto says = [&w](const QString &text) {
                const QList<QLabel *> labels = w.findChildren<QLabel *>();
                return std::any_of(labels.cbegin(), labels.cend(), [&text](const QLabel *l) { return l->text() == text; });
            };
            QTRY_VERIFY(says("Not connected: the link of int1 does not carry VLAN 20."));
            QTest::mouseClick(find<QPushButton>(w, "drop-int1.20"), Qt::LeftButton);
            QTRY_VERIFY(!w.findChild<QToolButton *>("box-int1.20"));
            QTest::mouseClick(find<QPushButton>(w, "save"), Qt::LeftButton);
            QCOMPARE(check(last, t.data()), QString());
            QVERIFY2(last.text().contains("|trunk=10\n") && last.text().contains("s1.intX|test1.int1|vlan=10\n") && last.text().contains("-iface|int1.10|address=192.168.1.1/24|dhcp=server\n"), last.text().constData());
            w.close();
        }
        {
            NetworkEditor w("lab", example, {}, [&](const Design &, const Design &) { return QString(); });
            w.show();
            picture(w, "editor-vlans");
            w.close();
        }

        /* A running network. */
        QString said;
        MainWindow w(manager);
        w.show();
        w.openNetwork(EXAMPLES "/vlans.topology");
        auto *page = w.findChild<NetworkPage *>();
        QTRY_VERIFY(page->selected() && find<QAction>(w, "startNet")->isEnabled());
        find<QAction>(w, "startNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(page->selected()->running && find<QAction>(w, "stopNet")->isEnabled(), 15000);
        const auto keep = [](void *, const char *) { return 1; };
        QVERIFY(mcf_lab_test(&manager, "vlans", "staff1", "staff2", MCF_PING, 0, keep, nullptr));
        QVERIFY(mcf_lab_test(&manager, "vlans", "staff1", "guest2", MCF_PING, 0, keep, nullptr));
        picture(w, "window-vlans");
        emit page->deviceClicked("s1");
        QPointer<DeviceDialog> dialog = w.findChild<DeviceDialog *>();
        QVERIFY(dialog);
        auto *table = find<QTableWidget>(*dialog, "table");
        QTRY_VERIFY(table->rowCount() >= 5 && table->columnCount() == 5);
        QCOMPARE(table->horizontalHeaderItem(1)->text(), "VLAN");
        QStringList seen;
        for (int row = 0; row < table->rowCount(); row++)
            seen.append(table->item(row, 1)->text() + " " + table->item(row, 3)->text());
        QVERIFY2(seen.contains("10 Staff 1") && seen.contains("20 Guest 2") && seen.contains("10 Office Router") && seen.contains("20 Office Router"), qPrintable(seen.join(", ")));
        picture(*dialog, "device-vlans");
        dialog->close();
        find<QAction>(w, "stopNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(find<QAction>(w, "deleteNet")->isEnabled(), 15000);
        answer(QMessageBox::Yes, &said);
        find<QAction>(w, "deleteNet")->trigger();
        QTRY_VERIFY(!page->selected());
    }

    /* Measured delays between regions, one hour after the other. */
    void replay()
    {
        QString said;
        MainWindow w(manager);
        w.show();
        w.openNetwork(EXAMPLES "/three-clouds.topology");
        auto *page = w.findChild<NetworkPage *>();
        QTRY_VERIFY(page->selected() && find<QAction>(w, "startNet")->isEnabled());
        find<QAction>(w, "startNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(page->selected()->running && find<QAction>(w, "stopNet")->isEnabled(), 15000);
        emit page->deviceClicked("clouds");
        QPointer<DeviceDialog> dialog = w.findChild<DeviceDialog *>();
        QVERIFY(dialog);
        QTest::mouseClick(find<QToolButton>(*dialog, "replay"), Qt::LeftButton);
        auto *choose = find<QPushButton>(*dialog, "replayChoose"), *start = find<QPushButton>(*dialog, "replayStart"),
             *pause = find<QPushButton>(*dialog, "replayPause"), *stop = find<QPushButton>(*dialog, "replayStop");
        auto *data = find<QLabel>(*dialog, "replayData"), *now = find<QLabel>(*dialog, "replayNow"), *message = find<QLabel>(*dialog, "replayMessage"),
             *duration = find<QLabel>(*dialog, "replayDuration");
        auto *from = find<QDateTimeEdit>(*dialog, "replayFrom"), *to = find<QDateTimeEdit>(*dialog, "replayTo");
        auto *hour = find<QSpinBox>(*dialog, "replayHour");
        auto *place = find<QSlider>(*dialog, "replayPlace");
        QTRY_VERIFY(choose->isEnabled());
        QVERIFY(!start->isEnabled() && !pause->isEnabled() && !stop->isEnabled() && !place->isVisible() && data->text().contains("No measurements"));
        dialog->loadMeasurements(EXAMPLES);
        QTRY_VERIFY(message->text().contains("in no file") || message->text().contains("Read 1 files")); /* the one that the catalog is made of */
        dialog->loadMeasurements(home.path());
        QTRY_VERIFY(message->text().contains("has no files like"));
        dialog->loadMeasurements(EXAMPLES "/made-up-day");
        QTRY_VERIFY(message->text().contains("Read 24 files") && start->isEnabled() && data->text().contains("1 Jan 2025"));
        QCOMPARE(message->text(), "Read 24 files. Round trips take from 81.5 to 383.5 ms.");
        QCOMPARE(from->dateTime().toString("yyyyMMdd-HHmm") + to->dateTime().toString("yyyyMMdd-HHmm"), "20250101-000020250101-2300");
        QCOMPARE(duration->text(), "This takes 24 minutes.");
        hour->setValue(3600);
        QCOMPARE(duration->text(), "This takes 24.0 hours.");
        from->setDateTime(to->dateTime().addSecs(-3600));
        to->setDateTime(from->dateTime().addSecs(-3600));
        QVERIFY(!start->isEnabled() && duration->text().contains("must be after"));
        to->setDateTime(QDateTime({2025, 1, 1}, {12, 0}, QTimeZone::utc()));
        from->setDateTime(QDateTime({2025, 1, 1}, {8, 0}, QTimeZone::utc()));
        QTest::mouseClick(start, Qt::LeftButton);
        QTRY_VERIFY(pause->isEnabled() && stop->isEnabled() && place->isVisible());
        QTRY_VERIFY(now->text().contains("08:00  (1 of 5)"));
        QVERIFY(!start->isEnabled() && !choose->isEnabled() && !from->isEnabled() && place->maximum() == 4);

        const auto trip = [this](const char *a, const char *b) {
            double ms = 0;
            mcf_lab_test(&manager, "three-clouds", a, b, MCF_PING, 0, [](void *context, const char *line) {
                const QString text = QString::fromUtf8(line);
                if (const qsizetype at = text.indexOf(" in "); at >= 0)
                    *static_cast<double *>(context) = text.mid(at + 4).section(' ', 0, 0).toDouble();
                return int(*static_cast<double *>(context) == 0);
            }, &ms);
            return ms;
        };
        double ms = trip("mirror", "user");
        QVERIFY2(ms > 203 && ms < 225, qPrintable(QString::number(ms)));
        place->setSliderDown(true); /* go on from 10:00, when that way is slow */
        place->setSliderPosition(2);
        QVERIFY(now->text().contains("Go to") && now->text().contains("10:00"));
        place->setSliderDown(false);
        QTRY_VERIFY(now->text().contains("10:00  (3 of 5)"));
        ms = trip("mirror", "user");
        QVERIFY2(ms > 383 && ms < 390, qPrintable(QString::number(ms)));
        QTest::mouseClick(pause, Qt::LeftButton);
        QTRY_VERIFY(now->text().contains("paused") && pause->text().contains("ontinue"));
        picture(*dialog, "device-replay");
        QTest::mouseClick(pause, Qt::LeftButton);
        QTRY_VERIFY(!now->text().contains("paused"));
        QTest::mouseClick(stop, Qt::LeftButton);
        QTRY_VERIFY(start->isEnabled() && !place->isVisible());
        ms = trip("mirror", "user");
        QVERIFY2(ms > 203 && ms < 206, qPrintable(QString::number(ms)));

        /* It ends by itself, and is still there after the network was off. */
        QVERIFY(mcf_lab_request(&manager, "three-clouds", "replay|start|20250101-2200||100", nullptr, nullptr));
        QTRY_VERIFY(now->text().contains("Finished"));
        find<QAction>(w, "stopNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(find<QAction>(w, "deleteNet")->isEnabled(), 15000);
        QTRY_VERIFY(!stop->isEnabled() && !start->isEnabled() && !choose->isEnabled());
        find<QAction>(w, "startNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(start->isEnabled(), 15000);
        find<QAction>(w, "stopNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(find<QAction>(w, "deleteNet")->isEnabled(), 15000);
        answer(QMessageBox::Yes, &said);
        find<QAction>(w, "deleteNet")->trigger();
        QTRY_VERIFY(!page->selected());
        QVERIFY(!QFileInfo::exists(QString::fromUtf8(manager.home) + "/networks/three-clouds"));
    }

    /* The program opens on the page where it was closed. */
    void rememberPage()
    {
        QSettings().remove("page");
        for (int page : {0, 1, 2, 0}) {
            MainWindow w(manager);
            auto *tabs = find<QTabWidget>(w, "tabs");
            QCOMPARE(tabs->currentIndex(), QSettings().value("page").toInt());
            tabs->setCurrentIndex(page);
            w.close();
            QCOMPARE(QSettings().value("page").toInt(), page);
        }
        QSettings().clear();
    }

    void cleanupTestCase() { mcf_net_stop(); }
};

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    const QStringList only = QApplication::arguments().mid(2);
    /* So that real settings are left alone, and those of other tests at the same time. */
    QApplication::setApplicationName("MCFabric test"); /* short, as it is part of the path of sockets */
    QApplication::setOrganizationName("MCFabric test " + only.value(only.size() - 1));
    if (argc > 1 && strcmp(argv[1], "-")) /* a folder, or "-" for none */
        pictures = argv[1];
    TestGui test;
    return QTest::qExec(&test, QStringList{argv[0]} + only);
}

#include "test_gui.moc"
