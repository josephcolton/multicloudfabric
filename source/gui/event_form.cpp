/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/event_form.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

#include "gui/drawing.h"
#include "gui/link_form.h"
#include "gui/link_graphs.h"
#include "gui/networks.h"
#include "gui/traffic_forms.h"

enum Kind { Cut, Repair, Change, Off, On, Start, Stop };
enum { MostRegions = 12 /* whose pairs are listed */ };

static QString text(const char *s) { return QString::fromUtf8(s); }

QString eventTime(qint64 ms)
{
    char out[24];
    mcf_event_time(out, ms);
    return text(out);
}

static qint64 readTime(const QString &time)
{
    return time.endsWith("ms") ? qRound64(time.chopped(2).toDouble()) : time.endsWith("min") ? qRound64(time.chopped(3).toDouble() * 60000) :
           qRound64(time.chopped(1).toDouble() * 1000);
}

static int findDevice(const mcf_topology &t, const QString &name)
{
    for (int d = 0; d < t.device_count; d++)
        if (name == text(t.devices[d].name))
            return d;
    return -1;
}

static QString label(const mcf_topology &t, const QString &name)
{
    const int d = findDevice(t, name);
    return d < 0 ? name : text(t.devices[d].label);
}

/* What is changed, such as "link|r1.int2", "path|east|west", "power|r2", or "traffic|client|web". */
static QString targetName(const mcf_topology &t, const QString &target)
{
    const QStringList word = target.split('|');
    if (word[0] == "link") {
        const int i = mcf_topology_find(&t, word.value(1).toUtf8().constData());
        if (i < 0 || t.ifaces[i].link < 0)
            return word.value(1);
        const mcf_link &l = t.links[t.ifaces[i].link];
        return QObject::tr("%1 to %2").arg(text(t.devices[t.ifaces[l.a].device].label), text(t.devices[t.ifaces[l.b].device].label));
    }
    if (word[0] == "path")
        return QObject::tr("%1 to %2, and back").arg(word.value(1), word.value(2));
    if (word[0] == "oneway")
        return QObject::tr("%1 to %2, one way").arg(word.value(1), word.value(2));
    if (word[0] == "power")
        return label(t, word.value(1));
    if (word.size() < 2)
        return QObject::tr("all traffic");
    if (word.size() < 3)
        return QObject::tr("all traffic of %1").arg(label(t, word[1]));
    for (int i = 0; i < t.stream_count; i++)
        if (word[2] == text(t.streams[i].name) && word[1] == text(t.devices[t.streams[i].device].name))
            return QObject::tr("%1: %2").arg(label(t, word[1]), flowText(t.streams[i], label(t, text(t.streams[i].to))));
    return QObject::tr("%1: %2").arg(label(t, word[1]), word[2]);
}

static QString targetOf(const QStringList &what)
{
    if (what.value(0) == "traffic")
        return (QStringList("traffic") + what.mid(2)).join('|');
    return what.mid(0, what.value(0) == "path" || what.value(0) == "oneway" ? 3 : 2).join('|');
}

/* The words after the target, which say how a link changes. */
static QStringList changesOf(const QStringList &what) { return what.mid(what.value(0) == "link" ? 2 : 3); }

static Kind kindOf(const QStringList &what)
{
    if (what.value(0) == "power")
        return what.value(2) == "on" ? On : Off;
    if (what.value(0) == "traffic")
        return what.value(1) == "stop" ? Stop : Start;
    const QStringList changes = changesOf(what);
    return changes == QStringList("down") ? Cut : changes == QStringList("up") ? Repair : Change;
}

QString eventText(const mcf_topology &t, const QStringList &what)
{
    const QString target = targetName(t, targetOf(what));
    const Kind kind = kindOf(what);
    if (kind != Change)
        return (kind == Cut ? QObject::tr("Unplug the cable: %1") : kind == Repair ? QObject::tr("Plug the cable in: %1") :
                kind == Off ? QObject::tr("Turn off %1") : kind == On ? QObject::tr("Turn on %1") :
                kind == Start ? QObject::tr("Start %1") : QObject::tr("Stop %1")).arg(target);
    QStringList changes;
    for (const QString &word : changesOf(what)) {
        mcf_link_settings s{};
        const bool good = mcf_settings_apply(&s, word.toUtf8().constData());
        const QString name = word.section('=', 0, 0);
        if (word == "down" || word == "up" || word == "reset" || !good)
            changes.append(word == "down" ? QObject::tr("unplugged") : word == "up" ? QObject::tr("plugged in") : word == "reset" ? QObject::tr("back to normal") : word);
        else if (s.delay_us)
            changes.append(QObject::tr("delay %1").arg(delayText(double(s.delay_us) / 1000)));
        else if (s.jitter_us)
            changes.append(QObject::tr("jitter %1").arg(delayText(double(s.jitter_us) / 1000)));
        else if (s.loss > 0)
            changes.append(QObject::tr("loss %1").arg(QString::number(s.loss * 100, 'g', 6) + "%"));
        else if (s.bandwidth_bps)
            changes.append(QObject::tr("bandwidth %1").arg(rateText(double(s.bandwidth_bps))));
        else if (name == "queue")
            changes.append(word);
        else if (name == "mtu" && s.mtu != t.mtu)
            changes.append(QObject::tr("MTU %1").arg(s.mtu));
        else if (name != "mtu") /* it replaces what was there */
            changes.append(name == "bandwidth" ? QObject::tr("no bandwidth limit") : QObject::tr("no %1").arg(name == "rtt" ? "delay" : name));
    }
    return QObject::tr("Change the link: %1: %2").arg(target, changes.join(", "));
}

/* What the link or path is like in the file. */
static mcf_link_settings settingsOf(const mcf_topology &t, const QString &target)
{
    const QList<QByteArray> word = target.toUtf8().split('|');
    if (word[0] == "link") {
        const int i = mcf_topology_find(&t, word.value(1).constData());
        return i < 0 || t.ifaces[i].link < 0 ? mcf_link_settings{} : t.links[t.ifaces[i].link].settings;
    }
    const int a = mcf_topology_region(&t, word.value(1).constData()), b = mcf_topology_region(&t, word.value(2).constData());
    return a < 0 || b < 0 ? mcf_link_settings{} : t.paths[t.ifaces[a].region][t.ifaces[b].region].settings;
}

static QList<QPair<QIcon, QString>> targetsFor(const mcf_topology &t, Kind kind)
{
    QList<QPair<QIcon, QString>> all;
    if (kind == Off || kind == On) {
        for (mcf_device_type type : {MCF_ROUTER, MCF_SWITCH, MCF_TEST, MCF_BACKBONE, MCF_REGION})
            for (int d = 0; d < t.device_count; d++)
                if (t.devices[d].type == type)
                    all.append({deviceIcon(type), "power|" + text(t.devices[d].name)});
    } else if (kind == Start || kind == Stop) {
        if (hasTestHosts(t))
            all.append({QIcon(":/icons/flows.png"), "traffic"});
        for (int d = 0; d < t.device_count; d++) {
            if (t.devices[d].type != MCF_TEST)
                continue;
            const QString one = "traffic|" + text(t.devices[d].name);
            all.append({deviceIcon(MCF_TEST), one});
            for (int i = 0; i < t.stream_count; i++)
                if (t.streams[i].device == d)
                    all.append({QIcon(":/icons/flows.png"), one + "|" + text(t.streams[i].name)});
        }
    } else {
        QStringList regions;
        for (int i = 0; i < t.link_count; i++)
            if (isCable(t, i))
                all.append({QIcon(":/icons/link.png"), "link|" + ifaceName(t, t.links[i].a)});
        for (int d = 0; d < t.device_count; d++)
            if (t.devices[d].type == MCF_REGION)
                regions.append(text(t.devices[d].name));
        for (int a = 0; a < regions.size() && regions.size() <= MostRegions; a++)
            for (int b = a + 1; b < regions.size(); b++)
                if (drawnAs(t, findDevice(t, regions[a])) == drawnAs(t, findDevice(t, regions[b])))
                    all.append({deviceIcon(MCF_BACKBONE), "path|" + regions[a] + "|" + regions[b]});
    }
    return all;
}

bool askEvent(QWidget *parent, const mcf_topology &t, QStringList *words)
{
    const bool fresh = words->isEmpty();
    const QStringList was = words->mid(1);
    QDialog d(parent);
    d.setObjectName("eventForm");
    d.setWindowTitle(fresh ? QObject::tr("Add an event") : QObject::tr("Change the event"));
    auto *time = new NumberField;
    time->setObjectName("eventTime");
    time->setDecimals(3);
    time->setRange(0, 86400);
    time->setStepType(QAbstractSpinBox::DefaultStepType);
    time->setSuffix(QObject::tr(" seconds after the start"));
    time->setValue(fresh ? 10 : double(readTime(words->value(0))) / 1000);
    auto *kind = new QComboBox;
    kind->setObjectName("eventKind");
    for (const auto &[text, value] : {std::pair(QObject::tr("Unplug a cable"), Cut), {QObject::tr("Plug a cable in"), Repair},
                                      {QObject::tr("Change a link"), Change}, {QObject::tr("Turn a device off"), Off},
                                      {QObject::tr("Turn a device on"), On}, {QObject::tr("Start traffic"), Start}, {QObject::tr("Stop traffic"), Stop}})
        if (!targetsFor(t, value).isEmpty())
            kind->addItem(text, int(value));
    if (!fresh)
        kind->setCurrentIndex(qMax(0, kind->findData(int(kindOf(was)))));
    auto *target = new QComboBox;
    target->setObjectName("eventTarget");
    target->setMinimumWidth(360);
    auto *link = new LinkForm(t.mtu);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setObjectName("eventOk");
    QObject::connect(buttons, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    auto *form = new QFormLayout;
    form->addRow(QObject::tr("&When:"), time);
    form->addRow(QObject::tr("W&hat:"), kind);
    form->addRow(QObject::tr("W&here:"), target);
    auto *layout = new QVBoxLayout(&d);
    layout->addLayout(form);
    layout->addWidget(link);
    layout->addWidget(buttons);

    const auto chosen = [&] { return Kind(kind->currentData().toInt()); };
    const auto showLink = [&] {
        link->setVisible(chosen() == Change);
        const QString at = target->currentData().toString();
        mcf_link_settings s = settingsOf(t, at);
        if (!fresh && kindOf(was) == Change && targetOf(was) == at)
            for (const QString &word : changesOf(was))
                mcf_settings_apply(&s, word.toUtf8().constData());
        link->display(s);
        d.adjustSize();
    };
    const auto fill = [&] {
        const QString before = target->count() ? target->currentData().toString() : fresh ? QString() : targetOf(was);
        QSignalBlocker block(target);
        target->clear();
        for (const auto &[icon, value] : targetsFor(t, chosen()))
            target->addItem(icon, targetName(t, value).replace(0, 1, targetName(t, value).left(1).toUpper()), value);
        if (!fresh && kindOf(was) == chosen() && target->findData(targetOf(was)) < 0) /* written in a file by somebody */
            target->addItem(targetName(t, targetOf(was)), targetOf(was));
        target->setCurrentIndex(qMax(0, target->findData(before)));
        showLink();
    };
    QObject::connect(kind, &QComboBox::currentIndexChanged, &d, fill);
    QObject::connect(target, &QComboBox::currentIndexChanged, &d, showLink);
    fill();
    if (!kind->count()) /* an empty drawing */
        buttons->button(QDialogButtonBox::Ok)->setEnabled(false);
    if (d.exec() != QDialog::Accepted)
        return false;

    QStringList what = target->currentData().toString().split('|');
    switch (chosen()) {
    case Cut: what.append("down"); break;
    case Repair: what.append("up"); break;
    case Off: what.append("off"); break;
    case On: what.append("on"); break;
    case Start: what.insert(1, "start"); break;
    case Stop: what.insert(1, "stop"); break;
    case Change:
        what += link->settings();
        for (const QString &word : !fresh && kindOf(was) == Change ? changesOf(was) : QStringList()) /* the form does not have this one */
            if (word.startsWith("queue="))
                what.append(word);
        break;
    }
    *words = QStringList(eventTime(qRound64(time->value() * 1000))) + what;
    return true;
}
