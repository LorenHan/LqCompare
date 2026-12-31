#include "tablecompare.h"
#include <QtTest>

using namespace LqCompare::Table;

class TableAlignment : public QObject {
    Q_OBJECT

    static Document parse(const QByteArray &data, const QString &name = "sample.csv")
    {
        Document table;
        QString error;
        if (!Document::parse(data, &table, &error, {}, name))
            QTest::qFail(qPrintable(error), __FILE__, __LINE__);
        return table;
    }

private slots:
    void additionsAndReorderedColumns_data()
    {
        QTest::addColumn<bool>("swap");
        QTest::newRow("csv-to-tsv") << false;
        QTest::newRow("tsv-to-csv") << true;
    }

    void additionsAndReorderedColumns()
    {
        QFETCH(bool, swap);
        QByteArray before("status,id\r\n");
        QByteArray after("id\tstatus\n");
        for (int i = 0; i < 1000; ++i)
            after += "extra_" + QByteArray::number(i) + "\tX\n";
        for (int i = 0; i < 600; ++i) {
            before += "A,item_" + QByteArray::number(i) + "\r\n";
            after += "item_" + QByteArray::number(599 - i) + "\tB\n";
        }
        const auto a = parse(before);
        const auto b = parse(after, "sample.tsv");
        const auto result = swap ? compare(b, a) : compare(a, b);
        QVERIFY2(result.ok(), qPrintable(result.error));
        QCOMPARE(result.statistics.differentRows, 600);
        QCOMPARE(result.statistics.leftOnlyRows, swap ? 1000 : 0);
        QCOMPARE(result.statistics.rightOnlyRows, swap ? 0 : 1000);
        QCOMPARE(result.rows.size(), 1600);
        for (const auto &row : result.rows) {
            if (row.left < 0 || row.right < 0) continue;
            QCOMPARE(row.left + row.right, 1599);
            QCOMPARE(row.cells.at(swap ? 1 : 0), CellStatus::Different);
            QCOMPARE(row.cells.at(swap ? 0 : 1), CellStatus::Equal);
        }
    }

    void normalizedIdentifiersStillRespectThreshold()
    {
        Document a, b;
        a.headers = b.headers = QStringList{"code", "value", "notes"};
        for (int i = 0; i < 500; ++i) {
            a.rows.append({" SKU" + QString::number(i) + " ", "A", "ignore"});
            b.rows.append({"sku" + QString::number(499 - i), "B", "new note"});
        }
        CompareOptions options;
        options.columnMode = ColumnMappingMode::Explicit;
        options.columns = {{0, 0}, {1, 1}, {2, 2, ColumnRole::Ignore}};
        options.columns[0].trimEdges = true;
        options.columns[0].ignoreCase = true;
        const auto pairs = compare(a, b, options);
        QCOMPARE(pairs.statistics.differentRows, 500);
        QCOMPARE(pairs.statistics.differentCells, 500);
        for (const auto &row : pairs.rows) QCOMPARE(row.left + row.right, 499);
        options.minimumSimilarity = 0.51;
        const auto strict = compare(a, b, options);
        QCOMPARE(strict.statistics.leftOnlyRows, 500);
        QCOMPARE(strict.statistics.rightOnlyRows, 500);
        QCOMPARE(strict.statistics.differentRows, 0);
    }

    void raggedRowsNeedActualEvidence()
    {
        const auto left = parse("name,status,group,info\nA\nB\n");
        const auto right = parse("name,status,group,info\nZ\nB,\n");
        const auto result = compare(left, right);
        QVERIFY(result.ok());
        QCOMPARE(result.statistics.leftOnlyRows, 1);
        QCOMPARE(result.statistics.rightOnlyRows, 1);
        QCOMPARE(result.statistics.differentRows, 1);
        for (const auto &row : result.rows) {
            if (row.status != RowStatus::Different) continue;
            QCOMPARE(row.left, 1);
            QCOMPARE(row.right, 1);
            QCOMPARE(row.cells.at(1), CellStatus::RightOnly);
        }
    }

    void duplicateKeysWithTolerance()
    {
        const auto left = parse("id,price\nK,12\nK,80\nK,55\nK,61\n");
        const auto right = parse("price,id\n80.01,K\n56,K\n11.99,K\n61.00,K\n");
        CompareOptions options;
        options.alignment = RowAlignment::Key;
        options.columnMode = ColumnMappingMode::Explicit;
        options.columns = {{0, 1, ColumnRole::Key}, {1, 0}};
        options.columns[1].numeric = true;
        options.columns[1].absoluteTolerance = 0.01;
        const auto result = compare(left, right, options);
        QVERIFY(result.ok());
        QCOMPARE(result.rows.size(), 4);
        QCOMPARE(result.statistics.equalRows, 3);
        QCOMPARE(result.statistics.differentCells, 1);
        QCOMPARE(result.rows.at(0).right, 2);
        QCOMPARE(result.rows.at(1).right, 0);
        QCOMPARE(result.rows.at(2).right, 1);
        QCOMPARE(result.rows.at(3).right, 3);
        for (const auto &row : result.rows) QVERIFY(row.duplicateKey);
        options.columns[1].compareFormatting = true;
        const auto strict = compare(left, right, options);
        QCOMPARE(strict.statistics.equalRows, 0);
        for (int i = 0; i < 4; ++i) QCOMPARE(strict.rows.at(i).right, i);
    }

    void duplicateKeysKeepExactMatchesFirst()
    {
        const auto left = parse("id,price\nK,99\nK,100\nK,10\nL,8\n");
        const auto right = parse("id,price\nK,100\nK,10.01\nK,8\nL,99\n");
        CompareOptions options;
        options.alignment = RowAlignment::Key;
        options.columnMode = ColumnMappingMode::Explicit;
        options.columns = {{0, 0, ColumnRole::Key}, {1, 1}};
        options.columns[1].numeric = true;
        options.columns[1].relativeTolerance = 0.01;
        const auto result = compare(left, right, options);
        QCOMPARE(result.statistics.equalRows, 2);
        QCOMPARE(result.statistics.differentRows, 2);
        QCOMPARE(result.rows.at(0).right, 2);
        QCOMPARE(result.rows.at(1).right, 0);
        QCOMPARE(result.rows.at(2).right, 1);
        QCOMPARE(result.rows.at(3).right, 3);
    }

    void quotedMultilineAndMissingField()
    {
        const auto left = parse("id,notes,flag\r\n"
                                "A,\"hello, \"\"x\"\"\r\nsecond line\",\r\n"
                                "B,\"first\nlast\",Y\r\n");
        const auto right = parse("notes\tid\tflag\n\"first\nlast\"\tB\tY\n"
                                 "\"hello, \"\"x\"\"\r\nsecond line\"\tA\n", "sample.tsv");
        QCOMPARE(left.rows.at(0).at(1), QString("hello, \"x\"\r\nsecond line"));
        const auto result = compare(left, right);
        QCOMPARE(result.statistics.equalRows, 1);
        QCOMPARE(result.statistics.differentRows, 1);
        QCOMPARE(result.statistics.differentCells, 1);
        QCOMPARE(result.rows.at(0).right, 1);
        QCOMPARE(result.rows.at(0).cells.at(2), CellStatus::LeftOnly);
    }
};

QTEST_GUILESS_MAIN(TableAlignment)
#include "tst_tablealignment.moc"
