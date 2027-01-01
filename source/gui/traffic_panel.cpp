/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/traffic_panel.h"

#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QVBoxLayout>

#include "gui/drawing.h"
#include "gui/graph.h"
#include "gui/link_graphs.h"
#include "gui/traffic_forms.h"

enum { SwitchColumn, WhatColumn, SendsColumn, ArrivesColumn, LostColumn, DelayColumn, TotalColumn, ColumnCount };
enum { Shown = 60 /* seconds */ };

TrafficPanel::TrafficPanel(QWidget *parent) : QWidget(parent)
{
    table = new QTableWidget(0, ColumnCount);
    table->setObjectName("trafficTable");
    table->setAccessibleName(tr("Traffic"));
    table->setHorizontalHeaderLabels({QString(), tr("Traffic"), tr("Sends"), tr("Arrives"), tr("Lost"), tr("Delay"), tr("Total")});
    table->verticalHeader()->hide();
    table->horizontalHeader()->setHighlightSections(false);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(WhatColumn, QHeaderView::Stretch);
    table->horizontalHeader()->setMinimumSectionSize(72);
    table->horizontalHeaderItem(LostColumn)->setToolTip(tr("Since it was started. For TCP, what was sent again."));
    table->horizontalHeaderItem(DelayColumn)->setToolTip(tr("One way, or for ICMP there and back"));
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    graph = new Graph(tr("Congestion window of TCP, in packets"), [](double v) { return QString::number(v, 'f', v > 0 && v < 10 ? 1 : 0); });
    graph->setObjectName("windowGraph");
    graph->setToolTip(tr("How many packets may be on the way at the same time. TCP raises this until packets are lost."));
    graph->hide();
    state = new QLabel;
    state->setObjectName("trafficState");
    state->setWordWrap(true);
    auto button = [this](const QString &text, const char *name, const QString &tip, auto method) {
        auto *b = new QPushButton(text);
        b->setObjectName(name);
        b->setToolTip(tip);
        b->setAutoDefault(false);
        connect(b, &QPushButton::clicked, this, method);
        return b;
    };
    addFlow = button(tr("&Send..."), "trafficSend", tr("Add packets to send to another device"), [this] { change(false, Sends); });
    addPort = button(tr("&Listen..."), "trafficListen", tr("Add a port where packets are counted"), [this] { change(false, Listens); });
    addForward = button(tr("&Forward..."), "trafficForward", tr("Send what comes to a port on to another device, like a relay"), [this] { change(false, Forwards); });
    edit = button(tr("&Change..."), "trafficEdit", tr("Change the chosen line"), [this] {
        if (const int row = chosen(); row >= 0)
            change(true, rows[row].kind);
    });
    remove = button(tr("&Remove"), "trafficRemove", tr("Remove the chosen line"), [this] {
        if (const int row = chosen(); row >= 0)
            emit wanted("traffic|remove|" + device + "|" + rows[row].name);
    });
    startAll = button(tr("Start &all"), "trafficStart", tr("Start all traffic in this network"), [this] { emit wanted("traffic|start"); });
    stopAll = button(tr("S&top all"), "trafficStop", tr("Stop all traffic in this network"), [this] { emit wanted("traffic|stop"); });
    auto *row = new QHBoxLayout;
    for (QPushButton *b : {addFlow, addPort, addForward, edit, remove})
        row->addWidget(b);
    row->addStretch();
    row->addWidget(startAll);
    row->addWidget(stopAll);
    auto *note = new QLabel(tr("Changes here last until the network is turned off. To keep them, turn it off and use Edit."));
    note->setWordWrap(true);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(table, 1);
    layout->addWidget(graph, 2);
    layout->addWidget(state);
    layout->addLayout(row);
    layout->addWidget(note);
    connect(table, &QTableWidget::itemSelectionChanged, this, [this] {
        fill();
        draw();
    });
}

void TrafficPanel::display(const NetInfo &now, const QString &name)
{
    if (name != device || !now.running) {
        rows.clear();
        notes.clear();
        clock = 0;
        problem.clear();
    }
    net = now;
    device = name;
    fill();
    draw();
}

int TrafficPanel::chosen() const
{
    const int row = table->selectedItems().isEmpty() ? -1 : table->currentRow();
    return row < rows.size() ? row : -1;
}

void TrafficPanel::complain(const QString &error)
{
    problem = error;
    fill();
}

void TrafficPanel::take(const QStringList &lines, const QString &error)
{
    if (!error.isEmpty()) {
        complain(error);
        return;
    }
    const double time = lines.value(0).section('|', 1).toDouble() / 1e6, seconds = clock > 0 ? time - clock : 0;
    const QList<Row> before = rows;
    clock = time;
    rows.clear();
    notes.clear();
    for (const QString &line : lines) {
        const QStringList f = line.split('|');
        if (f.value(1) != device || f.size() < (f[0] == "listen" ? 8 : f[0] == "forward" ? 10 : f[0] == "send" ? 14 : 1000))
            continue;
        Row r;
        r.name = f[2];
        r.kind = f[0] == "listen" ? Listens : f[0] == "forward" ? Forwards : Sends;
        r.on = r.kind == Listens ? f[3] == "running" : f[5] == "running" || f[5] == "waiting";
        if (r.kind == Forwards) {
            r.words = f[2].split('/') + QStringList{f[3], f[4]};
            r.sent = f[7].toDouble();
            if (!f[9].isEmpty())
                notes[r.name] = f[9];
        } else if (r.kind == Listens) {
            r.words = f[2].split('/');
            if (!f[7].isEmpty())
                r.words.append(f[7]);
            r.packets = f[4].toDouble();
            r.arrived = f[5].toDouble();
        } else {
            r.words = QStringList{f[2], f[3]} + f[4].split(' ');
            r.sent = f[7].toDouble();
            r.packets = f[8] == "-" ? -1 : f[8].toDouble();
            r.arrived = f[9].toDouble();
            r.delay = f[11].toDouble();
            const double all = f[6].toDouble();
            notes[r.name + "/lost"] = f[10] == "-" || all <= 0 ? QString("-") : percentText(100 * f[10].toDouble() / all);
            if (!f[13].isEmpty())
                notes[r.name] = f[13];
            else if (f[5] == "done")
                notes[r.name] = tr("done");
            else if (f[5] == "running" && f.size() > 14) /* what TCP is doing */
                notes[r.name] = f[14];
        }
        for (const Row &old : before) {
            if (old.name != r.name || old.kind != r.kind || seconds <= 0 || !r.on || r.sent < old.sent || r.arrived < old.arrived)
                continue;
            r.sends = (r.sent - old.sent) * 8 / seconds;
            r.arrives = (r.arrived - old.arrived) * 8 / seconds;
            if (r.packets > old.packets)
                r.latency = (r.delay - old.delay) / (r.packets - old.packets) / 1000;
        }
        rows.append(r);
    }
    fill();
    draw();
    if (!graphed.isEmpty())
        emit momentsWanted(graphed, latest);
}

QString TrafficPanel::shown() const
{
    const int row = chosen();
    const auto tcp = [this](int i) { return rows[i].kind == Sends && rows[i].words.value(2) == "tcp"; };
    if (row >= 0 && tcp(row))
        return rows[row].name;
    for (int i = 0; i < rows.size(); i++)
        if (tcp(i))
            return rows[i].name;
    return QString();
}

void TrafficPanel::takeMoments(const QString &name, const QStringList &lines)
{
    if (name != graphed)
        return;
    for (const QString &line : lines) {
        const QStringList f = line.split('|');
        if (f.size() != 5 || f[1].toLongLong() <= latest)
            continue;
        latest = f[1].toLongLong();
        const double at = double(latest) / 1e6, limit = f[3].toDouble();
        window.append({at, f[2].toDouble()});
        threshold.append({at, limit < 0 ? qQNaN() : limit}); /* not known before the first loss */
    }
    while (!window.isEmpty() && window[0].x() < clock - Shown - 5) {
        window.removeFirst();
        threshold.removeFirst();
    }
    draw();
}

void TrafficPanel::draw()
{
    const QString now = shown();
    if (now != graphed) {
        graphed = now;
        window.clear();
        threshold.clear();
        latest = 0;
    }
    graph->setVisible(!graphed.isEmpty());
    if (graphed.isEmpty())
        return;
    const double end = window.isEmpty() ? clock : qMax(clock, window.last().x());
    graph->display({{tr("%1: window").arg(graphed), window}, {tr("%1: slow start ends here").arg(graphed), threshold}}, end, Shown, 0,
                   window.isEmpty() ? tr("Start a TCP stream to see its window here.") : QString());
}

void TrafficPanel::fill()
{
    QStringList said;
    {
        QSignalBlocker block(table);
        table->setRowCount(int(rows.size()));
        for (int i = 0; i < rows.size(); i++) {
            const Row &r = rows[i];
            auto *b = qobject_cast<QPushButton *>(table->cellWidget(i, SwitchColumn));
            if (!b) {
                b = new QPushButton;
                b->setAutoDefault(false);
                connect(b, &QPushButton::clicked, this, [this, b] {
                    emit wanted(QString("traffic|%1|%2|%3").arg(b->property("on").toBool() ? "stop" : "start", device, b->property("name").toString()));
                });
                table->setCellWidget(i, SwitchColumn, b);
            }
            b->setObjectName("switch-" + r.name);
            b->setProperty("name", r.name);
            b->setProperty("on", r.on);
            b->setText(r.on ? tr("Stop") : tr("Start"));
            quint32 address;
            const QString target = r.words.value(r.kind == Forwards ? 2 : 1), to = readAddress(target, &address, nullptr) ? target : deviceTitle(&net, target);
            const QString what = r.kind == Listens ? listenerText(r.words) : r.kind == Forwards ? forwardText(r.words, to) : flowText(readFlow(r.words), to);
            const auto rate = [](double v) { return v < 0 ? QString("-") : rateText(v); };
            const bool counted = r.kind != Sends || r.packets >= 0;
            const QString texts[ColumnCount] = {QString(), what, r.kind == Listens ? QString() : rate(r.sends),
                r.kind == Forwards ? QString() : counted ? rate(r.arrives) : tr("not known"),
                r.kind != Sends ? QString() : notes.value(r.name + "/lost"), r.kind != Sends ? QString() : r.latency < 0 || !counted ? QString("-") : delayText(r.latency),
                sizeText(r.kind == Listens ? r.arrived : r.sent)};
            for (int c = 0; c < ColumnCount; c++) {
                if (!table->item(i, c))
                    table->setItem(i, c, new QTableWidgetItem);
                if (table->item(i, c)->text() != texts[c])
                    table->item(i, c)->setText(texts[c]);
            }
            table->item(i, WhatColumn)->setToolTip(r.name + ": " + r.words.join(' '));
            if (notes.contains(r.name))
                said.append(tr("<b>%1:</b> %2.").arg(what.toHtmlEscaped(), notes[r.name].toHtmlEscaped()));
        }
        table->resizeRowsToContents();
    }
    for (QPushButton *b : {addFlow, addPort, addForward, startAll, stopAll})
        b->setEnabled(net.running);
    edit->setEnabled(net.running && chosen() >= 0);
    remove->setEnabled(net.running && chosen() >= 0);
    state->setText(!problem.isEmpty() ? problem.toHtmlEscaped() : !net.running ? QString() :
                   rows.isEmpty() && clock > 0 ? tr("It sends nothing yet. Press Send, or press Listen to count what others send.") : said.join("<br>"));
}

void TrafficPanel::change(bool old, Kind kind)
{
    const int row = old ? chosen() : -1;
    if (old && row < 0)
        return;
    QStringList words = row >= 0 ? rows[row].words : QStringList(), taken;
    const QString was = row >= 0 ? rows[row].name : QString();
    for (const Row &r : std::as_const(rows))
        if (r.name != was && r.kind == Sends)
            taken.append(r.name);
    QList<FlowTarget> targets;
    bool six = false;
    for (int i = 0; i < net.topology->iface_count; i++)
        six = six || (net.topology->ifaces[i].bits6 && device == QString::fromUtf8(net.topology->devices[net.topology->ifaces[i].device].name));
    for (int d = 0; d < net.topology->device_count; d++)
        if (device == QString::fromUtf8(net.topology->devices[d].name))
            targets = flowTargets(*net.topology, d);
    const QString here = device; /* the window may show another by the time that the form closes */
    if (kind == Listens ? !askListener(this, &words) : kind == Forwards ? !askForward(this, targets, &words) : !askFlow(this, targets, taken, six, &words))
        return;
    const QString name = kind != Sends ? words[0] + "/" + words[1] : words[0];
    problem.clear();
    if (!was.isEmpty() && was != name)
        emit wanted("traffic|remove|" + here + "|" + was);
    emit wanted(QString("traffic|%1|%2|%3").arg(kind == Listens ? "listen" : kind == Forwards ? "forward" : "send", here, words.join('|')));
}
