/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <QDialog>
#include <QIcon>
#include <QString>
#include <QVector>

class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QLabel;
class QTimer;

namespace Ladybird {

class MagicBoxDialog final : public QDialog {
public:
    enum class ItemKind {
        Command,
        Tab,
        Stack,
    };

    struct Item {
        ItemKind kind { ItemKind::Command };
        QString id;
        QString title;
        QString detail;
        QString shortcut;
        QIcon icon;
    };

    explicit MagicBoxDialog(QWidget*, QVector<Item>);

    QString query() const;
    Optional<Item> selected_item() const;

private:
    virtual bool eventFilter(QObject*, QEvent*) override;
    void schedule_filter();
    void filter_items();

    QVector<Item> m_items;
    QLineEdit* m_query { nullptr };
    QListWidget* m_results { nullptr };
    QLabel* m_hint { nullptr };
    QTimer* m_filter_timer { nullptr };
};

}
