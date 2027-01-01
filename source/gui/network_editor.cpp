/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/network_editor.h"

#include <QApplication>
#include <QCheckBox>
#include <QContextMenuEvent>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDialogButtonBox>
#include <QDrag>
#include <QCompleter>
#include <QFormLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpressionValidator>
#include <QScrollArea>
#include <QShortcut>
#include <QSpinBox>
#include <QSplitter>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include "gui/cloud_catalog.h"
#include "gui/drawing.h"
#include "gui/egress_panel.h"
#include "gui/events_panel.h"
#include "gui/firewall_panel.h"
#include "gui/link_form.h"
#include "gui/networks.h"
#include "gui/region_table.h"
#include "gui/route_form.h"
#include "gui/traffic_forms.h"

enum { GRID = 10, UNDO_STEPS = 200, IconSize = 28 };

const char *const NetworkCanvas::mime = "application/x-mcfabric-device";

/* --- The drawing ---------------------------------------------------------------- */

NetworkCanvas::NetworkCanvas(const Design &d, QWidget *parent) : QWidget(parent), design(d)
{
    setObjectName("canvas");
    setAccessibleName(tr("Drawing of the network"));
    setAccessibleDescription(tr("Arrow keys move the chosen device, and Delete removes it."));
    setFocusPolicy(Qt::StrongFocus);
    setAcceptDrops(true);
    setMouseTracking(true);
}

/* Keeps a device on the drawing, and in line with others. */
static QPoint snap(const QPoint &p)
{
    auto fit = [](int x, int least) { return qBound(least, (x + GRID / 2) / GRID * GRID, 20000); };
    return {fit(p.x(), Drawing::BoxWidth / 2 + GRID / 2 + 7), fit(p.y(), Drawing::BoxHeight / 2 + GRID)};
}

QPoint NetworkCanvas::placeOf(const Design::Device &d) const
{
    return d.id == dragging && wasMoved ? dragTo : d.at;
}

QSize NetworkCanvas::sizeHint() const
{
    QSize size(400, 300);
    for (const Design::Device &d : design.devices)
        size = size.expandedTo(QSize(placeOf(d).x() + Drawing::BoxWidth / 2 + Drawing::Margin,
                                     placeOf(d).y() + Drawing::BoxHeight / 2 + 40));
    return size;
}

void NetworkCanvas::refresh()
{
    if (chosen && !design.find(chosen) && !design.findLink(chosen))
        select(0);
    if (dragging && !design.find(dragging))
        dragging = 0;
    if (linkFrom && !design.find(linkFrom))
        linkFrom = 0;
    setMinimumSize(sizeHint());
    updateGeometry();
    update();
}

void NetworkCanvas::select(int id)
{
    if (id == chosen)
        return;
    chosen = id;
    update();
    emit selectionChanged();
}

void NetworkCanvas::setLinking(bool on)
{
    linking = on;
    linkFrom = 0;
    setCursor(on ? Qt::CrossCursor : Qt::ArrowCursor);
    update();
}

QPoint NetworkCanvas::freeSpot() const
{
    for (int row = 0;; row++)
        for (int column = 0; column < 4; column++) {
            QPoint at = snap({Drawing::Margin + Drawing::ColumnWidth * column + Drawing::ColumnWidth / 2,
                              Drawing::Margin + Drawing::RowHeight * row + Drawing::BoxHeight / 2});
            bool used = false;
            for (const Design::Device &d : design.devices)
                used = used || (qAbs(d.at.x() - at.x()) < Drawing::BoxWidth && qAbs(d.at.y() - at.y()) < Drawing::BoxHeight);
            if (!used)
                return at;
        }
}

int NetworkCanvas::deviceAt(const QPoint &at) const
{
    for (int i = int(design.devices.size()) - 1; i >= 0; i--) /* the last is drawn on top */
        if (Drawing::boxAt(design.devices[i].at).contains(at))
            return design.devices[i].id;
    return 0;
}

int NetworkCanvas::linkAt(const QPoint &at) const
{
    int i = Drawing::lineAt(lines(), at);
    return i < 0 ? 0 : design.links[i].id;
}

QList<Drawing::Line> NetworkCanvas::lines() const
{
    QList<Drawing::Line> all;
    for (const Design::Link &link : design.links) {
        Drawing::Line line;
        QString address[2];
        for (int k = 0; k < 2; k++) {
            const Design::Device *d = design.find(link.end[k].device);
            (k ? line.to : line.from) = placeOf(*d);
            if (const Design::Iface *i = design.iface(link.end[k]); i && d->type == MCF_ROUTER)
                address[k] = i->address;
        }
        line.note = linkNote(address[0], address[1]);
        for (const Design::End &end : link.end)
            if (design.find(end.device)->type == MCF_BACKBONE)
                line.note = end.iface; /* the region */
        line.note = withVlans(line.note, link.vlans());
        line.chosen = link.id == chosen || marked.contains(link.id);
        all.append(line);
    }
    Drawing::spread(all);
    return all;
}

void NetworkCanvas::highlight(const QList<int> &links)
{
    marked = links;
    update();
}

void NetworkCanvas::paintEvent(QPaintEvent *)
{
    Drawing picture;
    for (const Design::Device &d : design.devices) {
        Drawing::Box box;
        box.middle = placeOf(d);
        box.type = d.type;
        box.chosen = d.id == chosen || d.id == linkFrom;
        box.lines = {d.label.isEmpty() ? d.name : d.label, typeName(d.type)};
        for (const Design::Iface &i : d.ifaces) {
            if (d.type == MCF_TEST)
                box.lines.append(i.address.section('/', 0, 0));
            if (i.nat && d.type == MCF_ROUTER)
                box.lines.append(tr("Internet"));
        }
        if (d.type == MCF_BACKBONE)
            box.lines.append(d.ifaces.size() == 1 ? tr("1 region") : tr("%1 regions").arg(d.ifaces.size()));
        if (d.type == MCF_HOST)
            box.lines[1] = vms.value(d.id, tr("Virtual machine"));
        picture.boxes.append(box);
    }
    picture.lines = lines();
    if (linkFrom) {
        Drawing::Line line;
        line.from = design.find(linkFrom)->at;
        line.to = mouse;
        line.dashed = true;
        picture.lines.append(line);
    }
    QPainter p(this);
    p.fillRect(rect(), palette().window());
    if (design.devices.isEmpty())
        p.drawText(rect(), Qt::AlignCenter, tr("Drag devices here from above."));
    picture.paint(p, palette());
}

void NetworkCanvas::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
        return;
    mouse = event->position().toPoint();
    int device = deviceAt(mouse);
    if (linking) {
        if (device && linkFrom && linkFrom != device) { /* the second of two clicks */
            int from = linkFrom;
            linkFrom = 0;
            emit linkWanted(from, device);
        } else {
            linkFrom = device;
            if (!device) /* links and the network can still be chosen */
                select(linkAt(mouse));
        }
        update();
        return;
    }
    select(device ? device : linkAt(mouse));
    if (device) {
        dragging = device;
        wasMoved = false;
        grabbed = mouse - design.find(device)->at;
    }
}

void NetworkCanvas::mouseMoveEvent(QMouseEvent *event)
{
    QPoint before = mouse;
    mouse = event->position().toPoint();
    if (linkFrom)
        update();
    if (!dragging || mouse == before)
        return;
    QPoint to = snap(mouse - grabbed);
    if (!wasMoved && (mouse - grabbed - design.find(dragging)->at).manhattanLength() < QApplication::startDragDistance())
        return;
    wasMoved = true;
    dragTo = to;
    setMinimumSize(sizeHint());
    update();
}

void NetworkCanvas::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
        return;
    if (linkFrom) { /* dragged from one device to another */
        int from = linkFrom, to = deviceAt(event->position().toPoint());
        if (to != from)
            linkFrom = 0;
        update();
        if (to && to != from)
            emit linkWanted(from, to);
        return;
    }
    int device = dragging;
    dragging = 0;
    if (device && wasMoved)
        emit moved(device, dragTo);
}

void NetworkCanvas::keyPressEvent(QKeyEvent *event)
{
    const Design::Device *d = design.find(chosen);
    QPoint by = event->key() == Qt::Key_Left ? QPoint(-GRID, 0) : event->key() == Qt::Key_Right ? QPoint(GRID, 0) :
                event->key() == Qt::Key_Up ? QPoint(0, -GRID) : event->key() == Qt::Key_Down ? QPoint(0, GRID) : QPoint();
    if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace)
        emit deleteWanted();
    else if (d && !by.isNull() && !dragging)
        emit moved(chosen, snap(d->at + by));
    else
        QWidget::keyPressEvent(event);
}

void NetworkCanvas::contextMenuEvent(QContextMenuEvent *event)
{
    int device = deviceAt(event->pos());
    select(device ? device : linkAt(event->pos()));
    if (chosen)
        emit menuWanted(event->globalPos());
}

void NetworkCanvas::dragEnterEvent(QDragEnterEvent *event)
{
    if (event->mimeData()->hasFormat(mime))
        event->acceptProposedAction();
}

void NetworkCanvas::dropEvent(QDropEvent *event)
{
    event->acceptProposedAction();
    emit deviceDropped(event->mimeData()->data(mime).toInt(), snap(event->position().toPoint()));
}

/* --- The window -------------------------------------------------------------------- */

/* Adds a device when pressed, or where it is dragged to. */
class DeviceButton : public QPushButton {
public:
    DeviceButton(mcf_device_type t, const QString &text) : QPushButton(text), type(t) { setAutoDefault(false); }

protected:
    void mousePressEvent(QMouseEvent *event) override
    {
        start = event->position().toPoint();
        QPushButton::mousePressEvent(event);
    }
    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (!(event->buttons() & Qt::LeftButton) ||
            (event->position().toPoint() - start).manhattanLength() < QApplication::startDragDistance())
            return;
        Drawing picture;
        Drawing::Box box;
        box.middle = QPointF(Drawing::BoxWidth / 2.0 + 2, Drawing::BoxHeight / 2.0 + 2);
        box.type = type;
        box.lines = {typeName(type)};
        picture.boxes.append(box);
        QPixmap pixmap(Drawing::BoxWidth + 4, Drawing::BoxHeight + 4);
        pixmap.fill(Qt::transparent);
        QPainter p(&pixmap);
        picture.paint(p, palette());
        p.end();
        auto *data = new QMimeData;
        data->setData(NetworkCanvas::mime, QByteArray::number(int(type)));
        auto *drag = new QDrag(this);
        drag->setMimeData(data);
        drag->setPixmap(pixmap);
        drag->setHotSpot(box.middle.toPoint());
        setDown(false);
        drag->exec(Qt::CopyAction);
    }

private:
    mcf_device_type type;
    QPoint start;
};

NetworkEditor::NetworkEditor(const QString &network, const Design &d, const QMap<QString, QString> &vms, Save how,
                             QWidget *parent)
    : QDialog(parent), save(std::move(how)), id(network), design(d), saved(d)
{
    setWindowFlag(Qt::WindowMaximizeButtonHint);
    canvas = new NetworkCanvas(design);
    QMap<int, QString> byDevice;
    for (const Design::Device &x : std::as_const(design.devices))
        for (const Design::Iface &i : x.ifaces)
            if (QString vm = vms.value(x.name + "." + i.name); !vm.isEmpty())
                byDevice[x.id] = vm;
    canvas->setVms(byDevice);

    auto button = [this](const QString &text, const char *name, const QString &tip, auto method) {
        auto *b = new QPushButton(text);
        b->setObjectName(name);
        b->setToolTip(tip);
        b->setAutoDefault(false); /* or Enter in a field would press it */
        connect(b, &QPushButton::clicked, this, method);
        return b;
    };
    auto *tools = new QHBoxLayout;
    for (auto [type, name] : {std::pair(MCF_ROUTER, "addRouter"), {MCF_SWITCH, "addSwitch"},
                              {MCF_HOST, "addHost"}, {MCF_TEST, "addTest"}, {MCF_BACKBONE, "addCloud"}}) {
        auto *b = new DeviceButton(type, typeName(type));
        b->setIcon(deviceIcon(type));
        b->setIconSize({IconSize, IconSize});
        b->setObjectName(name);
        b->setToolTip(type == MCF_HOST ? tr("A place for a virtual machine. Drag it to the drawing, or press it.") :
                      type == MCF_TEST ? tr("Answers ping, and sends and counts traffic, without a virtual machine. Drag it to the "
                                            "drawing, or press it.") :
                      type == MCF_BACKBONE ? tr("Regions of clouds, with the measured delays between them and what they charge. "
                                                "Drag it to the drawing, or press it.") : tr("Drag it to the drawing, or press it."));
        connect(b, &QPushButton::clicked, this, [this, type] { add(type, canvas->freeSpot()); });
        tools->addWidget(b);
    }
    tools->addSpacing(16);
    linkButton = button(tr("&Link"), "link", tr("Drag from one device to another, or press one and then the other"),
                        [this] { canvas->setLinking(linkButton->isChecked()); note.clear(); refresh(); });
    linkButton->setCheckable(true);
    linkButton->setIcon(QIcon(":/icons/link.png"));
    linkButton->setIconSize({IconSize, IconSize});
    deleteButton = button(tr("&Delete"), "remove", tr("Remove the chosen device or link"), [this] { remove(canvas->selected()); });
    undoButton = button(tr("&Undo"), "undo", tr("Ctrl+Z"), [this] { step(done, undone); });
    redoButton = button(tr("&Redo"), "redo", tr("Ctrl+Y"), [this] { step(undone, done); });
    for (QPushButton *b : {linkButton, deleteButton, undoButton, redoButton}) {
        b->setMinimumHeight(linkButton->sizeHint().height()); /* like those with icons */
        tools->addWidget(b);
    }
    tools->addStretch();
    new QShortcut(QKeySequence::Undo, this, [this] { finishTyping(); step(done, undone); });
    new QShortcut(QKeySequence("Ctrl+Y"), this, [this] { finishTyping(); step(undone, done); });
    new QShortcut(QKeySequence::Save, this, [this] { saveNow(); });

    scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setWidget(canvas);
    panel = new QScrollArea;
    panel->setWidgetResizable(true);
    panel->setFrameShape(QFrame::NoFrame);
    panel->setMinimumWidth(290);
    auto *both = new QSplitter;
    both->addWidget(scroll);
    both->addWidget(panel);
    both->setStretchFactor(0, 1);
    both->setStretchFactor(1, 0);
    both->setChildrenCollapsible(false);
    both->setSizes({700, 300});

    message = new QLabel;
    message->setObjectName("editorMessage");
    message->setWordWrap(true);
    message->setMinimumHeight(fontMetrics().lineSpacing() * 2);
    saveButton = button(tr("&Save"), "save", tr("Ctrl+S"), [this] { saveNow(); });
    startButton = button(QString(), "start", tr("Save, close the editor, and turn the network on"),
                         [this] { saveAndStart(); });
    auto *close = button(tr("&Close"), "close", QString(), [this] { reject(); });
    auto *bottom = new QHBoxLayout;
    bottom->addWidget(message, 1);
    bottom->addWidget(saveButton);
    bottom->addWidget(startButton);
    bottom->addWidget(close);
    auto *layout = new QVBoxLayout(this);
    layout->addLayout(tools);
    layout->addWidget(both, 1);
    layout->addLayout(bottom);

    connect(canvas, &NetworkCanvas::selectionChanged, this, [this] {
        deleteButton->setEnabled(canvas->selected());
        showPanel();
    });
    connect(canvas, &NetworkCanvas::moved, this, [this](int device, const QPoint &to) {
        change([=](Design &x) { x.find(device)->at = to; });
    });
    connect(canvas, &NetworkCanvas::linkWanted, this, &NetworkEditor::link);
    connect(canvas, &NetworkCanvas::deviceDropped, this, [this](int type, const QPoint &at) {
        if (type == MCF_ROUTER || type == MCF_SWITCH || type == MCF_HOST || type == MCF_TEST || type == MCF_BACKBONE)
            add(mcf_device_type(type), at);
    });
    connect(canvas, &NetworkCanvas::deleteWanted, this, [this] { remove(canvas->selected()); });
    connect(canvas, &NetworkCanvas::menuWanted, this, [this](const QPoint &at) {
        int chosen = canvas->selected();
        auto *menu = new QMenu(this);
        menu->setAttribute(Qt::WA_DeleteOnClose);
        menu->addAction(design.findLink(chosen) ? tr("Remove this link") : tr("Delete this device"), this,
                        [this, chosen] { remove(chosen); });
        menu->popup(at);
    });
    resize(1040, 700);
    refresh();
    canvas->setFocus();
}

/* A field takes effect when it loses the focus. */
void NetworkEditor::finishTyping()
{
    if (QWidget *field = focusWidget(); field && panel->isAncestorOf(field))
        canvas->setFocus();
}

void NetworkEditor::change(const std::function<void(Design &)> &how)
{
    Design before = design;
    how(design);
    design.tidyIpv6(before);
    design.tidyEvents();
    design.tidyRoutes();
    design.tidyRules();
    if (design.text() == before.text())
        return;
    done.append(before);
    if (done.size() > UNDO_STEPS)
        done.removeFirst();
    undone.clear();
    note.clear();
    refresh();
}

void NetworkEditor::step(QList<Design> &from, QList<Design> &to)
{
    if (from.isEmpty())
        return;
    to.append(design);
    design = from.takeLast();
    note.clear();
    refresh();
}

void NetworkEditor::refresh()
{
    bool changed = design.text() != saved.text();
    QString problem = design.problem();
    canvas->refresh();
    message->setText(!note.isEmpty() ? note : !problem.isEmpty() ? problem :
                     linkButton->isChecked() ? tr("Drag from one device to another. Press Link again when you are done.") :
                     changed ? tr("Not saved yet.") : QString());
    message->setStyleSheet(note.isEmpty() && problem.isEmpty() ? QString() :
                           "background: #fff3cd; color: #4d3800; padding: 4px;");
    saveButton->setEnabled(changed && problem.isEmpty());
    bool tests = std::any_of(design.devices.cbegin(), design.devices.cend(),
                            [](const Design::Device &d) { return d.type == MCF_TEST; });
    startButton->setText(tests ? tr("Save, start and &test") : tr("Save and sta&rt"));
    startButton->setEnabled(problem.isEmpty() && !design.devices.isEmpty());
    undoButton->setEnabled(!done.isEmpty());
    redoButton->setEnabled(!undone.isEmpty());
    deleteButton->setEnabled(canvas->selected());
    setWindowTitle(tr("%1%2 - Network editor").arg(id, changed ? "*" : ""));
    /* Later, because this may have been called by a field in the panel. */
    if (!panelWaiting) {
        panelWaiting = true;
        QTimer::singleShot(0, this, &NetworkEditor::showPanelSoon);
    }
}

void NetworkEditor::say(const QString &text)
{
    note = text;
    refresh();
}

void NetworkEditor::add(mcf_device_type type, const QPoint &at)
{
    int device = 0;
    change([&](Design &d) { device = d.add(type, at); });
    canvas->select(device);
    scroll->ensureVisible(at.x(), at.y(), Drawing::BoxWidth, Drawing::BoxHeight);
}

void NetworkEditor::link(int a, int b)
{
    QString problem, region;
    for (int device : {a, b}) {
        const Design::Device *d = design.find(device);
        const mcf_device_type other = design.find(device == a ? b : a)->type;
        if (d->type != MCF_BACKBONE || d->ifaces.size() < 2 || other == MCF_ROUTER || other == MCF_BACKBONE)
            continue;
        QStringList names;
        for (const Design::Iface &i : d->ifaces)
            names.append(i.name);
        bool ok = false;
        region = QInputDialog::getItem(this, tr("Choose a region"), tr("Where in %1 is it?").arg(d->label), names, 0, false, &ok);
        if (!ok)
            return;
    }
    change([&](Design &d) { problem = d.connect(a, b, region); });
    if (!problem.isEmpty())
        say(problem);
}

void NetworkEditor::remove(int id)
{
    if (id)
        change([id](Design &d) { d.remove(id); });
}

void NetworkEditor::saveAndStart()
{
    if (!saveNow())
        return;
    starting = true;
    accept();
}

bool NetworkEditor::saveNow()
{
    finishTyping();
    if (design.text() == saved.text())
        return true;
    QString problem = design.problem();
    if (problem.isEmpty())
        problem = save(design, saved);
    if (problem.isEmpty())
        saved = design;
    say(problem);
    return problem.isEmpty();
}

/* Escape ends linking first, and only then closes the window. */
void NetworkEditor::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Escape && linkButton->isChecked())
        linkButton->click();
    else
        QDialog::keyPressEvent(event);
}

void NetworkEditor::reject()
{
    finishTyping();
    if (design.text() != saved.text()) {
        auto answer = QMessageBox::question(this, tr("Save the changes?"), tr("Save the changes to %1?").arg(id),
            QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
        if (answer == QMessageBox::Cancel || (answer == QMessageBox::Save && !saveNow()))
            return;
    }
    QDialog::reject();
}

/* --- The panel: settings of what is chosen --------------------------------------------- */

/* A field that calls 'then' with its text once that was changed. */
static QLineEdit *textField(const QString &text, const char *name, const char *allowed, int most,
                            std::function<void(const QString &)> then)
{
    auto *field = new QLineEdit(text);
    field->setObjectName(name);
    field->setMaxLength(most);
    field->setValidator(new QRegularExpressionValidator(QRegularExpression(allowed), field));
    QObject::connect(field, &QLineEdit::editingFinished, field, [field, then, text] {
        if (field->text().trimmed() != text)
            then(field->text().trimmed());
    });
    return field;
}

static const char *const anyText = "[^|#\\r\\n]*", *const addressText_ = "[0-9./]*", *const address6Text_ = "[0-9A-Fa-f:/]*", *const nameText = "[A-Za-z0-9._-]*";

static QLabel *heading(const QString &text)
{
    auto *label = new QLabel(text);
    QFont big = label->font();
    big.setPointSizeF(big.pointSizeF() * 1.2);
    big.setBold(true);
    label->setFont(big);
    return label;
}

/* A box with a title that shows or hides what is in it when pressed. */
class Section : public QFrame {
public:
    Section(const QString &title, const QString &name, bool open)
    {
        setObjectName("section");
        setStyleSheet("#section { border: 1px solid palette(mid); border-radius: 6px; background: palette(base); }");
        header = new QToolButton;
        header->setObjectName(name);
        header->setText(title);
        header->setCheckable(true);
        header->setAutoRaise(true);
        header->setStyleSheet("QToolButton { border: none; border-radius: 4px; padding: 5px; text-align: left; }"
                              "QToolButton:hover { background: palette(midlight); }"
                              "QToolButton:checked { background: palette(highlight); color: palette(highlighted-text); }"
                              "QToolButton:focus { border: 1px solid palette(highlight); }");
        header->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        header->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        QFont bold = header->font();
        bold.setBold(true);
        header->setFont(bold);
        body = new QWidget;
        form = new QFormLayout(body);
        form->setContentsMargins(10, 2, 10, 10);
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(2, 2, 2, 2);
        layout->setSpacing(0);
        layout->addWidget(header);
        layout->addWidget(body);
        connect(header, &QToolButton::toggled, this, [this](bool on) { show(on); });
        header->setChecked(open);
        show(open);
    }
    QToolButton *header;
    QFormLayout *form;

private:
    void show(bool on)
    {
        header->setArrowType(on ? Qt::DownArrow : Qt::RightArrow);
        body->setVisible(on);
    }
    QWidget *body;
};

static QLabel *hint(const QString &text)
{
    auto *label = new QLabel(text);
    label->setWordWrap(true);
    return label;
}

/* Not while a form is open, which belongs to something in the panel. */
void NetworkEditor::showPanelSoon()
{
    if (QWidget *form = QApplication::activeModalWidget(); form && form != this && form->parentWidget() == this) {
        QTimer::singleShot(100, this, &NetworkEditor::showPanelSoon);
        return;
    }
    panelWaiting = false;
    showPanel();
}

void NetworkEditor::showPanel()
{
    /* Made anew each time, keeping the focus where it was. */
    QWidget *old = panel->widget(), *focus = focusWidget();
    QString focused = focus && old && old->isAncestorOf(focus) ? focus->objectName() : QString();
    int at = canvas->selected();
    const Design::Device *device = design.find(at);
    const Design::Link *link = design.findLink(at);
    QWidget *now = device && device->type == MCF_BACKBONE ? cloudPanel(*device) : device ? devicePanel(*device) : link ? linkPanel(*link) : networkPanel();
    if (old) { /* a list may be calling this, so it goes later */
        panel->takeWidget();
        old->hide();
        old->deleteLater();
    }
    panel->setWidget(now);
    markOpen();
    for (QLineEdit *field : now->findChildren<QLineEdit *>()) /* also those inside number fields */
        connect(field, &QLineEdit::textEdited, this, [this] { saveButton->setEnabled(true); });
    if (!focused.isEmpty())
        if (auto *same = now->findChild<QWidget *>(focused))
            same->setFocus();
}

/* Shows in the drawing which links are open in the panel. */
void NetworkEditor::markOpen()
{
    QList<int> links;
    const QList<QToolButton *> headers = panel->widget()->findChildren<QToolButton *>();
    for (const QToolButton *header : headers)
        if (header->isChecked())
            links.append(header->property("link").toInt());
    canvas->highlight(links);
}

QWidget *NetworkEditor::networkPanel()
{
    auto *w = new QWidget;
    auto *layout = new QVBoxLayout(w);
    auto *form = new QFormLayout;
    layout->addWidget(heading(tr("Network")));
    layout->addLayout(form);
    form->addRow(tr("Title:"), textField(design.title, "title", anyText, 60, [this](const QString &text) {
        change([&](Design &d) { d.title = text; });
    }));
    auto *routing = new QComboBox;
    routing->setObjectName("routing");
    routing->addItems({tr("Hop Count"), tr("Latency"), tr("Throughput"), tr("Manual")}); /* as in mcf_routing_mode */
    routing->setCurrentIndex(design.routing);
    routing->setToolTip(tr("How routers find the way to other networks"));
    connect(routing, &QComboBox::activated, this, [this](int i) { change([i](Design &d) { d.routing = mcf_routing_mode(i); }); });
    form->addRow(tr("Routing:"), routing);
    form->addRow(hint(design.routing == MCF_BY_LATENCY ? tr("Routers prefer the way with the least delay in total.") :
                      design.routing == MCF_BY_THROUGHPUT ? tr("Routers prefer the way whose slowest link has the most bandwidth.") :
                      design.routing == MCF_MANUAL ? tr("Routers do not find any way by themselves. Click a router to set its routes.") :
                                                            tr("Routers prefer the way with the fewest routers.")));
    if (design.routing == MCF_MANUAL) {
        auto *fill = new QPushButton(tr("Fill in all routes")), *none = new QPushButton(tr("Remove all routes"));
        fill->setObjectName("fillRoutes");
        fill->setToolTip(tr("Set every route that is needed, by the way with the fewest routers"));
        none->setObjectName("clearRoutes");
        none->setEnabled(!design.routes.isEmpty());
        connect(fill, &QPushButton::clicked, this, [this] {
            auto t = QSharedPointer<mcf_topology>::create();
            if (mcf_topology_parse(t.data(), design.text().constData()))
                change([&](Design &d) { d.fillRoutes(*t); });
        }, Qt::QueuedConnection);
        connect(none, &QPushButton::clicked, this, [this] { change([](Design &d) { d.routes.clear(); }); }, Qt::QueuedConnection);
        auto *row = new QHBoxLayout;
        for (QPushButton *b : {fill, none}) {
            b->setAutoDefault(false);
            row->addWidget(b);
        }
        form->addRow(row);
    }
    auto *ipv6 = new QCheckBox(tr("Use IPv6 too"));
    ipv6->setObjectName("ipv6");
    ipv6->setChecked(design.hasIpv6());
    ipv6->setEnabled(ipv6->isChecked() || std::any_of(design.devices.cbegin(), design.devices.cend(), [](const Design::Device &d) {
        return (d.type == MCF_BACKBONE && !d.ifaces.isEmpty()) || (d.type == MCF_ROUTER && std::any_of(d.ifaces.cbegin(), d.ifaces.cend(), [](const Design::Iface &i) { return !i.nat; })); }));
    ipv6->setToolTip(tr("Gives every router, test host and region of a cloud IPv6 addresses beside the others, for traffic inside this network. "
                        "Virtual machines then get theirs by themselves."));
    connect(ipv6, &QCheckBox::clicked, this, [this](bool on) { change([on](Design &d) { d.setIpv6(on); }); }, Qt::QueuedConnection);
    form->addRow(ipv6);
    auto *reroute = new QDoubleSpinBox;
    reroute->setObjectName("reroute");
    reroute->setDecimals(1);
    reroute->setRange(-1, MCF_MOST_REROUTE_MS / 1000.0);
    reroute->setSpecialValueText(tr("never"));
    reroute->setSuffix(tr(" s"));
    reroute->setKeyboardTracking(false);
    reroute->setValue(design.reroute < 0 ? -1 : design.reroute / 1000.0);
    reroute->setToolTip(tr("When a link or device fails, routers use the old way for this long, and then another one"));
    connect(reroute, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        change([value](Design &d) { d.reroute = value < 0 ? -1 : qRound(value * 1000); });
    });
    form->addRow(tr("Failures noticed after:"), reroute);
    auto *mtu = new QSpinBox;
    mtu->setObjectName("networkMtu");
    mtu->setRange(MCF_LOWEST_MTU, MCF_HIGHEST_MTU);
    mtu->setSuffix(tr(" bytes"));
    mtu->setKeyboardTracking(false);
    mtu->setValue(int(design.mtu));
    mtu->setToolTip(tr("The largest packet that fits through a link. A link can have its own. More than 1500 bytes "
                       "is called a jumbo frame."));
    connect(mtu, &QSpinBox::valueChanged, this, [this](int value) { change([value](Design &d) { d.mtu = unsigned(value); }); });
    form->addRow(tr("MTU:"), mtu);
    auto *currency = textField(design.currency, "currency", "[A-Za-z]{0,7}", 7, [this](const QString &text) {
        change([&](Design &d) { d.currency = text.isEmpty() ? QString("USD") : text; });
    });
    currency->setToolTip(tr("For egress costs, which can be set for each link"));
    form->addRow(tr("Currency:"), currency);
    auto *events = new QPushButton(design.events.isEmpty() ? tr("&Timed events...") : tr("&Timed events (%1)...").arg(design.events.size()));
    events->setObjectName("editEvents");
    events->setAutoDefault(false);
    events->setToolTip(tr("Let links and devices fail, links change, or traffic start at set times"));
    connect(events, &QPushButton::clicked, this, &NetworkEditor::editEvents, Qt::QueuedConnection); /* it may replace the button */
    layout->addWidget(events, 0, Qt::AlignLeft);
    layout->addWidget(hint(tr("Choose a device or link in the drawing to see its settings.\n\nTo connect devices, press "
                              "Link and drag from one to another. They get addresses by themselves.\n\nTo remove a link, right-click it, or click it "
                              "and press Delete.")));
    layout->addStretch();
    return w;
}

QWidget *NetworkEditor::devicePanel(const Design::Device &d)
{
    auto *w = new QWidget;
    auto *layout = new QVBoxLayout(w);
    auto *form = new QFormLayout;
    const int device = d.id;
    layout->addWidget(heading(typeName(d.type)));
    layout->addLayout(form);
    form->addRow(tr("Label:"), textField(d.label, "label", anyText, 60, [=, this](const QString &text) {
        change([&](Design &x) { x.find(device)->label = text; });
    }));
    auto *name = textField(d.name, "name", nameText, MCF_DEVICE_NAME - 1, [=, this](const QString &text) {
        change([&](Design &x) { x.find(device)->name = text; });
    });
    name->setToolTip(tr("A short name without spaces, used in the file and by mcfabric-cli"));
    form->addRow(tr("Name:"), name);

    if (d.type == MCF_ROUTER) {
        auto *internet = new QCheckBox(tr("Connected to the internet"));
        internet->setObjectName("internet");
        internet->setChecked(std::any_of(d.ifaces.cbegin(), d.ifaces.cend(), [](const Design::Iface &i) { return i.nat; }));
        connect(internet, &QCheckBox::clicked, this, [=, this](bool on) {
            change([=](Design &x) { x.setInternet(device, on); });
        });
        form->addRow(QString(), internet);
    }
    /* One box for each interface, or for a switch each link. */
    struct Row { Design::End end; const Design::Link *link; };
    QList<Row> rows;
    for (const Design::Iface &i : d.ifaces)
        if (!i.nat)
            rows.append({{device, i.name}, nullptr});
    for (const Design::Link &link : std::as_const(design.links))
        for (const Design::End &end : link.end) {
            if (end.device != device)
                continue;
            bool found = false;
            for (Row &row : rows)
                if (d.type != MCF_SWITCH && row.end == end) {
                    row.link = &link;
                    found = true;
                }
            if (!found)
                rows.append({end, &link});
        }
    if (d.type == MCF_ROUTER || d.type == MCF_SWITCH) {
        layout->addWidget(heading(d.type == MCF_ROUTER ? tr("Interfaces") : tr("Links")));
        if (rows.isEmpty())
            layout->addWidget(hint(tr("None yet. Press Link and drag from here to another device.")));
    }
    for (const Row &row : std::as_const(rows)) {
        const Design::Iface *i = design.iface(row.end);
        const Design::End end = row.end;
        const int link = row.link ? row.link->id : 0;
        const Design::Device *other =
            row.link ? design.find(row.link->end[row.link->end[0].device == device].device) : nullptr;
        QString to = other ? tr("to %1").arg(other->label.isEmpty() ? other->name : other->label) : tr("not linked");
        QString key = QString("%1/%2").arg(device).arg(i ? i->name : QString::number(link));
        QString address = i ? i->address.section('/', 0, 0) : QString();
        const int vlan = i && d.type == MCF_ROUTER ? Design::vlanOf(i->name) : 0;
        const QString vlans = row.link && d.type == MCF_SWITCH ? vlanText(row.link->vlans()) : QString();
        auto *box = new Section(vlan ? tr("%1  VLAN %2  -  %3").arg(i->name).arg(vlan).arg(address) :
                                i ? tr("%1 %2").arg(i->name, to) + (address.isEmpty() ? "" : "  -  " + address) :
                                    tr("Link %1").arg(to) + (vlans.isEmpty() ? "" : "  -  " + vlans),
                                i ? "box-" + i->name : "box-" + other->name, opened.value(key, rows.size() == 1));
        box->header->setProperty("link", link);
        connect(box->header, &QToolButton::toggled, this, [=, this](bool on) {
            opened[key] = on;
            markOpen();
        });
        layout->addWidget(box);
        if (d.type == MCF_ROUTER || d.type == MCF_TEST) {
            bool router = d.type == MCF_ROUTER;
            box->form->addRow(tr("Address:"), textField(i->address, qPrintable("address-" + i->name), addressText_, 18,
                                                        [=, this](const QString &text) {
                change([&](Design &x) {
                    if (router)
                        x.setAddress(end, text);
                    else
                        x.iface(end)->address = text;
                });
            }));
        }
        if ((d.type == MCF_ROUTER || d.type == MCF_TEST) && design.hasIpv6())
            box->form->addRow(tr("IPv6 address:"), address6Field(end, *i));
        if (d.type == MCF_ROUTER) {
            auto *dhcp = new QCheckBox(tr("Give out addresses (DHCP)"));
            dhcp->setObjectName("dhcp-" + i->name);
            dhcp->setChecked(i->dhcp);
            connect(dhcp, &QCheckBox::clicked, this, [=, this](bool on) { change([=](Design &x) { x.setDhcp(end, on); }); });
            box->form->addRow(dhcp);
        }
        if (row.link)
            vlanRows(*row.link, box->form);
        if (d.type == MCF_ROUTER && row.link)
            addVlanRow(end, box->form);
        if (vlan) {
            const Design::End cable{device, i->name.section('.', 0, 0)};
            const Design::Link *by = nullptr;
            for (const Design::Link &l : std::as_const(design.links))
                if (l.end[0] == cable || l.end[1] == cable)
                    by = &l;
            if (!by || !by->vlans().startsWith("trunk=") || !by->carries(vlan))
                box->form->addRow(hint(tr("Not connected: the link of %1 does not carry VLAN %2.").arg(cable.iface).arg(vlan)));
            auto *drop = new QPushButton(tr("Remove this VLAN"));
            drop->setObjectName("drop-" + i->name);
            drop->setAutoDefault(false);
            connect(drop, &QPushButton::clicked, this, [=, this] { change([=](Design &x) { x.removeVlan(end); }); }, Qt::QueuedConnection);
            box->form->addRow(drop);
        }
        if (d.type == MCF_HOST) {
            bool served = design.dhcpFor(end);
            auto *reserved = textField(i->reserved, "reserved", addressText_, 15, [=, this](const QString &text) {
                change([&](Design &x) { x.iface(end)->reserved = text; });
            });
            reserved->setEnabled(served);
            reserved->setPlaceholderText(served ? tr("any") : tr("needs a router with DHCP"));
            box->form->addRow(tr("Reserved address:"), reserved);
        }
        if (!link)
            continue;
        QStringList others = row.link->settings;
        others.removeAll(row.link->vlans());
        if (!others.isEmpty())
            box->form->addRow(hint(others.join(", ")));
        auto *settings = new QPushButton(tr("Delay and loss..."));
        settings->setObjectName("settings-" + QString::number(link));
        settings->setAutoDefault(false);
        /* Later, because these replace the panel that the buttons are in. */
        connect(settings, &QPushButton::clicked, this, [=, this] { canvas->select(link); }, Qt::QueuedConnection);
        auto *unlink = new QPushButton(tr("Remove this link"));
        unlink->setObjectName("unlink-" + QString::number(link));
        unlink->setAutoDefault(false);
        connect(unlink, &QPushButton::clicked, this, [=, this] { remove(link); }, Qt::QueuedConnection);
        auto *buttons = new QHBoxLayout;
        buttons->addWidget(settings);
        buttons->addWidget(unlink);
        box->form->addRow(buttons);
    }

    if (d.type == MCF_TEST)
        trafficBoxes(d, layout);
    if (d.type == MCF_ROUTER && design.routing == MCF_MANUAL)
        routeBoxes(d, layout);
    if (d.type == MCF_ROUTER)
        firewallBox(d, layout);

    for (const Design::Iface &i : d.ifaces)
        if (i.nat) {
            layout->addWidget(heading(tr("Egress cost to the internet")));
            layout->addWidget(egressPanel({{device, i.name}}));
        }

    /* The same as the Link tool, for those who do not use a mouse. */
    auto *others = new QComboBox;
    others->setObjectName("linkTo");
    others->addItem(tr("Choose a device..."));
    for (const Design::Device &x : std::as_const(design.devices))
        if (x.id != device)
            others->addItem(x.label.isEmpty() ? x.name : x.label, x.id);
    connect(others, &QComboBox::activated, this, [=, this](int i) {
        if (i > 0)
            link(device, others->itemData(i).toInt());
    });
    auto *last = new QFormLayout;
    last->addRow(tr("Link it to:"), others);
    layout->addSpacing(12);
    layout->addLayout(last);
    if (d.type == MCF_HOST)
        layout->addWidget(hint(tr("Choose its virtual machine in the main window, after saving.")));
    layout->addStretch();
    return w;
}

QWidget *NetworkEditor::address6Field(const Design::End &end, const Design::Iface &i)
{
    auto *field = textField(i.address6, qPrintable("address6-" + i.name), address6Text_, 43, [=, this](const QString &text) {
        change([&](Design &x) { x.setAddress6(end, text); });
    });
    field->setPlaceholderText(tr("none"));
    field->setToolTip(tr("Like fd00:1::1/64. With 64 bits, virtual machines there get an IPv6 address by themselves."));
    return field;
}

/* The regions of a cloud, and what is between them. */
QWidget *NetworkEditor::cloudPanel(const Design::Device &d)
{
    const int cloud = d.id;
    auto *w = new QWidget;
    auto *layout = new QVBoxLayout(w);
    auto *form = new QFormLayout;
    layout->addWidget(heading(typeName(d.type)));
    layout->addLayout(form);
    form->addRow(tr("Label:"), textField(d.label, "label", anyText, 60, [=, this](const QString &text) {
        change([&](Design &x) { x.find(cloud)->label = text; });
    }));
    form->addRow(tr("Name:"), textField(d.name, "name", nameText, MCF_DEVICE_NAME - 1, [=, this](const QString &text) {
        change([&](Design &x) { x.find(cloud)->name = text; });
    }));
    layout->addWidget(heading(tr("Regions")));
    if (d.ifaces.isEmpty())
        layout->addWidget(hint(tr("None yet. Choose one below, such as aws.us-east-1. Then link hosts to it.")));
    for (const Design::Iface &i : d.ifaces) {
        const Design::End end{cloud, i.name};
        const QString key = QString("%1/%2").arg(cloud).arg(i.name), place = CloudCatalog::place(i.name);
        auto *box = new Section(place.isEmpty() ? i.name : QString("%1  -  %2").arg(i.name, place), "region-" + i.name, opened.value(key, false));
        connect(box->header, &QToolButton::toggled, this, [=, this](bool on) { opened[key] = on; });
        box->form->addRow(tr("Address:"), textField(i.address, qPrintable("address-" + i.name), addressText_, 18, [=, this](const QString &text) {
            change([&](Design &x) { x.setAddress(end, text); });
        }));
        if (design.hasIpv6())
            box->form->addRow(tr("IPv6 address:"), address6Field(end, i));
        auto *dhcp = new QCheckBox(tr("Give out addresses (DHCP)"));
        dhcp->setObjectName("dhcp-" + i.name);
        dhcp->setChecked(i.dhcp);
        connect(dhcp, &QCheckBox::clicked, this, [=, this](bool on) { change([=](Design &x) { x.setDhcp(end, on); }); });
        box->form->addRow(dhcp);
        auto *internet = new QCheckBox(tr("Connected to the internet"));
        internet->setObjectName("internet-" + i.name);
        internet->setChecked(i.nat);
        connect(internet, &QCheckBox::clicked, this, [=, this](bool on) { change([=](Design &x) { x.iface(end)->nat = on; }); });
        box->form->addRow(internet);
        auto *drop = new QPushButton(tr("Remove this region"));
        drop->setObjectName("drop-" + i.name);
        drop->setAutoDefault(false);
        connect(drop, &QPushButton::clicked, this, [=, this] { change([=](Design &x) { x.removeRegion(cloud, end.iface); }); }, Qt::QueuedConnection);
        box->form->addRow(drop);
        layout->addWidget(box);
    }
    auto *all = new QComboBox;
    all->setObjectName("regionName");
    all->setEditable(true);
    all->setInsertPolicy(QComboBox::NoInsert);
    all->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    const QStringList known = CloudCatalog::regions();
    for (const QString &name : known) {
        bool used = false;
        for (const Design::Iface &i : d.ifaces)
            used = used || i.name == name;
        const QString place = CloudCatalog::place(name);
        if (!used)
            all->addItem(place.isEmpty() ? name : QString("%1  -  %2").arg(name, place), name);
    }
    all->setCurrentIndex(-1);
    all->lineEdit()->setPlaceholderText(tr("Type a name or place"));
    all->completer()->setFilterMode(Qt::MatchContains);
    all->completer()->setCompletionMode(QCompleter::PopupCompletion);
    auto *addButton = new QPushButton(tr("Add"));
    addButton->setObjectName("addRegion");
    addButton->setAutoDefault(false);
    connect(addButton, &QPushButton::clicked, this, [=, this] {
        const int at = all->findText(all->currentText());
        const QString name = at >= 0 ? all->itemData(at).toString() : all->currentText().trimmed();
        QString problem;
        change([&](Design &x) { problem = x.addRegion(cloud, name); });
        if (!problem.isEmpty())
            say(name.isEmpty() ? tr("Choose a region from the list, or type a name of your own.") : problem);
    }, Qt::QueuedConnection);
    auto *row = new QHBoxLayout;
    row->addWidget(all, 1);
    row->addWidget(addButton);
    layout->addLayout(row);

    layout->addSpacing(8);
    layout->addWidget(heading(tr("Between regions")));
    layout->addWidget(hint(tr("Measured delays and list prices are filled in for the regions of AWS, Azure and Google. Change them as you like.")));
    auto *table = new RegionTable(false);
    QList<RegionWay> ways;
    for (const Design::Iface &a : d.ifaces) {
        QStringList to;
        for (const Design::Iface &b : d.ifaces)
            to.append(b.name);
        to.append("internet");
        for (const QString &b : std::as_const(to)) {
            const Design::Way way = design.way(cloud, a.name, b);
            ways.append({a.name, b, way.settings, way.price.isEmpty() ? -1 : way.price.toDouble(), -1, 0});
        }
    }
    table->display(ways, design.currency);
    connect(table, &RegionTable::changed, this, [=, this](const RegionWay &way, const RegionWay &back) {
        change([&](Design &x) {
            for (const RegionWay *r : {&way, &back})
                if (!r->from.isEmpty())
                    x.setWay(cloud, {r->from, r->to, r->settings, r->price < 0 ? QString() : QString::number(r->price, 'g', 10)});
        });
    }, Qt::QueuedConnection);
    layout->addWidget(table);
    layout->addStretch();
    return w;
}

void NetworkEditor::vlanRows(const Design::Link &link, QFormLayout *form)
{
    const int id = link.id;
    bool toSwitch = false, single = false, toHost = false;
    for (const Design::End &end : link.end) {
        const mcf_device_type type = design.find(end.device)->type;
        toSwitch = toSwitch || type == MCF_SWITCH;
        toHost = toHost || type == MCF_HOST;
        single = single || type == MCF_TEST || type == MCF_BACKBONE;
    }
    if (!toSwitch)
        return;
    const QString now = link.vlans(), value = now.section('=', 1);
    const int kind = !now.startsWith("trunk=") ? 0 : value == "all" ? 1 : 2;
    const auto use = [=, this](const QString &setting) { change([=](Design &d) { d.setVlans(id, setting); }); };
    if (!single) {
        auto *carries = new QComboBox;
        carries->setObjectName(QString("carries-%1").arg(id));
        carries->addItems({tr("One VLAN"), tr("All VLANs (trunk)"), tr("Some VLANs (trunk)")});
        carries->setCurrentIndex(kind);
        carries->setToolTip(tr("A trunk is a link for several VLANs. Use one between switches, and to a router that joins VLANs."));
        connect(carries, &QComboBox::activated, this, [=, this](int i) {
            QStringList all;
            for (const int vlan : design.vlansInUse())
                all.append(QString::number(vlan));
            if (i != kind)
                use(i == 0 ? QString() : i == 1 ? QString("trunk=all") : "trunk=" + (all.isEmpty() ? QString("1") : all.join(',')));
        });
        form->addRow(tr("Carries:"), carries);
    }
    if (kind == 0) {
        auto *vlan = new QSpinBox;
        vlan->setObjectName(QString("vlan-%1").arg(id));
        vlan->setRange(1, MCF_LAST_VLAN);
        vlan->setKeyboardTracking(false);
        vlan->setValue(now.isEmpty() ? 1 : value.toInt());
        vlan->setToolTip(tr("Devices in different VLANs cannot reach each other without a router, even on the same switch."));
        connect(vlan, &QSpinBox::valueChanged, this, [=](int n) { use(n == 1 ? QString() : QString("vlan=%1").arg(n)); });
        form->addRow(tr("VLAN:"), vlan);
    } else if (kind == 2) {
        auto *list = textField(QString(value).replace(",", ", "), qPrintable(QString("vlans-%1").arg(id)), "[0-9, ]*", 200, [=, this](const QString &text) {
            QStringList all;
            for (const QString &part : text.split(QRegularExpression("[, ]+"), Qt::SkipEmptyParts))
                if (!all.contains(part))
                    all.append(part);
            use("trunk=" + all.join(','));
        });
        list->setPlaceholderText(tr("such as 10, 20"));
        form->addRow(tr("VLANs:"), list);
    }
    if (kind && toHost)
        form->addRow(hint(tr("The virtual machine must be set up for VLANs too.")));
}

void NetworkEditor::addVlanRow(const Design::End &end, QFormLayout *form)
{
    bool possible = false;
    for (const Design::Link &link : std::as_const(design.links))
        for (int k = 0; k < 2; k++)
            possible = possible || (link.end[k] == end && design.find(link.end[!k].device)->type == MCF_SWITCH);
    if (!possible)
        return;
    int next = 10;
    const QList<int> used = design.vlansInUse();
    for (int i = int(used.size()) - 1; i >= 0; i--) /* the first that it does not have yet */
        if (!design.iface({end.device, QString("%1.%2").arg(end.iface).arg(used[i])}))
            next = used[i];
    while (design.iface({end.device, QString("%1.%2").arg(end.iface).arg(next)}))
        next += 10;
    auto *number = new QSpinBox;
    number->setObjectName("newVlan-" + end.iface);
    number->setRange(2, MCF_LAST_VLAN);
    number->setValue(next);
    auto *add = new QPushButton(tr("Add"));
    add->setObjectName("addVlan-" + end.iface);
    add->setAutoDefault(false);
    add->setToolTip(tr("Gives the router an address in this VLAN too, over the same cable. Then it can join VLANs."));
    connect(add, &QPushButton::clicked, this, [=, this] {
        QString problem;
        const int vlan = number->value();
        change([&](Design &x) { problem = x.addVlan(end, vlan); });
        if (!problem.isEmpty())
            say(problem);
        else
            opened[QString("%1/%2.%3").arg(end.device).arg(end.iface).arg(vlan)] = true;
    }, Qt::QueuedConnection);
    auto *row = new QHBoxLayout;
    row->addWidget(number, 1);
    row->addWidget(add);
    form->addRow(tr("Add a VLAN:"), row);
}

void NetworkEditor::firewallBox(const Design::Device &d, QVBoxLayout *layout)
{
    const int router = d.id;
    const QList<int> places = design.rulesOf(router);
    const QString key = QString("%1/firewall").arg(router);
    auto *box = new Section(places.isEmpty() && d.otherwise == "allow" ? tr("Firewall") : tr("Firewall: %n rule(s)", nullptr, int(places.size())),
                            "firewall", opened.value(key, false));
    connect(box->header, &QToolButton::toggled, this, [=, this](bool on) { opened[key] = on; });
    auto *p = new FirewallPanel(false);
    QList<FirewallRule> rules;
    for (const int i : places)
        rules.append(FirewallRule{design.ruleWords(design.rules[i]), 0});
    auto t = QSharedPointer<mcf_topology>::create();
    if (!mcf_topology_parse(t.data(), design.text().constData()))
        t.reset(); /* names can be looked up only while the drawing has no mistakes */
    p->display(t, rules, {{d.otherwise}});
    /* Later, because these replace the panel. */
    connect(p, &FirewallPanel::added, this, [=, this](const QStringList &words) {
        change([&](Design &x) { x.rules.append(x.rule(router, words)); }); }, Qt::QueuedConnection);
    connect(p, &FirewallPanel::changed, this, [=, this](int at, const QStringList &words) {
        change([&](Design &x) { x.rules[places[at - 1]] = x.rule(router, words); }); }, Qt::QueuedConnection);
    connect(p, &FirewallPanel::removed, this, [=, this](int at) {
        change([&](Design &x) { x.rules.removeAt(places[at - 1]); }); }, Qt::QueuedConnection);
    connect(p, &FirewallPanel::moved, this, [=, this](int from, int to) {
        change([&](Design &x) { x.rules.move(places[from - 1], places[to - 1]); }); }, Qt::QueuedConnection);
    connect(p, &FirewallPanel::restChanged, this, [=, this](const QString &verdict) {
        change([&](Design &x) { x.find(router)->otherwise = verdict; }); }, Qt::QueuedConnection);
    box->form->addRow(p);
    layout->addWidget(box);
}

/* The routes that were set for a router, each in a box. */
void NetworkEditor::routeBoxes(const Design::Device &d, QVBoxLayout *layout)
{
    const int router = d.id;
    layout->addWidget(heading(tr("Routes")));
    int count = 0;
    for (int n = 0; n < design.routes.size(); n++) {
        const Design::Route &r = design.routes[n];
        if (r.router != router)
            continue;
        const QStringList words = design.routeWords(r);
        const Design::Device *next = design.find(r.via.device);
        const QString name = "route-" + words[0], key = QString("%1/%2").arg(router).arg(name);
        auto *box = new Section(tr("%1 through %2").arg(words[0] == "default" ? tr("Everything else") : words[0] == "::/0" ? tr("Everything else by IPv6") : words[0], next ? next->label : words[1]),
                                name, opened.value(key, false));
        connect(box->header, &QToolButton::toggled, this, [=, this](bool on) { opened[key] = on; });
        box->form->addRow(hint(tr("Next router: %1").arg(words[1])));
        auto *edit = new QPushButton(tr("Change...")), *drop = new QPushButton(tr("Remove"));
        edit->setObjectName("change-" + name);
        drop->setObjectName("drop-" + name);
        connect(edit, &QPushButton::clicked, this, [=, this] { editRoute(router, n); }, Qt::QueuedConnection);
        connect(drop, &QPushButton::clicked, this, [=, this] { change([n](Design &x) { x.routes.removeAt(n); }); }, Qt::QueuedConnection);
        auto *row = new QHBoxLayout;
        for (QPushButton *b : {edit, drop}) {
            b->setAutoDefault(false);
            row->addWidget(b);
        }
        box->form->addRow(row);
        layout->addWidget(box);
        count++;
    }
    if (!count)
        layout->addWidget(hint(tr("None yet. This router knows only the networks that it is linked to.")));
    auto *add = new QPushButton(tr("Add a route..."));
    add->setObjectName("addRoute");
    add->setAutoDefault(false);
    connect(add, &QPushButton::clicked, this, [=, this] { editRoute(router, -1); }, Qt::QueuedConnection);
    layout->addWidget(add, 0, Qt::AlignLeft);
}

void NetworkEditor::editRoute(int router, int at)
{
    auto t = QSharedPointer<mcf_topology>::create();
    if (!mcf_topology_parse(t.data(), design.text().constData())) {
        say(tr("First correct the mistake: %1").arg(design.problem()));
        return;
    }
    QStringList words = at >= 0 ? design.routeWords(design.routes[at]) : QStringList(), taken;
    for (int i = 0; i < design.routes.size(); i++)
        if (i != at && design.routes[i].router == router)
            taken.append(design.routeWords(design.routes[i])[0]);
    if (!askRoute(this, *t, design.find(router)->name, taken, &words))
        return;
    change([&](Design &x) {
        const Design::Route r = x.route(router, words);
        if (at >= 0)
            x.routes[at] = r;
        else
            x.routes.append(r);
    });
}

/* What a test host sends, and where it listens, each in a box. */
void NetworkEditor::trafficBoxes(const Design::Device &d, QVBoxLayout *layout)
{
    const int device = d.id;
    layout->addWidget(heading(tr("Traffic")));
    layout->addWidget(hint(tr("What it sends begins when you press Start in the window of this device, while the network is on.")));
    auto button = [this](const QString &text, const QString &name, std::function<void()> then) {
        auto *b = new QPushButton(text);
        b->setObjectName(name);
        b->setAutoDefault(false);
        connect(b, &QPushButton::clicked, this, then, Qt::QueuedConnection); /* the panel is made anew */
        return b;
    };
    auto box = [&](const QString &title, const QString &name, const QString &more, std::function<void()> edit, std::function<void()> drop) {
        const QString key = QString("%1/%2").arg(device).arg(name);
        auto *s = new Section(title, name, opened.value(key, false));
        connect(s->header, &QToolButton::toggled, this, [=, this](bool on) { opened[key] = on; });
        if (!more.isEmpty())
            s->form->addRow(hint(more));
        auto *row = new QHBoxLayout;
        row->addWidget(button(tr("Change..."), "change-" + name, edit));
        row->addWidget(button(tr("Remove"), "drop-" + name, drop));
        s->form->addRow(row);
        layout->addWidget(s);
    };
    for (int i = 0; i < d.flows.size(); i++) {
        const QStringList words = design.flowWords(d.flows[i]);
        const Design::Device *to = design.find(d.flows[i].to);
        box(flowText(readFlow(words), to ? to->label : words.value(1)), "flow-" + words[0], words.join(' '),
            [=, this] { editFlow(device, i); }, [=, this] { change([=](Design &x) { x.find(device)->flows.removeAt(i); }); });
    }
    for (int i = 0; i < d.listeners.size(); i++)
        box(listenerText(d.listeners[i]), "listener-" + d.listeners[i].join('-'), QString(),
            [=, this] { editListener(device, i); }, [=, this] { change([=](Design &x) { x.find(device)->listeners.removeAt(i); }); });
    for (int i = 0; i < d.forwards.size(); i++) {
        const QStringList words = design.forwardWords(d.forwards[i]);
        const Design::Device *to = design.find(d.forwards[i].to);
        box(forwardText(words, to ? to->label : words[2]), "forward-" + words[0] + "-" + words[1], QString(),
            [=, this] { editForward(device, i); }, [=, this] { change([=](Design &x) { x.find(device)->forwards.removeAt(i); }); });
    }
    auto *row = new QHBoxLayout;
    row->addWidget(button(tr("Send..."), "addFlow", [=, this] { editFlow(device, -1); }));
    row->addWidget(button(tr("Listen..."), "addListener", [=, this] { editListener(device, -1); }));
    row->addWidget(button(tr("Forward..."), "addForward", [=, this] { editForward(device, -1); }));
    row->addStretch();
    layout->addLayout(row);
}

QList<FlowTarget> NetworkEditor::targets(int device) const
{
    QList<FlowTarget> found;
    for (mcf_device_type type : {MCF_TEST, MCF_HOST, MCF_ROUTER})
        for (const Design::Device &x : std::as_const(design.devices))
            for (const Design::Iface &i : x.type == type && x.id != device ? x.ifaces : QList<Design::Iface>()) {
                const bool several = type == MCF_HOST && x.ifaces.size() > 1; /* each has its own VM */
                found.append({several ? QString("%1 (%2)").arg(x.label, i.name) : x.label, several ? x.name + "." + i.name : x.name, deviceIcon(type)});
                if (!several)
                    break;
            }
    return found;
}

EgressPanel *NetworkEditor::egressPanel(const QList<Design::End> &ends)
{
    auto *p = new EgressPanel(false);
    QList<EgressSource> sources;
    QList<EgressRule> rules;
    QMap<QString, Design::End> byName;
    for (const Design::End &end : ends) {
        const Design::Device *d = design.find(end.device);
        if (d->type == MCF_SWITCH || d->type == MCF_BACKBONE)
            continue;
        const QString name = d->name + "." + end.iface;
        QString other = tr("the internet");
        for (const Design::Link &link : std::as_const(design.links))
            for (int k = 0; k < 2; k++)
                if (link.end[k].device == end.device && link.end[k].iface == (d->type == MCF_ROUTER ? end.iface.section('.', 0, 0) : end.iface))
                    other = design.find(link.end[!k].device)->label;
        if (const int vlan = d->type == MCF_ROUTER ? Design::vlanOf(end.iface) : 0)
            other = tr("%1, VLAN %2").arg(other).arg(vlan);
        byName[name] = end;
        sources.append({name, tr("%1 to %2").arg(d->label, other), targets(end.device)});
        for (const Design::Egress &e : std::as_const(design.egress))
            if (e.from == end)
                rules.append({name, design.egressTo(e), e.price.toDouble()});
    }
    p->display(sources, rules, design.currency);
    /* Later, because these replace the panel. */
    connect(p, &EgressPanel::changed, this, [this, byName](const QString &from, const QString &before, const QString &to, const QString &price) {
        change([&](Design &d) { d.setEgress(byName[from], before, to, price); });
    }, Qt::QueuedConnection);
    connect(p, &EgressPanel::removed, this, [this, byName](const QString &from, const QString &to) {
        change([&](Design &d) { d.removeEgress(byName[from], to); });
    }, Qt::QueuedConnection);
    return p;
}

void NetworkEditor::editEvents()
{
    QDialog d(this);
    d.setObjectName("editorEvents");
    d.setWindowTitle(tr("Timed events"));
    auto *about = new QLabel;
    about->setObjectName("editorEventsAbout");
    about->setWordWrap(true);
    auto *list = new EventsPanel(false);
    auto *early = new QCheckBox(tr("Start together with the network"));
    early->setObjectName("eventsAuto");
    early->setChecked(design.eventsAtStart);
    connect(early, &QCheckBox::toggled, this, [this](bool on) { change([on](Design &x) { x.eventsAtStart = on; }); });
    auto t = QSharedPointer<mcf_topology>::create();
    const auto show = [&] {
        /* Names can be looked up only while the drawing has no mistakes. */
        const bool good = mcf_topology_parse(t.data(), design.text().constData());
        QList<QPair<qint64, TimedEvent>> all;
        for (int i = 0; good && i < design.events.size(); i++)
            all.append({t->events[i].at_ms, {i + 1, design.eventWords(design.events[i]), {}, {}}});
        std::stable_sort(all.begin(), all.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
        QList<TimedEvent> events;
        for (const auto &e : std::as_const(all))
            events.append(e.second);
        list->setUsable(good);
        list->display(t, events);
        about->setText(good ? tr("These happen at set times after you press <b>Timed events</b> and <b>Start</b> in the running network. "
                                 "They can repeat a test in exactly the same way.") : tr("First correct the mistake: %1").arg(design.problem()));
    };
    connect(list, &EventsPanel::changed, &d, [&](int id, const QStringList &words) {
        change([&](Design &x) {
            const Design::Event e = x.event(words, *t);
            if (id > 0 && id <= x.events.size())
                x.events[id - 1] = e;
            else
                x.events.append(e);
        });
        show();
    });
    connect(list, &EventsPanel::removed, &d, [&](int id) {
        change([id](Design &x) { x.events.removeAt(id - 1); });
        show();
    });
    auto *close = new QDialogButtonBox(QDialogButtonBox::Close);
    close->button(QDialogButtonBox::Close)->setAutoDefault(false);
    connect(close, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    auto *layout = new QVBoxLayout(&d);
    layout->addWidget(about);
    layout->addWidget(list, 1);
    layout->addWidget(early);
    layout->addWidget(close);
    d.resize(600, 420);
    show();
    d.exec();
}

void NetworkEditor::editFlow(int device, int at)
{
    const Design::Device *d = design.find(device);
    QStringList words = at >= 0 ? design.flowWords(d->flows[at]) : QStringList(), taken;
    for (int i = 0; i < d->flows.size(); i++)
        if (i != at)
            taken.append(d->flows[i].words.value(0));
    const bool six = std::any_of(d->ifaces.cbegin(), d->ifaces.cend(), [](const Design::Iface &i) { return !i.address6.isEmpty(); });
    if (!askFlow(this, targets(device), taken, six, &words))
        return;
    change([&](Design &x) {
        const Design::Flow flow = x.flow(words);
        if (at >= 0)
            x.find(device)->flows[at] = flow;
        else
            x.find(device)->flows.append(flow);
    });
}

void NetworkEditor::editForward(int device, int at)
{
    QStringList words = at >= 0 ? design.forwardWords(design.find(device)->forwards[at]) : QStringList();
    if (!askForward(this, targets(device), &words))
        return;
    change([&](Design &x) {
        const Design::Flow f = x.forward(words);
        if (at >= 0)
            x.find(device)->forwards[at] = f;
        else
            x.find(device)->forwards.append(f);
    });
}

void NetworkEditor::editListener(int device, int at)
{
    QStringList words = at >= 0 ? design.find(device)->listeners[at] : QStringList();
    if (!askListener(this, &words))
        return;
    change([&](Design &x) {
        if (at >= 0)
            x.find(device)->listeners[at] = words;
        else
            x.find(device)->listeners.append(words);
    });
}

QWidget *NetworkEditor::linkPanel(const Design::Link &link)
{
    mcf_link_settings now{};
    for (const QString &setting : link.settings)
        mcf_settings_apply(&now, setting.toUtf8().constData());
    auto *w = new QWidget;
    auto *layout = new QVBoxLayout(w);
    layout->addWidget(heading(tr("Link")));
    layout->addWidget(hint(tr("%1 to %2").arg(design.find(link.end[0].device)->label, design.find(link.end[1].device)->label)));
    const int id = link.id;
    auto *vlans = new QFormLayout;
    vlanRows(link, vlans);
    if (vlans->rowCount())
        layout->addLayout(vlans);
    else
        delete vlans;
    auto *form = new LinkForm(design.mtu);
    form->display(now);
    connect(form, &LinkForm::changed, this, [=, this](const QString &name, const QString &value) {
        change([&](Design &d) { d.setLink(id, name, value); });
    });
    layout->addWidget(form);
    layout->addWidget(heading(tr("Egress cost")));
    QList<Design::End> ends{link.end[0], link.end[1]};
    for (const Design::End &end : link.end)
        if (const Design::Device *d = design.find(end.device); d->type == MCF_ROUTER)
            for (const Design::Iface &i : d->ifaces)
                if (i.name.startsWith(end.iface + "."))
                    ends.append({end.device, i.name});
    layout->addWidget(egressPanel(ends));
    auto *unlink = new QPushButton(tr("Remove this link"));
    unlink->setObjectName("unlink");
    unlink->setAutoDefault(false);
    connect(unlink, &QPushButton::clicked, this, [=, this] { remove(id); }, Qt::QueuedConnection);
    layout->addSpacing(8);
    layout->addWidget(unlink, 0, Qt::AlignLeft);
    layout->addStretch();
    return w;
}
