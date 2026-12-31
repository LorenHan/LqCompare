#include "tablecomparesession.h"
#include "tablecompareview.h"

#include <QtTest>
#include <QAction>
#include <QClipboard>
#include <QDialog>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QTableView>
#include <QTextEdit>

using namespace LqCompare;

namespace {

void writeInput(const QString &path, const QByteArray &content)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(content) != content.size())
        qFatal("Cannot write table fixture.");
}

struct Pair {
    QTemporaryDir folder;
    TableCompareSession session{folder.filePath("left.csv"), folder.filePath("right.csv")};
    QScopedPointer<QWidget> view;
    QTableView *left;
    QTableView *right;

    Pair(const QByteArray &a, const QByteArray &b, const QVector<Table::ColumnRule> &rules)
    {
        writeInput(session.leftPath(), a);
        writeInput(session.rightPath(), b);
        Table::CompareOptions options;
        options.alignment = Table::RowAlignment::Key;
        options.columnMode = Table::ColumnMappingMode::Explicit;
        options.columns = rules;
        if (!session.open() || !session.setComparisonOptions(options)) qFatal("Cannot load table fixtures.");
        view.reset(session.createWidget());
        left = view->findChild<QTableView *>("leftTable");
        right = view->findChild<QTableView *>("rightTable");
        view->resize(1350, 640);
        view->show();
        QApplication::processEvents();
    }

    template<typename Check> void inspect(QTableView *grid, int row, int column, Check check)
    {
        const auto index = grid->model()->index(row, column);
        QVERIFY(index.isValid());
        grid->setCurrentIndex(index);
        grid->setFocus();
        bool seen = false;
        QTimer timer;
        timer.setSingleShot(true);
        QObject::connect(&timer, &QTimer::timeout, view.data(), [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog) return;
            seen = true;
            check(dialog);
            dialog->reject();
        });
        timer.start(0);
        QVERIFY(QMetaObject::invokeMethod(grid, "doubleClicked", Q_ARG(QModelIndex, index)));
        QVERIFY(seen);
        QVERIFY(!session.isDirty());
    }

    void action(const char *name)
    {
        auto *command = view->findChild<QAction *>(name);
        if (!command) qFatal("Cannot find review command.");
        command->trigger();
    }
};

QStringList spans(const QTextEdit *text)
{
    QStringList result;
    for (const auto &selection : text->extraSelections())
        result.append(selection.cursor.selectedText());
    return result;
}

}

class TableCellTests : public QObject {
    Q_OBJECT

private slots:
    void mappedSourcePositionsAndSeveralEdits()
    {
        const QString a = "timeout=15, retries=3\r\nlimit=64 MB";
        const QString b = "timeout=30, retries=5\r\nlimit=96 MB";
        Pair pair("id,config\nK,\"" + a.toUtf8() + "\"\nZ,same\n",
                  "config,id\nsame,Z\n\"" + b.toUtf8() + "\",K\n",
                  {{0, 1, Table::ColumnRole::Key}, {1, 0}});
        pair.inspect(pair.right, 0, 1, [&](QDialog *dialog) {
            auto *left = dialog->findChild<QTextEdit *>("leftCellValue");
            auto *right = dialog->findChild<QTextEdit *>("rightCellValue");
            auto *next = dialog->findChild<QPushButton *>("nextCellEdit");
            auto *previous = dialog->findChild<QPushButton *>("previousCellEdit");
            QVERIFY(left && right && next && previous);
            QCOMPARE(dialog->findChild<QTextEdit *>(), right);
            QVERIFY(left->isReadOnly() && right->isReadOnly());
            QCOMPARE(spans(left), (QStringList{"15", "3", "64"}));
            QCOMPARE(spans(right), (QStringList{"30", "5", "96"}));
            QVERIFY(dialog->findChild<QLabel *>("leftCellInfo")->text().contains("Source record 1, column 2"));
            QVERIFY(dialog->findChild<QLabel *>("rightCellInfo")->text().contains("Source record 2, column 1"));
            QVERIFY(!previous->isEnabled());
            if (qEnvironmentVariableIsSet("LQCOMPARE_CAPTURE_TABLE"))
                QVERIFY(dialog->grab().save("table-detail.png"));
            QApplication::setActiveWindow(dialog);
            QTest::keyClick(right, Qt::Key_Right, Qt::AltModifier);
            QTRY_COMPARE(left->textCursor().position(), a.indexOf("3"));
            next->click();
            QCOMPARE(left->textCursor().position(), a.indexOf("64") - 1);
            QCOMPARE(right->textCursor().position(), b.indexOf("96") - 1);
            QVERIFY(!next->isEnabled());
            QVERIFY(dialog->findChild<QLabel *>("leftCellSpan")->text().contains(
                QString("Position %1").arg(a.indexOf("64") + 1)));
            previous->click();
            QVERIFY(dialog->findChild<QLabel *>("tableCellSummary")->text().contains("2 of 3"));
            right->selectAll();
            right->copy();
            QCOMPARE(QApplication::clipboard()->text(), b);
        });
    }

    void changedFieldsRespectSortingFiltersAndColumnOrder()
    {
        Pair pair("id,amount,notes,mode\nA,5,fixed,x\nB,7,n1,q\nC,8,n2,s\nD,4,n3,z\n",
                  "mode,id,notes,amount\ns2,C,n2,8\nq2,B,other,9\nx,A,fixed,5\n",
                  {{0, 1, Table::ColumnRole::Key}, {1, 3}, {2, 2}, {3, 0}});
        pair.action("tableChanged");
        pair.left->setCurrentIndex(pair.left->model()->index(0, 0));
        pair.action("tableDescending");
        pair.left->setCurrentIndex(pair.left->model()->index(0, 2));
        pair.action("tableHideColumn");
        pair.left->horizontalHeader()->moveSection(3, 1);
        QCOMPARE(pair.left->model()->rowCount(), 2);
        QCOMPARE(pair.left->model()->index(0, 0).data().toString(), QString("C"));
        pair.inspect(pair.left, 0, 3, [&](QDialog *dialog) {
            auto *next = dialog->findChild<QPushButton *>("nextChangedCell");
            auto *previous = dialog->findChild<QPushButton *>("previousChangedCell");
            auto *value = dialog->findChild<QTextEdit *>("leftCellValue");
            QVERIFY(next && previous && value);
            QVERIFY(!previous->isEnabled());
            QCOMPARE(value->toPlainText(), QString("s"));
            next->click();
            QCOMPARE(value->toPlainText(), QString("q"));
            next->click();
            QCOMPARE(value->toPlainText(), QString("7"));
            QCOMPARE(pair.left->currentIndex().column(), 1);
            QCOMPARE(pair.right->currentIndex().row(), 1);
            QCOMPARE(pair.right->currentIndex().column(), 1);
            QVERIFY(!next->isEnabled());
            previous->click();
            QCOMPARE(value->toPlainText(), QString("q"));
        });
        QCOMPARE(pair.right->currentIndex().column(), 3);
    }

    void emptyMissingAndAddedCharacters()
    {
        Pair pair("id,val\nA,\nB\nC,ac\n", "id,val\nA\nB,test\nC,abc\n",
                  {{0, 0, Table::ColumnRole::Key}, {1, 1}});
        pair.inspect(pair.left, 0, 1, [&](QDialog *dialog) {
            auto *left = dialog->findChild<QLabel *>("leftCellInfo");
            auto *right = dialog->findChild<QLabel *>("rightCellInfo");
            auto *next = dialog->findChild<QPushButton *>("nextChangedCell");
            auto *summary = dialog->findChild<QLabel *>("tableCellSummary");
            QVERIFY(left && right && next && summary);
            QVERIFY(left->text().contains("Empty field"));
            QVERIFY(right->text().contains("Missing cell"));
            QVERIFY(right->text().contains("Source record 1, column 2"));
            QCOMPARE(summary->text(), QString("Left only"));
            next->click();
            QVERIFY(left->text().contains("Missing cell"));
            QVERIFY(summary->text().contains("Right only"));
            next->click();
            QVERIFY(dialog->findChild<QLabel *>("leftCellSpan")->text().contains("Empty span"));
            QCOMPARE(spans(dialog->findChild<QTextEdit *>("rightCellValue")), QStringList{"b"});
        });
    }

    void ruleEquivalentAndIgnoredFields()
    {
        Table::ColumnRule folded{1, 1};
        folded.ignoreCase = true;
        Pair pair("id,val,note\nA,ABC,x\n", "id,val,note\nA,abc,y\n",
                  {{0, 0, Table::ColumnRole::Key}, folded, {2, 2, Table::ColumnRole::Ignore}});
        QVERIFY(pair.session.comparison().differences.isEmpty());
        for (int column : {1, 2}) {
            pair.inspect(pair.left, 0, column, [&](QDialog *dialog) {
                auto *summary = dialog->findChild<QLabel *>("tableCellSummary");
                QVERIFY(summary);
                QVERIFY(summary->text().startsWith(column == 1 ? "Equivalent by rules" : "Ignored"));
                QVERIFY(summary->text().contains("Raw edit"));
                QVERIFY(!dialog->findChild<QPushButton *>("nextChangedCell")->isEnabled());
                QVERIFY(!dialog->findChild<QPushButton *>("previousChangedCell")->isEnabled());
            });
        }
    }

    void unicodeAndLineEndings()
    {
        const QString left = "a\r\n\U0001f469\u200d\U0001f4bb / e\u0301";
        const QString right = "a\r\n\U0001f469\u200d\U0001f52c / e\u0308";
        Pair pair("id,val\nX,\"" + left.toUtf8() + "\"\nY,\"x\r\ny\"\n",
                  "id,val\nX,\"" + right.toUtf8() + "\"\nY,\"x\ny\"\n",
                  {{0, 0, Table::ColumnRole::Key}, {1, 1}});
        pair.inspect(pair.left, 0, 1, [&](QDialog *dialog) {
            auto *text = dialog->findChild<QTextEdit *>("leftCellValue");
            QVERIFY(text);
            QCOMPARE(spans(text), (QStringList{"\U0001f469\u200d\U0001f4bb", "e\u0301"}));
            dialog->findChild<QPushButton *>("nextChangedCell")->click();
            QVERIFY(dialog->findChild<QLabel *>("leftCellSpan")->text().contains("\\r\\n"));
            QVERIFY(dialog->findChild<QLabel *>("rightCellSpan")->text().contains("\\n"));
        });
    }

    void longFieldAndReload()
    {
        Pair pair("id,val\nX," + QByteArray(5000, 'a') + "\n",
                  "id,val\nX," + QByteArray(5000, 'b') + "\n",
                  {{0, 0, Table::ColumnRole::Key}, {1, 1}});
        pair.inspect(pair.left, 0, 1, [&](QDialog *dialog) {
            auto *summary = dialog->findChild<QLabel *>("tableCellSummary");
            QVERIFY(summary && summary->text().contains("Approximate range"));
            QVERIFY(dialog->findChild<QLabel *>("leftCellSpan")->text().size() < 150);
            QCOMPARE(dialog->findChild<QTextEdit *>("leftCellValue")->toPlainText().size(), 5000);
            QVERIFY(pair.session.reload());
            QVERIFY(!dialog->isVisible());
        });
    }
};

QTEST_MAIN(TableCellTests)
#include "tst_tablecelldetails.moc"
