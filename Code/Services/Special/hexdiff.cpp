#include "hexdiff.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QTemporaryFile>
#include <QtEndian>
#include <algorithm>
#include <limits>

namespace LqCompare { namespace Hex {
namespace {
bool fail(QString *error, const QString &message)
{
    if (error) *error = message;
    return false;
}
}
struct Comparison::Data {
    QString leftPath, rightPath;
    qint64 leftSize = 0, rightSize = 0;
    qint64 changedBytes = 0, regions = 0, first = -1, last = -1;
    QByteArray bits;
    QTemporaryFile leftSnapshot{QDir::tempPath() + QStringLiteral("/lqcompare-hex-XXXXXX")};
    QTemporaryFile rightSnapshot{QDir::tempPath() + QStringLiteral("/lqcompare-hex-XXXXXX")};
};
Comparison::Comparison() = default;
Comparison::~Comparison() = default;
Comparison::Comparison(Comparison &&) noexcept = default;
Comparison &Comparison::operator=(Comparison &&) noexcept = default;

bool Comparison::load(const QString &left, const QString &right, QString *error)
{
    auto next = std::make_unique<Data>();
    QFile leftFile(left), rightFile(right);
    const QFileInfo leftInfo(left), rightInfo(right);
    if (left.isEmpty() || right.isEmpty())
        return fail(error, QStringLiteral("Choose both binary files before comparing."));
    for (QFile *file : {&leftFile, &rightFile}) {
        const QFileInfo info(file->fileName());
        if (!info.isFile()) return fail(error, QStringLiteral("Not a regular binary file: %1").arg(file->fileName()));
        if (info.size() > MaximumFileBytes)
            return fail(error, QStringLiteral("Binary file exceeds the 512 MiB per-file limit: %1 (%2 bytes)")
                        .arg(file->fileName()).arg(info.size()));
        if (!file->open(QIODevice::ReadOnly))
            return fail(error, QStringLiteral("Cannot open %1: %2").arg(file->fileName(), file->errorString()));
    }
    const QDateTime leftModified = leftInfo.lastModified();
    const QDateTime rightModified = rightInfo.lastModified();
    next->leftPath = leftInfo.absoluteFilePath();
    next->rightPath = rightInfo.absoluteFilePath();
    next->leftSize = leftFile.size();
    next->rightSize = rightFile.size();
    const qint64 total = qMax(next->leftSize, next->rightSize);
    if (total > MaximumFileBytes)
        return fail(error, QStringLiteral("A binary file grew beyond the 512 MiB limit while opening."));
    if (!next->leftSnapshot.open() || !next->rightSnapshot.open())
        return fail(error, QStringLiteral("Cannot create temporary binary snapshots. Check free space and temporary-directory permissions."));
    next->bits = QByteArray(int((total + 7) / 8), '\0');
    bool previousChanged = false;
    for (qint64 base = 0; base < total; base += MaximumReadBytes) {
        const int count = int(qMin<qint64>(MaximumReadBytes, total - base));
        const int leftCount = int(qBound<qint64>(0, next->leftSize - base, count));
        const int rightCount = int(qBound<qint64>(0, next->rightSize - base, count));
        const QByteArray a = leftFile.read(leftCount), b = rightFile.read(rightCount);
        if (a.size() != leftCount || b.size() != rightCount)
            return fail(error, QStringLiteral("A binary file changed or could not be read completely. Reload both files."));
        if (next->leftSnapshot.write(a) != a.size() || next->rightSnapshot.write(b) != b.size())
            return fail(error, QStringLiteral("Cannot write temporary binary snapshots. Check available disk space."));
        if (a.size() == b.size() && a == b) {
            previousChanged = false;
            continue;
        }
        for (int i = 0; i < count; ++i) {
            const bool changed = i >= a.size() || i >= b.size() || a.at(i) != b.at(i);
            if (changed) {
                const qint64 pos = base + i;
                next->bits[int(pos / 8)] = char(uchar(next->bits.at(int(pos / 8))) | (1u << (pos % 8)));
                ++next->changedBytes;
                if (!previousChanged) ++next->regions;
                if (next->first < 0) next->first = pos;
                next->last = pos;
            }
            previousChanged = changed;
        }
    }
    if (!next->leftSnapshot.flush() || !next->rightSnapshot.flush())
        return fail(error, QStringLiteral("Cannot flush temporary binary snapshots. Check available disk space."));
    const QFileInfo finalLeft(left), finalRight(right);
    if (leftFile.size() != next->leftSize || rightFile.size() != next->rightSize ||
        finalLeft.lastModified() != leftModified || finalRight.lastModified() != rightModified)
        return fail(error, QStringLiteral("A source file changed during comparison. Reload both files."));
    m_data = std::move(next);
    if (error) error->clear();
    return true;
}
bool Comparison::isLoaded() const { return bool(m_data); }
QString Comparison::path(bool left) const { return !m_data ? QString() : left ? m_data->leftPath : m_data->rightPath; }
qint64 Comparison::size(bool left) const { return !m_data ? 0 : left ? m_data->leftSize : m_data->rightSize; }
qint64 Comparison::extent() const { return qMax(size(true), size(false)); }
qint64 Comparison::differentBytes() const { return m_data ? m_data->changedBytes : 0; }
qint64 Comparison::differenceRegions() const { return m_data ? m_data->regions : 0; }
qint64 Comparison::bitmapBytes() const { return m_data ? m_data->bits.size() : 0; }
bool Comparison::differs(qint64 offset) const
{
    return m_data && offset >= 0 && offset < extent() &&
        (uchar(m_data->bits.at(int(offset / 8))) & (1u << (offset % 8)));
}
QByteArray Comparison::read(bool left, qint64 offset, int length, QString *error) const
{
    if (!m_data || offset < 0 || offset > size(left) || length < 0 || length > MaximumReadBytes) {
        fail(error, QStringLiteral("Invalid binary page request (maximum 1 MiB)."));
        return {};
    }
    auto &file = left ? m_data->leftSnapshot : m_data->rightSnapshot;
    const qint64 expected = qMin<qint64>(length, size(left) - offset);
    if (!file.seek(offset)) {
        fail(error, QStringLiteral("Cannot seek binary snapshot: %1").arg(file.errorString()));
        return {};
    }
    QByteArray bytes = file.read(expected);
    if (bytes.size() != expected) {
        fail(error, QStringLiteral("Cannot read binary snapshot: %1").arg(file.errorString()));
        return {};
    }
    if (error) error->clear();
    return bytes;
}
qint64 Comparison::findBit(qint64 from, bool value, bool forward) const
{
    if (!m_data || from < 0 || from >= extent()) return -1;
    const qint64 step = forward ? 1 : -1;
    qint64 pos = from;
    while (pos >= 0 && pos < extent()) {
        const uchar byte = uchar(m_data->bits.at(int(pos / 8)));
        if ((value && byte == 0) || (!value && byte == 255)) {
            pos = forward ? (pos / 8 + 1) * 8 : (pos / 8) * 8 - 1;
            continue;
        }
        if (bool(byte & (1u << (pos % 8))) == value) return pos;
        pos += step;
    }
    return -1;
}
Difference Comparison::differenceAt(qint64 offset) const
{
    if (!differs(offset)) return {};
    const qint64 start = findBit(offset, false, false) + 1;
    const qint64 nextEqual = findBit(offset, false, true);
    const qint64 end = nextEqual < 0 ? extent() : nextEqual;
    return {start, end - start};
}
Difference Comparison::firstDifference() const { return differenceAt(m_data ? m_data->first : -1); }
Difference Comparison::lastDifference() const { return differenceAt(m_data ? m_data->last : -1); }
Difference Comparison::nextDifference(qint64 offset) const
{
    if (offset < -1 || offset >= extent()) return {};
    const Difference current = differenceAt(offset);
    const qint64 start = current.isValid() ? current.offset + current.length : offset + 1;
    return differenceAt(findBit(qMax<qint64>(0, start), true, true));
}
Difference Comparison::previousDifference(qint64 offset) const
{
    if (offset <= 0 || offset > extent()) return {};
    const Difference current = differenceAt(offset);
    const qint64 start = current.isValid() ? current.offset - 1 : offset - 1;
    return differenceAt(findBit(qMin(extent() - 1, start), true, false));
}
namespace {
// 短区间按最少字节编辑次数对齐。大区间先通过两侧唯一的连续八字节定位，
// 保留位置递增的锚点，逐段计算，避免全文件二次方内存开销。
class ByteAligner {
public:
    ByteAligner(const QByteArray &a, const QByteArray &b, qint64 prefix)
        : left(a), right(b), base(prefix) {}

    AlignedChanges run()
    {
        if (qint64(left.size()) * right.size() <= MaxCells) {
            gap(0, left.size(), 0, right.size());
            return result;
        }
        result.approximate = true;
        int pa = 0, pb = 0;
        for (const auto &match : anchors()) {
            if (match.first < pa || match.second < pb) continue;
            gap(pa, match.first - pa, pb, match.second - pb);
            pa = match.first + KeyBytes;
            pb = match.second + KeyBytes;
        }
        gap(pa, left.size() - pa, pb, right.size() - pb);
        return result;
    }

private:
    static constexpr int KeyBytes = 8;
    static constexpr int MaxCells = 262144;
    int budget = 4 * 1024 * 1024;
    const QByteArray &left, &right;
    qint64 base;
    AlignedChanges result;
    AlignedRange previous{};

    QVector<QPair<int, int>> anchors() const
    {
        const bool reverse = left.size() > right.size();
        const auto &sample = reverse ? right : left;
        const auto &target = reverse ? left : right;
        constexpr int step = 32;
        if (sample.size() < KeyBytes) return {};
        struct Position { int sample = -1, target = -1; };
        QHash<quint64, Position> locations;
        locations.reserve(sample.size() / step + 1);
        for (int i = 0; i + KeyBytes <= sample.size(); i += step) {
            auto &position = locations[qFromLittleEndian<quint64>(sample.constData() + i)];
            position.sample = position.sample == -1 ? i : -2;
        }
        for (int j = 0; j + KeyBytes <= target.size(); ++j) {
            auto pos = locations.find(qFromLittleEndian<quint64>(target.constData() + j));
            if (pos == locations.end() || pos->sample < 0) continue;
            pos->target = pos->target == -1 ? j : -2;
        }
        QVector<QPair<int, int>> candidates;
        QVector<int> tails, parents;
        for (int i = 0; i + KeyBytes <= sample.size(); i += step) {
            const auto pos = locations.value(qFromLittleEndian<quint64>(sample.constData() + i));
            if (pos.sample != i || pos.target < 0) continue;
            const auto it = std::lower_bound(tails.begin(), tails.end(), pos.target,
                [&candidates](int index, int value) { return candidates.at(index).second < value; });
            parents.append(it == tails.begin() ? -1 : *(it - 1));
            if (it == tails.end()) tails.append(candidates.size());
            else *it = candidates.size();
            candidates.append({i, pos.target});
        }
        QVector<QPair<int, int>> matches(tails.size());
        if (tails.isEmpty()) return matches;
        int index = tails.last();
        for (int i = matches.size() - 1; i >= 0; --i) {
            auto pair = candidates.at(index);
            if (reverse) std::swap(pair.first, pair.second);
            matches[i] = pair;
            index = parents.at(index);
        }
        return matches;
    }

    void add(int a, int n, int b, int m)
    {
        if (!n && !m) return;
        if (!n) result.inserted += m;
        else if (!m) result.deleted += n;
        else result.modified += n;
        const bool extend = result.totalRanges > 0 && previous.leftOffset + previous.leftLength == base + a
            && previous.rightOffset + previous.rightLength == base + b
            && (previous.leftLength == 0) == (n == 0) && (previous.rightLength == 0) == (m == 0);
        if (extend) {
            previous.leftLength += n;
            previous.rightLength += m;
            if (result.totalRanges <= Comparison::MaximumAlignedRanges) result.ranges.last() = previous;
        } else {
            previous = {base + a, n, base + b, m};
            ++result.totalRanges;
            if (result.totalRanges <= Comparison::MaximumAlignedRanges) result.ranges.append(previous);
        }
    }

    // 重复数据可能没有唯一锚点。对两个对角线累计匹配数，在线性时间内找出
    // 最能解释长度差的一次增删；仍有不确定的配对时明确提示。
    void approximateGap(int a, int n, int b, int m)
    {
        const int common = qMin(n, m), extraA = n - common, extraB = m - common;
        int best = 0, score = 0, split = 0;
        if (n != m) {
            for (int i = 0; i < common; ++i) {
                score += left.at(a + i) == right.at(b + i);
                score -= left.at(a + i + extraA) == right.at(b + i + extraB);
                if (score > best) { best = score; split = i + 1; }
            }
        }
        for (int i = 0; i < split; ++i)
            if (left.at(a + i) != right.at(b + i)) add(a + i, 1, b + i, 1);
        add(a + split, extraA, b + split, extraB);
        for (int i = split; i < common; ++i)
            if (left.at(a + extraA + i) != right.at(b + extraB + i))
                add(a + extraA + i, 1, b + extraB + i, 1);
    }

    void gap(int a, int n, int b, int m)
    {
        while (n && m && left.at(a) == right.at(b)) { ++a; ++b; --n; --m; }
        while (n && m && left.at(a + n - 1) == right.at(b + m - 1)) { --n; --m; }
        if (!n || !m) { add(a, n, b, m); return; }
        const qint64 cells = qint64(n) * m;
        if (cells > MaxCells || cells > budget) { approximateGap(a, n, b, m); return; }
        budget -= int(cells);
        const int stride = m + 1;
        QVector<int> matrix((n + 1) * stride);
        const auto cost = [&](int i, int j) -> int & { return matrix[i * stride + j]; };
        for (int i = 0; i <= n; ++i) cost(i, m) = n - i;
        for (int j = 0; j <= m; ++j) cost(n, j) = m - j;
        for (int i = n - 1; i >= 0; --i) {
            for (int j = m - 1; j >= 0; --j) {
                const int diagonal = cost(i + 1, j + 1) + (left.at(a + i) != right.at(b + j));
                cost(i, j) = qMin(diagonal, 1 + qMin(cost(i + 1, j), cost(i, j + 1)));
            }
        }
        int i = 0, j = 0;
        while (i < n && j < m) {
            if (left.at(a + i) == right.at(b + j)) { ++i; ++j; continue; }
            const int next = cost(i, j) - 1;
            const bool canInsert = cost(i, j + 1) == next;
            const bool canDelete = cost(i + 1, j) == next;
            if (canInsert && m - j > n - i) {
                add(a + i, 0, b + j, 1);
                ++j;
            } else if (canDelete && (n - i > m - j || cost(i + 1, j + 1) != next)) {
                add(a + i, 1, b + j, 0);
                ++i;
            } else if (cost(i + 1, j + 1) == next) {
                add(a + i, 1, b + j, 1);
                ++i; ++j;
            } else {
                add(a + i, 0, b + j, 1);
                ++j;
            }
        }
        add(a + i, n - i, b + j, m - j);
    }
};
}

AlignedChanges Comparison::alignedChanges(QString *error) const
{
    if (error) error->clear();
    if (!m_data) {
        fail(error, QStringLiteral("Open two binary snapshots first."));
        return {};
    }
    if (m_data->first < 0) return {};
    // 先从末尾剥离完全相同的后缀，单段插删即便跨页也不需载入整个文件。
    const qint64 start = m_data->first;
    qint64 a = size(true), b = size(false);
    if (a == b) {
        a = b = m_data->last + 1;
    } else {
        while (qMin(a, b) > start) {
            const int count = int(qMin<qint64>(MaximumReadBytes, qMin(a, b) - start));
            const auto x = read(true, a - count, count, error);
            if (x.size() != count) return {};
            const auto y = read(false, b - count, count, error);
            if (y.size() != count) return {};
            int k = count;
            while (k > 0 && x.at(k - 1) == y.at(k - 1)) --k;
            a -= count - k;
            b -= count - k;
            if (k) break;
        }
    }
    if (a == start || b == start) {
        AlignedChanges result;
        result.ranges.append({start, a - start, start, b - start});
        result.deleted = a - start;
        result.inserted = b - start;
        result.totalRanges = 1;
        return result;
    }
    if (qMax(a, b) - start > MaximumAlignedWindow) {
        fail(error, QStringLiteral("Aligned review supports up to 8 MiB per side between matching ends. Absolute offsets remain available."));
        return {};
    }
    const auto window = [&](bool side, qint64 end) {
        QByteArray bytes;
        bytes.reserve(int(end - start));
        for (qint64 i = start; i < end; i += MaximumReadBytes) {
            const int count = int(qMin<qint64>(end - i, MaximumReadBytes));
            const auto part = read(side, i, count, error);
            if (part.size() != count) return QByteArray();
            bytes.append(part);
        }
        return bytes;
    };
    const auto x = window(true, a);
    if (x.isEmpty()) return {};
    const auto y = window(false, b);
    if (y.isEmpty()) return {};
    return ByteAligner(x, y, start).run();
}

bool Comparison::parseOffset(const QString &text, qint64 *offset, QString *error)
{
    QString value = text.trimmed();
    int base = 10;
    if (value.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive)) { base = 16; value.remove(0, 2); }
    if (value.isEmpty() || !offset) return fail(error, QStringLiteral("Enter a decimal offset or a hexadecimal offset beginning with 0x."));
    for (QChar c : value) {
        const bool digit = c >= QLatin1Char('0') && c <= QLatin1Char('9');
        const bool hex = base == 16 && ((c >= QLatin1Char('a') && c <= QLatin1Char('f')) || (c >= QLatin1Char('A') && c <= QLatin1Char('F')));
        if (!digit && !hex) return fail(error, QStringLiteral("Invalid byte offset. Use decimal digits or 0x-prefixed hexadecimal."));
    }
    bool ok = false;
    const qulonglong parsed = value.toULongLong(&ok, base);
    if (!ok || parsed > qulonglong(std::numeric_limits<qint64>::max()))
        return fail(error, QStringLiteral("Byte offset is too large."));
    *offset = qint64(parsed);
    if (error) error->clear();
    return true;
}
} }
