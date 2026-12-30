#include <QtTest>
#include <QAction>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QHeaderView>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSplitter>
#include <QTableWidget>
#include "tablecomparesession.h"
#include "tablecompareview.h"

using namespace LqCompare;

namespace {

void writeFile(const QString &path, const QByteArray &text)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(text) != text.size())
        qFatal("Cannot write table fixture.");
}

struct Fixture {
    QTemporaryDir directory;
    QString left = directory.filePath("left.csv");
    QString right = directory.filePath("right.csv");
    TableCompareSession session{left, right};
    QScopedPointer<QWidget> view;
    QTableView *a;
    QTableView *b;
    TableGridModel *model;

    Fixture()
    {
        writeFile(left, "id,value,note,quote\n1,Alpha,left,foo\n2,Beta,same,bar\n3,Gamma,same\n"
                        "4,Dup,same,\n4,Zed,same,q\n5,Left,same,q\n6,Beta,same,bar\n");
        writeFile(right, "value,id,note,quote\nalpha,1,right,foo\nGamma,2,same,zzz\nGamma,3,same,\n"
                         "Zed,4,same,q\nDup,4,same,\nBeta,6,same,bar\nRight,7,same,q\n");
        auto options = session.comparisonOptions();
        options.alignment = Table::RowAlignment::Key;
        options.columnMode = Table::ColumnMappingMode::Explicit;
        options.columns = {{0,1,Table::ColumnRole::Key}, {1,0}, {2,2,Table::ColumnRole::Ignore}, {3,3}};
        options.columns[1].ignoreCase = true;
        if (!session.open() || !session.setComparisonOptions(options))
            qFatal("Cannot compare fixtures.");
        view.reset(session.createWidget());
        a = view->findChild<QTableView *>("leftTable");
        b = view->findChild<QTableView *>("rightTable");
        model = qobject_cast<TableGridModel *>(a->model());
    }

    void trigger(const char *name)
    {
        auto *action = view->findChild<QAction *>(QLatin1String(name));
        if (!action) qFatal("Missing review command %s", name);
        action->trigger();
    }

    void select(int row, int column = 0)
    {
        a->setCurrentIndex(model->index(row, column));
    }

    QStringList values(int column = 0) const
    {
        QStringList result;
        for (int row = 0; row < model->rowCount(); ++row)
            result << model->index(row, column).data().toString();
        return result;
    }
};

}

class TableReviewTest : public QObject {
    Q_OBJECT
private slots:
    void normalization_data()
    {
        QTest::addColumn<int>("flag");
        QTest::addColumn<QString>("source");
        QTest::addColumn<QString>("target");
        QTest::newRow("case") << 0 << QString("Alpha") << QString("aLPHA");
        QTest::newRow("edges") << 1 << QString("\t Hello \n") << QString("Hello");
        QTest::newRow("spaces") << 2 << QString("a \t b") << QString("a b");
        QTest::newRow("unicode") << 3 << QString("e\u0301") << QString("\u00e9");
    }

    void normalization()
    {
        QFETCH(int, flag);
        QFETCH(QString, source);
        QFETCH(QString, target);
        Table::Document a, b;
        a.rows = {{source}, {"fixed"}};
        b.rows = {{"fixed"}, {target}};
        Table::CompareOptions options;
        options.columnMode = Table::ColumnMappingMode::Explicit;
        options.columns = {{0,0}};
        options.minimumSimilarity = 1.0;
        QVERIFY(!Table::compare(a, b, options).differences.isEmpty());
        auto &column = options.columns[0];
        column.ignoreCase = flag == 0;
        column.trimEdges = flag == 1;
        column.collapseSpaces = flag == 2;
        column.normalizeUnicode = flag == 3;
        const auto result = Table::compare(a, b, options);
        QVERIFY(result.ok());
        QCOMPARE(result.statistics.equalRows, 2);
        QCOMPARE(result.rows.at(0).right, 1);
        QCOMPARE(a.rows.first().first(), source);
        QCOMPARE(b.rows.last().first(), target);
        column.role = Table::ColumnRole::Key;
        options.alignment = Table::RowAlignment::Key;
        QCOMPARE(Table::compare(a, b, options).statistics.leftOnlyRows, 1);
    }

    void lineBreaksAndMissingRemainSignificant()
    {
        Table::Document a, b;
        a.rows = {{"a\nb"}, {""}, {" a "}};
        b.rows = {{"a b"}, {}, {"a"}};
        Table::CompareOptions options;
        options.columnMode = Table::ColumnMappingMode::Explicit;
        options.alignment = Table::RowAlignment::Position;
        options.columns = {{0,0}};
        options.columns[0].collapseSpaces = true;
        QCOMPARE(Table::compare(a, b, options).statistics.differentRows, 3);
        options.columns[0].trimEdges = true;
        QCOMPARE(Table::compare(a, b, options).statistics.differentRows, 2);
    }

    void columnRulesRoundTrip()
    {
        Fixture f;
        auto options = f.session.comparisonOptions();
        options.minimumSimilarity = 0.123456789012;
        options.alignment = Table::RowAlignment::Position;
        QVERIFY(f.session.setComparisonOptions(options));
        bool applied = false;
        QTimer::singleShot(0, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog) qFatal("Column editor not open.");
            auto *grid = dialog->findChild<QTableWidget *>();
            if (!grid || grid->columnCount() < 11) qFatal("Missing text options.");
            for (int col = 7; col <= 10; ++col) {
                if (grid->cellWidget(0, col)->isEnabled()) qFatal("Text rules on a key.");
                qobject_cast<QCheckBox *>(grid->cellWidget(1, col))->setChecked(true);
            }
            dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
            applied = !dialog->isVisible();
            if (!applied) dialog->reject();
        });
        f.view->findChild<QPushButton *>("tableColumnRules")->click();
        QVERIFY(applied);
        QVERIFY(f.session.reload());
        const auto saved = f.session.comparisonOptions();
        QCOMPARE(saved.alignment, Table::RowAlignment::Position);
        QCOMPARE(saved.minimumSimilarity, options.minimumSimilarity);
        const auto rule = saved.columns.at(1);
        QVERIFY(rule.trimEdges && rule.ignoreCase && rule.normalizeUnicode && rule.collapseSpaces);
    }

    void rowFilters_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("ids");
        QTest::newRow("same") << QString("tableSame") << QString("1,4,4,6");
        QTest::newRow("paired") << QString("tableChanged") << QString("2,3");
        QTest::newRow("orphans") << QString("tableOrphan") << QString("5,∅");
        QTest::newRow("duplicate keys") << QString("tableDuplicates") << QString("4,4");
        QTest::newRow("short records") << QString("tableRagged") << QString("3");
        QTest::newRow("equivalent") << QString("tableEquivalent") << QString("1");
        QTest::newRow("excluded") << QString("tableExcluded") << QString("1");
    }

    void rowFilters()
    {
        QFETCH(QString, name);
        QFETCH(QString, ids);
        Fixture f;
        f.trigger(name.toLatin1().constData());
        QCOMPARE(f.values().join(","), ids);
        const auto *other = qobject_cast<TableGridModel *>(f.b->model());
        QCOMPARE(other->rowCount(), f.model->rowCount());
        for (int row = 0; row < f.model->rowCount(); ++row)
            QCOMPARE(other->resultRow(row), f.model->resultRow(row));
        QCOMPARE(f.session.comparison().rows.size(), 8);
        f.trigger("tableAllRows");
        QCOMPARE(f.model->rowCount(), 8);
    }

    void filterFromSelectionAndExactValues()
    {
        Fixture f;
        f.select(1, 1);
        f.trigger("tableExact");
        QCOMPARE(f.values().join(","), QString("2,6"));
        f.trigger("tableAllRows");
        f.select(2, 3);
        f.trigger("tableExact");
        QCOMPARE(f.values().join(","), QString("3,∅"));
        f.trigger("tableAllRows");
        f.select(3, 3);
        f.trigger("tableExact");
        QCOMPARE(f.values().join(","), QString("4"));
        f.trigger("tableAllRows");
        f.select(2);
        f.a->selectionModel()->select(f.model->index(6, 0), QItemSelectionModel::Select | QItemSelectionModel::Rows);
        f.trigger("tableSelection");
        QCOMPARE(f.values().join(","), QString("3,6"));
    }

    void conflictingFiltersAndEqualAnchor()
    {
        Fixture f;
        f.select(6, 1);
        f.trigger("tableSame");
        QCOMPARE(f.a->currentIndex(), f.model->index(3, 1));
        QCOMPARE(f.b->currentIndex().row(), 3);
        auto *differences = f.view->findChild<QCheckBox *>("differenceOnly");
        differences->setChecked(true);
        QCOMPARE(f.values().join(","), QString("2,3,5,∅"));
        f.trigger("tableSame");
        QVERIFY(!differences->isChecked());
        auto *columns = f.view->findChild<QCheckBox *>("differenceColumnsOnly");
        columns->setChecked(true);
        f.trigger("tableUnmappedOnly");
        QVERIFY(!columns->isChecked());
        f.trigger("tableHideSkipped");
        QVERIFY(!f.a->isColumnHidden(0));
    }

    void marksSurviveSortAndClearOnReload()
    {
        Fixture f;
        f.select(0);
        f.trigger("tableToggleMark");
        f.select(6);
        f.trigger("tableToggleMark");
        f.trigger("tableDescending");
        f.trigger("tableNextMark");
        QCOMPARE(f.a->currentIndex().data().toString(), QString("1"));
        f.trigger("tablePreviousMark");
        QCOMPARE(f.a->currentIndex().data().toString(), QString("6"));
        f.trigger("tableMarked");
        QCOMPARE(f.values().join(","), QString("6,1"));
        QVERIFY(f.b->model()->headerData(0, Qt::Vertical).toString().contains("★"));
        f.trigger("tableClearMarks");
        QCOMPARE(f.model->rowCount(), 8);
        f.select(2);
        f.trigger("tableToggleMark");
        QVERIFY(f.session.reload());
        f.trigger("tableMarked");
        QCOMPARE(f.model->rowCount(), 0);
    }

    void stablePairOrderingAndVisibleNavigation()
    {
        Fixture f;
        f.select(1, 1);
        f.trigger("tableAscending");
        QCOMPARE(f.values().join(","), QString("1,2,6,4,3,5,4,∅"));
        QCOMPARE(f.b->model()->index(2, 1).data().toString(), QString("Beta"));
        f.trigger("tableChanged");
        f.select(0, 0);
        f.trigger("tableDescending");
        QCOMPARE(f.values().join(","), QString("3,2"));
        f.session.firstDifference();
        QCOMPARE(f.a->currentIndex().row(), 0);
        f.session.nextDifference();
        QCOMPARE(f.a->currentIndex().row(), 1);
        f.session.nextDifference();
        QCOMPARE(f.a->currentIndex().row(), 1);
        f.session.previousDifference();
        QCOMPARE(f.a->currentIndex().row(), 0);
        f.session.lastDifference();
        QCOMPARE(f.a->currentIndex().row(), 1);
        f.trigger("tableAllRows");
        f.trigger("tableSeverity");
        QCOMPARE(f.values().join(","), QString("5,∅,2,3,1,4,4,6"));
        f.trigger("tableSourceOrder");
        QCOMPARE(f.values().join(","), QString("1,2,3,4,4,5,6,∅"));
    }

    void columnVisibility()
    {
        Fixture f;
        f.select(1, 1);
        f.trigger("tableHideColumn");
        QVERIFY(f.a->isColumnHidden(1) && f.b->isColumnHidden(1));
        f.trigger("tableHideSkipped");
        QVERIFY(f.a->isColumnHidden(2));
        f.trigger("tableShowColumns");
        QVERIFY(!f.a->isColumnHidden(1) && !f.b->isColumnHidden(2));
        auto options = f.session.comparisonOptions();
        options.columns.removeLast();
        options.alignment = Table::RowAlignment::Position;
        QVERIFY(f.session.setComparisonOptions(options));
        f.trigger("tableUnmappedOnly");
        QVERIFY(f.a->isColumnHidden(0) && f.b->isColumnHidden(2));
        QVERIFY(!f.a->isColumnHidden(3) && !f.b->isColumnHidden(4));
        f.trigger("tableShowColumns");
        writeFile(f.left, "id,value,note,quote\n1,a,x,y\n");
        writeFile(f.right, "value,id,note,quote\nb,1,x,y\n");
        QVERIFY(f.session.reload());
        f.view->findChild<QCheckBox *>("differenceColumnsOnly")->setChecked(true);
        QVERIFY(f.a->isColumnHidden(0));
        f.trigger("tableKeepKeys");
        QVERIFY(!f.a->isColumnHidden(0) && !f.b->isColumnHidden(0));
    }

    void columnOrderAndCellNavigation()
    {
        Fixture f;
        auto *first = f.a->horizontalHeader();
        auto *second = f.b->horizontalHeader();
        f.trigger("tableRightOrder");
        QCOMPARE(first->logicalIndex(0), 1);
        QCOMPARE(second->logicalIndex(0), 1);
        f.trigger("tableDefaultOrder");
        QCOMPARE(second->logicalIndex(0), 0);
        second->moveSection(3, 0);
        QCOMPARE(first->logicalIndex(0), 3);
        f.select(1, 3);
        f.trigger("tableNextCell");
        QCOMPARE(f.a->currentIndex(), f.model->index(1, 1));
        QCOMPARE(f.b->currentIndex().column(), 1);
        f.trigger("tablePreviousCell");
        QCOMPARE(f.a->currentIndex(), f.model->index(1, 3));
        f.trigger("tableHideColumn");
        f.select(1, 1);
        f.trigger("tableNextCell");
        QCOMPARE(f.a->currentIndex(), f.model->index(5, 0));
    }

    void layoutControls()
    {
        Fixture f;
        f.view->show();
        QCoreApplication::processEvents();
        f.trigger("tableStack");
        QCOMPARE(f.view->findChild<QSplitter *>()->orientation(), Qt::Vertical);
        f.trigger("tableHideNumbers");
        QVERIFY(f.a->verticalHeader()->isHidden() && f.b->verticalHeader()->isHidden());
        f.trigger("tableLinkWidths");
        f.b->setColumnWidth(1, 342);
        QCOMPARE(f.a->columnWidth(1), 342);
        f.trigger("tableLinkWidths");
        f.a->setColumnWidth(1, 210);
        QCOMPARE(f.b->columnWidth(1), 342);
        f.trigger("tableFit");
        QCOMPARE(f.a->columnWidth(1), f.b->columnWidth(1));
        QVERIFY(f.a->columnWidth(1) < 342);
        f.a->setColumnWidth(0, 3000);
        f.b->setColumnWidth(0, 3000);
        QCoreApplication::processEvents();
        f.a->horizontalScrollBar()->setValue(42);
        QCOMPARE(f.b->horizontalScrollBar()->value(), 42);
        f.trigger("tableLinkScroll");
        f.a->horizontalScrollBar()->setValue(54);
        QCOMPARE(f.b->horizontalScrollBar()->value(), 42);
        f.select(1);
        QCOMPARE(f.b->horizontalScrollBar()->value(), 42);
        f.a->horizontalScrollBar()->setValue(54);
        f.trigger("tableLinkScroll");
        QCOMPARE(f.b->horizontalScrollBar()->value(), 54);
    }

    void profileAndRowInspector()
    {
        Fixture f;
        f.select(2, 3);
        f.trigger("tableInspectRow");
        auto *dialog = f.view->findChild<QDialog *>("tableRowPair");
        QVERIFY(dialog);
        auto *report = dialog->findChild<QTableWidget *>();
        QCOMPARE(report->item(3, 1)->text(), QString("null"));
        QCOMPARE(report->item(3, 4)->text(), QString("\"\""));
        QCOMPARE(report->item(3, 2)->text(), QString("Right only"));
        f.trigger("tableProfile");
        auto *profile = f.view->findChild<QDialog *>("tableColumnProfile");
        QVERIFY(profile);
        auto *counts = profile->findChild<QTableWidget *>();
        QCOMPARE(counts->item(0, 1)->text(), QString("2"));
        QCOMPARE(counts->item(1, 1)->text(), QString("1"));
        QCOMPARE(counts->item(0, 2)->text(), QString("1"));
        QCOMPARE(counts->item(1, 2)->text(), QString("2"));
        QVERIFY(f.session.reload());
        QVERIFY(!profile->isVisible() && !dialog->isVisible());
    }

    void swapSnapshotsAndDrafts()
    {
        Fixture f;
        auto *leftPath = f.view->findChild<QLineEdit *>("leftTablePath");
        auto *rightPath = f.view->findChild<QLineEdit *>("rightTablePath");
        leftPath->setText("pending.csv");
        writeFile(f.left, "replaced\non disk\n");
        f.trigger("tableSwap");
        QCOMPARE(f.session.leftPath(), f.right);
        QCOMPARE(f.session.rightPath(), f.left);
        QCOMPARE(f.session.rightDocument().rows.at(0).at(1), QString("Alpha"));
        QCOMPARE(f.session.comparisonOptions().columns.at(1).left, 0);
        QCOMPARE(f.session.comparisonOptions().columns.at(1).right, 1);
        QCOMPARE(rightPath->text(), QString("pending.csv"));
        QCOMPARE(leftPath->text(), f.right);
        f.trigger("tableSwap");
        QCOMPARE(f.session.leftDocument().rows.size(), 7);
        QCOMPARE(f.session.comparison().statistics.equalRows, 4);
        QCOMPARE(leftPath->text(), QString("pending.csv"));
    }

    void inspectorBoundsLongFieldWithoutChangingIt()
    {
        Fixture f;
        const QByteArray text(20000, 'x');
        writeFile(f.left, "id,value,note,quote\n1," + text + ",a,b\n");
        QVERIFY(f.session.reload());
        f.select(0, 1);
        f.trigger("tableInspectRow");
        auto *report = f.view->findChild<QDialog *>("tableRowPair")->findChild<QTableWidget *>();
        const auto preview = report->item(1, 1)->text();
        QVERIFY(preview.size() < 4200);
        QVERIFY(preview.contains("preview, 20000"));
        QCOMPARE(f.model->index(0, 1).data(Qt::EditRole).toString(), QString::fromLatin1(text));
    }
};

QTEST_MAIN(TableReviewTest)
#include "tst_tablereview.moc"
