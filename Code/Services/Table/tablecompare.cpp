#include "tablecompare.h"

#include <QHash>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <limits>

namespace LqCompare::Table {
namespace {

bool participates(const ColumnRule &column)
{
    return column.role == ColumnRole::Compare || column.role == ColumnRole::Key;
}

bool hasCell(const Document &document, int row, int column)
{
    return row >= 0 && column >= 0 && column < document.rows.at(row).size();
}

struct Decimal
{
    QString digits = QStringLiteral("0");
    qint64 exponent = 0;
    bool negative = false;
};

void normalize(Decimal *value)
{
    int first = 0;
    while (first < value->digits.size() && value->digits.at(first) == QLatin1Char('0'))
        ++first;
    if (first == value->digits.size()) {
        *value = {};
        return;
    }
    int last = value->digits.size();
    while (value->digits.at(last - 1) == QLatin1Char('0'))
        --last;
    value->exponent += value->digits.size() - last;
    value->digits = value->digits.mid(first, last - first);
}

bool number(const QString &text, Decimal *value)
{
    // QString::toDouble is locale independent, but this grammar additionally
    // excludes infinities, NaNs, grouping separators and hexadecimal numbers.
    static const QRegularExpression grammar(QStringLiteral(
        "^[+-]?(?:[0-9]+(?:\\.[0-9]*)?|\\.[0-9]+)(?:[eE][+-]?[0-9]+)?$"));
    QString trimmed = text.trimmed();
    if (!grammar.match(trimmed).hasMatch())
        return false;
    bool ok = false;
    const double finiteValue = trimmed.toDouble(&ok);
    if (!ok || !std::isfinite(finiteValue))
        return false;
    *value = {};
    value->negative = trimmed.startsWith(QLatin1Char('-'));
    if (trimmed.startsWith(QLatin1Char('-')) || trimmed.startsWith(QLatin1Char('+')))
        trimmed.remove(0, 1);
    const int exponentAt = trimmed.indexOf(QLatin1Char('e'), 0, Qt::CaseInsensitive);
    if (exponentAt >= 0) {
        value->exponent = trimmed.mid(exponentAt + 1).toLongLong(&ok);
        if (!ok || value->exponent > std::numeric_limits<int>::max()
            || value->exponent < std::numeric_limits<int>::min())
            return false;
        trimmed.truncate(exponentAt);
    }
    const int decimalAt = trimmed.indexOf(QLatin1Char('.'));
    if (decimalAt >= 0) {
        value->exponent -= trimmed.size() - decimalAt - 1;
        trimmed.remove(decimalAt, 1);
    }
    value->digits = trimmed;
    normalize(value);
    return true;
}

int magnitude(const Decimal &left, const Decimal &right)
{
    if (left.digits == QStringLiteral("0"))
        return right.digits == QStringLiteral("0") ? 0 : -1;
    if (right.digits == QStringLiteral("0"))
        return 1;
    const qint64 leftOrder = left.digits.size() + left.exponent;
    const qint64 rightOrder = right.digits.size() + right.exponent;
    if (leftOrder != rightOrder)
        return leftOrder < rightOrder ? -1 : 1;
    for (int i = 0; i < std::max(left.digits.size(), right.digits.size()); ++i) {
        const QChar a = i < left.digits.size() ? left.digits.at(i) : QLatin1Char('0');
        const QChar b = i < right.digits.size() ? right.digits.at(i) : QLatin1Char('0');
        if (a != b)
            return a < b ? -1 : 1;
    }
    return 0;
}

Decimal multiply(const Decimal &left, const Decimal &right)
{
    if (left.digits == QStringLiteral("0") || right.digits == QStringLiteral("0"))
        return {};
    // One operand is always a tolerance (at most 17 digits); cost stays linear
    // in the source cell size.
    QVector<int> digits(left.digits.size() + right.digits.size(), 0);
    for (int i = left.digits.size() - 1; i >= 0; --i) {
        for (int j = right.digits.size() - 1; j >= 0; --j)
            digits[i + j + 1] += left.digits.at(i).digitValue() * right.digits.at(j).digitValue();
    }
    for (int i = digits.size() - 1; i > 0; --i) {
        digits[i - 1] += digits.at(i) / 10;
        digits[i] %= 10;
    }
    Decimal result;
    result.exponent = left.exponent + right.exponent;
    result.digits.clear();
    for (int digit : digits)
        result.digits.append(QChar(ushort('0' + digit)));
    normalize(&result);
    return result;
}

Decimal distance(const Decimal &left, const Decimal &right)
{
    const Decimal &larger = magnitude(left, right) >= 0 ? left : right;
    const Decimal &smaller = magnitude(left, right) >= 0 ? right : left;
    Decimal result;
    result.exponent = std::min(left.exponent, right.exponent);
    QString a = larger.digits + QString(int(larger.exponent - result.exponent), QLatin1Char('0'));
    QString b = smaller.digits + QString(int(smaller.exponent - result.exponent), QLatin1Char('0'));
    b = b.rightJustified(a.size(), QLatin1Char('0'));
    result.digits = a;
    int carry = 0;
    const bool add = left.negative != right.negative;
    for (int i = a.size() - 1; i >= 0; --i) {
        int digit = a.at(i).digitValue() + (add ? b.at(i).digitValue() : -b.at(i).digitValue()) + carry;
        if (add) {
            carry = digit / 10;
            digit %= 10;
        } else {
            carry = digit < 0 ? -1 : 0;
            if (digit < 0)
                digit += 10;
        }
        result.digits[i] = QChar(ushort('0' + digit));
    }
    if (carry > 0)
        result.digits.prepend(QLatin1Char('1'));
    normalize(&result);
    return result;
}

bool equalNumbers(const Decimal &left, const Decimal &right, const ColumnRule &column)
{
    if (left.negative == right.negative && magnitude(left, right) == 0)
        return true;
    if (column.absoluteTolerance == 0 && column.relativeTolerance == 0)
        return false;
    // Use the shortest decimal spelling that round-trips to the configured
    // double (for example 0.3), without expanding the accepted tolerance.
    const auto toleranceValue = [](double configured) {
        Decimal result;
        for (int precision = 1; precision <= 17; ++precision) {
            const QString spelling = QString::number(configured, 'g', precision);
            if (spelling.toDouble() == configured) {
                number(spelling, &result);
                break;
            }
        }
        return result;
    };
    const Decimal absolute = toleranceValue(column.absoluteTolerance);
    const Decimal relative = toleranceValue(column.relativeTolerance);
    const Decimal scaled = multiply(magnitude(left, right) >= 0 ? left : right, relative);
    const Decimal allowed = magnitude(absolute, scaled) >= 0 ? absolute : scaled;
    return magnitude(distance(left, right), allowed) <= 0;
}

bool hasTextRules(const ColumnRule &rule)
{
    return !rule.numeric && rule.role == ColumnRole::Compare
        && (rule.ignoreCase || rule.trimEdges || rule.collapseSpaces || rule.normalizeUnicode);
}

QString comparableText(QString value, const ColumnRule &rule)
{
    if (!hasTextRules(rule)) return value;
    if (rule.trimEdges) value = value.trimmed();
    if (rule.collapseSpaces) {
        // 只合并横向空白，保留多行字段的换行符与首尾空格边界。
        QString compact;
        compact.reserve(value.size());
        bool space = false;
        for (const QChar c : qAsConst(value)) {
            const bool horizontal = c == QLatin1Char('\t') || c.category() == QChar::Separator_Space;
            if (!horizontal || !space) compact.append(horizontal ? QLatin1Char(' ') : c);
            space = horizontal;
        }
        value = compact;
    }
    if (rule.ignoreCase) value = value.toCaseFolded();
    if (rule.normalizeUnicode) value = value.normalized(QString::NormalizationForm_C);
    return value;
}

bool equalValues(const QString &left, const QString &right, const ColumnRule &column)
{
    if (left == right)
        return true;
    if (hasTextRules(column))
        return comparableText(left, column) == comparableText(right, column);
    if (!column.numeric || column.compareFormatting)
        return false;
    Decimal leftNumber;
    Decimal rightNumber;
    return number(left, &leftNumber) && number(right, &rightNumber)
        && equalNumbers(leftNumber, rightNumber, column);
}

CellStatus cellStatus(const Document &left, const Document &right,
                      int leftRow, int rightRow, const ColumnRule &column)
{
    if (column.role == ColumnRole::Ignore)
        return CellStatus::Ignored;
    if (column.role == ColumnRole::Display)
        return CellStatus::NotCompared;
    const bool leftPresent = hasCell(left, leftRow, column.left);
    const bool rightPresent = hasCell(right, rightRow, column.right);
    if (!leftPresent && !rightPresent)
        return CellStatus::Equal;
    if (!leftPresent)
        return CellStatus::RightOnly;
    if (!rightPresent)
        return CellStatus::LeftOnly;
    return equalValues(left.rows.at(leftRow).at(column.left),
                       right.rows.at(rightRow).at(column.right), column)
        ? CellStatus::Equal : CellStatus::Different;
}

void appendValue(QString *signature, const Document &document, int row, int column,
                 const ColumnRule &rule, bool raw)
{
    if (!hasCell(document, row, column)) {
        signature->append(QLatin1Char('M'));
        return;
    }
    QString value = document.rows.at(row).at(column);
    if (!raw) value = comparableText(value, rule);
    QChar kind = QLatin1Char('P');
    Decimal numericValue;
    if (!raw && rule.numeric && !rule.compareFormatting && number(value, &numericValue)) {
        kind = QLatin1Char('N');
        value = (numericValue.negative ? QStringLiteral("-") : QString())
            + numericValue.digits + QLatin1Char('e') + QString::number(numericValue.exponent);
    }
    signature->append(kind);
    signature->append(QString::number(value.size()));
    signature->append(QLatin1Char(':'));
    signature->append(value);
}

QString signature(const Document &document, int row, const QVector<ColumnRule> &columns,
                  bool leftSide, bool keyOnly)
{
    QString result;
    for (const auto &column : columns) {
        if (keyOnly ? column.role != ColumnRole::Key : !participates(column))
            continue;
        appendValue(&result, document, row, leftSide ? column.left : column.right,
                    column, keyOnly);
    }
    return result;
}

bool uniqueHeaders(const Document &document)
{
    QSet<QString> seen;
    for (const auto &header : document.headers) {
        if (seen.contains(header))
            return false;
        seen.insert(header);
    }
    return true;
}

bool mapColumns(const Document &left, const Document &right,
                const CompareOptions &options, Result *result)
{
    const int leftCount = left.columnCount();
    const int rightCount = right.columnCount();
    if (options.columnMode == ColumnMappingMode::Explicit) {
        result->columns = options.columns;
    } else if (options.columnMode == ColumnMappingMode::AutoName && left.hasHeader && right.hasHeader) {
        if (!uniqueHeaders(left) || !uniqueHeaders(right)) {
            result->error = QStringLiteral("Duplicate column headers require Position or Explicit column mapping.");
            return false;
        }
        QHash<QString, int> rightNames;
        for (int i = 0; i < right.headers.size(); ++i)
            rightNames.insert(right.headers.at(i), i);
        for (int i = 0; i < left.headers.size(); ++i) {
            const auto match = rightNames.constFind(left.headers.at(i));
            if (match != rightNames.constEnd())
                result->columns.append({i, match.value()});
        }
    } else if (options.columnMode == ColumnMappingMode::AutoName
               || options.columnMode == ColumnMappingMode::Position) {
        for (int i = 0; i < std::min(leftCount, rightCount); ++i)
            result->columns.append({i, i});
    } else {
        result->error = QStringLiteral("Unknown column mapping mode.");
        return false;
    }

    QSet<int> usedLeft;
    QSet<int> usedRight;
    for (const auto &column : result->columns) {
        if (column.left < -1 || column.left >= leftCount || column.right < -1
            || column.right >= rightCount || (column.left == -1 && column.right == -1)) {
            result->error = QStringLiteral("Column mapping contains an invalid column index.");
            return false;
        }
        if ((column.left >= 0 && usedLeft.contains(column.left))
            || (column.right >= 0 && usedRight.contains(column.right))) {
            result->error = QStringLiteral("Column mappings must be one-to-one; a source column was used more than once.");
            return false;
        }
        if (column.role != ColumnRole::Compare && column.role != ColumnRole::Key
            && column.role != ColumnRole::Ignore && column.role != ColumnRole::Display) {
            result->error = QStringLiteral("Unknown column role.");
            return false;
        }
        if (column.role == ColumnRole::Key && (column.left < 0 || column.right < 0)) {
            result->error = QStringLiteral("A key column must map a column on both sides.");
            return false;
        }
        if (!std::isfinite(column.absoluteTolerance) || column.absoluteTolerance < 0
            || !std::isfinite(column.relativeTolerance) || column.relativeTolerance < 0) {
            result->error = QStringLiteral("Numeric tolerances must be finite and nonnegative.");
            return false;
        }
        if (column.left >= 0)
            usedLeft.insert(column.left);
        if (column.right >= 0)
            usedRight.insert(column.right);
    }

    int unmapped = 0;
    for (int i = 0; i < leftCount; ++i) {
        if (!usedLeft.contains(i)) {
            result->columns.append({i, -1, ColumnRole::Display});
            ++unmapped;
        }
    }
    for (int i = 0; i < rightCount; ++i) {
        if (!usedRight.contains(i)) {
            result->columns.append({-1, i, ColumnRole::Display});
            ++unmapped;
        }
    }
    if (unmapped)
        result->warnings.append(QStringLiteral("%1 unmapped column(s) are shown but not compared.").arg(unmapped));
    return true;
}

struct Pairing
{
    QVector<int> rightForLeft;
    QVector<int> leftForRight;
    QVector<bool> leftDuplicate;
    QVector<bool> rightDuplicate;

    Pairing(int leftCount, int rightCount)
        : rightForLeft(leftCount, -1), leftForRight(rightCount, -1),
          leftDuplicate(leftCount, false), rightDuplicate(rightCount, false) {}

    void pair(int left, int right)
    {
        rightForLeft[left] = right;
        leftForRight[right] = left;
    }
};

void matchExact(const Document &left, const Document &right, const QVector<ColumnRule> &columns,
                const QVector<int> &leftRows, const QVector<int> &rightRows, Pairing *pairing)
{
    QHash<QString, QVector<int>> candidates;
    QHash<QString, int> consumed;
    for (int row : rightRows)
        candidates[signature(right, row, columns, false, false)].append(row);
    for (int row : leftRows) {
        const QString key = signature(left, row, columns, true, false);
        const auto found = candidates.constFind(key);
        if (found == candidates.constEnd())
            continue;
        int &position = consumed[key];
        if (position < found->size())
            pairing->pair(row, found->at(position++));
    }
}

double textSimilarity(const QString &left, const QString &right, qint64 *work)
{
    // Dice similarity of adjacent Unicode code units is content based and
    // bounded. Long cells use a prefix/suffix sample only for alignment; final
    // cell equality always compares the complete original value.
    const auto sample = [](const QString &value) {
        return value.size() <= 512 ? value : value.left(256) + value.right(256);
    };
    const QString a = sample(left);
    const QString b = sample(right);
    *work -= a.size() + b.size();
    if (a.size() < 2 || b.size() < 2)
        return 0;
    QHash<uint, int> pairs;
    for (int i = 1; i < a.size(); ++i)
        ++pairs[(uint(a.at(i - 1).unicode()) << 16) | a.at(i).unicode()];
    int common = 0;
    for (int i = 1; i < b.size(); ++i) {
        const uint pair = (uint(b.at(i - 1).unicode()) << 16) | b.at(i).unicode();
        auto found = pairs.find(pair);
        if (found != pairs.end() && found.value() > 0) {
            --found.value();
            ++common;
        }
    }
    // Distinct strings can have identical bigram multisets. Reserve 1.0 for
    // real cell equality, including numeric equality within the tolerance.
    return std::min(0.99, 2.0 * common / (a.size() + b.size() - 2));
}

double rowSimilarity(const Document &left, const Document &right, int leftRow, int rightRow,
                     const QVector<ColumnRule> &columns, qint64 *work)
{
    double score = 0;
    int count = 0;
    for (const auto &column : columns) {
        if (!participates(column))
            continue;
        --*work;
        if (column.numeric || hasTextRules(column)) {
            if (hasCell(left, leftRow, column.left))
                *work -= left.rows.at(leftRow).at(column.left).size();
            if (hasCell(right, rightRow, column.right))
                *work -= right.rows.at(rightRow).at(column.right).size();
        }
        // Numeric parsing and exact decimal arithmetic are linear in the
        // source length, so charge before doing them for a fuzzy candidate.
        if (*work < 0)
            return -1;
        // 两个短记录都没有这个字段时，不能把它当作一次内容匹配。
        if (!hasCell(left, leftRow, column.left) && !hasCell(right, rightRow, column.right))
            continue;
        ++count;
        if (cellStatus(left, right, leftRow, rightRow, column) == CellStatus::Equal) {
            score += 1;
        } else if (!column.numeric && hasCell(left, leftRow, column.left)
                   && hasCell(right, rightRow, column.right)) {
            score += textSimilarity(comparableText(left.rows.at(leftRow).at(column.left), column),
                                    comparableText(right.rows.at(rightRow).at(column.right), column), work);
        }
        if (*work < 0)
            return -1;
    }
    return count ? score / count : -1;
}

// 大表只在单个已映射列内找双方唯一的值。它们决定先检查哪些候选，
// 真正配对仍须通过整行相似度和相同的阈值。空字段不能作为定位依据。
QVector<int> uniquePartners(const Document &left, const Document &right,
                            const QVector<int> &leftRows, const QVector<int> &rightRows,
                            const ColumnRule &column)
{
    QHash<QString, int> positions;
    QVector<int> partners(leftRows.size(), -1);
    for (int i = 0; i < leftRows.size(); ++i) {
        const int row = leftRows.at(i);
        if (!hasCell(left, row, column.left) || left.rows.at(row).at(column.left).isEmpty())
            continue;
        QString key;
        appendValue(&key, left, row, column.left, column, false);
        auto found = positions.find(key);
        if (found == positions.end()) positions.insert(key, i);
        else found.value() = -1;
    }
    for (const int row : rightRows) {
        if (!hasCell(right, row, column.right) || right.rows.at(row).at(column.right).isEmpty())
            continue;
        QString key;
        appendValue(&key, right, row, column.right, column, false);
        const int index = positions.value(key, -1);
        if (index < 0) continue;
        int &match = partners[index];
        match = match == -1 ? row : -2;
    }
    return partners;
}

void alignContent(const Document &left, const Document &right, const CompareOptions &options,
                  Result *result, Pairing *pairing)
{
    const bool anyCompared = std::any_of(result->columns.cbegin(), result->columns.cend(), participates);
    if (!anyCompared) {
        result->warnings.append(QStringLiteral("No comparison columns are selected; content alignment cannot pair rows."));
        return;
    }
    QVector<int> leftRows;
    QVector<int> rightRows;
    for (int i = 0; i < left.rows.size(); ++i)
        leftRows.append(i);
    for (int i = 0; i < right.rows.size(); ++i)
        rightRows.append(i);
    matchExact(left, right, result->columns, leftRows, rightRows, pairing);
    // Compact the exact matches once. Repeatedly walking already paired
    // rows would otherwise evade the fuzzy pair/work budgets.
    leftRows.erase(std::remove_if(leftRows.begin(), leftRows.end(), [&](int row) {
        return pairing->rightForLeft.at(row) >= 0;
    }), leftRows.end());
    rightRows.erase(std::remove_if(rightRows.begin(), rightRows.end(), [&](int row) {
        return pairing->leftForRight.at(row) >= 0;
    }), rightRows.end());
    if (leftRows.isEmpty() || rightRows.isEmpty())
        return;

    struct Candidate { int left; int right; double score; };
    QVector<Candidate> candidates;
    qint64 remainingWork = 2000000;
    int remainingPairs = 200000;
    bool limitReached = false;
    const auto consider = [&](int l, int r) {
        if (--remainingPairs < 0) {
            limitReached = true;
            return;
        }
        const double score = rowSimilarity(left, right, l, r, result->columns, &remainingWork);
        if (remainingWork < 0) limitReached = true;
        else if (score >= options.minimumSimilarity) candidates.append({l, r, score});
    };
    // 预算可能不足以遍历整个矩阵时，先让靠后的记录也有机会被检查。
    // 每个文本字段最多采样两侧各 512 个字符，另计一次单元格访问。
    QSet<QPair<int, int>> checked;
    const qint64 pairs = qint64(leftRows.size()) * rightRows.size();
    if (pairs > remainingPairs || pairs * result->columns.size() > remainingWork / 1025) {
        for (const auto &column : result->columns) {
            if (limitReached) break;
            if (!participates(column) || column.left < 0 || column.right < 0) continue;
            const auto partners = uniquePartners(left, right, leftRows, rightRows, column);
            for (int i = 0; i < leftRows.size() && !limitReached; ++i) {
                const int l = leftRows.at(i), r = partners.at(i);
                if (r < 0 || checked.contains({l, r})) continue;
                checked.insert({l, r});
                consider(l, r);
            }
        }
    }
    for (int l : leftRows) {
        if (limitReached) break;
        for (int r : rightRows) {
            if (!checked.isEmpty() && checked.contains({l, r})) continue;
            consider(l, r);
            if (limitReached) break;
        }
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate &a, const Candidate &b) {
        if (a.score != b.score)
            return a.score > b.score;
        const int aDistance = std::abs(a.left - a.right);
        const int bDistance = std::abs(b.left - b.right);
        if (aDistance != bDistance)
            return aDistance < bDistance;
        if (a.left != b.left)
            return a.left < b.left;
        return a.right < b.right;
    });
    for (const auto &candidate : candidates) {
        if (pairing->rightForLeft.at(candidate.left) < 0
            && pairing->leftForRight.at(candidate.right) < 0)
            pairing->pair(candidate.left, candidate.right);
    }
    if (limitReached)
        result->warnings.append(QStringLiteral("Content alignment work limit reached; remaining rows are retained as unmatched, without positional fallback."));
}

bool alignKeys(const Document &left, const Document &right, Result *result, Pairing *pairing)
{
    const bool anyKey = std::any_of(result->columns.cbegin(), result->columns.cend(),
        [](const ColumnRule &column) { return column.role == ColumnRole::Key; });
    if (!anyKey) {
        result->error = QStringLiteral("Key alignment requires at least one mapped key column.");
        return false;
    }
    QHash<QString, QVector<int>> leftGroups;
    QHash<QString, QVector<int>> rightGroups;
    QStringList keys;
    QSet<QString> seen;
    const auto add = [&](const Document &document, bool leftSide, QHash<QString, QVector<int>> *groups) {
        for (int row = 0; row < document.rows.size(); ++row) {
            const QString key = signature(document, row, result->columns, leftSide, true);
            (*groups)[key].append(row);
            if (!seen.contains(key)) {
                seen.insert(key);
                keys.append(key);
            }
        }
    };
    add(left, true, &leftGroups);
    add(right, false, &rightGroups);
    const bool tolerant = std::any_of(result->columns.cbegin(), result->columns.cend(),
        [](const ColumnRule &column) {
            return column.role == ColumnRole::Compare && column.numeric && !column.compareFormatting
                && (column.absoluteTolerance > 0 || column.relativeTolerance > 0);
        });
    qint64 toleranceWork = 2000000;
    int tolerancePairs = 200000;
    int duplicateGroups = 0;
    for (const QString &key : keys) {
        const auto leftRows = leftGroups.value(key);
        const auto rightRows = rightGroups.value(key);
        if (leftRows.size() > 1 || rightRows.size() > 1) {
            ++duplicateGroups;
            for (int row : leftRows)
                pairing->leftDuplicate[row] = true;
            for (int row : rightRows)
                pairing->rightDuplicate[row] = true;
        }
        matchExact(left, right, result->columns, leftRows, rightRows, pairing);
        // 数值容差不满足传递性，不能直接编码进哈希键。先保留精确配对，
        // 再在同一重复键内匹配容差下相等的记录，剩余记录保持原顺序。
        if (tolerant && (leftRows.size() > 1 || rightRows.size() > 1)) {
            for (int l : leftRows) {
                if (toleranceWork < 0 || tolerancePairs < 0) break;
                if (pairing->rightForLeft.at(l) >= 0) continue;
                for (int r : rightRows) {
                    if (--tolerancePairs < 0 || toleranceWork < 0) break;
                    if (pairing->leftForRight.at(r) >= 0) continue;
                    if (rowSimilarity(left, right, l, r, result->columns, &toleranceWork) == 1) {
                        pairing->pair(l, r);
                        break;
                    }
                }
            }
        }
        int rightPosition = 0;
        for (int l : leftRows) {
            if (pairing->rightForLeft.at(l) >= 0)
                continue;
            while (rightPosition < rightRows.size()
                   && pairing->leftForRight.at(rightRows.at(rightPosition)) >= 0)
                ++rightPosition;
            if (rightPosition < rightRows.size())
                pairing->pair(l, rightRows.at(rightPosition++));
        }
    }
    if (duplicateGroups)
        result->warnings.append(QStringLiteral("%1 duplicate key group(s): all records retained, equivalent rows first, then source order.").arg(duplicateGroups));
    if (toleranceWork < 0 || tolerancePairs < 0)
        result->warnings.append(QStringLiteral("Duplicate key tolerance work limit reached. Remaining records use source order."));
    return true;
}

void appendRow(const Document &left, const Document &right, int leftIndex, int rightIndex,
               const Pairing &pairing, Result *result)
{
    Row row;
    row.left = leftIndex;
    row.right = rightIndex;
    row.duplicateKey = (leftIndex >= 0 && pairing.leftDuplicate.at(leftIndex))
        || (rightIndex >= 0 && pairing.rightDuplicate.at(rightIndex));
    row.status = leftIndex < 0 ? RowStatus::RightOnly
        : rightIndex < 0 ? RowStatus::LeftOnly : RowStatus::Equal;
    for (const auto &column : result->columns) {
        const auto status = cellStatus(left, right, leftIndex, rightIndex, column);
        row.cells.append(status);
        if (status == CellStatus::Ignored) {
            ++result->statistics.ignoredCells;
        } else if (status == CellStatus::Different || status == CellStatus::LeftOnly
                   || status == CellStatus::RightOnly) {
            ++result->statistics.differentCells;
            if (row.status == RowStatus::Equal)
                row.status = RowStatus::Different;
        }
    }
    switch (row.status) {
    case RowStatus::Equal: ++result->statistics.equalRows; break;
    case RowStatus::Different: ++result->statistics.differentRows; break;
    case RowStatus::LeftOnly: ++result->statistics.leftOnlyRows; break;
    case RowStatus::RightOnly: ++result->statistics.rightOnlyRows; break;
    }
    if (row.status != RowStatus::Equal)
        result->differences.append(result->rows.size());
    result->rows.append(row);
}

void materialize(const Document &left, const Document &right, const Pairing &pairing, Result *result)
{
    // Anchor inserted right rows before their next matched right row. This
    // keeps ordinary inserts beside their neighbors while allowing reorders;
    // all paired/left-only rows preserve left source order.
    QVector<QVector<int>> insertBefore(left.rows.size());
    QVector<int> trailing;
    int nextLeft = -1;
    for (int r = right.rows.size() - 1; r >= 0; --r) {
        if (pairing.leftForRight.at(r) >= 0)
            nextLeft = pairing.leftForRight.at(r);
        else if (nextLeft >= 0)
            insertBefore[nextLeft].append(r);
        else
            trailing.append(r);
    }
    for (int l = 0; l < left.rows.size(); ++l) {
        const auto &insertions = insertBefore.at(l);
        for (auto it = insertions.crbegin(); it != insertions.crend(); ++it)
            appendRow(left, right, -1, *it, pairing, result);
        appendRow(left, right, l, pairing.rightForLeft.at(l), pairing, result);
    }
    for (auto it = trailing.crbegin(); it != trailing.crend(); ++it)
        appendRow(left, right, -1, *it, pairing, result);
}

} // namespace

Result compare(const Document &left, const Document &right, const CompareOptions &options)
{
    Result result;
    if (!std::isfinite(options.minimumSimilarity) || options.minimumSimilarity < 0
        || options.minimumSimilarity > 1) {
        result.error = QStringLiteral("Minimum content similarity must be between 0 and 1.");
        return result;
    }
    if (!mapColumns(left, right, options, &result))
        return result;
    const bool anyCompared = std::any_of(result.columns.cbegin(), result.columns.cend(), participates);
    if (!anyCompared && !left.rows.isEmpty() && !right.rows.isEmpty()) {
        result.error = QStringLiteral("No columns selected for comparison; map at least one comparison column.");
        return result;
    }
    constexpr qint64 maximumResultCells = 4000000;
    if (qint64(std::max(left.rows.size(), right.rows.size())) * result.columns.size() > maximumResultCells) {
        result.error = QStringLiteral("Table comparison exceeds the 4,000,000 result-cell limit; select a smaller data set.");
        return result;
    }
    int invalidNumericCells = 0;
    for (const auto &column : result.columns) {
        if (!participates(column) || !column.numeric)
            continue;
        Decimal value;
        for (int row = 0; row < left.rows.size(); ++row) {
            if (hasCell(left, row, column.left) && !number(left.rows.at(row).at(column.left), &value))
                ++invalidNumericCells;
        }
        for (int row = 0; row < right.rows.size(); ++row) {
            if (hasCell(right, row, column.right) && !number(right.rows.at(row).at(column.right), &value))
                ++invalidNumericCells;
        }
    }
    if (invalidNumericCells)
        result.warnings.append(QStringLiteral("%1 numeric cell(s) are not finite locale-neutral numbers; those values are compared as literal text.").arg(invalidNumericCells));
    Pairing pairing(left.rows.size(), right.rows.size());
    switch (options.alignment) {
    case RowAlignment::Position:
        for (int i = 0; i < std::min(left.rows.size(), right.rows.size()); ++i)
            pairing.pair(i, i);
        break;
    case RowAlignment::Content:
        alignContent(left, right, options, &result, &pairing);
        break;
    case RowAlignment::Key:
        if (!alignKeys(left, right, &result, &pairing))
            return result;
        break;
    default:
        result.error = QStringLiteral("Unknown row alignment mode.");
        return result;
    }
    const int unmatchedRight = std::count(pairing.leftForRight.cbegin(), pairing.leftForRight.cend(), -1);
    if (qint64(left.rows.size() + unmatchedRight) * result.columns.size() > maximumResultCells) {
        result.error = QStringLiteral("Table comparison exceeds the 4,000,000 result-cell limit; select a smaller data set.");
        return result;
    }
    materialize(left, right, pairing, &result);
    return result;
}

namespace {

class DifferenceCsvWriter
{
public:
    explicit DifferenceCsvWriter(qint64 maximumCharacters)
        : m_limit(qBound<qint64>(0, maximumCharacters, MaximumDifferenceClipboardCharacters))
    {}

    bool append(QLatin1String value)
    {
        if (value.size() > remaining()) return false;
        m_csv.append(value);
        return true;
    }

    bool append(const QString &value)
    {
        if (value.size() > remaining()) return false;
        m_csv.append(value);
        return true;
    }

    bool append(QChar value)
    {
        if (!remaining()) return false;
        m_csv.append(value);
        return true;
    }

    bool comma() { return append(QLatin1Char(',')); }

    bool indexField(int index)
    {
        return index < 0 || append(QString::number(qint64(index) + 1));
    }

    bool presentField(bool present)
    {
        return append(QLatin1Char(present ? '1' : '0'));
    }

    bool headerField(const Document &document, int column)
    {
        if (column < 0) return true;
        if (column < document.headers.size())
            return textField(document.headers.at(column));
        return textField(QStringLiteral("Column %1").arg(column + 1));
    }

    bool textField(const QString &value)
    {
        // The opening/closing CSV quotes, text: prefix, and doubled JSON
        // string quotes require at least eleven extra characters. Check the
        // lower bound before touching a potentially very long source field.
        if (qint64(value.size()) + 11 > remaining()
            || !append(QLatin1String("\"text:\"\""))) return false;
        // Stream a JSON string directly into the quoted CSV field. Each
        // appended fragment is checked against the final-character budget;
        // there is no separate JSON/CSV copy of a large field or report.
        for (const QChar c : value) {
            switch (c.unicode()) {
            case '"':
                if (!append(QLatin1Char('\\')) || !append(QLatin1String("\"\""))) return false;
                break;
            case '\\':
                if (!append(QLatin1String("\\\\"))) return false;
                break;
            case '\b':
                if (!append(QLatin1String("\\b"))) return false;
                break;
            case '\f':
                if (!append(QLatin1String("\\f"))) return false;
                break;
            case '\n':
                if (!append(QLatin1String("\\n"))) return false;
                break;
            case '\r':
                if (!append(QLatin1String("\\r"))) return false;
                break;
            case '\t':
                if (!append(QLatin1String("\\t"))) return false;
                break;
            default:
                // Keep actual record boundaries unambiguous. Escape UTF-16
                // surrogates as JSON code units so supplementary characters
                // remain reversible through the JSON decoder.
                if (c.unicode() < 0x20 || c.unicode() == 0x2028 || c.unicode() == 0x2029
                    || c.isHighSurrogate() || c.isLowSurrogate()) {
                    if (!hexEscape(c.unicode())) return false;
                } else if (!append(c)) return false;
                break;
            }
        }
        return append(QLatin1String("\"\"\""));
    }

    QString take() { return std::move(m_csv); }

private:
    qint64 remaining() const { return m_limit - m_csv.size(); }

    bool hexEscape(ushort value)
    {
        static const char digits[] = "0123456789abcdef";
        return append(QLatin1String("\\u"))
            && append(QLatin1Char(digits[(value >> 12) & 15]))
            && append(QLatin1Char(digits[(value >> 8) & 15]))
            && append(QLatin1Char(digits[(value >> 4) & 15]))
            && append(QLatin1Char(digits[value & 15]));
    }

    QString m_csv;
    qint64 m_limit;
};

QLatin1String reportRowStatus(RowStatus status)
{
    switch (status) {
    case RowStatus::Different: return QLatin1String("changed");
    case RowStatus::LeftOnly: return QLatin1String("left_only");
    case RowStatus::RightOnly: return QLatin1String("right_only");
    case RowStatus::Equal: return QLatin1String("equal");
    }
    return QLatin1String("");
}

// Empty for cells that do not represent a semantic difference.
QLatin1String reportCellStatus(CellStatus status)
{
    switch (status) {
    case CellStatus::Different: return QLatin1String("different");
    case CellStatus::LeftOnly: return QLatin1String("left_only");
    case CellStatus::RightOnly: return QLatin1String("right_only");
    default: return QLatin1String("");
    }
}

} // namespace

bool differenceReportCsv(const Document &left, const Document &right,
                         const Result &result, QString *output, QString *error,
                         qint64 maximumCharacters)
{
    const auto fail = [error](const QString &reason) {
        if (error) *error = reason;
        return false;
    };
    const auto sizeFailure = [&]() {
        return fail(QStringLiteral("Table difference report exceeds the size limit."));
    };
    const auto invalidResult = [&]() {
        return fail(QStringLiteral("Table difference report requires a valid comparison."));
    };
    if (!output || !result.ok()) return invalidResult();
    const int leftColumns = left.columnCount(), rightColumns = right.columnCount();
    for (const auto &column : result.columns)
        if (column.left < -1 || column.left >= leftColumns
            || column.right < -1 || column.right >= rightColumns
            || (column.left < 0 && column.right < 0))
            return invalidResult();

    DifferenceCsvWriter writer(maximumCharacters);
    if (!writer.append(QLatin1String(
            "record_kind,row_status,cell_status,left_record_1based,right_record_1based,"
            "left_column_1based,right_column_1based,left_header_text_json,right_header_text_json,"
            "left_cell_present,right_cell_present,left_value_text_json,right_value_text_json,duplicate_key\r\n")))
        return sizeFailure();
    const auto writeRecord = [&](const Row &row, const ColumnRule *mapping,
                                 QLatin1String cellStatus, bool leftPresent, bool rightPresent) {
        const int lc = mapping ? mapping->left : -1;
        const int rc = mapping ? mapping->right : -1;
        return writer.append(mapping ? QLatin1String("cell,") : QLatin1String("row,"))
            && writer.append(reportRowStatus(row.status)) && writer.comma()
            && writer.append(cellStatus) && writer.comma()
            && writer.indexField(row.left) && writer.comma()
            && writer.indexField(row.right) && writer.comma()
            && writer.indexField(lc) && writer.comma()
            && writer.indexField(rc) && writer.comma()
            && writer.headerField(left, lc) && writer.comma()
            && writer.headerField(right, rc) && writer.comma()
            && writer.presentField(leftPresent) && writer.comma()
            && writer.presentField(rightPresent) && writer.comma()
            && (!leftPresent || writer.textField(left.rows.at(row.left).at(lc))) && writer.comma()
            && (!rightPresent || writer.textField(right.rows.at(row.right).at(rc))) && writer.comma()
            && writer.append(row.duplicateKey ? QLatin1String("true") : QLatin1String("false"))
            && writer.append(QLatin1String("\r\n"));
    };

    for (const auto &row : result.rows) {
        if (row.left < -1 || row.left >= left.rows.size()
            || row.right < -1 || row.right >= right.rows.size()
            || (row.left < 0 && row.right < 0)
            || row.cells.size() != result.columns.size()
            || reportRowStatus(row.status).isEmpty())
            return invalidResult();
        if (row.status == RowStatus::Equal) continue;
        bool emittedCell = false;
        for (int c = 0; c < row.cells.size(); ++c) {
            const auto status = row.cells.at(c);
            const auto token = reportCellStatus(status);
            if (token.isEmpty()) continue;
            const auto &column = result.columns.at(c);
            if (!participates(column)) return invalidResult();
            const bool lp = hasCell(left, row.left, column.left);
            const bool rp = hasCell(right, row.right, column.right);
            if ((status == CellStatus::Different && !(lp && rp))
                || (status == CellStatus::LeftOnly && (!lp || rp))
                || (status == CellStatus::RightOnly && (lp || !rp)))
                return invalidResult();
            if (!writeRecord(row, &column, token, lp, rp)) return sizeFailure();
            emittedCell = true;
        }
        if (!emittedCell) {
            // A one-sided row can have only Display/Ignore columns (or no
            // present participating cells). Keep explicit evidence of it.
            if (row.status != RowStatus::LeftOnly && row.status != RowStatus::RightOnly)
                return invalidResult();
            if (!writeRecord(row, nullptr, QLatin1String(""), false, false)) return sizeFailure();
        }
    }
    *output = writer.take();
    if (error) error->clear();
    return true;
}

QString rowStatusLabel(RowStatus status)
{
    switch (status) {
    case RowStatus::Equal: return QStringLiteral("相同");
    case RowStatus::Different: return QStringLiteral("内容不同");
    case RowStatus::LeftOnly: return QStringLiteral("仅左");
    case RowStatus::RightOnly: return QStringLiteral("仅右");
    }
    return QStringLiteral("未知");
}

} // namespace LqCompare::Table
