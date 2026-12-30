#include "tablecompareview.h"
#include "tablecomparesession.h"

#include <QAction>
#include <QActionGroup>
#include <QToolButton>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QColor>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QDoubleValidator>
#include <QFileDialog>
#include <QGridLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMimeData>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QKeyEvent>
#include <QKeySequence>
#include <QScopedValueRollback>
#include <QSplitter>
#include <QStandardItemModel>
#include <QStyledItemDelegate>
#include <QTableView>
#include <QTableWidget>
#include <QTextEdit>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>

namespace LqCompare {
namespace {
class CellDetailTextEdit : public QTextEdit {
public:
    CellDetailTextEdit(QString source, QWidget *parent)
        : QTextEdit(parent), m_source(std::move(source))
    {
        setReadOnly(true);
        setPlainText(m_source);
        // Qt 将 CRLF 显示为一个位置；其余字符仍按 UTF-16 计数。
        for (int i = 0; i + 1 < m_source.size(); ++i) {
            if (m_source.at(i) == QLatin1Char('\r') && m_source.at(i + 1) == QLatin1Char('\n')) {
                m_collapsedRows.append(i - m_collapsedRows.size());
                ++i;
            }
        }
    }

protected:
    QMimeData *createMimeDataFromSelection() const override
    {
        if (document()->characterCount() - 1 != m_source.size() - m_collapsedRows.size())
            return QTextEdit::createMimeDataFromSelection();
        const auto cursor = textCursor();
        const auto sourceBoundary = [this](int offset) {
            return offset + int(std::lower_bound(m_collapsedRows.cbegin(), m_collapsedRows.cend(), offset)
                - m_collapsedRows.cbegin());
        };
        const int begin = sourceBoundary(cursor.selectionStart());
        auto *mime = new QMimeData;
        // 直接复制源字符串，不让文档片段改写换行或不间断空格。
        mime->setText(m_source.mid(begin, sourceBoundary(cursor.selectionEnd()) - begin));
        return mime;
    }

private:
    const QString m_source;
    QVector<int> m_collapsedRows;
};

class TableCellDelegate : public QStyledItemDelegate {
public:
    explicit TableCellDelegate(QObject *parent) : QStyledItemDelegate(parent) {}
    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        auto visible = option;
        const bool selected = visible.state & QStyle::State_Selected;
        // Keep the actual cell status visible when navigating/selecting a row.
        // A border carries selection independently from the semantic fill.
        visible.state &= ~QStyle::State_Selected;
        QStyledItemDelegate::paint(painter, visible, index);
        if (selected) {
            painter->save();
            painter->setPen(QPen(option.palette.highlight().color(), 2));
            painter->drawRect(option.rect.adjusted(1, 1, -2, -2));
            painter->restore();
        }
    }
};

QString columnName(const Table::Document &document, int column)
{
    return column < 0 ? QObject::tr("Unmapped")
        : QStringLiteral("%1: %2").arg(column + 1).arg(document.headers.value(column));
}
QString roleName(Table::ColumnRole role)
{
    switch (role) {
    case Table::ColumnRole::Compare: return QObject::tr("Compare");
    case Table::ColumnRole::Key: return QObject::tr("Key + compare");
    case Table::ColumnRole::Ignore: return QObject::tr("Ignored");
    case Table::ColumnRole::Display: return QObject::tr("Not compared");
    }
    return {};
}
bool differs(Table::CellStatus status)
{
    return status == Table::CellStatus::Different || status == Table::CellStatus::LeftOnly
        || status == Table::CellStatus::RightOnly;
}
class DelimiterPresetDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

protected:
    void initStyleOption(QStyleOptionViewItem *option, const QModelIndex &index) const override
    {
        QStyledItemDelegate::initStyleOption(option, index);
        option->text = index.data(Qt::AccessibleTextRole).toString();
        option->features |= QStyleOptionViewItem::HasDisplay;
    }
};

void addDelimiterPreset(QComboBox *combo, const QString &caption, const QString &value)
{
    // 只有下拉列表显示说明；编辑框和 Qt 的匹配逻辑都使用分隔符本身。
    combo->addItem(value == QStringLiteral("\t") ? QStringLiteral("\\t") : value, value);
    combo->setItemData(combo->count() - 1, caption, Qt::AccessibleTextRole);
}

// Delimited clipboard records use literal source text, not grid presentation.
// A lone blank field needs quotes so the final empty record can round-trip.
QString tsvField(QString value, bool singleColumn)
{
    if ((singleColumn && value.isEmpty()) || value.contains(QLatin1Char('\t'))
        || value.contains(QLatin1Char('\r')) || value.contains(QLatin1Char('\n'))
        || value.contains(QLatin1Char('"'))) {
        value.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + value + QLatin1Char('"');
    }
    return value;
}

QString delimiterValue(QComboBox *combo)
{
    const QString text = combo->currentText();
    return text == QStringLiteral("\\t") ? QStringLiteral("\t") : text;
}
void setDelimiter(QComboBox *combo, const QString &value)
{
    const int index = combo->findData(value);
    combo->setCurrentIndex(index);
    if (index < 0)
        combo->setEditText(value);
}
}

TableGridModel::TableGridModel(TableCompareSession *session, bool left, QObject *parent)
    : QAbstractTableModel(parent), m_session(session), m_left(left) {}
int TableGridModel::rowCount(const QModelIndex &parent) const { return parent.isValid() ? 0 : m_rows.size(); }
int TableGridModel::columnCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : m_session->comparison().columns.size();
}
int TableGridModel::visibleRow(int row) const
{
    return row >= 0 && row < m_session->comparison().rows.size() ? m_rows.indexOf(row) : -1;
}
int TableGridModel::resultRow(int row) const
{
    const int mapped = m_rows.value(row, -1);
    // The session may publish a smaller result before the view resets its cached rows.
    return mapped >= 0 && mapped < m_session->comparison().rows.size() ? mapped : -1;
}
void TableGridModel::refresh(bool differencesOnly)
{
    QVector<int> rows;
    const auto &result = m_session->comparison();
    for (int i = 0; i < result.rows.size(); ++i)
        if (!differencesOnly || result.rows[i].status != Table::RowStatus::Equal) rows.append(i);
    setRows(rows);
}
void TableGridModel::setRows(const QVector<int> &rows)
{
    beginResetModel();
    m_rows = rows;
    endResetModel();
}
void TableGridModel::setMarkedRows(const QSet<int> &rows)
{
    m_marks = rows;
    if (!m_rows.isEmpty()) emit headerDataChanged(Qt::Vertical, 0, m_rows.size() - 1);
}
QVariant TableGridModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= m_rows.size() || index.column() >= columnCount()) return {};
    const auto &result = m_session->comparison();
    const int mappedRow = resultRow(index.row());
    if (mappedRow < 0) return {};
    const auto &row = result.rows.at(mappedRow);
    const auto &mapping = result.columns[index.column()];
    const auto &document = m_left ? m_session->leftDocument() : m_session->rightDocument();
    const int sourceRow = m_left ? row.left : row.right;
    const int sourceColumn = m_left ? mapping.left : mapping.right;
    const bool present = sourceRow >= 0 && sourceRow < document.rows.size()
        && sourceColumn >= 0 && sourceColumn < document.rows[sourceRow].size();
    const auto status = row.cells.value(index.column(), Table::CellStatus::NotCompared);
    if (role == Qt::DisplayRole) return present ? document.rows[sourceRow][sourceColumn] : QStringLiteral("∅");
    if (role == Qt::EditRole)
        return present ? QVariant(document.rows[sourceRow][sourceColumn]) : QVariant();
    if (role == Qt::ToolTipRole || role == CellMetadataRole) {
        QString text = tr("%1 • %2").arg(Table::rowStatusLabel(row.status), roleName(mapping.role));
        if (row.duplicateKey) text += tr(" • Duplicate key; all occurrences retained");
        if (present) {
            text += tr("\nSource record %1, column %2").arg(sourceRow + 1).arg(sourceColumn + 1);
            if (role == Qt::ToolTipRole)
                text += QLatin1Char('\n') + document.rows[sourceRow][sourceColumn];
        } else {
            text += tr("\nMissing cell (distinct from empty text)");
        }
        return text;
    }
    if (role == Qt::BackgroundRole) {
        if (!present) return QColor(235, 237, 240);
        if (status == Table::CellStatus::Different) return QColor(255, 225, 188);
        if (status == Table::CellStatus::LeftOnly) return QColor(255, 210, 210);
        if (status == Table::CellStatus::RightOnly) return QColor(210, 239, 216);
        if (status == Table::CellStatus::Ignored || status == Table::CellStatus::NotCompared)
            return QColor(242, 242, 242);
        return QColor(255, 255, 255);
    }
    if (role == Qt::ForegroundRole) {
        if (status == Table::CellStatus::Ignored || status == Table::CellStatus::NotCompared || !present)
            return QColor(100, 100, 100);
        return QColor(25, 25, 25);
    }
    return {};
}
QVariant TableGridModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    const auto &result = m_session->comparison();
    if (orientation == Qt::Vertical) {
        if (section < 0 || section >= m_rows.size()) return {};
        const int mappedRow = resultRow(section);
        if (mappedRow < 0) return {};
        const auto &row = result.rows.at(mappedRow);
        const int sourceRow = m_left ? row.left : row.right;
        if (role == Qt::DisplayRole) return (m_marks.contains(mappedRow) ? QStringLiteral("★ ") : QString())
            + QStringLiteral("%1 · %2%3")
            .arg(sourceRow >= 0 ? QString::number(sourceRow + 1) : QStringLiteral("—"),
                 Table::rowStatusLabel(row.status), row.duplicateKey ? QStringLiteral(" ⚠") : QString());
        return {};
    }
    if (section < 0 || section >= result.columns.size()) return {};
    const auto &column = result.columns[section];
    const auto &document = m_left ? m_session->leftDocument() : m_session->rightDocument();
    if (role == Qt::DisplayRole) {
        QString title = columnName(document, m_left ? column.left : column.right)
            + QStringLiteral("\n") + roleName(column.role);
        if (column.numeric) title += tr(" · Numeric");
        else if (column.role == Table::ColumnRole::Compare) {
            if (column.ignoreCase) title += tr(" · Fold case");
            if (column.trimEdges) title += tr(" · Trim");
            if (column.collapseSpaces) title += tr(" · Spaces");
            if (column.normalizeUnicode) title += tr(" · NFC");
        }
        return title;
    }
    if (role == Qt::ToolTipRole) {
        int count = 0;
        for (const auto &row : result.rows) if (differs(row.cells.value(section))) ++count;
        return tr("%1 ↔ %2\n%3; %4 different cells\nAbsolute tolerance %5; relative tolerance %6")
            .arg(columnName(m_session->leftDocument(), column.left), columnName(m_session->rightDocument(), column.right),
                 roleName(column.role)).arg(count).arg(column.absoluteTolerance).arg(column.relativeTolerance);
    }
    return {};
}

TableCompareView::TableCompareView(TableCompareSession *session, QWidget *parent)
    : QWidget(parent), m_session(session)
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    auto *sources = new QGridLayout;
    for (int side = 0; side < 2; ++side) {
        sources->addWidget(new QLabel(side == 0 ? tr("Left") : tr("Right"), this), side, 0);
        m_paths[side] = new QLineEdit(this);
        m_paths[side]->setObjectName(side == 0 ? "leftTablePath" : "rightTablePath");
        m_paths[side]->setPlaceholderText(tr("CSV / TSV / delimited text file"));
        sources->addWidget(m_paths[side], side, 1);
        auto *browse = new QPushButton(tr("Browse…"), this);
        sources->addWidget(browse, side, 2);
        connect(browse, &QPushButton::clicked, this, [this, side] { choosePath(side == 0); });
        connect(m_paths[side], &QLineEdit::returnPressed, this, &TableCompareView::loadPaths);
        m_delimiters[side] = new QComboBox(this);
        m_delimiters[side]->setObjectName(side == 0 ? "leftTableDelimiter" : "rightTableDelimiter");
        m_delimiters[side]->setEditable(true);
        // 回车不应把字面分隔符插入为缺少预设数据的新项。
        m_delimiters[side]->setInsertPolicy(QComboBox::NoInsert);
        m_delimiters[side]->setItemDelegate(new DelimiterPresetDelegate(m_delimiters[side]));
        m_delimiters[side]->lineEdit()->setPlaceholderText(tr("Auto delimiter"));
        addDelimiterPreset(m_delimiters[side], tr("Auto delimiter"), QString());
        addDelimiterPreset(m_delimiters[side], tr("Comma ,"), QStringLiteral(","));
        addDelimiterPreset(m_delimiters[side], tr("Tab \\t"), QStringLiteral("\t"));
        addDelimiterPreset(m_delimiters[side], tr("Semicolon ;"), QStringLiteral(";"));
        addDelimiterPreset(m_delimiters[side], tr("Pipe |"), QStringLiteral("|"));
        m_delimiters[side]->setToolTip(tr("Choose a separator or type a literal custom separator."));
        sources->addWidget(m_delimiters[side], side, 3);
        m_encodings[side] = new QComboBox(this);
        m_encodings[side]->setEditable(true);
        m_encodings[side]->addItems({tr("Auto encoding"), QStringLiteral("UTF-8"), QStringLiteral("UTF-16LE"),
                                   QStringLiteral("UTF-16BE"), QStringLiteral("GB18030"), QStringLiteral("ISO-8859-1")});
        sources->addWidget(m_encodings[side], side, 4);
        m_headers[side] = new QCheckBox(tr("First row is header"), this);
        m_headers[side]->setChecked(true);
        sources->addWidget(m_headers[side], side, 5);
    }
    sources->setColumnStretch(1, 1);
    layout->addLayout(sources);
    auto *actions = new QHBoxLayout;
    auto *compare = new QPushButton(tr("Compare paths"), this);
    auto *format = new QPushButton(tr("Apply formats"), this);
    auto *reload = new QPushButton(tr("Reload"), this);
    auto *columns = new QPushButton(tr("Columns / keys / tolerance…"), this);
    columns->setObjectName("tableColumnRules");
    actions->addWidget(compare);
    actions->addWidget(format);
    actions->addWidget(reload);
    actions->addWidget(columns);
    m_mapping = new QComboBox(this);
    m_mapping->setObjectName("tableMappingMode");
    m_mapping->addItems({tr("Columns: header names"), tr("Columns: positions"), tr("Columns: custom")});
    m_mapping->setToolTip(tr("Automatic mapping uses unique header names when both sides have headers; otherwise it uses column positions."));
    actions->addWidget(m_mapping);
    m_alignment = new QComboBox(this);
    m_alignment->setObjectName("tableAlignment");
    m_alignment->addItems({tr("Rows: content"), tr("Rows: positions"), tr("Rows: keys")});
    actions->addWidget(m_alignment);
    actions->addStretch();
    layout->addLayout(actions);
    connect(compare, &QPushButton::clicked, this, &TableCompareView::loadPaths);
    connect(format, &QPushButton::clicked, this, &TableCompareView::applyFormats);
    connect(reload, &QPushButton::clicked, this, [this] {
        QString error;
        if (!m_session->reload(&error)) showError(error); else showError({});
    });
    connect(columns, &QPushButton::clicked, this, &TableCompareView::editColumns);
    connect(m_alignment, QOverload<int>::of(&QComboBox::activated), this, [this](int value) {
        auto options = m_session->comparisonOptions();
        options.alignment = static_cast<Table::RowAlignment>(value);
        QString error;
        if (!m_session->setComparisonOptions(options, &error)) { showError(error); refresh(); }
        else showError({});
    });
    connect(m_mapping, QOverload<int>::of(&QComboBox::activated), this, [this](int value) {
        if (value == 2) { editColumns(); refresh(); return; }
        auto options = m_session->comparisonOptions();
        options.columnMode = static_cast<Table::ColumnMappingMode>(value);
        options.columns.clear();
        options.alignment = Table::RowAlignment::Content;
        QString error;
        if (!m_session->setComparisonOptions(options, &error)) { showError(error); refresh(); }
        else showError({});
    });
    auto *filters = new QHBoxLayout;
    m_differencesOnly = new QCheckBox(tr("Only difference rows"), this);
    m_differencesOnly->setObjectName("differenceOnly");
    m_differenceColumns = new QCheckBox(tr("Only columns with differences"), this);
    m_differenceColumns->setObjectName("differenceColumnsOnly");
    filters->addWidget(m_differencesOnly);
    filters->addWidget(m_differenceColumns);
    auto *previous = new QPushButton(tr("Previous difference"), this);
    auto *next = new QPushButton(tr("Next difference"), this);
    filters->addWidget(previous);
    filters->addWidget(next);
    m_goToRecord = new QPushButton(tr("Go to record…"), this);
    m_goToRecord->setObjectName(QStringLiteral("tableGoToRecord"));
    m_goToRecord->setToolTip(tr("Go to an original data record number in the active table (excluding the header)."));
    filters->addWidget(m_goToRecord);
    connect(m_goToRecord, &QPushButton::clicked, this, &TableCompareView::promptGoToRecord);
    filters->addStretch();
    layout->addLayout(filters);
    const auto updateNavigation = [this, previous, next] {
        previous->setEnabled(differenceTarget(-1) >= 0);
        next->setEnabled(differenceTarget(1) >= 0);
    };
    connect(this, &TableCompareView::visibleRowsChanged, this, updateNavigation);
    connect(session, &TableCompareSession::currentDifferenceChanged, this, updateNavigation);
    updateNavigation();
    connect(previous, &QPushButton::clicked, session, &TableCompareSession::previousDifference);
    connect(next, &QPushButton::clicked, session, &TableCompareSession::nextDifference);
    connect(m_differencesOnly, &QCheckBox::toggled, this, [this](bool checked) {
        if (checked && m_rowFilter == RowFilter::Same) {
            m_rowFilter = RowFilter::All;
            m_filterActions->actions().first()->setChecked(true);
        }
        refreshGrid();
    });
    connect(m_differenceColumns, &QCheckBox::toggled, this, [this](bool checked) {
        if (checked) m_unmappedOnly->setChecked(false);
        refreshColumns();
    });
    m_error = new QLabel(this);
    m_error->setObjectName("tableError");
    m_error->setTextFormat(Qt::PlainText);
    m_error->setWordWrap(true);
    m_error->setStyleSheet(QStringLiteral("color: #b3261e"));
    m_error->hide();
    layout->addWidget(m_error);
    m_warnings = new QLabel(this);
    m_warnings->setObjectName("tableWarnings");
    m_warnings->setTextFormat(Qt::PlainText);
    m_warnings->setWordWrap(true);
    m_warnings->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(m_warnings);
    auto *splitter = new QSplitter(Qt::Horizontal, this);
    for (int side = 0; side < 2; ++side) {
        m_tables[side] = new QTableView(splitter);
        m_tables[side]->setObjectName(side == 0 ? "leftTable" : "rightTable");
        m_models[side] = new TableGridModel(session, side == 0, m_tables[side]);
        m_tables[side]->setModel(m_models[side]);
        m_tables[side]->setItemDelegate(new TableCellDelegate(m_tables[side]));
        m_tables[side]->setEditTriggers(QAbstractItemView::NoEditTriggers);
        m_tables[side]->setSelectionBehavior(QAbstractItemView::SelectRows);
        m_tables[side]->setWordWrap(false);
        m_tables[side]->horizontalHeader()->setDefaultSectionSize(155);
        m_tables[side]->verticalHeader()->setDefaultSectionSize(26);
        m_tables[side]->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        m_tables[side]->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
        connect(m_tables[side], &QTableView::doubleClicked, this,
                [this, side](const QModelIndex &index) { showCell(side == 0, index); });
        m_tables[side]->installEventFilter(this);
        m_copyCell[side] = new QAction(tr("Copy current cell text"), m_tables[side]);
        m_copyCell[side]->setObjectName("tableCopyCell");
        m_copyCell[side]->setToolTip(tr("Copy the original cell text. Missing cells copy as blank."));
        connect(m_copyCell[side], &QAction::triggered, this, [this, side] { copyCell(side); });
        m_copyRows[side] = new QAction(tr("Copy selected rows (TSV)"), m_tables[side]);
        m_copyRows[side]->setObjectName("tableCopyRows");
        m_copyRows[side]->setShortcuts(QKeySequence::Copy);
        m_copyRows[side]->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        m_copyRows[side]->setToolTip(tr("Copy selected rows and visible columns, with no headers. Missing cells copy as blank."));
        connect(m_copyRows[side], &QAction::triggered, this, [this, side] { copyRows(side); });
        m_tables[side]->addAction(m_copyCell[side]);
        m_tables[side]->addAction(m_copyRows[side]);
        m_tables[side]->setContextMenuPolicy(Qt::ActionsContextMenu);
        connect(m_tables[side]->selectionModel(), &QItemSelectionModel::currentChanged,
                this, [this, side] { updateCopyActions(side); });
        connect(m_tables[side]->selectionModel(), &QItemSelectionModel::selectionChanged,
                this, [this, side] { updateCopyActions(side); });
        connect(m_models[side], &QAbstractItemModel::modelReset,
                this, [this, side] { updateCopyActions(side); });
        updateCopyActions(side);
        const auto selectFromGridEvent = [this, side](const QModelIndex &index) {
            selectFromGrid(side, index);
        };
        connect(m_tables[side]->selectionModel(), &QItemSelectionModel::currentRowChanged,
                this, selectFromGridEvent);
        connect(m_tables[side], &QTableView::clicked, this, selectFromGridEvent);
    }
    for (int side = 0; side < 2; ++side) {
        connect(m_tables[side]->verticalScrollBar(), &QScrollBar::valueChanged,
                m_tables[1 - side]->verticalScrollBar(), &QScrollBar::setValue);
        connect(m_tables[side]->horizontalScrollBar(), &QScrollBar::valueChanged,
                this, [this, side](int value) {
            if (m_linkingHorizontalScroll || !m_linkScroll->isChecked()) return;
            // The originating scrollbar owns its full legal range. A shorter
            // peer may clamp, but its synchronous valueChanged must not feed
            // that clamped value back into the source.
            const QScopedValueRollback<bool> linking(m_linkingHorizontalScroll, true);
            m_tables[1 - side]->horizontalScrollBar()->setValue(value);
        });
    }
    layout->addWidget(splitter, 1);
    actions->insertWidget(actions->count() - 1, reviewButton(splitter));
    m_summary = new QLabel(this);
    m_summary->setObjectName("tableSummary");
    m_summary->setTextFormat(Qt::PlainText);
    m_summary->setWordWrap(true);
    layout->addWidget(m_summary);
    // Keep one line reserved for search feedback, including in a standalone
    // view. Showing a label only on a miss would resize the grid and could
    // move its scroll position even though the search did not select anything.
    m_findStatus = new QLabel(this);
    m_findStatus->setObjectName(QStringLiteral("tableFindStatus"));
    m_findStatus->setTextFormat(Qt::PlainText);
    m_findStatus->setWordWrap(false);
    m_findStatus->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    layout->addWidget(m_findStatus);
    auto *support = new QLabel(tr("Read only: CSV / TSV / literal separators. XLSX, XLS and HTML tables are not supported. Double-click or press Enter for cell details. Copy selected rows as TSV (%1), or right-click to copy a cell. ∅ means missing.").arg(QKeySequence(QKeySequence::Copy).toString(QKeySequence::NativeText)), this);
    support->setWordWrap(true);
    layout->addWidget(support);
    // As in Text Compare, MainWindow owns these command shortcuts when it
    // hosts the session. Standalone grids still offer the same native keys.
    m_findShortcut = new QShortcut(QKeySequence::Find, this);
    m_findNextShortcut = new QShortcut(QKeySequence(Qt::Key_F3), this);
    m_findPreviousShortcut = new QShortcut(QKeySequence(Qt::SHIFT | Qt::Key_F3), this);
    m_goToRecordShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_G), this);
    for (QShortcut *shortcut : {m_findShortcut, m_findNextShortcut, m_findPreviousShortcut, m_goToRecordShortcut}) {
        shortcut->setContext(Qt::WidgetWithChildrenShortcut);
        shortcut->setAutoRepeat(false);
    }
    connect(m_findShortcut, &QShortcut::activated, this, &TableCompareView::promptFind);
    connect(m_goToRecordShortcut, &QShortcut::activated, this, &TableCompareView::promptGoToRecord);
    connect(m_findNextShortcut, &QShortcut::activated, this, [this] { repeatFind(false); });
    connect(m_findPreviousShortcut, &QShortcut::activated, this, [this] { repeatFind(true); });
    connect(session, &TableCompareSession::localShortcutsChanged,
            this, &TableCompareView::refreshFindShortcuts);
    connect(session, &CompareSession::stateChanged, this, &TableCompareView::refreshFindShortcuts);
    const auto updateComparison = [this] {
        // Preserve comparison statistics independently of search status.
        m_summary->setText(m_session->statusText());
        const auto hint = tr("Find visible cells (%1).")
            .arg(QKeySequence(QKeySequence::Find).toString(QKeySequence::NativeText));
        m_findStatus->setText(hint);
        m_findStatus->setToolTip(hint);
        resetReview();
        refresh();
        refreshFindShortcuts();
    };
    connect(session, &TableCompareSession::comparisonChanged, this, updateComparison);
    connect(session, &TableCompareSession::pathsChanged, this, [this] { syncAppliedPaths(); });
    connect(session, &TableCompareSession::currentDifferenceChanged, this, &TableCompareView::selectDifference);
    syncAppliedPaths();
    updateComparison();
}

void TableCompareView::showError(const QString &error)
{
    m_error->setText(error.isEmpty() || m_session->comparison().rows.isEmpty() ? error
        : error + tr(" The previous comparison is still shown."));
    m_error->setVisible(!error.isEmpty());
}
void TableCompareView::refresh()
{
    for (int side = 0; side < 2; ++side) {
        const auto parse = m_session->parseOptions(side == 0);
        setDelimiter(m_delimiters[side], parse.delimiter);
        m_encodings[side]->setCurrentText(parse.encoding.isEmpty() ? tr("Auto encoding") : QString::fromLatin1(parse.encoding));
        m_headers[side]->setChecked(parse.firstRowHeader);
    }
    refreshGrid();
}

void TableCompareView::refreshColumns()
{
    const auto &result = m_session->comparison();
    QVector<bool> differentColumns(result.columns.size(), false);
    for (const auto &row : result.rows)
        for (int column = 0; column < row.cells.size(); ++column)
            if (differs(row.cells[column])) differentColumns[column] = true;
    for (int side = 0; side < 2; ++side) {
        // Column visibility alone does not change the result row mapping.
        // Keep the existing selection (including Ctrl/Shift multi-row ranges).
        const QScopedValueRollback<int> refreshing(m_selectionOrigin, side);
        auto *table = m_tables[side];
        const QModelIndex current = table->currentIndex();
        for (int column = 0; column < result.columns.size(); ++column)
            table->setColumnHidden(column, hideColumn(column, differentColumns[column]));
        if (current.isValid() && table->isColumnHidden(current.column())) {
            const auto *header = table->horizontalHeader();
            for (int visual = 0; visual < header->count(); ++visual) {
                const int column = header->logicalIndex(visual);
                if (column < 0 || table->isColumnHidden(column)) continue;
                // Changing the current cell must not replace the selected rows.
                table->selectionModel()->setCurrentIndex(m_models[side]->index(current.row(), column),
                                                         QItemSelectionModel::NoUpdate);
                break;
            }
            // If every column is hidden, retain the current row/cell for when
            // columns are shown again. Both Copy actions reject hidden cells.
        }
        updateCopyActions(side);
    }
}

void TableCompareView::refreshGrid()
{
    const auto &result = m_session->comparison();
    const auto current = m_tables[m_activeSide]->currentIndex();
    const int anchor = m_models[m_activeSide]->resultRow(current.row());
    const auto rows = reviewRows();
    m_visibleDifferences.clear();
    for (int row : rows) {
        if (result.rows[row].status == Table::RowStatus::Equal) continue;
        const auto it = std::lower_bound(result.differences.cbegin(), result.differences.cend(), row);
        m_visibleDifferences.append(int(it - result.differences.cbegin()));
    }
    for (int side = 0; side < 2; ++side) {
        // Reset/filter-driven current indexes are not user navigation.
        const QScopedValueRollback<int> refreshing(m_selectionOrigin, side);
        m_models[side]->setRows(rows);
    }
    refreshColumns();
    m_alignment->setCurrentIndex(static_cast<int>(m_session->comparisonOptions().alignment));
    m_mapping->setCurrentIndex(static_cast<int>(m_session->comparisonOptions().columnMode));
    QStringList warnings = result.warnings;
    if (m_session->comparisonOptions().columnMode == Table::ColumnMappingMode::AutoName
        && (!m_session->leftDocument().hasHeader || !m_session->rightDocument().hasHeader))
        warnings.append(tr("Automatic mapping uses column positions because a side has no header."));
    warnings.append(m_session->leftDocument().warnings);
    warnings.append(m_session->rightDocument().warnings);
    if (!result.ok()) warnings.prepend(tr("Cannot compare: %1. Adjust the column mapping.").arg(result.error));
    if (m_session->leftDocument().delimiter != m_session->rightDocument().delimiter
        || m_session->leftDocument().encoding != m_session->rightDocument().encoding
        || m_session->leftDocument().hasHeader != m_session->rightDocument().hasHeader)
        warnings.append(tr("The two sides use different parsing formats."));
    QStringList numericRules;
    for (const auto &rule : result.columns)
        if (rule.numeric) numericRules.append(tr("%1: abs %2, rel %3%4")
            .arg(columnName(m_session->leftDocument(), rule.left)).arg(rule.absoluteTolerance)
            .arg(rule.relativeTolerance).arg(rule.compareFormatting ? tr(", compare formatting") : QString()));
    if (!numericRules.isEmpty()) warnings.append(tr("Numeric rules — %1").arg(numericRules.join(QStringLiteral("; "))));
    m_warnings->setText(warnings.join(QStringLiteral("\n")));
    m_warnings->setVisible(!warnings.isEmpty());
    if (!rows.isEmpty() && (m_rowFilter != RowFilter::All || m_rowOrder != RowOrder::Source)) {
        // 只改变审阅顺序时，尽量跟随当前记录和列，避免丢失相等行的选择。
        int column = current.column();
        auto *table = m_tables[m_activeSide];
        if (column < 0 || table->isColumnHidden(column)) {
            const auto *header = table->horizontalHeader();
            for (int visual = 0; visual < header->count(); ++visual) {
                column = header->logicalIndex(visual);
                if (!table->isColumnHidden(column)) break;
            }
        }
        if (column >= 0 && !table->isColumnHidden(column)) moveToCell(qMax(0, rows.indexOf(anchor)), column);
    } else {
        selectDifference(m_session->currentDifference());
    }
    QString summary = m_session->statusText();
    if (m_rowFilter != RowFilter::All || m_rowOrder != RowOrder::Source)
        summary += tr(" • %1 • %2 • %3 visible rows")
            .arg(m_filterActions->checkedAction()->text(), m_sortActions->checkedAction()->text()).arg(rows.size());
    m_summary->setText(summary);
    emit visibleRowsChanged();
}

void TableCompareView::choosePath(bool left)
{
    const QString path = QFileDialog::getOpenFileName(this, tr("Choose delimited table"), m_paths[left ? 0 : 1]->text(),
        tr("Delimited tables (*.csv *.tsv *.tab *.txt);;All files (*)"));
    if (path.isEmpty()) return;
    m_paths[left ? 0 : 1]->setText(path);
    loadPaths();
}
void TableCompareView::loadPaths()
{
    QString error;
    if (!m_session->setPaths(m_paths[0]->text(), m_paths[1]->text(), &error)
        || (m_session->state() != CompareSession::State::Open && !m_session->open(&error))) {
        showError(error);
        return;
    }
    syncAppliedPaths(true);
    showError({});
}

void TableCompareView::syncAppliedPaths(bool explicitSubmit)
{
    const QString applied[] = {m_session->leftPath(), m_session->rightPath()};
    for (int side = 0; side < 2; ++side) {
        // 重新解析同一个文件不覆盖草稿；明确提交后显示实际加载的路径。
        if ((explicitSubmit || m_appliedPaths[side] != applied[side])
            && m_paths[side]->text() != applied[side])
            m_paths[side]->setText(applied[side]);
        m_appliedPaths[side] = applied[side];
    }
}

void TableCompareView::applyFormats()
{
    Table::ParseOptions options[2];
    for (int side = 0; side < 2; ++side) {
        options[side].delimiter = delimiterValue(m_delimiters[side]);
        options[side].encoding = m_encodings[side]->currentText() == tr("Auto encoding") ? QByteArray()
            : m_encodings[side]->currentText().toLatin1();
        options[side].firstRowHeader = m_headers[side]->isChecked();
    }
    QString error;
    if (!m_session->setParseOptions(options[0], options[1], &error)) showError(error);
    else showError({});
}

void TableCompareView::selectFromGrid(int side, const QModelIndex &index)
{
    if (m_selectionOrigin >= 0 || !index.isValid()) return;
    const int resultRow = m_models[side]->resultRow(index.row());
    const int difference = m_session->comparison().differences.indexOf(resultRow);
    if (difference < 0) return;
    auto *other = m_tables[1 - side];
    const auto otherIndex = other->currentIndex();
    const auto otherRows = other->selectionModel()->selectedRows();
    // A click may follow currentRowChanged for the very same navigation.
    // Keep repeated clicks useful if the other grid moved away, but do not
    // publish a second navigation when it is already aligned.
    if (difference == m_session->currentDifference()
        && m_models[1 - side]->resultRow(otherIndex.row()) == resultRow
        && otherRows.size() == 1 && otherRows.first().row() == otherIndex.row())
        return;
    // Preserve the originating grid's mouse/keyboard selection (Shift/Ctrl).
    const QScopedValueRollback<int> origin(m_selectionOrigin, side);
    m_session->selectDifference(difference);
}

void TableCompareView::selectDifference(int index)
{
    const int resultRow = m_session->comparison().differences.value(index, -1);
    if (resultRow < 0) return;
    const int origin = m_selectionOrigin;
    for (int side = 0; side < 2; ++side) {
        if (side == origin) continue;
        const int row = m_models[side]->visibleRow(resultRow);
        if (row < 0) continue;
        auto *table = m_tables[side];
        auto *model = m_models[side];
        int column = table->currentIndex().column();
        // 移动到差异行时保留当前单元格列，避免回车打开同一行的另一列。
        if (column < 0 || column >= model->columnCount() || table->isColumnHidden(column)) {
            column = 0;
            while (column < model->columnCount() && table->isColumnHidden(column)) ++column;
        }
        const auto cell = model->index(row, column);
        if (!cell.isValid()) continue;
        // Selection synchronization also changes the current row; don't feed it
        // back into the session's navigation signal.
        const QScopedValueRollback<int> synchronizing(m_selectionOrigin, side);
        // 选中行也会滚动到当前列，未联动时要恢复另一侧的水平位置。
        const int previousScroll = table->horizontalScrollBar()->value();
        const QScopedValueRollback<bool> linking(m_linkingHorizontalScroll,
                                                  m_linkingHorizontalScroll || origin >= 0);
        table->selectionModel()->setCurrentIndex(cell,
            QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        table->scrollTo(cell);
        if (origin >= 0) {
            const int value = m_linkScroll->isChecked()
                ? m_tables[origin]->horizontalScrollBar()->value() : previousScroll;
            table->horizontalScrollBar()->setValue(value);
        }
    }
}

void TableCompareView::updateCopyActions(int side)
{
    auto *table = m_tables[side];
    const auto current = table->currentIndex();
    m_copyCell[side]->setEnabled(current.isValid() && !table->isRowHidden(current.row())
                                && !table->isColumnHidden(current.column()));
    const auto *header = table->horizontalHeader();
    m_copyRows[side]->setEnabled(table->selectionModel()->hasSelection()
                                 && header->hiddenSectionCount() < header->count());
}

void TableCompareView::copyCell(int side)
{
    auto *table = m_tables[side];
    const auto current = table->currentIndex();
    if (!current.isValid() || table->isRowHidden(current.row()) || table->isColumnHidden(current.column()))
        return;
    // EditRole is the source text even on the read-only grid. Missing cells
    // have an invalid variant and therefore copy as an empty string, not ∅.
    QApplication::clipboard()->setText(current.data(Qt::EditRole).toString());
}

void TableCompareView::copyRows(int side)
{
    auto *table = m_tables[side];
    const auto *header = table->horizontalHeader();
    QVector<int> columns;
    for (int visual = 0; visual < header->count(); ++visual) {
        const int logical = header->logicalIndex(visual);
        if (logical >= 0 && !table->isColumnHidden(logical)) columns.append(logical);
    }
    if (columns.isEmpty()) return;

    auto rows = table->selectionModel()->selectedRows();
    std::sort(rows.begin(), rows.end(), [](const QModelIndex &a, const QModelIndex &b) {
        return a.row() < b.row();
    });
    QString output;
    bool copied = false;
    for (const auto &row : rows) {
        if (!row.isValid() || table->isRowHidden(row.row())) continue;
        if (copied) output += QLatin1Char('\n');
        copied = true;
        for (int i = 0; i < columns.size(); ++i) {
            if (i) output += QLatin1Char('\t');
            const auto cell = table->model()->index(row.row(), columns.at(i));
            output += tsvField(cell.data(Qt::EditRole).toString(), columns.size() == 1);
        }
    }
    if (copied) QApplication::clipboard()->setText(output);
}

bool TableCompareView::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::FocusIn) {
        for (int side = 0; side < 2; ++side) {
            if (watched == m_tables[side]) m_activeSide = side;
        }
    }
    // Own the standard Copy keystroke only while a grid has focus. In
    // particular, Qt's default QAbstractItemView Copy copies just the current
    // display cell, even when multiple whole rows are selected.
    if (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress) {
        const auto *key = static_cast<QKeyEvent *>(event);
        if (key->matches(QKeySequence::Copy)) {
            for (int side = 0; side < 2; ++side) {
                if (watched != m_tables[side]) continue;
                if (event->type() == QEvent::KeyPress && !key->isAutoRepeat()) copyRows(side);
                event->accept();
                return true;
            }
        }
    }
    if (event->type() == QEvent::KeyPress) {
        const auto *key = static_cast<QKeyEvent *>(event);
        if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter)
            && !(key->modifiers() & ~Qt::KeypadModifier)) {
            for (int side = 0; side < 2; ++side) {
                if (watched != m_tables[side])
                    continue;
                const auto cell = m_tables[side]->currentIndex();
                // 仅在表格内处理回车，路径编辑框仍使用自己的回车功能。
                if (!key->isAutoRepeat() && cell.isValid() && !m_tables[side]->isColumnHidden(cell.column()))
                    showCell(side == 0, cell);
                return true;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

void TableCompareView::refreshFindShortcuts()
{
    const bool enabled = m_session->usesLocalShortcuts() && m_session->canFindCells();
    m_findShortcut->setEnabled(enabled);
    m_findNextShortcut->setEnabled(enabled && hasSearchText());
    m_findPreviousShortcut->setEnabled(enabled && hasSearchText());
    const bool canGo = m_session->canGoToRecord();
    m_goToRecord->setEnabled(canGo);
    m_goToRecordShortcut->setEnabled(canGo && m_session->usesLocalShortcuts());
}

void TableCompareView::promptFind()
{
    if (!m_session->canFindCells()) return;
    // Capture the grid before the modal takes focus; toolbar and Ribbon
    // invocations use the last grid that the user actually focused.
    const int side = m_activeSide;
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("tableFindDialog"));
    dialog.setWindowTitle(tr("Find table cell"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *label = new QLabel(tr("Find in visible cells of the %1 table:")
        .arg(side == 0 ? tr("left") : tr("right")), &dialog);
    auto *input = new QLineEdit(&dialog);
    input->setObjectName(QStringLiteral("tableFindInput"));
    input->setText(m_searchText);
    label->setBuddy(input);
    layout->addWidget(label);
    layout->addWidget(input);
    auto *match = new QCheckBox(tr("Match case"), &dialog);
    match->setObjectName(QStringLiteral("tableFindMatchCase"));
    match->setChecked(m_searchCaseSensitive);
    match->setToolTip(tr("Distinguish uppercase and lowercase letters in cell text."));
    layout->addWidget(match);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setDefault(true);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    input->setFocus(Qt::OtherFocusReason);
    input->selectAll();
    if (dialog.exec() != QDialog::Accepted || input->text().isEmpty()
        || !m_session->canFindCells()) return;
    const bool firstQuery = !hasSearchText();
    m_searchText = input->text();
    m_searchCaseSensitive = match->isChecked();
    if (firstQuery) {
        refreshFindShortcuts();
        emit searchAvailabilityChanged();
    }
    findVisibleCell(side, false, false);
}

void TableCompareView::promptGoToRecord()
{
    if (!m_session->canGoToRecord()) return;
    // The report's one-based data record number belongs to the active source,
    // not an aligned display row, physical line, or header in the input file.
    const int side = m_activeSide;
    const auto sideName = side == 0 ? tr("left") : tr("right");
    const int count = (side == 0 ? m_session->leftDocument() : m_session->rightDocument()).rows.size();
    if (!count) {
        setFindStatus(tr("No source records in the %1 table.").arg(sideName));
        return;
    }
    auto *table = m_tables[side];
    auto *model = m_models[side];
    const int aligned = model->resultRow(table->currentIndex().row());
    int initial = 1;
    if (aligned >= 0) {
        const auto &row = m_session->comparison().rows.at(aligned);
        const int source = side == 0 ? row.left : row.right;
        if (source >= 0 && source < count) initial = source + 1;
    }

    const QPointer<TableCompareView> owner(this);
    const QPointer<TableCompareSession> original(m_session);
    bool comparisonChanged = false;
    QObject observation;
    const auto invalidate = [&comparisonChanged] { comparisonChanged = true; };
    connect(m_session, &TableCompareSession::comparisonChanged, &observation, invalidate);
    connect(m_session, &TableCompareSession::pathsChanged, &observation, invalidate);
    connect(m_session, &CompareSession::stateChanged, &observation, invalidate);
    const QPointer<QInputDialog> dialog = new QInputDialog(this);
    dialog->setObjectName(QStringLiteral("tableGoToRecordDialog"));
    dialog->setWindowTitle(tr("Go to table source record"));
    dialog->setLabelText(tr("Source record number in the %1 table (excluding the header):").arg(sideName));
    dialog->setInputMode(QInputDialog::IntInput);
    dialog->setIntRange(1, count);
    dialog->setIntValue(initial);
    const int answer = dialog->exec();
    if (!owner || !dialog) return;
    const int record = dialog->intValue();
    delete dialog.data();
    if (!owner || !original || answer != QDialog::Accepted || !isVisible()) return;
    if (comparisonChanged || !m_session->canGoToRecord()) {
        setFindStatus(tr("The applied table comparison changed. Choose the source record again."));
        return;
    }
    if (record < 1 || record > count) {
        setFindStatus(tr("Source record %1 is outside the %2 table.").arg(record).arg(sideName));
        return;
    }

    int resultRow = -1;
    const auto &rows = m_session->comparison().rows;
    for (int row = 0; row < rows.size(); ++row) {
        if ((side == 0 ? rows.at(row).left : rows.at(row).right) == record - 1) {
            resultRow = row;
            break;
        }
    }
    if (resultRow < 0) {
        setFindStatus(tr("Source record %1 is not present in the applied %2 table.")
                      .arg(record).arg(sideName));
        return;
    }
    const int visibleRow = model->visibleRow(resultRow);
    if (visibleRow < 0 || table->isRowHidden(visibleRow)) {
        setFindStatus(tr("Source record %1 is hidden by the current display filters in the %2 table.")
                      .arg(record).arg(sideName));
        return;
    }
    // Preserve the current visible column, otherwise select the first
    // visible column in the user's visual order, without changing filters.
    int column = table->currentIndex().column();
    if (column < 0 || column >= model->columnCount() || table->isColumnHidden(column)) {
        column = -1;
        const auto *header = table->horizontalHeader();
        for (int visual = 0; visual < header->count(); ++visual) {
            const int logical = header->logicalIndex(visual);
            if (logical >= 0 && !table->isColumnHidden(logical)) {
                column = logical;
                break;
            }
        }
    }
    const auto cell = model->index(visibleRow, column);
    if (!cell.isValid()) {
        setFindStatus(tr("No visible columns in the %1 table. Show columns to go to source record %2.")
                      .arg(sideName).arg(record));
        return;
    }

    const bool sameRow = table->currentIndex().row() == visibleRow;
    table->selectionModel()->setCurrentIndex(cell,
        QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    table->scrollTo(cell, QAbstractItemView::EnsureVisible);
    if (sameRow) selectFromGrid(side, cell);
    table->setFocus();
    setFindStatus(tr("Moved to source record %1 in the %2 table.").arg(record).arg(sideName));
}

void TableCompareView::repeatFind(bool backward)
{
    if (!hasSearchText() || !m_session->canFindCells()) return;
    findVisibleCell(m_activeSide, backward, true);
}

void TableCompareView::setFindStatus(const QString &message)
{
    m_findStatus->setText(message);
    m_findStatus->setToolTip(message);
    m_session->setStatusText(message);
}

void TableCompareView::findVisibleCell(int side, bool backward, bool repeat)
{
    auto *table = m_tables[side];
    auto *model = m_models[side];
    const auto *horizontal = table->horizontalHeader();
    const auto *vertical = table->verticalHeader();
    QVector<int> columns;
    for (int visual = 0; visual < horizontal->count(); ++visual) {
        const int logical = horizontal->logicalIndex(visual);
        if (logical >= 0 && !table->isColumnHidden(logical)) columns.append(logical);
    }
    const auto sideName = side == 0 ? tr("left") : tr("right");
    const qint64 total = qint64(vertical->count()) * columns.size();
    if (!total) {
        setFindStatus(tr("No visible cells to search in the %1 table.").arg(sideName));
        return;
    }
    // Search the visual grid in row-major order, without allocating a list
    // of hits. Use only present source text, never the display-only marker ∅.
    const auto origin = table->currentIndex();
    const int originRow = origin.isValid() ? vertical->visualIndex(origin.row()) : -1;
    const int originColumn = origin.isValid() ? columns.indexOf(origin.column()) : -1;
    const bool visibleOrigin = originRow >= 0 && originColumn >= 0
        && !table->isRowHidden(origin.row());
    const int step = backward ? -1 : 1;
    qint64 position = visibleOrigin
        ? qint64(originRow) * columns.size() + originColumn
        : (backward ? total - 1 : 0);
    if (repeat && visibleOrigin) position += step;
    bool wrapped = false;
    const auto sensitivity = m_searchCaseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    for (qint64 visited = 0; visited < total; ++visited, position += step) {
        if (position < 0 || position >= total) {
            position = backward ? total - 1 : 0;
            wrapped = true;
        }
        const int row = vertical->logicalIndex(int(position / columns.size()));
        if (row < 0 || table->isRowHidden(row)) continue;
        const auto cell = model->index(row, columns.at(int(position % columns.size())));
        const auto raw = cell.data(Qt::EditRole);
        if (!raw.isValid() || !raw.toString().contains(m_searchText, sensitivity))
            continue;
        // Use the same row-selection convention as ordinary grid navigation.
        // Only a found cell changes the current index. A same-row hit cannot
        // emit currentRowChanged, so use the existing explicit-click logic
        // to realign a peer that may have moved since this row was selected.
        const bool sameRow = table->currentIndex().row() == cell.row();
        table->selectionModel()->setCurrentIndex(cell,
            QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        table->scrollTo(cell, QAbstractItemView::EnsureVisible);
        if (sameRow) selectFromGrid(side, cell);
        table->setFocus();
        if (wrapped) {
            setFindStatus(tr("Search wrapped to the %1 of the visible cells in the %2 table.")
                .arg(backward ? tr("end") : tr("start"), sideName));
        } else {
            setFindStatus(tr("Found text in the visible cells of the %1 table.").arg(sideName));
        }
        return;
    }
    setFindStatus(tr("Text not found in the visible cells of the %1 table.").arg(sideName));
}

void TableCompareView::showCell(bool left, const QModelIndex &index)
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Cell details — read only"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *model = m_models[left ? 0 : 1];
    // 元信息单独显示，用户全选复制时只取得单元格文本。
    auto *metadata = new QLabel(&dialog);
    metadata->setTextFormat(Qt::PlainText);
    metadata->setWordWrap(true);
    metadata->setText(model->data(index, TableGridModel::CellMetadataRole).toString());
    layout->addWidget(metadata);
    auto *text = new CellDetailTextEdit(model->data(index, Qt::EditRole).toString(), &dialog);
    layout->addWidget(text);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.resize(640, 360);
    dialog.exec();
}

void TableCompareView::editColumns()
{
    const int leftColumns = m_session->leftDocument().columnCount();
    const int rightColumns = m_session->rightDocument().columnCount();
    if (leftColumns > 256) {
        showError(tr("The column-rule editor supports up to 256 left columns. Use automatic or position mapping for this wider table."));
        return;
    }
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Column mapping and comparison rules"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *explanation = new QLabel(tr("Map each left column to at most one right column. Unmapped columns remain visible as not compared. Key values match exactly; duplicate keys retain all rows. Numeric tolerance uses max(absolute, relative × maximum magnitude). Numbers use a decimal point; invalid numeric text is compared exactly."), &dialog);
    explanation->setWordWrap(true);
    layout->addWidget(explanation);
    auto *rightNames = new QStandardItemModel(&dialog);
    auto *unmapped = new QStandardItem(tr("Unmapped"));
    unmapped->setData(-1, Qt::UserRole);
    rightNames->appendRow(unmapped);
    for (int column = 0; column < rightColumns; ++column) {
        auto *item = new QStandardItem(columnName(m_session->rightDocument(), column));
        item->setData(column, Qt::UserRole);
        rightNames->appendRow(item);
    }
    auto *grid = new QTableWidget(leftColumns, 11, &dialog);
    grid->setHorizontalHeaderLabels({tr("Left column"), tr("Right column"), tr("Role"), tr("Type"),
                                     tr("Absolute tolerance"), tr("Relative tolerance"), tr("Compare format"),
                                     tr("Ignore case"), tr("Trim edges"), tr("Collapse spaces"), tr("Unicode NFC")});
    for (int row = 0; row < grid->rowCount(); ++row) {
        Table::ColumnRule rule;
        rule.left = row;
        for (const auto &current : m_session->comparison().columns) if (current.left == row) { rule = current; break; }
        auto *name = new QTableWidgetItem(columnName(m_session->leftDocument(), row));
        name->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        grid->setItem(row, 0, name);
        auto *right = new QComboBox(grid);
        right->setModel(rightNames);
        right->setCurrentIndex(qMax(0, right->findData(rule.right)));
        grid->setCellWidget(row, 1, right);
        auto *role = new QComboBox(grid);
        role->addItems({tr("Compare"), tr("Key + compare"), tr("Ignore"), tr("Display only")});
        role->setCurrentIndex(static_cast<int>(rule.role));
        grid->setCellWidget(row, 2, role);
        auto *type = new QComboBox(grid);
        type->addItems({tr("Text"), tr("Numeric")});
        type->setCurrentIndex(rule.numeric ? 1 : 0);
        grid->setCellWidget(row, 3, type);
        for (int column = 4; column <= 5; ++column) {
            auto *tolerance = new QLineEdit(grid);
            auto *validator = new QDoubleValidator(0, std::numeric_limits<double>::max(), 17, tolerance);
            validator->setNotation(QDoubleValidator::ScientificNotation);
            validator->setLocale(QLocale::c());
            tolerance->setValidator(validator);
            tolerance->setText(QString::number(column == 4 ? rule.absoluteTolerance : rule.relativeTolerance, 'g', 17));
            tolerance->setPlaceholderText(QStringLiteral("0 or 1e-9"));
            grid->setCellWidget(row, column, tolerance);
        }
        auto *format = new QCheckBox(grid);
        format->setChecked(rule.compareFormatting);
        grid->setCellWidget(row, 6, format);
        auto *ignoreCase = new QCheckBox(grid);
        auto *trim = new QCheckBox(grid);
        auto *spaces = new QCheckBox(grid);
        auto *unicode = new QCheckBox(grid);
        ignoreCase->setChecked(rule.ignoreCase);
        trim->setChecked(rule.trimEdges);
        spaces->setChecked(rule.collapseSpaces);
        unicode->setChecked(rule.normalizeUnicode);
        grid->setCellWidget(row, 7, ignoreCase);
        grid->setCellWidget(row, 8, trim);
        grid->setCellWidget(row, 9, spaces);
        grid->setCellWidget(row, 10, unicode);
        const auto enableTextRules = [=] {
            const bool enabled = role->currentIndex() == int(Table::ColumnRole::Compare)
                && type->currentIndex() == 0 && right->currentData().toInt() >= 0;
            ignoreCase->setEnabled(enabled);
            trim->setEnabled(enabled);
            spaces->setEnabled(enabled);
            unicode->setEnabled(enabled);
        };
        connect(role, QOverload<int>::of(&QComboBox::currentIndexChanged), grid, enableTextRules);
        connect(type, QOverload<int>::of(&QComboBox::currentIndexChanged), grid, enableTextRules);
        connect(right, QOverload<int>::of(&QComboBox::currentIndexChanged), grid, enableTextRules);
        enableTextRules();
    }
    grid->resizeColumnsToContents();
    layout->addWidget(grid);
    auto *keyRows = new QCheckBox(tr("Align rows using the selected key columns"), &dialog);
    keyRows->setChecked(m_session->comparisonOptions().alignment == Table::RowAlignment::Key);
    layout->addWidget(keyRows);
    auto *similarityRow = new QHBoxLayout;
    similarityRow->addWidget(new QLabel(tr("Content matching minimum similarity (0–1)"), &dialog));
    auto *similarity = new QDoubleSpinBox(&dialog);
    similarity->setRange(0, 1);
    similarity->setDecimals(8);
    similarity->setSingleStep(0.05);
    similarity->setValue(m_session->comparisonOptions().minimumSimilarity);
    similarityRow->addWidget(similarity);
    similarityRow->addStretch();
    layout->addLayout(similarityRow);
    auto *error = new QLabel(&dialog);
    error->setTextFormat(Qt::PlainText);
    error->setWordWrap(true);
    error->setStyleSheet(QStringLiteral("color: #b3261e"));
    layout->addWidget(error);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [this, &dialog, grid, keyRows, similarity, error] {
        auto options = m_session->comparisonOptions();
        options.columnMode = Table::ColumnMappingMode::Explicit;
        if (keyRows->isChecked()) options.alignment = Table::RowAlignment::Key;
        else if (options.alignment == Table::RowAlignment::Key) options.alignment = Table::RowAlignment::Content;
        // 打开再确认对话框不应降低已保存阈值的精度。
        if (QString::number(options.minimumSimilarity, 'f', similarity->decimals()).toDouble() != similarity->value())
            options.minimumSimilarity = similarity->value();
        options.columns.clear();
        for (int row = 0; row < grid->rowCount(); ++row) {
            Table::ColumnRule rule;
            rule.left = row;
            rule.right = qobject_cast<QComboBox *>(grid->cellWidget(row, 1))->currentData().toInt();
            rule.role = static_cast<Table::ColumnRole>(qobject_cast<QComboBox *>(grid->cellWidget(row, 2))->currentIndex());
            if (rule.right < 0) rule.role = Table::ColumnRole::Display;
            rule.numeric = qobject_cast<QComboBox *>(grid->cellWidget(row, 3))->currentIndex() == 1;
            bool absoluteOk = false, relativeOk = false;
            rule.absoluteTolerance = qobject_cast<QLineEdit *>(grid->cellWidget(row, 4))->text().toDouble(&absoluteOk);
            rule.relativeTolerance = qobject_cast<QLineEdit *>(grid->cellWidget(row, 5))->text().toDouble(&relativeOk);
            if (!absoluteOk || !relativeOk || !std::isfinite(rule.absoluteTolerance)
                || !std::isfinite(rule.relativeTolerance) || rule.absoluteTolerance < 0 || rule.relativeTolerance < 0) {
                error->setText(tr("Column %1: tolerances must be finite, nonnegative numbers.").arg(row + 1));
                return;
            }
            rule.compareFormatting = qobject_cast<QCheckBox *>(grid->cellWidget(row, 6))->isChecked();
            rule.ignoreCase = qobject_cast<QCheckBox *>(grid->cellWidget(row, 7))->isChecked();
            rule.trimEdges = qobject_cast<QCheckBox *>(grid->cellWidget(row, 8))->isChecked();
            rule.collapseSpaces = qobject_cast<QCheckBox *>(grid->cellWidget(row, 9))->isChecked();
            rule.normalizeUnicode = qobject_cast<QCheckBox *>(grid->cellWidget(row, 10))->isChecked();
            options.columns.append(rule);
        }
        QString reason;
        if (!m_session->setComparisonOptions(options, &reason)) { error->setText(reason); return; }
        showError({});
        dialog.accept();
    });
    dialog.resize(1040, 460);
    dialog.exec();
}

}
