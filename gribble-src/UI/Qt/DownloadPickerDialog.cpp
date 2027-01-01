/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/StdLibExtras.h>
#include <LibWebCommon/Downloads/DownloadPlanner.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/TorrentPicker.h>
#include <UI/Qt/DownloadCenterWindow.h>
#include <UI/Qt/DownloadPickerDialog.h>
#include <UI/Qt/DownloadHeaderView.h>
#include <UI/Qt/RemoteDownloadCenter.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/Theme.h>

#include <QAbstractTableModel>
#include <QBrush>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGridLayout>
#include <QFont>
#include <QHash>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QListView>
#include <QMessageBox>
#include <QPalette>
#include <QPushButton>
#include <QSet>
#include <QTableView>
#include <QTextEdit>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>

namespace Ladybird {

static void apply_download_panel_palette(QWidget& widget, Theme::PanelColors const& panel)
{
    auto palette = widget.palette();
    for (auto group : { QPalette::Active, QPalette::Inactive, QPalette::Disabled }) {
        auto ink = group == QPalette::Disabled ? panel.muted : panel.text;
        palette.setColor(group, QPalette::Window, panel.surface);
        palette.setColor(group, QPalette::WindowText, ink);
        palette.setColor(group, QPalette::Base, panel.page);
        palette.setColor(group, QPalette::AlternateBase, panel.surface);
        palette.setColor(group, QPalette::Text, ink);
        palette.setColor(group, QPalette::Button, panel.control);
        palette.setColor(group, QPalette::ButtonText, ink);
        palette.setColor(group, QPalette::PlaceholderText, panel.muted);
        palette.setColor(group, QPalette::Highlight, panel.pressed);
        palette.setColor(group, QPalette::HighlightedText, panel.text);
    }
    widget.setPalette(palette);
}

static QString get_string(JsonObject const& object, StringView key)
{
    return qstring_from_ak_string(object.get_string(key).value_or(String {}));
}

static JsonArray json_array_from(Vector<JsonObject> const& objects)
{
    JsonArray array;
    for (auto const& object : objects)
        array.must_append(object);
    return array;
}

class DownloadCandidateTableModel final : public QAbstractTableModel {
public:
    enum Column { Include, Name, Kind, Page, Address, ColumnCount };

    explicit DownloadCandidateTableModel(QObject* parent)
        : QAbstractTableModel(parent)
    {
    }

    int rowCount(QModelIndex const& parent = {}) const override
    {
        return parent.isValid() ? 0 : static_cast<int>(m_rows.size());
    }

    int columnCount(QModelIndex const& parent = {}) const override
    {
        return parent.isValid() ? 0 : ColumnCount;
    }

    QVariant data(QModelIndex const& index, int role) const override
    {
        if (!index.isValid() || index.row() < 0 || static_cast<size_t>(index.row()) >= m_rows.size())
            return {};
        auto const& row = m_rows[static_cast<size_t>(index.row())];
        auto url = get_string(row.candidate, "url"sv);
        auto name = get_string(row.candidate, "filename"sv);
        if (name.isEmpty())
            name = get_string(row.candidate, "title"sv);
        if (name.isEmpty())
            name = url.section('/', -1);
        auto page = get_string(row.candidate, "pageTitle"sv);
        auto kind = get_string(row.candidate, "kind"sv);

        if (index.column() == Include && role == Qt::CheckStateRole)
            return is_selected(static_cast<int>(row.source_index)) ? Qt::Checked : Qt::Unchecked;
        if (role == Qt::ToolTipRole)
            return QStringLiteral("%1\n%2").arg(url, get_string(row.candidate, "description"sv));
        if (role == Qt::DisplayRole || role == Qt::EditRole) {
            switch (index.column()) {
            case Name: return name;
            case Kind: return kind;
            case Page: return page;
            case Address: return url;
            default: return {};
            }
        }
        if (role == Qt::TextAlignmentRole && index.column() == Include)
            return static_cast<int>(Qt::AlignCenter);
        return {};
    }

    void sort(int column, Qt::SortOrder order = Qt::AscendingOrder) override
    {
        if (column < 0 || column >= ColumnCount)
            return;
        m_sort_column = column;
        m_sort_order = order;
        auto persistent_indexes = persistentIndexList();
        Vector<size_t> persistent_source_indices;
        persistent_source_indices.ensure_capacity(static_cast<size_t>(persistent_indexes.size()));
        for (auto const& old_index : persistent_indexes) {
            if (!old_index.isValid() || old_index.row() < 0 || static_cast<size_t>(old_index.row()) >= m_rows.size())
                persistent_source_indices.append(static_cast<size_t>(-1));
            else
                persistent_source_indices.append(m_rows[static_cast<size_t>(old_index.row())].source_index);
        }
        emit layoutAboutToBeChanged();
        std::stable_sort(m_rows.begin(), m_rows.end(), [column, order](auto const& left, auto const& right) {
            auto value_for = [column](Row const& row) {
                auto value = [&](StringView key) { return qstring_from_ak_string(row.candidate.get_string(key).value_or(String {})); };
                switch (column) {
                case Name: {
                    auto name = value("filename"sv);
                    if (name.isEmpty()) name = value("title"sv);
                    if (name.isEmpty()) name = value("url"sv).section('/', -1);
                    return name;
                }
                case Kind: return value("kind"sv);
                case Page: return value("pageTitle"sv);
                case Address: return value("url"sv);
                default: return QString {};
                }
            };
            auto left_value = value_for(left);
            auto right_value = value_for(right);
            auto comparison = QString::compare(left_value, right_value, Qt::CaseInsensitive);
            if (comparison == 0)
                return left.source_index < right.source_index;
            return order == Qt::AscendingOrder ? comparison < 0 : comparison > 0;
        });
        QHash<qulonglong, int> row_for_source_index;
        row_for_source_index.reserve(static_cast<int>(m_rows.size()));
        for (int row = 0; row < static_cast<int>(m_rows.size()); ++row)
            row_for_source_index.insert(static_cast<qulonglong>(m_rows[static_cast<size_t>(row)].source_index), row);
        QModelIndexList changed_indexes;
        changed_indexes.reserve(persistent_indexes.size());
        for (size_t persistent_index = 0; persistent_index < persistent_source_indices.size(); ++persistent_index) {
            auto const& old_index = persistent_indexes.at(static_cast<qsizetype>(persistent_index));
            auto source_index = persistent_source_indices[persistent_index];
            if (!old_index.isValid() || source_index == static_cast<size_t>(-1)) {
                changed_indexes.append(QModelIndex {});
                continue;
            }
            auto new_row = row_for_source_index.value(static_cast<qulonglong>(source_index), -1);
            changed_indexes.append(new_row < 0 ? QModelIndex {} : index(new_row, old_index.column()));
        }
        changePersistentIndexList(persistent_indexes, changed_indexes);
        emit layoutChanged();
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (orientation != Qt::Horizontal)
            return {};
        if (role != Qt::DisplayRole)
            return {};
        switch (section) {
        case Include: return tr("Queue");
        case Name: return tr("File");
        case Kind: return tr("Type");
        case Page: return tr("Page");
        case Address: return tr("Address");
        default: return {};
        }
    }

    Qt::ItemFlags flags(QModelIndex const& index) const override
    {
        if (!index.isValid())
            return Qt::NoItemFlags;
        auto flags = QAbstractTableModel::flags(index);
        if (index.column() == Include)
            flags |= Qt::ItemIsUserCheckable;
        return flags;
    }

    bool setData(QModelIndex const& index, QVariant const& value, int role) override
    {
        if (!index.isValid() || index.column() != Include || role != Qt::CheckStateRole)
            return false;
        auto source_index = static_cast<int>(m_rows[static_cast<size_t>(index.row())].source_index);
        m_manual_selection.insert(source_index, value.toInt() == Qt::Checked);
        emit dataChanged(index, index, { Qt::CheckStateRole });
        return true;
    }

    void set_visible(Vector<JsonObject> const& candidates, Vector<size_t> const& source_indices)
    {
        beginResetModel();
        m_rows.clear();
        m_rows.ensure_capacity(candidates.size());
        m_auto_selected.clear();
        for (size_t index = 0; index < candidates.size() && index < source_indices.size(); ++index) {
            m_rows.append({ candidates[index], source_indices[index] });
            m_auto_selected.insert(static_cast<int>(source_indices[index]));
        }
        endResetModel();
        if (m_sort_column >= 0)
            sort(m_sort_column, m_sort_order);
    }

    bool is_selected(int source_index) const
    {
        auto override = m_manual_selection.constFind(source_index);
        if (override != m_manual_selection.constEnd())
            return override.value();
        return m_auto_selected.contains(source_index);
    }

    void clear_selection_overrides()
    {
        m_manual_selection.clear();
        m_auto_selected.clear();
    }

    void select_source_indices(Vector<size_t> const& indices)
    {
        for (auto index : indices)
            m_manual_selection.insert(static_cast<int>(index), true);
        if (rowCount() > 0)
            emit dataChanged(this->index(0, Include), this->index(rowCount() - 1, Include), { Qt::CheckStateRole });
    }

    void select_visible(bool selected)
    {
        for (auto const& row : m_rows)
            m_manual_selection.insert(static_cast<int>(row.source_index), selected);
        if (rowCount() > 0)
            emit dataChanged(index(0, Include), index(rowCount() - 1, Include), { Qt::CheckStateRole });
    }

    void invert_visible()
    {
        for (auto const& row : m_rows) {
            auto source_index = static_cast<int>(row.source_index);
            m_manual_selection.insert(source_index, !is_selected(source_index));
        }
        if (rowCount() > 0)
            emit dataChanged(index(0, Include), index(rowCount() - 1, Include), { Qt::CheckStateRole });
    }

    Vector<size_t> selected_indices() const
    {
        QSet<int> selected = m_auto_selected;
        for (auto it = m_manual_selection.constBegin(); it != m_manual_selection.constEnd(); ++it) {
            if (it.value())
                selected.insert(it.key());
            else
                selected.remove(it.key());
        }
        auto values = selected.values();
        std::sort(values.begin(), values.end());
        Vector<size_t> indices;
        indices.ensure_capacity(static_cast<size_t>(values.size()));
        for (auto index : values) {
            if (index >= 0)
                indices.append(static_cast<size_t>(index));
        }
        return indices;
    }

private:
    struct Row {
        JsonObject candidate;
        size_t source_index { 0 };
    };
    Vector<Row> m_rows;
    QSet<int> m_auto_selected;
    QHash<int, bool> m_manual_selection;
    int m_sort_column { -1 };
    Qt::SortOrder m_sort_order { Qt::AscendingOrder };
};

DownloadPickerDialog::DownloadPickerDialog(BrowserWindow& window, u64 view_id, WebView::IsPrivate is_private, bool quick_download, Optional<QString> torrent)
    : QDialog(&window)
    , WebView::SettingsObserver(Application::settings())
    , m_browser_window(&window)
    , m_view_id(view_id)
    , m_is_private(is_private)
    , m_quick_download(quick_download)
{
    setObjectName(QStringLiteral("LadybirdDownloadPickerDialog"));
    setWindowTitle(tr("Choose downloads"));
    if (torrent.has_value()) {
        setup_torrent_picker(torrent.release_value());
        refresh_theme();
        return;
    }
    setMinimumSize(640, 480);
    resize(1040, 760);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 12);
    root->setSpacing(7);

    auto* heading = new QLabel(tr("Choose what to download"), this);
    heading->setObjectName(QStringLiteral("DownloadPickerTitle"));
    root->addWidget(heading);

    auto* source_row = new QHBoxLayout;
    m_scope = new QComboBox(this);
    m_scope->addItem(tr("Current page"), QStringLiteral("current"));
    m_scope->addItem(tr("Selected links or text"), QStringLiteral("selection"));
    m_scope->addItem(tr("All loaded tabs in this session"), QStringLiteral("all"));
    source_row->addWidget(m_scope);
    m_include_links = new QCheckBox(tr("Links"), this);
    m_include_links->setChecked(true);
    m_include_media = new QCheckBox(tr("Media"), this);
    m_include_media->setChecked(true);
    m_include_text = new QCheckBox(tr("Text URLs"), this);
    m_include_text->setChecked(true);
    source_row->addWidget(m_include_links);
    source_row->addWidget(m_include_media);
    source_row->addWidget(m_include_text);
    source_row->addStretch(1);
    m_collect_button = new QPushButton(tr("Collect"), this);
    QObject::connect(m_collect_button, &QPushButton::clicked, this, [this] { collect_candidates(); });
    source_row->addWidget(m_collect_button);
    root->addLayout(source_row);

    auto* pasted_section = new QWidget(this);
    auto* pasted_section_layout = new QVBoxLayout(pasted_section);
    pasted_section_layout->setContentsMargins(0, 0, 0, 0);
    pasted_section_layout->setSpacing(5);
    auto* pasted_toggle = new QToolButton(pasted_section);
    pasted_toggle->setObjectName(QStringLiteral("DownloadPickerPasteToggle"));
    pasted_toggle->setText(tr("Add URLs manually…"));
    pasted_toggle->setCheckable(true);
    pasted_toggle->setToolButtonStyle(Qt::ToolButtonTextOnly);
    pasted_section_layout->addWidget(pasted_toggle, 0, Qt::AlignLeft);
    auto* pasted_content = new QWidget(pasted_section);
    pasted_content->setObjectName(QStringLiteral("DownloadPickerPastedContent"));
    auto* pasted_row = new QHBoxLayout(pasted_content);
    pasted_row->setContentsMargins(0, 0, 0, 0);
    m_pasted_text = new QTextEdit(pasted_content);
    m_pasted_text->setObjectName(QStringLiteral("DownloadPickerPastedText"));
    m_pasted_text->setPlaceholderText(tr("Paste one or more URLs, link lists, or a bounded range such as https://example.test/file[001:010].zip"));
    m_pasted_text->setFixedHeight(76);
    pasted_row->addWidget(m_pasted_text, 1);
    auto* parse_text = new QPushButton(tr("Add pasted URLs"), pasted_content);
    QObject::connect(parse_text, &QPushButton::clicked, this, [this] { import_pasted_text(); });
    pasted_row->addWidget(parse_text);
    pasted_content->hide();
    pasted_section_layout->addWidget(pasted_content);
    QObject::connect(pasted_toggle, &QToolButton::toggled, pasted_content, [pasted_content](bool expanded) { pasted_content->setVisible(expanded); });
    root->addWidget(pasted_section);

    auto* filter_row = new QHBoxLayout;
    m_query = new QLineEdit(this);
    m_query->setPlaceholderText(tr("Filter candidates"));
    filter_row->addWidget(m_query, 1);
    m_query_mode = new QComboBox(this);
    m_query_mode->addItem(tr("Text"), QStringLiteral("text"));
    m_query_mode->addItem(tr("Glob"), QStringLiteral("glob"));
    m_query_mode->addItem(tr("Regular expression"), QStringLiteral("regex"));
    filter_row->addWidget(m_query_mode);
    m_invert = new QCheckBox(tr("Invert"), this);
    filter_row->addWidget(m_invert);
    root->addLayout(filter_row);

    auto* type_row = new QHBoxLayout;
    auto* type_label = new QLabel(tr("File types (none checked = all)"), this);
    type_label->setObjectName(QStringLiteral("DownloadPickerTypeLabel"));
    type_row->addWidget(type_label);
    m_file_types = new QListWidget(this);
    m_file_types->setObjectName(QStringLiteral("DownloadPickerFileTypes"));
    m_file_types->setMaximumHeight(72);
    m_file_types->setFlow(QListView::LeftToRight);
    m_file_types->setWrapping(true);
    m_file_types->setResizeMode(QListView::Adjust);
    type_row->addWidget(m_file_types, 1);
    auto* preset_actions = new QGridLayout;
    preset_actions->setContentsMargins(0, 0, 0, 0);
    preset_actions->setHorizontalSpacing(5);
    preset_actions->setVerticalSpacing(4);
    auto* add_file_type = new QPushButton(tr("Add type…"), this);
    add_file_type->setObjectName(QStringLiteral("DownloadPickerAddFileType"));
    preset_actions->addWidget(add_file_type, 0, 0);
    m_edit_file_type = new QPushButton(tr("Edit…"), this);
    m_edit_file_type->setObjectName(QStringLiteral("DownloadPickerEditFileType"));
    preset_actions->addWidget(m_edit_file_type, 0, 1);
    m_remove_file_type = new QPushButton(tr("Remove"), this);
    m_remove_file_type->setObjectName(QStringLiteral("DownloadPickerRemoveFileType"));
    preset_actions->addWidget(m_remove_file_type, 1, 0);
    m_reset_file_types = new QPushButton(tr("Restore defaults"), this);
    m_reset_file_types->setObjectName(QStringLiteral("DownloadPickerResetFileTypes"));
    preset_actions->addWidget(m_reset_file_types, 1, 1);
    type_row->addLayout(preset_actions);
    root->addLayout(type_row);
    QObject::connect(add_file_type, &QPushButton::clicked, this, [this] { edit_file_type_preset(true); });
    QObject::connect(m_edit_file_type, &QPushButton::clicked, this, [this] { edit_file_type_preset(false); });
    QObject::connect(m_reset_file_types, &QPushButton::clicked, this, [this] { restore_default_file_types(); });
    QObject::connect(m_remove_file_type, &QPushButton::clicked, this, [this] {
        auto* item = m_file_types->currentItem();
        if (!item)
            return;
        auto id = item->data(Qt::UserRole).toString();
        m_custom_preset_ids.remove(id);
        for (size_t index = 0; index < m_catalog_presets.size(); ++index) {
            if (get_string(m_catalog_presets[index], "id"sv) == id) {
                m_catalog_presets.remove(index);
                break;
            }
        }
        delete m_file_types->takeItem(m_file_types->row(item));
        apply_filter();
        update_file_type_actions();
    });
    QObject::connect(m_file_types, &QListWidget::currentItemChanged, this, [this] { update_file_type_actions(); });
    update_file_type_actions();

    m_model = new DownloadCandidateTableModel(this);
    m_candidates_table = new QTableView(this);
    m_candidates_table->setObjectName(QStringLiteral("DownloadPickerCandidates"));
    m_candidates_table->setModel(m_model);
    m_candidates_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_candidates_table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_candidates_table->setSortingEnabled(true);
    m_candidates_table->setMinimumHeight(200);
    m_candidates_table->verticalHeader()->hide();
    m_candidates_table->setHorizontalHeader(new DownloadHeaderView(m_candidates_table));
    m_candidates_table->horizontalHeader()->setStretchLastSection(true);
    m_candidates_table->horizontalHeader()->setSectionResizeMode(DownloadCandidateTableModel::Include, QHeaderView::ResizeToContents);
    m_candidates_table->horizontalHeader()->setSectionResizeMode(DownloadCandidateTableModel::Name, QHeaderView::ResizeToContents);
    m_candidates_table->horizontalHeader()->setSectionResizeMode(DownloadCandidateTableModel::Kind, QHeaderView::ResizeToContents);
    m_candidates_table->horizontalHeader()->setSectionResizeMode(DownloadCandidateTableModel::Page, QHeaderView::ResizeToContents);
    root->addWidget(m_candidates_table, 1);

    auto* selection_row = new QHBoxLayout;
    auto* select_visible = new QPushButton(tr("Select visible"), this);
    QObject::connect(select_visible, &QPushButton::clicked, this, [this] { m_model->select_visible(true); });
    selection_row->addWidget(select_visible);
    auto* clear_visible = new QPushButton(tr("Clear visible"), this);
    QObject::connect(clear_visible, &QPushButton::clicked, this, [this] { m_model->select_visible(false); });
    selection_row->addWidget(clear_visible);
    auto* invert_visible = new QPushButton(tr("Invert visible"), this);
    QObject::connect(invert_visible, &QPushButton::clicked, this, [this] { m_model->invert_visible(); });
    selection_row->addWidget(invert_visible);
    selection_row->addStretch(1);
    m_selection_summary = new QLabel(this);
    m_selection_summary->setObjectName(QStringLiteral("DownloadPickerSelectionSummary"));
    selection_row->addWidget(m_selection_summary);
    root->addLayout(selection_row);

    auto* naming = new QFormLayout;
    auto* mask_row = new QHBoxLayout;
    m_mask = new QLineEdit(this);
    m_mask->setObjectName(QStringLiteral("DownloadPickerMask"));
    mask_row->addWidget(m_mask, 1);
    auto* recent_masks_button = new QToolButton(this);
    recent_masks_button->setText(tr("Recent masks"));
    recent_masks_button->setPopupMode(QToolButton::InstantPopup);
    auto* recent_masks_menu = new QMenu(recent_masks_button);
    recent_masks_button->setMenu(recent_masks_menu);
    QObject::connect(recent_masks_menu, &QMenu::aboutToShow, this, [this, recent_masks_menu] {
        recent_masks_menu->clear();
        auto recent = m_saved_preferences.get_array("recentMasks"sv);
        if (recent.has_value()) {
            for (auto const& value : recent->values()) {
                if (!value.is_string())
                    continue;
                auto mask = qstring_from_ak_string(value.as_string());
                auto* action = recent_masks_menu->addAction(mask);
                QObject::connect(action, &QAction::triggered, this, [this, mask] { m_mask->setText(mask); });
            }
        }
        if (recent_masks_menu->isEmpty())
            recent_masks_menu->addAction(tr("No saved masks"))->setEnabled(false);
    });
    mask_row->addWidget(recent_masks_button);
    auto* tags_button = new QToolButton(this);
    tags_button->setText(tr("Insert tag"));
    tags_button->setPopupMode(QToolButton::InstantPopup);
    auto* tags_menu = new QMenu(tags_button);
    tags_button->setMenu(tags_menu);
    QObject::connect(tags_menu, &QMenu::aboutToShow, this, [this, tags_menu] {
        tags_menu->clear();
        for (auto const& tag : m_mask_tags) {
            auto label = qstring_from_ak_string(tag);
            auto* action = tags_menu->addAction(label);
            QObject::connect(action, &QAction::triggered, this, [this, label] {
                m_mask->insert(QStringLiteral("*") + label + QStringLiteral("*"));
            });
        }
    });
    mask_row->addWidget(tags_button);
    naming->addRow(tr("Filename mask"), mask_row);
    m_subfolder = new QLineEdit(this);
    m_subfolder->setObjectName(QStringLiteral("DownloadPickerSubfolder"));
    naming->addRow(tr("Subfolder"), m_subfolder);
    root->addLayout(naming);

    auto* location_row = new QHBoxLayout;
    m_directory = new QLineEdit(this);
    m_directory->setObjectName(QStringLiteral("DownloadPickerDirectory"));
    location_row->addWidget(m_directory, 1);
    auto* choose_directory_button = new QPushButton(tr("Choose…"), this);
    QObject::connect(choose_directory_button, &QPushButton::clicked, this, [this] { choose_directory(); });
    location_row->addWidget(choose_directory_button);
    auto* recent_directories_button = new QToolButton(this);
    recent_directories_button->setText(tr("Recent"));
    recent_directories_button->setPopupMode(QToolButton::InstantPopup);
    auto* recent_directories_menu = new QMenu(recent_directories_button);
    recent_directories_button->setMenu(recent_directories_menu);
    QObject::connect(recent_directories_menu, &QMenu::aboutToShow, this, [this, recent_directories_menu] {
        recent_directories_menu->clear();
        auto recent = m_saved_preferences.get_array("recentDirectories"sv);
        if (recent.has_value()) {
            for (auto const& value : recent->values()) {
                if (!value.is_string())
                    continue;
                auto directory = qstring_from_ak_string(value.as_string());
                auto* action = recent_directories_menu->addAction(directory);
                action->setToolTip(directory);
                QObject::connect(action, &QAction::triggered, this, [this, directory] { m_directory->setText(directory); });
            }
        }
        if (recent_directories_menu->isEmpty())
            recent_directories_menu->addAction(tr("No recent folders"))->setEnabled(false);
    });
    location_row->addWidget(recent_directories_button);
    m_conflict = new QComboBox(this);
    m_conflict->addItem(tr("Make unique names"), QStringLiteral("uniquify"));
    m_conflict->addItem(tr("Skip existing files"), QStringLiteral("skip"));
    m_conflict->addItem(tr("Replace existing files"), QStringLiteral("overwrite"));
    location_row->addWidget(m_conflict);
    m_start_paused = new QCheckBox(tr("Start paused"), this);
    location_row->addWidget(m_start_paused);
    root->addLayout(location_row);

    m_name_preview = new QLabel(this);
    m_name_preview->setObjectName(QStringLiteral("DownloadPickerNamePreview"));
    m_name_preview->setWordWrap(true);
    root->addWidget(m_name_preview);
    auto* status_row = new QWidget(this);
    auto* status_layout = new QHBoxLayout(status_row);
    status_layout->setContentsMargins(0, 0, 0, 0);
    m_status = new QLabel(status_row);
    m_status->setObjectName(QStringLiteral("DownloadPickerStatus"));
    m_status->setWordWrap(true);
    status_layout->addWidget(m_status, 1);
    m_collection_details_button = new QPushButton(tr("Collection details…"), status_row);
    m_collection_details_button->setObjectName(QStringLiteral("DownloadPickerCollectionDetails"));
    m_collection_details_button->hide();
    status_layout->addWidget(m_collection_details_button);
    QObject::connect(m_collection_details_button, &QPushButton::clicked, this, [this] { show_collection_details(); });
    root->addWidget(status_row);

    auto* footer = new QHBoxLayout;
    auto* torrent_button = new QPushButton(tr("Torrent file or magnet…"), this);
    QObject::connect(torrent_button, &QPushButton::clicked, this, [this] { begin_torrent(); });
    footer->addWidget(torrent_button);
    footer->addStretch(1);
    auto* enqueue = new QPushButton(tr("Enqueue selected"), this);
    enqueue->setObjectName(QStringLiteral("DownloadPickerEnqueue"));
    enqueue->setDefault(true);
    QObject::connect(enqueue, &QPushButton::clicked, this, [this] { enqueue_selected(); });
    footer->addWidget(enqueue);
    auto* cancel = new QPushButton(tr("Close"), this);
    QObject::connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    footer->addWidget(cancel);
    root->addLayout(footer);

    m_filter_timer = new QTimer(this);
    m_filter_timer->setSingleShot(true);
    m_filter_timer->setInterval(150);
    QObject::connect(m_filter_timer, &QTimer::timeout, this, [this] { apply_filter(); });
    m_preview_timer = new QTimer(this);
    m_preview_timer->setSingleShot(true);
    m_preview_timer->setInterval(180);
    QObject::connect(m_preview_timer, &QTimer::timeout, this, [this] { update_name_preview(); });
    QObject::connect(m_query, &QLineEdit::textChanged, this, [this] { schedule_filter(); });
    QObject::connect(m_query_mode, &QComboBox::currentIndexChanged, this, [this] { schedule_filter(); });
    QObject::connect(m_invert, &QCheckBox::toggled, this, [this] { schedule_filter(); });
    QObject::connect(m_include_links, &QCheckBox::toggled, this, [this] { schedule_filter(); });
    QObject::connect(m_include_media, &QCheckBox::toggled, this, [this] { schedule_filter(); });
    QObject::connect(m_include_text, &QCheckBox::toggled, this, [this] { schedule_filter(); });
    QObject::connect(m_file_types, &QListWidget::itemChanged, this, [this] { schedule_filter(); });
    QObject::connect(m_model, &QAbstractItemModel::dataChanged, this, [this] { update_selection_summary(); schedule_name_preview(); });
    QObject::connect(m_mask, &QLineEdit::textChanged, this, [this] { schedule_name_preview(); });
    QObject::connect(m_subfolder, &QLineEdit::textChanged, this, [this] { schedule_name_preview(); });

    load_catalog_and_preferences();
    refresh_theme();
    if (m_quick_download) {
        setWindowTitle(tr("Quick download"));
        QTimer::singleShot(0, this, [this] { collect_candidates(); });
    }
}

void DownloadPickerDialog::open_for(BrowserWindow& window, u64 view_id, WebView::IsPrivate is_private)
{
    DownloadPickerDialog dialog(window, view_id, is_private);
    QPointer<BrowserWindow> window_guard(&window);
    auto result = dialog.exec();
    dialog.finish_modal(window_guard.data(), result);
}

void DownloadPickerDialog::open_selection_for(BrowserWindow& window, u64 view_id, WebView::IsPrivate is_private, SelectionKind kind)
{
    DownloadPickerDialog dialog(window, view_id, is_private);
    dialog.m_selection_kind = kind;
    if (kind != SelectionKind::All) {
        dialog.m_include_links->hide();
        dialog.m_include_media->hide();
        dialog.m_include_text->hide();
    }
    auto selection_index = dialog.m_scope->findData(QStringLiteral("selection"));
    if (selection_index >= 0)
        dialog.m_scope->setCurrentIndex(selection_index);
    QTimer::singleShot(0, &dialog, [&dialog] { dialog.collect_candidates(); });
    QPointer<BrowserWindow> window_guard(&window);
    auto result = dialog.exec();
    dialog.finish_modal(window_guard.data(), result);
}

void DownloadPickerDialog::open_quick_for(BrowserWindow& window, u64 view_id, WebView::IsPrivate is_private)
{
    DownloadPickerDialog dialog(window, view_id, is_private, true);
    QPointer<BrowserWindow> window_guard(&window);
    auto result = dialog.exec();
    dialog.finish_modal(window_guard.data(), result);
}

void DownloadPickerDialog::open_for_candidate(BrowserWindow& window, u64 view_id, WebView::IsPrivate is_private, JsonObject candidate)
{
    DownloadPickerDialog dialog(window, view_id, is_private);
    dialog.set_initial_candidate(AK::move(candidate));
    QPointer<BrowserWindow> window_guard(&window);
    auto result = dialog.exec();
    dialog.finish_modal(window_guard.data(), result);
}

void DownloadPickerDialog::begin_torrent(QString source)
{
    m_pending_torrent = AK::move(source);
    reject();
}

void DownloadPickerDialog::finish_modal(BrowserWindow* window, int result)
{
    QPointer<BrowserWindow> window_guard(window);
    if (m_pending_torrent.has_value() && window_guard && rebind_view_id()) {
        open_torrent_picker(*window_guard, m_view_id, m_is_private, m_pending_torrent.release_value());
        return;
    }
    if (!persist_preferences() && window_guard)
        QMessageBox::warning(window_guard.data(), tr("Picker settings not saved"), tr("The picker settings could not be saved to this browser session."));
    if (result == QDialog::Accepted && window_guard && m_saved_preferences.get_bool("openManagerOnQueue"sv).value_or(true))
        DownloadCenterWindow::show_for(window_guard.data(), m_view_id, m_is_private);
}

void DownloadPickerDialog::set_initial_candidate(JsonObject candidate)
{
    if (candidate.get_string("url"sv).value_or(String {}).is_empty()) {
        show_error(tr("The page link is no longer available."));
        return;
    }
    candidate.set("viewId"sv, m_view_id);
    m_all_candidates.clear();
    m_all_candidates.append(AK::move(candidate));
    apply_filter();
    m_status->setText(tr("A page link is ready. Review the file type, destination, and filename before enqueueing."));
}

JsonValue DownloadPickerDialog::call_planner(JsonObject const& request, QString& error) const
{
    auto result = Web::Downloads::plan(JsonValue { request });
    if (result.is_error()) {
        error = tr("The download planner could not process this request.");
        return {};
    }
    auto value = result.release_value();
    if (!value.is_object() || !value.as_object().get_bool("ok"sv).value_or(false))
        error = value.is_object() ? get_string(value.as_object(), "error"sv) : tr("The planner returned an invalid response.");
    return value;
}

void DownloadPickerDialog::load_catalog_and_preferences()
{
    QString error;
    JsonObject catalog_request;
    catalog_request.set("operation"sv, "catalog"_string);
    auto catalog_result = call_planner(catalog_request, error);
    if (!error.isEmpty()) {
        show_error(error);
        return;
    }
    if (auto presets = catalog_result.as_object().get_array("presets"sv); presets.has_value()) {
        for (auto const& value : presets->values()) {
            if (value.is_object())
                m_catalog_presets.append(value.as_object());
        }
    }
    for (auto const& preset : m_catalog_presets)
        m_default_catalog_presets.append(preset);
    if (auto tags = catalog_result.as_object().get_array("masks"sv); tags.has_value()) {
        for (auto const& value : tags->values()) {
            if (value.is_string())
                m_mask_tags.append(value.as_string());
        }
    }

    JsonObject snapshot_request;
    snapshot_request.set("operation"sv, "getPreferences"_string);
    snapshot_request.set("viewId"sv, m_view_id);
    auto snapshot = RemoteDownloadCenter::the().request(snapshot_request);
    if (snapshot.is_object()) {
        if (auto preferences = snapshot.as_object().get_object("preferences"sv); preferences.has_value()) {
            m_saved_preferences = *preferences;
            m_next_batch = m_saved_preferences.get_integer<u32>("nextBatch"sv).value_or(1);
            if (m_next_batch < 1 || m_next_batch > 10000)
                m_next_batch = 1;
        }
    }
    auto enabled_ids = m_saved_preferences.get_array("enabledPresetIds"sv);
    QSet<QString> default_ids;
    for (auto const& preset : m_default_catalog_presets)
        default_ids.insert(get_string(preset, "id"sv));
    if (auto saved_presets = m_saved_preferences.get_array("presets"sv); saved_presets.has_value()) {
        JsonObject validation_request;
        validation_request.set("operation"sv, "validatePresets"_string);
        validation_request.set("presets"sv, *saved_presets);
        QString validation_error;
        auto validation = call_planner(validation_request, validation_error);
        auto normalized = validation.is_object() ? static_cast<JsonObject const&>(validation.as_object()).get_array("presets"sv) : Optional<JsonArray const&> {};
        if (validation_error.isEmpty() && normalized.has_value() && normalized->size() == saved_presets->size()) {
            m_catalog_presets.clear();
            m_custom_preset_ids.clear();
            for (auto const& value : normalized->values()) {
                if (!value.is_object())
                    continue;
                auto preset = value.as_object();
                auto id = get_string(preset, "id"sv);
                if (!default_ids.contains(id))
                    m_custom_preset_ids.insert(id);
                m_catalog_presets.append(AK::move(preset));
            }
        } else {
            show_error(validation_error.isEmpty() ? tr("Saved file-type settings were invalid; using defaults until you save a valid catalog.") : validation_error);
        }
    }
    QSet<QString> enabled;
    bool use_catalog_defaults = !enabled_ids.has_value();
    if (enabled_ids.has_value()) {
        for (auto const& value : enabled_ids->values()) {
            if (value.is_string())
                enabled.insert(qstring_from_ak_string(value.as_string()));
        }
    }
    rebuild_file_type_list(enabled, use_catalog_defaults);
    update_file_type_actions();

    auto saved_scope = get_string(m_saved_preferences, "scope"sv);
    auto scope_index = m_scope->findData(saved_scope.isEmpty() ? QStringLiteral("current") : saved_scope);
    if (scope_index >= 0)
        m_scope->setCurrentIndex(scope_index);
    m_include_links->setChecked(m_saved_preferences.get_bool("includeLinks"sv).value_or(true));
    m_include_media->setChecked(m_saved_preferences.get_bool("includeMedia"sv).value_or(true));
    m_include_text->setChecked(m_saved_preferences.get_bool("includeText"sv).value_or(true));
    m_query->setText(get_string(m_saved_preferences, "query"sv));
    auto saved_query_mode = get_string(m_saved_preferences, "queryMode"sv);
    if (auto query_mode_index = m_query_mode->findData(saved_query_mode); query_mode_index >= 0)
        m_query_mode->setCurrentIndex(query_mode_index);
    m_invert->setChecked(m_saved_preferences.get_bool("inverted"sv).value_or(false));
    auto saved_mask = get_string(m_saved_preferences, "mask"sv);
    m_mask->setText(saved_mask.isEmpty() ? QStringLiteral("*name*.*ext*") : saved_mask);
    m_subfolder->setText(get_string(m_saved_preferences, "subfolder"sv));
    auto directory = get_string(m_saved_preferences, "directory"sv);
    m_directory->setText(directory.isEmpty() ? get_string(m_saved_preferences, "saveDirectory"sv) : directory);
    m_start_paused->setChecked(m_saved_preferences.get_bool("startPaused"sv).value_or(false));
    auto conflict = get_string(m_saved_preferences, "conflict"sv);
    if (!conflict.isEmpty()) {
        auto index = m_conflict->findData(conflict);
        if (index >= 0)
            m_conflict->setCurrentIndex(index);
    }
    apply_filter();
}

void DownloadPickerDialog::collect_candidates()
{
    if (m_collection_pending || m_next_collection_view < m_collection_views.size())
        return;
    auto* window = qobject_cast<BrowserWindow*>(m_browser_window.data());
    if (!window || window->is_private() != m_is_private) {
        show_error(tr("The source browser window is no longer available."));
        return;
    }
    auto scope = m_scope->currentData().toString();
    bool selection_only = scope == QStringLiteral("selection");
    Vector<u64> views;
    if (scope == QStringLiteral("all")) {
        QSet<qulonglong> seen_view_ids;
        for (auto* widget : QApplication::topLevelWidgets()) {
            auto* candidate_window = qobject_cast<BrowserWindow*>(widget);
            if (!candidate_window || candidate_window->is_private() != m_is_private)
                continue;
            for (auto view_id : candidate_window->loaded_download_view_ids()) {
                if (seen_view_ids.contains(view_id))
                    continue;
                seen_view_ids.insert(view_id);
                views.append(view_id);
            }
        }
    } else {
        views.append(m_view_id);
    }
    if (views.is_empty()) {
        show_error(tr("There are no loaded tabs to collect from."));
        return;
    }

    ++m_collection_generation;
    auto generation = m_collection_generation;
    m_collection_selection_only = selection_only;
    m_collection_text_links = m_include_text->isChecked();
    m_collection_dispatch_scheduled = false;
    m_collection_finished = false;
    m_collection_views = AK::move(views);
    m_next_collection_view = 0;
    m_collection_pending = 0;
    m_collection_skipped_candidates = 0;
    m_collection_errors.clear();
    m_collection_detail_messages.clear();
    m_collection_detail_bytes = 0;
    m_collection_detail_omitted = 0;
    m_collection_details_button->hide();
    m_model->clear_selection_overrides();
    m_all_candidates.clear();
    m_batch_expansion = false;
    m_batch_count = 0;
    m_status->setText(tr("Collecting candidates…"));
    m_collect_button->setEnabled(false);

    dispatch_collection_batch(generation);
}

void DownloadPickerDialog::dispatch_collection_batch(u64 generation)
{
    if (generation != m_collection_generation)
        return;
    constexpr size_t max_concurrent_collections = 8;
    QPointer<DownloadPickerDialog> self(this);
    size_t dispatched = 0;
    while (dispatched < max_concurrent_collections && m_collection_pending < max_concurrent_collections && m_next_collection_view < m_collection_views.size()) {
        auto view_id = m_collection_views[m_next_collection_view++];
        ++dispatched;
        ++m_collection_pending;
        RemoteDownloadCenter::the().collect(view_id, m_collection_selection_only, m_collection_text_links, [self, generation, view_id](JsonValue result) mutable {
            if (self)
                self->receive_collection(generation, view_id, AK::move(result));
        });
    }
    if (m_collection_pending == 0 && m_next_collection_view == m_collection_views.size())
        finish_collection(generation);
}

void DownloadPickerDialog::receive_collection(u64 generation, u64 view_id, JsonValue result)
{
    if (generation != m_collection_generation)
        return;
    if (!result.is_object() || !result.as_object().get_bool("ok"sv).value_or(false)) {
        auto message = result.is_object() ? get_string(result.as_object(), "error"sv) : QString {};
        if (message.isEmpty())
            message = tr("A tab's candidates could not be read.");
        append_collection_detail(message);
        m_collection_errors = tr("Collection returned warnings or could not read some sources.");
    } else {
        auto const& object = result.as_object();
        auto source_url = object.get("sourceUrl"sv);
        auto page_title = object.get("pageTitle"sv);
        if (auto candidates = object.get_array("candidates"sv); candidates.has_value()) {
            for (auto const& value : candidates->values()) {
                if (!value.is_object())
                    continue;
                auto candidate = value.as_object();
                candidate.set("viewId"sv, view_id);
                if (source_url.has_value() && !candidate.has("sourceUrl"sv))
                    candidate.set("sourceUrl"sv, *source_url);
                if (page_title.has_value() && !candidate.has("pageTitle"sv))
                    candidate.set("pageTitle"sv, *page_title);
                if (m_all_candidates.size() < 10000)
                    m_all_candidates.append(AK::move(candidate));
                else
                    ++m_collection_skipped_candidates;
            }
        }
        if (auto errors = object.get_array("errors"sv); errors.has_value() && !errors->is_empty()) {
            for (auto const& error : errors->values()) {
                QString message;
                if (error.is_string())
                    message = qstring_from_ak_string(error.as_string());
                else if (error.is_object()) {
                    message = get_string(error.as_object(), "error"sv);
                    if (message.isEmpty())
                        message = get_string(error.as_object(), "warning"sv);
                }
                if (!message.isEmpty())
                    append_collection_detail(message);
            }
            m_collection_errors = tr("Collection returned warnings or could not read some sources.");
        }
    }
    if (m_collection_pending > 0)
        --m_collection_pending;
    if (m_collection_pending < 8 && m_next_collection_view < m_collection_views.size())
        schedule_collection_batch(generation);
    else if (m_collection_pending == 0)
        finish_collection(generation);
}

void DownloadPickerDialog::schedule_collection_batch(u64 generation)
{
    if (generation != m_collection_generation || m_collection_dispatch_scheduled)
        return;
    m_collection_dispatch_scheduled = true;
    QTimer::singleShot(0, this, [this, generation] {
        if (generation != m_collection_generation)
            return;
        m_collection_dispatch_scheduled = false;
        dispatch_collection_batch(generation);
    });
}

void DownloadPickerDialog::finish_collection(u64 generation)
{
    if (generation != m_collection_generation || m_collection_finished)
        return;
    m_collection_finished = true;
    apply_filter();
    m_collect_button->setEnabled(true);
    auto summary = tr("Found %1 candidates. Review the list, then enqueue explicitly.").arg(m_all_candidates.size());
    if (m_collection_skipped_candidates)
        summary += tr(" The 10,000-candidate UI limit omitted %1 additional rows; narrow the collection scope to review them.").arg(m_collection_skipped_candidates);
    if (!m_collection_errors.isEmpty()) {
        summary += QStringLiteral(" ") + m_collection_errors;
        m_collection_details_button->setText(tr("Collection details (%1)").arg(m_collection_detail_messages.size() + m_collection_detail_omitted));
        m_collection_details_button->setVisible(!m_collection_detail_messages.isEmpty() || m_collection_detail_omitted > 0);
    }
    m_status->setText(summary);
    if (!m_quick_download)
        return;
    update_name_preview();
    auto selected = m_model->selected_indices().size();
    if (selected == 0) {
        m_status->setText(tr("Quick download found no candidates matching the saved filters. Review the collected candidates or change the filters."));
        return;
    }
    auto prompt = tr("Queue %1 matching download(s)?\n\n%2\n\nThe list will open for review if you cancel.")
                      .arg(selected)
                      .arg(m_name_preview->text());
    if (!m_collection_errors.isEmpty())
        prompt += tr("\n\nCollection warnings: %1").arg(m_collection_errors.left(512));
    if (QMessageBox::question(this, tr("Confirm quick download"), prompt, QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) {
        m_status->setText(tr("Review the candidates and press Enqueue when ready."));
        return;
    }
    m_quick_confirmation_accepted = true;
    enqueue_selected();
}

void DownloadPickerDialog::append_collection_detail(QString message)
{
    message = message.trimmed();
    if (message.isEmpty())
        return;
    constexpr size_t maximum_messages = 16;
    constexpr size_t maximum_bytes = 4096;
    if (m_collection_detail_messages.size() >= static_cast<qsizetype>(maximum_messages) || m_collection_detail_bytes >= maximum_bytes) {
        ++m_collection_detail_omitted;
        return;
    }
    auto remaining = maximum_bytes - m_collection_detail_bytes;
    auto encoded = message.toUtf8();
    if (static_cast<size_t>(encoded.size()) > remaining) {
        while (!message.isEmpty() && static_cast<size_t>(message.toUtf8().size()) > remaining)
            message.chop(1);
        encoded = message.toUtf8();
        ++m_collection_detail_omitted;
    }
    if (message.isEmpty())
        return;
    m_collection_detail_bytes += static_cast<size_t>(encoded.size());
    m_collection_detail_messages.append(message);
}

void DownloadPickerDialog::show_collection_details()
{
    QString details;
    for (auto const& message : m_collection_detail_messages) {
        if (!details.isEmpty())
            details += QStringLiteral("\n");
        details += QStringLiteral("• ") + message;
    }
    if (m_collection_detail_omitted) {
        if (!details.isEmpty())
            details += QStringLiteral("\n");
        details += tr("%1 additional detail(s) omitted by the safety limit.").arg(m_collection_detail_omitted);
    }
    QMessageBox::information(this, tr("Collection details"), details);
}

void DownloadPickerDialog::import_pasted_text()
{
    auto text = m_pasted_text->toPlainText();
    if (text.trimmed().isEmpty())
        return;
    if (text.toUtf8().size() > 8 * 1024 * 1024) {
        show_error(tr("The pasted URL list is larger than the 8 MiB import limit."));
        return;
    }

    auto trimmed = text.trimmed();
    if (trimmed.startsWith(QStringLiteral("magnet:"), Qt::CaseInsensitive)) {
        if (trimmed.contains('\n'))
            show_error(tr("Review one magnet link at a time. Paste other URLs separately."));
        else
            begin_torrent(trimmed);
        return;
    }
    JsonObject expand_request;
    expand_request.set("operation"sv, "expand"_string);
    expand_request.set("text"sv, ak_string_from_qstring(text));
    expand_request.set("maxItems"sv, 10000u);
    QString error;
    auto expanded = call_planner(expand_request, error);
    if (!error.isEmpty()) {
        show_error(error);
        return;
    }
    auto const& expanded_object = expanded.as_object();
    auto urls = expanded_object.get_array("urls"sv);
    if (!urls.has_value() || urls->is_empty()) {
        show_error(tr("No valid URLs were found in the pasted text."));
        return;
    }
    QStringList lines;
    for (auto const& value : urls->values()) {
        if (value.is_string())
            lines.append(qstring_from_ak_string(value.as_string()));
    }
    JsonObject import_request;
    import_request.set("operation"sv, "importMetadata"_string);
    import_request.set("format"sv, "text"_string);
    import_request.set("data"sv, ak_string_from_qstring(lines.join(QLatin1Char('\n'))));
    auto imported = call_planner(import_request, error);
    if (!error.isEmpty()) {
        show_error(error);
        return;
    }
    auto imported_items = imported.as_object().get_array("items"sv);
    if (!imported_items.has_value()) {
        show_error(tr("The pasted URL list did not produce any download items."));
        return;
    }
    auto first_new_index = m_all_candidates.size();
    for (auto const& value : imported_items->values()) {
        if (!value.is_object())
            continue;
        auto candidate = value.as_object();
        candidate.set("viewId"sv, m_view_id);
        m_all_candidates.append(AK::move(candidate));
    }
    Vector<size_t> selected;
    for (size_t index = first_new_index; index < m_all_candidates.size(); ++index)
        selected.append(index);
    m_model->select_source_indices(selected);
    m_batch_expansion = expanded_object.get_bool("batch"sv).value_or(false);
    m_batch_count = expanded_object.get_integer<u64>("count"sv).value_or(m_all_candidates.size() - first_new_index);
    apply_filter();
    auto warning_text = imported.as_object().get_array("warnings"sv);
    m_status->setText(tr("Added %1 pasted URL candidates. They are selected for review, not queued yet.%2")
                          .arg(m_all_candidates.size() - first_new_index)
                          .arg(m_batch_expansion ? tr(" This expands to %1 files; enqueue will ask for confirmation.").arg(m_batch_count) : QString {}));
    if (warning_text.has_value() && !warning_text->is_empty())
        m_status->setText(m_status->text() + tr(" The import reported %1 warning(s).").arg(warning_text->size()));
}

void DownloadPickerDialog::apply_filter()
{
    JsonArray candidates;
    Vector<size_t> source_indices;
    for (size_t index = 0; index < m_all_candidates.size(); ++index) {
        auto kind = get_string(m_all_candidates[index], "kind"sv);
        if (m_selection_kind == SelectionKind::All) {
            if (kind == QStringLiteral("link") && !m_include_links->isChecked())
                continue;
            if (kind == QStringLiteral("media") && !m_include_media->isChecked())
                continue;
            if (kind == QStringLiteral("text") && !m_include_text->isChecked())
                continue;
        } else if ((m_selection_kind == SelectionKind::Media) != (kind == QStringLiteral("media"))) {
            continue;
        }
        candidates.must_append(m_all_candidates[index]);
        source_indices.append(index);
    }

    JsonArray enabled_ids;
    for (int index = 0; index < m_file_types->count(); ++index) {
        auto* item = m_file_types->item(index);
        if (item->checkState() == Qt::Checked)
            enabled_ids.must_append(ak_string_from_qstring(item->data(Qt::UserRole).toString()));
    }
    JsonObject request;
    request.set("operation"sv, "filter"_string);
    request.set("candidates"sv, AK::move(candidates));
    request.set("presets"sv, json_array_from(m_catalog_presets));
    request.set("enabledPresetIds"sv, AK::move(enabled_ids));
    request.set("query"sv, ak_string_from_qstring(m_query->text()));
    request.set("queryMode"sv, ak_string_from_qstring(m_query_mode->currentData().toString()));
    request.set("inverted"sv, m_invert->isChecked());
    QString error;
    auto filtered = call_planner(request, error);
    if (!error.isEmpty()) {
        show_error(error);
        m_model->set_visible({}, {});
        update_selection_summary();
        schedule_name_preview();
        return;
    }
    auto const& object = filtered.as_object();
    auto filtered_candidates = object.get_array("candidates"sv);
    auto indices = object.get_array("indices"sv);
    Vector<JsonObject> visible_candidates;
    Vector<size_t> visible_source_indices;
    if (filtered_candidates.has_value() && indices.has_value()) {
        auto count = min(filtered_candidates->size(), indices->size());
        visible_candidates.ensure_capacity(count);
        visible_source_indices.ensure_capacity(count);
        for (size_t index = 0; index < count; ++index) {
            auto source_offset = indices->at(index).is_integer<u32>() ? indices->at(index).as_integer<u32>() : 0u;
            if (source_offset >= source_indices.size())
                continue;
            visible_candidates.append(filtered_candidates->at(index).as_object());
            visible_source_indices.append(source_indices[source_offset]);
        }
    }
    m_model->set_visible(visible_candidates, visible_source_indices);
    update_selection_summary();
    m_preview_timer->start();
}

JsonArray DownloadPickerDialog::selected_candidates() const
{
    return selected_candidates(static_cast<size_t>(-1));
}

JsonArray DownloadPickerDialog::selected_candidates(size_t limit) const
{
    JsonArray selected;
    for (auto index : m_model->selected_indices()) {
        if (index < m_all_candidates.size())
            selected.must_append(m_all_candidates[index]);
        if (selected.size() >= limit)
            break;
    }
    return selected;
}

void DownloadPickerDialog::schedule_filter()
{
    m_filter_timer->start();
    schedule_name_preview();
}

void DownloadPickerDialog::schedule_name_preview()
{
    m_preview_timer->start();
}

void DownloadPickerDialog::update_selection_summary()
{
    auto total = m_model->selected_indices().size();
    auto visible_selected = 0;
    for (int row = 0; row < m_model->rowCount(); ++row) {
        auto index = m_model->index(row, DownloadCandidateTableModel::Include);
        if (index.data(Qt::CheckStateRole).toInt() == Qt::Checked)
            ++visible_selected;
    }
    m_selection_summary->setText(tr("Selected %1 total (%2 visible)").arg(total).arg(visible_selected));
}

bool DownloadPickerDialog::rebind_view_id()
{
    auto* window = qobject_cast<BrowserWindow*>(m_browser_window.data());
    if (!window || window->is_private() != m_is_private)
        return false;
    if (auto* tab = window->current_tab(); tab && tab->is_loaded()) {
        m_view_id = tab->view().view_id();
        return true;
    }
    auto views = window->loaded_download_view_ids();
    if (views.is_empty())
        return false;
    m_view_id = views[0];
    return true;
}

void DownloadPickerDialog::update_name_preview()
{
    auto total_selected = m_model->selected_indices().size();
    auto candidates = selected_candidates(4);
    if (candidates.is_empty()) {
        m_name_preview->setText(tr("Select candidates to preview their names."));
        return;
    }
    JsonObject request;
    request.set("operation"sv, "rename"_string);
    request.set("candidates"sv, AK::move(candidates));
    request.set("mask"sv, ak_string_from_qstring(m_mask->text()));
    request.set("subfolder"sv, ak_string_from_qstring(m_subfolder->text()));
    request.set("startIndex"sv, 1u);
    request.set("batch"sv, m_next_batch);
    auto now = QDateTime::currentDateTime();
    JsonObject date_parts;
    date_parts.set("y"sv, now.date().year());
    date_parts.set("m"sv, now.date().month());
    date_parts.set("d"sv, now.date().day());
    date_parts.set("hh"sv, now.time().hour());
    date_parts.set("mm"sv, now.time().minute());
    date_parts.set("ss"sv, now.time().second());
    request.set("dateParts"sv, AK::move(date_parts));
    QString error;
    auto result = call_planner(request, error);
    if (!error.isEmpty()) {
        m_name_preview->setText(error);
        return;
    }
    auto files = result.as_object().get_array("files"sv);
    if (!files.has_value() || files->is_empty()) {
        m_name_preview->setText(tr("No filenames could be generated for the current mask."));
        return;
    }
    QStringList examples;
    auto count = min(files->size(), 4uz);
    for (size_t index = 0; index < count; ++index) {
        auto const& value = files->at(index);
        if (value.is_object())
            examples.append(get_string(value.as_object(), "relativePath"sv));
    }
    auto suffix = total_selected > count ? tr(" and %1 more selected").arg(total_selected - count) : QString {};
    m_name_preview->setText(tr("Previewing %1 of %2 selected: %3%4").arg(count).arg(total_selected).arg(examples.join(QStringLiteral(" · ")), suffix));
}

void DownloadPickerDialog::enqueue_selected()
{
    if (!rebind_view_id()) {
        show_error(tr("Open a loaded tab in this browser window before enqueueing."));
        return;
    }
    auto candidates = selected_candidates();
    if (candidates.is_empty()) {
        show_error(tr("Select at least one candidate to enqueue."));
        return;
    }
    if (m_directory->text().trimmed().isEmpty()) {
        show_error(tr("Choose a destination folder before enqueueing."));
        return;
    }

    JsonObject rename_request;
    rename_request.set("operation"sv, "rename"_string);
    rename_request.set("candidates"sv, candidates);
    rename_request.set("mask"sv, ak_string_from_qstring(m_mask->text()));
    rename_request.set("subfolder"sv, ak_string_from_qstring(m_subfolder->text()));
    rename_request.set("startIndex"sv, 1u);
    rename_request.set("batch"sv, m_next_batch);
    auto now = QDateTime::currentDateTime();
    JsonObject date_parts;
    date_parts.set("y"sv, now.date().year());
    date_parts.set("m"sv, now.date().month());
    date_parts.set("d"sv, now.date().day());
    date_parts.set("hh"sv, now.time().hour());
    date_parts.set("mm"sv, now.time().minute());
    date_parts.set("ss"sv, now.time().second());
    rename_request.set("dateParts"sv, AK::move(date_parts));
    QString error;
    auto rename_result = call_planner(rename_request, error);
    if (!error.isEmpty()) {
        show_error(error);
        return;
    }
    auto items = rename_result.as_object().get_array("files"sv);
    if (!items.has_value() || items->is_empty()) {
        show_error(tr("The planner could not produce safe destination names."));
        return;
    }
    auto conflict = m_conflict->currentData().toString();
    if (!m_quick_confirmation_accepted && m_batch_expansion && items->size() > 1) {
        auto answer = QMessageBox::question(this, tr("Queue a batch?"), tr("This will enqueue %1 URLs. Continue?").arg(items->size()), QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
        if (answer != QMessageBox::Yes)
            return;
    }
    bool confirm_overwrite = false;
    if (conflict == QStringLiteral("overwrite")) {
        auto answer = QMessageBox::warning(this, tr("Replace existing files?"), tr("Files with matching names in the destination can be replaced. Continue?"), QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
        if (answer != QMessageBox::Yes)
            return;
        confirm_overwrite = true;
    }

    JsonObject request;
    request.set("operation"sv, "enqueue"_string);
    request.set("viewId"sv, m_view_id);
    request.set("directory"sv, ak_string_from_qstring(m_directory->text()));
    request.set("items"sv, *items);
    request.set("expectedBatch"sv, m_next_batch);
    request.set("startPaused"sv, m_start_paused->isChecked());
    request.set("conflict"sv, ak_string_from_qstring(conflict));
    if (confirm_overwrite)
        request.set("confirmOverwrite"sv, true);
    auto result = RemoteDownloadCenter::the().request(request);
    if (!result.is_object() || !result.as_object().get_bool("ok"sv).value_or(false)) {
        if (result.is_object()) {
            if (auto next_batch = result.as_object().get_integer<u32>("nextBatch"sv); next_batch.has_value() && *next_batch >= 1 && *next_batch <= 10000) {
                m_next_batch = *next_batch;
                schedule_name_preview();
                show_error(tr("The batch number changed in another window. The preview is refreshed; review it and enqueue again."));
                return;
            }
        }
        auto message = result.is_object() ? get_string(result.as_object(), "error"sv) : tr("The Hub rejected the queue request.");
        show_error(message);
        return;
    }
    accept();
}

void DownloadPickerDialog::choose_directory()
{
    auto path = QFileDialog::getExistingDirectory(this, tr("Choose download folder"), m_directory->text());
    if (!path.isEmpty())
        m_directory->setText(path);
}

void DownloadPickerDialog::show_error(QString const& message)
{
    m_status->setText(message);
}

bool DownloadPickerDialog::persist_preferences()
{
    if (!rebind_view_id())
        return false;
    if (m_query->text().toUtf8().size() > 512) {
        show_error(tr("The saved query must be no longer than 512 UTF-8 bytes."));
        return false;
    }
    JsonArray presets;
    for (auto const& preset : m_catalog_presets)
        presets.must_append(preset);
    JsonArray enabled_ids;
    for (int index = 0; index < m_file_types->count(); ++index) {
        auto* item = m_file_types->item(index);
        if (item->checkState() == Qt::Checked)
            enabled_ids.must_append(ak_string_from_qstring(item->data(Qt::UserRole).toString()));
    }
    JsonObject preferences;
    preferences.set("directory"sv, ak_string_from_qstring(m_directory->text()));
    preferences.set("conflict"sv, ak_string_from_qstring(m_conflict->currentData().toString()));
    preferences.set("startPaused"sv, m_start_paused->isChecked());
    preferences.set("mask"sv, ak_string_from_qstring(m_mask->text()));
    preferences.set("subfolder"sv, ak_string_from_qstring(m_subfolder->text()));
    preferences.set("presets"sv, AK::move(presets));
    preferences.set("enabledPresetIds"sv, AK::move(enabled_ids));
    preferences.set("scope"sv, ak_string_from_qstring(m_scope->currentData().toString()));
    preferences.set("includeLinks"sv, m_include_links->isChecked());
    preferences.set("includeMedia"sv, m_include_media->isChecked());
    preferences.set("includeText"sv, m_include_text->isChecked());
    preferences.set("query"sv, ak_string_from_qstring(m_query->text()));
    preferences.set("queryMode"sv, ak_string_from_qstring(m_query_mode->currentData().toString()));
    preferences.set("inverted"sv, m_invert->isChecked());
    JsonObject request;
    request.set("operation"sv, "preferences"_string);
    request.set("viewId"sv, m_view_id);
    request.set("preferences"sv, AK::move(preferences));
    auto result = RemoteDownloadCenter::the().request(request);
    if (!result.is_object() || !result.as_object().get_bool("ok"sv).value_or(false)) {
        return false;
    }
    if (auto snapshot = result.as_object().get_object("snapshot"sv); snapshot.has_value()) {
        if (auto saved = snapshot->get_object("preferences"sv); saved.has_value())
            m_saved_preferences = *saved;
    }
    return true;
}

void DownloadPickerDialog::rebuild_file_type_list(QSet<QString> const& enabled_ids, bool use_catalog_defaults)
{
    m_file_types->clear();
    for (auto const& preset : m_catalog_presets) {
        auto id = get_string(preset, "id"sv);
        auto label = get_string(preset, "label"sv);
        auto display_label = label.isEmpty() ? id : label;
        bool custom = m_custom_preset_ids.contains(id);
        auto* item = new QListWidgetItem(custom ? tr("%1 (custom)").arg(display_label) : display_label, m_file_types);
        item->setData(Qt::UserRole, id);
        item->setData(Qt::UserRole + 1, custom);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        auto is_enabled = use_catalog_defaults ? preset.get_bool("active"sv).value_or(false) : enabled_ids.contains(id);
        item->setCheckState(is_enabled ? Qt::Checked : Qt::Unchecked);
    }
}

void DownloadPickerDialog::update_file_type_actions()
{
    bool has_selection = m_file_types->currentItem();
    m_edit_file_type->setEnabled(has_selection);
    m_remove_file_type->setEnabled(has_selection);
    m_reset_file_types->setEnabled(!m_default_catalog_presets.is_empty());
}

void DownloadPickerDialog::restore_default_file_types()
{
    auto answer = QMessageBox::question(this, tr("Restore default file types?"), tr("Replace the editable file-type catalog with the built-in defaults? Custom filters and catalog edits will be removed."), QMessageBox::RestoreDefaults | QMessageBox::Cancel, QMessageBox::Cancel);
    if (answer != QMessageBox::RestoreDefaults)
        return;
    m_catalog_presets.clear();
    m_custom_preset_ids.clear();
    for (auto const& preset : m_default_catalog_presets)
        m_catalog_presets.append(preset);
    QSet<QString> enabled_ids;
    rebuild_file_type_list(enabled_ids, true);
    update_file_type_actions();
    apply_filter();
}

void DownloadPickerDialog::edit_file_type_preset(bool creating)
{
    if (m_catalog_presets.size() >= 128 && creating) {
        show_error(tr("The editable file-type catalog limit of 128 has been reached."));
        return;
    }
    auto* current_item = m_file_types->currentItem();
    if (!creating && !current_item)
        return;
    auto current_id = creating ? QString {} : current_item->data(Qt::UserRole).toString();
    JsonObject current;
    if (!creating) {
        for (auto const& preset : m_catalog_presets) {
            if (get_string(preset, "id"sv) == current_id) {
                current = preset;
                break;
            }
        }
    }

    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("DownloadFileTypeEditor"));
    dialog.setWindowTitle(creating ? tr("Add file type") : tr("Edit file type"));
    dialog.setFont(font());
    dialog.setMinimumSize(560, 260);
    dialog.resize(600, 290);
    dialog.setAttribute(Qt::WA_StyledBackground, true);
    auto* form = new QFormLayout(&dialog);
    form->setContentsMargins(18, 16, 18, 14);
    form->setHorizontalSpacing(14);
    form->setVerticalSpacing(12);
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    auto* label = new QLineEdit(get_string(current, "label"sv), &dialog);
    label->setMaxLength(128);
    label->setMinimumWidth(360);
    form->addRow(tr("Name"), label);
    auto* extensions = new QLineEdit(&dialog);
    extensions->setMinimumWidth(360);
    extensions->setPlaceholderText(tr("jxl, avif, tar.gz"));
    if (auto values = current.get_array("extensions"sv); values.has_value()) {
        QStringList entries;
        for (auto const& value : values->values()) {
            if (value.is_string())
                entries.append(qstring_from_ak_string(value.as_string()));
        }
        extensions->setText(entries.join(QStringLiteral(", ")));
    }
    form->addRow(tr("Extensions"), extensions);
    auto* mime_types = new QLineEdit(&dialog);
    mime_types->setMinimumWidth(360);
    mime_types->setPlaceholderText(tr("image/avif, application/x-custom"));
    if (auto values = current.get_array("mimeTypes"sv); values.has_value()) {
        QStringList entries;
        for (auto const& value : values->values()) {
            if (value.is_string())
                entries.append(qstring_from_ak_string(value.as_string()));
        }
        mime_types->setText(entries.join(QStringLiteral(", ")));
    }
    form->addRow(tr("MIME types"), mime_types);
    auto* expression = new QLineEdit(get_string(current, "expression"sv), &dialog);
    expression->setPlaceholderText(tr("Optional bounded pattern, e.g. *.foo or /\\.foo$/i"));
    expression->setMaxLength(256);
    expression->setMinimumWidth(360);
    form->addRow(tr("Advanced expression"), expression);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto const& panel = Theme::panel();
    auto radius = Theme::chrome_corner_radius(8);
    dialog.setStyleSheet(QStringLiteral(R"(
        QDialog#DownloadFileTypeEditor { background:%1; color:%2; border:1px solid %3; border-radius:%6px; }
        QDialog#DownloadFileTypeEditor QLabel { color:%2; }
        QDialog#DownloadFileTypeEditor QLineEdit { background:%4; color:%2; border:1px solid %3; border-radius:%6px; padding:7px 9px; min-height:30px; }
        QDialog#DownloadFileTypeEditor QLineEdit:focus { border:2px solid %5; }
        QDialog#DownloadFileTypeEditor QPushButton { background:%7; color:%2; border:1px solid %3; border-radius:%6px; padding:7px 14px; min-width:76px; }
        QDialog#DownloadFileTypeEditor QPushButton:hover { background:%8; }
        QDialog#DownloadFileTypeEditor QPushButton:pressed { background:%9; }
        QDialog#DownloadFileTypeEditor QPushButton:focus { border:2px solid %5; }
    )").arg(panel.surface.name(QColor::HexArgb), panel.text.name(QColor::HexArgb), panel.edge.name(QColor::HexArgb), panel.page.name(QColor::HexArgb), panel.link.name(QColor::HexArgb), QString::number(radius), panel.control.name(QColor::HexArgb), panel.pressed.name(QColor::HexArgb), panel.pressed.name(QColor::HexArgb)));
    apply_download_panel_palette(dialog, panel);
    for (auto* child : dialog.findChildren<QWidget*>())
        apply_download_panel_palette(*child, panel);
    if (dialog.exec() != QDialog::Accepted)
        return;
    if (label->text().trimmed().isEmpty()) {
        show_error(tr("Enter a name for this file type."));
        return;
    }

    auto id = current_id;
    if (creating) {
        QString slug;
        for (auto character : label->text().toLower()) {
            auto latin = character.toLatin1();
            if ((latin >= 'a' && latin <= 'z') || (latin >= '0' && latin <= '9'))
                slug.append(character);
            else if (!slug.isEmpty() && !slug.endsWith(QLatin1Char('-')))
                slug.append(QLatin1Char('-'));
        }
        while (slug.endsWith(QLatin1Char('-')))
            slug.chop(1);
        if (slug.isEmpty())
            slug = QStringLiteral("file-type");
        if (slug.size() > 52)
            slug.truncate(52);
        auto base = QStringLiteral("custom-") + slug;
        id = base;
        unsigned suffix = 2;
        auto id_used = [&](QString const& value) {
            for (auto const& preset : m_catalog_presets) {
                if (get_string(preset, "id"sv) == value)
                    return true;
            }
            return false;
        };
        while (id_used(id))
            id = base + QStringLiteral("-%1").arg(suffix++);
    }

    auto parse_values = [](QString const& text) {
        JsonArray values;
        for (auto const& part : text.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
            auto value = part.trimmed();
            if (!value.isEmpty())
                values.must_append(ak_string_from_qstring(value));
        }
        return values;
    };
    JsonObject preset;
    preset.set("id"sv, ak_string_from_qstring(id));
    preset.set("label"sv, ak_string_from_qstring(label->text().trimmed()));
    preset.set("extensions"sv, parse_values(extensions->text()));
    preset.set("mimeTypes"sv, parse_values(mime_types->text()));
    if (!expression->text().trimmed().isEmpty())
        preset.set("expression"sv, ak_string_from_qstring(expression->text().trimmed()));
    JsonArray types;
    types.must_append("link"_string);
    types.must_append("media"_string);
    types.must_append("text"_string);
    preset.set("types"sv, AK::move(types));

    JsonArray proposed_presets;
    int preset_position = creating ? -1 : m_file_types->row(current_item);
    for (auto const& value : m_catalog_presets) {
        if (!creating && get_string(value, "id"sv) == current_id)
            proposed_presets.must_append(preset);
        else
            proposed_presets.must_append(value);
    }
    if (creating)
        proposed_presets.must_append(preset);
    JsonObject validation_request;
    validation_request.set("operation"sv, "validatePresets"_string);
    validation_request.set("presets"sv, proposed_presets);
    QString error;
    auto validation = call_planner(validation_request, error);
    if (!error.isEmpty()) {
        show_error(error);
        return;
    }
    auto normalized = validation.as_object().get_array("presets"sv);
    if (!normalized.has_value() || normalized->size() != proposed_presets.size()) {
        auto errors = validation.as_object().get_array("errors"sv);
        auto message = errors.has_value() && !errors->is_empty() && errors->at(0).is_object() ? get_string(errors->at(0).as_object(), "error"sv) : tr("The file-type definition is invalid.");
        show_error(message);
        return;
    }

    if (creating)
        m_custom_preset_ids.insert(id);
    m_catalog_presets.clear();
    for (auto const& value : normalized->values()) {
        if (value.is_object())
            m_catalog_presets.append(value.as_object());
    }
    bool enabled = false;
    if (!creating && current_item)
        enabled = current_item->checkState() == Qt::Checked;
    if (!creating && current_item)
        delete current_item;
    bool custom = m_custom_preset_ids.contains(id);
    auto label_text = get_string(preset, "label"sv);
    auto* item = new QListWidgetItem(custom ? tr("%1 (custom)").arg(label_text) : label_text);
    if (creating)
        m_file_types->addItem(item);
    else
        m_file_types->insertItem(preset_position, item);
    item->setData(Qt::UserRole, id);
    item->setData(Qt::UserRole + 1, custom);
    item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
    item->setCheckState(enabled ? Qt::Checked : Qt::Unchecked);
    m_file_types->setCurrentItem(item);
    update_file_type_actions();
    apply_filter();
}

void DownloadPickerDialog::changeEvent(QEvent* event)
{
    QDialog::changeEvent(event);
    if (event->type() == QEvent::FontChange)
        refresh_typography();
}

void DownloadPickerDialog::refresh_typography()
{
    if (auto* heading = findChild<QLabel*>(QStringLiteral("DownloadPickerTitle"))) {
        auto heading_font = font();
        if (heading_font.pixelSize() > 0)
            heading_font.setPixelSize(heading_font.pixelSize() + 4);
        else if (heading_font.pointSizeF() > 0)
            heading_font.setPointSizeF(heading_font.pointSizeF() + 4);
        heading_font.setWeight(QFont::DemiBold);
        heading->setFont(heading_font);
    }
    if (m_candidates_table)
        m_candidates_table->verticalHeader()->setDefaultSectionSize(max(m_candidates_table->fontMetrics().height() + 8, m_candidates_table->verticalHeader()->minimumSectionSize()));
}

void DownloadPickerDialog::appearance_changed()
{
    refresh_theme();
}

void DownloadPickerDialog::refresh_theme()
{
    setFont(Application::the().browser_ui_font());
    refresh_typography();
    auto const& panel = Theme::panel();
    apply_download_panel_palette(*this, panel);
    for (auto* child : findChildren<QWidget*>())
        apply_download_panel_palette(*child, panel);
    auto radius = Theme::chrome_corner_radius(9);
    setStyleSheet(QStringLiteral(R"(
        QDialog#LadybirdDownloadPickerDialog { background:%1; color:%2; }
        QMessageBox { background:%1; color:%2; }
        QMessageBox QLabel { color:%2; }
        QLabel { color:%2; }
        QLineEdit,QTextEdit,QComboBox,QListWidget,QTableView { background:%3; color:%2; border:1px solid %4; border-radius:%5px; padding:5px; }
        QDialog#LadybirdDownloadPickerDialog QHeaderView#DownloadTableHeader::section { background:%1; color:%2; border:0; border-bottom:1px solid %7; padding:7px; }
        QDialog#LadybirdDownloadPickerDialog QHeaderView#DownloadTableHeader::section:hover { background:%9; }
        QPushButton,QToolButton { background:%8; color:%2; border:1px solid %4; border-radius:%5px; padding:6px 10px; }
        QPushButton:hover,QToolButton:hover { background:%9; }
        QPushButton:pressed,QToolButton:pressed,QToolButton:checked { background:%10; }
        QPushButton:focus,QToolButton:focus,QLineEdit:focus,QTextEdit:focus,QComboBox:focus,QListWidget:focus,QTableView:focus { border:2px solid %11; }
        QCheckBox { color:%2; spacing:7px; }
        QCheckBox::indicator { width:15px; height:15px; border:1px solid %4; border-radius:3px; background:%3; }
        QCheckBox::indicator:hover { border-color:%11; }
        QCheckBox::indicator:checked { background:%11; border-color:%11; }
        QListWidget::item:selected,QTableView::item:selected { background:%10; color:%2; }
        QScrollBar:vertical { background:%3; width:12px; margin:0; }
        QScrollBar:horizontal { background:%3; height:12px; margin:0; }
        QScrollBar::handle:vertical { min-height:24px; background:%11; border-radius:5px; }
        QScrollBar::handle:horizontal { min-width:24px; background:%11; border-radius:5px; }
        QScrollBar::handle:hover { background:%2; }
        QScrollBar::add-line,QScrollBar::sub-line { width:0; height:0; border:0; }
        QScrollBar::add-page,QScrollBar::sub-page { background:transparent; }
    )").arg(panel.surface.name(QColor::HexArgb), panel.text.name(QColor::HexArgb), panel.page.name(QColor::HexArgb), panel.edge.name(QColor::HexArgb), QString::number(radius), panel.muted.name(QColor::HexArgb), panel.separator_soft.name(QColor::HexArgb), panel.control.name(QColor::HexArgb), panel.pressed.name(QColor::HexArgb), panel.information.name(QColor::HexArgb)).arg(panel.link.name(QColor::HexArgb)));
}

}
