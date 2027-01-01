/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QIcon>
#include <QList>
#include <QStringList>

extern "C" {
#include "topology/topology.h"
}

class QWidget;

/* A device that a stream can go to. */
struct FlowTarget {
    QString text, name; /* name: as in a topology file */
    QIcon icon;
};

/* All that packets of this device can go to. */
QList<FlowTarget> flowTargets(const mcf_topology &t, int device);

/* Asks for a stream of a test host. 'words' are its fields as in a topology file, such as
 * "web", "sink", "udp", "rate=5mbps"; or none for a new one. 'taken' are the names of others.
 * 'six' says whether the test host has an IPv6 address. Returns false if it was cancelled. */
bool askFlow(QWidget *parent, const QList<FlowTarget> &targets, const QStringList &taken, bool six, QStringList *words);
/* The same for a port where it counts, such as "udp", "5001". */
bool askListener(QWidget *parent, QStringList *words);

/* The same for a port that is forwarded, such as "tcp", "8080", "server", "80". */
bool askForward(QWidget *parent, const QList<FlowTarget> &targets, QStringList *words);
QString forwardText(const QStringList &words, const QString &to); /* such as "TCP port 8080 goes on to Server, port 80" */

mcf_flow readFlow(const QStringList &words); /* all zero if that is not possible */
/* What a stream does, such as "UDP to Sink, port 5001, 5 Mbps". */
QString flowText(const mcf_flow &flow, const QString &to);
QString listenerText(const QStringList &words); /* such as "Listens at UDP port 5001" */
QString sizeText(double bytes); /* such as "12 MB" */
