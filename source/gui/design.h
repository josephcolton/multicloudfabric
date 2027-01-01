/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QByteArray>
#include <QList>
#include <QMap>
#include <QPoint>
#include <QString>

extern "C" {
#include "topology/topology.h"
}

/*
 * A network being drawn. It can be copied, which is how changes are undone. It
 * gives devices addresses that fit as they are linked, and is saved as a
 * topology file. The regions of a cloud (a backbone) are drawn as one device, and take
 * the place of its interfaces.
 */
class Design {
public:
    struct Iface {
        QString name; /* of a router's VLAN: that of the interface with the cable and the number, like int1.10 */
        QString address; /* like 192.168.0.1/24; hosts have none */
        QString address6; /* only of a router, region or test host, like fd00:1::1/64, or empty */
        QString range, mac, gateway, gateway6;
        QString reserved; /* of a host: the address that DHCP keeps for it */
        bool dhcp = false, nat = false;
    };
    /* What a test host sends, with the words of a topology file. */
    struct Flow {
        int to = 0;     /* the device, whose name is used instead of the one in the words; or 0 */
        QString iface;  /* like ".int1", if it is needed */
        QStringList words;
    };
    /* What packets meet between regions of a cloud. */
    struct Way {
        QString from, to; /* 'to' can be the same region or "internet", for which only the price counts */
        QStringList settings; /* as in the file, such as "delay=5ms" */
        QString price; /* for each GB, or empty if it is free */
    };
    struct Device {
        int id = 0;
        mcf_device_type type = MCF_HOST;
        QString name, label;
        QPoint at; /* its middle */
        QList<Iface> ifaces; /* a switch has none here, since its ports are made as needed; a cloud has its regions */
        QList<Way> ways; /* only of a cloud, and only those that are not free or unlimited */
        QString otherwise = "allow"; /* of a router: what its firewall does with packets that fit no rule */
        QList<Flow> flows; /* these three are only for test hosts */
        QList<QStringList> listeners; /* such as "udp", "5001" */
        QList<Flow> forwards; /* ports that go on to 'to'. The words are its name (unused), the name of that, and the rest. */
    };
    struct End {
        int device = 0;
        QString iface; /* empty for a switch */
        bool operator==(const End &other) const { return device == other.device && iface == other.iface; }
    };
    struct Link {
        int id = 0;
        End end[2];
        QStringList settings; /* as in the file, such as "delay=5ms" */
        QString vlans() const; /* such as "vlan=10" or "trunk=all", or nothing */
        bool carries(int vlan) const;
    };

    /* What traffic that leaves an interface for a destination costs. */
    struct Egress {
        End from;
        Flow to; /* only its second word counts */
        QString price;
    };

    /* Something that happens a while after the timed events were started. */
    struct Event {
        QStringList words; /* as in the file, such as "10s", "link", "r1.int2", "down" */
        int about = 0;     /* the link or device, whose present name is used instead of the one in the words; or 0 */
    };

    /* What a router does with packets for a network, with manual routing. */
    struct Route {
        int router = 0;
        End to, via;      /* a router's interface on that network, and that of the next router; or none, and then */
        QStringList words; /* these count: the network or "default", and an address */
    };

    /* Where packets of a firewall rule come from or go to. */
    struct Place {
        Flow device;  /* only its second word counts */
        End network;  /* a router's interface on it, whose present address is used instead; or none */
        bool six = false; /* its IPv6 address */
    };
    struct Rule {
        int router = 0;
        Place from, to;
        QString verdict, service; /* as in the file, such as "allow" and "tcp/80" */
    };

    QString title, currency = "USD";
    mcf_routing_mode routing = MCF_BY_HOPS;
    unsigned mtu = MCF_MTU; /* of links that do not say */
    int reroute = MCF_REROUTE_MS; /* until routers notice a failure, or -1 if they never do */
    QList<Device> devices;
    QList<Link> links;
    QList<Event> events;
    bool eventsAtStart = false; /* they start together with the network */
    QList<Route> routes; /* used only with manual routing */
    QList<Rule> rules; /* of all routers together, in the order in which they count */
    QList<Egress> egress; /* in the order of the file, because the first that fits counts */

    /* Reads the text of a topology file that has no mistakes. */
    static Design read(const QString &text, const mcf_topology &t);
    QByteArray text() const;
    QString problem() const; /* why it cannot be used, or empty */

    Device *find(int id);
    const Device *find(int id) const;
    Iface *iface(const End &end);
    const Iface *iface(const End &end) const;
    const Link *findLink(int id) const;
    /* The router that gives a host its address, or null. */
    const Iface *dhcpFor(const End &host) const;

    Flow flow(const QStringList &words) const; /* finds where it goes */
    QStringList flowWords(const Flow &flow) const; /* with the present name of that */
    QStringList forwardWords(const Flow &f) const; /* such as "tcp", "8080", "server", "80" */
    Flow forward(const QStringList &words) const; /* from those */
    QString egressTo(const Egress &e) const { return flowWords(e.to)[1]; }
    /* Sets a price, and the destination too if it had another 'before'. */
    void setEgress(const End &from, const QString &before, const QString &to, const QString &price);
    void removeEgress(const End &from, const QString &to);

    /* Finds what an event is about. 't' is this design as a topology. */
    Event event(const QStringList &words, const mcf_topology &t) const;
    QStringList eventWords(const Event &e) const;
    void tidyEvents(); /* forgets those about something that is gone */

    Route route(int router, const QStringList &words) const; /* finds what those addresses belong to */
    QStringList routeWords(const Route &r) const; /* with the present addresses */
    void tidyRoutes(); /* forgets those that lead nowhere now */
    void fillRoutes(const mcf_topology &t); /* with all that are needed. 't' is this design. */

    Rule rule(int router, const QStringList &words) const; /* from its four words */
    QStringList ruleWords(const Rule &r) const;
    QList<int> rulesOf(int router) const; /* their places among all */
    void tidyRules(); /* forgets those about devices that are gone */

    int add(mcf_device_type type, const QPoint &at);
    void remove(int id); /* a device or a link */
    /* Links two devices, at this region if one is a cloud. Returns why that is not possible, or nothing. */
    QString connect(int a, int b, const QString &region = QString());
    /* Adds a region with what is known about it, or returns why that is not possible. */
    QString addRegion(int cloud, const QString &name);
    void removeRegion(int cloud, const QString &name);
    Way way(int cloud, const QString &from, const QString &to) const; /* also one that has no settings */
    void setWay(int cloud, const Way &way);
    /* Changes a router's address, and moves the others on its network along. */
    void setAddress(const End &router, const QString &address);
    /* The same for its IPv6 address, which can be empty. */
    void setAddress6(const End &router, const QString &address);
    bool hasIpv6() const; /* whether anything has such an address */
    void setIpv6(bool on); /* gives all of them one, or none */
    /* After links were changed since 'before': gives new interfaces an IPv6 address if all had one, and
     * makes them fit their networks. */
    void tidyIpv6(const Design &before);
    void setDhcp(const End &router, bool on);
    void setInternet(int router, bool on);
    static int vlanOf(const QString &iface); /* of a router: 10 for int1.10, and 0 for int1 */
    /* What a link to a switch carries: "vlan=10", "trunk=all", "trunk=10,20", or nothing for VLAN 1. */
    void setVlans(int link, const QString &setting);
    /* Gives a router's interface an address in a VLAN too, and makes its link carry that. Returns why
     * that is not possible, or nothing. */
    QString addVlan(const End &router, int vlan);
    void removeVlan(const End &router);
    QList<int> vlansInUse() const; /* without VLAN 1 */
    /* One link setting, such as "loss" and "1%". An empty value removes it. */
    void setLink(int id, const QString &name, const QString &value);

    /* Where the hosts of 'before' are now: old to new interface names, only for
     * those that changed. The new name is empty if the host is gone. */
    QMap<QString, QString> moves(const Design &before) const;

private:
    QList<End> lan(const End &from, QList<int> *switches = nullptr) const; /* from a switch: its VLAN 1 */
    QString freeSubnet(int prefix) const;
    void settle(const End &reference);
    QList<End> withAddress() const; /* the interfaces to which an IPv6 address can be given */
    void settle6(const QList<End> &wanting);
    void join6(const End &reference, const QList<End> &wanting);
    void removeLink(const Link &link);
    QString endName(const Link &link) const; /* one end, as in a topology that was read from this */
    void separate();
    void rejoin(); /* gives everything on a network addresses that fit, after VLANs were changed */
    Place place(const QString &name) const;
    QString placeName(const Place &p) const;
    void tidyEgress();

    int next = 1; /* for ids, shared by devices and links */
};

/* What a new device of this type is called, such as "Router". */
QString typeName(mcf_device_type type);
