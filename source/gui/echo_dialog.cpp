/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/echo_dialog.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>
#include <QtConcurrent>

EchoDialog::EchoDialog(const mcf_vm_manager &m, const NetInfo &net, QWidget *parent)
    : QDialog(parent), manager(m), network(net.id), closed(std::make_shared<std::atomic<bool>>(false))
{
    setWindowTitle(tr("Test the network"));
    from = new QComboBox;
    from->setObjectName("from");
    to = new QComboBox;
    to->setObjectName("to");
    to->setEditable(true);
    to->setInsertPolicy(QComboBox::NoInsert);
    const mcf_topology &t = *net.topology;
    for (int i = 0; i < t.iface_count; i++) {
        const mcf_iface &x = t.ifaces[i];
        const mcf_device &d = t.devices[x.device];
        QString name = ifaceName(t, i), label = QString::fromUtf8(d.label), address = addressText(x.address);
        if (d.type == MCF_ECHO)
            from->addItem(QString("%1 (%2)").arg(label, address), name);
        if (d.type == MCF_HOST && !x.wildcard)
            to->addItem(hostTitle(t, i), name);
        else if (x.address)
            to->addItem(QString("%1 (%2)").arg(label, address), address);
    }
    for (int i = 0; i < to->count(); i++) /* start with something other than itself */
        if (to->itemText(i) != from->currentText() && to->itemText(i).startsWith(tr("Echo"))) {
            to->setCurrentIndex(i);
            break;
        }

    ping = new QPushButton(tr("&Ping"));
    ping->setObjectName("ping");
    ping->setToolTip(tr("Ask it to answer, four times"));
    trace = new QPushButton(tr("&Trace the way"));
    trace->setObjectName("trace");
    trace->setToolTip(tr("Show every router on the way, like traceroute"));
    result = new QPlainTextEdit;
    result->setObjectName("result");
    result->setAccessibleName(tr("Result"));
    result->setReadOnly(true);
    result->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    connect(ping, &QPushButton::clicked, this, [this] { test(false); });
    connect(trace, &QPushButton::clicked, this, [this] { test(true); });

    auto *form = new QFormLayout;
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    form->addRow(tr("&From:"), from);
    form->addRow(tr("T&o, or an address:"), to);
    auto *row = new QHBoxLayout;
    row->addWidget(ping);
    row->addWidget(trace);
    row->addStretch();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    auto *layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addLayout(row);
    layout->addWidget(result, 1);
    layout->addWidget(buttons);
    buttons->button(QDialogButtonBox::Close)->setAutoDefault(false);
    ping->setDefault(true);
    resize(520, 420);
}

EchoDialog::~EchoDialog() { *closed = true; }

struct Lines {
    QPromise<QString> *promise;
    std::shared_ptr<std::atomic<bool>> closed;
};

static int addLine(void *context, const char *line)
{
    auto *lines = static_cast<Lines *>(context);
    lines->promise->addResult(QString::fromUtf8(line));
    return !*lines->closed;
}

void EchoDialog::test(bool way)
{
    int chosen = to->findText(to->currentText());
    QString target = chosen >= 0 ? to->itemData(chosen).toString() : to->currentText().trimmed();
    QString source = from->currentData().toString();
    result->clear();
    ping->setEnabled(false);
    trace->setEnabled(false);
    auto *watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcherBase::resultReadyAt, this, [this, watcher](int i) {
        result->appendPlainText(watcher->resultAt(i));
    });
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
        watcher->deleteLater();
        ping->setEnabled(true);
        trace->setEnabled(true);
    });
    watcher->setFuture(QtConcurrent::run([m = manager, id = network, source, target, way, stop = closed]
                                         (QPromise<QString> &promise) mutable {
        Lines lines{&promise, stop};
        if (!mcf_lab_test(&m, id.toUtf8().constData(), source.toUtf8().constData(), target.toUtf8().constData(),
                          way, addLine, &lines))
            promise.addResult(QString::fromUtf8(m.message));
    }));
}
