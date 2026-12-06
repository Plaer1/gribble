/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Optional.h>
#include <AK/StdLibExtras.h>
#include <UI/Qt/MagicBoxDialog.h>

#include <QEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>

namespace Ladybird {

static constexpr int maximum_visible_results = 60;

MagicBoxDialog::MagicBoxDialog(QWidget* parent, QVector<Item> items)
    : QDialog(parent, Qt::Dialog)
    , m_items(AK::move(items))
{
    setObjectName(QStringLiteral("MagicBoxDialog"));
    setWindowTitle(tr("Magic Box"));
    setWindowModality(Qt::WindowModal);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(10);

    m_query = new QLineEdit(this);
    m_query->setObjectName(QStringLiteral("MagicBoxQuery"));
    m_query->setPlaceholderText(tr("Search commands, tabs, stacks, or enter an address"));
    m_query->setAccessibleName(tr("Search commands, tabs, stacks, or enter an address"));
    layout->addWidget(m_query);

    m_results = new QListWidget(this);
    m_results->setObjectName(QStringLiteral("MagicBoxResults"));
    m_results->setSelectionMode(QAbstractItemView::SingleSelection);
    m_results->setUniformItemSizes(true);
    m_results->setWordWrap(true);
    m_results->setMinimumWidth(0);
    m_results->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    layout->addWidget(m_results, 1);

    m_hint = new QLabel(tr("Enter opens the selected result, or submits your text when there are no matches. Escape closes Magic Box."), this);
    m_hint->setObjectName(QStringLiteral("MagicBoxKeyboardHint"));
    m_hint->setWordWrap(true);
    m_hint->setMinimumWidth(0);
    layout->addWidget(m_hint);

    m_filter_timer = new QTimer(this);
    m_filter_timer->setSingleShot(true);
    m_filter_timer->setInterval(60);
    connect(m_filter_timer, &QTimer::timeout, this, &MagicBoxDialog::filter_items);
    connect(m_query, &QLineEdit::textChanged, this, [this] { schedule_filter(); });
    connect(m_results, &QListWidget::itemActivated, this, [this] { accept(); });
    connect(m_results, &QListWidget::itemClicked, this, [this] { accept(); });
    m_query->installEventFilter(this);

    filter_items();
    m_query->setFocus(Qt::OtherFocusReason);
}

QString MagicBoxDialog::query() const
{
    return m_query->text().trimmed();
}

Optional<MagicBoxDialog::Item> MagicBoxDialog::selected_item() const
{
    auto* selected = m_results->currentItem();
    if (!selected)
        return {};
    bool ok = false;
    auto index = selected->data(Qt::UserRole).toInt(&ok);
    if (!ok || index < 0 || index >= m_items.size())
        return {};
    return m_items.at(index);
}

bool MagicBoxDialog::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_query && event->type() == QEvent::KeyPress) {
        auto* key_event = static_cast<QKeyEvent*>(event);
        if (key_event->key() == Qt::Key_Escape) {
            reject();
            return true;
        }
        if (key_event->key() == Qt::Key_Return || key_event->key() == Qt::Key_Enter) {
            if (m_filter_timer->isActive()) {
                m_filter_timer->stop();
                filter_items();
            }
            accept();
            return true;
        }
        if (key_event->key() == Qt::Key_Down || key_event->key() == Qt::Key_Up) {
            auto is_down = key_event->key() == Qt::Key_Down;
            if (m_filter_timer->isActive()) {
                m_filter_timer->stop();
                filter_items();
                if (m_results->count() > 0)
                    m_results->setCurrentRow(is_down ? 0 : m_results->count() - 1);
                return true;
            }
            if (m_results->count() > 0) {
                auto row = m_results->currentRow();
                if (row < 0)
                    row = is_down ? 0 : m_results->count() - 1;
                else
                    row = qBound(0, row + (is_down ? 1 : -1), m_results->count() - 1);
                m_results->setCurrentRow(row);
            }
            return true;
        }
    }
    return QDialog::eventFilter(watched, event);
}

void MagicBoxDialog::schedule_filter()
{
    m_filter_timer->start();
}

void MagicBoxDialog::filter_items()
{
    m_results->clear();
    auto normalized_query = query().toCaseFolded().simplified();
    auto terms = normalized_query.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    int added = 0;
    for (qsizetype index = 0; index < m_items.size() && added < maximum_visible_results; ++index) {
        auto const& item = m_items.at(index);
        auto haystack = (item.title + QLatin1Char(' ') + item.detail + QLatin1Char(' ') + item.id).toCaseFolded();
        if (!std::all_of(terms.begin(), terms.end(), [&](auto const& term) { return haystack.contains(term); }))
            continue;

        auto title = item.title;
        if (!item.shortcut.isEmpty())
            title += QStringLiteral("    ") + item.shortcut;
        auto* row = new QListWidgetItem(item.icon, title + QLatin1Char('\n') + item.detail, m_results);
        row->setData(Qt::UserRole, static_cast<int>(index));
        auto tooltip = item.title + QLatin1Char('\n') + item.detail;
        if (!item.shortcut.isEmpty())
            tooltip += QLatin1Char('\n') + item.shortcut;
        row->setToolTip(tooltip);
        row->setSizeHint({ 0, 48 });
        ++added;
    }
    if (m_results->count() > 0 && !normalized_query.isEmpty())
        m_results->setCurrentRow(0);
    else
        m_results->setCurrentRow(-1);
}

}
