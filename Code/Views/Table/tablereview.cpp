#include "tablecompareview.h"
#include "tablecomparesession.h"

#include <QActionGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLineEdit>
#include <QMenu>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTableWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>
#include <numeric>

namespace LqCompare {
namespace {

bool changed(Table::CellStatus status)
{
    return status == Table::CellStatus::Different || status == Table::CellStatus::LeftOnly
        || status == Table::CellStatus::RightOnly;
}

// 空指针代表缺少字段，与原始空字符串区分。
const QString *field(const TableCompareSession *session, const Table::Row &row, int column, int side)
{
    const auto &mapping = session->comparison().columns.at(column);
    const auto &document = side == 0 ? session->leftDocument() : session->rightDocument();
    const int source = side == 0 ? row.left : row.right;
    const int index = side == 0 ? mapping.left : mapping.right;
    if (source < 0 || index < 0 || index >= document.rows.at(source).size()) return nullptr;
    return &document.rows.at(source).at(index);
}

QAction *command(QMenu *menu, const char *name, const QString &title)
{
    auto *action = menu->addAction(title);
    action->setObjectName(QString::fromLatin1(name));
    return action;
}

QAction *toggle(QMenu *menu, const char *name, const QString &title)
{
    auto *action = command(menu, name, title);
    action->setCheckable(true);
    return action;
}

}

QToolButton *TableCompareView::reviewButton(QSplitter *splitter)
{
    auto *button = new QToolButton(this);
    button->setText(tr("Review"));
    button->setObjectName("tableReview");
    button->setPopupMode(QToolButton::InstantPopup);
    auto *menu = new QMenu(button);
    button->setMenu(menu);
    auto *filters = menu->addMenu(tr("Filter row pairs"));
    m_filterActions = new QActionGroup(filters);
    const auto filter = [this, filters](const char *name, const QString &title, RowFilter mode) {
        auto *action = toggle(filters, name, title);
        m_filterActions->addAction(action);
        connect(action, &QAction::triggered, this, [this, mode] { setRowFilter(mode); });
    };
    filter("tableAllRows", tr("All rows"), RowFilter::All);
    filter("tableSame", tr("Matching rows"), RowFilter::Same);
    filter("tableChanged", tr("Changes in paired rows"), RowFilter::Changed);
    filter("tableOrphan", tr("One-sided rows"), RowFilter::Orphan);
    filter("tableDuplicates", tr("Duplicate keys"), RowFilter::Duplicate);
    filter("tableRagged", tr("Short records"), RowFilter::Ragged);
    filter("tableEquivalent", tr("Different spellings treated as equal"), RowFilter::Equivalent);
    filter("tableExcluded", tr("Changes in ignored or display fields"), RowFilter::Excluded);
    filters->addSeparator();
    filter("tableExact", tr("Match current field exactly"), RowFilter::Exact);
    filter("tableSelection", tr("Selected rows"), RowFilter::Selection);
    filter("tableMarked", tr("Marked rows"), RowFilter::Marked);

    auto *sort = menu->addMenu(tr("Sort row pairs"));
    m_sortActions = new QActionGroup(sort);
    const auto order = [this, sort](const char *name, const QString &title, RowOrder mode) {
        auto *action = toggle(sort, name, title);
        m_sortActions->addAction(action);
        connect(action, &QAction::triggered, this, [this, mode] {
            auto *table = m_tables[m_activeSide];
            if (mode == RowOrder::Ascending || mode == RowOrder::Descending) {
                const int column = table->currentIndex().column();
                if (column < 0 || table->isColumnHidden(column)) {
                    m_sortActions->actions().at(int(m_rowOrder))->setChecked(true);
                    setFindStatus(tr("Select a visible column to sort."));
                    return;
                }
                m_sortColumn = column;
                m_sortSide = m_activeSide;
            }
            m_rowOrder = mode;
            refreshGrid();
        });
    };
    order("tableSourceOrder", tr("Comparison order"), RowOrder::Source);
    order("tableAscending", tr("Current column as text, A to Z"), RowOrder::Ascending);
    order("tableDescending", tr("Current column as text, Z to A"), RowOrder::Descending);
    order("tableSeverity", tr("Most changed cells first"), RowOrder::Severity);

    auto *marks = menu->addMenu(tr("Review marks"));
    connect(command(marks, "tableToggleMark", tr("Toggle marks on selected rows")),
            &QAction::triggered, this, &TableCompareView::toggleMarks);
    connect(command(marks, "tableNextMark", tr("Next marked row")), &QAction::triggered,
            this, [this] { moveToMark(1); });
    connect(command(marks, "tablePreviousMark", tr("Previous marked row")), &QAction::triggered,
            this, [this] { moveToMark(-1); });
    connect(command(marks, "tableClearMarks", tr("Clear all marks")), &QAction::triggered, this, [this] {
        m_marks.clear();
        for (auto *model : m_models) model->setMarkedRows(m_marks);
        if (m_rowFilter == RowFilter::Marked) setRowFilter(RowFilter::All);
    });

    auto *columns = menu->addMenu(tr("Columns"));
    connect(command(columns, "tableHideColumn", tr("Hide current column")), &QAction::triggered, this, [this] {
        auto *table = m_tables[m_activeSide];
        const int column = table->currentIndex().column();
        if (column < 0 || table->isColumnHidden(column)) {
            setFindStatus(tr("Select a visible column first."));
            return;
        }
        m_hiddenColumns.insert(column);
        refreshColumns();
    });
    m_hideSkipped = toggle(columns, "tableHideSkipped", tr("Hide ignored and display columns"));
    m_keepKeys = toggle(columns, "tableKeepKeys", tr("Keep keys with difference columns"));
    m_unmappedOnly = toggle(columns, "tableUnmappedOnly", tr("Only unmapped columns"));
    connect(m_hideSkipped, &QAction::triggered, this, [this](bool checked) {
        if (checked) m_unmappedOnly->setChecked(false);
        refreshColumns();
    });
    connect(m_keepKeys, &QAction::triggered, this, &TableCompareView::refreshColumns);
    connect(m_unmappedOnly, &QAction::triggered, this, [this](bool checked) {
        if (checked) {
            const QSignalBlocker blocker(m_differenceColumns);
            m_differenceColumns->setChecked(false);
            m_hideSkipped->setChecked(false);
        }
        refreshColumns();
    });
    connect(command(columns, "tableShowColumns", tr("Show all columns")), &QAction::triggered, this, [this] {
        m_hiddenColumns.clear();
        m_hideSkipped->setChecked(false);
        m_keepKeys->setChecked(false);
        m_unmappedOnly->setChecked(false);
        m_differenceColumns->setChecked(false);
        refreshColumns();
    });
    columns->addSeparator();
    connect(command(columns, "tableRightOrder", tr("Use right source column order")), &QAction::triggered,
            this, [this] { orderColumns(true); });
    connect(command(columns, "tableDefaultOrder", tr("Restore mapped column order")), &QAction::triggered,
            this, [this] { orderColumns(false); });
    connect(command(columns, "tableFit", tr("Fit visible columns to both sides")), &QAction::triggered,
            this, [this] {
        const QScopedValueRollback<bool> guard(m_linkingHeaders, true);
        for (int i = 0; i < m_models[0]->columnCount(); ++i) {
            if (m_tables[0]->isColumnHidden(i)) continue;
            m_tables[0]->resizeColumnToContents(i);
            m_tables[1]->resizeColumnToContents(i);
            const int width = qMax(m_tables[0]->columnWidth(i), m_tables[1]->columnWidth(i));
            m_tables[0]->setColumnWidth(i, width);
            m_tables[1]->setColumnWidth(i, width);
        }
    });
    auto *layout = menu->addMenu(tr("Layout"));
    connect(toggle(layout, "tableStack", tr("Stack tables vertically")), &QAction::triggered,
            this, [splitter](bool checked) { splitter->setOrientation(checked ? Qt::Vertical : Qt::Horizontal); });
    connect(toggle(layout, "tableHideNumbers", tr("Hide record numbers and row labels")), &QAction::triggered,
            this, [this](bool checked) {
        for (auto *table : m_tables) table->verticalHeader()->setVisible(!checked);
    });
    m_linkScroll = toggle(layout, "tableLinkScroll", tr("Link horizontal scrolling"));
    m_linkScroll->setChecked(true);
    connect(m_linkScroll, &QAction::triggered, this, [this](bool checked) {
        if (!checked) return;
        const QScopedValueRollback<bool> guard(m_linkingHorizontalScroll, true);
        m_tables[1 - m_activeSide]->horizontalScrollBar()->setValue(m_tables[m_activeSide]->horizontalScrollBar()->value());
    });
    m_linkWidths = toggle(layout, "tableLinkWidths", tr("Link column widths"));
    connect(m_linkWidths, &QAction::triggered, this, [this](bool checked) {
        if (!checked) return;
        auto *table = m_tables[m_activeSide];
        for (int i = 0; i < table->model()->columnCount(); ++i)
            if (!table->isColumnHidden(i)) m_tables[1 - m_activeSide]->setColumnWidth(i, table->columnWidth(i));
    });
    for (int side = 0; side < 2; ++side) {
        auto *header = m_tables[side]->horizontalHeader();
        auto *other = m_tables[1 - side]->horizontalHeader();
        header->setSectionsMovable(true);
        connect(header, &QHeaderView::sectionMoved, this, [this, other](int logical, int, int to) {
            if (m_linkingHeaders) return;
            const QScopedValueRollback<bool> guard(m_linkingHeaders, true);
            other->moveSection(other->visualIndex(logical), to);
        });
        connect(header, &QHeaderView::sectionResized, this, [this, other](int logical, int, int size) {
            if (m_linkingHeaders || !m_linkWidths->isChecked() || size <= 0) return;
            const QScopedValueRollback<bool> guard(m_linkingHeaders, true);
            other->resizeSection(logical, size);
        });
    }
    menu->addSeparator();
    connect(command(menu, "tableNextCell", tr("Next changed cell")), &QAction::triggered, this, [this] {
        moveToChangedCell(1);
    });
    connect(command(menu, "tablePreviousCell", tr("Previous changed cell")), &QAction::triggered, this, [this] {
        moveToChangedCell(-1);
    });
    connect(command(menu, "tableInspectRow", tr("Inspect row pair…")), &QAction::triggered,
            this, &TableCompareView::inspectRow);
    connect(command(menu, "tableProfile", tr("Profile current column…")), &QAction::triggered,
            this, &TableCompareView::inspectColumn);
    connect(command(menu, "tableSwap", tr("Swap sides")), &QAction::triggered,
            this, &TableCompareView::swapSides);
    return button;
}

void TableCompareView::resetReview()
{
    m_marks.clear();
    m_selectedRows.clear();
    m_hiddenColumns.clear();
    m_value.clear();
    m_rowFilter = RowFilter::All;
    m_rowOrder = RowOrder::Source;
    m_filterActions->actions().first()->setChecked(true);
    m_sortActions->actions().first()->setChecked(true);
    m_hideSkipped->setChecked(false);
    m_keepKeys->setChecked(false);
    m_unmappedOnly->setChecked(false);
    for (auto *model : m_models) model->setMarkedRows({});
    orderColumns(false);
}

void TableCompareView::setRowFilter(RowFilter filter)
{
    auto *table = m_tables[m_activeSide];
    const QModelIndex current = table->currentIndex();
    if (filter == RowFilter::Exact) {
        if (!current.isValid() || table->isColumnHidden(current.column())) {
            m_filterActions->actions().at(int(m_rowFilter))->setChecked(true);
            setFindStatus(tr("Select a visible field first."));
            return;
        }
        m_valueSide = m_activeSide;
        m_valueColumn = current.column();
        m_value = current.data(Qt::EditRole);
    }
    if (filter == RowFilter::Selection) {
        const auto selected = table->selectionModel()->selectedRows();
        if (selected.isEmpty()) {
            m_filterActions->actions().at(int(m_rowFilter))->setChecked(true);
            setFindStatus(tr("Select rows first."));
            return;
        }
        m_selectedRows.clear();
        for (const auto &index : selected) m_selectedRows.insert(m_models[m_activeSide]->resultRow(index.row()));
    }
    m_rowFilter = filter;
    m_filterActions->actions().at(int(filter))->setChecked(true);
    if (filter == RowFilter::Same || filter == RowFilter::All) {
        const QSignalBlocker blocker(m_differencesOnly);
        m_differencesOnly->setChecked(false);
    }
    refreshGrid();
}

QVector<int> TableCompareView::reviewRows() const
{
    const auto &result = m_session->comparison();
    const auto &left = m_session->leftDocument();
    const auto &right = m_session->rightDocument();
    const int leftColumns = left.columnCount();
    const int rightColumns = right.columnCount();
    const auto matches = [&](int index) {
        const auto &row = result.rows.at(index);
        if (m_differencesOnly->isChecked() && row.status == Table::RowStatus::Equal) return false;
        switch (m_rowFilter) {
        case RowFilter::All: return true;
        case RowFilter::Same: return row.status == Table::RowStatus::Equal;
        case RowFilter::Changed: return row.status == Table::RowStatus::Different;
        case RowFilter::Orphan: return row.left < 0 || row.right < 0;
        case RowFilter::Duplicate: return row.duplicateKey;
        case RowFilter::Ragged:
            return (row.left >= 0 && left.rows.at(row.left).size() < leftColumns)
                || (row.right >= 0 && right.rows.at(row.right).size() < rightColumns);
        case RowFilter::Exact: {
            const QString *text = field(m_session, row, m_valueColumn, m_valueSide);
            return text ? m_value.isValid() && *text == m_value.toString() : !m_value.isValid();
        }
        case RowFilter::Selection: return m_selectedRows.contains(index);
        case RowFilter::Marked: return m_marks.contains(index);
        case RowFilter::Equivalent:
        case RowFilter::Excluded:
            if (row.left < 0 || row.right < 0) return false;
            for (int i = 0; i < row.cells.size(); ++i) {
                const auto status = row.cells.at(i);
                if (m_rowFilter == RowFilter::Equivalent ? status != Table::CellStatus::Equal
                    : status != Table::CellStatus::Ignored && status != Table::CellStatus::NotCompared) continue;
                const auto *a = field(m_session, row, i, 0);
                const auto *b = field(m_session, row, i, 1);
                if (a && b ? *a != *b : a != b) return true;
            }
            return false;
        }
        return false;
    };
    QVector<int> rows;
    for (int i = 0; i < result.rows.size(); ++i) if (matches(i)) rows.append(i);
    if (m_rowOrder == RowOrder::Severity) {
        QVector<int> counts(result.rows.size());
        for (int i : qAsConst(rows)) {
            const auto &cells = result.rows.at(i).cells;
            counts[i] = int(std::count_if(cells.cbegin(), cells.cend(), changed));
        }
        std::stable_sort(rows.begin(), rows.end(), [&](int a, int b) { return counts.at(a) > counts.at(b); });
    } else if (m_rowOrder != RowOrder::Source) {
        std::stable_sort(rows.begin(), rows.end(), [&](int a, int b) {
            const auto *first = field(m_session, result.rows.at(a), m_sortColumn, m_sortSide);
            const auto *second = field(m_session, result.rows.at(b), m_sortColumn, m_sortSide);
            if (!first || !second) return first && !second;
            return m_rowOrder == RowOrder::Ascending ? *first < *second : *first > *second;
        });
    }
    return rows;
}

bool TableCompareView::hideColumn(int column, bool differs) const
{
    const auto &rule = m_session->comparison().columns.at(column);
    if (m_hiddenColumns.contains(column)) return true;
    if (m_unmappedOnly->isChecked()) return rule.left >= 0 && rule.right >= 0;
    if (m_hideSkipped->isChecked()
        && (rule.role == Table::ColumnRole::Display || rule.role == Table::ColumnRole::Ignore)) return true;
    if (m_keepKeys->isChecked() && rule.role == Table::ColumnRole::Key) return false;
    return m_differenceColumns->isChecked() && !differs;
}

void TableCompareView::orderColumns(bool byRight)
{
    auto *header = m_tables[0]->horizontalHeader();
    QVector<int> indices(header->count());
    std::iota(indices.begin(), indices.end(), 0);
    if (byRight) {
        const auto &columns = m_session->comparison().columns;
        std::stable_sort(indices.begin(), indices.end(), [&](int a, int b) {
            const int first = columns.at(a).right;
            const int second = columns.at(b).right;
            return first >= 0 && (second < 0 || first < second);
        });
    }
    for (int visual = 0; visual < indices.size(); ++visual)
        header->moveSection(header->visualIndex(indices.at(visual)), visual);
}

int TableCompareView::differenceTarget(int step, bool edge) const
{
    if (m_visibleDifferences.isEmpty()) return -1;
    const int current = m_visibleDifferences.indexOf(m_session->currentDifference());
    if (edge) return step < 0 ? m_visibleDifferences.first() : m_visibleDifferences.last();
    if (current < 0) return step < 0 ? m_visibleDifferences.last() : m_visibleDifferences.first();
    return m_visibleDifferences.value(current + step, -1);
}

void TableCompareView::moveToCell(int row, int column)
{
    for (int side = 0; side < 2; ++side) {
        auto *table = m_tables[side];
        const auto cell = m_models[side]->index(row, column);
        table->selectionModel()->setCurrentIndex(cell, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        table->scrollTo(cell);
    }
    m_tables[m_activeSide]->setFocus();
}

QModelIndex TableCompareView::changedCellTarget(int side, const QModelIndex &current,
                                               int step, bool wrap) const
{
    if (m_visibleDifferences.isEmpty()) return {};
    auto *table = m_tables[side];
    auto *model = m_models[side];
    const auto *header = table->horizontalHeader();
    const int width = header->count();
    const qint64 total = qint64(width) * model->rowCount();
    qint64 position = current.isValid() ? qint64(current.row()) * width + header->visualIndex(current.column())
                                        : (step > 0 ? -1 : 0);
    for (qint64 count = 0; count < total; ++count) {
        position += step;
        if (!wrap && (position < 0 || position >= total)) break;
        position = (position + total) % total;
        const int row = int(position / width);
        const int column = header->logicalIndex(int(position % width));
        if (table->isRowHidden(row) || table->isColumnHidden(column)) continue;
        if (!changed(m_session->comparison().rows.at(model->resultRow(row)).cells.at(column))) continue;
        return model->index(row, column);
    }
    return {};
}

void TableCompareView::moveToChangedCell(int step)
{
    const auto next = changedCellTarget(m_activeSide, m_tables[m_activeSide]->currentIndex(), step, true);
    if (next.isValid()) moveToCell(next.row(), next.column());
    else setFindStatus(tr("No changed cells are visible."));
}

void TableCompareView::toggleMarks()
{
    const auto selected = m_tables[m_activeSide]->selectionModel()->selectedRows();
    if (selected.isEmpty()) {
        setFindStatus(tr("Select rows to mark first."));
        return;
    }
    for (const auto &index : selected) {
        const int row = m_models[m_activeSide]->resultRow(index.row());
        if (!m_marks.remove(row)) m_marks.insert(row);
    }
    for (auto *model : m_models) model->setMarkedRows(m_marks);
    if (m_rowFilter == RowFilter::Marked) refreshGrid();
    setFindStatus(tr("%1 marked row(s) in this comparison.").arg(m_marks.size()));
}

void TableCompareView::moveToMark(int step)
{
    auto *table = m_tables[m_activeSide];
    auto *model = m_models[m_activeSide];
    int column = table->currentIndex().column();
    if (column < 0 || table->isColumnHidden(column)) {
        column = 0;
        while (column < model->columnCount() && table->isColumnHidden(column)) ++column;
    }
    if (column >= model->columnCount()) {
        setFindStatus(tr("No visible columns."));
        return;
    }
    const int count = model->rowCount();
    int row = table->currentIndex().row();
    if (row == -1 && step < 0) row = 0;
    for (int i = 0; i < count; ++i) {
        row = (row + step + count) % count;
        if (!m_marks.contains(model->resultRow(row))) continue;
        moveToCell(row, column);
        return;
    }
    setFindStatus(tr("No marked rows are visible."));
}

void TableCompareView::swapSides()
{
    const QString paths[] = {m_paths[0]->text(), m_paths[1]->text()};
    const QString delimiters[] = {m_delimiters[0]->currentText(), m_delimiters[1]->currentText()};
    const QString encodings[] = {m_encodings[0]->currentText(), m_encodings[1]->currentText()};
    const bool headers[] = {m_headers[0]->isChecked(), m_headers[1]->isChecked()};
    QString error;
    if (!m_session->swapSides(&error)) {
        showError(error);
        return;
    }
    // 路径和解析草稿跟随原始一侧移动，不把草稿应用到快照。
    for (int side = 0; side < 2; ++side) {
        m_paths[side]->setText(paths[1 - side]);
        m_delimiters[side]->setCurrentText(delimiters[1 - side]);
        m_encodings[side]->setCurrentText(encodings[1 - side]);
        m_headers[side]->setChecked(headers[1 - side]);
    }
    showError({});
}

namespace {

QTableWidget *reviewReport(QWidget *owner, TableCompareSession *session, const QString &name,
                           const QString &title, int rows, const QStringList &labels)
{
    auto *dialog = new QDialog(owner);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName(name);
    dialog->setWindowTitle(title);
    auto *layout = new QVBoxLayout(dialog);
    auto *grid = new QTableWidget(rows, labels.size(), dialog);
    grid->setEditTriggers(QAbstractItemView::NoEditTriggers);
    grid->setHorizontalHeaderLabels(labels);
    grid->verticalHeader()->hide();
    grid->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    grid->horizontalHeader()->setDefaultSectionSize(152);
    grid->horizontalHeader()->setStretchLastSection(true);
    grid->setWordWrap(false);
    layout->addWidget(grid);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::close);
    QObject::connect(session, &TableCompareSession::comparisonChanged, dialog, &QDialog::close);
    layout->addWidget(buttons);
    dialog->resize(840, 360);
    return grid;
}

QString fieldName(const Table::Document &source, int col)
{
    if (col < 0) return QObject::tr("Unmapped");
    return QStringLiteral("%1 · %2").arg(col + 1).arg(source.headers.value(col));
}

QString fieldText(const QString *text)
{
    if (!text) return QStringLiteral("null");
    // JSON 字符串显示控制字符、尾随空白及空字符串，不解释单元格内容。
    constexpr int limit = 4096;
    int length = qMin(limit, text->size());
    if (length < text->size() && text->at(length - 1).isHighSurrogate()) --length;
    const auto bytes = QJsonDocument(QJsonArray{text->left(length)}).toJson(QJsonDocument::Compact);
    const auto preview = QString::fromUtf8(bytes.constData() + 1, bytes.size() - 2);
    if (length == text->size()) return preview;
    return preview + QObject::tr(" … [preview, %1 UTF-16 units total]").arg(text->size());
}

}

void TableCompareView::inspectRow()
{
    const int index = m_models[m_activeSide]->resultRow(m_tables[m_activeSide]->currentIndex().row());
    if (index < 0) {
        setFindStatus(tr("Select a row first."));
        return;
    }
    const auto &result = m_session->comparison();
    const auto &row = result.rows.at(index);
    const QString left = row.left < 0 ? tr("missing") : QString::number(row.left + 1);
    const QString right = row.right < 0 ? tr("missing") : QString::number(row.right + 1);
    auto *grid = reviewReport(this, m_session, "tableRowPair",
        tr("Source records %1 / %2 — JSON strings, null means missing").arg(left, right),
        result.columns.size(), {tr("Left field"), tr("Left value"), tr("Status"), tr("Right field"), tr("Right value")});
    for (int i = 0; i < result.columns.size(); ++i) {
        const int column = m_tables[m_activeSide]->horizontalHeader()->logicalIndex(i);
        const auto &rule = result.columns.at(column);
        QString status;
        switch (row.cells.at(column)) {
        case Table::CellStatus::Equal: status = tr("Equal"); break;
        case Table::CellStatus::Different: status = tr("Changed"); break;
        case Table::CellStatus::LeftOnly: status = tr("Left only"); break;
        case Table::CellStatus::RightOnly: status = tr("Right only"); break;
        case Table::CellStatus::Ignored: status = tr("Ignored"); break;
        case Table::CellStatus::NotCompared: status = tr("Display"); break;
        }
        grid->setItem(i, 0, new QTableWidgetItem(fieldName(m_session->leftDocument(), rule.left)));
        grid->setItem(i, 1, new QTableWidgetItem(fieldText(field(m_session, row, column, 0))));
        grid->setItem(i, 2, new QTableWidgetItem(status));
        grid->setItem(i, 3, new QTableWidgetItem(fieldName(m_session->rightDocument(), rule.right)));
        grid->setItem(i, 4, new QTableWidgetItem(fieldText(field(m_session, row, column, 1))));
    }
    grid->window()->show();
}

void TableCompareView::inspectColumn()
{
    const int column = m_tables[m_activeSide]->currentIndex().column();
    if (column < 0 || m_tables[m_activeSide]->isColumnHidden(column)) {
        setFindStatus(tr("Select a visible column first."));
        return;
    }
    const auto &result = m_session->comparison();
    const auto &rule = result.columns.at(column);
    auto *grid = reviewReport(this, m_session, "tableColumnProfile",
        tr("Column profile — %1 visible row pairs").arg(m_models[0]->rowCount()), 6,
        {tr("Metric"), fieldName(m_session->leftDocument(), rule.left), fieldName(m_session->rightDocument(), rule.right)});
    connect(this, &TableCompareView::visibleRowsChanged, grid->window(), &QWidget::close);
    const QStringList metrics = {tr("Missing"), tr("Empty text"), tr("Distinct values"),
                                 tr("Repeated occurrences"), tr("Whitespace only"), tr("Longest (UTF-16 units)")};
    for (int i = 0; i < metrics.size(); ++i) grid->setItem(i, 0, new QTableWidgetItem(metrics.at(i)));
    grid->setColumnWidth(0, 210);
    for (int side = 0; side < 2; ++side) {
        QSet<QString> values;
        int missing = 0, empty = 0, spaces = 0, longest = 0;
        for (int i = 0; i < m_models[side]->rowCount(); ++i) {
            const auto &row = result.rows.at(m_models[side]->resultRow(i));
            const auto *value = field(m_session, row, column, side);
            if (!value) {
                ++missing;
                continue;
            }
            if (value->isEmpty()) ++empty;
            else if (value->trimmed().isEmpty()) ++spaces;
            values.insert(*value);
            longest = qMax(longest, value->size());
        }
        const int repeated = m_models[side]->rowCount() - missing - values.size();
        int index = 0;
        for (const int count : {missing, empty, values.size(), repeated, spaces, longest})
            grid->setItem(index++, side + 1, new QTableWidgetItem(QString::number(count)));
    }
    grid->window()->show();
}

}
