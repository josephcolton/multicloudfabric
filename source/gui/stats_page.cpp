/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/stats_page.h"

#include <cmath>

#include <QComboBox>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QtConcurrent>

#include "gui/graph.h"

enum { ReadMs = 1000, Keep = 3600 /* samples */ };
enum { LinkColumn, TrafficColumn, UsedColumn, DelayColumn, LostColumn, ColumnCount };

static void keepLine(void *context, char *line)
{
    static_cast<QStringList *>(context)->append(QString::fromUtf8(line));
}

static QString number(double v)
{
    return v > 0 && v < 0.05 ? QString("<0.1") : QString::number(v, 'f', v > 0 && v < 9.95 ? 1 : 0);
}

static QString rateText(double bps)
{
    return bps >= 999.5e6 ? StatsPage::tr("%1 Gbps").arg(number(bps / 1e9)) : bps >= 999.5e3 ? StatsPage::tr("%1 Mbps").arg(number(bps / 1e6)) :
           bps >= 999.5 ? StatsPage::tr("%1 kbps").arg(number(bps / 1e3)) : StatsPage::tr("%1 bps").arg(qRound(bps));
}

static QString percentText(double v) { return StatsPage::tr("%1%").arg(number(v)); }
static QString delayText(double v) { return StatsPage::tr("%1 ms").arg(number(v)); }
static QString countText(double v) { return number(v); }

StatsPage::StatsPage(const mcf_vm_manager &m, QWidget *parent) : QWidget(parent), manager(m)
{
    network = new QComboBox;
    network->setObjectName("statsNetwork");
    network->setAccessibleName(tr("Network"));
    network->setMinimumWidth(180);
    range = new QComboBox;
    range->setObjectName("statsRange");
    range->setAccessibleName(tr("Time shown"));
    range->addItem(tr("Last minute"), 60);
    range->addItem(tr("Last 5 minutes"), 300);
    range->addItem(tr("Last hour"), 3600);
    pause = new QPushButton(tr("&Pause"));
    pause->setObjectName("statsPause");
    pause->setCheckable(true);
    pause->setToolTip(tr("Stop measuring, to look at the graphs"));
    change = new QPushButton(tr("&Link settings..."));
    change->setObjectName("statsChange");
    change->setToolTip(tr("Change the chosen link, or record its traffic"));
    state = new QLabel;
    state->setObjectName("statsState");
    state->setWordWrap(true);

    table = new QTableWidget(0, ColumnCount);
    table->setObjectName("statsLinks");
    table->setAccessibleName(tr("Links"));
    table->setHorizontalHeaderLabels({tr("Link"), tr("Traffic"), tr("Saturation"), tr("Latency"), tr("Lost frames per second")});
    table->horizontalHeader()->setToolTip(tr("Of the busier or slower direction"));
    table->verticalHeader()->hide();
    table->verticalHeader()->setDefaultSectionSize(fontMetrics().height() + 8);
    table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(LinkColumn, QHeaderView::Stretch);
    table->horizontalHeader()->setMinimumSectionSize(100);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setShowGrid(false);
    table->setMinimumHeight(110);

    traffic = new Graph(tr("Traffic"), rateText);
    traffic->setObjectName("statsTraffic");
    used = new Graph(tr("Saturation: how much of the bandwidth is used"), percentText, 100);
    delay = new Graph(tr("Latency: time on the link, one way"), delayText);
    delay->setToolTip(tr("The link's delay, and the time that frames wait for their turn when it is full"));
    lost = new Graph(tr("Lost frames per second"), countText);
    lost->setToolTip(tr("Lost on purpose, or dropped because the link was full, unplugged, or takes only smaller ones"));

    auto *head = new QHBoxLayout;
    head->addWidget(new QLabel(tr("Network:")));
    head->addWidget(network);
    head->addWidget(range);
    head->addWidget(pause);
    head->addWidget(change);
    head->addStretch();
    auto *graphs = new QGridLayout;
    graphs->setSpacing(8);
    graphs->addWidget(traffic, 0, 0);
    graphs->addWidget(used, 0, 1);
    graphs->addWidget(delay, 1, 0);
    graphs->addWidget(lost, 1, 1);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 6, 0, 0);
    layout->addLayout(head);
    layout->addWidget(state);
    layout->addWidget(table, 1);
    layout->addLayout(graphs, 4);

    connect(network, &QComboBox::activated, this, [this] { emit networkChosen(network->currentText()); });
    connect(network, &QComboBox::currentIndexChanged, this, [this] {
        asked++; /* the answer from the one before comes too late */
        reading = false;
        showAll();
        read();
    });
    connect(range, &QComboBox::currentIndexChanged, this, &StatsPage::showGraphs);
    connect(table, &QTableWidget::itemSelectionChanged, this, &StatsPage::showGraphs);
    const auto open = [this] {
        const Link *l = selected();
        if (l && !l->path)
            emit linkWanted(l->ends[0]);
    };
    connect(change, &QPushButton::clicked, this, open);
    connect(table, &QTableWidget::cellDoubleClicked, this, open);
    connect(pause, &QPushButton::toggled, this, [this](bool on) {
        pause->setText(on ? tr("&Continue") : tr("&Pause"));
        showAll();
        read();
    });
    connect(&timer, &QTimer::timeout, this, &StatsPage::read);
    timer.setTimerType(Qt::PreciseTimer);
    showAll();
}

void StatsPage::setManager(const mcf_vm_manager &m)
{
    manager = m;
    links.clear();
    clocks.clear();
    asked++;
    reading = false;
}

const NetInfo *StatsPage::current() const
{
    for (const NetInfo &net : networks)
        if (net.id == network->currentText())
            return &net;
    return nullptr;
}

void StatsPage::display(const QList<NetInfo> &now)
{
    networks = now;
    QStringList names, shown;
    for (const NetInfo &net : now)
        names.append(net.id);
    for (int i = 0; i < network->count(); i++)
        shown.append(network->itemText(i));
    if (names != shown) {
        const QString chosen = network->currentText();
        {
            QSignalBlocker block(network);
            network->clear();
            network->addItems(names);
            network->setCurrentIndex(qMax(0, int(names.indexOf(chosen))));
        }
        links.removeIf([&names](const auto &entry) { return !names.contains(entry.key()); });
        if (network->currentText() != chosen)
            asked++, reading = false;
    }
    showAll();
}

void StatsPage::choose(const QString &id)
{
    network->setCurrentIndex(network->findText(id));
}

void StatsPage::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (!timer.isActive())
        timer.start(ReadMs);
    showAll();
    read();
}

void StatsPage::read()
{
    const NetInfo *net = current();
    if (reading || !timer.isActive() || pause->isChecked() || !net || !net->running)
        return;
    reading = true;
    auto *watcher = new QFutureWatcher<QStringList>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, name = net->id, id = ++asked] {
        watcher->deleteLater();
        if (id != asked)
            return;
        reading = false;
        take(name, watcher->result());
        showAll();
    });
    watcher->setFuture(QtConcurrent::run([m = manager, id = net->id]() mutable {
        QStringList lines;
        if (!mcf_lab_request(&m, id.toUtf8().constData(), "links", keepLine, &lines))
            lines.clear();
        return lines;
    }));
}

/* Works out what happened since the counts before. */
void StatsPage::take(const QString &name, const QStringList &lines)
{
    if (lines.isEmpty() || !lines[0].startsWith("clock|"))
        return;
    const double time = lines[0].section('|', 1).toDouble() / 1e6;
    QList<Link> &all = links[name];
    QList<Link> now;
    for (const QString &line : lines) {
        const QStringList f = line.split('|');
        if (f.size() < 10 || (f[0] != "link" && f[0] != "path"))
            continue;
        const bool path = f[0] == "path";
        int i = 0, k = 0;
        while (i < now.size() && !(now[i].path == path && now[i].ends[0] == f[2] && now[i].ends[1] == f[1]))
            i++;
        if (i < now.size()) {
            k = 1; /* the way back of one that is already there */
        } else {
            Link l;
            l.path = path;
            l.ends[0] = f[1];
            l.ends[1] = f[2];
            for (Link &old : all)
                if (old.path == path && old.ends[0] == f[1] && old.ends[1] == f[2])
                    l = std::move(old);
            Sample s{time, {NAN, NAN}, {NAN, NAN}, {NAN, NAN}, {NAN, NAN}};
            l.samples.append(s);
            if (l.samples.size() > Keep)
                l.samples.removeFirst();
            now.append(l);
        }
        Link &l = now[i];
        Counts c{f[4].toULongLong(), f[5].toULongLong() + f[6].toULongLong(), f[7].toULongLong(), f[8].toULongLong()}, was = l.last[k];
        const double seconds = time - l.time;
        l.limit[k] = f[9].toDouble();
        l.last[k] = c;
        /* Not at first, nor when it was started again and counts from 0. */
        if (l.time > 0 && seconds > 0 && c.passed >= was.passed && c.bytes >= was.bytes && c.lost >= was.lost && c.delayed >= was.delayed) {
            Sample &s = l.samples.last();
            s.bps[k] = float(double(c.bytes - was.bytes) * 8 / seconds);
            if (l.limit[k] > 0) /* a burst may pass at the edge of a second */
                s.used[k] = float(qMin(100.0, 100 * double(s.bps[k]) / l.limit[k]));
            if (c.passed > was.passed)
                s.delay[k] = float(double(c.delayed - was.delayed) / double(c.passed - was.passed) / 1000);
            s.lost[k] = float(double(c.lost - was.lost) / seconds);
        }
        if (k == 1)
            l.time = time;
    }
    all = now;
    clocks[name] = time;
}

const StatsPage::Link *StatsPage::selected() const
{
    const auto all = links.constFind(network->currentText());
    const int row = table->currentRow();
    return all != links.constEnd() && row >= 0 && row < all->size() ? &(*all)[row] : nullptr;
}

QString StatsPage::deviceTitle(const QString &end) const
{
    const NetInfo *net = current();
    const QString name = end.section('.', 0, 0);
    for (int d = 0; net && net->topology && d < net->topology->device_count; d++)
        if (name == QString::fromUtf8(net->topology->devices[d].name) && net->topology->devices[d].label[0])
            return QString::fromUtf8(net->topology->devices[d].label);
    return name;
}

void StatsPage::showAll()
{
    const NetInfo *net = current();
    const QList<Link> all = net ? links.value(net->id) : QList<Link>();
    state->setText(!net ? tr("There are no networks yet.") :
                   !net->running ? tr("The network is off. Press Start to turn it on.") :
                   pause->isChecked() ? tr("Paused. Nothing is measured now.") :
                   all.isEmpty() ? tr("Measuring...") :
                   tr("Measured once a second, also while you use the other tabs. Choose a link to see its graphs."));
    if (!isVisible())
        return;
    {
        QSignalBlocker block(table);
        const int row = qMax(0, table->currentRow());
        table->setRowCount(int(all.size()));
        for (int i = 0; i < all.size(); i++) {
            const Link &l = all[i];
            const Sample &s = l.samples.last();
            const auto most = [](const float v[2]) { return std::fmax(double(v[0]), double(v[1])); }; /* the one that is not NaN */
            const auto write = [&](const float v[2], QString (*text)(double)) { return std::isnan(most(v)) ? QString("-") : text(most(v)); };
            QString title = tr("%1 to %2");
            title = title.arg(deviceTitle(l.ends[0]), deviceTitle(l.ends[1]));
            for (int k = 0; k < all.size(); k++) /* another link between the same two */
                if (k != i && !l.path && l.ends[0].section('.', 0, 0) == all[k].ends[0].section('.', 0, 0) &&
                    l.ends[1].section('.', 0, 0) == all[k].ends[1].section('.', 0, 0)) {
                    title += QString(" (%1)").arg(l.ends[0]);
                    break;
                }
            const QString texts[ColumnCount] = {title, write(s.bps, rateText),
                l.limit[0] > 0 || l.limit[1] > 0 ? write(s.used, percentText) : tr("no limit"), write(s.delay, delayText), write(s.lost, countText)};
            for (int c = 0; c < ColumnCount; c++) {
                if (!table->item(i, c))
                    table->setItem(i, c, new QTableWidgetItem);
                if (table->item(i, c)->text() != texts[c])
                    table->item(i, c)->setText(texts[c]);
            }
        }
        if (!all.isEmpty() && (table->currentRow() < 0 || table->selectedItems().isEmpty()))
            table->selectRow(qMin(row, int(all.size()) - 1));
    }
    showGraphs();
}

void StatsPage::showGraphs()
{
    const Link *l = selected();
    change->setEnabled(l && !l->path && current() && current()->running);
    if (!isVisible())
        return;
    const double span = range->currentData().toDouble(), end = l ? clocks.value(network->currentText()) : 0;
    QList<Graph::Line> lines[4];
    for (int k = 0; l && k < 2; k++) {
        const QString name = QString::fromUtf8("%1 \u2192 %2").arg(deviceTitle(l->ends[k]), deviceTitle(l->ends[!k]));
        for (auto &all : lines)
            all.append({name, {}});
        for (const Sample &s : l->samples) {
            if (s.time < end - span)
                continue;
            const float values[4] = {s.bps[k], s.used[k], s.delay[k], s.lost[k]};
            for (int i = 0; i < 4; i++)
                lines[i][k].points.append({s.time, double(values[i])});
        }
    }
    const QString none = l ? QString() : tr("Nothing measured yet");
    const bool limited = l && (l->limit[0] > 0 || l->limit[1] > 0);
    traffic->display(lines[0], end, span, l && l->limit[0] == l->limit[1] ? l->limit[0] : 0, none);
    used->display(lines[1], end, span, 0, !l || limited ? none : tr("This link has no bandwidth limit, so it cannot be full."));
    delay->display(lines[2], end, span, 0, none);
    lost->display(lines[3], end, span, 0, none);
}
