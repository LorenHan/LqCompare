#include "tablecomparesession.h"
#include "tablecompareview.h"

#include <QFileInfo>
#include <QSignalBlocker>
#include <QVariantList>

namespace LqCompare {
namespace {
bool reject(QString *error, const QString &reason)
{
    if (error) *error = reason;
    return false;
}
}

TableCompareSession::TableCompareSession(QObject *parent)
    : TableCompareSession({}, {}, parent) {}

TableCompareSession::TableCompareSession(const QString &left, const QString &right, QObject *parent)
    : CompareSession(QStringLiteral("table"), parent), m_leftPath(left), m_rightPath(right)
{
    updateTitle();
    connect(sessionSettings(), &SessionSettings::changed, this, [this](const QString &key) {
        if (!key.isEmpty() && !key.startsWith(QStringLiteral("table."))) return;
        const auto oldLeft = m_leftParse, oldRight = m_rightParse;
        const auto oldOptions = m_options;
        readSettings();
        if (state() == State::Open) {
            QString reason;
            if (!loadPair(m_leftPath, m_rightPath, m_leftParse, m_rightParse, &reason)) {
                m_leftParse = oldLeft;
                m_rightParse = oldRight;
                m_options = oldOptions;
                writeSettings();
                reportError(reason);
            }
        }
    });
}

void TableCompareSession::readSettings()
{
    auto *settings = sessionSettings();
    auto parse = [settings](const QString &side) {
        Table::ParseOptions options;
        const QString prefix = QStringLiteral("table.") + side + QLatin1Char('.');
        options.delimiter = settings->value(prefix + QStringLiteral("delimiter")).toString();
        options.encoding = settings->value(prefix + QStringLiteral("encoding")).toByteArray();
        options.firstRowHeader = settings->value(prefix + QStringLiteral("header"), true).toBool();
        return options;
    };
    m_leftParse = parse(QStringLiteral("left"));
    m_rightParse = parse(QStringLiteral("right"));
    m_options.columnMode = static_cast<Table::ColumnMappingMode>(qBound(0,
        settings->value(QStringLiteral("table.columnMode"), 0).toInt(), 2));
    m_options.alignment = static_cast<Table::RowAlignment>(qBound(0,
        settings->value(QStringLiteral("table.alignment"), 0).toInt(), 2));
    m_options.minimumSimilarity = settings->value(QStringLiteral("table.minimumSimilarity"), 0.5).toDouble();
    m_options.columns.clear();
    for (const QVariant &item : settings->value(QStringLiteral("table.columns")).toList()) {
        const auto map = item.toMap();
        Table::ColumnRule rule;
        rule.left = map.value(QStringLiteral("left"), -1).toInt();
        rule.right = map.value(QStringLiteral("right"), -1).toInt();
        rule.role = static_cast<Table::ColumnRole>(qBound(0, map.value(QStringLiteral("role"), 0).toInt(), 3));
        rule.numeric = map.value(QStringLiteral("numeric"), false).toBool();
        rule.absoluteTolerance = map.value(QStringLiteral("absoluteTolerance"), 0).toDouble();
        rule.relativeTolerance = map.value(QStringLiteral("relativeTolerance"), 0).toDouble();
        rule.compareFormatting = map.value(QStringLiteral("compareFormatting"), false).toBool();
        rule.ignoreCase = map.value(QStringLiteral("ignoreCase"), false).toBool();
        rule.trimEdges = map.value(QStringLiteral("trimEdges"), false).toBool();
        rule.collapseSpaces = map.value(QStringLiteral("collapseSpaces"), false).toBool();
        rule.normalizeUnicode = map.value(QStringLiteral("normalizeUnicode"), false).toBool();
        m_options.columns.append(rule);
    }
}

void TableCompareSession::writeSettings()
{
    auto *settings = sessionSettings();
    const QSignalBlocker blocker(settings);
    auto parse = [settings](const QString &side, const Table::ParseOptions &options) {
        const QString prefix = QStringLiteral("table.") + side + QLatin1Char('.');
        settings->setValue(prefix + QStringLiteral("delimiter"), options.delimiter);
        settings->setValue(prefix + QStringLiteral("encoding"), options.encoding);
        settings->setValue(prefix + QStringLiteral("header"), options.firstRowHeader);
    };
    parse(QStringLiteral("left"), m_leftParse);
    parse(QStringLiteral("right"), m_rightParse);
    settings->setValue(QStringLiteral("table.columnMode"), static_cast<int>(m_options.columnMode));
    settings->setValue(QStringLiteral("table.alignment"), static_cast<int>(m_options.alignment));
    settings->setValue(QStringLiteral("table.minimumSimilarity"), m_options.minimumSimilarity);
    QVariantList columns;
    for (const auto &rule : m_options.columns) {
        QVariantMap map;
        map.insert(QStringLiteral("left"), rule.left);
        map.insert(QStringLiteral("right"), rule.right);
        map.insert(QStringLiteral("role"), static_cast<int>(rule.role));
        map.insert(QStringLiteral("numeric"), rule.numeric);
        map.insert(QStringLiteral("absoluteTolerance"), rule.absoluteTolerance);
        map.insert(QStringLiteral("relativeTolerance"), rule.relativeTolerance);
        map.insert(QStringLiteral("compareFormatting"), rule.compareFormatting);
        map.insert(QStringLiteral("ignoreCase"), rule.ignoreCase);
        map.insert(QStringLiteral("trimEdges"), rule.trimEdges);
        map.insert(QStringLiteral("collapseSpaces"), rule.collapseSpaces);
        map.insert(QStringLiteral("normalizeUnicode"), rule.normalizeUnicode);
        columns.append(map);
    }
    settings->setValue(QStringLiteral("table.columns"), columns);
}

bool TableCompareSession::setPaths(const QString &left, const QString &right, QString *error)
{
    if (state() == State::Closed) return reject(error, tr("This session has been closed."));
    if (state() == State::Open) return loadPair(left, right, m_leftParse, m_rightParse, error);
    m_leftPath = left;
    m_rightPath = right;
    updateTitle();
    emit pathsChanged();
    if (error) error->clear();
    return true;
}

bool TableCompareSession::loadPair(const QString &left, const QString &right,
                                  const Table::ParseOptions &leftParse,
                                  const Table::ParseOptions &rightParse, QString *error)
{
    Table::Document a, b;
    QString reason;
    const QString leftSource = left.isEmpty() ? QString() : QFileInfo(left).absoluteFilePath();
    const QString rightSource = right.isEmpty() ? QString() : QFileInfo(right).absoluteFilePath();
    if (!Table::Document::load(leftSource, &a, &reason, leftParse))
        return reject(error, tr("Left file: %1").arg(reason));
    if (!Table::Document::load(rightSource, &b, &reason, rightParse))
        return reject(error, tr("Right file: %1").arg(reason));
    // Commit both sources together. Mapping errors remain visible and repairable
    // using the column dialog, without losing the successfully parsed sources.
    auto result = Table::compare(a, b, m_options);
    if (a.path != m_left.path || b.path != m_right.path) {
        m_currentDifference = -1;
    } else {
        const int oldRowIndex = m_result.differences.value(m_currentDifference, -1);
        if (oldRowIndex >= 0) {
            const auto &selected = m_result.rows.at(oldRowIndex);
            const auto sameSourceRow = [](const Table::Document &oldDoc, int oldIndex,
                                          const Table::Document &newDoc, int newIndex) {
                if (oldIndex < 0 || newIndex < 0) return oldIndex == newIndex;
                return oldDoc.rows.at(oldIndex) == newDoc.rows.at(newIndex);
            };
            const auto uniqueMatch = [&](const Table::Result &comparison,
                                         const Table::Document &leftDoc, const Table::Document &rightDoc) {
                int match = -1;
                for (int i = 0; i < comparison.differences.size(); ++i) {
                    const auto &row = comparison.rows.at(comparison.differences.at(i));
                    if (!sameSourceRow(m_left, selected.left, leftDoc, row.left)
                        || !sameSourceRow(m_right, selected.right, rightDoc, row.right)) continue;
                    if (match >= 0) return -1;
                    match = i;
                }
                return match;
            };
            // 源行移动时跟随新旧结果中均唯一的内容；重复或已编辑时保留原导航序号。
            const int moved = uniqueMatch(result, a, b);
            if (moved >= 0 && uniqueMatch(m_result, m_left, m_right) >= 0)
                m_currentDifference = moved;
        }
    }
    m_left = a;
    m_right = b;
    m_leftPath = a.path;
    m_rightPath = b.path;
    m_leftParse = leftParse;
    m_rightParse = rightParse;
    m_result = result;
    updateTitle();
    emit pathsChanged();
    publishResult();
    if (error) error->clear();
    return true;
}

bool TableCompareSession::swapSides(QString *error)
{
    if (state() != State::Open) return reject(error, tr("Open a comparison first."));
    auto options = m_options;
    for (auto &rule : options.columns) qSwap(rule.left, rule.right);
    auto result = Table::compare(m_right, m_left, options);
    if (!result.ok()) return reject(error, result.error);
    // 只交换已加载的快照，避免在审阅期间引入磁盘上的新版本。
    qSwap(m_left, m_right);
    qSwap(m_leftPath, m_rightPath);
    qSwap(m_leftParse, m_rightParse);
    m_options = options;
    m_result = result;
    writeSettings();
    updateTitle();
    emit pathsChanged();
    publishResult();
    if (error) error->clear();
    return true;
}

bool TableCompareSession::setComparisonOptions(const Table::CompareOptions &options, QString *error)
{
    if (state() == State::Closed) return reject(error, tr("This session has been closed."));
    auto result = Table::compare(m_left, m_right, options);
    if (!result.ok()) return reject(error, result.error);
    m_options = options;
    m_result = result;
    writeSettings();
    publishResult();
    if (error) error->clear();
    return true;
}

bool TableCompareSession::setParseOptions(const Table::ParseOptions &left,
                                         const Table::ParseOptions &right, QString *error)
{
    if (state() == State::Closed) return reject(error, tr("This session has been closed."));
    if (state() == State::Open && !loadPair(m_leftPath, m_rightPath, left, right, error)) return false;
    m_leftParse = left;
    m_rightParse = right;
    writeSettings();
    if (error) error->clear();
    return true;
}

bool TableCompareSession::canFindCells() const
{
    return state() == State::Open && m_result.ok()
        && (!m_leftPath.isEmpty() || !m_rightPath.isEmpty());
}

bool TableCompareSession::canGoToRecord() const
{
    return canFindCells() && (!m_left.rows.isEmpty() || !m_right.rows.isEmpty());
}

bool TableCompareSession::hasSearchText() const
{
    const auto *view = qobject_cast<TableCompareView *>(widget());
    return view && view->hasSearchText();
}

void TableCompareSession::setUseLocalShortcuts(bool enabled)
{
    if (m_useLocalShortcuts == enabled) return;
    m_useLocalShortcuts = enabled;
    emit localShortcutsChanged();
}

void TableCompareSession::findText()
{
    if (auto *view = qobject_cast<TableCompareView *>(widget())) view->promptFind();
}

void TableCompareSession::goToSourceRecord()
{
    if (auto *view = qobject_cast<TableCompareView *>(widget())) view->promptGoToRecord();
}

void TableCompareSession::findNext()
{
    if (auto *view = qobject_cast<TableCompareView *>(widget())) view->repeatFind(false);
}

void TableCompareSession::findPrevious()
{
    if (auto *view = qobject_cast<TableCompareView *>(widget())) view->repeatFind(true);
}

QWidget *TableCompareSession::createView(QWidget *parent)
{
    auto *view = new TableCompareView(this, parent);
    connect(view, &TableCompareView::searchAvailabilityChanged,
            this, &TableCompareSession::searchAvailabilityChanged);
    return view;
}
bool TableCompareSession::doOpen(QString *error)
{
    readSettings();
    return loadPair(m_leftPath, m_rightPath, m_leftParse, m_rightParse, error);
}
bool TableCompareSession::doReload(QString *error) { return doOpen(error); }

void TableCompareSession::updateTitle()
{
    setTitle(tr("%1 ↔ %2").arg(m_leftPath.isEmpty() ? tr("Empty table") : QFileInfo(m_leftPath).fileName(),
                               m_rightPath.isEmpty() ? tr("Empty table") : QFileInfo(m_rightPath).fileName()));
}

void TableCompareSession::publishResult()
{
    m_currentDifference = m_result.differences.isEmpty() ? -1
        : qBound(0, m_currentDifference, m_result.differences.size() - 1);
    QString status;
    if (!m_result.ok()) status = tr("Cannot compare: %1").arg(m_result.error);
    else {
        const auto &s = m_result.statistics;
        status = tr("Equal %1 • Changed %2 • Left only %3 • Right only %4 • Different cells %5 • Ignored cells %6")
            .arg(s.equalRows).arg(s.differentRows).arg(s.leftOnlyRows).arg(s.rightOnlyRows)
            .arg(s.differentCells).arg(s.ignoredCells);
    }
    status += tr(" • Read only • Left %1 / Right %2").arg(QString::fromLatin1(m_left.encoding),
                                                         QString::fromLatin1(m_right.encoding));
    setStatusText(status);
    emit comparisonChanged();
}

void TableCompareSession::selectDifference(int index)
{
    if (index < 0 || index >= m_result.differences.size()) return;
    m_currentDifference = index;
    emit currentDifferenceChanged(index);
}
void TableCompareSession::navigate(int step, bool edge)
{
    if (auto *view = qobject_cast<TableCompareView *>(widget()))
        selectDifference(view->differenceTarget(step, edge));
    else if (edge)
        selectDifference(step < 0 ? 0 : m_result.differences.size() - 1);
    else
        selectDifference(m_currentDifference + step);
}

void TableCompareSession::previousDifference() { navigate(-1); }
void TableCompareSession::nextDifference() { navigate(1); }
void TableCompareSession::firstDifference() { navigate(-1, true); }
void TableCompareSession::lastDifference() { navigate(1, true); }

}
