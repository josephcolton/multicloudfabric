/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <functional>

#include <QDialog>
#include <QWidget>

#include "gui/design.h"

class QLabel;
class QPushButton;
class QScrollArea;

/* Shows a design, and turns what the mouse does into requests to change it. */
class NetworkCanvas : public QWidget {
    Q_OBJECT
public:
    explicit NetworkCanvas(const Design &design, QWidget *parent = nullptr);
    void refresh(); /* the design has changed */
    void select(int id); /* a device or link, or 0 for the network */
    int selected() const { return chosen; }
    void setLinking(bool on);
    /* VMs by the host interfaces of the network as it was saved. */
    void setVms(const QMap<int, QString> &byDevice) { vms = byDevice; }
    QPoint freeSpot() const;
    QSize sizeHint() const override;

    static const char *const mime; /* of a device being dragged in; the data is its type */

signals:
    void selectionChanged();
    void moved(int device, const QPoint &to);
    void linkWanted(int from, int to);
    void deviceDropped(int type, const QPoint &at);
    void deleteWanted();

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private:
    int deviceAt(const QPoint &at) const;
    int linkAt(const QPoint &at) const;
    QPoint placeOf(const Design::Device &d) const; /* follows the mouse during a drag */

    const Design &design;
    QMap<int, QString> vms;
    int chosen = 0, dragging = 0, linkFrom = 0;
    bool linking = false, wasMoved = false;
    QPoint grabbed, dragTo, mouse;
};

/* The window for drawing a network. */
class NetworkEditor : public QDialog {
    Q_OBJECT
public:
    /* Keeps the design, given what it was before. Returns what went wrong. */
    using Save = std::function<QString(const Design &design, const Design &before)>;

    /* 'vms' says which VM is at each host interface, such as "client.int1". */
    NetworkEditor(const QString &id, const Design &design, const QMap<QString, QString> &vms, Save save,
                  QWidget *parent = nullptr);
    void reject() override;

protected:
    void keyPressEvent(QKeyEvent *event) override;

private:
    void change(const std::function<void(Design &)> &how);
    void step(QList<Design> &from, QList<Design> &to); /* undo or redo */
    void refresh();
    void showPanel();
    QWidget *networkPanel();
    QWidget *devicePanel(const Design::Device &d);
    QWidget *linkPanel(const Design::Link &link);
    void add(mcf_device_type type, const QPoint &at);
    void link(int a, int b);
    void remove();
    void say(const QString &text);
    void finishTyping();
    bool saveNow();

    Save save;
    QString id;
    Design design, saved;
    QList<Design> undone, done;
    NetworkCanvas *canvas;
    QScrollArea *scroll, *panel;
    QLabel *message;
    QPushButton *linkButton, *undoButton, *redoButton, *deleteButton, *saveButton;
    QString note; /* why the last action was not possible */
    bool panelWaiting = false;
};
