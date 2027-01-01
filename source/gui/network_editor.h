/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <functional>

#include <QDialog>
#include <QWidget>

#include "gui/design.h"
#include "gui/drawing.h"
#include "gui/traffic_forms.h"

class EgressPanel;
class QFormLayout;
class QLabel;
class QPushButton;
class QScrollArea;
class QVBoxLayout;

/* Shows a design, and turns what the mouse does into requests to change it. */
class NetworkCanvas : public QWidget {
    Q_OBJECT
public:
    explicit NetworkCanvas(const Design &design, QWidget *parent = nullptr);
    void refresh(); /* the design has changed */
    void select(int id); /* a device or link, or 0 for the network */
    int selected() const { return chosen; }
    void setLinking(bool on);
    void highlight(const QList<int> &links); /* those that are open in the panel */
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
    void menuWanted(const QPoint &global); /* for what is selected */

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private:
    int deviceAt(const QPoint &at) const;
    int linkAt(const QPoint &at) const;
    QList<Drawing::Line> lines() const; /* in the order of the design's links */
    QPoint placeOf(const Design::Device &d) const; /* follows the mouse during a drag */

    const Design &design;
    QMap<int, QString> vms;
    QList<int> marked;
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
    /* The user asked to start the network after closing. */
    bool startWanted() const { return starting; }

protected:
    void keyPressEvent(QKeyEvent *event) override;

private:
    void change(const std::function<void(Design &)> &how);
    void step(QList<Design> &from, QList<Design> &to); /* undo or redo */
    void refresh();
    void showPanel();
    void showPanelSoon();
    QWidget *networkPanel();
    QWidget *devicePanel(const Design::Device &d);
    QWidget *linkPanel(const Design::Link &link);
    QList<FlowTarget> targets(int device) const; /* for what it sends */
    /* The egress costs at these ends of a link, or of a router's internet access. */
    EgressPanel *egressPanel(const QList<Design::End> &ends);
    QWidget *cloudPanel(const Design::Device &d);
    QWidget *address6Field(const Design::End &end, const Design::Iface &i);
    void trafficBoxes(const Design::Device &d, QVBoxLayout *layout);
    void editEvents();
    void firewallBox(const Design::Device &d, QVBoxLayout *layout);
    void vlanRows(const Design::Link &link, QFormLayout *form); /* if it has to do with a switch */
    void addVlanRow(const Design::End &end, QFormLayout *form);
    void routeBoxes(const Design::Device &d, QVBoxLayout *layout);
    void editRoute(int router, int at); /* the one at this place among all, or a new one if that is -1 */
    void editFlow(int device, int at); /* the one at this place, or a new one if that is -1 */
    void editListener(int device, int at);
    void editForward(int device, int at);
    void add(mcf_device_type type, const QPoint &at);
    void link(int a, int b);
    void remove(int device); /* or a link */
    void markOpen();
    void saveAndStart();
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
    QPushButton *linkButton, *undoButton, *redoButton, *deleteButton, *saveButton, *startButton;
    QString note; /* why the last action was not possible */
    bool panelWaiting = false, starting = false;
    QMap<QString, bool> opened; /* boxes in the panel that the user opened or closed */
};
