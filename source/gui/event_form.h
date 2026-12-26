/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QStringList>

extern "C" {
#include "topology/topology.h"
}

class QWidget;

/* Events are written as in a topology file, such as "10s", "link", "r1.int2", "down". */

QString eventTime(qint64 ms); /* such as "10s" */
/* What an event without its time does, such as "Unplug the cable: Router 1 to Router 2". */
QString eventText(const mcf_topology &t, const QStringList &what);
/* Asks for an event. 'words' are those of the present one, with its time, or none for a new
 * one. Returns false if it was cancelled. */
bool askEvent(QWidget *parent, const mcf_topology &t, QStringList *words);
