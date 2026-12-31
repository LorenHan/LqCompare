#ifndef LQCOMPARE_INTRALINE_H
#define LQCOMPARE_INTRALINE_H

#include <QString>
#include <QTextBoundaryFinder>
#include <QVector>

namespace LqCompare::Text {

// 下标和长度与 QTextCursor 一致。单侧长度为零表示另一侧有新增或删除。
struct InlineChange {
    int leftStart, leftLength, rightStart, rightLength;
};

struct InlineResult {
    QVector<InlineChange> changes;
    bool limited = false;
};

namespace InlineDetail {

// 超长行不分配整行字素表，只保留能直接确认边界的公共部分。
inline bool simpleBoundary(const QString &text, int i)
{
    if (i == 0 || i == text.size()) return true;
    const auto simple = [](QChar ch) {
        return ch.unicode() < 128 || (ch.script() == QChar::Script_Han && ch.isLetter());
    };
    const QChar a = text.at(i - 1), b = text.at(i);
    return simple(a) && simple(b) && (a != '\r' || b != '\n');
}

// Qt 5 可能在零宽连接符后断开，整个表情需要作为一个字素显示。
inline bool joined(const QString &text, int pos)
{
    return pos > 0 && pos < text.size()
        && (text.at(pos - 1) == QChar(0x200d) || text.at(pos) == QChar(0x200d));
}

inline bool boundary(const QString &text, QTextBoundaryFinder &finder, int position)
{
    finder.setPosition(position);
    return finder.isAtBoundary() && !joined(text, position);
}

inline QVector<int> offsets(const QString &text, QTextBoundaryFinder &finder, int begin, int end)
{
    QVector<int> positions;
    positions.reserve(end - begin + 1);
    positions.append(begin);
    finder.setPosition(begin);
    while (finder.position() < end) {
        const int next = finder.toNextBoundary();
        if (!joined(text, next)) positions.append(next);
    }
    return positions;
}

// 合并夹在同一标识符内部的孤立字母，保留分隔符和表达式边界。
inline bool internalLetter(const QString &text, int i)
{
    return i > 0 && i + 1 < text.size() && text.at(i).unicode() < 128 && text.at(i).isLetter()
        && text.at(i - 1).isLetter() && text.at(i + 1).isLetter();
}

// 同一数字中错位匹配的数位不单独展示，例如 64 到 96 中的 6。
// 原位相同的数位仍是边界，例如 123 到 426 中的 2。
inline bool shiftedDigits(const InlineChange &last, const InlineChange &next,
                          const QString &left, const QString &right)
{
    if (last.leftLength == last.rightLength) return false;
    const int size = next.leftStart + next.leftLength - last.leftStart;
    if (size != next.rightStart + next.rightLength - last.rightStart) return false;
    for (int i = 0; i < size; ++i) {
        if (!left.at(last.leftStart + i).isDigit() || !right.at(last.rightStart + i).isDigit())
            return false;
    }
    return true;
}

inline void append(QVector<InlineChange> &changes, const InlineChange &next,
                   const QString &left, const QString &right)
{
    if (!changes.isEmpty()) {
        auto &last = changes.last();
        const int a = last.leftStart + last.leftLength;
        const int b = last.rightStart + last.rightLength;
        if ((a == next.leftStart && b == next.rightStart)
            || shiftedDigits(last, next, left, right)
            || (a + 1 == next.leftStart && b + 1 == next.rightStart
                && internalLetter(left, a) && internalLetter(right, b))) {
            last.leftLength = next.leftStart + next.leftLength - last.leftStart;
            last.rightLength = next.rightStart + next.rightLength - last.rightStart;
            return;
        }
    }
    changes.append(next);
}

} // namespace InlineDetail

inline InlineResult inlineChanges(const QString &left, const QString &right)
{
    if (left == right) return {};
    int begin = 0, suffix = 0;
    const int shorter = qMin(left.size(), right.size());
    while (begin < shorter && left.at(begin) == right.at(begin)) ++begin;
    while (suffix < shorter - begin
           && left.at(left.size() - suffix - 1) == right.at(right.size() - suffix - 1)) ++suffix;

    const auto middle = [&](bool limited) {
        return InlineResult{{{begin, left.size() - begin - suffix,
                              begin, right.size() - begin - suffix}}, limited};
    };
    if (qMax(left.size(), right.size()) > 1024 * 1024) {
        while (begin && (!InlineDetail::simpleBoundary(left, begin)
                         || !InlineDetail::simpleBoundary(right, begin))) --begin;
        while (suffix && (!InlineDetail::simpleBoundary(left, left.size() - suffix)
                          || !InlineDetail::simpleBoundary(right, right.size() - suffix))) --suffix;
        return middle(true);
    }
    if (shorter == 0) return middle(false);

    // 公共前缀可能只含代理对的一半，或在组合重音、连字表情内部结束。
    QTextBoundaryFinder a(QTextBoundaryFinder::Grapheme, left);
    QTextBoundaryFinder b(QTextBoundaryFinder::Grapheme, right);
    while (begin && (!InlineDetail::boundary(left, a, begin)
                     || !InlineDetail::boundary(right, b, begin))) --begin;
    while (suffix && (!InlineDetail::boundary(left, a, left.size() - suffix)
                      || !InlineDetail::boundary(right, b, right.size() - suffix))) --suffix;
    if (shorter == begin + suffix) return middle(false);
    // 中段长度与下方字素比较共用上限，避免稀疏标点编辑被合并成整段。
    constexpr int maximumWork = 262144;
    if (qMax(left.size(), right.size()) - begin - suffix > maximumWork) return middle(true);

    const auto l = InlineDetail::offsets(left, a, begin, left.size() - suffix);
    const auto r = InlineDetail::offsets(right, b, begin, right.size() - suffix);
    const int n = l.size() - 1, m = r.size() - 1;
    // 有界 Myers。第 d 层的 i 表示删除了 i 个、插入了 d-i 个字素。
    // 只存可达对角线，长行上相隔很远的几处小改动也可以独立着色。
    constexpr int maxEdits = 512;
    if (qAbs(n - m) > maxEdits) return middle(true);
    int budget = maximumWork;
    QVector<QVector<int>> trace;
    int edits = -1;
    for (int d = 0; d <= qMin(n + m, maxEdits) && edits < 0; ++d) {
        QVector<int> row(d + 1);
        for (int i = 0; i <= d; ++i) {
            int x = 0;
            if (d) {
                const auto &prev = trace.last();
                x = i == 0 || (i < d && prev[i - 1] < prev[i]) ? prev[i] : prev[i - 1] + 1;
            }
            int y = x + d - 2 * i;
            while (x < n && y < m) {
                const int length = l[x + 1] - l[x];
                if (length != r[y + 1] - r[y]) break;
                budget -= length;
                if (budget < 0) return middle(true);
                if (left.midRef(l[x], length) != right.midRef(r[y], length)) break;
                ++x;
                ++y;
            }
            row[i] = x;
            if (x == n && y == m) {
                edits = d;
                break;
            }
        }
        trace.append(row);
    }
    if (edits < 0) return middle(true);

    QVector<InlineChange> reversed;
    int i = (n - m + edits) / 2;
    for (int d = edits; d > 0; --d) {
        const auto &prev = trace.at(d - 1);
        const bool insert = i == 0 || (i < d && prev[i - 1] < prev[i]);
        if (!insert) --i;
        const int x = prev[i], y = x + d - 1 - 2 * i;
        reversed.append({l[x], insert ? 0 : l[x + 1] - l[x],
                         r[y], insert ? r[y + 1] - r[y] : 0});
    }
    InlineResult result;
    for (int j = reversed.size() - 1; j >= 0; --j)
        InlineDetail::append(result.changes, reversed.at(j), left, right);
    return result;
}

} // namespace LqCompare::Text
#endif
