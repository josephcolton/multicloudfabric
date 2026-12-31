/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QList>
#include <QStringList>

#include "gui/traffic_forms.h"

extern "C" {
#include "topology/topology.h"
}

class QWidget;

/* The other address of this network, for IPv6 if this is for IPv4, or the reverse; or nothing. */
QString otherNetwork(const mcf_topology &t, const QString &network);
/* The networks of all routers, such as "10.0.1.0/24 (Test Host 1)". */
QList<FlowTarget> networkChoices(const mcf_topology &t, bool six = false); /* six: their IPv6 prefixes instead */
/* Asks for a route of a router. 'words' are its network, or "default", and the address of the
 * next router, or none for a new one. 'taken' are the networks that already have a route.
 * Returns false if it was cancelled. */
bool askRoute(QWidget *parent, const mcf_topology &t, const QString &router, const QStringList &taken, QStringList *words);
