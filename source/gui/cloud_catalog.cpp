/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/cloud_catalog.h"

#include <memory>

#include <QFile>
#include <QMap>
#include <QRegularExpression>
#include <QTemporaryDir>

/* All regions as one large cloud, which the topology reader fills in from the files. */
struct Known {
    std::unique_ptr<mcf_topology> t;
    QStringList regions;
    QMap<QString, QString> places;
};

static const char *const clouds[] = {"aws", "azure", "gcp"};

/* Copies a file, and goes back to its start. */
static bool put(QFile &from, const QString &to)
{
    QFile file(to);
    return from.open(QIODevice::ReadOnly) && file.open(QIODevice::WriteOnly) && file.write(from.readAll()) == from.size() && from.seek(0);
}

static Known load()
{
    Known known;
    QTemporaryDir folder; /* the reader wants real files */
    if (!folder.isValid())
        return known;
    QString text = "[global]\nversion=1\n[backbones]\nall|All\n-metrics|measured.metrics|delay=rtt-ms|bandwidth=kbps\n";
    QFile measured(":/clouds/measured.metrics");
    if (!put(measured, folder.filePath("measured.metrics")))
        return known;
    bool nodes = false;
    while (!measured.atEnd()) {
        const QString line = QString::fromUtf8(measured.readLine()).trimmed();
        if (line.startsWith('['))
            nodes = line == "[nodes]";
        else if (nodes && line.contains('|'))
            known.regions.append(line.section('|', 0, 0));
    }
    for (const char *cloud : clouds) {
        const QString name = QString("%1.egress").arg(cloud);
        QFile prices(":/clouds/" + name);
        if (!put(prices, folder.filePath(name)))
            continue;
        text += "-egress|" + name + "\n";
        /* The comments say where a region is: [region|us-east-1] # N. Virginia */
        static const QRegularExpression heading("^\\[region\\|([^\\]]+)\\]\\s*#\\s*(.*)$");
        while (!prices.atEnd())
            if (const auto m = heading.match(QString::fromUtf8(prices.readLine()).trimmed()); m.hasMatch())
                known.places[QString("%1.%2").arg(cloud, m.captured(1))] = m.captured(2).trimmed();
    }
    known.regions = known.regions.mid(0, MCF_MAX_REGIONS);
    for (int i = 0; i < known.regions.size(); i++)
        text += QString("-region|%1|address=10.0.%2.1/24\n").arg(known.regions[i]).arg(i);
    known.regions.sort();
    QFile file(folder.filePath("all.topology"));
    known.t = std::make_unique<mcf_topology>();
    if (!file.open(QIODevice::WriteOnly) || file.write(text.toUtf8()) < 0 || !(file.close(), true) ||
        !mcf_topology_load(known.t.get(), file.fileName().toUtf8().constData())) {
        qWarning("the known clouds cannot be read: %s", known.t->error);
        known.t.reset();
        known.regions.clear();
    }
    return known;
}

static const Known &known()
{
    static const Known all = load();
    return all;
}

static const mcf_region_path *find(const QString &from, const QString &to)
{
    return known().t ? mcf_region_price(known().t.get(), from.toUtf8().constData(), to.toUtf8().constData()) : nullptr;
}

QStringList CloudCatalog::regions() { return known().regions; }
QString CloudCatalog::place(const QString &region) { return known().places.value(region); }

QStringList CloudCatalog::settings(const QString &from, const QString &to)
{
    const mcf_region_path *path = from == to || to == "internet" ? nullptr : find(from, to);
    return path ? settingsText(path->settings) : QStringList();
}

double CloudCatalog::price(const QString &from, const QString &to)
{
    const mcf_region_path *path = find(from, to);
    if (!path && to != "internet") /* one that is not known is another cloud, to which traffic leaves */
        path = find(from, "internet");
    return path && path->has_price ? path->price : -1;
}

QStringList settingsText(const mcf_link_settings &settings)
{
    char text[200];
    mcf_settings_format(text, sizeof text, &settings);
    const QString all = QString::fromUtf8(text);
    return all.contains('=') ? all.split(' ', Qt::SkipEmptyParts) : QStringList(); /* or "no impairment" */
}

QStringList tidySettings(const QStringList &words)
{
    mcf_link_settings s{};
    for (const QString &word : words)
        mcf_settings_apply(&s, word.toUtf8().constData());
    return settingsText(s);
}
