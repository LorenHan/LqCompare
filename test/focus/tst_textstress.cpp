#include "textdiff.h"
#include "intraline.h"
#include "movedlines.h"
#include "textcomparesession.h"
#include "textcompareview.h"

#include <QtTest>
#include <QCheckBox>
#include <QLabel>
#include <QTableView>

using namespace LqCompare;
using namespace LqCompare::Text;

namespace {
struct Scenario {
    QVector<Line> left, right;
    QVector<QPair<int, int>> modifications;
    int inserted = 0;
    int deleted = 0;

    void insert(const QString &text)
    {
        right.append({text, Eol::LF});
        ++inserted;
    }

    void remove(const QString &text)
    {
        left.append({text, Eol::LF});
        ++deleted;
    }

    void edit(const QString &before, const QString &after)
    {
        modifications.append({left.size(), right.size()});
        left.append({before, Eol::LF});
        right.append({after, Eol::LF});
    }

    void keep(const QString &text)
    {
        left.append({text, Eol::LF});
        right.append({text, Eol::LF});
    }
};

Scenario generate(const QString &kind)
{
    Scenario s;
    if (kind == "balanced") {
        for (int i = 0; i < 80; ++i) s.remove(QString(60, 'X'));
        for (int i = 0; i < 600; ++i) {
            const QString key = QString("policy_%1 = ").arg(i);
            s.edit(key + "off", key + "on");
        }
        for (int i = 0; i < 80; ++i) s.insert(QString(60, 'Z'));
    } else if (kind == "template") {
        const auto record = [](int id, const QString &value) {
            return QString("if (online && enabled && cache && queue && pool && workers && valid && available) update(request_%1, %2);").arg(id).arg(value);
        };
        for (int i = 0; i < 550; ++i) {
            s.insert(record(9000 + i, "on"));
            s.edit(record(1000 + i, "on"), record(1000 + i, "off"));
        }
    } else if (kind == "punctuation") {
        for (int i = 0; i < 600; ++i) {
            s.insert("!!?!?!");
            s.edit("->();", "->(),");
        }
    } else if (kind == "delimiter") {
        for (int i = 0; i < 600; ++i) {
            s.insert("    count = 1;");
            s.edit("    count++;", "    count--;");
        }
    } else if (kind == "embedded-key") {
        const auto line = [](int id) {
            return QString("CONFIGURATION_namespace_service_feature_merchant_%1_data_transfer_configuration_engine_limit").arg(id);
        };
        for (int i = 0; i < 550; ++i) {
            s.insert(line(2000 + i) + " = 8;");
            s.edit(line(1000 + i) + " = 8;", line(1000 + i) + " = 9;");
        }
    } else if (kind == "long-line") {
        const QString shared(90000, 'x');
        for (int i = 0; i < 10; ++i) {
            const auto id = QString("setting_%1 = ").arg(i);
            s.insert(QString(1024, 'z'));
            s.edit(id + "0(" + shared + ")3", id + "1(" + shared + ")4");
        }
    } else if (kind == "decoy") {
        for (int i = 0; i < 1000; ++i)
            s.insert(QString("feature_%1 = disabled;").arg(2000 + i));
        for (int i = 0; i < 12; ++i) {
            const auto name = QString("feature_%1 = ").arg(1000 + i);
            s.edit(name + "disabled;", name + "enabled;");
        }
    } else if (kind == "boilerplate") {
        auto extras = [&](int start, int count) {
            for (int j = start; j < start + count; ++j) {
                s.insert(QString("void configure%1() {").arg(j + 10000));
                s.insert("    apply(defaultMode);");
                s.insert("}");
            }
        };
        extras(0, 300);
        for (int i = 0; i < 30; ++i) {
            if (i == 15) extras(300, 400);
            const QString name = QString("void configure%1").arg(i);
            s.edit(name + "() {", name + "(int mode) {");
            s.keep("    apply(defaultMode);");
            s.keep("}");
        }
        extras(700, 500);
    }
    return s;
}
}

class TextStress : public QObject {
    Q_OBJECT
private slots:
    void pairChanges_data()
    {
        QTest::addColumn<QString>("kind");
        for (auto kind : {"balanced", "template", "punctuation", "delimiter", "embedded-key", "long-line", "boilerplate", "decoy"})
            QTest::newRow(kind) << QString(kind);
    }

    void pairChanges()
    {
        QFETCH(QString, kind);
        const auto sample = generate(kind);
        QVERIFY(!sample.modifications.isEmpty());
        for (bool reverse : {false, true}) {
            for (const auto mode : {Alignment::Myers, Alignment::Patience}) {
                CompareOptions options;
                options.alignment = mode;
                const auto &a = reverse ? sample.right : sample.left;
                const auto &b = reverse ? sample.left : sample.right;
                const auto result = compare(a, b, options);
                int expectedLeft = 0, expectedRight = 0;
                int modified = 0, removed = 0, inserted = 0, correct = 0;
                int index = 0;
                for (const auto &row : result.rows) {
                    if (row.leftLine >= 0) QCOMPARE(row.leftLine, expectedLeft++);
                    if (row.rightLine >= 0) QCOMPARE(row.rightLine, expectedRight++);
                    if (row.change == Change::Insert) ++inserted;
                    if (row.change == Change::Delete) ++removed;
                    if (row.change == Change::Equal) QVERIFY(a.at(row.leftLine) == b.at(row.rightLine));
                    if (row.change != Change::Replace) continue;
                    ++modified;
                    const int x = reverse ? row.rightLine : row.leftLine;
                    const int y = reverse ? row.leftLine : row.rightLine;
                    while (index < sample.modifications.size() && sample.modifications.at(index).first < x) ++index;
                    if (index < sample.modifications.size() && sample.modifications.at(index) == qMakePair(x, y)) ++correct;
                }
                if (correct != sample.modifications.size() || correct != modified)
                    qInfo() << "Exact pairs" << correct << "expected" << sample.modifications.size()
                            << "reported changes" << modified << "added" << inserted << "deleted" << removed;
                QCOMPARE(expectedLeft, a.size());
                QCOMPARE(expectedRight, b.size());
                QCOMPARE(correct, sample.modifications.size());
                QCOMPARE(modified, correct);
                QCOMPARE(removed, reverse ? sample.inserted : sample.deleted);
                QCOMPARE(inserted, reverse ? sample.deleted : sample.inserted);
            }
        }
    }

    void distantPunctuation()
    {
        const QString shared(90000, 'a');
        const auto result = inlineChanges("{" + shared + "}", "[" + shared + "]");
        QVERIFY(!result.limited);
        QCOMPARE(result.changes.size(), 2);
        QCOMPARE(result.changes.at(0).leftLength, 1);
        QCOMPARE(result.changes.at(1).rightStart, shared.size() + 1);
    }

    void stricterRules()
    {
        const auto sample = generate("balanced");
        CompareOptions options;
        options.similarityThreshold = 100;
        for (bool enabled : {true, false}) {
            options.alignSimilarLines = enabled;
            const auto diff = compare(sample.left, sample.right, options);
            QCOMPARE(diff.rows.size(), sample.left.size() + sample.right.size());
            QCOMPARE(diff.similarityPairingLimited, enabled);
            for (const auto &row : diff.rows)
                QVERIFY(row.change == Change::Insert || row.change == Change::Delete);
        }
    }

    void unrelatedEqualCounts()
    {
        const QVector<Line> left(600, Line{"XXXX", Eol::LF});
        const QVector<Line> right(600, Line{"ZZZZ", Eol::LF});
        const auto result = compare(left, right);
        QVERIFY(result.similarityPairingLimited);
        QCOMPARE(result.rows.size(), 1200);
        QCOMPARE(result.blocks.size(), 2);
        QCOMPARE(result.blocks.first().change, Change::Delete);
        QCOMPARE(result.blocks.last().change, Change::Insert);
    }

    void identifiersSurviveFeatureLimit_data()
    {
        QTest::addColumn<bool>("typed");
        QTest::newRow("simple") << false;
        QTest::newRow("numbered-type-before-identifier") << true;
    }

    void identifiersSurviveFeatureLimit()
    {
        QFETCH(bool, typed);
        constexpr int count = 100000;
        QVector<Line> left, right;
        left.reserve(count);
        right.reserve(2 * count);
        for (int i = 0; i < count; ++i) {
            const QString key = (typed ? QString("uint32_t item_%1 = ") : QString("route_%1 = ")).arg(1000000 + i);
            left.append({key + "0;", Eol::LF});
            right.append({typed ? QString("uint32_t item_%1 = 8;").arg(3000000 + i) : QString("# generated"), Eol::LF});
            right.append({key + "1;", Eol::LF});
        }
        const auto diff = compare(left, right);
        QVERIFY(diff.similarityPairingLimited);
        QCOMPARE(diff.rows.size(), 2 * count);
        for (int i = 0; i < count; ++i) {
            QCOMPARE(diff.rows.at(2 * i).change, Change::Insert);
            const auto &edit = diff.rows.at(2 * i + 1);
            QCOMPARE(edit.change, Change::Replace);
            QCOMPARE(edit.leftLine, i);
            QCOMPARE(edit.rightLine, 2 * i + 1);
        }
    }

    void movedBlockAndIndependentEdits()
    {
        Scenario sample;
        const QStringList block{"void migrate() {", "    refresh();", "}"};
        for (const auto &line : block) sample.remove(line);
        for (int i = 0; i < 75; ++i) sample.keep(QString("unchanged-%1").arg(i));
        for (int i = 0; i < 600; ++i) {
            const QString token = QString("  item_%1 = ").arg(i);
            sample.insert("  begin();");
            sample.edit(token + "0;", token + "1;");
        }
        for (int i = 0; i < 75; ++i) sample.keep(QString("retained-%1").arg(i));
        for (const auto &line : block) sample.insert(line);
        const auto diff = compare(sample.left, sample.right);
        const auto moves = findMoves(diff, sample.left, sample.right);
        QCOMPARE(moves.lineCount, 3);
        QCOMPARE(moves.sections.size(), 1);
        int modified = 0;
        for (const auto &row : diff.rows) {
            if (row.change != Change::Replace) continue;
            QVERIFY(modified < sample.modifications.size());
            QCOMPARE(row.leftLine, sample.modifications.at(modified).first);
            QCOMPARE(row.rightLine, sample.modifications.at(modified).second);
            ++modified;
        }
        QCOMPARE(modified, sample.modifications.size());
    }

    void reviewRepeatedFunctions()
    {
        QTemporaryDir dir;
        const auto original = dir.filePath("original.cpp");
        const auto revised = dir.filePath("revised.cpp");
        const auto function = [](int id, int attempts, int delay) {
            return QString("void retry%1(int max = %2, int delay = %3) {\n"
                           "    sendRequest(max, delay);\n"
                           "}\n").arg(id).arg(attempts).arg(delay).toUtf8();
        };
        QByteArray left, right;
        for (int i = 0; i < 1000; ++i) right += function(8000 + i, 3, 20);
        for (int i = 0; i < 12; ++i) {
            left += function(1000 + i, 3, 20);
            right += function(1000 + i, 6 + (i % 3), 50 + i);
        }
        for (int i = 0; i < 200; ++i) right += function(9000 + i, 3, 20);
        const auto save = [](const QString &path, const QByteArray &bytes) {
            QFile file(path);
            return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
        };
        QVERIFY(save(original, left));
        QVERIFY(save(revised, right));
        TextCompareSession session(original, revised);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->resize(1500, 810);
        widget->show();
        session.setFocusModifications(true);
        QApplication::processEvents();
        auto *table = widget->findChild<QTableView *>("modifiedLines");
        auto *counts = widget->findChild<QLabel *>("textLineCounts");
        QVERIFY(table && counts);
        QCOMPARE(table->model()->rowCount(), 12);
        QVERIFY(counts->text().contains("3600 inserted"));
        QCOMPARE(table->model()->index(0, 1).data().toString(), QString("Col 26  3    |    Col 41  2"));
        QCOMPARE(table->model()->index(0, 3).data().toString(), QString("Col 26  6    |    Col 41  5"));
        for (int i = 0; i < 12; ++i) {
            QCOMPARE(table->model()->index(i, 0).data().toInt(), 1 + 3 * i);
            QCOMPARE(table->model()->index(i, 2).data().toInt(), 3001 + 3 * i);
        }
        if (!qEnvironmentVariableIsEmpty("LQCOMPARE_CAPTURE_STRESS"))
            QVERIFY(widget->grab().save("repeated-functions.png"));
    }
};

QTEST_MAIN(TextStress)
#include "tst_textstress.moc"
