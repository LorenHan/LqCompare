#include "foldercompareview.h"
#include "relocationdialog.h"
#include "folderpreview.h"
#include "folderrollup.h"
#include "entrystatus.h"
#include "maskfilter.h"
#include "pathname.h"

#include <QAbstractItemModel>
#include <QApplication>
#include <QBrush>
#include <QCheckBox>
#include <QClipboard>
#include <QColor>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QIcon>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPersistentModelIndex>
#include <QPixmap>
#include <QPushButton>
#include <QPlainTextEdit>
#include <QRegularExpression>
#include <QScrollBar>
#include <QScopedValueRollback>
#include <QSet>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QSpinBox>
#include <QSplitter>
#include <QStyle>
#include <QTreeView>
#include <QToolButton>
#include <QVBoxLayout>
#include <memory>
#include <limits>
#include <vector>

namespace LqCompare {

namespace {

// 当前 Qt 调色板是不是深色主题。三处共用（模型的前景色、状态图标着色、
// 以及将来的其它着色点）：各自写一遍 `lightness() < 128` 的话，
// 有一处把方向写反只会表现为「某个地方的颜色在深色主题下反了」。
bool usesDarkPalette()
{
    return QApplication::palette().color(QPalette::Base).lightness() < 128;
}

QString statusDisplayPath(const QString &path)
{
    QStringList components = path.split(QLatin1Char('/'));
    for (QString &component : components) {
        // Use the same display-only spelling as report export. Preserve
        // component-edge spaces, and reserve escapes/markers so a literal
        // backslash or middle dot cannot impersonate a raw byte or space.
        component.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
        component.replace(QChar(0x00b7), QStringLiteral("\\u00B7"));
        component = Files::PathName::forDisplay(component);
    }
    return components.join(QLatin1Char('/'));
}

QString timeDifferenceText(const Folder::TimeDifference &difference)
{
    if (!difference.valid)
        return QObject::tr("未知");
    QString seconds = QString::number(difference.nanoseconds / 1000000000);
    const quint64 fraction = difference.nanoseconds % 1000000000;
    if (fraction) {
        QString decimals = QString::number(fraction).rightJustified(9, QLatin1Char('0'));
        while (decimals.endsWith(QLatin1Char('0')))
            decimals.chop(1);
        seconds += QLocale().decimalPoint() + decimals;
    }
    return (difference.negative ? QStringLiteral("−")
        : difference.nanoseconds ? QStringLiteral("+") : QString()) + seconds + QStringLiteral(" s");
}

} // namespace

QIcon themedStatusIcon(Folder::Status status, const Folder::ColorScheme &scheme, bool dark)
{
    const QString key = Folder::statusIconKey(status);
    if (key.isEmpty())
        return {};
    const QIcon base(key);
    // 资源缺失时如实返回原图标（哪怕是空的），**不要**在这里造一个回退图形：
    // 「图标文件没登记进 qrc」这件事由 `tools/check_icons.py` 那道护栏负责报，
    // 在这里补一个假图标只会让护栏失去意义。
    if (base.isNull())
        return base;
    const QColor tint(scheme.colorFor(status, dark));
    if (!tint.isValid())
        return base;

    QPixmap source = base.pixmap(QSize(16, 16));
    if (source.isNull())
        return base;
    QPixmap tinted(source.size());
    tinted.fill(Qt::transparent);
    {
        QPainter painter(&tinted);
        painter.drawPixmap(0, 0, source);
        // SourceIn：只把**已有内容**的像素重新染色，alpha 原样保留。
        // 于是描边的抗锯齿边缘不会被抹平（用 fillRect 直接盖一层会得到一块实心方块）。
        painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
        painter.fillRect(tinted.rect(), tint);
    }
    return QIcon(tinted);
}

class FolderTreeModel : public QAbstractItemModel
{
public:
    enum Column { LeftName, LeftSize, LeftModified, State, RightName, RightSize, RightModified,
                  TimeDelta, ColumnCount };
    enum Role { PathRole = Qt::UserRole + 1, StatusRole, SortRole, InComparisonRole, DirectoryRole };
    explicit FolderTreeModel(QObject *parent) : QAbstractItemModel(parent) {}

    void setResult(const Folder::Result &result)
    {
        beginResetModel();
        m_result = result;
        m_root.children.clear();
        QHash<QString, Node *> paths;
        paths.insert(QString(), &m_root);
        for (int i = 0; i < result.entries.size(); ++i) {
            const auto &entry = result.entries.at(i);
            const int slash = entry.relativePath.lastIndexOf(QLatin1Char('/'));
            const QString parentPath = slash < 0 ? QString() : entry.relativePath.left(slash);
            Node *parentNode = paths.value(parentPath, &m_root);
            auto node = std::make_unique<Node>();
            node->entry = i;
            node->parent = parentNode;
            node->row = int(parentNode->children.size());
            paths.insert(entry.relativePath, node.get());
            parentNode->children.push_back(std::move(node));
        }
        endResetModel();
    }

    const Folder::Entry *entry(const QModelIndex &index) const
    {
        return index.isValid() ? &m_result.entries.at(static_cast<Node *>(index.internalPointer())->entry)
                               : nullptr;
    }
    // 配色方案（DIR-012）。默认值取自服务层的出厂默认，不在这里写死一个
    // 标识符字面量——那会让「出厂默认是哪一套」长出第二份说法。
    const Folder::ColorScheme &colorScheme() const { return m_scheme; }
    void setColorScheme(const Folder::ColorScheme &scheme)
    {
        m_scheme = scheme;
        refreshHighlight();
    }
    int totalCount() const { return m_result.entries.size(); }
    const Folder::Result &result() const { return m_result; }
    int excludedCount() const { return m_result.excludedCount; }
    QString sidePath(const Folder::Entry &entry, bool left) const
    {
        const auto &side = left ? entry.left : entry.right;
        const auto &root = left ? m_result.leftRoot : m_result.rightRoot;
        if (root.isEmpty() || side.info.path.isEmpty()) return entry.relativePath;
        return QDir(root).relativeFilePath(QDir::fromNativeSeparators(side.info.path));
    }
    bool matchesRoots(const Folder::Result &result) const
    {
        return m_result.leftRoot == result.leftRoot && m_result.rightRoot == result.rightRoot;
    }
    // 本次比较有没有用上有效基线（DIR-011 第 3 条）。「为什么是这个状态」
    // 要如实回答这一条，不能靠猜。
    bool baselineApplied() const { return m_result.baselineApplied; }
    bool timestampsCompared() const { return m_result.timestampsCompared; }
    int timeToleranceMs() const { return m_result.timeToleranceMs; }

    QModelIndex index(int row, int column, const QModelIndex &parent = {}) const override
    {
        if (!hasIndex(row, column, parent))
            return {};
        const Node *parentNode = parent.isValid() ? static_cast<Node *>(parent.internalPointer()) : &m_root;
        return createIndex(row, column, parentNode->children[size_t(row)].get());
    }

    QModelIndex parent(const QModelIndex &index) const override
    {
        if (!index.isValid())
            return {};
        const Node *parentNode = static_cast<Node *>(index.internalPointer())->parent;
        return parentNode == &m_root ? QModelIndex()
                                    : createIndex(parentNode->row, 0, const_cast<Node *>(parentNode));
    }

    int rowCount(const QModelIndex &parent = {}) const override
    {
        if (parent.isValid() && parent.column() != 0)
            return 0;
        const Node *node = parent.isValid() ? static_cast<Node *>(parent.internalPointer()) : &m_root;
        return int(node->children.size());
    }

    int columnCount(const QModelIndex & = {}) const override { return ColumnCount; }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (orientation != Qt::Horizontal)
            return {};
        if (role == Qt::ToolTipRole && section == TimeDelta)
            return tr("修改时间差（左减右，UTC）：正值表示左侧较新，负值表示右侧较新。容差只影响时间关系，不证明内容相同。");
        if (role != Qt::DisplayRole)
            return {};
        switch (section) {
        case LeftName: return tr("左侧名称");
        case RightName: return tr("右侧名称");
        case LeftSize: case RightSize: return tr("Bytes");
        case LeftModified: case RightModified: return tr("修改时间");
        case State: return tr("状态");
        case TimeDelta: return tr("时间差（左−右）");
        }
        return {};
    }

    QVariant data(const QModelIndex &index, int role) const override
    {
        const auto *item = entry(index);
        if (!item)
            return {};
        const bool right = index.column() >= RightName;
        const auto &side = right ? item->right : item->left;
        const bool nameColumn = index.column() == LeftName || index.column() == RightName;
        const bool sizeColumn = index.column() == LeftSize || index.column() == RightSize;
        if (role == PathRole)
            return item->relativePath;
        if (role == StatusRole)
            return int(item->status);
        if (role == InComparisonRole)
            return item->inComparison();
        if (role == DirectoryRole)
            return item->isDirectory();
        if (role == Qt::ToolTipRole) {
            if (index.column() == TimeDelta)
                return !m_result.timestampsCompared ? tr("本次比较已忽略时间戳。")
                    : tr("%1\nUTC 时间差（左减右）：%2\n容差：%3 ms；时间关系不影响内容是否相同。")
                        .arg(Folder::timeRelationLabel(item->timeRelation),
                             timeDifferenceText(Folder::timeDifferenceFor(*item)))
                        .arg(m_result.timeToleranceMs);
            return QStringLiteral("%1\n%2\n%3\n%4")
                .arg(item->relativePath, item->left.info.path, item->right.info.path,
                     item->explanation + (item->excludedByMask ? QStringLiteral("\n") + item->filterReason : QString())).trimmed();
        }
        if (role == Qt::TextAlignmentRole && (sizeColumn || index.column() == TimeDelta))
            return int(Qt::AlignRight | Qt::AlignVCenter);
        if (role == Qt::ForegroundRole) {
            const bool dark = usesDarkPalette();
            // 颜色一律查配色表（DIR-012 第 2 条）。这里原本是一个 switch，
            // 它是状态的**第二份清单**：新增一档状态时没人会记得回来补一行，
            // 界面于是静默少一种颜色；而「高对比 / 色盲友好」要的是把九档
            // 一起换掉，散落的 switch 只能复制九行再改九处。
            if (!item->inComparison())
                return QBrush(QColor(m_scheme.excludedColor(dark)));
            const QString color = m_scheme.colorFor(item->status, dark);
            // 表里查不到这一档时**不猜**：返回空让 Qt 用默认前景色。
            // 猜一个（比如回落到「未知」的颜色）会让「配色表缺了一档」
            // 这件事在界面上完全看不出来，而它正是配色导入最可能的坏法。
            return color.isEmpty() ? QVariant() : QVariant(QBrush(QColor(color)));
        }
        // 状态图标（DIR-011 第 4 条）：颜色之外必须同时有图标和文本。
        // 图标与颜色都只是「辅助」，真正不可省略的是状态列的文字。
        if (role == Qt::DecorationRole && index.column() == State) {
            // 图标跟着配色与主题一起变（DIR-012 第 1 条后半句）。九张资源图是
            // 中性灰描边，深色主题上原样用几乎看不见；用该状态在本方案里的
            // 颜色着色之后，深浅两档都保持可见，而「不同形状」这一点不变。
            const QIcon icon = themedStatusIcon(item->status, m_scheme, usesDarkPalette());
            return icon.isNull() ? QVariant() : QVariant(icon);
        }
        if (role == Qt::DecorationRole && nameColumn && side.exists()) {
            return QApplication::style()->standardIcon(side.kind == Folder::Kind::Directory
                ? QStyle::SP_DirIcon : side.kind == Folder::Kind::SymbolicLink
                ? QStyle::SP_FileLinkIcon : QStyle::SP_FileIcon);
        }
        if (role == SortRole) {
            if (index.column() == TimeDelta)
                return {}; // 差值由代理按精确符号与幅度排序。
            if (nameColumn)
                return side.info.name.isEmpty() ? item->relativePath.section('/', -1) : side.info.name;
            if (sizeColumn)
                return side.exists() ? QVariant::fromValue<qulonglong>(side.info.size) : QVariant();
            if (index.column() == State)
                return int(item->status);
            return side.info.lastModified.isValid()
                ? QVariant(side.info.lastModified.nanosecondsSinceEpoch()) : QVariant();
        }
        if (role != Qt::DisplayRole)
            return {};
        if (index.column() == TimeDelta) {
            if (!m_result.timestampsCompared)
                return tr("已忽略");
            const auto delta = Folder::timeDifferenceFor(*item);
            return delta.valid
                ? tr("%1 · %2").arg(item->timeRelation == Folder::TimeRelation::Same
                    ? tr("同") : item->timeRelation == Folder::TimeRelation::LeftNewer
                    ? tr("左新") : item->timeRelation == Folder::TimeRelation::RightNewer
                    ? tr("右新") : tr("未知"), timeDifferenceText(delta))
                : tr("未知");
        }
        if (index.column() == State) {
            if (!item->inComparison())
                return tr("已排除（未比较）");
            return Folder::statusLabel(item->status)
                + (item->nameCaseDifference ? tr(" · 名称大小写不同") : QString());
        }
        if (nameColumn)
            return side.exists() ? side.info.name : QStringLiteral("—");
        if (!side.exists())
            return {};
        if (sizeColumn)
            return side.kind == Folder::Kind::File ? QLocale().toString(side.info.size) : QString();
        return side.info.lastModified.isValid()
            ? side.info.lastModified.toLocalDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))
            : QString();
    }

private:
    struct Node {
        int entry = -1;
        int row = 0;
        Node *parent = nullptr;
        std::vector<std::unique_ptr<Node>> children;
    };

    // 换配色后逐行重画（第 4 条）。
    //
    // **刻意不用 `beginResetModel()` / `endResetModel()`**：重置模型会把展开状态、
    // 选中项与滚动位置一起丢掉，而「换一个配色」不该让用户重新展开一遍树、
    // 重新挑一遍要看的行。逐行发 `dataChanged` 只刷新颜色与图标这两件事，
    // 其余视图状态原样保留——也因此它**不需要重新扫描**（第 4 条的后半句）。
    void refreshHighlight()
    {
        const int lastColumn = columnCount() - 1;
        emitRowsChanged(&m_root, lastColumn);
    }
    void emitRowsChanged(const Node *node, int lastColumn)
    {
        for (const auto &child : node->children) {
            // 行号取 `child->row`（它在自己父节点里的位置），与 `index()` 的
            // 构造方式同一个来源。另算一次行号就会在筛选/排序之后对不上，
            // 而症状是「换了配色之后有几行没变」。
            const QModelIndex topLeft = createIndex(child->row, 0, child.get());
            const QModelIndex bottomRight = createIndex(child->row, lastColumn, child.get());
            emit dataChanged(topLeft, bottomRight,
                             {Qt::ForegroundRole, Qt::DecorationRole, Qt::ToolTipRole});
            emitRowsChanged(child.get(), lastColumn);
        }
    }

    Folder::ColorScheme m_scheme =
        Folder::colorSchemeByIdentifier(Folder::defaultColorSchemeIdentifier());
    Node m_root;
    Folder::Result m_result;
};

namespace {
enum class MatchMode { Path, Name, Wildcard, Suffix };
enum class Review { All, Files, Directories, Links, CaseMismatch, Partial, EqualSizeChanged, SizeMismatch,
                    LeftNewer, RightNewer, Empty, Modified, EmptyDirectories, Unverified,
                    MatchingMetadataChanged, IdenticalWithTimeDifference, TrailingBytes, EarlierChange };

bool matchesReview(const Folder::Entry &entry, Review review)
{
    const auto &left = entry.left;
    const auto &right = entry.right;
    const bool pair = left.kind == Folder::Kind::File && right.kind == Folder::Kind::File;
    switch (review) {
    case Review::All: return true;
    case Review::Files: return left.kind == Folder::Kind::File || right.kind == Folder::Kind::File;
    case Review::Modified:
        return pair && (entry.status == Folder::Status::Different || entry.status == Folder::Status::Conflict);
    case Review::Directories: return entry.isDirectory();
    case Review::Links: return left.kind == Folder::Kind::SymbolicLink || right.kind == Folder::Kind::SymbolicLink;
    case Review::CaseMismatch: return entry.nameCaseDifference;
    case Review::Partial: return entry.partialComparison();
    case Review::EmptyDirectories: return entry.confirmedEmptyDirectory;
    case Review::Unverified:
        return pair && entry.inComparison() && entry.status == Folder::Status::Unknown
            && (entry.partialComparison() || entry.contentEvidence == Folder::ContentEvidence::NotCompared);
    case Review::MatchingMetadataChanged:
        return pair && entry.timeRelation == Folder::TimeRelation::Same && left.info.size == right.info.size
            && entry.contentEvidence == Folder::ContentEvidence::ByteDifferent;
    case Review::IdenticalWithTimeDifference:
        return pair && entry.contentEvidence == Folder::ContentEvidence::ByteIdentical
            && (entry.timeRelation == Folder::TimeRelation::LeftNewer
                || entry.timeRelation == Folder::TimeRelation::RightNewer);
    case Review::EqualSizeChanged:
        return pair && left.info.size == right.info.size && entry.contentEvidence == Folder::ContentEvidence::ByteDifferent;
    case Review::SizeMismatch: return pair && left.info.size != right.info.size;
    case Review::TrailingBytes:
        return pair && left.info.size != right.info.size && entry.firstDifference >= 0
            && quint64(entry.firstDifference) == qMin(left.info.size, right.info.size);
    case Review::EarlierChange:
        return pair && left.info.size != right.info.size && entry.firstDifference >= 0
            && quint64(entry.firstDifference) < qMin(left.info.size, right.info.size);
    case Review::LeftNewer: return entry.timeRelation == Folder::TimeRelation::LeftNewer;
    case Review::RightNewer: return entry.timeRelation == Folder::TimeRelation::RightNewer;
    case Review::Empty: return (left.kind == Folder::Kind::File && left.info.size == 0)
                           || (right.kind == Folder::Kind::File && right.info.size == 0);
    }
    return false;
}
}

class FolderFilterModel : public QSortFilterProxyModel
{
public:
    explicit FolderFilterModel(QObject *parent) : QSortFilterProxyModel(parent)
    {
        setRecursiveFilteringEnabled(true);
        setSortRole(FolderTreeModel::SortRole);
    }
    void setStatusFilter(int filter) { m_filter = filter; invalidateFilter(); }
    void setHideExcluded(bool hide) { m_hideExcluded = hide; invalidateFilter(); }
    void setHideEmpty(bool hide) { m_hideEmpty = hide; invalidateFilter(); }
    void setGroupPaths(const QSet<QString> &paths)
    {
        m_groupPaths = paths;
        invalidateFilter();
    }
    void setPathFilter(const QString &text, MatchMode mode, Review review, bool matchCase, bool invert)
    {
        m_mode = mode;
        m_review = review;
        m_sensitivity = matchCase ? Qt::CaseSensitive : Qt::CaseInsensitive;
        m_invert = invert;
        m_pathFilter = mode == MatchMode::Path ? QDir::fromNativeSeparators(text) : text;
        if (mode == MatchMode::Wildcard) {
            m_pattern = QRegularExpression(QRegularExpression::wildcardToRegularExpression(text),
                matchCase ? QRegularExpression::NoPatternOption : QRegularExpression::CaseInsensitiveOption);
        }
        invalidateFilter();
    }
    bool matchesOwnFilters(const QModelIndex &proxyIndex) const
    {
        const auto source = mapToSource(proxyIndex);
        return source.isValid() && filterAcceptsRow(source.row(), source.parent());
    }

protected:
    bool lessThan(const QModelIndex &left, const QModelIndex &right) const override
    {
        if (left.column() != FolderTreeModel::TimeDelta)
            return QSortFilterProxyModel::lessThan(left, right);
        const auto *model = static_cast<const FolderTreeModel *>(sourceModel());
        if (!model->timestampsCompared())
            return false;
        const auto a = Folder::timeDifferenceFor(*model->entry(left));
        const auto b = Folder::timeDifferenceFor(*model->entry(right));
        // 按原始有符号差值排序，不按文案、绝对值或浮点近似排序。
        if (a.valid != b.valid)
            return a.valid;
        if (!a.valid)
            return false;
        if (a.negative != b.negative)
            return a.negative;
        return a.negative ? a.nanoseconds > b.nanoseconds : a.nanoseconds < b.nanoseconds;
    }

    bool filterAcceptsRow(int row, const QModelIndex &parent) const override
    {
        const QModelIndex index = sourceModel()->index(row, 0, parent);
        const int status = index.data(FolderTreeModel::StatusRole).toInt();
        const auto *entry = static_cast<const FolderTreeModel *>(sourceModel())->entry(index);
        if (!entry || !matchesReview(*entry, m_review)) return false;
        if (!m_groupPaths.isEmpty() && !m_groupPaths.contains(entry->relativePath)) return false;
        // 条件只作用于扫描结果。空查询不反选，不覆盖排除规则。
        if (!m_pathFilter.isEmpty() && matchesEntry(*entry) == m_invert)
            return false;
        if (m_hideExcluded && !index.data(FolderTreeModel::InComparisonRole).toBool())
            return false;
        if (m_hideEmpty && entry->confirmedEmptyDirectory)
            return false;
        if (m_filter == -2)
            return status != int(Folder::Status::Same);
        return m_filter == -1 || status == m_filter;
    }

private:
    bool matchesEntry(const Folder::Entry &entry) const
    {
        // 合并路径优先使用左侧拼写。区分大小写的搜索必须按各侧真实路径判断，
        // 排除匹配项时也要先汇总两侧，再对整行反选。
        if (m_sensitivity == Qt::CaseInsensitive || (!entry.left.exists() && !entry.right.exists()))
            return matchesPath(entry.relativePath);
        const auto *model = static_cast<const FolderTreeModel *>(sourceModel());
        return (entry.left.exists() && matchesPath(model->sidePath(entry, true)))
            || (entry.right.exists() && matchesPath(model->sidePath(entry, false)));
    }

    bool matchesPath(const QString &path) const
    {
        if (m_mode == MatchMode::Path) return path.contains(m_pathFilter, m_sensitivity);
        const auto name = path.mid(path.lastIndexOf('/') + 1);
        if (m_mode == MatchMode::Name) return name.compare(m_pathFilter, m_sensitivity) == 0;
        if (m_mode == MatchMode::Wildcard) return m_pattern.isValid() && m_pattern.match(name).hasMatch();
        const auto suffix = m_pathFilter.startsWith('.') ? m_pathFilter : '.' + m_pathFilter;
        return name.size() > suffix.size() && name.endsWith(suffix, m_sensitivity);
    }

    MatchMode m_mode = MatchMode::Path;
    Review m_review = Review::All;
    Qt::CaseSensitivity m_sensitivity = Qt::CaseInsensitive;
    QRegularExpression m_pattern;
    bool m_invert = false;
    int m_filter = -1;
    QString m_pathFilter;
    bool m_hideExcluded = true;
    bool m_hideEmpty = false;
    QSet<QString> m_groupPaths;
};

namespace {

void visitIndexes(QAbstractItemModel *model, const QModelIndex &parent,
                  const std::function<void(const QModelIndex &)> &visit)
{
    for (int row = 0; row < model->rowCount(parent); ++row) {
        const QModelIndex index = model->index(row, 0, parent);
        visit(index);
        visitIndexes(model, index, visit);
    }
}

} // namespace

FolderCompareView::FolderCompareView(QWidget *parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("folderCompareView"));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    auto *paths = new QHBoxLayout;
    m_leftPath = new QLineEdit(this);
    m_rightPath = new QLineEdit(this);
    m_leftPath->setObjectName(QStringLiteral("folderLeftPath"));
    m_rightPath->setObjectName(QStringLiteral("folderRightPath"));
    m_leftPath->setPlaceholderText(tr("左侧文件夹"));
    m_rightPath->setPlaceholderText(tr("右侧文件夹"));
    for (QLineEdit *edit : {m_leftPath, m_rightPath}) {
        paths->addWidget(edit, 1);
        auto *browse = new QPushButton(tr("浏览…"), this);
        paths->addWidget(browse);
        connect(browse, &QPushButton::clicked, this, [this, edit] {
            const QString path = QFileDialog::getExistingDirectory(this, tr("选择比较文件夹"), edit->text());
            if (!path.isEmpty())
                edit->setText(path);
        });
        connect(edit, &QLineEdit::returnPressed, this, [this] {
            emit compareRequested(m_leftPath->text(), m_rightPath->text());
        });
    }
    layout->addLayout(paths);

    auto *toolbar = new QHBoxLayout;
    auto *refresh = new QPushButton(tr("比较 / 刷新"), this);
    refresh->setObjectName(QStringLiteral("folderRefresh"));
    // Keyboard shortcuts are owned by MainWindow's active-session routing.
    toolbar->addWidget(refresh);
    m_cancel = new QPushButton(tr("取消扫描"), this);
    m_cancel->setObjectName(QStringLiteral("folderCancel"));
    m_cancel->setEnabled(false);
    toolbar->addWidget(m_cancel);
    auto *recursionLabel = new QLabel(tr("子目录："), this);
    toolbar->addWidget(recursionLabel);
    m_recursionTier = new QComboBox(this);
    m_recursionTier->setObjectName(QStringLiteral("folderRecursionTier"));
    // 铺法直接来自档位表的顺序，不在界面里另写一份清单：
    // 另写一份就不会随表增长（新增档位时下拉会静默落后一格）。
    for (const auto &row : Folder::recursionTierTable()) {
        m_recursionTier->addItem(Folder::recursionTierLabel(row.tier), int(row.tier));
        m_recursionTier->setItemData(m_recursionTier->count() - 1,
                                     Folder::recursionTierDescription(row.tier), Qt::ToolTipRole);
    }
    toolbar->addWidget(m_recursionTier);
    m_maximumDepth = new QSpinBox(this);
    m_maximumDepth->setObjectName(QStringLiteral("folderMaximumDepth"));
    m_maximumDepth->setRange(0, Folder::kMaximumRecursionDepth);
    toolbar->addWidget(m_maximumDepth);
    m_content = new QCheckBox(tr("Compare contents"), this);
    m_content->setObjectName(QStringLiteral("folderCompareContent"));
    m_content->setChecked(true);
    m_content->setToolTip(tr("Clear to compare sizes only. Equal-size files stay unverified. "
                             "Choose a byte limit or recheck full contents in folder options."));
    toolbar->addWidget(m_content);
    auto *previous = new QPushButton(tr("上一差异"), this);
    auto *next = new QPushButton(tr("下一差异"), this);
    auto *selectDifferences = new QPushButton(tr("选择差异"), this);
    previous->setObjectName(QStringLiteral("folderPreviousDifference"));
    next->setObjectName(QStringLiteral("folderNextDifference"));
    selectDifferences->setObjectName(QStringLiteral("folderSelectDifferences"));
    m_compareSelected = new QPushButton(tr("比较选中文件"), this);
    m_compareSelected->setObjectName(QStringLiteral("folderCompareSelectedFiles"));
    m_compareSelected->setEnabled(false);
    m_compareSelected->setToolTip(tr("请在左右窗格各选中一个参与当前比较的可见普通文件。"));
    toolbar->addWidget(previous);
    toolbar->addWidget(next);
    toolbar->addWidget(selectDifferences);
    toolbar->addWidget(m_compareSelected);
    m_groups = new QPushButton(tr("Group changes"), this);
    m_groups->setObjectName("folderGroupChanges");
    m_groups->setToolTip(tr("Summarize all scanned files by folder or file extension."));
    m_groups->setEnabled(false);
    toolbar->addWidget(m_groups);
    toolbar->addStretch();
    auto *optionsToggle = new QToolButton(this);
    optionsToggle->setText(tr("文件夹选项"));
    optionsToggle->setCheckable(true);
    optionsToggle->setObjectName(QStringLiteral("folderOptionsToggle"));
    toolbar->addWidget(optionsToggle);
    layout->addLayout(toolbar);

    auto *optionsPanel = new QWidget(this);
    auto *optionsRows = new QVBoxLayout(optionsPanel);
    optionsRows->setContentsMargins(0, 0, 0, 0);
    auto *optionsLayout = new QHBoxLayout;
    optionsLayout->setContentsMargins(0, 0, 0, 0);
    auto *optionsDescription = new QLabel(tr("扫描掩码\n每行一条，- 开头排除"), optionsPanel);
    optionsLayout->addWidget(optionsDescription);
    m_scanMask = new QPlainTextEdit(optionsPanel);
    m_scanMask->setObjectName(QStringLiteral("folderScanMask"));
    m_scanMask->setPlaceholderText(tr("*.cpp\n*.h\n-build/**"));
    m_scanMask->setMaximumHeight(76);
    m_scanMask->setToolTip(tr("留空表示全部。掩码在点击比较后改变比较范围，排除项不读取内容；目录继续遍历，避免漏掉符合包含规则的后代。"));
    optionsLayout->addWidget(m_scanMask, 1);
    auto *optionsNotes = new QVBoxLayout;
    m_caseSensitive = new QCheckBox(tr("名称及掩码区分大小写"), optionsPanel);
    m_caseSensitive->setObjectName(QStringLiteral("folderCaseSensitive"));
    m_caseSensitive->setChecked(true);
    m_caseSensitive->setToolTip(tr("这是本次比较的名称配对规则；不更改文件系统。忽略大小写产生重名歧义时将显示错误。"));
    optionsNotes->addWidget(m_caseSensitive);
    m_locateSizeDifferences = new QCheckBox(tr("Find first change in different-size files"), optionsPanel);
    m_locateSizeDifferences->setObjectName(QStringLiteral("folderLocateSizeDifferences"));
    m_locateSizeDifferences->setToolTip(tr("Full file mode can distinguish trailing bytes from earlier changes. "
                                          "This may read the entire shorter file."));
    optionsNotes->addWidget(m_locateSizeDifferences);
    auto *scopeNote = new QLabel(tr("扫描掩码改变比较范围；下方显示筛选仅改变显示。"), optionsPanel);
    scopeNote->setWordWrap(true);
    optionsNotes->addWidget(scopeNote);
    m_maskError = new QLabel(optionsPanel);
    m_maskError->setTextFormat(Qt::PlainText);
    m_maskError->setWordWrap(true);
    optionsNotes->addWidget(m_maskError);
    optionsLayout->addLayout(optionsNotes, 1);
    optionsRows->addLayout(optionsLayout);
    auto *timeRow = new QHBoxLayout;
    m_compareTimestamps = new QCheckBox(tr("比较时间戳"), optionsPanel);
    m_compareTimestamps->setObjectName(QStringLiteral("folderCompareTimestamps"));
    m_compareTimestamps->setToolTip(tr("比较 UTC 修改时间，不受时区或夏令时影响；时间关系与内容结论独立。改动后重新比较当前来源。"));
    m_compareTimestamps->setAccessibleName(tr("比较时间戳"));
    timeRow->addWidget(m_compareTimestamps);
    auto *toleranceLabel = new QLabel(tr("容差："), optionsPanel);
    timeRow->addWidget(toleranceLabel);
    m_timeTolerance = new QDoubleSpinBox(optionsPanel);
    m_timeTolerance->setObjectName(QStringLiteral("folderTimeTolerance"));
    m_timeTolerance->setDecimals(3);
    m_timeTolerance->setRange(0, std::numeric_limits<int>::max() / 1000.0);
    m_timeTolerance->setSingleStep(0.1);
    m_timeTolerance->setSuffix(QStringLiteral(" s"));
    m_timeTolerance->setKeyboardTracking(false);
    m_timeTolerance->setAccessibleName(tr("时间容差（秒）"));
    m_timeTolerance->setToolTip(tr("差值小于或等于容差时，时间关系为相同。默认 2 秒兼容 FAT 精度；0 表示严格比较。"));
    toleranceLabel->setBuddy(m_timeTolerance);
    timeRow->addWidget(m_timeTolerance);
    auto *ignoreTime = new QPushButton(tr("仅大小与内容"), optionsPanel);
    ignoreTime->setObjectName(QStringLiteral("folderIgnoreTimePreset"));
    ignoreTime->setToolTip(tr("忽略时间，只比大小与完整内容；同时关闭前 N 字节限制。"));
    ignoreTime->setAccessibleName(tr("忽略时间，只比大小与内容"));
    timeRow->addWidget(ignoreTime);
    m_byteLimit = new QComboBox(optionsPanel);
    m_byteLimit->setObjectName(QStringLiteral("folderByteLimit"));
    m_byteLimit->setAccessibleName(tr("Content comparison limit"));
    m_byteLimit->setToolTip(tr("Matching prefixes leave longer files unverified. "
                               "Full file checks every byte of equal-size files."));
    m_byteLimit->addItem(tr("Full file"), qint64(0));
    m_byteLimit->addItem(tr("First 4 KiB"), qint64(4096));
    m_byteLimit->addItem(tr("First 64 KiB"), qint64(65536));
    m_byteLimit->addItem(tr("First 1 MiB"), qint64(1048576));
    timeRow->addWidget(m_byteLimit);
    auto *recheck = new QPushButton(tr("Recheck full contents"), optionsPanel);
    recheck->setObjectName(QStringLiteral("folderVerifyContent"));
    recheck->setToolTip(tr("Remove the byte limit and compare all in-scope file pairs again, "
                           "including files with matching sizes and times."));
    timeRow->addWidget(recheck);
    timeRow->addStretch();
    optionsRows->addLayout(timeRow);
    optionsPanel->setVisible(false);
    layout->addWidget(optionsPanel);
    connect(optionsToggle, &QToolButton::toggled, optionsPanel, &QWidget::setVisible);
    connect(m_content, &QCheckBox::toggled, this, [this](bool enabled) {
        m_byteLimit->setEnabled(enabled);
        m_locateSizeDifferences->setEnabled(enabled && m_byteLimit->currentData().toLongLong() == 0);
        emit rescanRequested();
    });
    connect(m_byteLimit, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        m_locateSizeDifferences->setEnabled(m_content->isChecked() && m_byteLimit->currentData().toLongLong() == 0);
        emit rescanRequested();
    });
    connect(m_locateSizeDifferences, &QCheckBox::toggled, this, &FolderCompareView::rescanRequested);
    connect(recheck, &QPushButton::clicked, this, [this] {
        auto staged = options();
        staged.compareContent = true;
        staged.compareFirstBytes = 0;
        staged.locateSizeDifferences = true;
        setOptions(staged);
        emit rescanRequested();
    });
    connect(m_scanMask, &QPlainTextEdit::textChanged, this, [this] {
        const auto parsed = Filter::MaskFilter::parse(m_scanMask->toPlainText());
        m_maskError->setText(parsed.ok() ? QString() : parsed.describeErrors());
    });
    connect(m_compareTimestamps, &QCheckBox::toggled, this, [this](bool enabled) {
        m_timeTolerance->setEnabled(enabled);
        emit rescanRequested();
    });
    connect(m_timeTolerance, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this] {
        if (m_compareTimestamps->isChecked())
            emit rescanRequested();
    });
    connect(ignoreTime, &QPushButton::clicked, this, [this] {
        auto staged = options();
        if (!staged.compareTimestamps && staged.compareContent && staged.compareFirstBytes == 0)
            return;
        staged.compareTimestamps = false;
        staged.compareContent = true;
        staged.compareFirstBytes = 0;
        // 一次回填、一次重扫，不能扫描预设的中间状态。
        setOptions(staged);
        emit rescanRequested();
    });

    auto *displayToolbar = new QHBoxLayout;
    displayToolbar->addWidget(new QLabel(tr("显示筛选："), this));
    m_filter = new QComboBox(this);
    m_filter->setObjectName(QStringLiteral("folderStatusFilter"));
    m_filter->addItem(tr("全部条目"), -1);
    m_filter->addItem(tr("差异与未确认"), -2);
    // 铺法直接来自主状态表的顺序，不在界面里另写一份清单：
    // 另写一份就不会随表增长（新增「两侧均改 / 冲突」时界面会静默落后一格）。
    for (const auto &row : Folder::mainStatusTable())
        m_filter->addItem(Folder::statusLabel(row.value), int(row.value));
    displayToolbar->addWidget(m_filter);
    // 配色方案（DIR-012 第 2 条）。它铺在**显示**这一条工具条上而不是
    // 「文件夹选项」那一条：配色改的是画出来的样子，不进 `Options`、
    // 不改变结果集，放在「子目录 / 逐字节比较内容」旁边会让人以为它影响比对。
    // 住所在 View 页 Coloring 组是规格的说法，而那张设置页（OPT-*）尚未落地，
    // 因此入口先落在视图自己的工具条上——与 DIR-003 的档位下拉同一处置。
    displayToolbar->addWidget(new QLabel(tr("配色："), this));
    m_colorScheme = new QComboBox(this);
    m_colorScheme->setObjectName(QStringLiteral("folderColorScheme"));
    displayToolbar->addWidget(m_colorScheme);
    auto *colorMenuButton = new QToolButton(this);
    colorMenuButton->setText(tr("配色…"));
    colorMenuButton->setObjectName(QStringLiteral("folderColorSchemeButton"));
    colorMenuButton->setPopupMode(QToolButton::InstantPopup);
    colorMenuButton->setMenu(createColorSchemeMenu());
    displayToolbar->addWidget(colorMenuButton);
    m_hideExcluded = new QCheckBox(tr("隐藏扫描排除项"), this);
    m_hideExcluded->setObjectName(QStringLiteral("folderHideExcluded"));
    m_hideExcluded->setChecked(true);
    m_hideEmpty = new QCheckBox(tr("隐藏空文件夹"), this);
    m_hideEmpty->setObjectName(QStringLiteral("folderHideEmpty"));
    displayToolbar->addWidget(m_hideExcluded);
    displayToolbar->addWidget(m_hideEmpty);
    auto *resetDisplay = new QPushButton(tr("重置显示"), this);
    resetDisplay->setObjectName(QStringLiteral("folderResetDisplay"));
    displayToolbar->addWidget(resetDisplay);
    m_showPreview = new QCheckBox(tr("Quick preview"), this);
    m_showPreview->setObjectName("folderQuickPreview");
    m_showPreview->setChecked(true);
    m_showPreview->setToolTip(tr("Compare the selected pair in full up to 512 KiB and 20,000 lines per file. "
                                 "For larger files, show the first verified byte difference."));
    displayToolbar->addWidget(m_showPreview);
    displayToolbar->addStretch();
    auto *expandDifferences = new QPushButton(tr("展开差异目录"), this);
    expandDifferences->setObjectName(QStringLiteral("folderExpandDifferences"));
    expandDifferences->setToolTip(tr("仅展开当前显示范围内差异项的上级目录；保留已有展开、选择和扫描范围。"));
    auto *expand = new QPushButton(tr("展开全部"), this);
    auto *collapse = new QPushButton(tr("折叠全部"), this);
    displayToolbar->addWidget(expandDifferences);
    displayToolbar->addWidget(expand);
    displayToolbar->addWidget(collapse);
    layout->addLayout(displayToolbar);

    // Keep the existing display toolbar's controls at their native widths.
    auto *pathToolbar = new QHBoxLayout;
    auto *pathLabel = new QLabel(tr("显示路径："), this);
    m_pathFilter = new QLineEdit(this);
    m_pathFilter->setObjectName(QStringLiteral("folderPathFilter"));
    m_pathFilter->setClearButtonEnabled(true);
    m_pathFilter->setPlaceholderText(tr("Filter scan results"));
    m_pathFilter->setToolTip(tr("Search either side by relative path, exact name, pattern (*.txt) or extension (tar.gz). "
                               "Parent folders provide context. Display filters never change the scan scope."));
    pathLabel->setBuddy(m_pathFilter);
    pathToolbar->addWidget(pathLabel);
    m_matchMode = new QComboBox(this);
    m_matchMode->setObjectName("folderMatchMode");
    m_matchMode->addItem(tr("Path contains"), int(MatchMode::Path));
    m_matchMode->addItem(tr("Exact name"), int(MatchMode::Name));
    m_matchMode->addItem(tr("Name wildcard"), int(MatchMode::Wildcard));
    m_matchMode->addItem(tr("Extension"), int(MatchMode::Suffix));
    pathToolbar->addWidget(m_matchMode);
    pathToolbar->addWidget(m_pathFilter, 1);
    m_matchCase = new QCheckBox(tr("Match case"), this);
    m_matchCase->setObjectName("folderMatchCase");
    m_invertMatch = new QCheckBox(tr("Exclude matches"), this);
    m_invertMatch->setObjectName("folderInvertMatch");
    pathToolbar->addWidget(m_matchCase);
    pathToolbar->addWidget(m_invertMatch);
    m_reviewFilter = new QComboBox(this);
    m_reviewFilter->setObjectName("folderReviewFilter");
    m_reviewFilter->addItem(tr("All results"), int(Review::All));
    m_reviewFilter->addItem(tr("Files"), int(Review::Files));
    m_reviewFilter->addItem(tr("Modified files"), int(Review::Modified));
    m_reviewFilter->addItem(tr("Folders"), int(Review::Directories));
    m_reviewFilter->addItem(tr("Symbolic links"), int(Review::Links));
    m_reviewFilter->addItem(tr("Name case differs"), int(Review::CaseMismatch));
    m_reviewFilter->addItem(tr("Partially compared"), int(Review::Partial));
    m_reviewFilter->addItem(tr("Unverified file pairs"), int(Review::Unverified));
    m_reviewFilter->addItem(tr("Equal size and time, bytes differ"), int(Review::MatchingMetadataChanged));
    m_reviewFilter->addItem(tr("Equal bytes, different times"), int(Review::IdenticalWithTimeDifference));
    m_reviewFilter->addItem(tr("Equal size, bytes differ"), int(Review::EqualSizeChanged));
    m_reviewFilter->addItem(tr("Different sizes"), int(Review::SizeMismatch));
    m_reviewFilter->addItem(tr("Only trailing bytes differ"), int(Review::TrailingBytes));
    m_reviewFilter->addItem(tr("Changed before shorter file ends"), int(Review::EarlierChange));
    m_reviewFilter->addItem(tr("Newer on left"), int(Review::LeftNewer));
    m_reviewFilter->addItem(tr("Newer on right"), int(Review::RightNewer));
    m_reviewFilter->addItem(tr("Empty files"), int(Review::Empty));
    m_reviewFilter->addItem(tr("Empty folders"), int(Review::EmptyDirectories));
    pathToolbar->addWidget(m_reviewFilter);
    m_findMoves = new QPushButton(tr("Find moves"), this);
    m_findMoves->setObjectName("folderFindMoves");
    m_findMoves->setToolTip(tr("Review moves and renames across all scanned folders, regardless of display filters."));
    m_findMoves->setEnabled(false);
    pathToolbar->addWidget(m_findMoves);
    auto *tools = new QToolButton(this);
    tools->setText(tr("Results"));
    tools->setPopupMode(QToolButton::InstantPopup);
    auto *results = new QMenu(tools);
    tools->setMenu(results);
    auto *select = results->addAction(tr("Select matching files on active side"));
    select->setObjectName("folderSelectFiles");
    connect(select, &QAction::triggered, this, [this] { selectFileRows(false); });
    auto *invert = results->addAction(tr("Invert matching file selection on active side"));
    invert->setObjectName("folderInvertFiles");
    connect(invert, &QAction::triggered, this, [this] { selectFileRows(true); });
    auto *copy = results->addAction(tr("Copy matching results as JSON"));
    copy->setObjectName("folderCopyResultsJson");
    connect(copy, &QAction::triggered, this, &FolderCompareView::copyComparisonJson);
    pathToolbar->addWidget(tools);
    layout->addLayout(pathToolbar);
    m_clearGroup = new QPushButton(this);
    m_clearGroup->setObjectName("folderClearGroup");
    m_clearGroup->hide();
    m_clearGroup->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    layout->addWidget(m_clearGroup);
    connect(m_clearGroup, &QPushButton::clicked, this, &FolderCompareView::clearGroupFilter);

    m_model = new FolderTreeModel(this);
    m_filterModel = new FolderFilterModel(this);
    m_filterModel->setSourceModel(m_model);
    auto *splitter = new QSplitter(this);
    m_leftTree = new QTreeView(splitter);
    m_rightTree = new QTreeView(splitter);
    m_leftTree->setObjectName(QStringLiteral("folderLeftTree"));
    m_rightTree->setObjectName(QStringLiteral("folderRightTree"));
    for (QTreeView *tree : {m_leftTree, m_rightTree}) {
        tree->setModel(m_filterModel);
        tree->setAlternatingRowColors(true);
        tree->setUniformRowHeights(true);
        tree->setSelectionMode(QAbstractItemView::ExtendedSelection);
        tree->setSelectionBehavior(QAbstractItemView::SelectRows);
        tree->setSortingEnabled(true);
        tree->installEventFilter(this);
        tree->header()->setStretchLastSection(false);
        tree->header()->setSectionResizeMode(QHeaderView::Interactive);
        tree->header()->setSectionResizeMode(FolderTreeModel::State, QHeaderView::Stretch);
        connect(tree->header(), &QHeaderView::sortIndicatorChanged, this,
                [this, tree](int column, Qt::SortOrder order) {
            auto *other = tree == m_leftTree ? m_rightTree : m_leftTree;
            // 只有时间差是共同的排序依据，单侧列不能冒充对侧列已排序。
            const QSignalBlocker blocker(other->header());
            other->header()->setSortIndicator(column == FolderTreeModel::TimeDelta ? column : -1, order);
        });
        // QTreeView emits activated for both double-click and Return. Connecting
        // doubleClicked as well would open the same pair twice on some platforms.
        connect(tree, &QTreeView::activated, this, &FolderCompareView::activate);
        connect(tree->selectionModel(), &QItemSelectionModel::selectionChanged,
                this, [this] { updateCount(); });
        connect(tree->selectionModel(), &QItemSelectionModel::currentChanged,
                this, [this, tree](const QModelIndex &index) {
            if (activeTree() == tree) updatePreview(index);
        });
        // A collapsed branch can retain its selected child in the selection
        // model. Do not let an invisible retained selection enable opening.
        connect(tree, &QTreeView::expanded, this, &FolderCompareView::updateCompareSelectedAvailability);
        connect(tree, &QTreeView::collapsed, this, &FolderCompareView::updateCompareSelectedAvailability);
        // 右键「为什么是这个状态」（DIR-011 第 4 条）。菜单的构造走一个
        // 独立函数而不是埋在 lambda 里：埋在 lambda 里就没法在不弹菜单的情况下
        // 验证「菜单里确实有这一项」。
        tree->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(tree, &QWidget::customContextMenuRequested, this, [this, tree](const QPoint &pos) {
            const QModelIndex index = tree->indexAt(pos);
            if (!index.isValid())
                return;
            std::unique_ptr<QMenu> menu(createStatusMenu(index));
            menu->exec(tree->viewport()->mapToGlobal(pos));
        });
    }
    for (int column : {FolderTreeModel::RightName, FolderTreeModel::RightSize, FolderTreeModel::RightModified})
        m_leftTree->hideColumn(column);
    for (int column : {FolderTreeModel::LeftName, FolderTreeModel::LeftSize, FolderTreeModel::LeftModified})
        m_rightTree->hideColumn(column);
    m_rightTree->setTreePosition(FolderTreeModel::RightName);
    m_rightTree->header()->moveSection(m_rightTree->header()->visualIndex(FolderTreeModel::State), 6);
    m_leftTree->setColumnWidth(FolderTreeModel::LeftName, 235);
    m_rightTree->setColumnWidth(FolderTreeModel::RightName, 235);
    m_leftTree->setColumnWidth(FolderTreeModel::LeftSize, 85);
    m_rightTree->setColumnWidth(FolderTreeModel::RightSize, 85);
    m_leftTree->setColumnWidth(FolderTreeModel::LeftModified, 170);
    m_rightTree->setColumnWidth(FolderTreeModel::RightModified, 170);
    m_leftTree->setColumnWidth(FolderTreeModel::TimeDelta, 145);
    m_rightTree->setColumnWidth(FolderTreeModel::TimeDelta, 145);
    m_leftTree->sortByColumn(FolderTreeModel::LeftName, Qt::AscendingOrder);
    connect(m_leftTree, &QTreeView::expanded, m_rightTree, &QTreeView::expand);
    connect(m_rightTree, &QTreeView::expanded, m_leftTree, &QTreeView::expand);
    connect(m_leftTree, &QTreeView::collapsed, m_rightTree, &QTreeView::collapse);
    connect(m_rightTree, &QTreeView::collapsed, m_leftTree, &QTreeView::collapse);
    connect(m_leftTree->verticalScrollBar(), &QScrollBar::valueChanged,
            m_rightTree->verticalScrollBar(), &QScrollBar::setValue);
    connect(m_rightTree->verticalScrollBar(), &QScrollBar::valueChanged,
            m_leftTree->verticalScrollBar(), &QScrollBar::setValue);
    layout->addWidget(splitter, 1);
    m_preview = new FolderPreview(this);
    connect(m_preview, &FolderPreview::inspectDifference, this, &FolderCompareView::inspectDifference);
    m_preview->hide();
    layout->addWidget(m_preview);
    connect(m_showPreview, &QCheckBox::toggled, this, [this] {
        updatePreview(activeTree()->currentIndex());
    });

    auto *bottom = new QHBoxLayout;
    m_status = new QLabel(tr("选择两个文件夹，开始比较。"), this);
    m_status->setWordWrap(true);
    m_status->setTextFormat(Qt::PlainText);
    m_count = new QLabel(this);
    bottom->addWidget(m_status, 1);
    bottom->addWidget(m_count);
    layout->addLayout(bottom);

    connect(refresh, &QPushButton::clicked, this, [this] {
        emit compareRequested(m_leftPath->text(), m_rightPath->text());
    });
    connect(m_cancel, &QPushButton::clicked, this, &FolderCompareView::cancelRequested);
    connect(previous, &QPushButton::clicked, this, &FolderCompareView::previousDifference);
    connect(next, &QPushButton::clicked, this, &FolderCompareView::nextDifference);
    connect(selectDifferences, &QPushButton::clicked, this, &FolderCompareView::selectAllDifferences);
    connect(m_compareSelected, &QPushButton::clicked, this, &FolderCompareView::compareSelectedFiles);
    connect(m_groups, &QPushButton::clicked, this, [this] {
        auto *dialog = new FolderRollupDialog(m_model->result(), this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        connect(dialog, &QDialog::accepted, this, [this, dialog] {
            const auto paths = dialog->selectedPaths();
            if (paths.isEmpty()) return;
            resetDisplayFilters();
            m_filterModel->setGroupPaths(paths);
            m_clearGroup->setText(tr("Clear group filter    |    %1    |    %2 files")
                                  .arg(dialog->selectionLabel()).arg(paths.size()));
            m_clearGroup->show();
            if (paths.size() < 10000) m_leftTree->expandAll();
            updateCount();
            emit navigationStatus(tr("Showing the selected groups. Scan scope is unchanged."));
        });
        dialog->open();
    });
    connect(m_findMoves, &QPushButton::clicked, this, [this] {
        if (auto *previous = findChild<RelocationDialog *>()) {
            previous->raise();
            previous->activateWindow();
            return;
        }
        auto *dialog = new RelocationDialog(m_model->result(), options().nameCaseSensitivity, this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        connect(dialog, &RelocationDialog::comparePair, this, &FolderCompareView::compareFilesRequested);
        dialog->show();
    });
    connect(resetDisplay, &QPushButton::clicked, this, &FolderCompareView::resetDisplayFilters);
    connect(m_pathFilter, &QLineEdit::textChanged, this, &FolderCompareView::applyPathFilter);
    const auto refilter = [this] { applyPathFilter(m_pathFilter->text()); };
    connect(m_matchMode, qOverload<int>(&QComboBox::currentIndexChanged), this, refilter);
    connect(m_reviewFilter, qOverload<int>(&QComboBox::currentIndexChanged), this, refilter);
    connect(m_matchCase, &QCheckBox::toggled, this, refilter);
    connect(m_invertMatch, &QCheckBox::toggled, this, refilter);
    connect(m_filter, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        setStatusFilter(m_filter->currentData().toInt());
    });
    connect(m_hideExcluded, &QCheckBox::toggled, this, [this](bool hide) {
        m_filterModel->setHideExcluded(hide);
        updateCount();
    });
    connect(m_hideEmpty, &QCheckBox::toggled, this, [this](bool hide) {
        m_filterModel->setHideEmpty(hide);
        updateCount();
    });
    connect(expandDifferences, &QPushButton::clicked, this, [this] {
        const auto differences = differenceIndexes();
        if (differences.isEmpty()) {
            emit navigationStatus(tr("当前显示范围没有差异；可重置显示筛选查看其他条目。"));
            return;
        }
        // Reuse the exact filtered navigation stops, not directory aggregate
        // statuses. Expand each unique ancestor once, from parent to child.
        // Empty/unscanned directory stops themselves need no expansion.
        QSet<QModelIndex> visited;
        int opened = 0;
        for (const QModelIndex &difference : differences) {
            QVector<QModelIndex> ancestors;
            for (QModelIndex parent = difference.parent();
                 parent.isValid() && !visited.contains(parent); parent = parent.parent()) {
                visited.insert(parent);
                ancestors.append(parent);
            }
            for (int i = ancestors.size() - 1; i >= 0; --i) {
                const auto &parent = ancestors.at(i);
                if (m_leftTree->isExpanded(parent) && m_rightTree->isExpanded(parent))
                    continue;
                m_leftTree->expand(parent);
                m_rightTree->expand(parent);
                ++opened;
            }
        }
        // Unlike reveal(), don't select, center, or focus any stop and never
        // collapse another branch that the user deliberately left open.
        emit navigationStatus(tr("当前显示范围有 %1 处差异；新展开 %2 个目录。")
                                  .arg(differences.size()).arg(opened));
    });
    connect(expand, &QPushButton::clicked, m_leftTree, &QTreeView::expandAll);
    connect(expand, &QPushButton::clicked, m_rightTree, &QTreeView::expandAll);
    connect(collapse, &QPushButton::clicked, this, [this] {
        // Qt 5's collapseAll() does not cancel the delayed scroll from a
        // recent mouse selection. That scroll can re-expand the retained
        // current child's parents. A native single-index collapse cancels
        // it; do this before bulk collapse clears the expansion flags.
        for (auto *tree : {m_leftTree, m_rightTree}) {
            for (QModelIndex parent = tree->currentIndex().parent();
                 parent.isValid(); parent = parent.parent()) {
                if (tree->isExpanded(parent)) {
                    tree->collapse(parent);
                    break;
                }
            }
        }
        m_leftTree->collapseAll();
        m_rightTree->collapseAll();
        updateCompareSelectedAvailability();
    });

    // 递归子目录策略（DIR-003 第 3 条）：两个控件都改**扫描范围**，所以改动即重扫。
    // 「重扫」而不是「对已扫描结果重新过滤」：档位与深度上限决定哪些条目进结果，
    // 不在结果里的条目根本没有行可以过滤。
    connect(m_recursionTier, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        const Folder::RecursionTier tier = recursionTier();
        applyTierToControls(tier);
        // 深度控件在用户换档时由这里写一次（它在程序性路径上的写入者是
        // `setOptions()`）。写的是**档位决定的深度**，不是控件里那个旧值：
        // 切到「递归深度 1」之后控件上还留着 128 的话，显示与实际生效的
        // 就是两回事了。这里必须挡住信号——写值本身不是一次用户操作。
        Folder::Options staged;
        staged.maximumDepth = m_maximumDepth->value();
        Folder::applyRecursionTier(staged, tier);
        {
            const QSignalBlocker blocker(m_maximumDepth);
            m_maximumDepth->setValue(staged.maximumDepth);
        }
        emit rescanRequested();
    });
    // 深度上限是档位的细化：把它改成 0 或 1，档位自己落到前两档——在引擎里
    // 那正是它们的含义。于是控件与档位永远不会同时给出两个互相矛盾的档。
    connect(m_maximumDepth, qOverload<int>(&QSpinBox::valueChanged), this, [this](int depth) {
        Folder::Options probe;
        probe.maximumDepth = depth;
        applyTierToControls(Folder::recursionTierOf(probe));
        emit rescanRequested();
    });
    // 配色方案（DIR-012 第 4 条）：换方案**只重画**，绝不重扫。
    // 这条连接里没有 `rescanRequested`，而「没有」是一句不可断言的话——
    // 因此它由 `Tests/Folder` 的 J 组用 `QSignalSpy` 正面钉住。
    connect(m_colorScheme, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        if (!m_colorScheme)
            return;
        const QString identifier = m_colorScheme->currentData().toString();
        if (!identifier.isEmpty())
            setColorScheme(identifier);
    });
    rebuildColorSchemeItems();
    setColorScheme(Folder::defaultColorSchemeIdentifier());
    // 出厂状态就是缺省选项：控件初值不各写一个字面量，免得默认值长出第二份。
    setOptions(Folder::Options());
}

void FolderCompareView::rebuildColorSchemeItems()
{
    if (!m_colorScheme)
        return;
    // 重建期间挡信号：清空列表会让 `currentIndexChanged` 连发几次，
    // 每次都走一遍 setColorScheme 并重画整棵树。用户没做任何操作，
    // 却会看到列表闪几下，还会收到几个假的 `colorSchemeChanged`。
    const QSignalBlocker blocker(m_colorScheme);
    m_colorScheme->clear();
    for (const auto &scheme : Folder::colorSchemeTable()) {
        m_colorScheme->addItem(scheme.displayName, scheme.identifier);
        m_colorScheme->setItemData(m_colorScheme->count() - 1, scheme.description,
                                   Qt::ToolTipRole);
    }
    if (m_hasCustomColorScheme) {
        // 导入的自定义配色排在最后，并在名字上标明它不是出厂方案——
        // 否则用户下次打开下拉会以为自己改的那套被「重置」了。
        // **只保留一套**：导入第二次是替换而不是追加，否则一个会话里
        // 反复试几份配色之后，下拉会长出一串谁也认不出是哪个的条目。
        m_colorScheme->addItem(tr("%1（导入）").arg(m_customColorScheme.displayName),
                               m_customColorScheme.identifier);
    }
}

Folder::ColorScheme FolderCompareView::schemeForIdentifier(const QString &identifier) const
{
    if (m_hasCustomColorScheme && m_customColorScheme.identifier == identifier)
        return m_customColorScheme;
    // 出厂三套与「认不出来回落默认」都在服务层，这里不重写一遍。
    return Folder::colorSchemeByIdentifier(identifier);
}

QString FolderCompareView::colorSchemeId() const
{
    // 取**模型实际在用的**那一套，而不是下拉选中项：标准要的是「切换生效」，
    // 而只改控件不改模型正是「选了没反应」那种坏法。
    return m_model ? m_model->colorScheme().identifier : QString();
}

void FolderCompareView::setColorScheme(const QString &identifier)
{
    if (!m_model)
        return;
    const Folder::ColorScheme scheme = schemeForIdentifier(identifier);
    const bool changed = m_model->colorScheme().identifier != scheme.identifier;
    // 即使标识符没变也重新下发一次：调用方可能刚导入了一份**同名**的自定义配色，
    // 此时「没变」是假的，而只比较标识符会让新色值永远不生效。
    m_model->setColorScheme(scheme);
    if (m_colorScheme) {
        const int index = m_colorScheme->findData(scheme.identifier);
        const QSignalBlocker blocker(m_colorScheme);
        m_colorScheme->setCurrentIndex(index < 0 ? 0 : index);
    }
    // 「值没变就不发信号」与本仓其余状态入口同一条纪律：恢复存档、
    // 切标签重播之类的程序性路径不该让容器以为用户改了配色。
    if (changed)
        emit colorSchemeChanged(scheme.identifier);
}

bool FolderCompareView::exportColorScheme(const QString &path, QStringList *problems) const
{
    if (!m_model)
        return false;
    return Folder::saveColorSchemeFile(path, m_model->colorScheme(), problems);
}

bool FolderCompareView::importColorScheme(const QString &path, QStringList *problems)
{
    Folder::ColorScheme loaded;
    QStringList localProblems;
    if (!Folder::loadColorSchemeFile(path, loaded, &localProblems)) {
        // 失败时**什么都不改**：界面仍用当前配色，下拉不改选择。
        // 一次失败的导入把界面留在半套配色上，比直接说「没读进来」糟得多。
        if (problems)
            *problems += localProblems;
        return false;
    }
    m_customColorScheme = loaded;
    m_hasCustomColorScheme = true;
    rebuildColorSchemeItems();
    setColorScheme(loaded.identifier);
    return true;
}

QMenu *FolderCompareView::createColorSchemeMenu()
{
    auto *menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("folderColorSchemeMenu"));
    auto *exportAction = menu->addAction(tr("导出当前配色…"));
    exportAction->setObjectName(QStringLiteral("folderColorSchemeExport"));
    auto *importAction = menu->addAction(tr("导入配色…"));
    importAction->setObjectName(QStringLiteral("folderColorSchemeImport"));
    connect(exportAction, &QAction::triggered, this, [this] { promptExportColorScheme(); });
    connect(importAction, &QAction::triggered, this, [this] { promptImportColorScheme(); });
    return menu;
}

void FolderCompareView::promptExportColorScheme()
{
    // 默认文件名取自当前方案标识符，用户改起来比从空白框开始省事。
    const QString suggestion = colorSchemeId() + QLatin1Char('.')
        + Folder::colorSchemeFileExtension();
    const QString path = QFileDialog::getSaveFileName(this, tr("导出配色方案"), suggestion,
                                                     Folder::colorSchemeFileFilter());
    if (path.isEmpty())
        return;
    QStringList problems;
    if (!exportColorScheme(path, &problems)) {
        QMessageBox::warning(this, tr("导出配色方案"), problems.join(QLatin1Char('\n')));
        return;
    }
    m_status->setText(tr("已导出配色方案：%1").arg(path));
}

void FolderCompareView::promptImportColorScheme()
{
    const QString path = QFileDialog::getOpenFileName(this, tr("导入配色方案"), QString(),
                                                     Folder::colorSchemeFileFilter());
    if (path.isEmpty())
        return;
    QStringList problems;
    if (!importColorScheme(path, &problems)) {
        QMessageBox::warning(this, tr("导入配色方案"), problems.join(QLatin1Char('\n')));
        return;
    }
    m_status->setText(tr("已导入配色方案：%1").arg(path));
}

Folder::RecursionTier FolderCompareView::recursionTier() const
{
    const int raw = m_recursionTier->currentData().toInt();
    for (const auto &row : Folder::recursionTierTable()) {
        if (int(row.tier) == raw)
            return row.tier;
    }
    // 下拉里认不出来的整数不能直接 `static_cast`：越界值会凭空造出第四种档位，
    // 而它进了 `options()` 之后没有任何一处认得出来。
    return Folder::recursionTierOf(Folder::Options());
}

void FolderCompareView::applyTierToControls(Folder::RecursionTier tier)
{
    const int index = m_recursionTier->findData(int(tier));
    // 程序性回填不发信号：否则 setOptions()（恢复存档、会话里改设置）会顺带
    // 触发一次重扫，而那时用户什么都没做。
    // 这里**不碰深度控件**：档位对深度的写入只发生在用户换档那一条路上，
    // 放在这里就会在恢复存档时把「不递归 + 深度 7」改写成 0。
    const QSignalBlocker blocker(m_recursionTier);
    m_recursionTier->setCurrentIndex(index < 0 ? 0 : index);
    // 深度上限只在「完全递归」档下可改：另两档的深度就是档位本身。
    // 不可改时**保留**已有数值并在提示里说明它本次不生效——把它清成 0 会让
    // 「换个档试一下再换回来」把用户设好的上限悄悄丢掉。
    const bool editable = tier == Folder::RecursionTier::Full;
    m_maximumDepth->setEnabled(editable);
    m_maximumDepth->setToolTip(editable
        ? tr("递归深度上限：超过该层数的目录只显示、不展开。改成 0 或 1 时档位会随之落到前两档。")
        : tr("当前档位已经决定了递归深度；此值会被保留，但本次比较不生效。"));
}

void FolderCompareView::setPaths(const QString &leftPath, const QString &rightPath)
{
    m_leftPath->setText(leftPath);
    m_rightPath->setText(rightPath);
    m_leftPath->setToolTip(leftPath);
    m_rightPath->setToolTip(rightPath);
}

void FolderCompareView::setResult(const Folder::Result &result)
{
    if (auto *dialog = findChild<FolderRollupDialog *>()) dialog->reject();
    clearGroupFilter();
    m_groups->setEnabled(!m_cancel->isEnabled() && !result.entries.isEmpty());
    updatePreview({});
    if (auto *dialog = findChild<RelocationDialog *>()) dialog->close();
    m_findMoves->setEnabled(!m_cancel->isEnabled() && result.complete && !result.cancelled
                            && result.error.isEmpty() && !result.entries.isEmpty());
    if (!m_hasResult || !m_model->matchesRoots(result)) {
        // 相同相对路径可能属于另一对目录，不能继承旧的文件操作选择。
        m_model->setResult(result);
        if (result.entries.size() < 10000) {
            m_leftTree->expandToDepth(0);
            m_rightTree->expandToDepth(0);
        }
        m_hasResult = true;
        m_leftTree->verticalScrollBar()->setValue(0);
        m_rightTree->verticalScrollBar()->setValue(0);
        updateCount();
        return;
    }
    QSet<QString> expanded, leftSelected, rightSelected;
    const QString leftCurrent = m_leftTree->currentIndex().data(FolderTreeModel::PathRole).toString();
    const QString rightCurrent = m_rightTree->currentIndex().data(FolderTreeModel::PathRole).toString();
    visitIndexes(m_filterModel, {}, [this, &expanded, &leftSelected, &rightSelected](const QModelIndex &index) {
        const QString path = index.data(FolderTreeModel::PathRole).toString();
        if (m_leftTree->isExpanded(index))
            expanded.insert(path);
        if (m_leftTree->selectionModel()->isRowSelected(index.row(), index.parent()))
            leftSelected.insert(path);
        if (m_rightTree->selectionModel()->isRowSelected(index.row(), index.parent()))
            rightSelected.insert(path);
    });
    const int scroll = m_leftTree->verticalScrollBar()->value();
    m_model->setResult(result);
    QItemSelection restoredLeft, restoredRight;
    visitIndexes(m_filterModel, {}, [this, &expanded, &leftSelected, &rightSelected,
                                    &leftCurrent, &rightCurrent, &restoredLeft, &restoredRight](const QModelIndex &index) {
        const QString path = index.data(FolderTreeModel::PathRole).toString();
        if (expanded.contains(path)) {
            m_leftTree->expand(index);
            m_rightTree->expand(index);
        }
        if (leftSelected.contains(path))
            restoredLeft.select(index, index);
        if (rightSelected.contains(path))
            restoredRight.select(index, index);
        if (!leftCurrent.isEmpty() && path == leftCurrent)
            m_leftTree->selectionModel()->setCurrentIndex(index, QItemSelectionModel::NoUpdate);
        if (!rightCurrent.isEmpty() && path == rightCurrent)
            m_rightTree->selectionModel()->setCurrentIndex(index.siblingAtColumn(FolderTreeModel::RightName),
                                                         QItemSelectionModel::NoUpdate);
    });
    // 每侧一次性恢复选区，避免每选一行都重新统计整棵目录树。
    if (!restoredLeft.isEmpty())
        m_leftTree->selectionModel()->select(restoredLeft, QItemSelectionModel::Select | QItemSelectionModel::Rows);
    if (!restoredRight.isEmpty())
        m_rightTree->selectionModel()->select(restoredRight, QItemSelectionModel::Select | QItemSelectionModel::Rows);
    m_leftTree->verticalScrollBar()->setValue(scroll);
    updateCount();
}

void FolderCompareView::setScanning(bool scanning)
{
    m_cancel->setEnabled(scanning);
    if (scanning) {
        if (auto *dialog = findChild<FolderRollupDialog *>()) dialog->reject();
    }
    m_groups->setEnabled(!scanning && m_model->totalCount() > 0);
    updatePreview(scanning ? QModelIndex() : activeTree()->currentIndex());
    if (scanning) {
        if (auto *dialog = findChild<RelocationDialog *>()) dialog->close();
    }
    const auto &result = m_model->result();
    m_findMoves->setEnabled(!scanning && result.complete && !result.cancelled
                            && result.error.isEmpty() && !result.entries.isEmpty());
    updateCompareSelectedAvailability();
}

void FolderCompareView::setStatus(const QString &status)
{
    m_status->setText(status);
}

Folder::Options FolderCompareView::options() const
{
    Folder::Options options;
    // 一个字段一个写入者：`recursive` 归档位下拉，`maximumDepth` 归深度控件。
    // 档位**不在这里**碰深度——用户另设的上限必须活过一次档位往返，否则
    // `.lqc` 存档里的「不递归 + 深度 7」会被静默改写成 0。
    options.recursive = Folder::recursionTierRecurses(recursionTier());
    options.maximumDepth = m_maximumDepth->value();
    options.compareContent = m_content->isChecked();
    options.locateSizeDifferences = m_locateSizeDifferences->isChecked();
    options.scanMaskDeclaration = m_scanMask->toPlainText();
    options.nameCaseSensitivity = m_caseSensitive->isChecked() ? Qt::CaseSensitive : Qt::CaseInsensitive;
    options.compareFirstBytes = m_byteLimit->currentData().toLongLong();
    options.compareTimestamps = m_compareTimestamps->isChecked();
    options.timeToleranceMs = qRound(m_timeTolerance->value() * 1000.0);
    return options;
}

void FolderCompareView::setOptions(const Folder::Options &options)
{
    // 程序性回填，**不做任何归一化**：恢复存档时「不递归 + 深度 7」必须原样落到
    // 控件上（`savedFolderOptionsRoundTripThroughLqcAndActuallyScan` 钉住这一点）；
    // 归一化会把它改写成 0，用户的设置就静默丢了。
    applyTierToControls(Folder::recursionTierOf(options));
    {
        // 落盘值来自会话文件（可能被人手改过），越界整数直接喂进控件会被它
        // 悄悄夹到边界上；这里按引擎的上界显式夹一次，让「值被改掉」发生在一处。
        const QSignalBlocker blocker(m_maximumDepth);
        m_maximumDepth->setValue(qBound(0, options.maximumDepth, Folder::kMaximumRecursionDepth));
    }
    const QSignalBlocker contentBlocker(m_content);
    const QSignalBlocker byteLimitBlocker(m_byteLimit);
    const QSignalBlocker locateBlocker(m_locateSizeDifferences);
    m_locateSizeDifferences->setChecked(options.locateSizeDifferences);
    m_locateSizeDifferences->setEnabled(options.compareContent && options.compareFirstBytes == 0);
    m_content->setChecked(options.compareContent);
    m_byteLimit->setEnabled(options.compareContent);
    // 会话文件可能有预设之外的精确字节数，恢复时不能向最近档位取整。
    int limitIndex = m_byteLimit->findData(options.compareFirstBytes);
    if (limitIndex < 0) {
        limitIndex = m_byteLimit->count();
        m_byteLimit->addItem(tr("First %1 bytes").arg(options.compareFirstBytes), options.compareFirstBytes);
    }
    m_byteLimit->setCurrentIndex(limitIndex);
    m_scanMask->setPlainText(options.scanMaskDeclaration);
    m_caseSensitive->setChecked(options.nameCaseSensitivity == Qt::CaseSensitive);
    const QSignalBlocker timestampsBlocker(m_compareTimestamps);
    const QSignalBlocker toleranceBlocker(m_timeTolerance);
    m_compareTimestamps->setChecked(options.compareTimestamps);
    m_timeTolerance->setValue(options.timeToleranceMs / 1000.0);
    m_timeTolerance->setEnabled(options.compareTimestamps);
}

void FolderCompareView::activate(const QModelIndex &index)
{
    if (m_cancel->isEnabled() || !m_filterModel->matchesOwnFilters(index)) return;
    const auto *entry = m_model->entry(m_filterModel->mapToSource(index));
    if (!entry || !entry->canCompareAsText()) return;
    for (const auto *side : {&entry->left, &entry->right}) {
        if (side->kind == Folder::Kind::Missing) continue;
        const QFileInfo current(side->info.path);
        if (!current.isFile() || current.isSymLink()) {
            emit navigationStatus(tr("The file has disappeared or changed type. Refresh the comparison."));
            return;
        }
    }
    emit compareFilesRequested(entry->left.info.path, entry->right.info.path);
}

QString FolderCompareView::selectedFilePath(const QTreeView *tree, bool left) const
{
    const auto rows = tree->selectionModel()->selectedRows();
    if (rows.size() != 1)
        return {};
    const auto index = rows.first();
    if (!index.isValid() || index.model() != m_filterModel
        || !m_filterModel->matchesOwnFilters(index)
        || tree->isRowHidden(index.row(), index.parent()))
        return {};
    for (QModelIndex parent = index.parent(); parent.isValid(); parent = parent.parent()) {
        if (!tree->isExpanded(parent) || tree->isRowHidden(parent.row(), parent.parent()))
            return {};
    }
    const auto *entry = entryForIndex(index);
    if (!entry || !entry->inComparison()
        || entry->status == Folder::Status::Error || entry->status == Folder::Status::TypeConflict)
        return {};
    // The selected row's actual side is authoritative. An aligned row may
    // contain no file on this side, even though the other side has one.
    const auto &side = left ? entry->left : entry->right;
    if (side.kind != Folder::Kind::File || !side.info.exists || side.info.path.isEmpty()
        || side.info.isSymLink || side.info.isDirectory || !side.error.isEmpty())
        return {};
    return side.info.path;
}

void FolderCompareView::updateCompareSelectedAvailability()
{
    const bool available = m_hasResult && !m_cancel->isEnabled()
        && !selectedFilePath(m_leftTree, true).isEmpty()
        && !selectedFilePath(m_rightTree, false).isEmpty();
    m_compareSelected->setEnabled(available);
    m_compareSelected->setToolTip(available
        ? tr("在独立比较页中比较左右选中的文件，不改变文件夹配对或扫描范围。")
        : tr("请在左右窗格各选中一个参与当前比较的可见普通文件。"));
}

void FolderCompareView::compareSelectedFiles()
{
    // Re-read both selections on invocation, not a saved cursor or a
    // previously enabled button. This is an explicit one-file-per-side
    // navigation and never changes the parent folder's pairing.
    const QString left = selectedFilePath(m_leftTree, true);
    const QString right = selectedFilePath(m_rightTree, false);
    if (!m_hasResult || m_cancel->isEnabled() || left.isEmpty() || right.isEmpty()) {
        updateCompareSelectedAvailability();
        emit navigationStatus(tr("请在左右窗格各选中一个参与当前比较的可见普通文件。"));
        return;
    }
    // The scanned paths may have changed since display. As in the folder
    // scanner, only regular files, not links or special files, are opened.
    const QFileInfo leftFile(left), rightFile(right);
    if (!leftFile.isFile() || leftFile.isSymLink() || !rightFile.isFile() || rightFile.isSymLink()) {
        m_compareSelected->setEnabled(false);
        emit navigationStatus(tr("选中文件已不存在或不再是普通文件，请刷新比较。"));
        return;
    }
    emit compareFilesRequested(left, right);
}

void FolderCompareView::applyPathFilter(const QString &text)
{
    // Preserve surviving exact source identities in both independent
    // selection models. A proxy row removed by filtering must not turn
    // into a selection of its new neighbour or an ancestor kept only as
    // context. Never expand a branch or select a fresh match.
    struct Selection {
        QTreeView *tree;
        QList<QPersistentModelIndex> rows;
        QPersistentModelIndex current;
    };
    Selection previous[2] = {{m_leftTree, {}, {}}, {m_rightTree, {}, {}}};
    for (auto &side : previous) {
        for (const auto &index : side.tree->selectionModel()->selectedRows())
            side.rows.append(m_filterModel->mapToSource(index));
        side.current = m_filterModel->mapToSource(side.tree->currentIndex());
    }
    {
        const QScopedValueRollback<bool> filtering(m_applyingPathFilter, true);
        m_filterModel->setPathFilter(text, MatchMode(m_matchMode->currentData().toInt()),
            Review(m_reviewFilter->currentData().toInt()), m_matchCase->isChecked(), m_invertMatch->isChecked());
        for (const auto &side : previous) {
            auto *selectionModel = side.tree->selectionModel();
            QItemSelection selection;
            QSet<QModelIndex> expectedRows, actualRows;
            for (const auto &source : side.rows) {
                const auto index = m_filterModel->mapFromSource(source);
                if (index.isValid() && m_filterModel->matchesOwnFilters(index)) {
                    expectedRows.insert(index);
                    selection.select(index, index);
                }
            }
            for (const auto &index : selectionModel->selectedRows()) actualRows.insert(index);
            if (actualRows != expectedRows)
                selectionModel->select(selection, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);

            auto current = m_filterModel->mapFromSource(side.current);
            if (selectionModel->currentIndex() != current) {
                // Native current-index restoration can scroll and expand
                // the parents of a collapsed child. Leave such a newly
                // displaced current index empty rather than opening a tree.
                for (auto parent = current.parent(); parent.isValid(); parent = parent.parent()) {
                    if (!side.tree->isExpanded(parent)) { current = QModelIndex(); break; }
                }
                selectionModel->setCurrentIndex(current, QItemSelectionModel::NoUpdate);
            }
        }
    }
    updateCount();
}

void FolderCompareView::selectFileRows(bool invert)
{
    auto *selection = activeTree()->selectionModel();
    QItemSelection files;
    visitIndexes(m_filterModel, {}, [this, selection, invert, &files](const QModelIndex &index) {
        if (!m_filterModel->matchesOwnFilters(index)) return;
        const auto &entry = *entryForIndex(index);
        const auto &side = m_rightActive ? entry.right : entry.left;
        if (!entry.inComparison() || side.kind != Folder::Kind::File || !side.error.isEmpty()) return;
        if (!invert || !selection->isRowSelected(index.row(), index.parent())) files.select(index, index);
    });
    selection->select(files, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
}

void FolderCompareView::copyComparisonJson() const
{
    QJsonArray rows;
    visitIndexes(m_filterModel, {}, [this, &rows](const QModelIndex &index) {
        if (!m_filterModel->matchesOwnFilters(index)) return;
        const auto &entry = *entryForIndex(index);
        QJsonObject row{{"path", entry.relativePath}, {"status", Folder::statusIdentifier(entry.status)},
            {"evidence", Folder::contentEvidenceIdentifier(entry.contentEvidence)},
            {"time", Folder::timeRelationIdentifier(entry.timeRelation)}, {"inScope", entry.inComparison()},
            {"nameCaseDifference", entry.nameCaseDifference}};
        if (entry.left.exists()) row.insert("leftPath", m_model->sidePath(entry, true));
        if (entry.right.exists()) row.insert("rightPath", m_model->sidePath(entry, false));
        if (entry.confirmedEmptyDirectory) row.insert("emptyFolder", true);
        const auto &leftTime = entry.left.info.lastModified;
        const auto &rightTime = entry.right.info.lastModified;
        if (leftTime.isValid()) row.insert("leftModifiedNs", QString::number(leftTime.nanosecondsSinceEpoch()));
        if (rightTime.isValid()) row.insert("rightModifiedNs", QString::number(rightTime.nanosecondsSinceEpoch()));
        if (entry.left.kind == Folder::Kind::File) row.insert("leftBytes", QString::number(entry.left.info.size));
        if (entry.right.kind == Folder::Kind::File) row.insert("rightBytes", QString::number(entry.right.info.size));
        if (entry.firstDifference >= 0) row.insert("firstDifference", QString::number(entry.firstDifference));
        rows.append(row);
    });
    QApplication::clipboard()->setText(QString::fromUtf8(QJsonDocument(rows).toJson()));
}

void FolderCompareView::updatePreview(const QModelIndex &index)
{
    const auto &scan = m_model->result();
    const auto *entry = m_showPreview->isChecked() && !m_cancel->isEnabled()
        ? entryForIndex(index) : nullptr;
    const bool visible = entry && !entry->excludedByMask && entry->left.kind == Folder::Kind::File
        && entry->right.kind == Folder::Kind::File && entry->status != Folder::Status::Error;
    m_preview->setVisible(visible);
    m_preview->select(visible ? entry : nullptr, scan.leftRoot, scan.rightRoot);
}

void FolderCompareView::updateCount()
{
    if (!m_count || m_applyingPathFilter)
        return;
    updateCompareSelectedAvailability();
    int visible = 0;
    visitIndexes(m_filterModel, {}, [&visible](const QModelIndex &) { ++visible; });
    m_count->setText(tr("显示 %1 / 共 %2 · 扫描排除 %3 · 左选 %4 / 右选 %5")
                        .arg(visible).arg(m_model->totalCount()).arg(m_model->excludedCount())
                        .arg(m_leftTree->selectionModel()->selectedRows().size())
                        .arg(m_rightTree->selectionModel()->selectedRows().size()));
}

bool FolderCompareView::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::FocusIn) {
        if (watched == m_leftTree) m_rightActive = false;
        if (watched == m_rightTree) m_rightActive = true;
        updatePreview(activeTree()->currentIndex());
    }
    return QWidget::eventFilter(watched, event);
}

QTreeView *FolderCompareView::activeTree() const
{
    return m_rightActive ? m_rightTree : m_leftTree;
}

const Folder::Entry *FolderCompareView::entryForIndex(const QModelIndex &index) const
{
    if (!index.isValid())
        return nullptr;
    return m_model->entry(m_filterModel->mapToSource(index));
}

void FolderCompareView::setStatusFilter(int status)
{
    // -1 / -2 是本类自己的哨兵值；其余只接受主状态表里的取值。
    // 越界值不能直接喂进筛选：它会让列表一条都不显示，而用户以为自己
    // 选中的是某个状态——状态整数要经过模型角色与下拉数据两跳，任一跳出错
    // 都会走到这里，而「一整屏空白」是最难归因的一种失败。
    const bool sentinel = status == -1 || status == -2;
    const int target = sentinel || Folder::isKnownStatus(status) ? status : -1;
    const int row = m_filter->findData(target);
    if (row >= 0)
        m_filter->setCurrentIndex(row);
    m_filterModel->setStatusFilter(target);
    updateCount();
}

QString FolderCompareView::statusExplanation(const QModelIndex &index) const
{
    const auto *entry = entryForIndex(index);
    if (!entry)
        return {};
    auto comparedOptions = options();
    comparedOptions.compareTimestamps = m_model->timestampsCompared();
    comparedOptions.timeToleranceMs = m_model->timeToleranceMs();
    const auto lines = Folder::statusReasonLines(*entry, comparedOptions, m_model->baselineApplied());
    // 三节**恒定**出现，哪怕某一节没有内容。规格要求这一栏「列出各准则、
    // 覆盖策略与最终结论」；按需省略空小节会让读者分不清「这一节没有内容」
    // 和「这一节根本没实现」，而排查一个诡异状态时最要紧的恰恰是这一区分。
    static const QVector<Folder::ReasonKind> sections = {
        Folder::ReasonKind::Criterion, Folder::ReasonKind::Override,
        Folder::ReasonKind::Conclusion};
    QStringList text;
    for (Folder::ReasonKind kind : sections) {
        text << QStringLiteral("%1：").arg(Folder::reasonKindLabel(kind));
        bool any = false;
        for (const auto &line : lines) {
            if (line.kind != kind)
                continue;
            text << QStringLiteral("    ") + line.text;
            any = true;
        }
        if (!any)
            text << QStringLiteral("    （无）");
    }
    return text.join(QLatin1Char('\n'));
}

QMenu *FolderCompareView::createStatusMenu(const QModelIndex &index)
{
    auto *menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("folderStatusMenu"));
    QAction *why = menu->addAction(tr("为什么是这个状态…"));
    why->setObjectName(QStringLiteral("folderWhyStatusAction"));
    // QMenu::exec runs a nested event loop: sorting and filtering can move a
    // proxy row, and an asynchronous scan can reset the entire model. Preserve
    // the clicked item's identity, not its old row or a dangling model node.
    const QPersistentModelIndex captured(index.model() == m_filterModel ? index : QModelIndex());
    const auto updateAvailability = [why, captured] { why->setEnabled(captured.isValid()); };
    updateAvailability();
    connect(m_filterModel, &QAbstractItemModel::rowsRemoved, why, updateAvailability);
    connect(m_filterModel, &QAbstractItemModel::modelReset, why, updateAvailability);
    connect(m_filterModel, &QAbstractItemModel::layoutChanged, why, updateAvailability);
    connect(why, &QAction::triggered, this, [this, captured] {
        if (captured.isValid())
            showStatusReason(captured);
    });
    return menu;
}

void FolderCompareView::showStatusReason(const QModelIndex &index)
{
    const auto *entry = entryForIndex(index);
    if (!entry)
        return;
    // 连点两次右键不留一叠窗口。
    if (auto *previous = findChild<QMessageBox *>(QStringLiteral("folderStatusReasonBox")))
        previous->deleteLater();
    // Native message boxes (notably macOS) may omit the window title.
    // Keep the selected path in the actual message, and set plain text
    // before supplying any filename or explanation that might resemble HTML.
    auto *box = new QMessageBox(QMessageBox::NoIcon, tr("为什么是这个状态"),
                                QString(), QMessageBox::Close, this);
    box->setTextFormat(Qt::PlainText);
    box->setText(tr("相对路径：%1\n\n%2")
                     .arg(statusDisplayPath(entry->relativePath), statusExplanation(index)));
    box->setObjectName(QStringLiteral("folderStatusReasonBox"));
    // 刻意不用 exec()：模态对话框会在这里开一个嵌套事件循环，
    // 右键之后视图只能靠人去点掉——离屏测试与自动化会一起卡在这一行。
    box->setModal(false);
    box->show();
}

QVector<QModelIndex> FolderCompareView::differenceIndexes() const
{
    QVector<QModelIndex> differences;
    visitIndexes(m_filterModel, {}, [this, &differences](const QModelIndex &index) {
        const auto *entry = m_model->entry(m_filterModel->mapToSource(index));
        if (!entry || !entry->inComparison() || entry->status == Folder::Status::Same
            || !m_filterModel->matchesOwnFilters(index))
            return;
        // A directory's aggregate difference would repeat its children's stops.
        // Empty or unscanned directories, and explicit errors/conflicts, still stop.
        if (entry->isDirectory() && m_filterModel->rowCount(index) > 0
            && entry->status != Folder::Status::Error && entry->status != Folder::Status::TypeConflict)
            return;
        differences.append(index);
    });
    return differences;
}

int FolderCompareView::visibleDifferenceCount() const
{
    return differenceIndexes().size();
}

void FolderCompareView::reveal(const QModelIndex &index)
{
    for (QModelIndex parent = index.parent(); parent.isValid(); parent = parent.parent()) {
        m_leftTree->expand(parent);
        m_rightTree->expand(parent);
    }
    QTreeView *tree = activeTree();
    const QModelIndex activeIndex = index.siblingAtColumn(m_rightActive ? FolderTreeModel::RightName
                                                                      : FolderTreeModel::LeftName);
    tree->selectionModel()->setCurrentIndex(activeIndex, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    tree->scrollTo(activeIndex, QAbstractItemView::PositionAtCenter);
    tree->setFocus();
}

void FolderCompareView::navigateDifference(int direction, bool fromEdge)
{
    const auto differences = differenceIndexes();
    if (differences.isEmpty()) {
        emit navigationStatus(tr("当前显示范围没有差异；可重置显示筛选查看其他条目。"));
        return;
    }
    const QModelIndex current = activeTree()->currentIndex().siblingAtColumn(0);
    QHash<QModelIndex, int> positions;
    int position = 0;
    visitIndexes(m_filterModel, {}, [&positions, &position](const QModelIndex &index) {
        positions.insert(index, position++);
    });
    const int currentPosition = positions.value(current, -1);
    int selected = -1;
    if (fromEdge || currentPosition < 0) {
        selected = direction > 0 ? 0 : differences.size() - 1;
    } else if (direction > 0) {
        for (int i = 0; i < differences.size(); ++i) {
            if (positions.value(differences.at(i)) > currentPosition) { selected = i; break; }
        }
    } else {
        for (int i = differences.size() - 1; i >= 0; --i) {
            if (positions.value(differences.at(i)) < currentPosition) { selected = i; break; }
        }
    }
    if (selected < 0) {
        emit navigationStatus(direction > 0 ? tr("已经是最后一处可见差异。") : tr("已经是第一处可见差异。"));
        return;
    }
    reveal(differences.at(selected));
    emit navigationStatus(tr("可见差异 %1 / %2 · %3").arg(selected + 1).arg(differences.size())
                              .arg(differences.at(selected).data(FolderTreeModel::PathRole).toString()));
}

void FolderCompareView::nextDifference() { navigateDifference(1); }
void FolderCompareView::previousDifference() { navigateDifference(-1); }
void FolderCompareView::firstDifference() { navigateDifference(1, true); }
void FolderCompareView::lastDifference() { navigateDifference(-1, true); }

void FolderCompareView::selectAllDifferences()
{
    const auto differences = differenceIndexes();
    QItemSelection selection;
    for (const QModelIndex &index : differences)
        selection.select(index, index.siblingAtColumn(FolderTreeModel::ColumnCount - 1));
    activeTree()->selectionModel()->select(selection, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    emit navigationStatus(tr("已在%1侧选中 %2 处可见差异；隐藏条目未被选中。")
                              .arg(m_rightActive ? tr("右") : tr("左")).arg(differences.size()));
}

void FolderCompareView::clearGroupFilter()
{
    if (m_clearGroup->isHidden()) return;
    m_clearGroup->hide();
    m_filterModel->setGroupPaths({});
    updateCount();
}

void FolderCompareView::resetDisplayFilters()
{
    clearGroupFilter();
    // 同时解除反选和匹配条件，避免中间状态把原本仍可见的选区清掉。
    const QSignalBlocker mode(m_matchMode), matchCase(m_matchCase), invert(m_invertMatch), review(m_reviewFilter);
    m_matchMode->setCurrentIndex(0);
    m_matchCase->setChecked(false);
    m_invertMatch->setChecked(false);
    m_reviewFilter->setCurrentIndex(0);
    if (m_pathFilter->text().isEmpty()) applyPathFilter({});
    else m_pathFilter->clear();
    m_filter->setCurrentIndex(0);
    m_hideExcluded->setChecked(false);
    m_hideEmpty->setChecked(false);
    emit navigationStatus(tr("显示筛选已重置；扫描掩码的比较范围保持不变。"));
}

} // namespace LqCompare
