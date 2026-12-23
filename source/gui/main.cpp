/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <QApplication>
#include <QMessageBox>
#include <QSettings>

#include "gui/main_window.h"

extern "C" {
#include "platform/net.h"
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    QApplication::setApplicationName("MCFabric");
    QApplication::setOrganizationName("MCFabric");
    const QStringList words = QApplication::arguments();
    QByteArray home;
    if (words.size() == 3 && words[1] == "--home")
        home = words[2].toUtf8();
    bool fixed = !home.isEmpty() || qEnvironmentVariableIsSet("MCFABRIC_HOME");
    if (!fixed)
        home = QSettings().value("folder").toString().toUtf8();
    mcf_vm_manager manager{};
    bool ok = mcf_net_start() && mcf_vm_manager_open(&manager, home.isEmpty() ? nullptr : home.constData());
    if (!ok && !fixed && !home.isEmpty()) {
        QMessageBox::warning(nullptr, "MCFabric",
            QObject::tr("Your virtual machines are kept in %1, which cannot be opened now. If it is on "
                        "another disk, connect that and start MCFabric again.").arg(QString::fromUtf8(home)));
        ok = mcf_vm_manager_open(&manager, nullptr);
    }
    if (!ok) {
        QMessageBox::critical(nullptr, "MCFabric", QObject::tr("MCFabric cannot start: %1").arg(manager.message));
        return 1;
    }
    int result;
    {
        MainWindow window(manager, fixed);
        window.show();
        result = QApplication::exec();
    }
    mcf_net_stop();
    return result;
}
