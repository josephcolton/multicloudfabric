/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/route_form.h"

#include <algorithm>

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>

#include "gui/drawing.h"
#include "gui/networks.h"

static QString text(const char *s) { return QString::fromUtf8(s); }

/* Who is on the network of an interface, such as "Test Host 1", or "Router 1, Router 2" between those. */
static QString whoIsAt(const mcf_topology &t, int iface)
{
    QStringList machines, routers;
    for (int i = 0; i < t.iface_count; i++) {
        const mcf_device &d = t.devices[t.ifaces[i].device];
        if (t.ifaces[i].lan == t.ifaces[iface].lan && !t.ifaces[i].wildcard && !mcf_is_switch(&t, t.ifaces[i].device))
            (d.type == MCF_ROUTER ? routers : machines).append(text(d.label));
    }
    const QStringList who = machines.isEmpty() ? routers : machines;
    return who.mid(0, 2).join(", ") + (who.size() > 2 ? ", ..." : "");
}

QList<FlowTarget> networkChoices(const mcf_topology &t)
{
    QList<FlowTarget> all;
    for (int i = 0; i < t.iface_count; i++) {
        const mcf_iface &x = t.ifaces[i];
        char subnet[24];
        mcf_format_subnet(subnet, x.address & x.mask, x.mask);
        if (x.address && x.link >= 0 && t.devices[x.device].type == MCF_ROUTER &&
            std::none_of(all.cbegin(), all.cend(), [&](const FlowTarget &n) { return n.name == text(subnet); }))
            all.append(FlowTarget{QString("%1 (%2)").arg(text(subnet), whoIsAt(t, i)), text(subnet), QIcon()});
    }
    return all;
}

static void fill(QComboBox *box, const char *name, const QString &chosen)
{
    box->setObjectName(name);
    box->setEditable(true);
    box->setInsertPolicy(QComboBox::NoInsert);
    box->setMinimumWidth(320);
    const int i = box->findData(chosen);
    if (!chosen.isEmpty())
        box->setCurrentIndex(i);
    if (!chosen.isEmpty() && i < 0)
        box->setEditText(chosen);
}

static QString value(const QComboBox *box)
{
    const int i = box->findText(box->currentText());
    return i >= 0 ? box->itemData(i).toString() : box->currentText().trimmed();
}

bool askRoute(QWidget *parent, const mcf_topology &t, const QString &router, const QStringList &taken, QStringList *words)
{
    const bool fresh = words->isEmpty();
    int device = 0;
    while (device < t.device_count && router != text(t.devices[device].name))
        device++;
    if (device == t.device_count)
        return false;

    QDialog d(parent);
    d.setObjectName("routeForm");
    d.setWindowTitle(fresh ? QObject::tr("Add a route") : QObject::tr("Change the route"));
    auto *to = new QComboBox, *via = new QComboBox;
    QStringList own;
    for (int i = 0; i < t.iface_count; i++)
        if (const mcf_iface &x = t.ifaces[i]; x.device == device && x.address) {
            char subnet[24];
            mcf_format_subnet(subnet, x.address & x.mask, x.mask);
            own.append(text(subnet));
            for (int k = 0; k < t.iface_count && x.link >= 0; k++)
                if (const mcf_iface &y = t.ifaces[k]; y.lan == x.lan && y.address && y.device != device && t.devices[y.device].type == MCF_ROUTER)
                    via->addItem(deviceIcon(MCF_ROUTER), QString("%1 (%2)").arg(text(t.devices[y.device].label), addressText(y.address)), addressText(y.address));
        }
    for (const FlowTarget &n : networkChoices(t))
        if (!own.contains(n.name) && !taken.contains(n.name))
            to->addItem(n.text, n.name);
    if (!taken.contains("default"))
        to->addItem(QObject::tr("Everything else (default route)"), "default");
    fill(to, "routeTo", words->value(0));
    fill(via, "routeVia", words->value(1));
    to->setToolTip(QObject::tr("Choose a network, or write one like 10.0.2.0/24"));
    via->setToolTip(QObject::tr("The router that packets go to next. It must be on a network of this router."));
    via->lineEdit()->setPlaceholderText(QObject::tr("An address like 10.0.12.2"));
    auto *wrong = new QLabel;
    wrong->setObjectName("routeWrong");
    wrong->setWordWrap(true);
    wrong->setStyleSheet("background: #fff3cd; color: #4d3800; padding: 4px;");
    wrong->hide();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setObjectName("routeOk");
    auto *form = new QFormLayout(&d);
    form->addRow(QObject::tr("&To network:"), to);
    form->addRow(QObject::tr("&Next router:"), via);
    form->addRow(wrong);
    form->addRow(buttons);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    QStringList now;
    QObject::connect(buttons, &QDialogButtonBox::accepted, &d, [&] {
        QByteArray a = value(to).toUtf8(), b = value(via).toUtf8();
        char *field[] = {a.data(), b.data()}, subnet[24];
        mcf_manual_route r;
        QString why = text(mcf_route_read(&t, &r, device, field, 2));
        if (why.isEmpty()) {
            mcf_format_subnet(subnet, r.network, r.mask);
            now = QStringList{text(subnet), addressText(r.via)};
            if (taken.contains(now[0]))
                why = QObject::tr("there is already a route to this network; change that one");
        }
        wrong->setText(why.left(1).toUpper() + why.mid(1) + ".");
        wrong->setVisible(!why.isEmpty());
        if (why.isEmpty())
            d.accept();
    });
    if (d.exec() != QDialog::Accepted)
        return false;
    *words = now;
    return true;
}
