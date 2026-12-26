/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/drawing.h"

#include <algorithm>
#include <cmath>

#include <QMap>
#include <QPalette>

#include "gui/networks.h"

QRectF Drawing::boxAt(const QPointF &middle)
{
    return {middle.x() - BoxWidth / 2.0, middle.y() - BoxHeight / 2.0, BoxWidth, BoxHeight};
}

QIcon deviceIcon(mcf_device_type type)
{
    static const QMap<mcf_device_type, QIcon> icons{
        {MCF_BACKBONE, QIcon(":/icons/cloud.png")}, {MCF_ROUTER, QIcon(":/icons/router.png")}, {MCF_SWITCH, QIcon(":/icons/switch.png")},
        {MCF_HOST, QIcon(":/icons/host.png")}, {MCF_TEST, QIcon(":/icons/test.png")}};
    return icons.value(type);
}

static QColor edge(mcf_device_type type)
{
    return type == MCF_ROUTER ? QColor("#2b6cb0") : type == MCF_BACKBONE ? QColor("#3a8fd0") :
           type == MCF_HOST ? QColor("#7a7a7a") : type == MCF_TEST ? QColor("#00857a") : QColor("#8a5a00");
}

/* How much of the way to the other end is inside a box, from 0 to 1. */
static double inside(const QPointF &way)
{
    double x = qAbs(way.x()), y = qAbs(way.y());
    return qMin(1.0, qMin(x > 0 ? Drawing::BoxWidth / 2.0 / x : 1, y > 0 ? Drawing::BoxHeight / 2.0 / y : 1));
}

void Drawing::paint(QPainter &p, const QPalette &colors) const
{
    p.setRenderHint(QPainter::Antialiasing);
    const QColor idle = colors.color(QPalette::PlaceholderText), text = colors.color(QPalette::Text),
                 chosen = colors.color(QPalette::Highlight), failed("#c0392b");
    for (const Line &line : lines) {
        p.setPen(line.chosen ? QPen(chosen, 4) : line.cut ? QPen(failed, 2.5, Qt::DotLine) : line.on ? QPen(QColor("#2e9e4f"), 2) :
                 QPen(idle, 1.5, line.dashed ? Qt::DashLine : Qt::SolidLine));
        p.drawLine(line.from, line.to);
    }
    for (const Line &line : lines) {
        if (line.note.isEmpty())
            continue;
        /* In the middle of the part between the boxes, or below that if they
         * are side by side, where there is no room. */
        QPointF way = line.to - line.from, middle = (line.from + line.to) / 2;
        double width = p.fontMetrics().horizontalAdvance(line.note) + 10;
        if (qAbs(way.y()) < BoxHeight && qAbs(way.x()) * (1 - 2 * inside(way)) < width)
            middle.ry() += BoxHeight / 2.0 + 14;
        QRectF at(0, 0, width, p.fontMetrics().height());
        at.moveCenter(middle);
        p.fillRect(at, colors.window()); /* so that the line does not cross it */
        p.setPen(text);
        p.drawText(at, Qt::AlignCenter, line.note);
    }
    const QFont plain = p.font();
    QFont bold = plain;
    bold.setBold(true);
    for (const Box &b : boxes) {
        QRectF box = boxAt(b.middle);
        bool host = b.type == MCF_HOST, square = host || b.type == MCF_TEST;
        p.setPen(b.chosen ? QPen(chosen, 4) : b.failed ? QPen(failed, 2.5, Qt::DotLine) : QPen(b.on ? QColor("#2e9e4f") : edge(b.type), host && !b.on ? 1.5 : 2.5));
        p.setBrush(colors.base());
        p.drawRoundedRect(box, square ? 3 : 14, square ? 3 : 14);
        const QIcon icon = deviceIcon(b.type);
        double left = box.left() + 6;
        if (!icon.isNull()) {
            p.setOpacity(b.failed ? 0.3 : 1);
            icon.paint(&p, QRect(int(left) + 2, int(b.middle.y()) - IconSize / 2, IconSize, IconSize));
            p.setOpacity(1);
            left += IconSize + 6;
        }
        p.setPen(text);
        double height = p.fontMetrics().height(), y = b.middle.y() - height * b.lines.size() / 2;
        for (int i = 0; i < b.lines.size(); i++, y += height) {
            p.setFont(i ? plain : bold);
            QRectF at(left, y, box.right() - 6 - left, height);
            p.drawText(at, Qt::AlignCenter, p.fontMetrics().elidedText(b.lines[i], Qt::ElideRight, int(at.width())));
        }
        p.setFont(plain);
    }
}

void Drawing::spread(QList<Line> &lines)
{
    QList<bool> done(lines.size(), false);
    for (int i = 0; i < lines.size(); i++) {
        QList<int> same;
        for (int k = i; k < lines.size(); k++)
            if (!done[k] && ((lines[k].from == lines[i].from && lines[k].to == lines[i].to) ||
                             (lines[k].from == lines[i].to && lines[k].to == lines[i].from)))
                same.append(k);
        if (same.size() < 2)
            continue;
        /* Far enough apart for their notes: side by side, or above each other. */
        bool beside = qAbs(lines[i].to.y() - lines[i].from.y()) >= BoxHeight;
        double gaps = double(same.size()) - 1, gap = beside ? qMin(90.0, 140 / gaps) : qMin(20.0, 50 / gaps);
        for (int n = 0; n < same.size(); n++) {
            double off = (n - gaps / 2) * gap;
            QPointF move = beside ? QPointF(off, 0) : QPointF(0, off);
            lines[same[n]].from += move;
            lines[same[n]].to += move;
            done[same[n]] = true;
        }
    }
}

int Drawing::lineAt(const QList<Line> &lines, const QPointF &at)
{
    enum { Near = 7 };
    for (int i = 0; i < lines.size(); i++) {
        QPointF a = lines[i].from, way = lines[i].to - a, p = at - a;
        double length = QPointF::dotProduct(way, way);
        double along = length > 0 ? qBound(0.0, QPointF::dotProduct(p, way) / length, 1.0) : 0;
        QPointF off = p - along * way;
        if (std::hypot(off.x(), off.y()) <= Near)
            return i;
    }
    return -1;
}

/* Puts what is below a device there, side by side, and the device above their
 * middle. Returns its column. */
static double place(int device, int depth, const QMap<int, QList<int>> &below, double *columns, QList<QPointF> *at)
{
    double first = -1, last = -1;
    for (int other : below.value(device)) {
        last = place(other, depth + 1, below, columns, at);
        if (first < 0)
            first = last;
    }
    double column = first < 0 ? (*columns)++ : (first + last) / 2;
    (*at)[device] = QPointF(Drawing::Margin + (column + 0.5) * Drawing::ColumnWidth,
                            Drawing::Margin + depth * Drawing::RowHeight + Drawing::BoxHeight / 2.0);
    return column;
}

int drawnAs(const mcf_topology &t, int device)
{
    if (t.devices[device].type == MCF_REGION)
        for (int i = 0; i < t.iface_count; i++)
            if (const int peer = t.ifaces[i].device == device ? mcf_topology_peer(&t, i) : -1; peer >= 0 && t.devices[t.ifaces[peer].device].type == MCF_BACKBONE)
                return t.ifaces[peer].device;
    return device;
}

QList<QPointF> placeDevices(const mcf_topology &t)
{
    QList<QPointF> at(t.device_count);
    bool all = true;
    for (int d = 0; d < t.device_count; d++) {
        at[d] = QPointF(t.devices[d].x, t.devices[d].y);
        all = all && (t.devices[d].placed || t.devices[d].type == MCF_REGION);
    }
    /* A cloud is drawn as one, with its regions inside. */
    QList<int> drawn(t.device_count);
    for (int d = 0; d < t.device_count; d++)
        drawn[d] = drawnAs(t, d);
    for (int d = 0; all && d < t.device_count; d++)
        at[d] = at[drawn[d]];
    if (all)
        return at;
    QList<int> roots;
    for (int i = 0; i < t.iface_count; i++)
        if (t.ifaces[i].nat && !roots.contains(t.ifaces[i].device))
            roots.append(t.ifaces[i].device);
    for (int wanted = 0; wanted < 3; wanted++) /* routers, then switches, then the rest */
        for (int d = 0; d < t.device_count; d++)
            if (t.devices[d].type != MCF_REGION && (wanted == 0 ? mcf_is_router(&t, d) : wanted == 1 ? mcf_is_switch(&t, d) : 1))
                roots.append(d);
    /* Below each device goes what is linked to it and is not nearer to the
     * top already, so routers in a ring end up next to each other. */
    QList<bool> found(t.device_count, false);
    double columns = 0;
    for (int root : std::as_const(roots)) {
        if (found[root])
            continue;
        QMap<int, QList<int>> below;
        QList<int> queue{root};
        found[root] = true;
        while (!queue.isEmpty()) {
            int device = queue.takeFirst();
            for (int i = 0; i < t.iface_count; i++) {
                const int peer = drawn[t.ifaces[i].device] == device ? mcf_topology_peer(&t, i) : -1;
                const int next = peer < 0 ? device : drawn[t.ifaces[peer].device];
                if (next == device || found[next])
                    continue;
                found[next] = true;
                below[device].append(next);
                queue.append(next);
            }
        }
        place(root, 0, below, &columns, &at);
    }
    for (int d = 0; d < t.device_count; d++)
        at[d] = at[drawn[d]];
    return at;
}

QString linkNote(const QString &one, const QString &other)
{
    quint32 ip;
    int prefix;
    if (one.isEmpty() || other.isEmpty() || !readAddress(one, &ip, &prefix))
        return one.isEmpty() ? other : one;
    return QString("%1/%2").arg(addressText(ip & (~0u << (32 - prefix)))).arg(prefix);
}

QString vlanText(const QString &setting)
{
    const QString value = setting.section('=', 1);
    return setting.startsWith("vlan=") ? QObject::tr("VLAN %1").arg(value) :
           setting == "trunk=all" ? QObject::tr("Trunk") :
           setting.startsWith("trunk=") ? QObject::tr("Trunk: %1").arg(QString(value).replace(",", ", ")) : QString();
}

/* A trunk has the networks of several VLANs, so the address of one would be misleading. */
QString withVlans(const QString &note, const QString &setting)
{
    const QString vlans = vlanText(setting);
    return vlans.isEmpty() ? note : note.isEmpty() || setting.startsWith("trunk=") ? vlans : QString("%1, %2").arg(note, vlans);
}
