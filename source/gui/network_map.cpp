/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/network_map.h"

#include <QHelpEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QToolTip>

NetworkMap::NetworkMap(QWidget *parent) : QWidget(parent)
{
    setAccessibleName(tr("Map of the network"));
    setAccessibleDescription(tr("The table below lists the same hosts and connections. Test, in the toolbar, does the "
                                "same as pressing a device."));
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
    if (!net.running || !net.topology || !canTest(*net.topology))
        return -1;
    for (int d = int(spots.size()) - 1; d >= 0; d--)
        if (Drawing::boxAt(spots[d]).contains(at - corner()))
            return canPing(net.topology->devices[d]) || net.topology->devices[d].type == MCF_HOST ? d : -1;
    return -1;
}

bool NetworkMap::event(QEvent *event)
{
    if (event->type() != QEvent::ToolTip)
        return QWidget::event(event);
    auto *help = static_cast<QHelpEvent *>(event);
    int d = deviceAt(help->pos());
    if (d < 0)
        QToolTip::hideText();
    else
        QToolTip::showText(help->globalPos(), canPing(net.topology->devices[d]) ? tr("Click to ping from here") :
                                                                                  tr("Click to ping it"), this);
    return true;
}

void NetworkMap::mouseMoveEvent(QMouseEvent *event)
{
    setCursor(deviceAt(event->position().toPoint()) >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
}

void NetworkMap::mouseReleaseEvent(QMouseEvent *event)
{
    int d = event->button() == Qt::LeftButton ? deviceAt(event->position().toPoint()) : -1;
    if (d >= 0)
        emit deviceClicked(QString::fromUtf8(net.topology->devices[d].name));
}

void NetworkMap::paintEvent(QPaintEvent *)
{
    if (spots.isEmpty())
        return;
    const mcf_topology &t = *net.topology;
    Drawing d;
    for (int device = 0; device < t.device_count; device++) {
        const mcf_device &x = t.devices[device];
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
                             x.type == MCF_ECHO ? tr("Echo host") :
                             x.type == MCF_BACKBONE ? tr("Backbone") : tr("Region"));
            for (int i = 0; x.type == MCF_ECHO && i < t.iface_count; i++)
                if (t.ifaces[i].device == device)
                    box.lines.append(addressText(t.ifaces[i].address));
        }
        d.boxes.append(box);
    }
    for (int i = 0; i < t.iface_count; i++)
        if (t.ifaces[i].nat) {
            Drawing::Line line;
            line.from = cloud;
            line.to = spots[t.ifaces[i].device];
            line.on = net.running;
            line.dashed = true;
            d.lines.append(line);
        }
    for (int i = 0; i < t.link_count; i++) {
        Drawing::Line line;
        QString addresses[2];
        line.on = net.running;
        line.dashed = true;
        for (int k = 0; k < 2; k++) {
            int iface = k ? t.links[i].b : t.links[i].a;
            const mcf_iface &x = t.ifaces[iface];
            (k ? line.to : line.from) = spots[x.device];
            if (t.devices[x.device].type == MCF_HOST && !net.hosts.value(ifaceName(t, iface)).connected)
                line.on = false;
            if (mcf_is_router(&t, x.device))
                addresses[k] = QString("%1/%2").arg(addressText(x.address)).arg(qPopulationCount(x.mask));
        }
        line.note = linkNote(addresses[0], addresses[1]);
        d.lines.append(line);
    }

    Drawing::spread(d.lines);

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
