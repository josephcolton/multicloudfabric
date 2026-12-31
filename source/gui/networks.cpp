/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/networks.h"

#include <algorithm>

#include <QFileInfo>

/* The text of a topology file without what can be changed and kept while the network runs. */
static QByteArray shapeOf(const QString &path)
{
    QFile file(path);
    QByteArray shape;
    if (file.open(QIODevice::ReadOnly))
        while (!file.atEnd())
            if (const QByteArray line = file.readLine(), what = line.trimmed();
                !what.startsWith("-route") && !what.startsWith("-rule") && !what.startsWith("-otherwise"))
                shape += line;
    return shape;
}

static void addName(const char *name, void *context)
{
    static_cast<QStringList *>(context)->append(QString::fromUtf8(name));
}

/* Reads one line of a network's status, as described in the CLI's print_host. */
static void readHost(void *context, char *line)
{
    const QStringList field = QString::fromUtf8(line).split('|');
    if (field.size() == 2 && field[0] == "off")
        static_cast<NetInfo *>(context)->off.insert(field[1]);
    if (field.size() == 2 && field[0] == "cut")
        static_cast<NetInfo *>(context)->cut.insert(field[1]);
    if (field.size() == 3 && field[0] == "ipv6") { /* after its line as a host, if it is one */
        auto &hosts = static_cast<NetInfo *>(context)->hosts;
        if (hosts.contains(field[1]))
            hosts[field[1]].address6 = field[2];
    }
    if (field.size() < 5 || field[0] != "host")
        return;
    HostStatus status;
    status.connected = field[3] == "connected";
    if (field[4] != "-")
        status.address = field[4];
    status.missed = field.value(8).toULongLong();
    static_cast<NetInfo *>(context)->hosts[field[1]] = status;
}

QList<NetInfo> readNetworks(mcf_vm_manager manager, const QList<NetInfo> &before, const QStringList &busy)
{
    char path[MCF_PATH];
    QStringList names;
    QList<NetInfo> networks;
    if (mcf_path(path, "%s/networks", manager.home))
        mcf_list_dir(path, addName, &names);
    names.sort();
    for (const QString &name : std::as_const(names)) {
        QByteArray id = name.toUtf8();
        if (!mcf_path(path, "%s/networks/%s/active.topology", manager.home, id.constData()))
            continue;
        QFileInfo file(QString::fromUtf8(path));
        if (!file.exists())
            continue;
        NetInfo net;
        net.id = name;
        net.modified = file.lastModified();
        net.running = !busy.contains(name) && mcf_lab_running(&manager, id.constData());
        for (const NetInfo &old : before) {
            if (old.id != name)
                continue;
            const bool same = old.modified == net.modified;
            net.shape = same ? old.shape : shapeOf(file.filePath());
            if (same || ((net.running || old.running) && old.topology && old.shape == net.shape)) {
                net.topology = old.topology;
                net.error = old.error;
            }
        }
        if (net.shape.isEmpty())
            net.shape = shapeOf(file.filePath());
        if (!net.topology && net.error.isEmpty()) {
            auto t = QSharedPointer<mcf_topology>::create();
            if (mcf_lab_load(&manager, id.constData(), t.data()))
                net.topology = t;
            else
                net.error = QString::fromUtf8(manager.message);
        }
        if (net.running)
            net.answering = mcf_lab_request(&manager, id.constData(), "status", readHost, &net) != 0;
        networks.append(net);
    }
    return networks;
}

QString ifaceName(const mcf_topology &t, int iface)
{
    const mcf_iface &x = t.ifaces[iface];
    return QString("%1.%2").arg(QString::fromUtf8(t.devices[x.device].name), QString::fromUtf8(x.name));
}

QList<int> hostIfaces(const mcf_topology &t)
{
    QList<int> hosts;
    for (int i = 0; i < t.iface_count; i++)
        if (t.devices[t.ifaces[i].device].type == MCF_HOST && !t.ifaces[i].wildcard)
            hosts.append(i);
    return hosts;
}

QString addressText(uint32_t ip)
{
    char text[16];
    mcf_format_ip(text, ip);
    return QString::fromUtf8(text);
}

bool readAddress(const QString &text, quint32 *ip, int *prefix)
{
    QStringList parts = text.split('/'), bytes = parts[0].split('.');
    bool ok = parts.size() == (prefix ? 2 : 1) && bytes.size() == 4;
    *ip = 0;
    for (const QString &byte : std::as_const(bytes)) {
        bool number = false;
        uint value = byte.toUInt(&number);
        ok = ok && number && byte.size() <= 3 && byte[0].isDigit() && value < 256;
        *ip = *ip << 8 | (value & 255);
    }
    if (ok && prefix) {
        *prefix = parts[1].toInt(&ok);
        ok = ok && *prefix >= 8 && *prefix <= 30;
    }
    return ok;
}

bool isCable(const mcf_topology &t, int link)
{
    return t.devices[t.ifaces[t.links[link].a].device].type != MCF_BACKBONE &&
           t.devices[t.ifaces[t.links[link].b].device].type != MCF_BACKBONE;
}

bool hasTestHosts(const mcf_topology &t)
{
    return std::any_of(t.devices, t.devices + t.device_count,
                       [](const mcf_device &d) { return d.type == MCF_TEST; });
}

QString hostTitle(const mcf_topology &t, int iface)
{
    const mcf_iface &x = t.ifaces[iface];
    QString label = QString::fromUtf8(t.devices[x.device].label);
    for (int i = 0; i < t.iface_count; i++)
        if (i != iface && t.ifaces[i].device == x.device && !t.ifaces[i].wildcard)
            return QString("%1 (%2)").arg(label, QString::fromUtf8(x.name));
    return label;
}
