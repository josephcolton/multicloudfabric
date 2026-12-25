/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/stats_page.h"

#include <cmath>

#include <QComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QVBoxLayout>

#include "gui/egress_panel.h"
#include "gui/link_graphs.h"

enum { LinkColumn, TrafficColumn, UsedColumn, DelayColumn, LostColumn, CostColumn, ColumnCount };

StatsPage::StatsPage(LinkStats *s, QWidget *parent) : QWidget(parent), stats(s)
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
    costs = new QPushButton(tr("&Egress costs..."));
    costs->setObjectName("statsCosts");
    costs->setToolTip(tr("What all traffic of this network cost so far, and the prices"));
    state = new QLabel;
    state->setObjectName("statsState");
    state->setWordWrap(true);

    table = new QTableWidget(0, ColumnCount);
    table->setObjectName("statsLinks");
    table->setAccessibleName(tr("Links"));
    table->setHorizontalHeaderLabels({tr("Link"), tr("Traffic"), tr("Saturation"), tr("Latency"), tr("Lost per second"), tr("Egress cost")});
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

    auto *head = new QHBoxLayout;
    head->addWidget(new QLabel(tr("Network:")));
    head->addWidget(network);
    head->addWidget(range);
    head->addWidget(pause);
    head->addWidget(change);
    head->addWidget(costs);
    head->addStretch();
    graphs = new LinkGraphs(2);
    graphs->setObjectName("statsGraphs");
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 6, 0, 0);
    layout->addLayout(head);
    layout->addWidget(state);
    layout->addWidget(table, 1);
    layout->addWidget(graphs, 4);

    connect(network, &QComboBox::activated, this, [this] { emit networkChosen(network->currentText()); });
    connect(network, &QComboBox::currentIndexChanged, this, [this] {
        if (isVisible())
            stats->start(network->currentText());
        showAll();
    });
    connect(range, &QComboBox::currentIndexChanged, this, &StatsPage::showGraphs);
    connect(table, &QTableWidget::itemSelectionChanged, this, &StatsPage::showGraphs);
    const auto open = [this] {
        const LinkStats::Link l = stats->links(network->currentText()).value(selected());
        if (!l.path && !l.ends[0].isEmpty())
            emit linkWanted(l.ends[0]);
    };
    connect(change, &QPushButton::clicked, this, open);
    connect(table, &QTableWidget::cellDoubleClicked, this, open);
    connect(costs, &QPushButton::clicked, this, &StatsPage::costsWanted);
    connect(pause, &QPushButton::toggled, stats, &LinkStats::pause);
    connect(stats, &LinkStats::changed, this, &StatsPage::showAll);
    showAll();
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
        if (isVisible())
            stats->start(network->currentText());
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
    stats->start(network->currentText());
    showAll();
}

int StatsPage::selected() const
{
    return table->selectedItems().isEmpty() ? -1 : table->currentRow();
}

void StatsPage::showAll()
{
    pause->setChecked(stats->paused()); /* the window of a link can pause it too */
    pause->setText(stats->paused() ? tr("&Continue") : tr("&Pause"));
    const NetInfo *net = current();
    const QList<LinkStats::Link> all = stats->links(network->currentText());
    const QString currency = net && net->topology ? QString::fromUtf8(net->topology->currency) : QString();
    costs->setEnabled(net && net->running);
    state->setText(!net ? tr("There are no networks yet.") :
                   !net->running ? tr("The network is off. Press Start to turn it on.") :
                   stats->paused() ? tr("Paused. Nothing is measured now.") :
                   all.isEmpty() ? tr("Measuring...") :
                   tr("Measured once a second, also while you use the other tabs. Choose a link to see its graphs."));
    if (!isVisible())
        return;
    {
        QSignalBlocker block(table);
        const int row = qMax(0, table->currentRow());
        table->setRowCount(int(all.size()));
        for (int i = 0; i < all.size(); i++) {
            const LinkStats::Link &l = all[i];
            const LinkStats::Sample &s = l.samples.last();
            const auto most = [](const float v[2]) { return std::fmax(double(v[0]), double(v[1])); }; /* the one that is not NaN */
            const auto write = [&](const float v[2], QString (*text)(double)) { return std::isnan(most(v)) ? QString("-") : text(most(v)); };
            QString title = tr("%1 to %2");
            title = title.arg(deviceTitle(net, l.ends[0]), deviceTitle(net, l.ends[1]));
            for (int k = 0; k < all.size(); k++) /* another link between the same two */
                if (k != i && !l.path && l.ends[0].section('.', 0, 0) == all[k].ends[0].section('.', 0, 0) &&
                    l.ends[1].section('.', 0, 0) == all[k].ends[1].section('.', 0, 0)) {
                    title += QString(" (%1)").arg(l.ends[0]);
                    break;
                }
            const QString texts[ColumnCount] = {title, write(s.bps, rateText),
                l.limit[0] > 0 || l.limit[1] > 0 ? write(s.used, percentText) : tr("no limit"), write(s.delay, delayText), write(s.lost, countText),
                l.cost[0] < 0 && l.cost[1] < 0 ? QString("-") : moneyText(qMax(0.0, l.cost[0]) + qMax(0.0, l.cost[1]), currency)};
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
    const NetInfo *net = current();
    const QList<LinkStats::Link> all = stats->links(network->currentText());
    const int row = selected();
    const LinkStats::Link *l = row >= 0 && row < all.size() ? &all[row] : nullptr;
    change->setEnabled(l && !l->path && net && net->running);
    if (isVisible())
        graphs->display(net, l, stats->clock(network->currentText()), range->currentData().toDouble(), tr("Nothing measured yet"));
}
