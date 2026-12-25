/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <functional>

#include <QList>
#include <QPointF>
#include <QWidget>

/* A graph of the last minutes, with one line for each direction of a link. Under
 * it are the present, average and highest value of each, as MRTG has them. */
class Graph : public QWidget {
    Q_OBJECT
public:
    struct Line {
        QString name;
        QList<QPointF> points; /* seconds, and a value or NaN if there is none */
    };
    using Format = std::function<QString(double)>;

    /* 'top' is the highest value of the scale, or 0 to fit it to the lines. */
    Graph(const QString &title, const Format &format, double top = 0, QWidget *parent = nullptr);
    /* Shows the 'span' seconds up to 'end'. A line is drawn at 'limit' if that is not 0
     * and in sight. If 'instead' is not empty, it is shown instead of the lines. */
    void display(const QList<Line> &lines, double end, double span, double limit = 0, const QString &instead = QString());
    QSize minimumSizeHint() const override;
    QSize sizeHint() const override { return minimumSizeHint(); }

protected:
    void paintEvent(QPaintEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    QRectF plot() const;
    double at(double x) const; /* the time at a place in the window */

    QString title, instead;
    Format format;
    double fixedTop, end = 0, span = 60, limit = 0, pointed = -1;
    QList<Line> lines;
};
