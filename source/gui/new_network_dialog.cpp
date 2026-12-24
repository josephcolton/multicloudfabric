/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/new_network_dialog.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QTableWidget>
#include <QVBoxLayout>

#include "gui/name_field.h"

enum Column { NameColumn, AddressColumn, RemoveColumn, ColumnCount };

NewNetworkDialog::NewNetworkDialog(const mcf_vm_manager &m, const QStringList &names, QWidget *parent)
    : QDialog(parent), manager(m), taken(names), parsed(QSharedPointer<mcf_topology>::create())
{
    setWindowTitle(tr("New network"));
    auto *start = new QFormLayout;
    start->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    name = new NameField(manager, taken, tr("for example: my-lan"));
    start->addRow(tr("&Name:"), name);
    auto *ready = new QRadioButton(tr("A &small network, with one router and one switch"));
    ready->setChecked(true);
    empty = new QRadioButton(tr("An empty &drawing, to add devices to"));
    empty->setObjectName("empty");
    start->addRow(tr("Start with:"), ready);
    start->addRow(QString(), empty);
    details = new QWidget;
    auto *settings = new QVBoxLayout(details);
    settings->setContentsMargins(0, 0, 0, 0);
    auto *form = new QFormLayout;
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    address = new QLineEdit("192.168.0.1/24");
    address->setObjectName("address");
    address->setToolTip(tr("The router's address on this network, and the size of the network"));
    form->addRow(tr("&Router's address:"), address);
    internet = new QCheckBox(tr("Connect it to the &internet"));
    internet->setObjectName("internet");
    internet->setChecked(true);
    form->addRow(QString(), internet);
    dhcp = new QCheckBox(tr("The router gives out addresses (D&HCP)"));
    dhcp->setObjectName("dhcp");
    dhcp->setChecked(true);
    form->addRow(QString(), dhcp);
    range = new QLabel;
    range->setObjectName("range");
    range->setWordWrap(true);
    form->addRow(QString(), range);

    hosts = new QTableWidget(0, ColumnCount);
    hosts->setObjectName("newHosts");
    hosts->setAccessibleName(tr("Hosts"));
    hosts->setHorizontalHeaderLabels({tr("Host"), tr("Reserved address"), QString()});
    hosts->verticalHeader()->hide();
    hosts->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    hosts->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    hosts->horizontalHeader()->setSectionResizeMode(RemoveColumn, QHeaderView::ResizeToContents);
    hosts->setSelectionMode(QAbstractItemView::NoSelection);
    hosts->setFocusPolicy(Qt::NoFocus); /* the fields inside it take the focus */
    hosts->setShowGrid(false);
    hosts->setMinimumHeight(170);
    auto *add = new QPushButton(tr("&Add a host"));
    add->setObjectName("addHost");
    add->setAutoDefault(false);

    message = new QLabel;
    message->setObjectName("message");
    message->setWordWrap(true);
    message->setMinimumHeight(fontMetrics().lineSpacing() * 3);
    message->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    create = buttons->addButton(tr("Cr&eate"), QDialogButtonBox::AcceptRole);
    create->setObjectName("create");
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(start);
    settings->addLayout(form);
    settings->addWidget(new QLabel(tr("Each host is a place to connect a virtual machine:")));
    settings->addWidget(hosts, 1);
    settings->addWidget(add, 0, Qt::AlignLeft);
    layout->addWidget(details, 1);
    layout->addWidget(message);
    layout->addWidget(buttons);
    /* Only now, because a button outside a window cannot be its default. */
    buttons->button(QDialogButtonBox::Cancel)->setAutoDefault(false);
    create->setDefault(true);

    connect(name, &NameField::changed, this, &NewNetworkDialog::update);
    connect(empty, &QRadioButton::toggled, this, &NewNetworkDialog::update);
    connect(address, &QLineEdit::textChanged, this, &NewNetworkDialog::update);
    connect(dhcp, &QCheckBox::toggled, this, &NewNetworkDialog::update);
    connect(add, &QPushButton::clicked, this, [this] {
        addHost();
        cell(hosts->rowCount() - 1, NameColumn)->setFocus();
        hosts->scrollToBottom();
    });
    addHost("client");
    addHost("server");
    resize(560, sizeHint().height());
}

QLineEdit *NewNetworkDialog::cell(int row, int column) const
{
    return static_cast<QLineEdit *>(hosts->cellWidget(row, column));
}

void NewNetworkDialog::addHost(const QString &host)
{
    int row = hosts->rowCount();
    hosts->insertRow(row);
    auto *title = new QLineEdit(host);
    title->setAccessibleName(tr("Host name"));
    title->setPlaceholderText(tr("name"));
    title->setMaxLength(MCF_DEVICE_NAME - 1);
    auto *fixed = new QLineEdit;
    fixed->setAccessibleName(tr("Reserved address"));
    auto *remove = new QPushButton(tr("Remove"));
    remove->setAutoDefault(false);
    hosts->setCellWidget(row, NameColumn, title);
    hosts->setCellWidget(row, AddressColumn, fixed);
    hosts->setCellWidget(row, RemoveColumn, remove);
    hosts->resizeRowToContents(row);
    connect(title, &QLineEdit::textChanged, this, &NewNetworkDialog::update);
    connect(fixed, &QLineEdit::textChanged, this, &NewNetworkDialog::update);
    /* Later, because this deletes the button. */
    connect(remove, &QPushButton::clicked, this, [this, remove] {
        for (int i = 0; i < hosts->rowCount(); i++)
            if (hosts->cellWidget(i, RemoveColumn) == remove) {
                hosts->removeRow(i);
                break;
            }
        update();
    }, Qt::QueuedConnection);
    update();
}

void NewNetworkDialog::update()
{
    for (int i = 0; i < hosts->rowCount(); i++) {
        cell(i, AddressColumn)->setEnabled(dhcp->isChecked());
        cell(i, AddressColumn)->setPlaceholderText(dhcp->isChecked() ? tr("any") : tr("set inside the host"));
    }
    details->setEnabled(!draw());
    range->clear();
    QString text = problem();
    create->setEnabled(text.isEmpty());
    message->setText(!text.isEmpty() ? text : draw() ? tr("The editor opens next.") : tr("You can change it later with Edit."));
}

QString NewNetworkDialog::problem()
{
    QLineEdit *field = nullptr;
    QString wrong = draw() ? QString() : settingsProblem(&field);
    markWrong(address, field == address);
    for (int i = 0; i < hosts->rowCount(); i++)
        for (int column : {NameColumn, AddressColumn})
            markWrong(cell(i, column), field == cell(i, column));
    if (!wrong.isEmpty())
        return wrong;
    QString id = name->text();
    if (id.isEmpty())
        return tr("Give the network a name.");
    if (name->isWrong())
        return tr("Change the name shown in red.");
    return QString();
}

QString NewNetworkDialog::settingsProblem(QLineEdit **field)
{
    static const QString octet = "(25[0-5]|2[0-4][0-9]|1?[0-9]?[0-9])", ip = octet + "(\\." + octet + "){3}";
    static const QRegularExpression withPrefix("\\A" + ip + "/[0-9]{1,2}\\z"), plain("\\A" + ip + "\\z"),
        hostName("\\A[A-Za-z0-9][A-Za-z0-9_-]*\\z"), lineNumber("\\Aline [0-9]+: ");

    /* These could change the meaning of the file, or have better explanations
     * here. The rest is left to the topology reader. */
    if (!withPrefix.match(address->text().trimmed()).hasMatch()) {
        *field = address;
        return tr("Write the router's address like 192.168.0.1/24.");
    }
    QString wrong;
    for (int i = 0; i < hosts->rowCount() && wrong.isEmpty(); i++) {
        QString host = cell(i, NameColumn)->text().trimmed(), fixed = cell(i, AddressColumn)->text().trimmed();
        if (host.isEmpty())
            wrong = tr("Give every host a name, or remove the ones you do not need.");
        else if (!hostName.match(host).hasMatch()) {
            *field = cell(i, NameColumn);
            wrong = tr("The host name %1 can only have letters, digits, hyphens and underscores, and must "
                       "start with a letter or digit.").arg(host);
        } else if (dhcp->isChecked() && !fixed.isEmpty() && !plain.match(fixed).hasMatch()) {
            *field = cell(i, AddressColumn);
            wrong = tr("Write the reserved address of %1 like 192.168.0.10, or leave it empty.").arg(host);
        }
    }
    if (!wrong.isEmpty())
        return wrong;
    if (!hosts->rowCount())
        return tr("Add at least one host.");

    bool ok = mcf_topology_parse(parsed.data(), topology().constData());
    int lan = mcf_topology_find(parsed.data(), "r1.int2");
    if (lan >= 0 && parsed->ifaces[lan].dhcp && parsed->ifaces[lan].first) { /* known even if something else is wrong */
        char first[16], last[16];
        mcf_format_ip(first, parsed->ifaces[lan].first);
        mcf_format_ip(last, parsed->ifaces[lan].last);
        range->setText(tr("It gives out %1 to %2. Reserved addresses must be outside these.").arg(first, last));
    }
    if (!ok) {
        QString error = QString::fromUtf8(parsed->error).remove(lineNumber);
        return error.left(1).toUpper() + error.mid(1) + ".";
    }
    return QString();
}

QString NewNetworkDialog::network() const { return name->text(); }
bool NewNetworkDialog::draw() const { return empty->isChecked(); }

QByteArray NewNetworkDialog::topology() const
{
    if (draw())
        return "[global]\nversion=1\nname=" + name->text().toUtf8() + "\n";
    QString reserved, places, links;
    for (int i = 0; i < hosts->rowCount(); i++) {
        QString host = cell(i, NameColumn)->text().trimmed(), fixed = cell(i, AddressColumn)->text().trimmed();
        if (dhcp->isChecked() && !fixed.isEmpty())
            reserved += QString("-reserve|%1.int1|%2\n").arg(host, fixed);
        places += QString("%1|%1\n-iface|int1\n\n").arg(host);
        links += QString("%1.int1|s1.intX\n").arg(host);
    }
    return ("[global]\nversion=1\nname=" + name->text() + "\n\n[routers]\nr1|Router\n" +
            (internet->isChecked() ? "-iface|int1|nat\n" : "") +
            "-iface|int2|address=" + address->text().trimmed() +
            (dhcp->isChecked() ? "|dhcp=server\n" : "|dhcp=off\n") + reserved +
            "\n[switches]\ns1|Switch\n-iface|intX                # Each use creates the next port\n\n[hosts]\n" +
            places + "[links]\nr1.int2|s1.intX\n" + links).toUtf8();
}
