/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Uses the windows as a person would, without showing them. VMs are created
 * with the real qemu-img, but are not started. With a folder as argument, it
 * also saves pictures of the windows there. */
#include <QAction>
#include <QCheckBox>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRadioButton>
#include <QSettings>
#include <QSpinBox>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QtTest>

#include "gui/main_window.h"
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
        if (!manager.qemu_img[0])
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
