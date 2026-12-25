/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QList>
#include <QWidget>

#include "gui/traffic_forms.h"

class QLabel;
class QPushButton;
class QTableWidget;

/* What traffic that leaves an interface for some destination costs. */
struct EgressRule {
    QString from, to; /* such as "client.int1", and a name, address, subnet or "default" */
    double price = 0; /* for each GB */
    double bytes = -1, cost = 0; /* until now, or -1 where nothing is counted */
};

/* An interface that can have egress costs. */
struct EgressSource {
    QString name, text; /* such as "client.int1", and "Client to Switch 1" */
    QList<FlowTarget> targets; /* where its traffic can go */
};

QString moneyText(double amount, const QString &currency); /* such as "0.0123 USD" */
/* "Everywhere else" for "default". */
QString targetText(const QString &to, const QList<FlowTarget> &targets);

/* A list of egress costs, which can be changed. */
class EgressPanel : public QWidget {
    Q_OBJECT
public:
    /* counts: also shows the traffic and what it cost. */
    explicit EgressPanel(bool counts, QWidget *parent = nullptr);
    void display(const QList<EgressSource> &sources, const QList<EgressRule> &rules, const QString &currency);
    void complain(const QString &error);
    void setUsable(bool on);

signals:
    /* A new rule, or another price or destination for the one that had 'before'. */
    void changed(const QString &from, const QString &before, const QString &to, const QString &price);
    void removed(const QString &from, const QString &to);
    void cleared(); /* count from 0 */

private:
    void ask(bool edit);
    int chosen() const;
    void showButtons();

    bool counts, usable = true;
    QList<EgressSource> sources;
    QList<EgressRule> rules;
    QString currency;
    QTableWidget *table;
    QLabel *total;
    QPushButton *add, *edit, *remove, *clear;
};
