/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QList>
#include <QStringList>
#include <QWidget>

class QComboBox;
class QLabel;
class QPushButton;
class QTableWidget;

/* The way from a region of a cloud to another, to itself, or to the "internet". */
struct RegionWay {
    QString from, to;
    QStringList settings; /* such as "delay=5ms" */
    double price = -1;    /* for each GB, or -1 if it is free */
    double bytes = -1, cost = 0; /* what was sent, or -1 where nothing is counted */
};

Q_DECLARE_METATYPE(RegionWay)

/* All ways of a cloud, which can be changed. */
class RegionTable : public QWidget {
    Q_OBJECT
public:
    explicit RegionTable(bool counts, QWidget *parent = nullptr);
    void display(const QList<RegionWay> &ways, const QString &currency);
    void complain(const QString &error);
    void setUsable(bool on);

signals:
    /* 'back' is the same for the other direction, or has no names if that stays as it is. */
    void changed(const RegionWay &way, const RegionWay &back);
    void cleared(); /* count from 0 */

private:
    void ask();
    void fill();
    void showButtons();

    bool counts, usable = true;
    QList<RegionWay> ways;
    QString currency;
    QComboBox *from; /* or all of them */
    QTableWidget *table; /* the number of the way as data */
    QLabel *total;
    QPushButton *edit, *clear;
};
