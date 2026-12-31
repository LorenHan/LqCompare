#include "folderrollup.h"

#include <QAbstractTableModel>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QFileDialog>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QSaveFile>
#include <QSortFilterProxyModel>
#include <QStyledItemDelegate>
#include <QTableView>
#include <QTextDocument>
#include <QVBoxLayout>

#include <array>

namespace LqCompare {
namespace {

enum Grouping { TopFolder, ContainingFolder, FileType };
enum Column { Name, Changed, Modified, LeftOnly, RightOnly, Conflicts, Review, Matching, TotalFiles, ColumnCount };

const char *const columnKeys[] = {"key", "changed", "modified", "leftOnly", "rightOnly",
                                  "conflicts", "review", "matching", "files"};
const char *const groupingKeys[] = {"topFolder", "containingFolder", "fileType"};

QString columnTitle(int column)
{
    switch (column) {
    case Changed: return QObject::tr("Changed");
    case Modified: return QObject::tr("Modified");
    case LeftOnly: return QObject::tr("Left only");
    case RightOnly: return QObject::tr("Right only");
    case Conflicts: return QObject::tr("Conflicts");
    case Review: return QObject::tr("Review");
    case Matching: return QObject::tr("Matching");
    case TotalFiles: return QObject::tr("Files");
    default: return {};
    }
}

int fileColumn(const Folder::Entry &entry)
{
    switch (entry.status) {
    case Folder::Status::Different: return Modified;
    case Folder::Status::LeftOnly: return LeftOnly;
    case Folder::Status::RightOnly: return RightOnly;
    case Folder::Status::TypeConflict:
    case Folder::Status::Conflict: return Conflicts;
    case Folder::Status::Unknown:
    case Folder::Status::Error: return Review;
    // 两侧相对基线都改过，但当前内容仍然一致。
    case Folder::Status::BothChanged:
    case Folder::Status::Same: return Matching;
    }
    return Review;
}

bool isChange(int column)
{
    return column == Modified || column == LeftOnly || column == RightOnly || column == Conflicts;
}

QString groupKey(const QString &path, int grouping)
{
    const int slash = path.lastIndexOf('/');
    if (grouping == FileType) {
        const int dot = path.lastIndexOf('.');
        // 单独的点文件和结尾的点都没有扩展名。
        return dot > slash + 1 && dot + 1 < path.size() ? path.mid(dot).toCaseFolded() : QString();
    }
    if (slash < 0) return {};
    return path.left(grouping == TopFolder ? path.indexOf('/') : slash);
}

struct Group
{
    QString key;
    QString label;
    std::array<int, ColumnCount> count{};
    QVector<int> entries;

    void add(int column)
    {
        ++count[TotalFiles];
        ++count[column];
        if (isChange(column)) ++count[Changed];
    }
};

QString csvCell(QString text)
{
    // 表格软件可能把目录名当作公式，安全前缀只用于 CSV 的显示值。
    const QString trimmed = text.trimmed();
    if (!trimmed.isEmpty() && QStringLiteral("=+-@").contains(trimmed.front()))
        text.prepend('\'');
    text.replace("\"", "\"\"");
    return '"' + text + '"';
}

class ChangeBar final : public QStyledItemDelegate
{
public:
    ChangeBar(int total, QObject *parent) : QStyledItemDelegate(parent), m_total(total) {}

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QStyleOptionViewItem cell(option);
        initStyleOption(&cell, index);
        // 数字交由当前平台样式绘制，避免非活动选中行的背景和字体对比度过低。
        cell.displayAlignment = Qt::AlignRight | Qt::AlignVCenter;
        const auto *style = cell.widget ? cell.widget->style() : QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem, &cell, painter, cell.widget);
        const bool selected = cell.state & QStyle::State_Selected;
        const QColor ink = selected ? cell.palette.highlightedText().color() : cell.palette.text().color();
        const QRect label = cell.rect.adjusted(8, 0, -10, 0);
        const int width = label.width() - cell.fontMetrics.horizontalAdvance(QString::number(m_total)) - 22;
        painter->save();
        painter->setClipRect(cell.rect);
        painter->setRenderHint(QPainter::Antialiasing);
        if (width > 12 && m_total > 0) {
            const int changes = index.data().toInt();
            const QRectF track(label.left(), label.center().y() - 3, width, 7);
            QColor muted(ink);
            muted.setAlpha(selected ? 60 : 25);
            painter->setPen(Qt::NoPen);
            painter->setBrush(muted);
            painter->drawRoundedRect(track, 3, 3);
            if (changes > 0) {
                painter->setBrush(selected ? QColor(99, 190, 221) : cell.palette.highlight().color());
                QRectF fill = track;
                fill.setWidth(qMax(2.0, double(width) * changes / m_total));
                painter->drawRoundedRect(fill, 3, 3);
            }
        }
        painter->restore();
    }

private:
    int m_total;
};

}

class FolderRollupModel final : public QAbstractTableModel
{
public:
    FolderRollupModel(const Folder::Result &result, QObject *parent)
        : QAbstractTableModel(parent), m_result(result)
    {
        regroup(TopFolder);
    }

    void regroup(int grouping)
    {
        beginResetModel();
        m_grouping = grouping;
        m_groups.clear();
        m_total = {};
        QHash<QString, int> indices;
        for (int i = 0; i < m_result.entries.size(); ++i) {
            const auto &entry = m_result.entries.at(i);
            // 目录已含子项汇总，不能重复计数。文件与目录冲突只计文件这一项。
            if (!entry.inComparison() || (entry.left.kind != Folder::Kind::File
                                         && entry.right.kind != Folder::Kind::File))
                continue;
            const QString key = groupKey(entry.relativePath, grouping);
            auto location = indices.constFind(key);
            if (location == indices.cend()) {
                Group group;
                group.key = key;
                if (grouping == FileType)
                    group.label = key.isEmpty() ? tr("(No extension)") : key;
                else
                    group.label = key.isEmpty() ? tr("(Root files)") : key + '/';
                location = indices.insert(key, m_groups.size());
                m_groups.append(std::move(group));
            }
            auto &group = m_groups[*location];
            group.entries.append(i);
            const int column = fileColumn(entry);
            group.add(column);
            m_total.add(column);
        }
        endResetModel();
    }

    const Folder::Result &result() const { return m_result; }
    const Group &group(int row) const { return m_groups.at(row); }
    const Group &total() const { return m_total; }
    int rowCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : m_groups.size(); }
    int columnCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : ColumnCount; }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (orientation != Qt::Horizontal) return {};
        if (role == Qt::ToolTipRole) {
            if (section == Changed) return tr("Modified, one-sided and conflicting files. Bars show their share of all changes.");
            if (section == Review) return tr("Read errors, unverified files and matching prefixes with unread bytes.");
            if (section == Matching) return tr("Matching content, including equal edits on both sides of a baseline.");
        }
        if (role != Qt::DisplayRole) return {};
        if (section == Name) return m_grouping == FileType ? tr("File type") : tr("Folder");
        return columnTitle(section);
    }

    QVariant data(const QModelIndex &index, int role) const override
    {
        if (!index.isValid()) return {};
        const auto &row = group(index.row());
        const int column = index.column();
        if (role == Qt::DisplayRole) {
            if (column == Name) return row.label;
            return row.count[column];
        }
        if (role == Qt::TextAlignmentRole)
            return int((column == Name ? Qt::AlignLeft : Qt::AlignCenter) | Qt::AlignVCenter);
        if (role == Qt::ToolTipRole && column == Changed && m_total.count[Changed] > 0)
            return tr("%1% of all changed files").arg(100.0 * row.count[Changed] / m_total.count[Changed], 0, 'f', 1);
        if (role == Qt::ToolTipRole && column == Name) return Qt::convertFromPlainText(row.label);
        return {};
    }

private:
    const Folder::Result m_result;
    QVector<Group> m_groups;
    Group m_total;
    int m_grouping = TopFolder;
};

FolderRollupDialog::FolderRollupDialog(const Folder::Result &result, QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Folder changes"));
    setObjectName("folderRollupDialog");
    m_model = new FolderRollupModel(result, this);
    m_proxy = new QSortFilterProxyModel(this);
    m_proxy->setSourceModel(m_model);
    m_proxy->setFilterKeyColumn(Name);
    m_proxy->setFilterCaseSensitivity(Qt::CaseInsensitive);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 16);
    layout->setSpacing(12);
    auto *heading = new QHBoxLayout;
    auto *summary = new QVBoxLayout;
    const auto &counts = m_model->total().count;
    auto *title = new QLabel(counts[Changed] == 1 ? tr("1 changed file") : tr("%1 changed files").arg(counts[Changed]), this);
    title->setObjectName("folderRollupTitle");
    auto titleFont = title->font();
    if (titleFont.pointSizeF() > 0)
        titleFont.setPointSizeF(titleFont.pointSizeF() * 1.55);
    else
        titleFont.setPixelSize(qRound(titleFont.pixelSize() * 1.55));
    titleFont.setBold(true);
    title->setFont(titleFont);
    summary->addWidget(title);
    QString description = tr("%1 in scope   ·   %2 matching   ·   %3 to review   ·   %4 excluded")
                              .arg(counts[TotalFiles]).arg(counts[Matching]).arg(counts[Review]).arg(result.excludedCount);
    if (result.cancelled) description.prepend(tr("Cancelled scan   ·   "));
    else if (!result.complete) description.prepend(tr("Incomplete scan   ·   "));
    auto *details = new QLabel(description, this);
    details->setObjectName("folderRollupDetails");
    details->setWordWrap(true);
    summary->addWidget(details);
    heading->addLayout(summary, 1);
    m_copy = new QPushButton(tr("Copy JSON"), this);
    m_copy->setObjectName("folderRollupCopy");
    m_save = new QPushButton(tr("Export..."), this);
    m_save->setObjectName("folderRollupExport");
    m_copy->setToolTip(tr("Copy all displayed groups in the current sort order."));
    m_save->setToolTip(tr("Save all displayed groups as CSV or JSON."));
    heading->addWidget(m_copy);
    heading->addWidget(m_save);
    layout->addLayout(heading);

    auto *toolbar = new QHBoxLayout;
    auto *groupLabel = new QLabel(tr("Group by"), this);
    m_grouping = new QComboBox(this);
    m_grouping->setObjectName("folderRollupGrouping");
    m_grouping->addItem(tr("Top-level folder"), TopFolder);
    m_grouping->addItem(tr("Containing folder"), ContainingFolder);
    m_grouping->addItem(tr("File type"), FileType);
    groupLabel->setBuddy(m_grouping);
    m_search = new QLineEdit(this);
    m_search->setObjectName("folderRollupSearch");
    m_search->setPlaceholderText(tr("Filter groups"));
    m_search->setClearButtonEnabled(true);
    toolbar->addWidget(groupLabel);
    toolbar->addWidget(m_grouping);
    toolbar->addSpacing(8);
    toolbar->addWidget(m_search, 1);
    layout->addLayout(toolbar);

    m_table = new QTableView(this);
    m_table->setObjectName("folderRollupTable");
    m_table->setAccessibleName(tr("File changes by group"));
    // Windows 可能为列表和对话框分别指定字号。统一使用当前对话框的字号。
    auto tableFont = font();
    if (tableFont.pointSizeF() > 0)
        tableFont.setPointSizeF(font().pointSizeF());
    else
        tableFont.setPixelSize(font().pixelSize());
    m_table->setFont(tableFont);
    m_table->setModel(m_proxy);
    m_table->setShowGrid(false);
    m_table->setAlternatingRowColors(true);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_table->setWordWrap(false);
    m_table->setTextElideMode(Qt::ElideMiddle);
    m_table->verticalHeader()->hide();
    m_table->verticalHeader()->setDefaultSectionSize(qMax(34, m_table->fontMetrics().height() + 12));
    auto *header = m_table->horizontalHeader();
    auto headerFont = m_table->font();
    headerFont.setBold(true);
    header->setFont(headerFont);
    header->setSectionResizeMode(Name, QHeaderView::Stretch);
    header->setMinimumSectionSize(60);
    int width = 162 + 280;
    for (int column = Modified; column < ColumnCount; ++column) {
        m_table->setColumnWidth(column, qMax(74, header->fontMetrics().horizontalAdvance(columnTitle(column)) + 32));
        width += m_table->columnWidth(column);
    }
    m_table->setColumnWidth(Changed, 162);
    resize(qMax(1100, width), 660);
    m_table->setItemDelegateForColumn(Changed, new ChangeBar(counts[Changed], m_table));
    m_table->sortByColumn(Changed, Qt::DescendingOrder);
    m_table->setSortingEnabled(true);
    auto *overlay = new QVBoxLayout(m_table->viewport());
    m_empty = new QLabel(m_table->viewport());
    m_empty->setObjectName("folderRollupEmpty");
    m_empty->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_empty->setWordWrap(true);
    overlay->addWidget(m_empty, 0, Qt::AlignCenter);
    layout->addWidget(m_table, 1);
    auto *hint = new QLabel(tr("Double-click a count to show those files. Select several rows to combine groups."), this);
    hint->setWordWrap(true);
    layout->addWidget(hint);

    auto *bottom = new QHBoxLayout;
    m_selection = new QLabel(this);
    m_selection->setObjectName("folderRollupSelection");
    m_scope = new QComboBox(this);
    m_scope->setObjectName("folderRollupScope");
    m_scope->setAccessibleName(tr("Files to show"));
    m_scope->addItem(tr("Changed files"), Changed);
    m_scope->addItem(tr("Modified pairs"), Modified);
    m_scope->addItem(tr("Left only"), LeftOnly);
    m_scope->addItem(tr("Right only"), RightOnly);
    m_scope->addItem(tr("Conflicts"), Conflicts);
    m_scope->addItem(tr("Needs review"), Review);
    m_scope->addItem(tr("Matching pairs"), Matching);
    m_scope->addItem(tr("All files"), TotalFiles);
    if (!counts[Changed])
        m_scope->setCurrentIndex(m_scope->findData(counts[Review] ? Review : TotalFiles));
    auto *cancel = new QPushButton(tr("Cancel"), this);
    m_showFiles = new QPushButton(tr("Show files"), this);
    m_showFiles->setObjectName("folderRollupShowFiles");
    m_showFiles->setDefault(true);
    bottom->addWidget(m_selection, 1);
    bottom->addWidget(m_scope);
    bottom->addSpacing(8);
    bottom->addWidget(cancel);
    bottom->addWidget(m_showFiles);
    layout->addLayout(bottom);

    connect(m_grouping, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        m_search->clear();
        m_model->regroup(m_grouping->currentData().toInt());
        selectFirstGroup();
    });
    connect(m_search, &QLineEdit::textChanged, this, [this](const QString &text) {
        m_proxy->setFilterFixedString(text);
        selectFirstGroup();
    });
    connect(m_table->selectionModel(), &QItemSelectionModel::selectionChanged, this, &FolderRollupDialog::updateSelection);
    connect(m_scope, qOverload<int>(&QComboBox::currentIndexChanged), this, &FolderRollupDialog::updateSelection);
    connect(m_table, &QTableView::doubleClicked, this, [this](const QModelIndex &index) {
        if (index.column() != Name) {
            if (index.data().toInt() == 0) return;
            m_scope->setCurrentIndex(m_scope->findData(index.column()));
        }
        if (m_showFiles->isEnabled()) accept();
    });
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_showFiles, &QPushButton::clicked, this, &QDialog::accept);
    connect(m_copy, &QPushButton::clicked, this, [this] {
        QApplication::clipboard()->setText(QString::fromUtf8(json()));
    });
    connect(m_save, &QPushButton::clicked, this, &FolderRollupDialog::exportReport);
    selectFirstGroup();
}

void FolderRollupDialog::selectFirstGroup()
{
    m_empty->setVisible(m_proxy->rowCount() == 0);
    m_empty->setText(m_search->text().isEmpty() ? tr("No regular files in the current comparison.")
                                               : tr("No matching groups. Clear the filter to show all groups."));
    const int column = m_scope->currentData().toInt();
    int first = 0;
    for (int i = 0; i < m_proxy->rowCount(); ++i) {
        if (m_proxy->index(i, column).data().toInt()) {
            first = i;
            break;
        }
    }
    if (m_proxy->rowCount()) m_table->selectRow(first);
    updateSelection();
}

void FolderRollupDialog::updateSelection()
{
    const auto selected = m_table->selectionModel()->selectedRows();
    int count = 0;
    for (const auto &index : selected)
        count += index.siblingAtColumn(m_scope->currentData().toInt()).data().toInt();
    m_selection->setText(tr("Selected groups %1 / %2   ·   Files %3")
                             .arg(selected.size()).arg(m_proxy->rowCount()).arg(count));
    m_showFiles->setEnabled(count > 0);
    m_copy->setEnabled(m_proxy->rowCount() > 0);
    m_save->setEnabled(m_proxy->rowCount() > 0);
}

QSet<QString> FolderRollupDialog::selectedPaths() const
{
    QSet<QString> paths;
    const int scope = m_scope->currentData().toInt();
    for (const auto &index : m_table->selectionModel()->selectedRows()) {
        const auto &group = m_model->group(m_proxy->mapToSource(index).row());
        for (const int row : group.entries) {
            const auto &entry = m_model->result().entries.at(row);
            const int column = fileColumn(entry);
            if (scope == TotalFiles || column == scope || (scope == Changed && isChange(column)))
                paths.insert(entry.relativePath);
        }
    }
    return paths;
}

QString FolderRollupDialog::selectionLabel() const
{
    const auto rows = m_table->selectionModel()->selectedRows();
    const QString label = rows.size() == 1 ? rows.first().data().toString() : tr("%1 groups").arg(rows.size());
    return tr("%1 · %2 · %3").arg(m_grouping->currentText(), label, m_scope->currentText());
}

QByteArray FolderRollupDialog::json() const
{
    QJsonArray rows;
    for (int i = 0; i < m_proxy->rowCount(); ++i) {
        const auto &group = m_model->group(m_proxy->mapToSource(m_proxy->index(i, Name)).row());
        QJsonObject row{{"key", group.key}, {"name", group.label}};
        for (int column = Changed; column < ColumnCount; ++column)
            row.insert(QString::fromLatin1(columnKeys[column]), group.count[column]);
        rows.append(row);
    }
    const auto &result = m_model->result();
    const QJsonObject report{{"groupBy", QString::fromLatin1(groupingKeys[m_grouping->currentData().toInt()])},
                             {"filter", m_search->text()}, {"scanComplete", result.complete},
                             {"cancelled", result.cancelled}, {"excludedEntries", result.excludedCount},
                             {"groups", rows}};
    return QJsonDocument(report).toJson();
}

QByteArray FolderRollupDialog::csv() const
{
    QByteArray out("\xef\xbb\xbf");
    out += m_grouping->currentData().toInt() == FileType ? "File type" : "Folder";
    for (int column = Changed; column < ColumnCount; ++column)
        out += ',' + columnTitle(column).toUtf8();
    out += "\r\n";
    for (int i = 0; i < m_proxy->rowCount(); ++i) {
        const auto &group = m_model->group(m_proxy->mapToSource(m_proxy->index(i, Name)).row());
        out += csvCell(group.label).toUtf8();
        for (int column = Changed; column < ColumnCount; ++column)
            out += ',' + QByteArray::number(group.count[column]);
        out += "\r\n";
    }
    return out;
}

bool FolderRollupDialog::saveReport(const QString &path, bool asCsv, QString *error) const
{
    QSaveFile file(path);
    const QByteArray report = asCsv ? csv() : json();
    if (!file.open(QIODevice::WriteOnly) || file.write(report) != report.size() || !file.commit()) {
        if (error) *error = file.errorString();
        return false;
    }
    if (error) error->clear();
    return true;
}

void FolderRollupDialog::exportReport()
{
    const QString csvFilter = tr("CSV files (*.csv)");
    const QString jsonFilter = tr("JSON files (*.json)");
    QString selected = csvFilter;
    const QString path = QFileDialog::getSaveFileName(this, tr("Export group totals"), "folder-changes",
                                                      csvFilter + ";;" + jsonFilter, &selected);
    if (path.isEmpty()) return;
    const bool asCsv = path.endsWith(".csv", Qt::CaseInsensitive)
        || (!path.endsWith(".json", Qt::CaseInsensitive) && selected == csvFilter);
    QString error;
    if (!saveReport(path, asCsv, &error)) QMessageBox::warning(this, tr("Export failed"), error);
}

}
