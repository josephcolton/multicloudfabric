/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/link_dialog.h"

#include <QComboBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTabWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent>

#include "gui/drawing.h"
#include "gui/egress_live.h"
#include "gui/link_form.h"
#include "gui/link_graphs.h"

enum { ReadMs = 1000, PictureSize = 40, BusyMs = 5000, MostMB = 500 };

static void keepLine(void *context, char *line)
{
    static_cast<QStringList *>(context)->append(QString::fromUtf8(line));
}

LinkDialog::LinkDialog(const mcf_vm_manager &m, const NetInfo &now, LinkStats *s, QWidget *parent)
    : QDialog(parent), manager(m), net(now), topology(now.topology), stats(s)
{
    setWindowTitle(tr("Link of %1").arg(net.id));
    auto *picture = new QLabel;
    picture->setPixmap(QIcon(":/icons/link.png").pixmap(PictureSize, PictureSize));
    link = new QComboBox;
    link->setObjectName("link");
    link->setAccessibleName(tr("Link"));
    QFont big = link->font();
    big.setPointSizeF(big.pointSizeF() * 1.2);
    link->setFont(big);
    const mcf_topology &t = *topology;
    for (int i = 0; i < t.link_count; i++) {
        const mcf_device *ends[2] = {&t.devices[t.ifaces[t.links[i].a].device], &t.devices[t.ifaces[t.links[i].b].device]};
        if (!isCable(t, i))
            continue;
        QString text = tr("%1 to %2").arg(QString::fromUtf8(ends[0]->label[0] ? ends[0]->label : ends[0]->name),
                                         QString::fromUtf8(ends[1]->label[0] ? ends[1]->label : ends[1]->name));
        if (link->findText(text) >= 0) /* a second link between the same two */
            text += QString(" (%1)").arg(ifaceName(t, t.links[i].a));
        link->addItem(text, ifaceName(t, t.links[i].a));
    }
    form = new LinkForm;
    apply = new QPushButton(tr("&Use these settings"));
    apply->setObjectName("apply");
    apply->setDefault(true);
    reset = new QPushButton(tr("&Back to normal"));
    reset->setObjectName("reset");
    reset->setToolTip(tr("Use the settings that the network was saved with"));
    cable = new QPushButton;
    cable->setObjectName("cable");
    recorder = new QPushButton;
    recorder->setObjectName("record");
    opener = new QPushButton(tr("Open in &Wireshark"));
    opener->setObjectName("openRecording");
    recorded = new QLabel;
    recorded->setObjectName("recorded");
    recorded->setWordWrap(true);
    recorded->setTextInteractionFlags(Qt::TextSelectableByMouse);
    for (QPushButton *b : {reset, cable, recorder, opener})
        b->setAutoDefault(false);
    state = new QLabel;
    state->setObjectName("linkState");
    state->setWordWrap(true);
    counts = new QLabel;
    counts->setObjectName("linkCounts");
    counts->setTextInteractionFlags(Qt::TextSelectableByMouse);
    busy = new QLabel;
    busy->setObjectName("linkBusy");
    busy->setWordWrap(true);
    busy->hide();
    auto *note = new QLabel(tr("Changes work at once, and last until the network is turned off. To keep them, turn it off "
                               "and use Edit. Routers look for another way when a cable is unplugged, but not when a link gets slower. Virtual machines can take half an "
                               "hour to learn a new MTU, or until they restart."));
    note->setWordWrap(true);

    auto *head = new QHBoxLayout;
    head->addWidget(picture);
    head->addWidget(link, 1);
    auto *row = new QHBoxLayout;
    row->addWidget(apply);
    row->addWidget(reset);
    row->addWidget(cable);
    row->addStretch();
    auto *tape = new QHBoxLayout;
    tape->addWidget(recorder);
    tape->addWidget(opener);
    tape->addStretch();
    auto *close = new QDialogButtonBox(QDialogButtonBox::Close);
    close->button(QDialogButtonBox::Close)->setAutoDefault(false);
    connect(close, &QDialogButtonBox::rejected, this, &QDialog::reject);
    auto *settings = new QWidget;
    auto *layout = new QVBoxLayout(settings);
    layout->setSpacing(10);
    layout->addWidget(form);
    layout->addLayout(row);
    layout->addWidget(state);
    layout->addWidget(counts);
    layout->addWidget(busy);
    layout->addLayout(tape);
    layout->addWidget(recorded);
    layout->addStretch();
    layout->addWidget(note);

    range = new QComboBox;
    range->setObjectName("linkRange");
    range->setAccessibleName(tr("Time shown"));
    range->addItem(tr("Last minute"), 60);
    range->addItem(tr("Last 5 minutes"), 300);
    range->addItem(tr("Last hour"), 3600);
    pause = new QPushButton;
    pause->setObjectName("linkPause");
    pause->setAutoDefault(false);
    pause->setToolTip(tr("Stop measuring, to look at the graphs"));
    graphs = new LinkGraphs(1);
    graphs->setObjectName("linkGraphs");
    auto *choices = new QHBoxLayout;
    choices->addWidget(range);
    choices->addWidget(pause);
    choices->addStretch();
    auto *statistics = new QWidget;
    auto *second = new QVBoxLayout(statistics);
    second->addLayout(choices);
    second->addWidget(graphs, 1);
    tabs = new QTabWidget;
    tabs->setObjectName("linkTabs");
    tabs->addTab(settings, tr("Settings"));
    tabs->addTab(statistics, tr("Statistics"));
    auto *costs = new QWidget;
    auto *third = new QVBoxLayout(costs);
    auto *about = new QLabel(tr("What clouds charge for traffic that leaves. The first line that fits its destination counts, and what fits none is free."));
    about->setWordWrap(true);
    egress = new EgressLive(manager);
    egress->setObjectName("linkEgress");
    auto *last = new QLabel(tr("Changes last until the network is turned off. To keep them, turn it off and use Edit."));
    last->setWordWrap(true);
    third->addWidget(about);
    third->addWidget(egress, 1);
    third->addWidget(last);
    tabs->addTab(costs, tr("Egress cost"));
    auto *all = new QVBoxLayout(this);
    all->addLayout(head);
    all->addWidget(tabs, 1);
    all->addWidget(close);
    resize(560, 660);
    connect(tabs, &QTabWidget::currentChanged, this, [this](int page) {
        if (page == 1)
            stats->start(net.id);
        showGraphs();
    });
    connect(pause, &QPushButton::clicked, this, [this] { stats->pause(!stats->paused()); });
    connect(range, &QComboBox::currentIndexChanged, this, &LinkDialog::showGraphs);
    connect(stats, &LinkStats::changed, this, &LinkDialog::showGraphs);

    connect(form, &LinkForm::changed, this, [this] {
        edited = true;
        showState();
    });
    connect(apply, &QPushButton::clicked, this, [this] { change(form->settings()); });
    connect(reset, &QPushButton::clicked, this, [this] { change({"reset"}); });
    connect(recorder, &QPushButton::clicked, this, &LinkDialog::record);
    connect(opener, &QPushButton::clicked, this, &LinkDialog::openRecording);
    connect(cable, &QPushButton::clicked, this, [this] { change({down ? "up" : "down"}); });
    auto start = [this] {
        asked++;
        reading = filled = edited = working = false;
        counts->clear();
        showState();
        showBusy();
        showGraphs();
        showEgress();
        read();
    };
    connect(link, &QComboBox::currentIndexChanged, this, start);
    connect(&timer, &QTimer::timeout, this, &LinkDialog::read);
    timer.start(ReadMs);
    start();
}

LinkDialog::~LinkDialog()
{
    for (const QString &end : std::as_const(mine))
        (void)QtConcurrent::run([m = manager, id = net.id.toUtf8(), request = "capture|" + end.toUtf8()]() mutable {
            mcf_lab_request(&m, id.constData(), request.constData(), nullptr, nullptr);
        });
}

void LinkDialog::choose(const QString &iface)
{
    int i = mcf_topology_find(topology.data(), iface.toUtf8().constData());
    if (i >= 0 && topology->ifaces[i].link >= 0)
        link->setCurrentIndex(link->findData(ifaceName(*topology, topology->links[topology->ifaces[i].link].a)));
}

bool LinkDialog::display(const NetInfo &now)
{
    if (now.topology != topology)
        return false;
    if (net.running && !now.running) /* it forgets the changes */
        filled = edited = false;
    for (auto h = now.hosts.cbegin(); h != now.hosts.cend(); ++h)
        if (net.hosts.contains(h.key()) && h->missed > net.hosts[h.key()].missed)
            missing[h.key()].start();
    net = now;
    showState();
    showBusy();
    showGraphs();
    showEgress();
    return true;
}

void LinkDialog::ask(const QString &request, const std::function<void(const QStringList &)> &done)
{
    struct Answer {
        QStringList lines;
        QString error;
    };
    auto *watcher = new QFutureWatcher<Answer>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, done, id = asked] {
        watcher->deleteLater();
        if (id != asked)
            return;
        const Answer a = watcher->result();
        reading = false;
        if (a.error.isEmpty()) {
            done(a.lines);
        } else {
            working = false;
            showState();
            if (net.running)
                state->setText(a.error);
        }
    });
    watcher->setFuture(QtConcurrent::run([m = manager, id = net.id, request]() mutable {
        Answer a;
        if (!mcf_lab_request(&m, id.toUtf8().constData(), request.toUtf8().constData(), keepLine, &a.lines))
            a.error = QString::fromUtf8(m.message);
        return a;
    }));
}

/* Reads what the link does now. What the user is typing is left alone. */
void LinkDialog::read()
{
    if (reading || working || !net.running || !isVisible())
        return;
    reading = true;
    ask("links", [this](const QStringList &lines) {
        const QString here = link->currentData().toString();
        QStringList text;
        recording.clear();
        for (const QString &line : lines) {
            const QStringList f = line.split('|');
            if (f[0] == "capture" && f.size() >= 4) {
                recording[f[1]] = f[2].toULongLong();
                files[f[1]] = line.section('|', 3);
            }
            if (f.size() < 7 || f[0] != "link" || (f[1] != here && f[2] != here))
                continue;
            text.append(tr("%1 to %2: %3 delivered, %4 lost, %5 dropped").arg(f[1], f[2], f[4], f[5], f[6]));
            if (const quint64 missed = net.hosts.value(f[2]).missed)
                text.append(tr("    but its virtual machine was too busy to take %1 of them").arg(missed));
            if (f[1] != here)
                continue;
            down = f[3] == "down";
            off = f[3] == "device off";
            if (!down && !off && !edited) {
                mcf_link_settings s{};
                for (const QString &word : f[3].split(' '))
                    mcf_settings_apply(&s, word.toUtf8().constData()); /* "no impairment" is no setting */
                form->display(s);
            }
            filled = true;
        }
        mine.removeIf([this](const QString &end) { return !recording.contains(end); }); /* it was full, or ended elsewhere */
        counts->setText(tr("Frames since the network was turned on:") + "\n" + text.join('\n'));
        showState();
    });
}

void LinkDialog::change(const QStringList &words)
{
    asked++; /* what is being read now is already old */
    working = true;
    showState();
    ask("link|" + link->currentData().toString() + "|" + words.join('|'), [this](const QStringList &) {
        working = false;
        edited = false;
        read();
    });
}

/* At a host if there is one, because that shows what its VM sees. */
QString LinkDialog::recordedEnd() const
{
    const int i = mcf_topology_find(topology.data(), link->currentData().toString().toUtf8().constData());
    if (i < 0 || topology->ifaces[i].link < 0)
        return QString();
    const mcf_link &l = topology->links[topology->ifaces[i].link];
    const bool second = topology->devices[topology->ifaces[l.b].device].type == MCF_HOST &&
                        topology->devices[topology->ifaces[l.a].device].type != MCF_HOST;
    return ifaceName(*topology, second ? l.b : l.a);
}

void LinkDialog::record()
{
    const QString end = recordedEnd();
    QString request = "capture|" + end;
    if (recording.contains(end)) {
        mine.removeAll(end);
    } else {
        const QString folder = QSettings().value("recordingFolder", QStandardPaths::writableLocation(
            QStandardPaths::DocumentsLocation) + "/MCFabric/Recordings").toString();
        const QString file = QString("%1/%2 %3 %4.pcap").arg(folder, net.id, end, QDateTime::currentDateTime().toString("yyyy-MM-dd HH-mm-ss"));
        if (!QDir().mkpath(folder)) {
            QMessageBox::warning(this, tr("MCFabric"), tr("The folder %1 cannot be created.").arg(QDir::toNativeSeparators(folder)));
            return;
        }
        /* It ends by itself, so that a forgotten one does not fill the disk. */
        request += QString("|%1|%2").arg(file).arg(qint64(MostMB) * 1000000);
        mine.append(end);
    }
    asked++;
    working = true;
    showState();
    ask(request, [this](const QStringList &) {
        working = false;
        read();
    });
}

void LinkDialog::openRecording()
{
    const QString file = files.value(recordedEnd());
    QString program = QStandardPaths::findExecutable("wireshark");
    if (program.isEmpty())
        program = QStandardPaths::findExecutable("wireshark", {qEnvironmentVariable("ProgramFiles", "C:/Program Files") + "/Wireshark",
                                                               "/Applications/Wireshark.app/Contents/MacOS"});
    if (!program.isEmpty() && QProcess::startDetached(program, {QDir::toNativeSeparators(file)}))
        return;
    QMessageBox::information(this, tr("Wireshark is needed"),
        tr("Wireshark was not found on this computer. It is free, from wireshark.org.\n\nThe recording is kept in %1")
            .arg(QDir::toNativeSeparators(file)));
    QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(file).absolutePath()));
}

/* Says so while a VM at either end misses frames. The link cannot be blamed for those. */
void LinkDialog::showBusy()
{
    QStringList names;
    const int i = mcf_topology_find(topology.data(), link->currentData().toString().toUtf8().constData());
    if (net.running && i >= 0 && topology->ifaces[i].link >= 0) {
        const mcf_link &l = topology->links[topology->ifaces[i].link];
        for (int end : {l.a, l.b}) {
            const auto last = missing.constFind(ifaceName(*topology, end));
            if (last != missing.constEnd() && !last->hasExpired(BusyMs))
                names.append(hostTitle(*topology, end));
        }
    }
    busy->setVisible(!names.isEmpty());
    busy->setText(tr("<b>Too busy: %1.</b> The virtual machine cannot take frames as fast as they arrive, and misses "
                     "some. A speed test now measures this computer, not the link.").arg(names.join(", ").toHtmlEscaped()));
}

void LinkDialog::showEgress()
{
    const int i = mcf_topology_find(topology.data(), link->currentData().toString().toUtf8().constData());
    if (i < 0 || topology->ifaces[i].link < 0)
        return;
    const mcf_link &l = topology->links[topology->ifaces[i].link];
    QStringList names{ifaceName(*topology, l.a), ifaceName(*topology, l.b)};
    for (int k = 0; k < topology->iface_count; k++)
        if (topology->ifaces[k].vlan && (topology->ifaces[k].parent == l.a || topology->ifaces[k].parent == l.b))
            names.append(ifaceName(*topology, k));
    egress->setInterfaces(names);
    egress->display(net);
}

void LinkDialog::showGraphs()
{
    if (tabs->currentIndex() != 1)
        return;
    pause->setText(stats->paused() ? tr("&Continue") : tr("&Pause"));
    const QList<LinkStats::Link> all = stats->links(net.id);
    const LinkStats::Link *shown = nullptr;
    for (const LinkStats::Link &l : all)
        if (!l.path && l.ends[0] == link->currentData().toString())
            shown = &l;
    graphs->display(&net, shown, stats->clock(net.id), range->currentData().toDouble(),
                    !net.running ? tr("The network is off") : stats->paused() ? tr("Paused") : tr("Measuring..."));
}

void LinkDialog::showState()
{
    const bool can = net.running && filled && !working;
    form->setEnabled(can && !down && !off); /* its settings are not known while it is unplugged */
    apply->setEnabled(can && !down && !off && edited);
    reset->setEnabled(can);
    cable->setEnabled(can);
    cable->setText(down ? tr("&Plug the cable in") : tr("Un&plug the cable"));
    const QString end = recordedEnd(), file = files.value(end);
    const bool on = net.running && recording.contains(end);
    recorder->setEnabled(can);
    recorder->setText(on ? tr("&Stop recording") : tr("&Record traffic"));
    recorder->setToolTip(tr("Save every frame on this link to a file for Wireshark"));
    opener->setEnabled(!file.isEmpty());
    recorded->setVisible(!file.isEmpty());
    recorded->setText(on ? tr("<b>Recording: %1 frames.</b> It stops by itself at %2 MB, or when this window closes.").arg(recording[end]).arg(MostMB) :
                           tr("Saved in %1").arg(QDir::toNativeSeparators(file).toHtmlEscaped()));
    state->setText(!net.running ? tr("The network is off. Turn it on to try other settings.") :
                   working ? tr("Changing...") : !filled ? tr("Reading...") :
                   down ? tr("<b>The cable is unplugged.</b> Nothing passes.") :
                   off ? tr("<b>A device at one end is turned off.</b> Nothing passes.") :
                   edited ? tr("<b>Press \"Use these settings\"</b> to change the link.") :
                            tr("The link works like this now."));
    const int at = mcf_topology_find(topology.data(), link->currentData().toString().toUtf8().constData());
    char vlans[400] = "";
    if (at >= 0 && topology->ifaces[at].link >= 0)
        mcf_vlan_format(vlans, sizeof vlans, topology.data(), &topology->links[topology->ifaces[at].link]);
    if (vlans[0])
        state->setText(tr("%1. %2").arg(vlanText(QString::fromUtf8(vlans)).toHtmlEscaped(), state->text()));
}
