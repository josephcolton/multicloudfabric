/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/egress_panel.h"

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

enum { FromColumn, ToColumn, PriceColumn, TrafficColumn, CostColumn, ColumnCount };

QString moneyText(double amount, const QString &currency)
{
    /* Small tests cost far less than a cent. */
    return QString("%1 %2").arg(QString::number(amount, 'f', amount > 0 && amount < 0.01 ? 6 : amount < 1 ? 4 : 2), currency);
}

QString targetText(const QString &to, const QList<FlowTarget> &targets)
{
    if (to == "default")
        return EgressPanel::tr("Everywhere else");
    for (const FlowTarget &t : targets)
        if (t.name == to)
            return t.text;
    return to;
}

EgressPanel::EgressPanel(bool withCounts, QWidget *parent) : QWidget(parent), counts(withCounts)
{
    table = new QTableWidget(0, ColumnCount);
    table->setObjectName("egressTable");
    table->setAccessibleName(tr("Egress costs"));
    table->setHorizontalHeaderLabels({tr("Leaves at"), tr("Goes to"), tr("Price per GB"), tr("Traffic"), tr("Cost")});
    table->verticalHeader()->hide();
    table->verticalHeader()->setDefaultSectionSize(fontMetrics().height() + 8);
    table->horizontalHeader()->setHighlightSections(false);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(ToColumn, QHeaderView::Stretch);
    table->setColumnHidden(TrafficColumn, !counts);
    table->setColumnHidden(CostColumn, !counts);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setMinimumHeight(fontMetrics().height() * 7);
    total = new QLabel;
    total->setObjectName("egressTotal");
    total->setWordWrap(true);
    auto button = [this](const QString &text, const char *name, const QString &tip, auto method) {
        auto *b = new QPushButton(text);
        b->setObjectName(name);
        b->setToolTip(tip);
        b->setAutoDefault(false);
        connect(b, &QPushButton::clicked, this, method);
        return b;
    };
    add = button(tr("&Add..."), "egressAdd", tr("Set a price for another destination"), [this] { ask(false); });
    edit = button(tr("C&hange..."), "egressEdit", tr("Change the chosen line"), [this] { ask(true); });
    remove = button(tr("Re&move"), "egressRemove", tr("Remove the chosen line"), [this] {
        if (const int row = chosen(); row >= 0)
            emit removed(rules[row].from, rules[row].to);
    });
    clear = button(tr("Count from &0"), "egressClear", tr("Set all costs of this network back to 0, for a new test"), [this] { emit cleared(); });
    clear->setVisible(counts);
    auto *row = new QHBoxLayout;
    for (QPushButton *b : {add, edit, remove})
        row->addWidget(b);
    row->addStretch();
    row->addWidget(clear);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(table, 1);
    layout->addWidget(total);
    layout->addLayout(row);
    connect(table, &QTableWidget::itemSelectionChanged, this, &EgressPanel::showButtons);
    connect(table, &QTableWidget::cellDoubleClicked, this, [this] { ask(true); });
}

int EgressPanel::chosen() const
{
    const int row = table->selectedItems().isEmpty() ? -1 : table->currentRow();
    return row < rules.size() ? row : -1;
}

void EgressPanel::showButtons()
{
    add->setEnabled(usable && !sources.isEmpty());
    edit->setEnabled(usable && chosen() >= 0);
    remove->setEnabled(usable && chosen() >= 0);
    clear->setEnabled(usable && !rules.isEmpty());
}

void EgressPanel::setUsable(bool on)
{
    usable = on;
    showButtons();
}

void EgressPanel::complain(const QString &error) { total->setText(error); }

void EgressPanel::display(const QList<EgressSource> &from, const QList<EgressRule> &now, const QString &money)
{
    sources = from;
    rules = now;
    currency = money;
    double sum = 0;
    {
        QSignalBlocker block(table);
        table->setRowCount(int(rules.size()));
        for (int i = 0; i < rules.size(); i++) {
            const EgressRule &r = rules[i];
            EgressSource source{r.from, r.from, {}};
            for (const EgressSource &s : std::as_const(sources))
                if (s.name == r.from)
                    source = s;
            const QString texts[ColumnCount] = {source.text, targetText(r.to, source.targets), QString("%1 %2").arg(QString::number(r.price, 'g', 10), currency),
                                                r.bytes < 0 ? QString("-") : sizeText(r.bytes), moneyText(r.cost, currency)};
            sum += r.cost;
            for (int c = 0; c < ColumnCount; c++) {
                if (!table->item(i, c))
                    table->setItem(i, c, new QTableWidgetItem);
                if (table->item(i, c)->text() != texts[c])
                    table->item(i, c)->setText(texts[c]);
            }
            table->item(i, FromColumn)->setToolTip(r.from);
        }
    }
    total->setText(sources.isEmpty() ? tr("Nothing here can have egress costs. A switch has none, so set them at the other end of its links.") :
                   rules.isEmpty() ? tr("No costs yet: all traffic is free. Press Add to set a price for what leaves here.") :
                   counts ? tr("<b>In total: %1</b>").arg(moneyText(sum, currency).toHtmlEscaped()) :
                            tr("The first line that fits counts. What fits none is free."));
    showButtons();
}

void EgressPanel::ask(bool old)
{
    const int row = old ? chosen() : -1;
    if (!usable || sources.isEmpty() || (old && row < 0))
        return;
    const EgressRule was = row >= 0 ? rules[row] : EgressRule();
    /* The window owns the form, and it works with copies, as this may be displayed anew or deleted meanwhile. */
    const QPointer<EgressPanel> self(this);
    const QList<EgressSource> sources = this->sources;
    const QList<EgressRule> rules = this->rules;
    QDialog d(window());
    d.setObjectName("egressForm");
    d.setWindowTitle(tr("Egress cost"));
    auto *from = new QComboBox;
    from->setObjectName("egressFrom");
    for (const EgressSource &s : std::as_const(sources))
        from->addItem(s.text, s.name);
    from->setCurrentIndex(qMax(0, from->findData(was.from)));
    from->setEnabled(!old && from->count() > 1);
    auto *to = new QComboBox;
    to->setObjectName("egressTo");
    to->setEditable(true);
    to->setInsertPolicy(QComboBox::NoInsert);
    to->setToolTip(tr("A device, with all its addresses, or an address, or a subnet such as 10.0.2.0/24. "
                       "A subnet is only for IPv4 or IPv6, so a network with both needs two prices."));
    const auto fill = [&] {
        to->clear();
        for (const EgressSource &s : std::as_const(sources)) {
            if (s.name != from->currentData().toString())
                continue;
            for (const FlowTarget &t : s.targets)
                to->addItem(t.icon, t.text, t.name);
        }
        to->addItem(targetText("default", {}), "default");
    };
    fill();
    connect(from, &QComboBox::currentIndexChanged, &d, fill);
    if (old) {
        const int i = to->findData(was.to);
        to->setCurrentIndex(i);
        if (i < 0)
            to->setEditText(was.to);
    }
    auto *price = new QDoubleSpinBox;
    price->setObjectName("egressPrice");
    price->setDecimals(4);
    price->setRange(0, 1000000);
    price->setSingleStep(0.01);
    price->setValue(old ? was.price : 0.09);
    price->setSuffix(tr(" %1 per GB").arg(currency));
    auto *wrong = new QLabel;
    wrong->setObjectName("egressWrong");
    wrong->setWordWrap(true);
    wrong->setStyleSheet("background: #fff3cd; color: #4d3800; padding: 4px;");
    wrong->hide();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setObjectName("egressOk");
    auto *form = new QFormLayout(&d);
    form->addRow(tr("&Leaves at:"), from);
    form->addRow(tr("&Goes to:"), to);
    form->addRow(tr("&Price:"), price);
    form->addRow(wrong);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    QString target;
    connect(buttons, &QDialogButtonBox::accepted, &d, [&] {
        const int i = to->findText(to->currentText());
        target = i >= 0 ? to->itemData(i).toString() : to->currentText().trimmed();
        quint32 network, mask;
        mcf_ip6 network6;
        int bits;
        QString why;
        if (i < 0 && !mcf_read_subnet(target.toUtf8().constData(), &network, &mask) &&
            !mcf_read_subnet6(target.toUtf8().constData(), &network6, &bits))
            why = tr("Choose a device, or write an address like 10.0.2.10 or a subnet like 10.0.2.0/24.");
        for (const EgressRule &r : std::as_const(rules))
            if (r.from == from->currentData().toString() && r.to == target && !(old && r.to == was.to))
                why = tr("There is already a price for this destination. Change that one.");
        wrong->setText(why);
        wrong->setVisible(!why.isEmpty());
        if (why.isEmpty())
            d.accept();
    });
    if (d.exec() == QDialog::Accepted && self)
        emit changed(from->currentData().toString(), was.to, target, QString::number(price->value(), 'g', 10));
}
