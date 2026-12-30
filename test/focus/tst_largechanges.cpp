#include <QtTest>
#include "textdiff.h"
#include "linesimilarity.h"

using namespace LqCompare::Text;

class LargeChanges : public QObject {
    Q_OBJECT

    static void checkCoverage(const Result &result, int n, int m)
    {
        int left = 0, right = 0;
        for (const auto &row : result.rows) {
            if (row.leftLine >= 0) QCOMPARE(row.leftLine, left++);
            if (row.rightLine >= 0) QCOMPARE(row.rightLine, right++);
            if (row.change == Change::Replace) QVERIFY(row.leftLine >= 0 && row.rightLine >= 0);
        }
        QCOMPARE(left, n);
        QCOMPARE(right, m);
    }

private slots:
    void surroundedEdits_data()
    {
        QTest::addColumn<bool>("reverse");
        QTest::addColumn<int>("before");
        QTest::newRow("leading-insert") << false << 1000;
        QTest::newRow("leading-delete") << true << 1000;
        QTest::newRow("trailing-insert") << false << 0;
        QTest::newRow("surrounded") << false << 537;
        QTest::newRow("surrounded-deletes") << true << 537;
    }

    void surroundedEdits()
    {
        QFETCH(bool, reverse);
        QFETCH(int, before);
        QVector<Line> a, b;
        const Line extra{QString(128, 'z'), Eol::LF};
        b.fill(extra, before);
        for (int i = 0; i < 8; ++i) {
            const auto id = QString("setting_%1 = ").arg(i);
            a.append({id + "1" + QString(116, 'x'), Eol::LF});
            b.append({id + "2" + QString(116, 'x'), Eol::LF});
        }
        for (int i = before; i < 1000; ++i) b.append(extra);
        if (reverse) a.swap(b);
        for (auto algorithm : {Alignment::Myers, Alignment::Patience}) {
            CompareOptions rules;
            rules.alignment = algorithm;
            const auto result = compare(a, b, rules);
            QVERIFY(result.similarityPairingLimited);
            checkCoverage(result, a.size(), b.size());
            QCOMPARE(result.rows.size(), 1008);
            QCOMPARE(differenceRuns(result).size(), 1);
            for (int i = 0; i < result.rows.size(); ++i) {
                const auto &row = result.rows.at(i);
                if (i >= before && i < before + 8) {
                    QCOMPARE(row.change, Change::Replace);
                    QCOMPARE(row.leftLine, reverse ? i : i - before);
                    QCOMPARE(row.rightLine, reverse ? i - before : i);
                } else QCOMPARE(row.change, reverse ? Change::Delete : Change::Insert);
            }
            rules.similarityThreshold = 100;
            const auto strict = compare(a, b, rules);
            QCOMPARE(strict.rows.size(), 1016);
            rules.alignSimilarLines = false;
            QVERIFY(!compare(a, b, rules).similarityPairingLimited);
        }
    }

    void cellLimitAndRepeatedMarkers()
    {
        QVector<Line> a, b;
        for (int i = 0; i < 600; ++i) {
            a.append({QString("item_%1 = old").arg(i), Eol::LF});
            if (i % 20 == 0) b.append({"extra", Eol::LF});
            b.append({QString("item_%1 = new").arg(i), Eol::LF});
        }
        const auto result = compare(a, b);
        QVERIFY(result.similarityPairingLimited);
        checkCoverage(result, 600, 630);
        QCOMPARE(result.rows.size(), 630);
        int inserted = 0;
        for (const auto &row : result.rows) {
            if (row.change == Change::Insert) ++inserted;
            else {
                QCOMPARE(row.change, Change::Replace);
                QCOMPARE(row.rightLine, row.leftLine + inserted);
            }
        }
        QCOMPARE(inserted, 30);
    }

    void repeatedKeysAndInterleavedInsertions()
    {
        QVector<Line> a, b;
        for (int i = 0; i < 600; ++i) {
            const QString key = i % 2 ? "x" : "field + field";
            a.append({key + " = 1", Eol::LF});
            b.append({"extra", Eol::LF});
            b.append({key + " = 2", Eol::LF});
        }
        const auto result = compare(a, b);
        QVERIFY(result.similarityPairingLimited);
        checkCoverage(result, 600, 1200);
        QCOMPARE(result.rows.size(), 1200);
        for (int i = 0; i < 600; ++i) {
            QCOMPARE(result.rows.at(2 * i).change, Change::Insert);
            QCOMPARE(result.rows.at(2 * i + 1).change, Change::Replace);
            QCOMPARE(result.rows.at(2 * i + 1).leftLine, i);
        }
        CompareOptions strict;
        strict.similarityThreshold = 100;
        QCOMPARE(compare(a, b, strict).rows.size(), 1800);
    }

    void budgetStillFindsCommonIslands()
    {
        QVector<Line> a, b;
        for (int i = 0; i < 6000; ++i) {
            a.append({QString("left %1").arg(i), Eol::LF});
            b.append({QString("right %1").arg(i), Eol::LF});
        }
        a.insert(2500, {"MARK", Eol::LF});
        b.insert(3500, {"mark", Eol::LF});
        for (int k : {2000, 1800}) {
            a.insert(k, {"repeat", Eol::LF});
            b.insert(k + 500, {"repeat", Eol::LF});
        }
        CompareOptions rules;
        rules.ignoreCase = true;
        const auto result = compare(a, b, rules);
        QVERIFY(result.alignmentLimited);
        checkCoverage(result, a.size(), b.size());
        int same = 0;
        for (const auto &row : result.rows)
            if (row.change == Change::Equal) {
                QCOMPARE(a[row.leftLine].text, QString("repeat"));
                QCOMPARE(row.rightLine, row.leftLine + 500);
                ++same;
            }
        QCOMPARE(same, 2);
        QCOMPARE(result.ignoredBlocks, 1);
    }

    void similarityMatchesFullMatrix()
    {
        QRandomGenerator random(829);
        const auto line = [&random](int length) {
            QString text;
            for (int i = 0; i < length; ++i) text.append(QChar('a' + random.bounded(5)));
            return text;
        };
        for (int sample = 0; sample < 400; ++sample) {
            const auto a = line(random.bounded(1, 55));
            const auto b = line(random.bounded(1, 180));
            QVector<QVector<int>> matrix(a.size() + 1, QVector<int>(b.size() + 1, 0));
            for (int i = 0; i < a.size(); ++i) {
                for (int j = 0; j < b.size(); ++j) {
                    matrix[i + 1][j + 1] = a[i] == b[j] ? matrix[i][j] + 1
                        : qMax(matrix[i][j + 1], matrix[i + 1][j]);
                }
            }
            const auto score = qRound(200.0 * matrix.last().last() / (a.size() + b.size()));
            const int expected = a == b ? 100 : qMin(99, score);
            QCOMPARE(lineSimilarityPercent(a, b), expected);
            QCOMPARE(lineSimilarityPercent(b, a), expected);
        }
    }

    void overflowAndStrictThreshold()
    {
        QVector<Line> a(65536, Line{"", Eol::LF});
        QVector<Line> b(65536, Line{"x", Eol::LF});
        QVERIFY(pairSimilarLines(a, 0, a.size(), b, 0, b.size(), {}, 50).limited);
        QVERIFY(pairSimilarLines(a, INT_MAX, 3, b, 0, 2, {}, 50).limited);
        const QString old(200, 'a');
        QCOMPARE(lineSimilarityPercent(old, old), 100);
        QCOMPARE(lineSimilarityPercent(old, old.left(199) + 'b'), 99);
    }
};

QTEST_GUILESS_MAIN(LargeChanges)
#include "tst_largechanges.moc"
