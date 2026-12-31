#include "movedlines.h"

#include <QHash>

namespace LqCompare::Text {

Moves findMoves(const Result &result, const QVector<Line> &left, const QVector<Line> &right)
{
    Moves moves;
    bool inserted = false, deleted = false;
    for (const auto &block : result.blocks) {
        inserted |= block.change == Change::Insert;
        deleted |= block.change == Change::Delete;
    }
    if (!inserted || !deleted) return moves;

    // 用未配对行中左右各出现一次的原文定位。空行、单独的括号和标点不能独自证明移动。
    struct Match { int from = -1, to = -1; };
    QHash<QString, Match> index;
    const auto &rows = result.rows;
    for (int i = 0; i < rows.size(); ++i) {
        if (rows[i].change != Change::Delete) continue;
        const auto &text = left.at(rows[i].leftLine).text;
        bool meaningful = false;
        for (const auto ch : text) {
            if (ch.isLetterOrNumber()) { meaningful = true; break; }
        }
        if (!meaningful) continue;
        int &from = index[text].from;
        from = from == -1 ? i : -2;
    }
    for (int i = 0; i < rows.size(); ++i) {
        if (rows[i].change != Change::Insert) continue;
        auto it = index.find(right.at(rows[i].rightLine).text);
        if (it == index.end() || it->from < 0) continue;
        it->to = it->to == -1 ? i : -2;
    }

    // 按删除侧原始顺序扩展到相邻的相同行。每一行最多归入一段，避免多处重复计数。
    const auto same = [&](int from, int to) {
        return from >= 0 && to >= 0 && from < rows.size() && to < rows.size()
            && rows[from].change == Change::Delete && rows[to].change == Change::Insert
            && moves.sectionAtRow[from] == -1 && moves.sectionAtRow[to] == -1
            && left.at(rows[from].leftLine).text == right.at(rows[to].rightLine).text;
    };
    for (int i = 0; i < rows.size(); ++i) {
        if (rows[i].change != Change::Delete) continue;
        const auto hit = index.value(left.at(rows[i].leftLine).text);
        if (hit.from != i || hit.to < 0) continue;
        if (moves.sectionAtRow.isEmpty()) moves.sectionAtRow.fill(-1, rows.size());
        if (moves.sectionAtRow[i] >= 0 || moves.sectionAtRow[hit.to] >= 0) continue;
        int from = i, to = hit.to;
        while (same(from - 1, to - 1)) { --from; --to; }
        int count = i - from + 1;
        while (same(from + count, to + count)) ++count;
        const int id = moves.sections.size();
        for (int k = 0; k < count; ++k) {
            moves.sectionAtRow[from + k] = id;
            moves.sectionAtRow[to + k] = id;
        }
        moves.sections.append({from, to, count});
        moves.lineCount += count;
        i = from + count - 1;
    }
    return moves;
}

}
