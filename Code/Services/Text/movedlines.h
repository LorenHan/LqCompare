#ifndef LQCOMPARE_MOVEDLINES_H
#define LQCOMPARE_MOVEDLINES_H

#include "textdiff.h"

namespace LqCompare::Text {

struct MovedLines {
    int fromRow;
    int toRow;
    int count;
};

struct Moves {
    QVector<MovedLines> sections;
    QVector<int> sectionAtRow;
    int lineCount = 0;
};

// 只给已对齐的增删行建立交叉引用，保留原始差异和复制范围。
Moves findMoves(const Result &result, const QVector<Line> &left, const QVector<Line> &right);

}
#endif
