/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/firewall_panel.h"

#include <algorithm>

#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include "gui/route_form.h"

static const char *const verdicts[] = {"allow", "block", "reject"};
static const struct { const char *service, *name; } known[] = {
    {"any", QT_TRANSLATE_NOOP("Firewall", "Everything")}, {"icmp", QT_TRANSLATE_NOOP("Firewall", "Ping (ICMP)")},
    {"tcp/80", QT_TRANSLATE_NOOP("Firewall", "Web (TCP 80)")}, {"tcp/443", QT_TRANSLATE_NOOP("Firewall", "Secure web (TCP 443)")},
    {"tcp/22", QT_TRANSLATE_NOOP("Firewall", "SSH (TCP 22)")}, {"udp/53", QT_TRANSLATE_NOOP("Firewall", "DNS (UDP 53)")},
    {"tcp", QT_TRANSLATE_NOOP("Firewall", "All TCP")}, {"udp", QT_TRANSLATE_NOOP("Firewall", "All UDP")}};

QList<FlowTarget> firewallPlaces(const mcf_topology &t)
{
    return QList<FlowTarget>{{QObject::tr("Anyone"), "any", {}}, {QObject::tr("Internet"), "internet", {}}} + networkChoices(t) + networkChoices(t, true) + flowTargets(t, -1);
}

/* What a rule about these leaves out, where a network has addresses of both kinds. */
static QString onlyText(const mcf_topology &t, const QString &from, const QString &to)
{
    const bool both = std::any_of(t.ifaces, t.ifaces + t.iface_count, [](const mcf_iface &x) { return x.bits6 != 0; });
    for (const QString &side : {from, to}) {
        uint32_t network, mask;
        mcf_ip6 network6;
        int bits;
        const QByteArray name = side.toUtf8();
        const bool six = mcf_read_subnet6(name.constData(), &network6, &bits);
        if (!both || (!six && !mcf_read_subnet(name.constData(), &network, &mask)))
            continue;
        const QString other = otherNetwork(t, side), only = six ? QObject::tr("This rule is only for IPv6.") : QObject::tr("This rule is only for IPv4.");
        return other.isEmpty() ? only : only + ' ' + (six ? QObject::tr("For IPv4, add one with %1.") : QObject::tr("For IPv6, add one with %1.")).arg(other);
    }
    return {};
}

QString verdictText(const QString &verdict)
{
    return verdict == "allow" ? QObject::tr("Allow") : verdict == "block" ? QObject::tr("Block") : QObject::tr("Block and tell the sender");
}

QString serviceText(const QString &service)
{
    for (const auto &k : known)
        if (service == k.service)
            return QCoreApplication::translate("Firewall", k.name);
    const QString ports = service.section('/', 1);
    return (ports.contains('-') ? QObject::tr("%1 ports %2") : QObject::tr("%1 port %2")).arg(service.section('/', 0, 0).toUpper(), ports);
}

/* Green lets through, and red with a bar does not. */
static QIcon light(bool allow)
{
    QPixmap p(16, 16);
    p.fill(Qt::transparent);
    QPainter painter(&p);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(allow ? QColor("#2e9e4f") : QColor("#c62828"));
    painter.drawEllipse(2, 2, 12, 12);
    painter.setBrush(Qt::white);
    if (!allow)
        painter.drawRect(4, 7, 8, 2);
    return p;
}

static QString placeText(const QString &name, const QList<FlowTarget> &places)
{
    for (const FlowTarget &p : places)
        if (p.name == name)
            return p.text;
    return name;
}

static QString value(const QComboBox *box)
{
    const int i = box->findText(box->currentText());
    return i >= 0 ? box->itemData(i).toString() : box->currentText().trimmed();
}

static QComboBox *chooser(const char *name, const QString &chosen, const QString &shown, const QString &tip, const QList<FlowTarget> &choices)
{
    auto *box = new QComboBox;
    box->setObjectName(name);
    box->setEditable(true);
    box->setInsertPolicy(QComboBox::NoInsert);
    box->setMinimumWidth(320);
    box->setToolTip(tip);
    for (const FlowTarget &c : choices)
        box->addItem(c.icon, c.text, c.name);
    const int i = box->findData(chosen);
    box->setCurrentIndex(i);
    if (i < 0)
        box->setEditText(shown);
    return box;
}

bool askRule(QWidget *parent, const mcf_topology &t, const QList<FlowTarget> &places, QStringList *words)
{
    const bool fresh = words->size() != 4;
    const QStringList was = fresh ? QStringList{"allow", "any", "any", "any"} : *words;
    QDialog d(parent);
    d.setObjectName("ruleForm");
    d.setWindowTitle(fresh ? QObject::tr("Add a rule") : QObject::tr("Change the rule"));
    auto *action = new QComboBox;
    action->setObjectName("ruleAction");
    for (const char *v : verdicts)
        action->addItem(light(!strcmp(v, "allow")), verdictText(v), v);
    action->setCurrentIndex(qMax(0, action->findData(was[0])));
    const QString tip = QObject::tr("Choose one, or write an address like 10.0.2.10 or fd00:2::10, or a network like 10.0.2.0/24 or fd00:2::/64");
    auto *from = chooser("ruleFrom", was[1], was[1], tip, places), *to = chooser("ruleTo", was[2], was[2], tip, places);
    QList<FlowTarget> services;
    for (const auto &k : known)
        services.append(FlowTarget{serviceText(k.service), k.service, QIcon()});
    auto *what = chooser("ruleWhat", was[3], was[3], QObject::tr("Choose one, or write a port like tcp/8080, or ports like udp/5000-5010"), services);
    auto *wrong = new QLabel;
    wrong->setObjectName("ruleWrong");
    wrong->setWordWrap(true);
    wrong->setStyleSheet("background: #fff3cd; color: #4d3800; padding: 4px;");
    wrong->hide();
    auto *only = new QLabel;
    only->setObjectName("ruleOnly");
    only->setWordWrap(true);
    const auto showOnly = [&] {
        only->setText(onlyText(t, value(from), value(to)));
        only->setVisible(!only->text().isEmpty());
    };
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setObjectName("ruleOk");
    auto *form = new QFormLayout(&d);
    form->addRow(QObject::tr("&Action:"), action);
    form->addRow(QObject::tr("&From:"), from);
    form->addRow(QObject::tr("&To:"), to);
    form->addRow(QObject::tr("&What:"), what);
    form->addRow(new QLabel(QObject::tr("Another port: write it like tcp/8080. Answers always come back.")));
    form->addRow(only);
    form->addRow(wrong);
    form->addRow(buttons);
    showOnly();
    for (const QComboBox *box : {from, to})
        QObject::connect(box, &QComboBox::currentTextChanged, &d, showOnly);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    QStringList now;
    QObject::connect(buttons, &QDialogButtonBox::accepted, &d, [&] {
        now = {action->currentData().toString(), value(from), value(to), value(what).toLower()};
        QList<QByteArray> bytes;
        for (const QString &word : std::as_const(now))
            bytes.append(word.toUtf8());
        char *field[] = {bytes[0].data(), bytes[1].data(), bytes[2].data(), bytes[3].data()};
        mcf_rule r;
        QString why = QString::fromUtf8(mcf_rule_read(&t, &r, 0, field, 4));
        for (const QString &word : std::as_const(now)) /* these have a meaning in files */
            if (word.contains('|') || word.contains('#'))
                why = QObject::tr("| and # cannot be used here");
        wrong->setText(why.left(1).toUpper() + why.mid(1) + ".");
        wrong->setVisible(!why.isEmpty());
        wrong->setMinimumHeight(wrong->heightForWidth(wrong->width())); /* it can need several lines */
        if (why.isEmpty())
            d.accept();
    });
    if (d.exec() != QDialog::Accepted)
        return false;
    *words = now;
    return true;
}

FirewallPanel::FirewallPanel(bool live, QWidget *parent) : QWidget(parent), running(live)
{
    table = new QTableWidget;
    table->setObjectName("rules");
    table->setAccessibleName(tr("Firewall rules"));
    const QStringList titles = running ? QStringList{tr("Action"), tr("From"), tr("To"), tr("What"), tr("Packets")} : QStringList{tr("Action"), tr("Rule")};
    table->setColumnCount(int(titles.size()));
    table->setHorizontalHeaderLabels(titles);
    table->horizontalHeader()->setHighlightSections(false);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    for (int c = 1; c < (running ? 4 : 2); c++)
        table->horizontalHeader()->setSectionResizeMode(c, QHeaderView::Stretch);
    table->verticalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setMinimumHeight(fontMetrics().height() * 9);
    otherwise = new QComboBox;
    otherwise->setObjectName("otherwise");
    for (const char *v : verdicts)
        otherwise->addItem(light(!strcmp(v, "allow")), verdictText(v), v);
    otherwise->setToolTip(tr("What happens to packets that fit no rule"));
    connect(otherwise, &QComboBox::activated, this, [this] { emit restChanged(otherwise->currentData().toString()); });
    note = new QLabel;
    note->setObjectName("rulesNote");
    note->setWordWrap(true);
    const auto button = [this](const QString &text, const char *name, const QString &tip, auto then) {
        auto *b = new QPushButton(text);
        b->setObjectName(name);
        b->setToolTip(tip);
        b->setAutoDefault(false);
        if (!running) /* the editor's panel is narrow */
            b->setMinimumWidth(fontMetrics().horizontalAdvance(text) + 16);
        connect(b, &QPushButton::clicked, this, then);
        return b;
    };
    add = button(tr("&Add..."), "ruleAdd", tr("Add a rule below the others"), [this] { ask(-1); });
    edit = button(tr("C&hange..."), "ruleEdit", tr("Change the chosen rule"), [this] { ask(chosen()); });
    drop = button(tr("Re&move"), "ruleDrop", tr("Remove the chosen rule"), [this] {
        if (chosen() >= 0)
            emit removed(chosen() + 1);
    });
    up = button(tr("&Up"), "ruleUp", tr("The first rule that fits counts, so the order matters"), [this] { move(-1); });
    down = button(tr("&Down"), "ruleDown", up->toolTip(), [this] { move(1); });
    auto *rest = new QHBoxLayout;
    rest->addWidget(new QLabel(tr("Everything else:")));
    rest->addWidget(otherwise);
    rest->addStretch();
    auto *row = new QHBoxLayout, *second = running ? row : new QHBoxLayout;
    for (QPushButton *b : {add, edit, drop})
        row->addWidget(b);
    second->addWidget(up);
    second->addWidget(down);
    if (running)
        row->addStretch();
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(table, 1);
    layout->addLayout(rest);
    layout->addWidget(note);
    layout->addLayout(row);
    if (!running)
        layout->addLayout(second);
    connect(table, &QTableWidget::itemSelectionChanged, this, &FirewallPanel::showButtons);
    connect(table, &QTableWidget::cellDoubleClicked, this, [this] { ask(chosen()); });
}

int FirewallPanel::chosen() const
{
    const int row = table->selectedItems().isEmpty() ? -1 : table->currentRow();
    return row < rules.size() ? row : -1;
}

void FirewallPanel::showButtons()
{
    const int row = chosen();
    const bool good = usable && topology;
    add->setEnabled(good);
    otherwise->setEnabled(good);
    edit->setEnabled(good && row >= 0);
    drop->setEnabled(good && row >= 0);
    up->setEnabled(good && row > 0);
    down->setEnabled(good && row >= 0 && row + 1 < rules.size());
}

void FirewallPanel::setUsable(bool on)
{
    usable = on;
    showButtons();
}

void FirewallPanel::complain(const QString &error)
{
    wrong = error;
    if (!wrong.isEmpty())
        note->setText(wrong);
}

void FirewallPanel::move(int by)
{
    if (const int row = chosen(); row >= 0 && row + by >= 0 && row + by < rules.size()) {
        next = row + by;
        emit moved(row + 1, row + by + 1);
    }
}

void FirewallPanel::display(const QSharedPointer<const mcf_topology> &t, const QList<FirewallRule> &now, const FirewallRule &rest)
{
    const bool other = !(rules == now);
    topology = t;
    rules = now;
    const QList<FlowTarget> places = t ? firewallPlaces(*t) : QList<FlowTarget>();
    table->setRowCount(int(rules.size()));
    for (int r = 0; r < rules.size(); r++) {
        const QStringList &w = rules[r].words;
        QStringList texts{verdictText(w[0]), placeText(w[1], places), placeText(w[2], places), serviceText(w[3]), QString::number(rules[r].packets, 'f', 0)};
        if (!running)
            texts = {w[0] == "allow" ? tr("Allow") : tr("Block"), tr("%1 to %2: %3").arg(texts[1], texts[2], texts[3])};
        for (int c = 0; c < texts.size(); c++) {
            QTableWidgetItem *item = table->item(r, c);
            if (!item)
                table->setItem(r, c, item = new QTableWidgetItem);
            if (item->text() != texts[c])
                item->setText(texts[c]);
            if (!c && (item->icon().isNull() || other))
                item->setIcon(light(w[0] == "allow"));
        }
    }
    if (other) { /* another rule may be in the chosen row */
        table->clearSelection();
        if (next >= 0 && next < rules.size())
            table->selectRow(next);
        next = -1;
    }
    otherwise->setCurrentIndex(qMax(0, otherwise->findData(rest.words.value(0))));
    if (!wrong.isEmpty())
        note->setText(wrong);
    else if (rules.isEmpty() && rest.words.value(0) == "allow")
        note->setText(tr("No rules yet: this router lets everything through."));
    else
        note->setText(running ? tr("The first rule that fits counts. Packets that fit no rule: %1.").arg(QString::number(rest.packets, 'f', 0)) :
                                tr("The first rule that fits counts. Answers always come back."));
    showButtons();
}

void FirewallPanel::ask(int row)
{
    if (!usable || !topology)
        return;
    /* The window owns the form, as this may be displayed anew or deleted meanwhile. */
    const QPointer<FirewallPanel> self(this);
    const QSharedPointer<const mcf_topology> t = topology;
    QStringList words = row >= 0 ? rules[row].words : QStringList();
    if (!askRule(window(), *t, firewallPlaces(*t), &words) || !self)
        return;
    if (row < 0)
        emit added(words);
    else
        emit changed(row + 1, words);
}
