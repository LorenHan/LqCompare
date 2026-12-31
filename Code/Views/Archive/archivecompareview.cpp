#include "archivecompareview.h"

#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QFileDialog>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSet>
#include <QSortFilterProxyModel>
#include <QTableView>
#include <QVBoxLayout>

namespace LqCompare {
namespace {
enum Review {
    All = 0, AddedFile = 1, RemovedFile = 2, SizeOrCrc = 4, OtherMetadata = 8,
    TypeConflict = 16, EmptyFile = 32, EmptyDirectory = 64
};

// 父目录可能由 ZIP 读取器补全。只按实际后代判断是否为空。
QSet<QString> populatedDirectories(const Archive::Directory &directory)
{
    QSet<QString> parents;
    for (const auto &entry : directory.entries) {
        const int slash = entry.path.lastIndexOf('/');
        if (slash >= 0) parents.insert(entry.path.left(slash));
    }
    return parents;
}

int reviewFlags(const Archive::Comparison &comparison, const Archive::Row &row,
                const QSet<QString> &leftParents, const QSet<QString> &rightParents)
{
    const auto *left = row.leftIndex < 0 ? nullptr : &comparison.left.entries.at(row.leftIndex);
    const auto *right = row.rightIndex < 0 ? nullptr : &comparison.right.entries.at(row.rightIndex);
    int flags = All;
    switch (row.difference) {
    case Archive::Difference::LeftOnly: if (left && !left->directory) flags = RemovedFile; break;
    case Archive::Difference::RightOnly: if (right && !right->directory) flags = AddedFile; break;
    case Archive::Difference::SizeDifferent:
    case Archive::Difference::CrcDifferent: flags = SizeOrCrc; break;
    case Archive::Difference::MetadataDifferent: flags = OtherMetadata; break;
    case Archive::Difference::TypeMismatch: flags = TypeConflict; break;
    case Archive::Difference::MatchingMetadata: break;
    }
    if ((left && !left->directory && !left->uncompressedSize)
        || (right && !right->directory && !right->uncompressedSize)) flags |= EmptyFile;
    if ((left && left->directory && !leftParents.contains(row.path))
        || (right && right->directory && !rightParents.contains(row.path))) flags |= EmptyDirectory;
    return flags;
}

class ArchiveFilterModel final : public QSortFilterProxyModel
{
public:
    explicit ArchiveFilterModel(QObject *parent) : QSortFilterProxyModel(parent) {}
    void setSearch(const QString &search)
    {
        m_search = search.normalized(QString::NormalizationForm_C).replace('\\', '/');
        invalidateFilter();
    }
    void setMatchCase(bool enabled)
    {
        m_sensitivity = enabled ? Qt::CaseSensitive : Qt::CaseInsensitive;
        invalidateFilter();
    }
    void setReview(int review) { m_review = review; invalidateFilter(); }
    void setDifferencesOnly(bool value) { m_differencesOnly = value; invalidateFilter(); }

protected:
    bool filterAcceptsRow(int row, const QModelIndex &parent) const override
    {
        const auto index = sourceModel()->index(row, ArchiveEntryModel::Path, parent);
        if (m_differencesOnly && index.data(ArchiveEntryModel::DifferenceRole).toInt()
            == static_cast<int>(Archive::Difference::MatchingMetadata)) return false;
        if (m_review && !(index.data(ArchiveEntryModel::ReviewRole).toInt() & m_review)) return false;
        return m_search.isEmpty() || index.data().toString().contains(m_search, m_sensitivity);
    }

private:
    QString m_search;
    Qt::CaseSensitivity m_sensitivity = Qt::CaseInsensitive;
    int m_review = All;
    bool m_differencesOnly = false;
};

QString methodName(quint16 method)
{
    if (method == 0) return QObject::tr("存储 (0)");
    if (method == 8) return QObject::tr("Deflate (8)");
    return QObject::tr("未知 (%1)").arg(method);
}
}

ArchiveEntryModel::ArchiveEntryModel(QObject *parent) : QAbstractTableModel(parent) {}

int ArchiveEntryModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : m_comparison.rows.size();
}

int ArchiveEntryModel::columnCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : ColumnCount;
}

QVariant ArchiveEntryModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= m_comparison.rows.size()
        || index.column() < 0 || index.column() >= ColumnCount) return {};
    const auto &row = m_comparison.rows.at(index.row());
    if (role == DifferenceRole) return static_cast<int>(row.difference);
    if (role == EvidenceRole) return row.evidence;
    if (role == ReviewRole) return m_review.at(index.row());
    if (role == Qt::BackgroundRole && row.leftIndex >= 0 && row.rightIndex >= 0
        && row.difference != Archive::Difference::MatchingMetadata) {
        const auto &a = m_comparison.left.entries.at(row.leftIndex);
        const auto &b = m_comparison.right.entries.at(row.rightIndex);
        bool changed = false;
        if (a.directory != b.directory) {
            changed = index.column() == LeftKind || index.column() == RightKind;
        } else {
            switch (index.column()) {
            case LeftSize: case RightSize: changed = a.uncompressedSize != b.uncompressedSize; break;
            case LeftPackedSize: case RightPackedSize: changed = a.compressedSize != b.compressedSize; break;
            case LeftCrc: case RightCrc: changed = a.crc32 != b.crc32; break;
            case LeftModified: case RightModified: changed = a.modified != b.modified; break;
            case LeftMethod: case RightMethod: changed = a.method != b.method; break;
            default: break;
            }
        }
        if (changed) return index.column() % 2 ? QColor(60, 190, 115, 90) : QColor(236, 95, 74, 90);
    }
    if (role == Qt::ToolTipRole) return row.path + QStringLiteral("\n") + row.evidence
                                      + QStringLiteral("\n") + Archive::metadataNotice();
    if (role == Qt::ForegroundRole && index.column() == Status) {
        switch (row.difference) {
        case Archive::Difference::MatchingMetadata: return QColor(90, 90, 90);
        case Archive::Difference::LeftOnly: return QColor(35, 96, 163);
        case Archive::Difference::RightOnly: return QColor(133, 74, 152);
        default: return QColor(157, 73, 20);
        }
    }
    if (role == Qt::TextAlignmentRole && index.column() >= LeftSize && index.column() <= RightCrc)
        return int(Qt::AlignRight | Qt::AlignVCenter);
    if (role != Qt::DisplayRole && role != SortRole) return {};
    if (index.column() == Path) return row.path;
    if (index.column() == Status) return Archive::differenceLabel(row.difference);

    const bool leftSide = index.column() % 2 == 0;
    const int entryIndex = leftSide ? row.leftIndex : row.rightIndex;
    const auto &entries = leftSide ? m_comparison.left.entries : m_comparison.right.entries;
    if (entryIndex < 0 || entryIndex >= entries.size())
        return role == SortRole ? QVariant() : QVariant(QStringLiteral("—"));
    const auto &entry = entries.at(entryIndex);
    switch (index.column()) {
    case LeftSize: case RightSize:
        if (entry.directory) return role == SortRole ? QVariant() : QVariant(QStringLiteral("—"));
        return role == SortRole ? QVariant::fromValue(entry.uncompressedSize)
                                : QVariant(QString::number(entry.uncompressedSize));
    case LeftPackedSize: case RightPackedSize:
        if (entry.directory) return role == SortRole ? QVariant() : QVariant(QStringLiteral("—"));
        return role == SortRole ? QVariant::fromValue(entry.compressedSize)
                                : QVariant(QString::number(entry.compressedSize));
    case LeftCrc: case RightCrc:
        if (entry.directory) return role == SortRole ? QVariant() : QVariant(QStringLiteral("—"));
        return role == SortRole ? QVariant(entry.crc32)
            : QVariant(QStringLiteral("%1").arg(entry.crc32, 8, 16, QLatin1Char('0')).toUpper());
    case LeftModified: case RightModified:
        if (!entry.modified.isValid()) return role == SortRole ? QVariant() : QVariant(QStringLiteral("—"));
        return role == SortRole ? QVariant(entry.modified)
            : QVariant(entry.modified.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));
    case LeftKind: case RightKind:
        return entry.directory ? (entry.implicitDirectory ? tr("目录（推导）") : tr("目录")) : tr("文件");
    case LeftMethod: case RightMethod:
        return entry.directory ? QStringLiteral("—") : methodName(entry.method);
    default: return {};
    }
}

QVariant ArchiveEntryModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (role != Qt::DisplayRole && role != Qt::ToolTipRole) return {};
    if (orientation == Qt::Vertical) return section + 1;
    const QStringList labels = {tr("归档内路径"), tr("结构 / 元数据状态"),
        tr("左 原始字节"), tr("右 原始字节"), tr("左 压缩字节"), tr("右 压缩字节"),
        tr("左 CRC-32 声明值"), tr("右 CRC-32 声明值"), tr("左 DOS 修改时间（无时区）"),
        tr("右 DOS 修改时间（无时区）"), tr("左 类型"), tr("右 类型"), tr("左 算法"), tr("右 算法")};
    return section >= 0 && section < labels.size() ? QVariant(labels.at(section)) : QVariant();
}

void ArchiveEntryModel::setComparison(const Archive::Comparison &comparison)
{
    beginResetModel();
    m_comparison = comparison;
    const auto leftParents = populatedDirectories(comparison.left);
    const auto rightParents = populatedDirectories(comparison.right);
    m_review.clear();
    m_review.reserve(comparison.rows.size());
    for (const auto &row : comparison.rows)
        m_review.append(reviewFlags(comparison, row, leftParents, rightParents));
    endResetModel();
}

bool ArchiveEntryModel::sameSources(const Archive::Comparison &comparison) const
{
    return !comparison.left.sourcePath.isEmpty() && !comparison.right.sourcePath.isEmpty()
        && m_comparison.left.sourcePath == comparison.left.sourcePath
        && m_comparison.right.sourcePath == comparison.right.sourcePath;
}

ArchiveCompareView::ArchiveCompareView(QWidget *parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("archiveCompareView"));
    auto *layout = new QVBoxLayout(this);
    const auto addPath = [this, layout](const QString &label, const QString &name) {
        auto *row = new QHBoxLayout;
        auto *edit = new QLineEdit(this);
        edit->setObjectName(name);
        edit->setPlaceholderText(tr("选择 ZIP / JAR 文件"));
        auto *browse = new QPushButton(tr("浏览…"), this);
        browse->setObjectName(name + QStringLiteral("Browse"));
        row->addWidget(new QLabel(label, this));
        row->addWidget(edit, 1);
        row->addWidget(browse);
        layout->addLayout(row);
        connect(browse, &QPushButton::clicked, this, [this, edit] {
            const QString file = QFileDialog::getOpenFileName(this, tr("选择归档"), edit->text(),
                tr("ZIP / JAR 归档 (*.zip *.jar);;所有文件 (*)"));
            if (!file.isEmpty()) edit->setText(file);
        });
        return edit;
    };
    m_left = addPath(tr("左侧"), QStringLiteral("archiveLeftPath"));
    m_right = addPath(tr("右侧"), QStringLiteral("archiveRightPath"));

    auto *actions = new QHBoxLayout;
    auto *compare = new QPushButton(tr("比较 ZIP"), this);
    compare->setObjectName(QStringLiteral("archiveCompare"));
    m_reload = new QPushButton(tr("重新读取"), this);
    m_reload->setObjectName(QStringLiteral("archiveReload"));
    m_previous = new QPushButton(tr("上一差异"), this);
    m_previous->setObjectName(QStringLiteral("archivePreviousDifference"));
    m_next = new QPushButton(tr("下一差异"), this);
    m_next->setObjectName(QStringLiteral("archiveNextDifference"));
    m_search = new QLineEdit(this);
    m_search->setObjectName(QStringLiteral("archiveSearch"));
    m_search->setPlaceholderText(tr("Filter member paths"));
    m_search->setClearButtonEnabled(true);
    m_differencesOnly = new QCheckBox(tr("Differences only"), this);
    m_differencesOnly->setObjectName(QStringLiteral("archiveDifferencesOnly"));
    actions->addWidget(compare);
    actions->addWidget(m_reload);
    actions->addWidget(m_previous);
    actions->addWidget(m_next);
    actions->addStretch();
    layout->addLayout(actions);

    auto *filters = new QHBoxLayout;
    auto *review = new QComboBox(this);
    review->setObjectName("archiveReview");
    review->addItem(tr("All entries"), All);
    review->addItem(tr("Size or CRC changes"), SizeOrCrc);
    review->addItem(tr("Added files"), AddedFile);
    review->addItem(tr("Removed files"), RemovedFile);
    review->addItem(tr("Other metadata changes"), OtherMetadata);
    review->addItem(tr("Type conflicts"), TypeConflict);
    review->addItem(tr("Empty files"), EmptyFile);
    review->addItem(tr("Empty directories"), EmptyDirectory);
    auto *matchCase = new QCheckBox(tr("Match case"), this);
    matchCase->setObjectName("archiveMatchCase");
    filters->addWidget(review);
    filters->addWidget(m_search, 1);
    filters->addWidget(matchCase);
    filters->addWidget(m_differencesOnly);
    layout->addLayout(filters);

    auto *notice = new QLabel(Archive::metadataNotice(), this);
    notice->setObjectName(QStringLiteral("archiveMetadataNotice"));
    notice->setTextFormat(Qt::PlainText);
    notice->setWordWrap(true);
    notice->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(notice);
    m_summary = new QLabel(this);
    m_summary->setObjectName(QStringLiteral("archiveSummary"));
    m_summary->setTextFormat(Qt::PlainText);
    m_summary->setWordWrap(true);
    layout->addWidget(m_summary);

    m_model = new ArchiveEntryModel(this);
    m_model->setObjectName(QStringLiteral("archiveEntryModel"));
    auto *proxy = new ArchiveFilterModel(this);
    m_proxy = proxy;
    m_proxy->setSourceModel(m_model);
    m_proxy->setSortRole(ArchiveEntryModel::SortRole);
    m_proxy->setSortCaseSensitivity(Qt::CaseSensitive);
    m_table = new QTableView(this);
    m_table->setObjectName(QStringLiteral("archiveEntries"));
    m_table->setModel(m_proxy);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setAlternatingRowColors(true);
    m_table->setWordWrap(false);
    m_table->setSortingEnabled(true);
    m_table->sortByColumn(ArchiveEntryModel::Path, Qt::AscendingOrder);
    m_table->verticalHeader()->setVisible(false);
    m_table->verticalHeader()->setDefaultSectionSize(25);
    m_table->horizontalHeader()->setDefaultSectionSize(105);
    m_table->setColumnWidth(ArchiveEntryModel::Path, 235);
    m_table->setColumnWidth(ArchiveEntryModel::Status, 330);
    m_table->setColumnWidth(ArchiveEntryModel::LeftCrc, 155);
    m_table->setColumnWidth(ArchiveEntryModel::RightCrc, 155);
    m_table->setColumnWidth(ArchiveEntryModel::LeftModified, 230);
    m_table->setColumnWidth(ArchiveEntryModel::RightModified, 230);
    layout->addWidget(m_table, 1);

    m_evidence = new QLabel(this);
    m_evidence->setObjectName(QStringLiteral("archiveEvidence"));
    m_evidence->setTextFormat(Qt::PlainText);
    m_evidence->setWordWrap(true);
    m_evidence->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(m_evidence);
    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("archiveStatus"));
    m_status->setTextFormat(Qt::PlainText);
    m_status->setWordWrap(true);
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(m_status);

    const auto requestCompare = [this] { emit compareRequested(m_left->text(), m_right->text()); };
    connect(compare, &QPushButton::clicked, this, requestCompare);
    connect(m_left, &QLineEdit::returnPressed, this, requestCompare);
    connect(m_right, &QLineEdit::returnPressed, this, requestCompare);
    connect(m_reload, &QPushButton::clicked, this, &ArchiveCompareView::reloadRequested);
    connect(m_previous, &QPushButton::clicked, this, &ArchiveCompareView::previousDifference);
    connect(m_next, &QPushButton::clicked, this, &ArchiveCompareView::nextDifference);
    connect(m_search, &QLineEdit::textChanged, this, [this, proxy](const QString &text) {
        proxy->setSearch(text);
        refreshVisibleRows();
    });
    connect(matchCase, &QCheckBox::toggled, this, [this, proxy](bool enabled) {
        proxy->setMatchCase(enabled);
        refreshVisibleRows();
    });
    connect(review, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, proxy, review] {
        proxy->setReview(review->currentData().toInt());
        refreshVisibleRows();
    });
    connect(m_differencesOnly, &QCheckBox::toggled, this, [this, proxy](bool checked) {
        proxy->setDifferencesOnly(checked);
        refreshVisibleRows();
    });
    connect(m_proxy, &QAbstractItemModel::layoutChanged, this, [this] { refreshVisibleRows(); });
    connect(m_table->selectionModel(), &QItemSelectionModel::currentChanged, this,
            [this] { updateEvidence(); });
    setComparison({}, false);
}

void ArchiveCompareView::setPaths(const QString &left, const QString &right)
{
    m_left->setText(left);
    m_right->setText(right);
}

void ArchiveCompareView::setComparison(const Archive::Comparison &comparison, bool available)
{
    // 同一归档对重新读取时，按区分大小写的路径恢复位置，不能沿用旧行号。
    const auto current = m_table->currentIndex();
    const auto path = current.isValid() && m_model->sameSources(comparison)
        ? current.siblingAtColumn(ArchiveEntryModel::Path).data().toString() : QString();
    m_model->setComparison(comparison);
    m_reload->setEnabled(available);
    refreshVisibleRows();
    if (!path.isEmpty()) {
        for (int i = 0; i < m_proxy->rowCount(); ++i) {
            const auto index = m_proxy->index(i, ArchiveEntryModel::Path);
            if (index.data().toString() == path) {
                m_table->setCurrentIndex(index);
                break;
            }
        }
    }
}

void ArchiveCompareView::setStatus(const QString &text)
{
    m_status->setText(text);
}

void ArchiveCompareView::refreshVisibleRows()
{
    m_visibleDifferences.clear();
    int added = 0, removed = 0, modified = 0;
    for (int row = 0; row < m_proxy->rowCount(); ++row) {
        const auto index = m_proxy->index(row, 0);
        if (index.data(ArchiveEntryModel::DifferenceRole).toInt()
            == static_cast<int>(Archive::Difference::MatchingMetadata)) continue;
        m_visibleDifferences.append(row);
        const int flags = index.data(ArchiveEntryModel::ReviewRole).toInt();
        if (flags & AddedFile) ++added;
        if (flags & RemovedFile) ++removed;
        if (flags & SizeOrCrc) ++modified;
    }
    m_summary->setText(tr("%1 of %2 entries shown · %3 differences · Files with %4 size or CRC changes · %5 added · %6 removed")
                       .arg(m_proxy->rowCount()).arg(m_model->rowCount()).arg(m_visibleDifferences.size())
                       .arg(modified).arg(added).arg(removed));
    m_previous->setEnabled(!m_visibleDifferences.isEmpty());
    m_next->setEnabled(!m_visibleDifferences.isEmpty());
    updateEvidence();
}

void ArchiveCompareView::previousDifference() { navigateDifference(false); }
void ArchiveCompareView::nextDifference() { navigateDifference(true); }

void ArchiveCompareView::navigateDifference(bool forward)
{
    if (m_visibleDifferences.isEmpty()) return;
    const int current = m_table->currentIndex().row();
    int destination = forward ? m_visibleDifferences.first() : m_visibleDifferences.last();
    if (current >= 0) {
        // 已超过该方向的最后一处差异时，别倒着跳回另一行。
        destination = -1;
        if (forward) {
            for (int row : m_visibleDifferences) {
                if (row > current) { destination = row; break; }
            }
        } else {
            for (int i = m_visibleDifferences.size() - 1; i >= 0; --i) {
                if (m_visibleDifferences.at(i) < current) { destination = m_visibleDifferences.at(i); break; }
            }
        }
    }
    if (destination < 0) return;
    m_table->selectRow(destination);
    m_table->setCurrentIndex(m_proxy->index(destination, ArchiveEntryModel::Path));
    m_table->scrollTo(m_table->currentIndex());
}

void ArchiveCompareView::updateEvidence()
{
    const auto index = m_table->currentIndex();
    m_evidence->setText(index.isValid()
        ? index.siblingAtColumn(ArchiveEntryModel::Path).data().toString() + QStringLiteral("  •  ")
            + index.data(ArchiveEntryModel::EvidenceRole).toString()
        : tr("Select an entry to review the recorded differences."));
}

} // namespace LqCompare
