/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QDialog>

class QComboBox;
class QPushButton;

/* Asks which ISO file goes in the CD and DVD drive of a VM, or whether to take out
 * the one that is there. Remembers the last ones. */
class CdDialog : public QDialog {
    Q_OBJECT
public:
    CdDialog(const QString &vm, const QString &disc, bool running, bool installing, QWidget *parent = nullptr);
    QString file() const; /* empty: take it out */
    void addFile(const QString &path);
    void accept() override;

private:
    void showWhatIsPossible();

    const QString disc;
    QComboBox *files;
    QPushButton *insert;
    bool ejecting = false;
};
