/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/traffic_forms.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpressionValidator>
#include <QSpinBox>
#include <QVarLengthArray>
#include <QVBoxLayout>

#include "gui/drawing.h"
#include "gui/link_graphs.h"
#include "gui/networks.h"

QList<FlowTarget> flowTargets(const mcf_topology &t, int device)
{
    QList<FlowTarget> targets;
    for (mcf_device_type type : {MCF_TEST, MCF_HOST, MCF_ROUTER})
        for (int i = 0; i < t.iface_count; i++) {
            const mcf_device &d = t.devices[t.ifaces[i].device];
            const QString name = QString::fromUtf8(d.name);
            if (d.type != type || t.ifaces[i].wildcard || t.ifaces[i].nat || t.ifaces[i].device == device)
                continue;
            if (type == MCF_HOST)
                targets.append({hostTitle(t, i), mcf_topology_find(&t, d.name) == i ? name : ifaceName(t, i), deviceIcon(type)});
            else if (targets.isEmpty() || targets.last().name != name)
                targets.append({QString::fromUtf8(d.label), name, deviceIcon(type)});
        }
    return targets;
}

mcf_flow readFlow(const QStringList &words)
{
    mcf_flow flow{};
    QList<QByteArray> texts;
    QVarLengthArray<char *> fields;
    for (const QString &word : words)
        texts.append(word.toUtf8());
    for (QByteArray &text : texts)
        fields.append(text.data());
    if (mcf_flow_read(&flow, fields.data(), int(fields.size())))
        flow = mcf_flow{};
    return flow;
}

QString sizeText(double bytes)
{
    const char *unit = bytes < 999.5 ? "B" : bytes < 999.5e3 ? "kB" : bytes < 999.5e6 ? "MB" : "GB";
    const double n = bytes < 999.5 ? bytes : bytes < 999.5e3 ? bytes / 1e3 : bytes < 999.5e6 ? bytes / 1e6 : bytes / 1e9;
    return QString("%1 %2").arg(QString::number(n, 'f', bytes >= 999.5 && n < 99.95 ? 1 : 0), unit);
}

static QString tcpName(int kind) { return kind == MCF_CUBIC ? "CUBIC" : kind == MCF_RENO ? "Reno" : "Tahoe"; }

QString flowText(const mcf_flow &flow, const QString &name)
{
    const QString to = flow.six && !name.contains(':') ? QObject::tr("%1 by IPv6").arg(name) : name;
    const QString rate = flow.rate_bps ? rateText(double(flow.rate_bps)) : QObject::tr("as fast as it can");
    QString text = flow.type == MCF_FLOW_ICMP ? QObject::tr("ICMP to %1, %2").arg(to, rate) :
                   flow.type == MCF_FLOW_UDP ? QObject::tr("UDP to %1, port %2, %3").arg(to).arg(flow.port).arg(rate) :
                                               QObject::tr("TCP %1 to %2, port %3, %4").arg(tcpName(flow.tcp), to).arg(flow.port).arg(rate);
    if (flow.total)
        text += ", " + QObject::tr("%1 in total").arg(sizeText(double(flow.total)));
    return text;
}

QString listenerText(const QStringList &words) { return QObject::tr("Listens at %1 port %2").arg(words.value(0).toUpper(), words.value(1)); }

static QDialogButtonBox *finish(QDialog *d, QVBoxLayout *layout)
{
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setObjectName("flowOk");
    QObject::connect(buttons, &QDialogButtonBox::rejected, d, &QDialog::reject);
    layout->addWidget(buttons);
    return buttons;
}

static QCheckBox *autoBox(bool on)
{
    auto *box = new QCheckBox(QObject::tr("Start together with the network"));
    box->setObjectName("flowAuto");
    box->setChecked(on);
    return box;
}

bool askFlow(QWidget *parent, const QList<FlowTarget> &targets, const QStringList &taken, bool six, QStringList *words)
{
    mcf_flow now = readFlow(*words);
    const bool fresh = !now.name[0];
    if (fresh) {
        now.rate_bps = 1000000;
        now.port = MCF_TRAFFIC_PORT;
    }
    QDialog d(parent);
    d.setObjectName("flowForm");
    d.setWindowTitle(fresh ? QObject::tr("Send traffic") : QObject::tr("Change the traffic"));
    auto *layout = new QVBoxLayout(&d);
    auto *form = new QFormLayout;
    layout->addLayout(form);

    auto *to = new QComboBox;
    to->setObjectName("flowTo");
    to->setEditable(true);
    to->setInsertPolicy(QComboBox::NoInsert);
    to->setToolTip(QObject::tr("A device, or the address of one in this network"));
    for (const FlowTarget &t : targets)
        to->addItem(t.icon, t.text, t.name);
    if (!fresh) {
        const int i = to->findData(QString::fromUtf8(now.to));
        to->setCurrentIndex(i);
        if (i < 0)
            to->setEditText(QString::fromUtf8(now.to));
    }
    auto *kind = new QComboBox;
    kind->setObjectName("flowKind");
    kind->addItem(QObject::tr("UDP packets"), "udp");
    kind->addItem(QObject::tr("ICMP: pings, which come back"), "icmp");
    kind->addItem(QObject::tr("TCP: a connection, like a download"), "tcp"); /* as in mcf_flow_type */
    kind->setCurrentIndex(now.type);
    auto *control = new QComboBox;
    control->setObjectName("flowControl");
    control->setToolTip(QObject::tr("How TCP finds out how fast it can send, and slows down when packets are lost"));
    for (int i = 0; i < MCF_TCP_KINDS; i++)
        control->addItem(tcpName(i), mcf_tcp_names[i]);
    control->setCurrentIndex(now.tcp);
    auto *rate = new QDoubleSpinBox;
    rate->setObjectName("flowRate");
    rate->setDecimals(3);
    rate->setRange(now.type == MCF_FLOW_TCP ? 0 : 0.001, 10000);
    rate->setSuffix(QObject::tr(" Mbps"));
    rate->setStepType(QAbstractSpinBox::AdaptiveDecimalStepType);
    rate->setValue(double(now.rate_bps) / 1e6);
    rate->setToolTip(QObject::tr("As the links count it, with all headers"));
    auto *amount = new QDoubleSpinBox;
    amount->setObjectName("flowTotal");
    amount->setDecimals(1);
    amount->setRange(0, 10000000);
    amount->setSpecialValueText(QObject::tr("until it is stopped"));
    amount->setSuffix(QObject::tr(" MB"));
    amount->setStepType(QAbstractSpinBox::AdaptiveDecimalStepType);
    amount->setValue(double(now.total) / 1e6);
    amount->setToolTip(QObject::tr("Stops after this much, or goes on if it is 0"));
    auto number = [](const char *name, int least, int most, unsigned value, const QString &none) {
        auto *box = new QSpinBox;
        box->setObjectName(name);
        box->setRange(none.isEmpty() ? least : least - 1, most);
        box->setSpecialValueText(none); /* for the value below the least */
        box->setValue(value ? int(value) : least - 1);
        return box;
    };
    auto *port = number("flowPort", 1, 65535, now.port, QString());
    auto *from = number("flowFrom", 1, 65535, now.from_port, QObject::tr("any"));
    auto *size = number("flowSize", MCF_LOWEST_SIZE, MCF_HIGHEST_MTU, now.size, QObject::tr("as large as fits"));
    size->setToolTip(QObject::tr("The size of each packet in bytes, as the MTU counts it"));
    auto *name = new QLineEdit(QString::fromUtf8(now.name));
    name->setObjectName("flowName");
    name->setMaxLength(int(sizeof now.name) - 1);
    name->setValidator(new QRegularExpressionValidator(QRegularExpression("[A-Za-z0-9][A-Za-z0-9_-]*"), name));
    for (int n = 1; fresh && name->text().isEmpty(); n++)
        if (!taken.contains(QString("stream%1").arg(n)))
            name->setText(QString("stream%1").arg(n));
    name->setToolTip(QObject::tr("A short name without spaces, for scripts"));
    auto *begins = autoBox(now.at_start);
    auto *version = new QCheckBox(QObject::tr("Use &IPv6"));
    version->setObjectName("flowSix");
    version->setChecked(now.six);
    version->setEnabled(six || now.six);
    version->setToolTip(version->isEnabled() ? QObject::tr("Sends to the IPv6 address of the device") :
                                               QObject::tr("This test host has no IPv6 address. To give it one, turn off the network, and tick Use IPv6 too in the editor."));
    form->addRow(QObject::tr("&Send to:"), to);
    form->addRow(QString(), version);
    form->addRow(QObject::tr("&Type:"), kind);
    form->addRow(QObject::tr("&Congestion control:"), control);
    form->addRow(QObject::tr("S&peed:"), rate);
    form->addRow(QObject::tr("&Amount:"), amount);
    form->addRow(QObject::tr("To p&ort:"), port);
    form->addRow(QObject::tr("&From port:"), from);
    form->addRow(QObject::tr("Pac&ket size:"), size);
    form->addRow(QObject::tr("&Name:"), name);
    form->addRow(QString(), begins);
    auto *wrong = new QLabel;
    wrong->setObjectName("flowWrong");
    wrong->setWordWrap(true);
    wrong->setStyleSheet("background: #fff3cd; color: #4d3800; padding: 4px;");
    wrong->hide();
    layout->addWidget(wrong);
    auto *buttons = finish(&d, layout);

    const auto ports = [=] {
        const int type = kind->currentIndex();
        port->setEnabled(type != MCF_FLOW_ICMP);
        from->setEnabled(type != MCF_FLOW_ICMP);
        control->setEnabled(type == MCF_FLOW_TCP);
    };
    const auto pace = [=] { /* only TCP finds out by itself how fast it can send */
        const bool tcp = kind->currentIndex() == MCF_FLOW_TCP;
        rate->setMinimum(tcp ? 0 : 0.001);
        rate->setSpecialValueText(tcp ? QObject::tr("as fast as it can") : QString());
    };
    pace();
    QObject::connect(kind, &QComboBox::currentIndexChanged, &d, [=] {
        const bool tcp = kind->currentIndex() == MCF_FLOW_TCP, none = rate->value() <= 0;
        pace();
        if (tcp || none)
            rate->setValue(tcp ? 0 : 1);
    });
    QObject::connect(kind, &QComboBox::currentIndexChanged, &d, ports);
    ports();
    QStringList made;
    QObject::connect(buttons, &QDialogButtonBox::accepted, &d, [&] {
        const int i = to->findText(to->currentText());
        const int type = kind->currentIndex();
        const auto digits = [](double v) { return QString::number(v, 'f', 6).remove(QRegularExpression("\\.?0+$")); };
        made = {name->text(), i >= 0 ? to->itemData(i).toString() : to->currentText().trimmed(), kind->currentData().toString()};
        quint32 four;
        const bool isFour = readAddress(made[1], &four, nullptr), isSix = made[1].contains(':');
        if (version->isChecked() && !isFour)
            made.append("ip=6");
        if (type == MCF_FLOW_TCP)
            made.append("cc=" + control->currentData().toString());
        if (rate->value() > 0)
            made.append("rate=" + (rate->value() < 1 ? digits(rate->value() * 1000) + "kbps" : digits(rate->value()) + "mbps"));
        if (type != MCF_FLOW_ICMP)
            made.append(QString("port=%1").arg(port->value()));
        if (type != MCF_FLOW_ICMP && from->value())
            made.append(QString("from-port=%1").arg(from->value()));
        if (size->value() >= MCF_LOWEST_SIZE)
            made.append(QString("size=%1").arg(size->value()));
        if (amount->value() > 0)
            made.append("total=" + digits(amount->value()) + "mb");
        if (begins->isChecked())
            made.append("start=auto");
        QString why;
        if (taken.contains(made[0]))
            why = QObject::tr("There is already traffic with this name here. Choose another.");
        else if (made[1].isEmpty() || made[1].contains(QRegularExpression("[|#\\s]")))
            why = QObject::tr("Choose where to send it.");
        else if (version->isChecked() && isFour)
            why = QObject::tr("This is an IPv4 address. Choose a device or an IPv6 address, or untick Use IPv6.");
        else if ((version->isChecked() || isSix) && size->value() >= MCF_LOWEST_SIZE && size->value() < MCF_LOWEST_SIZE6)
            why = QObject::tr("IPv6 packets need a size of at least %1.").arg(int(MCF_LOWEST_SIZE6));
        else if (!readFlow(made).name[0])
            why = QObject::tr("It needs a name of letters and digits.");
        wrong->setText(why);
        wrong->setVisible(!why.isEmpty());
        if (why.isEmpty())
            d.accept();
    });
    if (d.exec() != QDialog::Accepted)
        return false;
    *words = made;
    return true;
}

QString forwardText(const QStringList &words, const QString &to)
{
    return QObject::tr("%1 port %2 goes on to %3, port %4").arg(words.value(0).toUpper(), words.value(1), to, words.value(3));
}

bool askForward(QWidget *parent, const QList<FlowTarget> &targets, QStringList *words)
{
    const bool fresh = words->size() != 4;
    QDialog d(parent);
    d.setObjectName("forwardForm");
    d.setWindowTitle(QObject::tr("Forward a port"));
    auto *layout = new QVBoxLayout(&d);
    auto *note = new QLabel(QObject::tr("What comes to this port is sent on to another device, and the answers come back the same way. What comes by IPv6 goes on by IPv6."));
    note->setWordWrap(true);
    layout->addWidget(note);
    auto *form = new QFormLayout;
    layout->addLayout(form);
    auto *kind = new QComboBox;
    kind->setObjectName("flowKind");
    kind->addItems({"TCP", "UDP"});
    kind->setCurrentIndex(words->value(0) == "udp");
    auto port = [](const char *name, const QString &value) {
        auto *box = new QSpinBox;
        box->setObjectName(name);
        box->setRange(1, 65535);
        box->setValue(value.toInt());
        return box;
    };
    auto *from = port("flowPort", words->value(1, "8080")), *toPort = port("forwardToPort", words->value(3, "80"));
    auto *to = new QComboBox;
    to->setObjectName("flowTo");
    to->setEditable(true);
    to->setInsertPolicy(QComboBox::NoInsert);
    for (const FlowTarget &t : targets)
        to->addItem(t.icon, t.text, t.name);
    if (!fresh) {
        const int i = to->findData((*words)[2]);
        to->setCurrentIndex(i);
        if (i < 0)
            to->setEditText((*words)[2]);
    }
    form->addRow(QObject::tr("&Type:"), kind);
    form->addRow(QObject::tr("&Port here:"), from);
    form->addRow(QObject::tr("&Send on to:"), to);
    form->addRow(QObject::tr("Port t&here:"), toPort);
    auto *wrong = new QLabel(QObject::tr("Choose where to send it."));
    wrong->setStyleSheet("background: #fff3cd; color: #4d3800; padding: 4px;");
    wrong->hide();
    layout->addWidget(wrong);
    QString target;
    QObject::connect(finish(&d, layout), &QDialogButtonBox::accepted, &d, [&] {
        const int i = to->findText(to->currentText());
        target = i >= 0 ? to->itemData(i).toString() : to->currentText().trimmed();
        const bool good = !target.isEmpty() && !target.contains(QRegularExpression("[|#\\s]"));
        wrong->setVisible(!good);
        if (good)
            d.accept();
    });
    if (d.exec() != QDialog::Accepted)
        return false;
    *words = {kind->currentText().toLower(), QString::number(from->value()), target, QString::number(toPort->value())};
    return true;
}

bool askListener(QWidget *parent, QStringList *words)
{
    QDialog d(parent);
    d.setObjectName("listenerForm");
    d.setWindowTitle(QObject::tr("Listen at a port"));
    auto *layout = new QVBoxLayout(&d);
    auto *note = new QLabel(QObject::tr("Takes and counts what comes to this port."));
    layout->addWidget(note);
    auto *form = new QFormLayout;
    layout->addLayout(form);
    auto *kind = new QComboBox;
    kind->setObjectName("flowKind");
    kind->addItems({"UDP", "TCP"});
    kind->setCurrentIndex(words->value(0) == "tcp");
    form->addRow(QObject::tr("&Type:"), kind);
    auto *port = new QSpinBox;
    port->setObjectName("flowPort");
    port->setRange(1, 65535);
    port->setValue(words->value(1, QString::number(MCF_TRAFFIC_PORT)).toInt());
    auto *begins = autoBox(words->contains("start=auto"));
    form->addRow(QObject::tr("&Port:"), port);
    form->addRow(QString(), begins);
    QObject::connect(finish(&d, layout), &QDialogButtonBox::accepted, &d, &QDialog::accept);
    if (d.exec() != QDialog::Accepted)
        return false;
    *words = {kind->currentText().toLower(), QString::number(port->value())};
    if (begins->isChecked())
        words->append("start=auto");
    return true;
}
