#include "intraline.h"

#include <QtTest>

using namespace LqCompare::Text;

class IntralineTests : public QObject
{
    Q_OBJECT

    static bool valid(const QString &left, const QString &right, const InlineResult &result)
    {
        int l = 0, r = 0;
        QString rebuilt;
        QTextBoundaryFinder a(QTextBoundaryFinder::Grapheme, left);
        QTextBoundaryFinder b(QTextBoundaryFinder::Grapheme, right);
        const auto atBoundary = [](QTextBoundaryFinder &finder, int pos) {
            if (pos == 0) return true;
            finder.setPosition(pos);
            return finder.isAtBoundary();
        };
        for (const auto &change : result.changes) {
            if (change.leftStart < l || change.rightStart < r
                || change.leftLength < 0 || change.rightLength < 0
                || (!change.leftLength && !change.rightLength)) return false;
            if (left.midRef(l, change.leftStart - l) != right.midRef(r, change.rightStart - r)) return false;
            rebuilt += left.mid(l, change.leftStart - l);
            rebuilt += right.mid(change.rightStart, change.rightLength);
            l = change.leftStart + change.leftLength;
            r = change.rightStart + change.rightLength;
            if (l > left.size() || r > right.size()) return false;
            if (!atBoundary(a, change.leftStart) || !atBoundary(a, l)
                || !atBoundary(b, change.rightStart) || !atBoundary(b, r)) return false;
        }
        rebuilt += left.mid(l);
        return rebuilt == right;
    }

private slots:
    void sameLineAndEmptySides()
    {
        QVERIFY(inlineChanges("unchanged", "unchanged").changes.isEmpty());
        QVERIFY(inlineChanges("", "").changes.isEmpty());
        QVERIFY(valid("x", "", inlineChanges("x", "")));
        QVERIFY(valid("", "x", inlineChanges("", "x")));
    }

    void separateValues()
    {
        const QString left = "if (qty > 10 && enabled) return 3;";
        const QString right = "if (qty > 17 && enabled) return 52;";
        const auto diff = inlineChanges(left, right);
        QVERIFY(!diff.limited);
        QVERIFY(valid(left, right, diff));
        QCOMPARE(diff.changes.size(), 2);
        const auto first = diff.changes.first();
        const auto last = diff.changes.last();
        QCOMPARE(left.mid(first.leftStart, first.leftLength), QString("0"));
        QCOMPARE(right.mid(first.rightStart, first.rightLength), QString("7"));
        QCOMPARE(left.mid(last.leftStart, last.leftLength), QString("3"));
        QCOMPARE(right.mid(last.rightStart, last.rightLength), QString("52"));
    }

    void exactInsertionAndDeletion()
    {
        const QString left = "f(x)";
        const QString right = "f(x, y)";
        const auto added = inlineChanges(left, right);
        const auto removed = inlineChanges(right, left);
        QVERIFY(valid(left, right, added));
        QVERIFY(valid(right, left, removed));
        QCOMPARE(added.changes.size(), 1);
        QCOMPARE(added.changes.first().leftStart, 3);
        QCOMPARE(added.changes.first().leftLength, 0);
        QCOMPARE(added.changes.first().rightLength, 3);
        QCOMPARE(removed.changes.first().leftLength, 3);
        QCOMPARE(removed.changes.first().rightLength, 0);
    }

    void keepExpressionAndGroupWordFragments()
    {
        const auto numeric = inlineChanges("size=64 MB", "size=96 MB");
        QCOMPARE(numeric.changes.size(), 1);
        QCOMPARE(numeric.changes.first().leftStart, 5);
        QCOMPARE(numeric.changes.first().leftLength, 2);
        QCOMPARE(numeric.changes.first().rightLength, 2);
        QCOMPARE(inlineChanges("123=4", "12=34").changes.size(), 2);
        QCOMPARE(inlineChanges("axc", "bxd").changes.size(), 1);
        QCOMPARE(inlineChanges("a+b", "c+d").changes.size(), 2);
        QCOMPARE(inlineChanges("123", "426").changes.size(), 2);
    }

    void graphemes_data()
    {
        QTest::addColumn<QString>("original");
        QTest::addColumn<QString>("revised");
        QTest::newRow("accent") << QString("e\u0301") << QString("e\u0308");
        QTest::newRow("surrogate") << QString("\U0001f600") << QString("\U0001f601");
        QTest::newRow("modifier") << QString("\U0001f44d\U0001f3fb") << QString("\U0001f44d\U0001f3fe");
        QTest::newRow("joined") << QString("\U0001f469\u200d\U0001f4bb")
                                << QString("\U0001f469\u200d\U0001f52c");
        QTest::newRow("suffix") << QString("a\u0308") << QString("e\u0308");
        QTest::newRow("flag") << QString("\U0001f1fa\U0001f1f8") << QString("\U0001f1fa\U0001f1fe");
    }

    void graphemes()
    {
        QFETCH(QString, original);
        QFETCH(QString, revised);
        const QString left = "[" + original + "]";
        const QString right = "[" + revised + "]";
        const auto diff = inlineChanges(left, right);
        QVERIFY(valid(left, right, diff));
        QCOMPARE(diff.changes.size(), 1);
        const auto change = diff.changes.first();
        QCOMPARE(left.mid(change.leftStart, change.leftLength), original);
        QCOMPARE(right.mid(change.rightStart, change.rightLength), revised);
    }

    void longSharedSections()
    {
        const QString shared(45000, 'x');
        const QString left = shared + "1" + shared + "2" + shared;
        const QString right = shared + "3" + shared + "4" + shared;
        const auto diff = inlineChanges(left, right);
        QVERIFY(!diff.limited);
        QVERIFY(valid(left, right, diff));
        QCOMPARE(diff.changes.size(), 2);
        QCOMPARE(diff.changes.first().leftStart, shared.size());
        QCOMPARE(diff.changes.last().rightStart, shared.size() * 2 + 1);
    }

    void joinedInsideLine()
    {
        const QString emoji = "\U0001f469\u200d\U0001f4bb";
        const QString left = "a:" + emoji + ":1";
        const QString right = "b:\U0001f469\u200d\U0001f52c:2";
        const auto diff = inlineChanges(left, right);
        QVERIFY(valid(left, right, diff));
        QCOMPARE(diff.changes.size(), 3);
        QCOMPARE(diff.changes[1].leftStart, 2);
        QCOMPARE(diff.changes[1].leftLength, emoji.size());
    }

    void boundedFallback()
    {
        const QString prefix(1050000, 'x');
        const auto large = inlineChanges(prefix + "a!", prefix + "b!");
        QVERIFY(large.limited);
        QCOMPARE(large.changes.size(), 1);
        QCOMPARE(large.changes.first().leftStart, prefix.size());
        QCOMPARE(large.changes.first().rightLength, 1);
        const QString han(1050000, QChar(0x4e00));
        const auto mixed = inlineChanges(han + "A", han + "B");
        QVERIFY(mixed.limited);
        QCOMPARE(mixed.changes.first().rightStart, han.size());
        const QString a = "(" + QString(5000, 'a') + ")";
        const QString b = "(" + QString(5000, 'b') + ")";
        const auto dense = inlineChanges(a, b);
        QVERIFY(dense.limited);
        QVERIFY(valid(a, b, dense));
        QCOMPARE(dense.changes.first().leftLength, 5000);
    }

    void repeatedTokensAndRoundTrip()
    {
        QRandomGenerator random(42);
        const QStringList tokens{"a", "b", "1", "+", " ", "e\u0301", "\U0001f600", "\U0001f601"};
        const auto makeLine = [&] {
            QString line;
            const int n = random.bounded(36);
            for (int i = 0; i < n; ++i) line += tokens.at(random.bounded(tokens.size()));
            return line;
        };
        for (int i = 0; i < 1200; ++i) {
            const auto left = makeLine();
            const auto right = makeLine();
            const auto diff = inlineChanges(left, right);
            QVERIFY(!diff.limited);
            QVERIFY(valid(left, right, diff));
        }
    }
};

QTEST_GUILESS_MAIN(IntralineTests)
#include "tst_intraline.moc"
