/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QStringList>

extern "C" {
#include "topology/topology.h"
}

class QWidget;

/* Asks for a route of a router. 'words' are its network, or "default", and the address of the
 * next router, or none for a new one. 'taken' are the networks that already have a route.
 * Returns false if it was cancelled. */
bool askRoute(QWidget *parent, const mcf_topology &t, const QString &router, const QStringList &taken, QStringList *words);
