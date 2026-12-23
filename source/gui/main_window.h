/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <functional>

#include <QMainWindow>
#include <QMap>
#include <QTimer>

#include "gui/vms.h"

class QAction;
class QLabel;
class QPushButton;
class QStackedWidget;
class QTableWidget;

/* The list of virtual machines, and what can be done with them. */
class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    /* folderFixed: the folder was set from outside, so it cannot be changed here. */
    explicit MainWindow(const mcf_vm_manager &manager, bool folderFixed = true, QWidget *parent = nullptr);
    ~MainWindow() override;

    /* Creates a VM as described, and starts it if asked. */
    void createVm(const mcf_vm &settings, unsigned diskGb, const QByteArray &password, bool start);
    void selectVm(const QString &name);
    /* Keeps VMs in another folder from now on. Returns what went wrong, if anything. */
    QString useFolder(const QString &folder);

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    using Work = std::function<bool(mcf_vm_manager &)>;

    void makeActions();
    void refresh();
    void display(const QList<VmInfo> &now);
    void updateActions();
    void updateAdvice(const VmInfo *vm);
    /* Runs work on a VM in the background, with a note of what it is doing. The
     * name is a copy, because one from the list disappears when that is updated. */
    void run(QString name, const QString &doing, Work work, std::function<void()> then = {});
    const VmInfo *selected() const;
    QString stateText(const VmInfo &vm) const;

    void newVm();
    void startVm(QString name);
    void shutDown();
    void askAgain();
    void powerOff();
    void editSettings();
    void ejectInstaller();
    void saveImage();
    void resetVm();
    void deleteVm();
    void checkComputer(bool quietly);
    void chooseFolder();
    void showFolder();

    mcf_vm_manager manager;
    QList<VmInfo> vms;
    QMap<QString, QString> busy;         /* VM to what is being done with it */
    QMap<QString, qint64> shuttingDown;  /* VM to when it was asked */
    QTimer timer, repeat;
    bool reading = false;
    int changes = 0; /* counts every start and end of an entry in busy */

    QStackedWidget *pages;
    QTableWidget *table;
    QLabel *title, *facts, *advice, *problems, *where;
    QPushButton *installed;
    QAction *newAction, *startAction, *shutDownAction, *powerOffAction, *settingsAction,
            *ejectAction, *imageAction, *resetAction, *deleteAction, *folderAction;
};
