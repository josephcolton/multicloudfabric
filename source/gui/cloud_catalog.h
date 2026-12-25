/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QStringList>

extern "C" {
#include "topology/topology.h"
}

/* What is known about the regions of the big clouds: measured delays and bandwidths
 * between them, and what traffic costs. It comes with the program. */
namespace CloudCatalog {
QStringList regions(); /* such as "aws.us-east-1" */
QString place(const QString &region); /* such as "N. Virginia", or empty */
QStringList settings(const QString &from, const QString &to); /* such as "delay=5.9ms"; none if not known */
double price(const QString &from, const QString &to); /* for each GB, or -1; 'to' can be "internet" */
}

/* The settings of a link or path in the shortest way, such as "delay=5ms", "bandwidth=10mbps". */
QStringList tidySettings(const QStringList &words);
QStringList settingsText(const mcf_link_settings &settings);
