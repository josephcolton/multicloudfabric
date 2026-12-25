/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/region_table.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QVBoxLayout>

#include "gui/cloud_catalog.h"
#include "gui/egress_panel.h"
#include "gui/link_form.h"

enum { FromColumn, ToColumn, DelayColumn, BandwidthColumn, PriceColumn, TrafficColumn, CostColumn, ColumnCount };

/* One of the settings, such as "5ms" for "delay". */
static QString setting(const RegionWay &way, const QString &name)
{
    for (const QString &s : way.settings)
        if (s.startsWith(name + "="))
            return s.section('=', 1);
    return QString();
}

RegionTable::RegionTable(bool withCounts, QWidget *parent) : QWidget(parent), counts(withCounts)
{
    from = new QComboBox;
    from->setObjectName("wayFrom");
    from->setAccessibleName(tr("From region"));
    table = new QTableWidget(0, ColumnCount);
    table->setObjectName("ways");
    table->setAccessibleName(tr("Between regions"));
    table->setHorizontalHeaderLabels({tr("From"), tr("To"), tr("Delay"), tr("Bandwidth"), tr("Price per GB"), tr("Traffic"), tr("Cost")});
    table->verticalHeader()->hide();
    table->verticalHeader()->setDefaultSectionSize(fontMetrics().height() + 8);
    table->horizontalHeader()->setHighlightSections(false);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    if (counts) /* or else there is little room, and it scrolls */
        table->horizontalHeader()->setSectionResizeMode(ToColumn, QHeaderView::Stretch);
    table->horizontalHeaderItem(DelayColumn)->setToolTip(tr("One way"));
    table->setColumnHidden(TrafficColumn, !counts);
    table->setColumnHidden(CostColumn, !counts);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setMinimumHeight(fontMetrics().height() * 9);
    total = new QLabel;
    total->setObjectName("wayTotal");
    total->setWordWrap(true);
    edit = new QPushButton(tr("C&hange..."));
    edit->setObjectName("wayEdit");
    edit->setToolTip(tr("Change the chosen line"));
    clear = new QPushButton(tr("Count from &0"));
    clear->setObjectName("wayClear");
    clear->setToolTip(tr("Set all costs of this network back to 0, for a new test"));
    clear->setVisible(counts);
    for (QPushButton *b : {edit, clear})
        b->setAutoDefault(false);
    auto *row = new QHBoxLayout;
    row->addWidget(edit);
    row->addStretch();
    row->addWidget(clear);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(from);
    layout->addWidget(table, 1);
    layout->addWidget(total);
    layout->addLayout(row);
    connect(from, &QComboBox::currentIndexChanged, this, &RegionTable::fill);
    connect(table, &QTableWidget::itemSelectionChanged, this, &RegionTable::showButtons);
    connect(table, &QTableWidget::cellDoubleClicked, this, &RegionTable::ask);
    connect(edit, &QPushButton::clicked, this, &RegionTable::ask);
    connect(clear, &QPushButton::clicked, this, &RegionTable::cleared);
}

void RegionTable::complain(const QString &error) { total->setText(error); }

void RegionTable::setUsable(bool on)
{
    usable = on;
    showButtons();
}

void RegionTable::showButtons()
{
    edit->setEnabled(usable && !table->selectedItems().isEmpty());
    clear->setEnabled(usable && !ways.isEmpty());
}

void RegionTable::display(const QList<RegionWay> &now, const QString &money)
{
    ways = now;
    currency = money;
    QStringList names{tr("From all regions")}, shown;
    for (const RegionWay &w : std::as_const(ways))
        if (!names.contains(w.from))
            names.append(w.from);
    for (int i = 0; i < from->count(); i++)
        shown.append(from->itemText(i));
    if (names != shown) {
        const QString chosen = from->currentText();
        QSignalBlocker block(from);
        from->clear();
        from->addItems(names);
        from->setCurrentIndex(qMax(0, from->findText(chosen)));
    }
    from->setVisible(names.size() > 2);
    fill();
}

void RegionTable::fill()
{
    QList<int> shown;
    double sum = 0;
    for (int i = 0; i < ways.size(); i++) {
        sum += ways[i].cost;
        if (from->currentIndex() <= 0 || from->currentText() == ways[i].from)
            shown.append(i);
    }
    {
        QSignalBlocker block(table);
        table->setRowCount(int(shown.size()));
        for (int row = 0; row < shown.size(); row++) {
            const RegionWay &w = ways[shown[row]];
            const bool own = w.from == w.to, out = w.to == "internet";
            const QString delay = setting(w, "delay"), bandwidth = setting(w, "bandwidth");
            const QString texts[ColumnCount] = {w.from, own ? tr("(the same region)") : out ? tr("(the internet)") : w.to,
                own || out ? "-" : w.settings.contains("down") ? tr("cut") : delay.isEmpty() ? tr("none") : delay,
                own || out ? "-" : bandwidth.isEmpty() ? tr("unlimited") : bandwidth,
                w.price < 0 ? tr("free") : QString("%1 %2").arg(QString::number(w.price, 'g', 6), currency),
                w.bytes < 0 ? "-" : sizeText(w.bytes), w.price < 0 ? "-" : moneyText(w.cost, currency)};
            for (int c = 0; c < ColumnCount; c++) {
                if (!table->item(row, c))
                    table->setItem(row, c, new QTableWidgetItem);
                if (table->item(row, c)->text() != texts[c])
                    table->item(row, c)->setText(texts[c]);
            }
            table->item(row, 0)->setData(Qt::UserRole, shown[row]);
            table->item(row, ToColumn)->setToolTip(w.settings.join(' '));
        }
    }
    total->setText(ways.isEmpty() ? tr("Add a region first.") : counts ? tr("<b>In total: %1</b>").arg(moneyText(sum, currency).toHtmlEscaped()) : QString());
    total->setVisible(!total->text().isEmpty());
    showButtons();
}

void RegionTable::ask()
{
    if (!usable || table->selectedItems().isEmpty())
        return;
    /* The window owns the form, as this may be displayed anew or deleted meanwhile. */
    const QPointer<RegionTable> self(this);
    RegionWay way = ways[table->item(table->currentRow(), 0)->data(Qt::UserRole).toInt()], back;
    for (const RegionWay &w : std::as_const(ways))
        if (w.from == way.to && w.to == way.from && way.from != way.to)
            back = w;
    const bool path = !back.from.isEmpty();
    QDialog d(window());
    d.setObjectName("wayForm");
    d.setWindowTitle(way.to == "internet" ? tr("%1 to the internet").arg(way.from) : path ? tr("%1 to %2").arg(way.from, way.to) : tr("Inside %1").arg(way.from));
    auto *layout = new QVBoxLayout(&d);
    LinkForm *form = nullptr;
    if (path) {
        mcf_link_settings s{};
        for (const QString &word : std::as_const(way.settings))
            mcf_settings_apply(&s, word.toUtf8().constData());
        form = new LinkForm;
        form->display(s);
        layout->addWidget(form);
    }
    auto *price = new QDoubleSpinBox;
    price->setObjectName("wayPrice");
    price->setDecimals(4);
    price->setRange(0, 1000000);
    price->setSingleStep(0.01);
    price->setSpecialValueText(tr("free"));
    price->setSuffix(tr(" %1 per GB").arg(currency));
    price->setValue(qMax(0.0, way.price));
    auto *more = new QFormLayout;
    more->addRow(tr("&Egress price:"), price);
    layout->addLayout(more);
    auto *both = new QCheckBox(tr("The same delay and limits on the way &back"));
    both->setObjectName("wayBoth");
    both->setToolTip(tr("The price is only for this direction, because the other cloud sets its own"));
    both->setChecked(way.settings == back.settings);
    both->setVisible(path);
    layout->addWidget(both);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setObjectName("wayOk");
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    if (d.exec() != QDialog::Accepted || !self)
        return;
    if (form)
        way.settings = tidySettings(form->settings());
    way.price = price->value() > 0 || way.price >= 0 ? price->value() : -1;
    if (path && both->isChecked())
        back.settings = way.settings;
    else
        back = RegionWay();
    emit changed(way, back);
}
