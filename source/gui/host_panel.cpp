/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/host_panel.h"

#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>

#include "gui/vm_chooser.h"

enum { ToolIconSize = 48, CreateIconSize = 40, LampSize = 20 };

static QToolButton *bigButton(const QString &text, const char *icon)
{
    auto *b = new QToolButton;
    b->setText(text);
    b->setIcon(QIcon(QString(":/icons/%1.png").arg(icon)));
    b->setIconSize(QSize(ToolIconSize, ToolIconSize));
    b->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
    b->setAutoRaise(true);
    b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    return b;
}

HostPanel::HostPanel(QWidget *parent) : QWidget(parent)
{
    chooser = new VmChooser;
    chooser->setObjectName("hostVm");
    chooser->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    connect(chooser, &VmChooser::vmChosen, this, &HostPanel::vmChosen);
    connect(chooser, &VmChooser::createWanted, this, &HostPanel::createWanted);
    auto *form = new QFormLayout;
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    form->addRow(tr("&Virtual machine:"), chooser);

    tools = new QWidget;
    auto *row = new QHBoxLayout(tools);
    row->setContentsMargins(0, 0, 0, 0);
    auto add = [this, row](VmAction action, const QString &text, const char *icon, const QString &tip) {
        QToolButton *b = bigButton(text, icon);
        b->setObjectName(QString("host-") + icon);
        b->setToolTip(tip);
        connect(b, &QToolButton::clicked, this, [this, action] { emit actionWanted(action, name); });
        row->addWidget(b);
        buttons[action] = b;
    };
    add(VmAction::Start, tr("Start"), "start", tr("Turn it on"));
    add(VmAction::ShutDown, tr("Shut down"), "shutdown", tr("Ask it to shut down normally"));
    add(VmAction::PowerOff, tr("Power off"), "poweroff", tr("Cut its power, for when it does not respond"));
    add(VmAction::Settings, tr("Settings"), "settings", tr("Change its memory, processors and disks, while it is off"));
    QToolButton *more = bigButton(tr("More"), "more");
    more->setObjectName("host-more");
    auto *menu = new QMenu(more);
    auto addOther = [this, menu](VmAction action, const QString &text) {
        others[action] = menu->addAction(text, this, [this, action] { emit actionWanted(action, name); });
    };
    addOther(VmAction::Usb, usbText(nullptr));
    addOther(VmAction::Cd, tr("&CD or DVD..."));
    addOther(VmAction::Snapshots, tr("S&napshots..."));
    addOther(VmAction::Eject, tr("&Remove the installer"));
    addOther(VmAction::Image, tr("Save as an &image..."));
    addOther(VmAction::Move, tr("&Move to another folder..."));
    addOther(VmAction::Reset, tr("Go &back to the image..."));
    menu->addSeparator();
    addOther(VmAction::Delete, tr("&Delete..."));
    more->setMenu(menu);
    more->setPopupMode(QToolButton::InstantPopup);
    more->setStyleSheet("QToolButton::menu-indicator { image: none; }"); /* the icon says it already */
    row->addWidget(more);

    lamp = new QLabel;
    state = new QLabel;
    state->setObjectName("hostState");
    QFont bold = state->font();
    bold.setBold(true);
    state->setFont(bold);
    cable = new QLabel;
    cable->setObjectName("hostCable");
    cable->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *line = new QHBoxLayout;
    line->addWidget(lamp);
    line->addWidget(state);
    line->addStretch();
    advice = new QLabel;
    advice->setObjectName("hostAdvice");
    advice->setWordWrap(true);
    create = new QPushButton(QIcon(":/icons/create.png"), tr("&Create a virtual machine..."));
    create->setObjectName("hostCreate");
    create->setIconSize(QSize(CreateIconSize, CreateIconSize));
    create->setAutoDefault(false);
    connect(create, &QPushButton::clicked, this, &HostPanel::createWanted);
    installed = new QPushButton(tr("The &installation is finished"));
    installed->setObjectName("hostInstalled");
    installed->setAutoDefault(false);
    connect(installed, &QPushButton::clicked, this, [this] { emit actionWanted(VmAction::Eject, name); });
    hint = new QLabel(tr("To see its own tables, log in to it and type <b>ip route</b> (routing table) or "
                         "<b>ip neigh</b> (ARP table)."));
    hint->setObjectName("hostHint");
    hint->setWordWrap(true);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(10);
    layout->addLayout(form);
    layout->addWidget(tools);
    layout->addLayout(line);
    layout->addWidget(cable);
    layout->addWidget(advice);
    layout->addWidget(installed, 0, Qt::AlignLeft);
    layout->addWidget(create, 0, Qt::AlignLeft);
    layout->addStretch();
    layout->addWidget(hint);
}

void HostPanel::display(const NetInfo &net, const QString &iface, const QList<VmInfo> &vms,
                        const QMap<QString, QString> &busy, const std::function<VmView(const VmInfo &)> &describe)
{
    const QString place = net.id + "/" + iface;
    const VmInfo *vm = nullptr;
    for (const VmInfo &x : vms)
        if (x.error.isEmpty() && place == QString::fromUtf8(x.settings.net))
            vm = &x;
    chooser->display(vms, busy, place);
    name = vm ? vm->name : QString();
    for (QWidget *w : std::initializer_list<QWidget *>{tools, lamp, state, cable})
        w->setVisible(vm);
    create->setVisible(!vm);
    if (!vm) {
        installed->hide();
        hint->hide();
        advice->setText(tr("This host has no virtual machine. Choose one from the list, or create a new one."));
        return;
    }
    bool working = busy.contains(vm->name);
    for (auto b = buttons.cbegin(); b != buttons.cend(); ++b)
        b.value()->setEnabled(vmAllows(*vm, working, b.key()));
    for (auto a = others.cbegin(); a != others.cend(); ++a)
        a.value()->setEnabled(vmAllows(*vm, working, a.key()));
    others[VmAction::Usb]->setText(usbText(vm));
    const VmView view = describe(*vm);
    const HostStatus status = net.hosts.value(iface);
    lamp->setPixmap(view.lamp.pixmap(LampSize, LampSize));
    state->setText(tr("%1: %2").arg(vm->name, view.state));
    const QString memory = gigabytes(vm->settings.memory);
    cable->setText((vm->settings.cpus == 1 ? tr("%1 of memory, 1 processor").arg(memory) :
                                             tr("%1 of memory, %2 processors").arg(memory).arg(vm->settings.cpus)) + "\n" +
                   (!net.running ? tr("The network is off") :
                    !status.connected ? tr("Not connected to the network") :
                    status.address.isEmpty() ? tr("Connected to the network") : tr("Connected, address %1").arg(status.address + (status.address6.isEmpty() ? "" : ", " + status.address6))) +
                   (net.running && status.missed ? "\n" + tr("Frames missed because it was too busy: %1").arg(status.missed) : QString()));
    QStringList parts{view.facts, view.advice};
    if (vm->state != MCF_VM_STOPPED && !working)
        parts.append(tr("To change its settings, or use another virtual machine here, turn it off first."));
    parts.removeAll(QString());
    advice->setText(parts.join("\n\n"));
    installed->setVisible(view.installing);
    hint->setVisible(vm->state == MCF_VM_RUNNING && !vm->settings.iso[0]);
}
