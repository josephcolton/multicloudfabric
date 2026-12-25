/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/link_form.h"

#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QSignalBlocker>

/* Shows 50 rather than 50.000, and 1300 rather than 1,300. */
class NumberField : public QDoubleSpinBox {
public:
    QString textFromValue(double value) const override
    {
        QLocale plain = locale();
        plain.setNumberOptions(QLocale::OmitGroupSeparator);
        return plain.toString(value, 'f', QLocale::FloatingPointShortest);
    }
};

static QString valueText(double value, const QString &unit)
{
    return QString::number(value, 'f', QLocale::FloatingPointShortest) + unit;
}

LinkForm::LinkForm(unsigned mtu, QWidget *parent) : QWidget(parent), usualMtu(mtu)
{
    auto *form = new QFormLayout(this);
    form->setContentsMargins(0, 0, 0, 0);
    struct Kind { const char *name; QString title, unit, suffix, off, none; double least, usual, most; };
    const Kind kinds[] = {
        {"delay", tr("Delay:"), "ms", tr(" ms"), tr("none"), "0ms", 0, 0, 60000},
        {"jitter", tr("Jitter:"), "ms", tr(" ms"), tr("none"), "0ms", 0, 0, 60000},
        {"loss", tr("Loss:"), "%", tr(" %"), tr("none"), "0%", 0, 0, 100},
        {"bandwidth", tr("Bandwidth:"), "mbps", tr(" Mbps"), tr("unlimited"), "unlimited", 0, 0, 100000},
        {"mtu", tr("MTU:"), "", tr(" bytes"), "", QString("%1").arg(mtu), MCF_LOWEST_MTU, double(mtu), MCF_HIGHEST_MTU}};
    for (const Kind &k : kinds) {
        auto *box = new NumberField;
        box->setObjectName(k.name);
        box->setDecimals(k.least > 0 ? 0 : 3);
        box->setRange(k.least, k.most);
        box->setStepType(QAbstractSpinBox::AdaptiveDecimalStepType);
        box->setSpecialValueText(k.off);
        box->setSuffix(k.suffix);
        box->setKeyboardTracking(false);
        connect(box, &QDoubleSpinBox::valueChanged, this, [this, name = QString(k.name), unit = k.unit, usual = k.usual](double value) {
            emit changed(name, value != usual ? valueText(value, unit) : QString());
        });
        form->addRow(k.title, box);
        fields.append({k.name, k.unit, k.none, k.usual, box});
    }
    auto *note = new QLabel(tr("These apply in each direction, so a ping takes twice the delay. The MTU is the largest "
                               "packet that fits. Routers split a larger one, or tell its sender. Switches drop it."));
    note->setWordWrap(true);
    form->addRow(note);
}

void LinkForm::display(const mcf_link_settings &s)
{
    const double values[] = {double(s.delay_us) / 1000, double(s.jitter_us) / 1000, s.loss * 100,
                             double(s.bandwidth_bps) / 1e6, double(s.mtu ? s.mtu : usualMtu)};
    for (int i = 0; i < fields.size(); i++) {
        QSignalBlocker block(fields[i].box);
        fields[i].box->setValue(values[i]);
    }
}

QStringList LinkForm::settings() const
{
    QStringList all;
    for (const Field &f : fields)
        all.append(f.name + "=" + (f.box->value() != f.usual ? valueText(f.box->value(), f.unit) : f.none));
    return all;
}
