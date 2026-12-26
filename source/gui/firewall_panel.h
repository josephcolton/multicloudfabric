/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QList>
#include <QStringList>
#include <QWidget>

#include "gui/traffic_forms.h"

class QComboBox;
class QLabel;
class QPushButton;
class QTableWidget;

/* A rule of a router's firewall. */
struct FirewallRule {
    QStringList words; /* as in a topology file, such as "allow", "any", "server", "tcp/80" */
    double packets = 0;
    bool operator==(const FirewallRule &other) const { return words == other.words; }
};

/* Everything that a rule can be about: anyone, the internet, devices, and networks. */
QList<FlowTarget> firewallPlaces(const mcf_topology &t);
QString verdictText(const QString &verdict); /* such as "Allow" */
QString serviceText(const QString &service); /* such as "Web (TCP 80)" */
/* Asks for a rule. 'words' are those of the present one, or none for a new one. */
bool askRule(QWidget *parent, const mcf_topology &t, const QList<FlowTarget> &places, QStringList *words);

/* The rules of one router, which can be changed. They are numbered from 1. */
class FirewallPanel : public QWidget {
    Q_OBJECT
public:
    /* running: also shows how many packets each has had. */
    explicit FirewallPanel(bool running, QWidget *parent = nullptr);
    void display(const QSharedPointer<const mcf_topology> &t, const QList<FirewallRule> &rules, const FirewallRule &rest);
    void setUsable(bool on);
    void complain(const QString &error); /* until something else is done */

signals:
    void added(const QStringList &words);
    void changed(int at, const QStringList &words);
    void removed(int at);
    void moved(int from, int to);
    void restChanged(const QString &verdict); /* for what fits no rule */

private:
    void ask(int row);
    void move(int by);
    int chosen() const; /* a row, or -1 */
    void showButtons();

    bool running, usable = true;
    int next = -1; /* the row to choose once the rules have changed */
    QString wrong;
    QSharedPointer<const mcf_topology> topology;
    QList<FirewallRule> rules;
    QTableWidget *table;
    QLabel *note;
    QComboBox *otherwise;
    QPushButton *add, *edit, *drop, *up, *down;
};
