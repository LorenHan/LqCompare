#include "movedlines.h"
#include "../reviewcapture.h"
#include "textcomparesession.h"
#include "textcompareview.h"

#include <QtTest>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>

using namespace LqCompare;
using namespace LqCompare::Text;

class MoveTests : public QObject {
    Q_OBJECT

    static QVector<Line> records(const QStringList &text)
    {
        QVector<Line> rows;
        for (const auto &line : text) rows.append({line, Eol::LF});
        return rows;
    }

    static void save(const QString &path, const QByteArray &bytes)
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(bytes), qint64(bytes.size()));
    }

private slots:
    void exactBlockWithPunctuation()
    {
        const QStringList function{"void run() {", "    start();", "", "    stop();", "}"};
        QStringList anchor;
        for (int i = 0; i < 40; ++i) anchor.append(QString("stable %1").arg(i));
        auto a = records(function + anchor);
        auto b = records(anchor + function);
        b.last().eol = Eol::None;
        for (const auto algorithm : {Alignment::Myers, Alignment::Patience}) {
            CompareOptions rules;
            rules.alignment = algorithm;
            for (int pass = 0; pass < 2; ++pass) {
                const auto result = compare(a, b, rules);
                const auto moves = findMoves(result, a, b);
                QCOMPARE(moves.lineCount, 5);
                QCOMPARE(moves.sections.size(), 1);
                const auto &move = moves.sections.first();
                QCOMPARE(result.rows.at(move.fromRow).leftLine, pass ? 40 : 0);
                QCOMPARE(result.rows.at(move.toRow).rightLine, pass ? 0 : 40);
                QCOMPARE(move.count, 5);
                QCOMPARE(differenceRuns(result).size(), 2);
                a.swap(b);
            }
        }
    }

    void noAmbiguousOrPunctuationOnlyMoves()
    {
        const QStringList tail{"1", "2", "3", "4", "5", "6"};
        for (const auto &body : {QStringList{"", "}", "{"}, QStringList{"repeat", "repeat"}}) {
            const auto a = records(body + tail);
            const auto b = records(tail + body);
            const auto result = compare(a, b);
            QCOMPARE(result.differences.size(), 2);
            QVERIFY(findMoves(result, a, b).sections.isEmpty());
        }
    }

    void randomMovesKeepBothSources()
    {
        QRandomGenerator rng(799);
        for (int trial = 0; trial < 200; ++trial) {
            QStringList a;
            for (int i = 0; i < 42; ++i) a << QString("line %1").arg(i);
            QStringList b = a;
            for (int i = 0; i < 8; ++i) b.move(rng.bounded(b.size()), rng.bounded(b.size()));
            const auto left = records(a), right = records(b);
            const auto aligned = compare(left, right);
            const auto moves = findMoves(aligned, left, right);
            QSet<int> visited;
            for (int id = 0; id < moves.sections.size(); ++id) {
                const auto &section = moves.sections.at(id);
                for (int n = 0; n < section.count; ++n) {
                    const int from = section.fromRow + n, to = section.toRow + n;
                    QVERIFY(!visited.contains(from) && !visited.contains(to));
                    visited.insert(from);
                    visited.insert(to);
                    QCOMPARE(moves.sectionAtRow.at(from), id);
                    QCOMPARE(moves.sectionAtRow.at(to), id);
                    const auto &l = aligned.rows.at(from), &r = aligned.rows.at(to);
                    QCOMPARE(l.change, Change::Delete);
                    QCOMPARE(r.change, Change::Insert);
                    QCOMPARE(a.at(l.leftLine), b.at(r.rightLine));
                }
            }
            QCOMPARE(visited.size(), moves.lineCount * 2);
        }
    }

    void navigateWithoutCopyTarget()
    {
        QTemporaryDir dir;
        const auto left = dir.filePath("left.cpp"), right = dir.filePath("right.cpp");
        const QByteArray moved = "void start() {\n    run();\n}\n";
        QByteArray unchanged;
        for (int i = 0; i < 1000; ++i) unchanged += "record " + QByteArray::number(i) + "\n";
        save(left, moved + unchanged + "value = 1\n");
        save(right, unchanged + moved + "value = 2\n");
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QScopedPointer<QWidget> view(session.createWidget());
        view->resize(1440, 750);
        view->show();
        QApplication::processEvents();
        auto *source = view->findChild<QPushButton *>("moveSource");
        auto *target = view->findChild<QPushButton *>("moveTarget");
        auto *number = view->findChild<QSpinBox *>("moveNumber");
        auto *count = view->findChild<QLabel *>("textLineCounts");
        auto *a = view->findChild<TextPane *>("leftTextPane");
        auto *b = view->findChild<TextPane *>("rightTextPane");
        QVERIFY(source && target && number && count && a && b);
        QVERIFY(source->isVisible());
        QCOMPARE(number->maximum(), 1);
        QVERIFY(count->text().contains("3 moved"));
        QVERIFY(source->text().contains("L1"));
        QVERIFY(target->text().contains("R1001"));
        target->click();
        QCOMPARE(session.currentDifference(), -1);
        QVERIFY(!session.copyDifference(true));
        QCOMPARE(b->lineNumbers().at(b->textCursor().blockNumber()), 1000);
        QVERIFY(captureReview(view.data(), "11-move-target.png"));
        source->click();
        QCOMPARE(a->lineNumbers().at(a->textCursor().blockNumber()), 0);
        QVERIFY(captureReview(view.data(), "11b-move-source.png"));
        session.setFocusModifications(true);
        QCOMPARE(session.differenceCount(), 1);
        QVERIFY(!target->isVisible());
        QVERIFY(session.copyDifference(true));
        QCOMPARE(session.rightDocument().lines().at(1000).text, QString("void start() {"));
        QCOMPARE(session.rightDocument().lines().size(), 1004);
        session.setFocusModifications(false);
        QVERIFY(target->isVisible());
        QVERIFY(session.setText(false, session.leftDocument().normalizedText()));
        QVERIFY(!target->isVisible());
        QVERIFY(!count->text().contains("moved"));
    }
};

QTEST_MAIN(MoveTests)
#include "tst_moves.moc"
