/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/network_map.h"

#include <QPainter>
#include <QSet>

enum { COLUMN = 176, ROW = 94, BOX_WIDTH = 156, BOX_HEIGHT = 60, MARGIN = 12 };
enum { SCALE = 1000 }; /* columns are kept as whole numbers of thousandths */

NetworkMap::NetworkMap(QWidget *parent) : QWidget(parent)
{
    setAccessibleName(tr("Map of the network"));
    setAccessibleDescription(tr("The table below lists the same hosts and connections."));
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

QSize NetworkMap::sizeHint() const
{
    return {int(columns * COLUMN) + 2 * MARGIN, rows * ROW - (ROW - BOX_HEIGHT) + 2 * MARGIN};
}

/* Puts what is below a device there, side by side, and the device above their
 * middle. Returns its column. */
double NetworkMap::place(int device, int depth, const QMap<int, QList<int>> &below)
{
    rows = qMax(rows, depth + 1);
    double first = -1, last = -1;
    for (int other : below.value(device)) {
        last = place(other, depth + 1, below);
        if (first < 0)
            first = last;
    }
    double column = first < 0 ? columns++ : (first + last) / 2;
    spots[device] = QPoint(int(column * SCALE), depth);
    return column;
}

void NetworkMap::arrange()
{
    spots.clear();
    columns = 0;
    rows = 0;
    internet = false;
    if (net.topology) {
        const mcf_topology &t = *net.topology;
        QList<int> roots;
        for (int i = 0; i < t.iface_count; i++)
            if (t.ifaces[i].nat && !roots.contains(t.ifaces[i].device)) {
                roots.append(t.ifaces[i].device);
                internet = true;
            }
        for (int wanted = 0; wanted < 3; wanted++) /* routers, then switches, then the rest */
            for (int d = 0; d < t.device_count; d++)
                if (wanted == 0 ? mcf_is_router(&t, d) : wanted == 1 ? mcf_is_switch(&t, d) : 1)
                    roots.append(d);
        /* Below each device goes what is linked to it and is not nearer to the
         * top already, so routers in a ring end up next to each other. */
        QSet<int> found;
        for (int root : std::as_const(roots)) {
            if (found.contains(root))
                continue;
            QMap<int, QList<int>> below;
            QList<int> queue{root};
            found.insert(root);
            while (!queue.isEmpty()) {
                int device = queue.takeFirst();
                for (int i = 0; i < t.iface_count; i++) {
                    int peer = t.ifaces[i].device == device ? mcf_topology_peer(&t, i) : -1;
                    if (peer < 0 || found.contains(t.ifaces[peer].device))
                        continue;
                    found.insert(t.ifaces[peer].device);
                    below[device].append(t.ifaces[peer].device);
                    queue.append(t.ifaces[peer].device);
                }
            }
            place(root, internet ? 1 : 0, below);
        }
    }
    setMinimumSize(sizeHint());
    updateGeometry();
}

QPointF NetworkMap::center(int device) const
{
    QPoint spot = spots[device];
    double left = qMax(double(MARGIN), (width() - columns * COLUMN) / 2);
    double top = qMax(double(MARGIN), (height() - sizeHint().height()) / 2.0 + MARGIN);
    return {left + (spot.x() / double(SCALE) + 0.5) * COLUMN, top + spot.y() * ROW + BOX_HEIGHT / 2.0};
}

static QColor edge(mcf_device_type type)
{
    return type == MCF_ROUTER || type == MCF_BACKBONE ? QColor("#2b6cb0") :
           type == MCF_HOST ? QColor("#7a7a7a") : type == MCF_ECHO ? QColor("#7b3fa0") : QColor("#8a5a00");
}

void NetworkMap::drawDevice(QPainter &p, int device)
{
    const mcf_topology &t = *net.topology;
    const mcf_device &d = t.devices[device];
    QPointF middle = center(device);
    QRectF box(middle.x() - BOX_WIDTH / 2.0, middle.y() - BOX_HEIGHT / 2.0, BOX_WIDTH, BOX_HEIGHT);
    QStringList lines{QString::fromUtf8(d.label[0] ? d.label : d.name)};
    bool on = false;
    if (d.type == MCF_HOST) {
        QStringList here, addresses;
        for (int i = 0; i < t.iface_count; i++) {
            if (t.ifaces[i].device != device)
                continue;
            QString name = ifaceName(t, i), address = net.hosts.value(name).address;
            if (vms.contains(name) && !here.contains(vms[name]))
                here.append(vms[name]);
            if (net.hosts.value(name).connected) {
                on = true;
                if (!address.isEmpty())
                    addresses.append(address);
            }
        }
        lines.append(here.isEmpty() ? tr("(no virtual machine)") : here.join(", "));
        if (!addresses.isEmpty())
            lines.append(addresses.join(", "));
    } else if (d.type == MCF_ECHO) {
        lines.append(tr("Echo host"));
        for (int i = 0; i < t.iface_count; i++)
            if (t.ifaces[i].device == device)
                lines.append(addressText(t.ifaces[i].address));
    } else {
        lines.append(d.type == MCF_ROUTER ? tr("Router") : d.type == MCF_SWITCH ? tr("Switch") :
                     d.type == MCF_BACKBONE ? tr("Backbone") : tr("Region"));
    }
    p.setPen(QPen(on ? QColor("#2e9e4f") : edge(d.type), d.type == MCF_HOST && !on ? 1.5 : 2.5));
    p.setBrush(palette().base());
    double corner = d.type == MCF_HOST || d.type == MCF_ECHO ? 3 : 14;
    p.drawRoundedRect(box, corner, corner);
    p.setPen(palette().color(QPalette::Text));
    QFont bold = font();
    bold.setBold(true);
    double line = p.fontMetrics().height(), y = middle.y() - line * lines.size() / 2;
    for (int i = 0; i < lines.size(); i++, y += line) {
        p.setFont(i ? font() : bold);
        QRectF at(box.left() + 6, y, box.width() - 12, line);
        p.drawText(at, Qt::AlignCenter, p.fontMetrics().elidedText(lines[i], Qt::ElideRight, int(at.width())));
    }
    p.setFont(font());
}

void NetworkMap::paintEvent(QPaintEvent *)
{
    if (!net.topology)
        return;
    const mcf_topology &t = *net.topology;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QColor idle = palette().color(QPalette::PlaceholderText);
    const QPen working(net.running ? QColor("#2e9e4f") : idle, net.running ? 2 : 1.5,
                       net.running ? Qt::SolidLine : Qt::DashLine), empty(idle, 1.5, Qt::DashLine);
    struct Note { QPointF at; QString text; };
    QList<Note> notes;

    double top = center(spots.firstKey()).y() - spots.first().y() * ROW; /* of the first row */
    QPointF cloud;
    if (internet) {
        double sum = 0;
        int count = 0;
        for (int i = 0; i < t.iface_count; i++)
            if (t.ifaces[i].nat) {
                sum += center(t.ifaces[i].device).x();
                count++;
            }
        cloud = QPointF(sum / count, top);
        p.setPen(working);
        for (int i = 0; i < t.iface_count; i++)
            if (t.ifaces[i].nat)
                p.drawLine(cloud, center(t.ifaces[i].device));
    }
    for (int i = 0; i < t.link_count; i++) {
        int side[2] = {t.links[i].a, t.links[i].b};
        QPointF end[2];
        bool plugged = net.running;
        for (int k = 0; k < 2; k++) {
            int device = t.ifaces[side[k]].device;
            end[k] = center(device);
            if (t.devices[device].type == MCF_HOST && !net.hosts.value(ifaceName(t, side[k])).connected)
                plugged = false;
        }
        p.setPen(plugged ? working : empty);
        p.drawLine(end[0], end[1]);
        const mcf_iface &a = t.ifaces[side[0]], &b = t.ifaces[side[1]];
        if (mcf_is_router(&t, a.device) && mcf_is_router(&t, b.device)) {
            QPointF middle = (end[0] + end[1]) / 2; /* a link between routers: its subnet */
            if (qAbs(end[0].y() - end[1].y()) < 1)
                middle.ry() += BOX_HEIGHT / 2.0 + 14; /* there is no room between them */
            notes.append({middle, QString("%1/%2").arg(addressText(a.address & a.mask)).arg(qPopulationCount(a.mask))});
            continue;
        }
        for (int k = 0; k < 2; k++) /* a router's address, next to what it leads to */
            if (const mcf_iface &x = t.ifaces[side[k]]; x.address && t.devices[x.device].type != MCF_ECHO) {
                double down = end[!k].y() >= end[k].y() ? -1 : 1;
                notes.append({end[!k] + QPointF(0, down * (BOX_HEIGHT / 2.0 + 14)),
                              QString("%1/%2").arg(addressText(x.address)).arg(qPopulationCount(x.mask))});
            }
    }
    for (const Note &note : std::as_const(notes)) {
        QRectF at = p.fontMetrics().boundingRect(note.text);
        at = QRectF(0, 0, at.width() + 10, p.fontMetrics().height());
        at.moveCenter(note.at);
        p.fillRect(at, palette().window()); /* so that the line does not cross it */
        p.setPen(palette().color(QPalette::Text));
        p.drawText(at, Qt::AlignCenter, note.text);
    }
    for (auto spot = spots.cbegin(); spot != spots.cend(); ++spot)
        drawDevice(p, spot.key());
    if (internet) {
        QRectF at(0, 0, BOX_WIDTH * 0.75, BOX_HEIGHT * 0.65);
        at.moveCenter(cloud);
        p.setPen(QPen(QColor("#2b6cb0"), 2));
        p.setBrush(palette().base());
        p.drawEllipse(at);
        p.setPen(palette().color(QPalette::Text));
        p.drawText(at, Qt::AlignCenter, tr("Internet"));
    }
}
