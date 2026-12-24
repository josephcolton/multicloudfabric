/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QStringList>
#include <QWidget>

extern "C" {
#include "virtualization/vm.h"
}

class QLabel;
class QLineEdit;
class QPushButton;

/* Shows a field in red, or as usual again. */
void markWrong(QLineEdit *field, bool wrong);

/* A field for the name of a VM or network. A name that cannot be used turns
 * red, with the reason in a few words below it, and a button that mends it. */
class NameField : public QWidget {
    Q_OBJECT
public:
    NameField(const mcf_vm_manager &manager, const QStringList &taken, const QString &example);
    QString text() const;
    bool isWrong() const { return !reason().isEmpty(); } /* an empty name is not wrong yet */

signals:
    void changed();

private:
    void check();
    bool allowed(const QString &name) const;
    QString reason() const;
    QString better() const; /* the nearest name that can be used, or nothing */

    mcf_vm_manager manager;
    QStringList taken;
    QLineEdit *edit;
    QLabel *note;
    QPushButton *use;
};
