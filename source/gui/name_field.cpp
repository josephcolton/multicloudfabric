/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gui/name_field.h"

#include <algorithm>

#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QVBoxLayout>

void markWrong(QLineEdit *field, bool wrong)
{
    QString style = wrong ? "QLineEdit { color: #d32f2f; border: 2px solid #d32f2f; border-radius: 4px; padding: 3px; }" : "";
    if (field->styleSheet() != style)
        field->setStyleSheet(style);
}

NameField::NameField(const mcf_vm_manager &m, const QStringList &names, const QString &example)
    : manager(m), taken(names)
{
    edit = new QLineEdit;
    edit->setObjectName("name");
    edit->setPlaceholderText(example);
    edit->setMaxLength(MCF_NAME - 1);
    note = new QLabel;
    note->setObjectName("nameNote");
    note->setStyleSheet("color: #d32f2f; font-weight: bold;");
    use = new QPushButton;
    use->setObjectName("useName");
    use->setAutoDefault(false);
    auto *below = new QWidget;
    auto *row = new QHBoxLayout(below);
    row->setContentsMargins(0, 0, 0, 0);
    row->addWidget(note);
    row->addWidget(use);
    row->addStretch();
    below->setFixedHeight(use->sizeHint().height()); /* so that nothing moves when it appears */
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);
    layout->addWidget(edit);
    layout->addWidget(below);
    setFocusProxy(edit);
    connect(edit, &QLineEdit::textChanged, this, [this] {
        check();
        emit changed();
    });
    connect(use, &QPushButton::clicked, this, [this] {
        edit->setText(better());
        edit->setFocus();
    });
    check();
}

QString NameField::text() const { return edit->text(); }

void NameField::check()
{
    QString why = reason(), name = why.isEmpty() ? QString() : better();
    markWrong(edit, !why.isEmpty());
    note->setText(why);
    edit->setAccessibleDescription(why);
    use->setText(tr("Use %1").arg(name));
    use->setVisible(!name.isEmpty());
}

bool NameField::allowed(const QString &name) const
{
    mcf_vm_manager m = manager;
    return mcf_valid_name(&m, name.toUtf8().constData()) && !taken.contains(name);
}

QString NameField::reason() const
{
    const QString name = edit->text();
    if (name.isEmpty() || allowed(name))
        return QString();
    if (taken.contains(name))
        return tr("This name is already used.");
    static const QRegularExpression symbols("[^A-Za-z0-9 -]"), capitals("[A-Z]");
    QStringList why;
    if (name.contains(capitals))
        why.append(tr("No capital letters."));
    if (name.contains(' '))
        why.append(tr("No spaces."));
    if (name.contains(symbols))
        why.append(tr("Only letters, digits and hyphens."));
    if (why.isEmpty())
        why.append(name.startsWith('-') || name.endsWith('-') ? tr("No hyphen at the start or end.") :
                                                                tr("Windows does not allow this name."));
    return why.join(' ');
}

QString NameField::better() const
{
    static const QRegularExpression others("[^a-z0-9]+"), ends("\\A-+|-+\\z");
    QString name = edit->text().toLower().replace(others, "-").remove(ends);
    if (name.isEmpty())
        return QString();
    if (allowed(name))
        return name;
    for (int i = 2; i < 100; i++)
        if (QString more = QString("%1-%2").arg(name.left(MCF_NAME - 4)).arg(i); allowed(more))
            return more;
    return QString();
}
