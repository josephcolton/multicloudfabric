/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/graph.h"

#include <cmath>

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QToolTip>

enum { Edge = 8, Key = 14, MostGap = 3 }; /* longer without a value, in seconds, is not joined by a line */

/* Two colors that people with any kind of color vision can tell apart. */
static QColor lineColor(int i, bool dark)
{
    static const char *const colors[2][2] = {{"#257de0", "#f47230"}, {"#338ced", "#e76624"}};
    return QColor(colors[dark][i % 2]);
}

/* The first of 1, 2, 5, 10, 20, 50... that is not below this. */
static double roundUp(double value)
{
    if (!(value > 0))
        return 1;
    const double unit = std::pow(10, std::floor(std::log10(value)));
    for (double step : {1.0, 2.0, 5.0})
        if (value <= step * unit * 1.0001)
            return step * unit;
    return 10 * unit;
}

/* The point of a line closest to a time, if it has one there. */
static const QPointF *closest(const QList<QPointF> &points, double time)
{
    const QPointF *best = nullptr;
    for (const QPointF &p : points)
        if (!best || std::abs(p.x() - time) < std::abs(best->x() - time))
            best = &p;
    return best && std::abs(best->x() - time) <= MostGap ? best : nullptr;
}

Graph::Graph(const QString &heading, const Format &write, double top, QWidget *parent)
    : QWidget(parent), title(heading), format(write), fixedTop(top)
{
    setMouseTracking(true);
    setAccessibleName(title);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

QSize Graph::minimumSizeHint() const
{
    return {300, fontMetrics().height() * 9};
}

void Graph::display(const QList<Line> &now, double last, double seconds, double most, const QString &text)
{
    lines = now;
    end = last;
    span = seconds;
    limit = most;
    instead = text;
    update();
}

QRectF Graph::plot() const
{
    const int row = fontMetrics().height();
    return QRectF(rect()).adjusted(Edge + fontMetrics().horizontalAdvance("000 Mbps") + 6, Edge + row * 1.5, -Edge,
                                   -Edge - row * 3.4);
}

double Graph::at(double x) const
{
    const QRectF area = plot();
    return end - span * (area.right() - x) / area.width();
}

void Graph::paintEvent(QPaintEvent *)
{
    const bool dark = palette().color(QPalette::Base).lightness() < 128;
    const QColor text = palette().color(QPalette::Text), soft(dark ? "#9c9c9c" : "#666666"), grid(dark ? "#303030" : "#e7e7e7");
    const QRectF area = plot();
    const double row = fontMetrics().height();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(grid);
    p.setBrush(palette().base());
    p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 4, 4);
    QFont bold = font();
    bold.setBold(true);
    p.setFont(bold);
    p.setPen(text);
    p.drawText(QRectF(Edge, Edge, width() - 2 * Edge, row), Qt::AlignLeft | Qt::AlignVCenter, title);
    p.setFont(font());
    if (!instead.isEmpty()) {
        p.setPen(soft);
        p.drawText(QRectF(rect()).adjusted(Edge, row * 2, -Edge, -Edge), Qt::AlignCenter | Qt::TextWordWrap, instead);
        return;
    }

    double highest = 0;
    for (const Line &line : std::as_const(lines))
        for (const QPointF &point : line.points)
            if (point.x() >= end - span && !std::isnan(point.y()))
                highest = std::max(highest, point.y());
    const double top = fixedTop > 0 ? fixedTop : roundUp(highest);
    const auto place = [&](const QPointF &v) {
        return QPointF(area.right() - (end - v.x()) / span * area.width(), area.bottom() - std::min(v.y() / top, 1.0) * area.height());
    };
    p.setRenderHint(QPainter::Antialiasing, false);
    for (int i = 0; i <= 2; i++) {
        const double y = area.bottom() - area.height() * i / 2;
        p.setPen(i ? grid : QColor(dark ? "#474747" : "#c2c2c2"));
        p.drawLine(QPointF(area.left(), y), QPointF(area.right(), y));
        p.setPen(soft);
        p.drawText(QRectF(0, y - row / 2, area.left() - 6, row), Qt::AlignRight | Qt::AlignVCenter, format(top * i / 2));
    }
    const QRectF under(area.left(), area.bottom() + 2, area.width(), row);
    p.drawText(under, Qt::AlignLeft, span < 120 ? tr("%1 seconds ago").arg(span) : tr("%1 minutes ago").arg(span / 60));
    p.drawText(under, Qt::AlignRight, tr("now"));
    p.setRenderHint(QPainter::Antialiasing);
    if (limit > 0 && limit <= top) {
        const double y = place({end, limit}).y();
        QPen pen(soft, 1.5);
        pen.setDashPattern({4, 3});
        p.setPen(pen);
        p.drawLine(QPointF(area.left(), y), QPointF(area.right(), y));
        const bool above = y - area.top() > row;
        p.drawText(QRectF(area.left() + 4, above ? y - row - 1 : y + 1, area.width(), row), Qt::AlignLeft, tr("Limit: %1").arg(format(limit)));
    }

    for (int i = int(lines.size()) - 1; i >= 0; i--) { /* the first one on top */
        const QColor color = lineColor(i, dark);
        QColor wash = color;
        wash.setAlphaF(0.1f);
        QList<QPolygonF> parts;
        double before = -1e18;
        for (const QPointF &point : std::as_const(lines[i].points)) {
            if (point.x() < end - span || std::isnan(point.y()))
                continue;
            if (point.x() - before > MostGap)
                parts.append(QPolygonF());
            before = point.x();
            parts.last().append(place(point));
        }
        for (const QPolygonF &part : std::as_const(parts)) {
            QPolygonF filled = part;
            filled.append({part.last().x(), area.bottom()});
            filled.append({part.first().x(), area.bottom()});
            p.setPen(Qt::NoPen);
            p.setBrush(wash);
            p.drawPolygon(filled);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(color, 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            if (part.size() == 1)
                p.drawPoint(part[0]);
            else
                p.drawPolyline(part);
        }
    }
    if (pointed >= area.left() && pointed <= area.right()) {
        p.setPen(soft);
        p.drawLine(QPointF(pointed, area.top()), QPointF(pointed, area.bottom()));
    }

    QStringList said;
    for (int i = 0; i < lines.size(); i++) {
        double sum = 0, most = 0, last = NAN;
        int count = 0;
        for (const QPointF &point : std::as_const(lines[i].points)) {
            if (point.x() < end - span)
                continue;
            last = point.y();
            if (std::isnan(last))
                continue;
            sum += last;
            most = std::max(most, last);
            count++;
        }
        const auto write = [this](double v) { return std::isnan(v) ? QString("-") : format(v); };
        const QRectF where(Edge, area.bottom() + row * (1.2 + i) + 2, width() - 2 * Edge, row);
        p.setPen(QPen(lineColor(i, dark), 2));
        p.drawLine(QPointF(where.left(), where.center().y()), QPointF(where.left() + Key, where.center().y()));
        const QString numbers = tr("now %1, average %2, highest %3").arg(write(last), write(count ? sum / count : NAN), write(count ? most : NAN));
        const double wide = fontMetrics().horizontalAdvance(numbers);
        p.setPen(text);
        p.drawText(where, Qt::AlignRight | Qt::AlignVCenter, numbers);
        p.setPen(soft);
        p.drawText(where.adjusted(Key + 6, 0, -wide - 8, 0), Qt::AlignLeft | Qt::AlignVCenter,
                   fontMetrics().elidedText(lines[i].name, Qt::ElideRight, int(where.width() - Key - wide - 14)));
        said.append(lines[i].name + ": " + numbers);
    }
    if (accessibleDescription() != said.join("; "))
        setAccessibleDescription(said.join("; "));
}

void Graph::mouseMoveEvent(QMouseEvent *event)
{
    pointed = event->position().x();
    update();
    const QRectF area = plot();
    QStringList said;
    if (instead.isEmpty() && pointed >= area.left() && pointed <= area.right())
        for (const Line &line : std::as_const(lines))
            if (const QPointF *point = closest(line.points, at(pointed)))
                said.append(QString("<b>%1</b> %2").arg(std::isnan(point->y()) ? tr("no frames") : format(point->y()), line.name.toHtmlEscaped()));
    if (said.isEmpty())
        QToolTip::hideText();
    else
        QToolTip::showText(event->globalPosition().toPoint(), "<p style='white-space:pre'>" +
                           tr("%1 seconds ago").arg(qRound(end - at(pointed))) + "<br>" + said.join("<br>") + "</p>", this);
}

void Graph::leaveEvent(QEvent *)
{
    pointed = -1;
    update();
}
