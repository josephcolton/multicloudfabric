/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Uses the windows as a person would, without showing them. VMs are created
 * with the real qemu-img, but are not started. With a folder as argument, it
 * also saves pictures of the windows there. */
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QSettings>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QtTest>

#include "gui/echo_dialog.h"
#include "gui/main_window.h"
#include "gui/new_network_dialog.h"
#include "gui/new_vm_dialog.h"

extern "C" {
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

private slots:
    void initTestCase()
    {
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
        NewVmDialog d(manager, {"taken"});
        auto *name = find<QLineEdit>(d, "name");
        auto *installer = find<QLineEdit>(d, "installer");
        auto *create = find<QPushButton>(d, "create");
        auto *message = find<QLabel>(d, "message");
        auto *memory = find<QDoubleSpinBox>(d, "memory");
        QVERIFY(!create->isEnabled() && message->text().contains("name"));
        QTest::keyClicks(name, "My Server");
        QVERIFY(!create->isEnabled() && message->text().contains("lowercase"));
        name->clear();
        QTest::keyClicks(name, "taken");
        QVERIFY(!create->isEnabled() && message->text().contains("already"));
        name->clear();
        QTest::keyClicks(name, "server1");
        QVERIFY(!create->isEnabled() && message->text().contains("ISO"));
        QTest::keyClicks(installer, "no-such-file.iso");
        QVERIFY(!create->isEnabled() && message->text().contains("no such file"));
        QCOMPARE(memory->value(), 4.0);
        d.setInstaller(iso);
        QVERIFY(create->isEnabled() && message->text().isEmpty());
        QCOMPARE(memory->value(), 2.0); /* a server needs less */
        mcf_vm vm = d.settings();
        QCOMPARE(QString(vm.name), "server1");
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
        QTemporaryDir folder;
        NewNetworkDialog d(manager, {"taken"}, folder.path());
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
        QVERIFY(refused("lowercase"));
        name->setText("taken");
        QVERIFY(refused("already a network"));
        QFile old(folder.filePath("old.topology"));
        QVERIFY(old.open(QIODevice::WriteOnly));
        old.close();
        name->setText("old");
        QVERIFY(refused("already a file"));
        name->setText("my-lan");
        QVERIFY(create->isEnabled() && message->text().contains("my-lan.topology"));
        QVERIFY(range->text().contains("192.168.0.128") && range->text().contains("192.168.0.254"));

        /* Mistakes, including text that has a meaning in the file. */
        for (const char *bad : {"", "192.168.0.1", "192.168.0.300/24", "192.168.0.1/24|nat", "10.0.0.1/24#"}) {
            address->setText(bad);
            QVERIFY(refused("like 192.168.0.1/24"));
        }
        address->setText("192.168.0.0/24");
        QVERIFY(refused("network or broadcast") && !message->text().contains("line "));
        address->setText("192.168.0.1/24");
        for (const char *bad : {"a|b", "a#b", "[links]", "-iface", "a b", "a.b"}) {
            host(0, 0)->setText(bad);
            QVERIFY(refused("can only have letters"));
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
        QCOMPARE(w.useFolder(home.path()), QString());
        QTRY_COMPARE_WITH_TIMEOUT(table->rowCount(), 1, 5000);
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
        w.saveNetworksIn(home.filePath("documents/MCFabric"));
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
        QString made = home.filePath("documents/MCFabric/my-lan.topology");
        QVERIFY(QFile::exists(made));
        QTRY_VERIFY(find<QAction>(w, "startNet")->isEnabled());
        find<QAction>(w, "startNet")->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(list->item(0)->text(), "my-lan\nRunning", 15000);
        find<QAction>(w, "stopNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(find<QAction>(w, "deleteNet")->isEnabled(), 15000);
        answer(QMessageBox::Yes, &said);
        find<QAction>(w, "deleteNet")->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(list->count(), 0, 5000);
        QVERIFY(QFile::exists(made));

        /* An existing file is never replaced, and a failure leaves none behind. */
        answer(QMessageBox::Ok, &said);
        w.createNetwork(made, "other");
        QTRY_VERIFY(said.contains("cannot create"));
        QVERIFY(QFileInfo(made).size() > 5);
        said.clear();
        answer(QMessageBox::Ok, &said);
        w.createNetwork(home.filePath("documents/MCFabric/broken.topology"), "nonsense\n");
        QTRY_VERIFY(said.contains("line 1"));
        QVERIFY(!QFile::exists(home.filePath("documents/MCFabric/broken.topology")));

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

        /* A network of echo hosts needs no virtual machines, and can test itself. */
        w.openNetwork(EXAMPLES "/three-routers.topology");
        QTRY_COMPARE_WITH_TIMEOUT(list->count(), 3, 10000);
        QTRY_VERIFY(list->currentRow() == 2 && find<QAction>(w, "startNet")->isEnabled());
        QVERIFY(!hosts->isVisible() && !find<QAction>(w, "testNet")->isEnabled());
        find<QAction>(w, "startNet")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(find<QAction>(w, "testNet")->isEnabled(), 15000);
        QVERIFY(find<QLabel>(w, "networkAdvice")->text().contains("Test"));
        picture(w, "three-routers");
        QTimer::singleShot(300, [this] {
            auto *d = qobject_cast<EchoDialog *>(QApplication::activeModalWidget());
            if (!d)
                qFatal("the window did not open");
            auto *result = find<QPlainTextEdit>(*d, "result");
            auto *ping = find<QPushButton>(*d, "ping");
            auto *to = find<QComboBox>(*d, "to");
            QCOMPARE(find<QComboBox>(*d, "from")->count(), 3);
            QCOMPARE(to->currentText(), "Echo Host 2 (10.0.2.10)");
            QTest::mouseClick(ping, Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(ping->isEnabled(), 10000);
            QCOMPARE(result->toPlainText().count("Reply from 10.0.2.10"), 4);
            QTest::mouseClick(find<QPushButton>(*d, "trace"), Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(ping->isEnabled(), 10000);
            QVERIFY(result->toPlainText().contains(QRegularExpression("1  10.0.1.1 .*\n 2  10.0.12.2 .*\n 3  10.0.2.10 ")));
            picture(*d, "echo");
            to->setEditText("10.0.9.9");
            QTest::mouseClick(find<QPushButton>(*d, "trace"), Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(ping->isEnabled(), 10000);
            QVERIFY(result->toPlainText().contains("no way to that network"));
            d->reject();
        });
        find<QAction>(w, "testNet")->trigger();
        find<QAction>(w, "stopNet")->trigger();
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

    void cleanupTestCase() { mcf_net_stop(); }
};

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    QApplication::setApplicationName("MCFabric test"); /* so that real settings are left alone */
    QApplication::setOrganizationName("MCFabric test");
    if (argc > 1)
        pictures = argv[1];
    TestGui test;
    return QTest::qExec(&test, QStringList{argv[0]});
}

#include "test_gui.moc"
