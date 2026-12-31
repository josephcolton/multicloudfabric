/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/design.h"

#include <algorithm>

#include <QObject>
#include <QRegularExpression>
#include <QSharedPointer>

#include "gui/cloud_catalog.h"
#include "gui/drawing.h"
#include "gui/networks.h"

extern "C" {
#include "network/routing.h"
}

struct Kind { mcf_device_type type; const char *section, *name; };
static const Kind kinds[] = {{MCF_ROUTER, "routers", "r"}, {MCF_SWITCH, "switches", "s"},
                             {MCF_HOST, "hosts", "host"}, {MCF_TEST, "test-hosts", "test"},
                             {MCF_BACKBONE, "clouds", "cloud"}};

QString typeName(mcf_device_type type)
{
    return type == MCF_ROUTER ? QObject::tr("Router") : type == MCF_SWITCH ? QObject::tr("Switch") :
           type == MCF_TEST ? QObject::tr("Test Host") : type == MCF_BACKBONE ? QObject::tr("Cloud") : QObject::tr("Host");
}

/* --- Reading and writing ----------------------------------------------------- */

/* It gives its networks addresses: a router, or a cloud, whose regions each have one. */
static bool gateway(mcf_device_type type) { return type == MCF_ROUTER || type == MCF_BACKBONE; }

Design Design::read(const QString &text, const mcf_topology &t)
{
    Design d;
    d.routing = t.routing;
    d.mtu = t.mtu;
    d.reroute = t.reroute_ms;
    d.eventsAtStart = t.events_at_start;
    const QList<QPointF> places = placeDevices(t);
    QString section;
    struct Late { QString host, address; };
    QList<Late> reserved;
    QList<QStringList> links, costs, timed;
    struct Send { int from; QStringList words; };
    QList<Send> sends, forwards, ways, rules;
    for (QString line : text.split('\n')) {
        line = line.section('#', 0, 0).remove(QChar(0xFEFF)).trimmed();
        QStringList field = line.split('|');
        for (QString &f : field)
            f = f.trimmed();
        if (line.isEmpty())
            continue;
        if (line.startsWith('[')) {
            section = line.mid(1, line.size() - 2);
        } else if (section == "global") {
            if (line.startsWith("name="))
                d.title = line.mid(5);
            if (line.startsWith("currency="))
                d.currency = line.mid(9);
        } else if (section == "links") {
            links.append(field);
        } else if (section == "egress") {
            costs.append(field);
        } else if (section == "events") {
            timed.append(field);
        } else if (section == "layout") {
            continue; /* placeDevices has read it */
        } else if (!line.startsWith('-')) {
            Device x;
            x.id = d.next++;
            for (const Kind &kind : kinds)
                if (section == kind.section)
                    x.type = kind.type;
            if (section == "echo-hosts" || section == "traffic-hosts") /* what they were called before */
                x.type = MCF_TEST;
            if (section == "backbones")
                x.type = MCF_BACKBONE;
            x.name = field[0];
            x.label = field.value(1, field[0]);
            for (int i = 0; i < t.device_count; i++)
                if (x.name == QString::fromUtf8(t.devices[i].name))
                    x.at = places[i].toPoint();
            d.devices.append(x);
        } else if (field[0] == "-reserve") {
            reserved.append({field[1], field[2]});
        } else if (field[0] == "-send") {
            sends.append({d.devices.last().id, field.mid(1)});
        } else if (field[0] == "-forward") {
            forwards.append({d.devices.last().id, field.mid(1)});
        } else if (field[0] == "-route") {
            ways.append({d.devices.last().id, field.mid(1)});
        } else if (field[0] == "-rule") {
            rules.append({d.devices.last().id, field.mid(1)});
        } else if (field[0] == "-otherwise") {
            d.devices.last().otherwise = field.value(1);
        } else if (field[0] == "-listen") {
            d.devices.last().listeners.append(field.mid(1));
        } else if (field[0] == "-path" || field[0] == "-oneway" || field[0] == "-metrics" || field[0] == "-egress") {
            continue; /* what these mean together is taken from the topology */
        } else if (d.devices.last().type != MCF_SWITCH) {
            Iface i;
            i.name = field[1];
            for (const QString &setting : field.mid(2)) {
                QString value = setting.section('=', 1);
                if (setting == "nat")
                    i.nat = true;
                else if (setting.startsWith("address="))
                    i.address = value;
                else if (setting.startsWith("address6="))
                    i.address6 = value;
                else if (setting.startsWith("dhcp="))
                    i.dhcp = value == "server";
                else if (setting.startsWith("range="))
                    i.range = value;
                else if (setting.startsWith("mac="))
                    i.mac = value;
                else if (setting.startsWith("gateway6="))
                    i.gateway6 = value;
                else if (setting.startsWith("gateway="))
                    i.gateway = value;
            }
            d.devices.last().ifaces.append(i);
        }
    }
    /* "name.interface", or for a reservation only "name" if it has one. */
    auto end = [&d](const QString &name) {
        for (const Device &x : std::as_const(d.devices)) {
            if (x.name == name)
                return End{x.id, x.ifaces.value(0).name};
            if (x.type == MCF_BACKBONE)
                for (const Iface &region : x.ifaces)
                    if (region.name == name.section('.', 0, -2))
                        return End{x.id, region.name};
            if (x.name == name.section('.', 0, -2))
                return End{x.id, x.type == MCF_SWITCH ? QString() : name.section('.', -1)};
            if (x.type == MCF_ROUTER && x.name == name.section('.', 0, -3)) /* a VLAN of an interface */
                return End{x.id, name.section('.', -2)};
        }
        return End();
    };
    for (const Late &r : std::as_const(reserved))
        if (Iface *i = d.iface(end(r.host)))
            i->reserved = r.address;
    for (const Send &s : std::as_const(sends))
        d.find(s.from)->flows.append(d.flow(s.words));
    for (const Send &s : std::as_const(forwards))
        d.find(s.from)->forwards.append(d.forward(s.words));
    for (const Send &s : std::as_const(ways))
        d.routes.append(d.route(s.from, s.words));
    for (const Send &s : std::as_const(rules))
        d.rules.append(d.rule(s.from, s.words));
    for (const QStringList &field : std::as_const(costs))
        if (mcf_topology_region(&t, field[0].toUtf8().constData()) < 0)
            d.egress.append({end(field[0]), d.flow({QString(), field[1]}), field[2]});
    for (const QStringList &field : std::as_const(links))
        d.links.append({d.next++, {end(field[0]), end(field[1])}, field.mid(2)});
    for (const QStringList &words : std::as_const(timed))
        d.events.append(d.event(words, t));
    for (Device &x : d.devices)
        for (const Iface &a : x.type == MCF_BACKBONE ? x.ifaces : QList<Iface>()) {
            QStringList to{"internet"};
            for (const Iface &b : std::as_const(x.ifaces))
                to.append(b.name);
            for (const QString &b : std::as_const(to)) {
                /* It only looks there. */
                const mcf_region_path *path = mcf_region_price(const_cast<mcf_topology *>(&t), a.name.toUtf8().constData(), b.toUtf8().constData());
                Way w{a.name, b, a.name == b || b == "internet" ? QStringList() : settingsText(path->settings),
                      path->has_price ? QString::number(path->price, 'g', 10) : QString()};
                if (!w.settings.isEmpty() || !w.price.isEmpty())
                    x.ways.append(w);
            }
        }
    return d;
}

/* A router's interface can go without an address of its own if it has VLANs. */
static bool onlyVlans(const Design::Device &d, const Design::Iface &i)
{
    return d.type == MCF_ROUTER && i.address.isEmpty() && std::any_of(d.ifaces.cbegin(), d.ifaces.cend(), [&i](const Design::Iface &x) {
        return Design::vlanOf(x.name) && x.name.startsWith(i.name + "."); });
}

QByteArray Design::text() const
{
    QString out = "[global]\nversion=1\nname=" + title + "\nrouting=" + mcf_routing_names[routing] + "\n";
    if (mtu != MCF_MTU)
        out += QString("mtu=%1\n").arg(mtu);
    if (reroute != MCF_REROUTE_MS)
        out += reroute < 0 ? QString("reroute=off\n") : QString("reroute=%1ms\n").arg(reroute);
    if (eventsAtStart)
        out += "events=auto\n";
    if (currency != "USD")
        out += "currency=" + currency + "\n";
    QString layout = "\n[layout]                   # Where devices are drawn\n";
    for (const Kind &kind : kinds) {
        QString section;
        for (const Device &d : devices) {
            if (d.type != kind.type)
                continue;
            section += QString("\n%1|%2\n").arg(d.name, d.label.isEmpty() ? d.name : d.label);
            if (d.type == MCF_SWITCH)
                section += "-iface|intX\n";
            for (const Iface &i : d.ifaces) {
                const bool region = d.type == MCF_BACKBONE;
                section += (region ? "-region|" : "-iface|") + i.name;
                if (i.nat)
                    section += "|nat";
                const bool bare = onlyVlans(d, i);
                if ((gateway(d.type) || d.type == MCF_TEST) && !bare)
                    section += i.nat && !region ? QString() : "|address=" + i.address;
                if ((d.type == MCF_ROUTER || d.type == MCF_TEST) && !i.nat && !bare && !i.address6.isEmpty())
                    section += "|address6=" + i.address6;
                if (i.dhcp && !bare)
                    section += "|dhcp=server";
                for (const auto &[name, value] : {std::pair("range", i.range), {"mac", i.mac}, {"gateway", i.gateway}, {"gateway6", i.gateway6}})
                    if (!value.isEmpty() && !bare)
                        section += QString("|%1=%2").arg(name, value);
                section += '\n';
            }
            for (const Way &w : d.ways) {
                const Way back = way(d.id, w.to, w.from);
                const bool same = back.settings == w.settings;
                if (!w.settings.isEmpty() && (!same || w.from < w.to))
                    section += QString("%1|%2|%3|%4\n").arg(same ? "-path" : "-oneway", w.from, w.to, w.settings.join('|'));
            }
            for (const Route &r : routes)
                if (r.router == d.id)
                    section += "-route|" + routeWords(r).join('|') + '\n';
            for (const int i : rulesOf(d.id))
                section += "-rule|" + ruleWords(rules[i]).join('|') + '\n';
            if (d.otherwise != "allow")
                section += "-otherwise|" + d.otherwise + '\n';
            for (const Flow &flow : d.flows)
                section += "-send|" + flowWords(flow).join('|') + '\n';
            for (const QStringList &words : d.listeners)
                section += "-listen|" + words.join('|') + '\n';
            for (const Flow &f : d.forwards)
                section += "-forward|" + forwardWords(f).join('|') + '\n';
            for (const Iface &i : d.ifaces)
                for (const End &other : i.dhcp ? lan({d.id, i.name}) : QList<End>())
                    if (const Iface *host = iface(other); !host->reserved.isEmpty() && find(other.device)->type == MCF_HOST)
                        section += QString("-reserve|%1.%2|%3\n").arg(find(other.device)->name, host->name, host->reserved);
            layout += QString("%1|%2|%3\n").arg(d.name).arg(d.at.x()).arg(d.at.y());
        }
        if (!section.isEmpty())
            out += QString("\n[%1]").arg(kind.section) + section;
    }
    out += "\n[links]\n";
    for (const Link &link : links) {
        QStringList field;
        for (const End &end : link.end)
            field.append(find(end.device)->type == MCF_BACKBONE ? end.iface + ".intX" :
                         find(end.device)->name + "." + (end.iface.isEmpty() ? "intX" : end.iface));
        out += (field + link.settings).join('|') + "\n";
    }
    QString costs;
    for (const Device &d : devices)
        for (const Way &w : d.ways)
            if (!w.price.isEmpty())
                costs += QString("%1|%2|%3\n").arg(w.from, w.to, w.price);
    if (!egress.isEmpty() || !costs.isEmpty())
        out += "\n[egress]                   # The price of each GB that leaves there, by destination\n";
    for (const Egress &e : egress)
        out += QString("%1.%2|%3|%4\n").arg(find(e.from.device)->name, e.from.iface, egressTo(e), e.price);
    out += costs;
    if (!events.isEmpty())
        out += "\n[events]                   # Times after the events are started\n";
    for (const Event &e : events)
        out += eventWords(e).join('|') + "\n";
    return (out + layout).toUtf8();
}

Design::Event Design::event(const QStringList &words, const mcf_topology &t) const
{
    const QString kind = words.value(1), name = words.value(kind == "traffic" ? 3 : 2);
    if (kind == "link") {
        /* The topology has the links of regions to their clouds first, and then these. */
        const int i = mcf_topology_find(&t, name.toUtf8().constData());
        const int at = i < 0 ? -1 : t.ifaces[i].link - t.region_count;
        return {words, at >= 0 && at < links.size() ? links[at].id : 0};
    }
    for (const Device &d : devices)
        if (d.name == name && (kind == "power" || kind == "traffic"))
            return {words, d.id};
    return {words, 0};
}

QString Design::endName(const Link &link) const
{
    const auto shared = [this](const End &e) { const mcf_device_type type = find(e.device)->type; return type == MCF_SWITCH || type == MCF_BACKBONE; };
    for (const End &e : link.end)
        if (!shared(e))
            return find(e.device)->name + "." + e.iface;
    int port = 0; /* ports are numbered as they are used */
    for (const Link &other : links) {
        for (const End &e : other.end) {
            port += e == link.end[0];
            if (other.id == link.id)
                break;
        }
        if (other.id == link.id)
            break;
    }
    const Device *d = find(link.end[0].device);
    return QString("%1.int%2").arg(d->type == MCF_SWITCH ? d->name : link.end[0].iface).arg(port);
}

QStringList Design::eventWords(const Event &e) const
{
    QStringList words = e.words;
    if (const Link *link = findLink(e.about))
        words[2] = endName(*link);
    else if (const Device *d = find(e.about))
        words[words[1] == "traffic" ? 3 : 2] = d->name;
    return words;
}

void Design::tidyEvents()
{
    QStringList regions;
    for (const Device &d : std::as_const(devices))
        for (const Iface &i : d.type == MCF_BACKBONE ? d.ifaces : QList<Iface>())
            regions.append(i.name);
    events.removeIf([&](const Event &e) {
        const QString kind = e.words.value(1);
        if (e.about && kind == "link")
            return !findLink(e.about);
        const Device *d = find(e.about);
        if (e.about && (!d || (kind == "power" && d->type == MCF_HOST)))
            return true;
        if (kind == "path" || kind == "oneway")
            return !regions.contains(e.words.value(2)) || !regions.contains(e.words.value(3));
        if (kind == "power" && !e.about)
            return !regions.contains(e.words.value(2));
        const QString name = e.words.value(4);
        if (kind != "traffic" || name.isEmpty() || !d)
            return false;
        bool there = false;
        for (const Flow &f : d->flows)
            there = there || f.words.value(0) == name;
        for (const QStringList &l : d->listeners)
            there = there || l.value(0) + "/" + l.value(1) == name;
        for (const Flow &f : d->forwards)
            there = there || forwardWords(f).mid(0, 2).join('/') == name;
        return !there;
    });
}

Design::Flow Design::flow(const QStringList &words) const
{
    Flow f{0, {}, words};
    const QString to = words.value(1);
    for (const Device &x : devices) {
        if (x.name == to)
            return {x.id, {}, words};
        if (x.name == to.section('.', 0, -2)) /* a longer name may still fit whole */
            f = {x.id, "." + to.section('.', -1), words};
        if (x.type == MCF_ROUTER && x.name == to.section('.', 0, -3) && iface({x.id, to.section('.', -2)}))
            f = {x.id, "." + to.section('.', -2), words};
    }
    return f;
}

QStringList Design::flowWords(const Flow &flow) const
{
    QStringList words = flow.words;
    if (const Device *d = find(flow.to))
        words[1] = d->name + flow.iface;
    return words;
}

QStringList Design::forwardWords(const Flow &f) const
{
    const QStringList words = flowWords(f);
    return {words[2], words[3], words[1], words[4]};
}

Design::Flow Design::forward(const QStringList &words) const { return flow({QString(), words[2], words[0], words[1], words[3]}); }

void Design::setEgress(const End &from, const QString &before, const QString &to, const QString &price)
{
    qsizetype last = egress.size();
    for (qsizetype i = 0; i < egress.size(); i++) {
        if (!(egress[i].from == from))
            continue;
        const QString now = egressTo(egress[i]);
        if (now == (before.isEmpty() ? to : before) && (now == "default") == (to == "default")) {
            egress[i].to = flow({QString(), to});
            egress[i].price = price;
            return;
        }
        if (now == "default" && last == egress.size())
            last = i; /* the default stays behind all others */
    }
    egress.insert(last, {from, flow({QString(), to}), price});
    if (!before.isEmpty() && before != to)
        removeEgress(from, before);
}

void Design::removeEgress(const End &from, const QString &to)
{
    egress.removeIf([&](const Egress &e) { return e.from == from && egressTo(e) == to; });
}

/* Those of interfaces and devices that are gone go too. */
void Design::tidyEgress()
{
    egress.removeIf([this](const Egress &e) { return !iface(e.from) || (e.to.to && !find(e.to.to)); });
}

QString Design::problem() const
{
    static const QRegularExpression lineNumber("\\Aline [0-9]+: "), name("\\A[A-Za-z0-9][A-Za-z0-9._-]*\\z");
    quint32 ip;
    int prefix;
    /* These have better explanations here, or would change the file's meaning. */
    for (const Device &d : devices) {
        QString title = d.label.isEmpty() ? d.name : d.label;
        if (!name.match(d.name).hasMatch() || d.name.endsWith('.'))
            return QObject::tr("The name of %1 can only have letters, digits, dots, hyphens and underscores, and "
                               "must start with a letter or digit.").arg(title);
        for (const Iface &i : d.ifaces) {
            if ((d.type == MCF_TEST || d.type == MCF_BACKBONE || (d.type == MCF_ROUTER && !i.nat && !onlyVlans(d, i))) && !readAddress(i.address, &ip, &prefix))
                return QObject::tr("%1 needs an address like 192.168.0.1/24.").arg(d.type == MCF_BACKBONE ? i.name : title);
            if (!i.reserved.isEmpty() && !readAddress(i.reserved, &ip, nullptr))
                return QObject::tr("Write the reserved address of %1 like 192.168.0.10, or leave it empty.").arg(title);
        }
    }
    auto t = QSharedPointer<mcf_topology>::create();
    if (mcf_topology_parse(t.data(), text().constData()))
        return QString();
    QString error = QString::fromUtf8(t->error).remove(lineNumber);
    return error.left(1).toUpper() + error.mid(1) + ".";
}

/* --- Finding things ------------------------------------------------------------ */

const Design::Device *Design::find(int id) const
{
    for (const Device &d : devices)
        if (d.id == id)
            return &d;
    return nullptr;
}

const Design::Iface *Design::iface(const End &end) const
{
    if (const Device *d = find(end.device))
        for (const Iface &i : d->ifaces)
            if (i.name == end.iface)
                return &i;
    return nullptr;
}

/* These must not reuse the ones above, since a copy of the design may share
 * its lists until they are opened for writing. */
Design::Device *Design::find(int id)
{
    for (Device &d : devices)
        if (d.id == id)
            return &d;
    return nullptr;
}

Design::Iface *Design::iface(const End &end)
{
    if (Device *d = find(end.device))
        for (Iface &i : d->ifaces)
            if (i.name == end.iface)
                return &i;
    return nullptr;
}

const Design::Link *Design::findLink(int id) const
{
    for (const Link &link : links)
        if (link.id == id)
            return &link;
    return nullptr;
}

/* The interfaces that share a network with this one, itself included, and the
 * switches between them. 'from' can also be a switch. */
QList<Design::End> Design::lan(const End &from, QList<int> *between) const
{
    QList<End> found;
    QList<std::pair<int, int>> switches; /* and which VLAN there */
    const auto isRouter = [this](const End &end) { return find(end.device)->type == MCF_ROUTER; };
    /* Something that a frame of this VLAN gets to by a link, or where it starts. */
    auto visit = [&](End end, int vlan, bool tagged) {
        if (find(end.device)->type == MCF_SWITCH) {
            if (!switches.contains(std::pair(end.device, vlan)))
                switches.append({end.device, vlan});
            return;
        }
        if (tagged && isRouter(end))
            end.iface += QString(".%1").arg(vlan);
        if (!found.contains(end) && (!tagged || (isRouter(end) && iface(end)))) /* a VM must know its VLANs itself */
            found.append(end);
    };
    visit(from, 1, false);
    /* Everything linked to those, until there is nothing new. A region has any number of links, as a switch. */
    for (qsizetype i = 0, s = 0; i < found.size() || s < switches.size();) {
        const bool atSwitch = i == found.size();
        End here = atSwitch ? End{switches[s].first, QString()} : found[i++];
        int vlan = atSwitch ? switches[s++].second : isRouter(here) ? vlanOf(here.iface) : 0;
        const bool part = !atSwitch && vlan;
        if (part)
            here.iface = here.iface.section('.', 0, 0);
        for (const Link &link : links) {
            const QString setting = link.vlans();
            const bool trunk = setting.startsWith("trunk=");
            const int on = atSwitch || part ? vlan : trunk ? 1 : qMax(1, setting.section('=', 1).toInt());
            for (int k = 0; k < 2; k++)
                if ((atSwitch ? link.end[k].device == here.device : link.end[k] == here) && link.carries(on) && (trunk || !part))
                    visit(link.end[!k], on, trunk && on != 1);
        }
    }
    for (const auto &[device, vlan] : std::as_const(switches))
        if (between && !between->contains(device))
            between->append(device);
    return found;
}

const Design::Iface *Design::dhcpFor(const End &host) const
{
    for (const End &end : lan(host))
        if (const Iface *i = iface(end); i && i->dhcp)
            return i;
    return nullptr;
}

/* --- Addresses ------------------------------------------------------------------- */

static quint32 maskOf(int prefix) { return ~0u << (32 - prefix); }

/* Such as "10.0.2.0/24" for "10.0.2.1/24". */
static bool readAddress6(const QString &text, mcf_ip6 *ip, int *bits)
{
    return mcf_ip6_read_prefix(text.toLatin1().constData(), ip, bits) && *bits >= 16 && *bits <= 126;
}

static QString address6Text(const mcf_ip6 &ip, int bits)
{
    char text[MCF_IP6_TEXT];
    mcf_ip6_format(text, &ip);
    return QString("%1/%2").arg(text).arg(bits);
}

/* A route is for IPv6 if its next router is. */
static bool isSix(const QStringList &route) { return route.value(1).contains(':'); }
static const QString &addressFor(const Design::Iface &i, bool six) { return six ? i.address6 : i.address; }

static QString subnetOf(const QString &address)
{
    mcf_ip6 six;
    int bits;
    if (address.contains(':'))
        return readAddress6(address, &six, &bits) ? address6Text(mcf_ip6_network(&six, bits), bits) : QString();
    quint32 ip;
    int prefix;
    return readAddress(address, &ip, &prefix) ? QString("%1/%2").arg(addressText(ip & maskOf(prefix))).arg(prefix) : QString();
}

Design::Route Design::route(int router, const QStringList &words) const
{
    Route r{router, {}, {}, words};
    for (const Device &d : devices)
        for (const Iface &i : d.type == MCF_ROUTER || d.type == MCF_TEST ? d.ifaces : QList<Iface>()) {
            if (d.type == MCF_ROUTER && !r.to.device && !i.nat && subnetOf(addressFor(i, isSix(words))) == words.value(0))
                r.to = {d.id, i.name};
            if (!r.via.device && !i.nat && addressFor(i, isSix(words)).section('/', 0, 0) == words.value(1))
                r.via = {d.id, i.name};
        }
    return r;
}

QStringList Design::routeWords(const Route &r) const
{
    QStringList words = r.words;
    if (const Iface *i = iface(r.to))
        if (const QString subnet = subnetOf(addressFor(*i, isSix(r.words))); !subnet.isEmpty())
            words[0] = subnet;
    if (const Iface *i = iface(r.via))
        if (const QString address = addressFor(*i, isSix(r.words)); !address.isEmpty())
            words[1] = address.section('/', 0, 0);
    return words;
}

void Design::tidyRoutes()
{
    QList<QPair<int, QString>> seen;
    for (Route &r : routes) {
        if (r.to.device && !iface(r.to)) /* another router may be on that network, too */
            if (const End other = route(r.router, r.words).to; other.device)
                r.to = other;
        r.words = routeWords(r); /* as they are now, for when its network is gone */
    }
    routes.removeIf([&](const Route &r) {
        const Device *router = find(r.router);
        if (!router || (r.to.device && !iface(r.to)) || (r.via.device && !iface(r.via)))
            return true;
        const QStringList words = routeWords(r);
        const bool six = isSix(words);
        bool near = false, itself = false;
        if (six && ((r.via.device && iface(r.via)->address6.isEmpty()) || (r.to.device && iface(r.to)->address6.isEmpty())))
            return true;
        for (const Iface &i : router->ifaces) {
            quint32 ip, next;
            int prefix;
            mcf_ip6 ip6, next6;
            if (six) {
                if (i.nat || !readAddress6(i.address6, &ip6, &prefix))
                    continue;
                itself = itself || subnetOf(i.address6) == words[0];
                near = near || (r.via.device ? lan({router->id, i.name}).contains(r.via) :
                                               mcf_ip6_read(words[1].toLatin1().constData(), &next6) && mcf_ip6_near(&ip6, &next6, prefix));
                continue;
            }
            if (i.nat || !readAddress(i.address, &ip, &prefix)) /* it is being typed */
                continue;
            itself = itself || subnetOf(i.address) == words[0];
            near = near || (r.via.device ? lan({router->id, i.name}).contains(r.via) :
                                           readAddress(words[1], &next, nullptr) && !((ip ^ next) & maskOf(prefix)));
        }
        const QPair<int, QString> now(r.router, words[0]);
        if (!near || itself || seen.contains(now))
            return true;
        seen.append(now);
        return false;
    });
}

Design::Place Design::place(const QString &name) const
{
    Place p{flow({QString(), name}), {}, name.contains(':')};
    for (const Device &d : p.device.to ? QList<Device>() : devices)
        for (const Iface &i : d.type == MCF_ROUTER ? d.ifaces : QList<Iface>())
            if (!p.network.device && !i.nat && subnetOf(addressFor(i, p.six)) == name)
                p.network = {d.id, i.name};
    return p;
}

QString Design::placeName(const Place &p) const
{
    const Iface *i = iface(p.network);
    const QString subnet = i ? subnetOf(addressFor(*i, p.six)) : QString();
    return subnet.isEmpty() ? flowWords(p.device)[1] : subnet;
}

Design::Rule Design::rule(int router, const QStringList &words) const { return {router, place(words[1]), place(words[2]), words[0], words[3]}; }

QStringList Design::ruleWords(const Rule &r) const { return {r.verdict, placeName(r.from), placeName(r.to), r.service}; }

QList<int> Design::rulesOf(int router) const
{
    QList<int> found;
    for (int i = 0; i < rules.size(); i++)
        if (rules[i].router == router)
            found.append(i);
    return found;
}

void Design::tidyRules()
{
    rules.removeIf([this](const Rule &r) {
        const auto gone = [this](const Place &p) { return p.device.to && !find(p.device.to); };
        return !find(r.router) || gone(r.from) || gone(r.to);
    });
    for (Rule &r : rules)
        for (Place *p : {&r.from, &r.to}) {
            p->device.words = QStringList{QString(), placeName(*p)}; /* a network keeps its address when its router is gone */
            if (!iface(p->network))
                p->network = End();
        }
}

void Design::fillRoutes(const mcf_topology &t)
{
    auto all = QSharedPointer<mcf_manual_routes>::create();
    if (!mcf_routing_fill(&t, all.data()))
        return;
    routes.clear();
    for (int i = 0; i < all->count; i++) {
        const mcf_manual_route &r = all->list[i];
        char subnet[MCF_IP6_TEXT + 4], via[MCF_IP6_TEXT];
        mcf_route_format(subnet, via, &r);
        for (const Device &d : std::as_const(devices))
            if (d.name == QString::fromUtf8(t.devices[r.device].name))
                routes.append(route(d.id, {QString::fromUtf8(subnet), QString::fromUtf8(via)}));
    }
}

/* A subnet, by its first usable address, that no router uses. */
QString Design::freeSubnet(int prefix) const
{
    quint32 start = prefix == 30 ? 0x0A000000 : 0xC0A80000; /* 10.0.0.0 or 192.168.0.0 */
    for (quint32 n = 0; n < 256; n++) {
        quint32 net = start + n * 256, ip;
        bool used = false;
        int other;
        for (const Device &d : devices)
            for (const Iface &i : d.ifaces)
                if (gateway(d.type) && readAddress(i.address, &ip, &other))
                    used = used || !((ip ^ net) & maskOf(qMin(24, other)));
        if (!used)
            return QString("%1/%2").arg(addressText(net + 1)).arg(prefix);
    }
    return QString();
}

/* The addresses that a router's DHCP server gives out. */
static bool dhcpRange(const Design::Iface &i, quint32 *first, quint32 *last)
{
    quint32 ip;
    int prefix;
    if (!i.dhcp || !readAddress(i.address, &ip, &prefix))
        return false;
    if (!i.range.isEmpty())
        return readAddress(i.range.section('-', 0, 0), first, nullptr) &&
               readAddress(i.range.section('-', 1), last, nullptr);
    quint32 size = ~maskOf(prefix) + 1, net = ip & maskOf(prefix); /* as the topology reader does */
    *first = net + size / 2;
    *last = net + size - 2;
    if (ip == *first)
        ++*first;
    else if (ip > *first)
        *last = ip - 1;
    return true;
}

/* Gives everything on a network an address in the subnet of one of its
 * interfaces. Those that fit already are left alone, and the others keep the
 * last part of their address if they can. */
void Design::settle(const End &reference)
{
    Iface *r = iface(reference);
    quint32 ip, first = 0, last = 0;
    int prefix;
    if (!r || !readAddress(r->address, &ip, &prefix))
        return;
    const quint32 mask = maskOf(prefix), net = ip & mask;
    const QList<End> all = lan(reference);
    if (!r->range.isEmpty() && (!dhcpRange(*r, &first, &last) || (first ^ net) & mask || (last ^ net) & mask ||
                                (ip >= first && ip <= last)))
        r->range.clear();

    bool full = false;
    QList<quint32> taken{ip};
    QList<std::pair<quint32, quint32>> ranges;
    auto fits = [&](quint32 x) {
        return !((x ^ net) & mask) && (x & ~mask) && (x & ~mask) != ~mask && !taken.contains(x) &&
               std::none_of(ranges.cbegin(), ranges.cend(),
                            [x](const std::pair<quint32, quint32> &range) { return x >= range.first && x <= range.second; });
    };
    /* Returns an address that fits, as much like the old one as possible, or 0. */
    auto choose = [&](const QString &old, quint32 start) -> quint32 {
        quint32 was = 0;
        if (readAddress(old.section('/', 0, 0), &was, nullptr) && fits(net | (was & ~mask)))
            return net | (was & ~mask);
        for (quint32 n = start; n < ~mask; n++)
            if (fits(net + n))
                return net + n;
        for (quint32 n = 1; n < start && n < ~mask; n++)
            if (fits(net + n))
                return net + n;
        return 0;
    };
    auto move = [&](Iface *i, quint32 start) {
        quint32 to = choose(i->address, start);
        full = full || !to;
        QString address = QString("%1/%2").arg(addressText(to)).arg(prefix);
        if (!to || i->address == address) {
            taken.append(to);
            return;
        }
        i->address = address;
        i->range.clear();
        taken.append(to);
    };

    bool served = false;
    auto serve = [&](Iface *i) {
        if (!dhcpRange(*i, &first, &last))
            return;
        i->dhcp = served = first <= last; /* or there is nothing to give out */
        if (served)
            ranges.append({first, last});
    };
    serve(r);
    for (const End &end : all) {
        Iface *i = iface(end);
        if (end == reference || !gateway(find(end.device)->type))
            continue;
        move(i, 1);
        i->dhcp = i->dhcp && !served;
        serve(i);
        /* If it would give out an address that a router has, the first router
         * does it instead, whose range leaves out its own address. */
        if (i->dhcp && std::any_of(taken.cbegin(), taken.cend(), [&](quint32 x) { return x >= first && x <= last; })) {
            i->dhcp = false;
            r->dhcp = gateway(find(reference.device)->type);
            settle(reference);
            return;
        }
    }
    for (const End &end : all) {
        Iface *i = iface(end);
        if (find(end.device)->type != MCF_HOST || i->reserved.isEmpty() || !served)
            continue;
        quint32 to = choose(i->reserved, 10);
        i->reserved = to ? addressText(to) : QString();
        taken.append(to);
    }
    for (const End &end : all) {
        Iface *i = iface(end);
        if (find(end.device)->type != MCF_TEST)
            continue;
        if (!(end == reference))
            move(i, 10);
        quint32 gateway, own;
        int ignored;
        if (!i->gateway.isEmpty() && readAddress(i->address, &own, &ignored) &&
            (!readAddress(i->gateway, &gateway, nullptr) || (gateway ^ net) & mask || gateway == own))
            i->gateway.clear();
    }
    /* On a small network, DHCP may leave too few addresses for the others. */
    if (full && served) {
        for (const End &end : all)
            iface(end)->dhcp = false;
        settle(reference);
        return;
    }
    /* A test host that chose the subnet may be in the router's DHCP range. */
    if (find(reference.device)->type == MCF_TEST)
        for (const End &end : all)
            if (gateway(find(end.device)->type)) {
                settle(end);
                break;
            }
}

void Design::setAddress(const End &router, const QString &address)
{
    if (Iface *i = iface(router)) {
        i->address = address;
        settle(router);
    }
}

/* --- IPv6 addresses ------------------------------------------------------------------ */

QList<Design::End> Design::withAddress() const
{
    QList<End> all;
    for (const Device &d : devices)
        for (const Iface &i : d.type == MCF_ROUTER || d.type == MCF_TEST ? d.ifaces : QList<Iface>()) {
            const QList<End> there = d.type == MCF_TEST ? lan({d.id, i.name}) : QList<End>();
            const bool cloud = std::any_of(there.cbegin(), there.cend(), [this](const End &e) { return find(e.device)->type == MCF_BACKBONE; });
            if (!i.nat && !i.address.isEmpty() && !cloud) /* clouds have no IPv6 yet */
                all.append({d.id, i.name});
        }
    return all;
}

bool Design::hasIpv6() const
{
    const QList<End> all = withAddress();
    return std::any_of(all.cbegin(), all.cend(), [this](const End &e) { return !iface(e)->address6.isEmpty(); });
}

/* Where test hosts begin, so that routers have the first addresses. */
enum { FIRST_TESTER = 0x10 };

/* Gives the others on a network the prefix of this one. They keep the rest of their address
 * if they can. */
void Design::join6(const End &reference, const QList<End> &wanting)
{
    mcf_ip6 net, ip;
    int bits, own;
    if (!readAddress6(iface(reference)->address6, &ip, &bits))
        return;
    net = mcf_ip6_network(&ip, bits);
    QList<QByteArray> taken{QByteArray(reinterpret_cast<const char *>(ip.b), 16)};
    const QList<End> all = lan(reference), routers = withAddress();
    for (const End &end : all) {
        if (end == reference || !routers.contains(end) || (iface(end)->address6.isEmpty() && !wanting.contains(end)))
            continue;
        const auto fits = [&] { return !mcf_ip6_same(&ip, &net) && !taken.contains(QByteArray(reinterpret_cast<const char *>(ip.b), 16)); };
        const bool had = readAddress6(iface(end)->address6, &ip, &own);
        for (int k = 0; had && k < 128; k++)
            if (k < bits)
                ip.b[k / 8] = uint8_t((ip.b[k / 8] & ~(0x80 >> k % 8)) | (net.b[k / 8] & (0x80 >> k % 8)));
        for (int n = find(end.device)->type == MCF_TEST ? FIRST_TESTER : 1; !had || !fits(); n++) {
            ip = net;
            ip.b[15] = uint8_t(ip.b[15] | (n & 0xFF));
            if (fits() || n == 255)
                break;
        }
        taken.append(QByteArray(reinterpret_cast<const char *>(ip.b), 16));
        const QString address = address6Text(ip, bits);
        if (iface(end)->address6 != address)
            iface(end)->gateway6.clear();
        iface(end)->address6 = address;
    }
}

/* Makes every network have one prefix, which no other has. Those 'wanting' an address get one. */
void Design::settle6(const QList<End> &wanting)
{
    struct Prefix { mcf_ip6 ip; int bits; };
    QList<Prefix> used;
    QList<End> done;
    const auto isFree = [&](const mcf_ip6 &ip, int bits) {
        return std::none_of(used.cbegin(), used.cend(), [&](const Prefix &x) { return mcf_ip6_near(&x.ip, &ip, qMin(x.bits, bits)); });
    };
    const QList<End> routers = withAddress();
    QList<End> later; /* these need a new prefix, once it is known which ones are used */
    for (const End &end : routers) {
        if (done.contains(end))
            continue;
        const QList<End> all = lan(end);
        done += all;
        End reference, wants;
        mcf_ip6 ip;
        int bits;
        for (const End &e : all) {
            if (!routers.contains(e))
                continue;
            const auto better = [&](const End &than) { /* a router decides, if there is one */
                return !than.device || (find(than.device)->type == MCF_TEST && find(e.device)->type == MCF_ROUTER); };
            if (better(reference) && readAddress6(iface(e)->address6, &ip, &bits) && isFree(ip, bits))
                reference = e;
            if (better(wants) && (wanting.contains(e) || !iface(e)->address6.isEmpty()))
                wants = e;
        }
        if (reference.device) {
            readAddress6(iface(reference)->address6, &ip, &bits);
            used.append({ip, bits});
            join6(reference, wanting);
        } else if (wants.device) {
            later.append(wants);
        }
    }
    for (const End &end : std::as_const(later))
        for (int n = 1; n < 0x10000; n++) {
            const mcf_ip6 ip = {{0xFD, 0, uint8_t(n >> 8), uint8_t(n), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                 uint8_t(find(end.device)->type == MCF_TEST ? FIRST_TESTER : 1)}};
            if (!isFree(ip, 64))
                continue;
            used.append({ip, 64});
            iface(end)->address6 = address6Text(ip, 64);
            join6(end, wanting);
            break;
        }
}

void Design::setIpv6(bool on)
{
    const QList<End> all = withAddress();
    if (on)
        settle6(all);
    for (const End &end : on ? QList<End>() : all) {
        iface(end)->address6.clear();
        iface(end)->gateway6.clear();
    }
}

void Design::setAddress6(const End &router, const QString &address)
{
    if (Iface *i = iface(router)) {
        i->address6 = address;
        i->gateway6.clear(); /* the router there is used */
        join6(router, {});
    }
}

void Design::tidyIpv6(const Design &before)
{
    const QList<End> was = before.withAddress(), is = withAddress();
    const auto cables = [](const Design &d) {
        QStringList all;
        for (const Link &l : d.links)
            all.append(QString("%1.%2 %3.%4 %5").arg(l.end[0].device).arg(l.end[0].iface).arg(l.end[1].device).arg(l.end[1].iface, l.vlans()));
        return all;
    };
    if (!before.hasIpv6() || (was == is && cables(before) == cables(*this)))
        return;
    const bool all = std::none_of(was.cbegin(), was.cend(), [&](const End &e) { return before.iface(e)->address6.isEmpty(); });
    QList<End> wanting;
    for (const End &e : is)
        if (all && !was.contains(e))
            wanting.append(e);
    settle6(wanting);
}

void Design::setDhcp(const End &router, bool on)
{
    for (const End &end : lan(router))
        if (Iface *i = iface(end); gateway(find(end.device)->type))
            i->dhcp = on && end == router;
    settle(router);
}

void Design::setInternet(int router, bool on)
{
    Device *d = find(router);
    d->ifaces.removeIf([](const Iface &i) { return i.nat; });
    tidyEgress();
    if (!on)
        return;
    Iface i;
    for (int n = 1; i.name.isEmpty() || iface({router, i.name}); n++)
        i.name = QString("int%1").arg(n);
    i.nat = true;
    d->ifaces.append(i);
}

/* --- VLANs --------------------------------------------------------------------------- */

int Design::vlanOf(const QString &iface) { return iface.section('.', 1, 1).toInt(); }

QString Design::Link::vlans() const
{
    for (const QString &s : settings)
        if (mcf_is_vlan_setting(s.toUtf8().constData()))
            return s;
    return QString();
}

bool Design::Link::carries(int vlan) const
{
    const QString setting = vlans(), value = setting.section('=', 1);
    return setting.startsWith("trunk=") ? value == "all" || value.split(',').contains(QString::number(vlan)) :
                                          vlan == (setting.isEmpty() ? 1 : value.toInt());
}

QList<int> Design::vlansInUse() const
{
    QList<int> all;
    for (const Link &link : links)
        for (const QString &number : link.vlans().section('=', 1).split(','))
            all.append(number.toInt());
    for (const Device &d : devices)
        for (const Iface &i : d.type == MCF_ROUTER ? d.ifaces : QList<Iface>())
            all.append(vlanOf(i.name));
    std::sort(all.begin(), all.end());
    all.erase(std::unique(all.begin(), all.end()), all.end());
    all.removeIf([](int vlan) { return vlan < 2; });
    return all;
}

void Design::rejoin()
{
    separate();
    QList<End> done;
    const QList<Device> all = devices;
    for (const Device &d : all)
        for (const Iface &i : gateway(d.type) ? d.ifaces : QList<Iface>()) {
            const End end{d.id, i.name};
            quint32 ip;
            int prefix;
            if (done.contains(end) || (i.nat && d.type == MCF_ROUTER) || !readAddress(i.address, &ip, &prefix))
                continue;
            done += lan(end);
            settle(end);
        }
}

void Design::setVlans(int id, const QString &setting)
{
    for (Link &link : links)
        if (link.id == id) {
            link.settings.removeIf([](const QString &s) { return mcf_is_vlan_setting(s.toUtf8().constData()); });
            if (!setting.isEmpty())
                link.settings.prepend(setting);
        }
    rejoin();
}

QString Design::addVlan(const End &router, int vlan)
{
    const End end{router.device, QString("%1.%2").arg(router.iface).arg(vlan)};
    const Link *link = nullptr;
    for (const Link &l : std::as_const(links))
        for (int k = 0; k < 2; k++)
            if (l.end[k] == router && (find(l.end[!k].device)->type == MCF_SWITCH || find(l.end[!k].device)->type == MCF_ROUTER))
                link = &l;
    if (!link)
        return QObject::tr("Link %1 to a switch first. Only a switch can put devices in VLANs.").arg(router.iface);
    if (vlan < 2 || vlan > MCF_LAST_VLAN)
        return vlan == 1 ? QObject::tr("%1 itself is in VLAN 1. Choose another number.").arg(router.iface) :
                           QObject::tr("Choose a VLAN from 2 to %1.").arg(int(MCF_LAST_VLAN));
    if (iface(end))
        return QObject::tr("%1 has VLAN %2 already.").arg(router.iface).arg(vlan);
    const QString before = link->vlans();
    const int id = link->id;
    Iface i;
    i.name = end.iface;
    i.address = freeSubnet(24);
    Device *d = find(router.device);
    qsizetype at = 0;
    for (qsizetype k = 0; k < d->ifaces.size(); k++) /* after the interface itself, in the order of their numbers */
        if (d->ifaces[k].name == router.iface || (d->ifaces[k].name.startsWith(router.iface + ".") && vlanOf(d->ifaces[k].name) < vlan))
            at = k + 1;
    d->ifaces.insert(at, i);
    for (Link &l : links)
        if (l.id == id && (!before.startsWith("trunk=") || !l.carries(vlan))) {
            l.settings.removeAll(before);
            l.settings.prepend(before.startsWith("trunk=") ? QString("%1,%2").arg(before).arg(vlan) : QString("trunk=all"));
        }
    /* The others there keep their subnet, if a router has given them one. */
    End other;
    const QList<End> all = lan(end);
    for (const End &e : all)
        if (!(e == end) && !other.device && gateway(find(e.device)->type))
            other = e;
    if (!other.device)
        iface(end)->dhcp = true;
    settle(other.device ? other : end);
    rejoin();
    return QString();
}

void Design::removeVlan(const End &router)
{
    if (Device *d = find(router.device))
        d->ifaces.removeIf([&router](const Iface &i) { return i.name == router.iface; });
    tidyEgress();
}

/* --- Changing the drawing ------------------------------------------------------------ */

int Design::add(mcf_device_type type, const QPoint &at)
{
    Device d;
    d.id = next++;
    d.type = type;
    d.at = at;
    for (const Kind &kind : kinds)
        for (int n = 1; kind.type == type && d.name.isEmpty(); n++) {
            QString name = QString("%1%2").arg(kind.name).arg(n);
            if (std::none_of(devices.cbegin(), devices.cend(), [&name](const Device &x) {
                    return x.name.compare(name, Qt::CaseInsensitive) == 0; })) {
                d.name = name;
                d.label = QString("%1 %2").arg(typeName(type)).arg(n);
            }
        }
    if (type == MCF_TEST) /* so that others can send to it at once */
        for (const char *kind : {"udp", "tcp"})
            d.listeners.append({kind, QString::number(MCF_TRAFFIC_PORT)});
    if (type == MCF_HOST || type == MCF_TEST) {
        Iface i;
        i.name = "int1";
        if (type == MCF_TEST)
            i.address = "192.168.0.10/24"; /* until it is linked to a network */
        d.ifaces.append(i);
    }
    devices.append(d);
    return d.id;
}

/* A router's interface goes with its link. */
void Design::removeLink(const Link &link)
{
    int id = link.id;
    const End ends[2] = {link.end[0], link.end[1]};
    links.removeIf([id](const Link &x) { return x.id == id; });
    for (const End &end : ends)
        if (Device *d = find(end.device); d && d->type == MCF_ROUTER)
            d->ifaces.removeIf([&end](const Iface &i) { return i.name == end.iface || i.name.startsWith(end.iface + "."); });
    tidyEgress();
}

void Design::remove(int id)
{
    const QList<Link> before = links;
    for (const Link &link : before)
        if (link.id == id || link.end[0].device == id || link.end[1].device == id)
            removeLink(link);
    devices.removeIf([id](const Device &d) { return d.id == id; });
    for (Device &d : devices)
        for (QList<Flow> *all : {&d.flows, &d.forwards})
            all->removeIf([id](const Flow &f) { return f.to == id; });
    tidyEgress();
    separate();
}

/* When a network was split in two, both parts have the same subnet. Gives the
 * second one another. */
void Design::separate()
{
    QList<End> routers;
    for (const Device &d : std::as_const(devices))
        for (const Iface &i : gateway(d.type) ? d.ifaces : QList<Iface>())
            if (!i.nat || d.type == MCF_BACKBONE)
                routers.append({d.id, i.name});
    for (int b = 1; b < routers.size(); b++)
        for (int a = 0; a < b; a++) {
            quint32 one, two;
            int prefix, other;
            if (!readAddress(iface(routers[a])->address, &one, &prefix) ||
                !readAddress(iface(routers[b])->address, &two, &other) || (one ^ two) & maskOf(qMin(prefix, other)))
                continue;
            const QList<End> all = lan(routers[b]);
            if (all.contains(routers[a]))
                continue;
            iface(routers[b])->address = freeSubnet(24);
            iface(routers[b])->dhcp = true;
            settle(routers[b]);
            break;
        }
}

QString Design::addRegion(int cloud, const QString &name)
{
    static const QRegularExpression good("\\A[A-Za-z0-9][A-Za-z0-9._-]{0,39}\\z");
    Device *d = find(cloud);
    if (!good.match(name).hasMatch() || name.endsWith('.') || name == "internet" || name == "default")
        return QObject::tr("The name of a region can only have letters, digits, dots, hyphens and underscores.");
    for (const Device &x : std::as_const(devices)) {
        bool used = x.name.compare(name, Qt::CaseInsensitive) == 0;
        for (const Iface &i : x.type == MCF_BACKBONE ? x.ifaces : QList<Iface>())
            used = used || i.name.compare(name, Qt::CaseInsensitive) == 0;
        if (used)
            return QObject::tr("There is already something called %1.").arg(name);
    }
    Iface region;
    region.name = name;
    region.address = freeSubnet(24);
    region.dhcp = true;
    d = find(cloud);
    d->ifaces.append(region);
    const QList<Iface> all = d->ifaces;
    const auto learn = [&](const QString &from, const QString &to) {
        const double price = CloudCatalog::price(from, to);
        setWay(cloud, {from, to, CloudCatalog::settings(from, to), price < 0 ? QString() : QString::number(price, 'g', 10)});
    };
    for (const Iface &other : all) {
        learn(name, other.name);
        if (other.name != name)
            learn(other.name, name);
    }
    learn(name, "internet");
    return QString();
}

void Design::removeRegion(int cloud, const QString &name)
{
    links.removeIf([&](const Link &l) { return l.end[0] == End{cloud, name} || l.end[1] == End{cloud, name}; });
    Device *d = find(cloud);
    d->ifaces.removeIf([&](const Iface &i) { return i.name == name; });
    d->ways.removeIf([&](const Way &w) { return w.from == name || w.to == name; });
}

Design::Way Design::way(int cloud, const QString &from, const QString &to) const
{
    for (const Way &w : find(cloud)->ways)
        if (w.from == from && w.to == to)
            return w;
    return {from, to, {}, {}};
}

void Design::setWay(int cloud, const Way &way)
{
    Device *d = find(cloud);
    d->ways.removeIf([&](const Way &w) { return w.from == way.from && w.to == way.to; });
    if (!way.settings.isEmpty() || !way.price.isEmpty())
        d->ways.append(way);
    /* In a fixed order, so that a file is written in the same way each time. */
    const auto place = [d](const QString &name) {
        for (int i = 0; i < d->ifaces.size(); i++)
            if (d->ifaces[i].name == name)
                return i;
        return -1; /* the internet */
    };
    std::stable_sort(d->ways.begin(), d->ways.end(), [&](const Way &x, const Way &y) {
        return std::pair(place(x.from), place(x.to)) < std::pair(place(y.from), place(y.to)); });
}

QString Design::connect(int a, int b, const QString &region)
{
    const int side[2] = {a, b};
    End end[2];
    if (a == b)
        return QObject::tr("A link needs two different devices.");
    /* First see whether it is possible, without changing anything. */
    auto linked = [this](const End &e) {
        return std::any_of(links.cbegin(), links.cend(),
                           [&e](const Link &x) { return x.end[0] == e || x.end[1] == e; });
    };
    for (int k = 0; k < 2; k++) {
        const Device *d = find(side[k]);
        end[k].device = side[k];
        if (d->type == MCF_BACKBONE) {
            const mcf_device_type other = find(side[!k])->type;
            if (other != MCF_HOST && other != MCF_TEST && other != MCF_SWITCH)
                return QObject::tr("A cloud can be linked to hosts, test hosts and switches, but not yet to routers or other clouds.");
            end[k].iface = d->ifaces.size() == 1 ? d->ifaces[0].name : region;
            if (!iface(end[k]))
                return d->ifaces.isEmpty() ? QObject::tr("Add a region to %1 first: click it, and choose one on the right.").arg(d->label) :
                                             QObject::tr("Choose a region of %1 for the link.").arg(d->label);
            continue;
        }
        for (const Iface &i : d->ifaces)
            if (end[k].iface.isEmpty() && !i.nat && !(d->type == MCF_ROUTER && vlanOf(i.name)) && !linked({d->id, i.name}))
                end[k].iface = i.name;
        if (end[k].iface.isEmpty() && (d->type == MCF_HOST || d->type == MCF_TEST))
            return QObject::tr("%1 already has a link. Use a switch to connect several devices.").arg(d->label);
    }
    for (int k = 0; k < 2; k++) {
        if (find(side[k])->type != MCF_SWITCH)
            continue;
        QList<int> switches;
        const QList<End> there = lan({side[k], QString()}, &switches);
        /* Two switches must not lead to the same router either. */
        const QList<End> here = find(side[!k])->type == MCF_SWITCH ? lan({side[!k], QString()}) : QList<End>{{side[!k], {}}};
        if (switches.contains(side[!k]) || std::any_of(there.cbegin(), there.cend(), [&here](const End &e) {
                return std::any_of(here.cbegin(), here.cend(), [&e](const End &x) { return x.device == e.device; }); }))
            return QObject::tr("%1 and %2 are already on the same network. Another link would make a loop.")
                .arg(find(a)->label, find(b)->label);
    }

    /* A region already has a router, that of its cloud. */
    int regions = 0, routers = 0;
    for (int k = 0; k < 2; k++) {
        const mcf_device_type type = find(side[k])->type;
        const QList<End> there = type == MCF_SWITCH || type == MCF_BACKBONE ? lan(type == MCF_SWITCH ? End{side[k], QString()} : end[k]) : QList<End>();
        routers += type == MCF_ROUTER;
        for (const End &e : there) {
            regions += find(e.device)->type == MCF_BACKBONE;
            routers += find(e.device)->type == MCF_ROUTER;
        }
    }
    if (regions > 1 || (regions && routers))
        return QObject::tr("A region of a cloud has its own router, so it cannot share a network with another router or region.");

    bool fresh[2] = {false, false};
    for (int k = 0; k < 2; k++) {
        Device *d = find(side[k]);
        if (d->type != MCF_ROUTER || !end[k].iface.isEmpty())
            continue;
        Iface i;
        for (int n = 1; i.name.isEmpty() || iface({d->id, i.name}); n++)
            i.name = QString("int%1").arg(n);
        end[k].iface = i.name;
        d->ifaces.append(i);
        fresh[k] = true;
    }
    links.append({next++, {end[0], end[1]}, {}});

    /* Give it addresses: those of a router that was there before, or of a test
     * host if no other network uses its subnet, or new ones. */
    const QList<End> all = lan(end[0]);
    if (fresh[0] && fresh[1]) {
        iface(end[0])->address = freeSubnet(30);
        settle(end[0]);
        return QString();
    }
    End reference, tester, router;
    for (const End &e : all) {
        bool isNew = (e == end[0] && fresh[0]) || (e == end[1] && fresh[1]);
        mcf_device_type type = find(e.device)->type;
        if (type == MCF_ROUTER && isNew)
            router = e;
        else if (gateway(type) && !reference.device)
            reference = e;
        else if (type == MCF_TEST && !tester.device)
            tester = e;
    }
    bool direct = find(a)->type == MCF_ROUTER && find(b)->type == MCF_ROUTER;
    if (router.device && !dhcpFor(router))
        iface(router)->dhcp = !reference.device && !direct;
    if (!reference.device && tester.device) {
        quint32 ip, other;
        int prefix, otherPrefix;
        bool used = !readAddress(iface(tester)->address, &ip, &prefix);
        for (const Device &d : std::as_const(devices))
            for (const Iface &i : d.ifaces)
                if (!used && gateway(d.type) && readAddress(i.address, &other, &otherPrefix))
                    used = !((ip ^ other) & maskOf(qMin(prefix, otherPrefix)));
        if (!used || !router.device)
            reference = tester;
    }
    if (!reference.device && router.device) {
        iface(router)->address = freeSubnet(24);
        reference = router;
    }
    if (reference.device)
        settle(reference);
    return QString();
}

void Design::setLink(int id, const QString &name, const QString &value)
{
    for (Link &link : links) {
        if (link.id != id)
            continue;
        link.settings.removeIf([&name](const QString &s) {
            return s.startsWith(name + "=") || (name == "delay" && s.startsWith("rtt="));
        });
        if (!value.isEmpty())
            link.settings.append(name + "=" + value);
    }
}

QMap<QString, QString> Design::moves(const Design &before) const
{
    QMap<QString, QString> changed;
    for (const Device &d : before.devices)
        for (const Iface &i : d.type == MCF_HOST ? d.ifaces : QList<Iface>()) {
            QString was = d.name + "." + i.name;
            QString now = iface({d.id, i.name}) ? find(d.id)->name + "." + i.name : QString();
            if (now != was)
                changed[was] = now;
        }
    return changed;
}
