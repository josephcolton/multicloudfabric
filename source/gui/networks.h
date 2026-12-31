/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QDateTime>
#include <QList>
#include <QMap>
#include <QSet>
#include <QSharedPointer>
#include <QString>

extern "C" {
#include "core/lab.h"
}

struct HostStatus {
    bool connected = false;
    QString address, address6; /* empty until they are known */
    quint64 missed = 0; /* frames that its VM was too busy to take */
};

struct NetInfo {
    QString id, error; /* error: why its topology cannot be read */
    QSharedPointer<const mcf_topology> topology;
    QDateTime modified; /* when that was last replaced */
    QByteArray shape; /* its text without manual routes and firewall rules. While it runs, only those can change, and 'topology' has the old ones. */
    bool running = false, answering = true;
    QMap<QString, HostStatus> hosts; /* by interface, such as "client.int1" */
    QSet<QString> off, cut; /* devices that are turned off, and links with their cable out, by one end */
};

/* Reads the networks. Those that have not changed since 'before' share its
 * topologies. Does not contact the ones in 'busy'. */
QList<NetInfo> readNetworks(mcf_vm_manager manager, const QList<NetInfo> &before, const QStringList &busy);

/* An interface's full name, such as "client.int1". */
QString ifaceName(const mcf_topology &t, int iface);
/* The hosts' interfaces, in file order. */
QList<int> hostIfaces(const mcf_topology &t);
/* An address as text, such as "10.0.0.1". */
QString addressText(uint32_t ip);
/* Reads an address such as "10.0.0.1/24", or without the prefix if that is null. */
bool readAddress(const QString &text, quint32 *ip, int *prefix);
/* Whether a link can be changed by itself, unlike that of a region to its backbone. */
bool isCable(const mcf_topology &t, int link);
bool hasTestHosts(const mcf_topology &t);
/* What to call a host: its label, and its interface if it has several. */
QString hostTitle(const mcf_topology &t, int iface);
