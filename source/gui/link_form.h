/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QList>
#include <QStringList>
#include <QWidget>

extern "C" {
#include "topology/topology.h"
}

class QDoubleSpinBox;

/* The delay, jitter, loss and bandwidth of a link. */
class LinkForm : public QWidget {
    Q_OBJECT
public:
    explicit LinkForm(QWidget *parent = nullptr);
    void display(const mcf_link_settings &settings); /* does not emit 'changed' */
    /* All of them as in a topology file, such as "delay=50ms", with those that are off too. */
    QStringList settings() const;

signals:
    /* The user changed one, such as "delay" to "50ms", or to nothing. */
    void changed(const QString &name, const QString &value);

private:
    struct Field {
        QString name, unit, none; /* none: how to write that it is off */
        QDoubleSpinBox *box;
    };
    QList<Field> fields;
};
