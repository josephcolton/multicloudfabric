/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/events_panel.h"

#include <QDialogButtonBox>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QtConcurrent>

#include "gui/event_form.h"

enum { TimeColumn, WhatColumn, StateColumn, ColumnCount, ReadMs = 500 };

static void keepLine(void *context, char *line) { static_cast<QStringList *>(context)->append(QString::fromUtf8(line)); }

EventsPanel::EventsPanel(bool withStates, QWidget *parent) : QWidget(parent), states(withStates)
{
    table = new QTableWidget(0, ColumnCount);
    table->setObjectName("events");
    table->setAccessibleName(tr("Timed events"));
    table->setHorizontalHeaderLabels({tr("Time"), tr("What happens"), tr("State")});
    table->setColumnHidden(StateColumn, !states);
    table->verticalHeader()->hide();
    table->horizontalHeader()->setHighlightSections(false);
    table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(WhatColumn, QHeaderView::Stretch);
    table->horizontalHeader()->setMinimumSectionSize(72);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    auto button = [this](const QString &text, const char *name, auto method) {
        auto *b = new QPushButton(text);
        b->setObjectName(name);
        b->setAutoDefault(false);
        connect(b, &QPushButton::clicked, this, method);
        return b;
    };
    add = button(tr("&Add..."), "eventAdd", [this] { ask(false); });
    edit = button(tr("&Change..."), "eventEdit", [this] { ask(true); });
    remove = button(tr("&Remove"), "eventRemove", [this] {
        if (const int row = chosen(); row >= 0)
            emit removed(events[row].id);
    });
    auto *row = new QHBoxLayout;
    for (QPushButton *b : {add, edit, remove})
        row->addWidget(b);
    row->addStretch();
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(table, 1);
    layout->addLayout(row);
    connect(table, &QTableWidget::itemSelectionChanged, this, &EventsPanel::showButtons);
    connect(table, &QTableWidget::cellDoubleClicked, this, [this] { ask(true); });
    showButtons();
}

int EventsPanel::chosen() const
{
    const int row = table->selectedItems().isEmpty() ? -1 : table->currentRow();
    return row < events.size() ? row : -1;
}

void EventsPanel::showButtons()
{
    add->setEnabled(usable && topology);
    edit->setEnabled(usable && chosen() >= 0);
    remove->setEnabled(usable && chosen() >= 0);
}

void EventsPanel::setUsable(bool on)
{
    usable = on;
    showButtons();
}

void EventsPanel::display(const QSharedPointer<const mcf_topology> &t, const QList<TimedEvent> &now)
{
    const int row = chosen(), id = row < 0 ? 0 : events[row].id;
    topology = t;
    events = now;
    {
        QSignalBlocker block(table);
        table->setRowCount(int(events.size()));
        for (int i = 0; i < events.size(); i++) {
            const TimedEvent &e = events[i];
            const QString state = e.state == "done" ? tr("Done") : e.state == "failed" ? tr("Failed: %1").arg(e.note) :
                                  e.state == "late" ? tr("Too late for this run") : QString();
            QString time = e.words.value(0);
            if (time.endsWith('s') && !time.endsWith("ms"))
                time = tr("%1 s").arg(time.chopped(1));
            const QString texts[ColumnCount] = {time, eventText(*topology, e.words.mid(1)), state};
            for (int c = 0; c < ColumnCount; c++) {
                if (!table->item(i, c))
                    table->setItem(i, c, new QTableWidgetItem);
                if (table->item(i, c)->text() != texts[c])
                    table->item(i, c)->setText(texts[c]);
            }
            table->item(i, WhatColumn)->setToolTip(texts[WhatColumn]);
            QFont font = table->font();
            font.setBold(e.state == "done");
            table->item(i, StateColumn)->setFont(font);
        }
        /* The same event stays chosen when others come or go. */
        table->clearSelection();
        for (int i = 0; i < events.size() && id; i++)
            if (events[i].id == id)
                table->selectRow(i);
    }
    showButtons();
}

void EventsPanel::ask(bool old)
{
    const int row = old ? chosen() : -1;
    if (!usable || !topology || (old && row < 0))
        return;
    QStringList words = row >= 0 ? events[row].words : QStringList();
    const int id = row >= 0 ? events[row].id : 0;
    /* This may be displayed anew, or deleted, while the form is open. */
    const QPointer<EventsPanel> self(this);
    const QSharedPointer<const mcf_topology> t = topology;
    if (askEvent(window(), *t, &words) && self)
        emit changed(id, words);
}

EventsDialog::EventsDialog(const mcf_vm_manager &m, const NetInfo &n, QWidget *parent) : QDialog(parent), manager(m), net(n)
{
    setObjectName("eventsDialog");
    setWindowTitle(tr("Timed events of %1").arg(net.id));
    auto *about = new QLabel(tr("At set times, cables are unplugged, devices fail, links change or traffic starts. Use it to see "
                                "what a network does, and to repeat a test in exactly the same way."));
    about->setWordWrap(true);
    start = new QPushButton;
    start->setObjectName("eventsStart");
    start->setToolTip(tr("Puts back what the events changed before, and begins at 0"));
    stop = new QPushButton(tr("S&top and put back"));
    stop->setObjectName("eventsStop");
    stop->setToolTip(tr("Ends the events, and undoes what they changed"));
    for (QPushButton *b : {start, stop})
        b->setAutoDefault(false);
    state = new QLabel;
    state->setObjectName("eventsState");
    state->setWordWrap(true);
    panel = new EventsPanel(true);
    auto *note = new QLabel(tr("Changes to this list last until the network is turned off. To keep them, turn it off and use Edit."));
    note->setWordWrap(true);
    auto *close = new QDialogButtonBox(QDialogButtonBox::Close);
    close->button(QDialogButtonBox::Close)->setAutoDefault(false);
    connect(close, &QDialogButtonBox::rejected, this, &QDialog::reject);
    auto *row = new QHBoxLayout;
    row->addWidget(start);
    row->addWidget(stop);
    row->addWidget(state, 1);
    auto *layout = new QVBoxLayout(this);
    layout->addWidget(about);
    layout->addLayout(row);
    layout->addWidget(panel, 1);
    layout->addWidget(note);
    layout->addWidget(close);
    resize(640, 460);

    const auto act = [this](const QStringList &requests) {
        problem.clear();
        send(requests);
    };
    connect(start, &QPushButton::clicked, this, [act] { act({"events|start"}); });
    connect(stop, &QPushButton::clicked, this, [act] { act({"events|stop"}); });
    connect(panel, &EventsPanel::changed, this, [act](int id, const QStringList &words) {
        QStringList requests("events|add|" + words.join('|'));
        if (id)
            requests.append(QString("events|remove|%1").arg(id));
        act(requests);
    });
    connect(panel, &EventsPanel::removed, this, [act](int id) { act({QString("events|remove|%1").arg(id)}); });
    connect(&timer, &QTimer::timeout, this, [this] {
        if (!waiting && net.running)
            read();
    });
    timer.start(ReadMs);
    showState();
    read();
}

bool EventsDialog::display(const NetInfo &n)
{
    if (n.topology != net.topology)
        return false;
    net = n;
    if (!net.running) {
        now.clear();
        panel->display(net.topology, {});
        count = done = 0;
    }
    showState();
    return true;
}

void EventsDialog::send(const QStringList &requests)
{
    struct Answer {
        QStringList lines;
        QString error;
    };
    waiting = true;
    auto *watcher = new QFutureWatcher<Answer>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, id = ++asked, changing = !requests.isEmpty()] {
        watcher->deleteLater();
        const Answer a = watcher->result();
        if (!a.error.isEmpty() && net.running && changing)
            problem = a.error;
        if (id != asked)
            return;
        waiting = false;
        const int before = done;
        QList<TimedEvent> events;
        done = 0;
        for (const QString &line : a.lines) {
            const QStringList f = line.split('|');
            if (f[0] == "events" && f.size() >= 3) {
                now = f[1];
                seconds = f[2].toDouble() / 1000;
            } else if (f[0] == "event" && f.size() > 5) {
                events.append({f[1].toInt(), QStringList(eventTime(f[2].toLongLong())) + f.mid(5), f[3], f[4]});
                done += f[3] == "done" || f[3] == "failed";
            }
        }
        if (!a.lines.isEmpty()) {
            count = int(events.size());
            panel->display(net.topology, events);
        }
        showState();
        if (changing || done != before)
            emit acted();
    });
    watcher->setFuture(QtConcurrent::run([m = manager, id = net.id.toUtf8(), requests]() mutable {
        Answer a;
        for (const QString &request : requests)
            if (a.error.isEmpty() && !mcf_lab_request(&m, id.constData(), request.toUtf8().constData(), nullptr, nullptr))
                a.error = QString::fromUtf8(m.message);
        if (!mcf_lab_request(&m, id.constData(), "events", keepLine, &a.lines) && a.error.isEmpty())
            a.error = QString::fromUtf8(m.message);
        return a;
    }));
}

void EventsDialog::showState()
{
    const bool begun = now == "running" || now == "done";
    start->setText(begun ? tr("&Start again") : tr("&Start"));
    start->setEnabled(net.running && count);
    stop->setEnabled(net.running && begun);
    panel->setUsable(net.running);
    state->setText(!net.running ? tr("The network is off. Turn it on to use its timed events.") :
                   !problem.isEmpty() ? problem.toHtmlEscaped() :
                   !count ? tr("There are none yet. Press Add.") :
                   now == "running" ? tr("<b>Running: %1 s.</b> %2 of %3 are done.").arg(seconds, 0, 'f', 1).arg(done).arg(count) :
                   now == "done" ? tr("<b>All are done.</b> The network stays as it is now, until you press Stop or Start.") :
                                   tr("Press Start. Look at the map or the statistics while it runs."));
}
