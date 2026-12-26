/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/network_page.h"

#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QScrollArea>
#include <QSplitter>
#include <QStackedWidget>
#include <QTableWidget>
#include <QVBoxLayout>

#include "gui/network_map.h"
#include "gui/vm_chooser.h"

enum Column { HostColumn, VmColumn, CableColumn, AddressColumn, ColumnCount };

QString networkKey(const QString &id)
{
    return QObject::tr("the network %1").arg(id);
}

NetworkPage::NetworkPage(QWidget *parent) : QWidget(parent)
{
    auto *welcome = new QWidget;
    auto *middle = new QVBoxLayout(welcome);
    auto *hello = new QLabel(tr("<h2>No networks yet</h2><p>A network connects virtual machines through "
                                "switches and routers.<br>Create one, or open a topology file, such as one "
                                "from your teacher.</p>"));
    hello->setAlignment(Qt::AlignCenter);
    auto *create = new QPushButton(tr("Create a network..."));
    create->setObjectName("createFirst");
    connect(create, &QPushButton::clicked, this, &NetworkPage::newWanted);
    auto *open = new QPushButton(tr("Open a topology file..."));
    open->setObjectName("openFirst");
    connect(open, &QPushButton::clicked, this, &NetworkPage::openWanted);
    middle->addStretch();
    middle->addWidget(hello);
    middle->addWidget(create, 0, Qt::AlignCenter);
    middle->addWidget(open, 0, Qt::AlignCenter);
    middle->addStretch();

    list = new QListWidget;
    list->setObjectName("networks");
    list->setAccessibleName(tr("Networks"));
    list->setMinimumWidth(150);
    connect(list, &QListWidget::currentRowChanged, this, [this] {
        showSelected();
        emit selectionChanged();
    });
    list->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(list, &QWidget::customContextMenuRequested, this, [this](const QPoint &at) {
        if (QListWidgetItem *item = list->itemAt(at)) {
            list->setCurrentItem(item);
            emit menuWanted(QString(), list->viewport()->mapToGlobal(at));
        }
    });

    title = new QLabel;
    QFont big = title->font();
    big.setPointSizeF(big.pointSizeF() * 1.4);
    big.setBold(true);
    title->setFont(big);
    advice = new QLabel;
    advice->setObjectName("networkAdvice");
    advice->setWordWrap(true);
    map = new NetworkMap;
    map->setObjectName("map");
    connect(map, &NetworkMap::deviceClicked, this, &NetworkPage::deviceClicked);
    connect(map, &NetworkMap::linkClicked, this, &NetworkPage::linkClicked);
    connect(map, &NetworkMap::menuWanted, this, &NetworkPage::menuWanted);
    connect(map, &NetworkMap::linkMenuWanted, this, &NetworkPage::linkMenuWanted);
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setWidget(map);
    scroll->setMinimumHeight(160);
    table = new QTableWidget(0, ColumnCount);
    table->setObjectName("hosts");
    table->setAccessibleName(tr("Hosts"));
    table->setHorizontalHeaderLabels({tr("Host"), tr("Virtual machine"), tr("Cable"), tr("Address")});
    table->verticalHeader()->hide();
    table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(VmColumn, QHeaderView::Stretch);
    table->horizontalHeader()->setMinimumSectionSize(110);
    table->setSelectionMode(QAbstractItemView::NoSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setFocusPolicy(Qt::NoFocus); /* the lists inside it take the focus */
    table->setShowGrid(false);
    table->setMinimumHeight(130);

    auto *top = new QWidget;
    auto *upper = new QVBoxLayout(top);
    upper->setContentsMargins(0, 0, 0, 0);
    upper->addWidget(title);
    upper->addWidget(advice);
    upper->addWidget(scroll, 1);
    auto *right = new QSplitter(Qt::Vertical);
    right->addWidget(top);
    right->addWidget(table);
    right->setSizes({430, 150});
    right->setStretchFactor(0, 3);
    right->setStretchFactor(1, 1);
    right->setChildrenCollapsible(false);
    auto *both = new QSplitter;
    both->addWidget(list);
    both->addWidget(right);
    both->setSizes({170, 760});
    both->setStretchFactor(0, 0);
    both->setStretchFactor(1, 1);
    both->setChildrenCollapsible(false);

    pages = new QStackedWidget;
    pages->addWidget(welcome);
    pages->addWidget(both);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(pages);
}

const NetInfo *NetworkPage::selected() const
{
    int row = list->currentRow();
    return row >= 0 && row < networks.size() ? &networks[row] : nullptr;
}

void NetworkPage::select(const QString &id)
{
    for (int i = 0; i < networks.size(); i++)
        if (networks[i].id == id)
            list->setCurrentRow(i);
}

void NetworkPage::display(const QList<NetInfo> &now, const QList<VmInfo> &machines, const QMap<QString, QString> &doing)
{
    const NetInfo *was = selected();
    QString chosen = was ? was->id : QString();
    {
        QSignalBlocker block(list);
        networks = now;
        vms = machines;
        busy = doing;
        while (list->count() > networks.size())
            delete list->takeItem(list->count() - 1);
        while (list->count() < networks.size())
            list->addItem(QString());
        for (int i = 0; i < networks.size(); i++) {
            const NetInfo &net = networks[i];
            QString state = busy.value(networkKey(net.id), !net.error.isEmpty() ? tr("Damaged") :
                                       !net.running ? tr("Off") : net.answering ? tr("Running") :
                                       tr("Not responding"));
            QString text = QString("%1\n%2").arg(net.id, state);
            if (list->item(i)->text() != text)
                list->item(i)->setText(text);
        }
        select(chosen);
        if (list->currentRow() < 0 && !networks.isEmpty())
            list->setCurrentRow(0);
    }
    pages->setCurrentIndex(networks.isEmpty() ? 0 : 1);
    showSelected();
}

void NetworkPage::showSelected()
{
    const NetInfo *net = selected();
    if (!net)
        return;
    QMap<QString, QString> at; /* interface to VM */
    int off = 0;
    for (const VmInfo &vm : std::as_const(vms)) {
        QString place = QString::fromUtf8(vm.settings.net);
        if (!vm.error.isEmpty() || !place.startsWith(net->id + "/"))
            continue;
        at[place.mid(net->id.size() + 1)] = vm.name;
        off += vm.state == MCF_VM_STOPPED;
    }
    title->setText(net->topology ? QString::fromUtf8(net->topology->name) : net->id);
    advice->setText(!net->error.isEmpty() ? net->error :
                    !net->answering ? tr("It does not answer. If this does not change, stop it and start it again.") :
                    net->topology && !net->topology->device_count ? tr("This network is empty. Press Edit to draw it.") :
                    net->topology && hostIfaces(*net->topology).isEmpty() ?
                        (net->running ? tr("The network is on. Click a device to ping from it or see its tables, or a link to change its delay.") :
                                        tr("The network is off. Press Start, or double-click a device on the map, to turn it on.")) :
                    at.isEmpty() ? tr("Click a host on the map to choose or create its virtual machine.") :
                    !net->running ? tr("Press Start to turn the network on.") :
                    off ? tr("The network is on. Press Start VMs, or click a host on the map to start only its virtual machine.") :
                          tr("The network is on. Click a device to ping from it or see its tables, or a link to change its delay."));
    map->setNetwork(*net, at);
    table->setVisible(net->topology && !hostIfaces(*net->topology).isEmpty());
    if (net->topology)
        showHosts(*net);
}

void NetworkPage::showHosts(const NetInfo &net)
{
    const mcf_topology &t = *net.topology;
    const QList<int> hosts = hostIfaces(t);

    /* The rows are made anew only when the network changes. */
    QString now = net.id + net.modified.toString(Qt::ISODateWithMs);
    if (now != shown) {
        shown = now;
        table->setRowCount(int(hosts.size()));
        for (int row = 0; row < hosts.size(); row++) {
            QString iface = ifaceName(t, hosts[row]);
            for (int c : {HostColumn, CableColumn, AddressColumn})
                table->setItem(row, c, new QTableWidgetItem);
            table->item(row, HostColumn)->setText(hostTitle(t, hosts[row]));
            table->item(row, HostColumn)->setToolTip(iface);
            auto *chooser = new VmChooser;
            chooser->setObjectName(iface);
            chooser->setAccessibleName(tr("Virtual machine for %1").arg(hostTitle(t, hosts[row])));
            connect(chooser, &VmChooser::vmChosen, this, [this, id = net.id, iface](const QString &vm) {
                emit vmChosen(id, iface, vm);
            });
            connect(chooser, &VmChooser::createWanted, this, [this, id = net.id, iface] { emit vmWanted(id, iface); });
            if (QWidget *before = table->cellWidget(row, VmColumn))
                before->hide(); /* it is deleted only later */
            table->setCellWidget(row, VmColumn, chooser);
        }
        table->resizeRowsToContents();
    }
    for (int row = 0; row < hosts.size(); row++) {
        QString iface = ifaceName(t, hosts[row]);
        static_cast<VmChooser *>(table->cellWidget(row, VmColumn))->display(vms, busy, net.id + "/" + iface);
        HostStatus status = net.hosts.value(iface);
        table->item(row, CableColumn)->setText(!net.running ? tr("Network is off") :
                                               status.connected ? tr("Connected") : tr("Not connected"));
        table->item(row, AddressColumn)->setText(status.connected && !status.address.isEmpty() ? status.address : "-");
    }
}
