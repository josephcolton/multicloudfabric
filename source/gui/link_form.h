/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QDoubleSpinBox>
#include <QList>
#include <QStringList>
#include <QWidget>

extern "C" {
#include "topology/topology.h"
}

/* Shows 50 rather than 50.000, and 1300 rather than 1,300. */
class NumberField : public QDoubleSpinBox {
public:
    QString textFromValue(double value) const override;
};

/* The delay, jitter, loss, bandwidth and MTU of a link. */
class LinkForm : public QWidget {
    Q_OBJECT
public:
    /* The MTU is that of a link that does not say, which is then shown for it. */
    explicit LinkForm(unsigned mtu = MCF_MTU, QWidget *parent = nullptr);
    void display(const mcf_link_settings &settings); /* does not emit 'changed' */
    /* All of them as in a topology file, such as "delay=50ms", with those that are off too. */
    QStringList settings() const;

signals:
    /* The user changed one, such as "delay" to "50ms", or to nothing if it is as usual. */
    void changed(const QString &name, const QString &value);

private:
    struct Field {
        QString name, unit, none; /* none: how to write the usual value */
        double usual;
        QDoubleSpinBox *box;
    };
    QList<Field> fields;
    unsigned usualMtu;
};
