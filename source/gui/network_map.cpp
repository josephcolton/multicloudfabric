/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/network_map.h"

#include <QContextMenuEvent>
#include <QHelpEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QToolTip>

NetworkMap::NetworkMap(QWidget *parent) : QWidget(parent)
{
    setAccessibleName(tr("Map of the network"));
    setAccessibleDescription(tr("The table below lists the same hosts and connections. The menu of a device opens the "
                                "same window as pressing it."));
    setMouseTracking(true);
}

void NetworkMap::setNetwork(const NetInfo &now, const QMap<QString, QString> &at)
{
    bool moved = now.topology != net.topology;
    net = now;
    vms = at;
    if (moved)
        arrange();
    update();
}

void NetworkMap::arrange()
{
    spots.clear();
    size = QSize(0, 0);
    internet = false;
    if (net.topology && net.topology->device_count) {
        const mcf_topology &t = *net.topology;
        spots = placeDevices(t);
        QRectF all = Drawing::boxAt(spots[0]);
        for (const QPointF &spot : std::as_const(spots))
            all |= Drawing::boxAt(spot);
        double sum = 0;
        int count = 0;
        for (int i = 0; i < t.iface_count; i++)
            if (t.ifaces[i].nat) {
                sum += spots[t.ifaces[i].device].x();
                count++;
            }
        internet = count > 0;
        QPointF move = QPointF(Drawing::Margin, Drawing::Margin + (internet ? Drawing::RowHeight : 0)) - all.topLeft();
        for (QPointF &spot : spots)
            spot += move;
        if (internet)
            cloud = QPointF(sum / count + move.x(), Drawing::Margin + Drawing::BoxHeight / 2.0);
        size = QSize(int(all.width()) + 2 * Drawing::Margin, int(all.height() + move.y() + all.top()) + Drawing::Margin);
    }
    setMinimumSize(size);
    updateGeometry();
}

QPoint NetworkMap::corner() const
{
    return {qMax(0, (width() - size.width()) / 2), qMax(0, (height() - size.height()) / 2)};
}

int NetworkMap::deviceAt(const QPoint &at) const
{
    for (int d = int(spots.size()) - 1; d >= 0; d--)
        if (Drawing::boxAt(spots[d]).contains(at - corner()) && drawnAs(*net.topology, d) == d)
            return d;
    return -1;
}

bool NetworkMap::event(QEvent *event)
{
    if (event->type() != QEvent::ToolTip)
        return QWidget::event(event);
    auto *help = static_cast<QHelpEvent *>(event);
    explain(help->pos(), help->globalPos());
    return true;
}

QString NetworkMap::nameAt(const QPoint &at) const
{
    int d = deviceAt(at);
    return d < 0 ? QString() : QString::fromUtf8(net.topology->devices[d].name);
}

void NetworkMap::explain(const QPoint &at, const QPoint &onScreen)
{
    int d = deviceAt(at);
    if (d < 0) {
        if (linkAt(at) >= 0)
            QToolTip::showText(onScreen, net.running ? tr("Click to change this link, or to record its traffic") :
                               tr("The network is off. Press Edit to change this link."), this);
        else
            QToolTip::hideText();
        return;
    }
    mcf_device_type type = net.topology->devices[d].type;
    QToolTip::showText(onScreen, type == MCF_HOST ? tr("Click to choose, create or start its virtual machine") :
                                 !net.running ? tr("The network is off. Double-click to turn it on and open this.") :
                                 mcf_is_switch(net.topology.data(), d) ? tr("Click to see its MAC address table") :
                                 type == MCF_BACKBONE ? tr("Click to see its regions, and what traffic between them costs") :
                                 type == MCF_TEST ? tr("Click to ping or send traffic from here") :
                                                        tr("Click to ping from here, or see its tables"), this);
}

void NetworkMap::mouseMoveEvent(QMouseEvent *event)
{
    const QPoint at = event->position().toPoint();
    setCursor(deviceAt(at) >= 0 || (net.running && linkAt(at) >= 0) ? Qt::PointingHandCursor : Qt::ArrowCursor);
}

void NetworkMap::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
        return;
    int d = deviceAt(event->position().toPoint());
    QString name = nameAt(event->position().toPoint());
    if (!net.running && (d < 0 || net.topology->devices[d].type != MCF_HOST))
        explain(event->position().toPoint(), event->globalPosition().toPoint());
    else if (!name.isEmpty())
        emit deviceClicked(name);
    else if (int link = linkAt(event->position().toPoint()); link >= 0)
        emit linkClicked(ifaceName(*net.topology, net.topology->links[link].a));
}

void NetworkMap::mouseDoubleClickEvent(QMouseEvent *event)
{
    int d = deviceAt(event->position().toPoint());
    QString name = nameAt(event->position().toPoint());
    if (event->button() == Qt::LeftButton && !net.running && d >= 0 && net.topology->devices[d].type != MCF_HOST)
        emit deviceClicked(name);
}

void NetworkMap::contextMenuEvent(QContextMenuEvent *event)
{
    const int link = net.running ? linkAt(event->pos()) : -1;
    if (link >= 0)
        emit linkMenuWanted(ifaceName(*net.topology, net.topology->links[link].a), event->globalPos());
    else
        emit menuWanted(nameAt(event->pos()), event->globalPos());
}

bool NetworkMap::isOff(int device) const
{
    const mcf_topology &t = *net.topology;
    return net.off.contains(QString::fromUtf8(t.devices[device].name)) ||
           net.off.contains(QString::fromUtf8(t.devices[drawnAs(t, device)].name));
}

QList<Drawing::Line> NetworkMap::lines() const
{
    const mcf_topology &t = *net.topology;
    QList<Drawing::Line> all;
    QList<int> online; /* a cloud can have several regions with internet access */
    for (int i = 0; i < t.iface_count; i++)
        if (t.ifaces[i].nat && !online.contains(t.ifaces[i].device)) {
            online.append(t.ifaces[i].device);
            Drawing::Line line;
            line.from = cloud;
            line.to = spots[t.ifaces[i].device];
            line.on = net.running && !isOff(t.ifaces[i].device);
            line.dashed = true;
            all.append(line);
        }
    for (int i = 0; i < t.link_count; i++) {
        if (!isCable(t, i)) /* inside a cloud */
            continue;
        Drawing::Line line;
        QString addresses[2], region;
        line.cut = net.cut.contains(ifaceName(t, t.links[i].a));
        line.on = net.running && !line.cut;
        line.dashed = true;
        for (int k = 0; k < 2; k++) {
            int iface = k ? t.links[i].b : t.links[i].a;
            const mcf_iface &x = t.ifaces[iface];
            (k ? line.to : line.from) = spots[x.device];
            if (isOff(x.device) || (t.devices[x.device].type == MCF_HOST && !net.hosts.value(ifaceName(t, iface)).connected))
                line.on = false;
            if (t.devices[x.device].type == MCF_REGION)
                region = QString::fromUtf8(t.devices[x.device].name);
            if (mcf_is_router(&t, x.device) && x.address)
                addresses[k] = QString("%1/%2").arg(addressText(x.address)).arg(qPopulationCount(x.mask));
        }
        char vlans[400];
        mcf_vlan_format(vlans, sizeof vlans, &t, &t.links[i]);
        line.note = withVlans(region.isEmpty() ? linkNote(addresses[0], addresses[1]) : region, QString::fromUtf8(vlans));
        if (line.cut)
            line.note = line.note.isEmpty() ? tr("unplugged") : tr("%1: unplugged").arg(line.note);
        all.append(line);
    }
    Drawing::spread(all);
    return all;
}

int NetworkMap::linkAt(const QPoint &at) const
{
    if (spots.isEmpty() || deviceAt(at) >= 0)
        return -1;
    const mcf_topology &t = *net.topology;
    const QList<Drawing::Line> all = lines();
    QList<int> cables;
    for (int i = 0; i < t.link_count; i++)
        if (isCable(t, i))
            cables.append(i);
    return cables.value(Drawing::lineAt(all, at - corner()) - (all.size() - cables.size()), -1);
}

void NetworkMap::paintEvent(QPaintEvent *)
{
    if (spots.isEmpty())
        return;
    const mcf_topology &t = *net.topology;
    Drawing d;
    for (int device = 0; device < t.device_count; device++) {
        const mcf_device &x = t.devices[device];
        if (x.type == MCF_REGION)
            continue;
        Drawing::Box box;
        box.middle = spots[device];
        box.type = x.type;
        box.lines.append(QString::fromUtf8(x.label[0] ? x.label : x.name));
        if (x.type == MCF_HOST) {
            QStringList here, addresses;
            for (int i = 0; i < t.iface_count; i++) {
                if (t.ifaces[i].device != device)
                    continue;
                QString name = ifaceName(t, i), address = net.hosts.value(name).address;
                if (vms.contains(name) && !here.contains(vms[name]))
                    here.append(vms[name]);
                if (net.hosts.value(name).connected) {
                    box.on = true;
                    if (!address.isEmpty())
                        addresses.append(address);
                }
            }
            box.lines.append(here.isEmpty() ? tr("(no virtual machine)") : here.join(", "));
            if (!addresses.isEmpty())
                box.lines.append(addresses.join(", "));
        } else {
            box.lines.append(x.type == MCF_ROUTER ? tr("Router") : x.type == MCF_SWITCH ? tr("Switch") :
                             x.type == MCF_TEST ? tr("Test host") :
                             tr("Cloud"));
            int regions = 0;
            for (int i = 0; x.type == MCF_BACKBONE && i < t.iface_count; i++)
                regions += t.ifaces[i].device == device;
            if (regions)
                box.lines.append(regions == 1 ? tr("1 region") : tr("%1 regions").arg(regions));
            for (int i = 0; x.type == MCF_TEST && i < t.iface_count; i++)
                if (t.ifaces[i].device == device)
                    box.lines.append(addressText(t.ifaces[i].address));
            int off = 0;
            for (int r = 0; x.type == MCF_BACKBONE && r < t.device_count; r++)
                off += r != device && drawnAs(t, r) == device && net.off.contains(QString::fromUtf8(t.devices[r].name));
            box.failed = isOff(device);
            if (box.failed)
                box.lines[1] = tr("Turned off");
            else if (off && regions)
                box.lines.last() = tr("%1 of %2 regions off").arg(off).arg(regions);
        }
        d.boxes.append(box);
    }
    d.lines = lines();

    QPainter p(this);
    p.translate(corner());
    d.paint(p, palette());
    if (internet) {
        QRectF at(0, 0, Drawing::BoxWidth * 0.75, Drawing::BoxHeight * 0.65);
        at.moveCenter(cloud);
        p.setPen(QPen(QColor("#2b6cb0"), 2));
        p.setBrush(palette().base());
        p.drawEllipse(at);
        p.setPen(palette().color(QPalette::Text));
        p.drawText(at, Qt::AlignCenter, tr("Internet"));
    }
}
