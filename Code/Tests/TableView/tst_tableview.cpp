#include "../Support/tablefinddialogdriver.h"
#include "../Support/tablegotorecorddialogdriver.h"
#include <QtTest>
#include <QAction>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScopedPointer>
#include <QScrollBar>
#include <QSet>
#include <QTableView>
#include <QTableWidget>
#include <QTextEdit>
#include <QTextDocumentFragment>
#include <QTemporaryDir>
#include <QTimer>
#include <algorithm>
#include "tablecomparesession.h"
#include "tablecompareview.h"

using namespace LqCompare;
namespace {
struct CurrentDirectoryGuard {
    const QString original = QDir::currentPath();
    ~CurrentDirectoryGuard() { QDir::setCurrent(original); }
};

void writeFile(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        qFatal("Cannot write table test fixture");
}
QByteArray readFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) qFatal("Cannot read table test fixture");
    return file.readAll();
}
Table::CompareOptions keyNumericRules()
{
    Table::CompareOptions options;
    options.columnMode = Table::ColumnMappingMode::Explicit;
    options.alignment = Table::RowAlignment::Key;
    Table::ColumnRule key;
    key.left = key.right = 0;
    key.role = Table::ColumnRole::Key;
    Table::ColumnRule number;
    number.left = number.right = 1;
    number.numeric = true;
    number.absoluteTolerance = 0.1;
    Table::ColumnRule ignored;
    ignored.left = ignored.right = 2;
    ignored.role = Table::ColumnRole::Ignore;
    options.columns = {key, number, ignored};
    return options;
}
QPushButton *button(QWidget *widget, const QString &text)
{
    for (QPushButton *candidate : widget->findChildren<QPushButton *>())
        if (candidate->text() == text) return candidate;
    return nullptr;
}
}

class TableViewTests : public QObject {
    Q_OBJECT
private slots:
    void emptyReadOnlySession()
    {
        TableCompareSession session;
        QCOMPARE(session.typeId(), QString("table"));
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        QCOMPARE(session.createWidget(), widget.data());
        auto *left = widget->findChild<QTableView *>("leftTable");
        auto *right = widget->findChild<QTableView *>("rightTable");
        QVERIFY(left);
        QVERIFY(right);
        QCOMPARE(left->model()->rowCount(), 0);
        QCOMPARE(right->model()->rowCount(), 0);
        QCOMPARE(left->editTriggers(), QAbstractItemView::EditTriggers(QAbstractItemView::NoEditTriggers));
        QVERIFY(!session.canSave());
        QString error;
        QVERIFY(!session.save(&error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!session.isDirty());
        QCOMPARE(session.currentDifference(), -1);
        session.firstDifference();
        session.nextDifference();
        session.lastDifference();
        QCOMPARE(session.currentDifference(), -1);
    }

    void draftPathSurvivesFormatsReloadAndFailedSubmit()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto left = directory.filePath("left.csv");
        const auto original = directory.filePath("original.csv");
        const auto replacement = directory.filePath("replacement.csv");
        writeFile(left, "id,label\n1,left\n");
        writeFile(original, "id,label\n1,original\n");
        writeFile(replacement, "id,label\n1,replacement\n");
        TableCompareSession session(left, original);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *path = widget->findChild<QLineEdit *>("rightTablePath");
        auto *error = widget->findChild<QLabel *>("tableError");
        auto *apply = button(widget.data(), "Apply formats");
        auto *reload = button(widget.data(), "Reload");
        auto *compare = button(widget.data(), "Compare paths");
        QVERIFY(path && error && apply && reload && compare);
        QCOMPARE(path->text(), original);
        const auto previous = session.rightDocument().rows;
        QVERIFY(!previous.isEmpty());
        path->setText(replacement);
        apply->click();
        QCOMPARE(session.rightPath(), original);
        QCOMPARE(session.rightDocument().rows, previous);
        QCOMPARE(path->text(), replacement);
        reload->click();
        QCOMPARE(session.rightPath(), original);
        QCOMPARE(session.rightDocument().rows, previous);
        QCOMPARE(path->text(), replacement);
        compare->click();
        QCOMPARE(path->text(), replacement);
        QCOMPARE(session.rightPath(), replacement);
        QVERIFY(session.rightDocument().rows != previous);
        const auto accepted = session.rightDocument().rows;
        path->setText(directory.path() + "/./replacement.csv");
        compare->click();
        QCOMPARE(session.rightPath(), replacement);
        QCOMPARE(path->text(), replacement);
        const auto missing = directory.filePath("missing.csv");
        path->setText(missing);
        compare->click();
        QCOMPARE(path->text(), missing);
        QCOMPARE(session.rightPath(), replacement);
        QCOMPARE(session.rightDocument().rows, accepted);
        QVERIFY(error->text().contains("previous comparison"));
    }

    void formatDraftSurvivesDifferenceFilters()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.txt");
        const auto rightPath = directory.filePath("right.txt");
        const QByteArray leftBytes = "id||amount\n001||10\n002||20\n";
        const QByteArray rightBytes = "id||amount\n002||20\n001||11\n";
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *left = widget->findChild<QComboBox *>("leftTableDelimiter");
        auto *right = widget->findChild<QComboBox *>("rightTableDelimiter");
        auto *rows = widget->findChild<QCheckBox *>("differenceOnly");
        auto *columns = widget->findChild<QCheckBox *>("differenceColumnsOnly");
        auto *apply = button(widget.data(), "Apply formats");
        QVERIFY(left && right && rows && columns && apply);
        left->setEditText("||");
        right->setEditText("||");
        rows->setChecked(true);
        QCOMPARE(left->currentText(), QString("||"));
        QCOMPARE(right->currentText(), QString("||"));
        columns->setChecked(true);
        rows->setChecked(false);
        columns->setChecked(false);
        QCOMPARE(left->currentText(), QString("||"));
        QCOMPARE(right->currentText(), QString("||"));
        QCOMPARE(session.parseOptions(true).delimiter, QString());
        QCOMPARE(session.parseOptions(false).delimiter, QString());
        apply->click();
        QCOMPARE(session.parseOptions(true).delimiter, QString("||"));
        QCOMPARE(session.parseOptions(false).delimiter, QString("||"));
        QCOMPARE(session.leftDocument().columnCount(), 2);
        QCOMPARE(session.rightDocument().columnCount(), 2);
        QCOMPARE(session.leftDocument().rows.at(0).at(0), QString("001"));
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
    }

    void shrinkingResultCannotExposeStaleModelRows()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.csv");
        const auto rightPath = directory.filePath("right.csv");
        const auto emptyPath = directory.filePath("empty.csv");
        writeFile(leftPath, "id,amount\na,10\nb,20\n");
        writeFile(rightPath, "id,amount\na,11\nb,21\n");
        writeFile(emptyPath, "id,amount\n");
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *left = widget->findChild<QTableView *>("leftTable");
        auto *right = widget->findChild<QTableView *>("rightTable");
        QVERIFY(left && right);
        auto *model = left->model();
        auto *other = right->model();
        QCOMPARE(model->rowCount(), 2);
        QCOMPARE(other->rowCount(), 2);
        const auto stale = model->index(1, 1);
        const auto otherStale = other->index(1, 1);
        QVERIFY(stale.isValid() && otherStale.isValid());
        bool observed = false;
        connect(&session, &TableCompareSession::pathsChanged, &session, [&] {
            observed = true;
            QVERIFY(session.comparison().rows.isEmpty());
            QVERIFY(!model->data(stale).isValid());
            QVERIFY(!other->data(otherStale).isValid());
            QVERIFY(!model->headerData(1, Qt::Vertical, Qt::DisplayRole).isValid());
            QVERIFY(!other->headerData(1, Qt::Vertical, Qt::DisplayRole).isValid());
            auto *grid = qobject_cast<TableGridModel *>(model);
            auto *otherGrid = qobject_cast<TableGridModel *>(other);
            QVERIFY(grid && otherGrid);
            QCOMPARE(grid->resultRow(1), -1);
            QCOMPARE(otherGrid->resultRow(1), -1);
            QCOMPARE(grid->visibleRow(1), -1);
            QCOMPARE(otherGrid->visibleRow(1), -1);
        });
        QVERIFY(session.setPaths(emptyPath, emptyPath));
        QVERIFY(observed);
        QCOMPARE(model->rowCount(), 0);
        QCOMPARE(other->rowCount(), 0);
        QCOMPARE(readFile(leftPath), QByteArray("id,amount\na,10\nb,20\n"));
        QCOMPARE(readFile(rightPath), QByteArray("id,amount\na,11\nb,21\n"));
    }

    void differenceRowNavigationKeepsActiveCellColumn()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.csv");
        const auto rightPath = directory.filePath("right.csv");
        writeFile(leftPath, "id,amount\na,10\nb,20\n");
        writeFile(rightPath, "id,amount\na,11\nb,21\n");
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *left = widget->findChild<QTableView *>("leftTable");
        auto *right = widget->findChild<QTableView *>("rightTable");
        QVERIFY(left && right);
        widget->resize(1000, 650);
        widget->show();
        QCoreApplication::processEvents();
        const auto clicked = left->model()->index(1, 1);
        const auto rect = left->visualRect(clicked);
        QVERIFY(left->viewport()->rect().contains(rect.center()));
        QTest::mouseClick(left->viewport(), Qt::LeftButton, Qt::NoModifier, rect.center());
        QCOMPARE(session.currentDifference(), 1);
        QCOMPARE(left->currentIndex(), clicked);
        QCOMPARE(left->currentIndex().data().toString(), QStringLiteral("20"));
        QCOMPARE(right->currentIndex().row(), 1);

        session.previousDifference();
        QCOMPARE(left->currentIndex().row(), 0);
        QCOMPARE(left->currentIndex().column(), 1);
        QCOMPARE(left->selectionModel()->selectedRows().size(), 1);
        QCOMPARE(right->currentIndex().row(), 0);
    }

    void mappedGridsHighlightsAndFilters()
    {
        QTemporaryDir directory;
        const QString leftPath = directory.filePath("left.csv");
        const QString rightPath = directory.filePath("right.csv");
        const QByteArray leftBytes = "id,name,amount\n1001,Northwind,10\n1002,Contoso,20\n1003,Adventure Works,30\n";
        const QByteArray rightBytes = "amount,id,name\n10,1001,Northwind\n25,1002,Contoso\n30,1003,Adventure Works\n";
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        TableCompareSession session(leftPath, rightPath);
        QString error;
        QVERIFY2(session.open(&error), qPrintable(error));
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *left = widget->findChild<QTableView *>("leftTable");
        auto *right = widget->findChild<QTableView *>("rightTable");
        QVERIFY(left && right);
        auto *a = left->model();
        auto *b = right->model();
        QCOMPARE(a->rowCount(), 3);
        QCOMPARE(b->rowCount(), 3);
        QCOMPARE(a->columnCount(), 3);
        QCOMPARE(b->data(b->index(0, 0)).toString(), QString("1001"));
        QCOMPARE(b->data(b->index(0, 1)).toString(), QString("Northwind"));
        QCOMPARE(b->data(b->index(1, 2)).toString(), QString("25"));
        QVERIFY(b->headerData(0, Qt::Horizontal).toString().contains("2: id"));
        QVERIFY(b->headerData(2, Qt::Horizontal).toString().contains("1: amount"));
        QVERIFY(a->data(a->index(1, 2), Qt::BackgroundRole).isValid());
        QVERIFY(b->data(b->index(1, 2), Qt::BackgroundRole).isValid());
        QVERIFY(a->data(a->index(1, 0), Qt::BackgroundRole)
                != a->data(a->index(1, 2), Qt::BackgroundRole));
        QCOMPARE(a->data(a->index(1, 2), Qt::BackgroundRole),
                 b->data(b->index(1, 2), Qt::BackgroundRole));
        QCOMPARE(session.comparison().statistics.equalRows, 2);
        QCOMPARE(session.comparison().statistics.differentRows, 1);
        QCOMPARE(session.comparison().statistics.differentCells, 1);
        QVERIFY(!(a->flags(a->index(0, 0)) & Qt::ItemIsEditable));
        QVERIFY(!a->setData(a->index(0, 0), QString("edited")));
        auto *rows = widget->findChild<QCheckBox *>("differenceOnly");
        auto *columns = widget->findChild<QCheckBox *>("differenceColumnsOnly");
        QVERIFY(rows && columns);
        rows->setChecked(true);
        QCOMPARE(a->rowCount(), 1);
        QCOMPARE(b->rowCount(), 1);
        QCOMPARE(a->data(a->index(0, 0)).toString(), QString("1002"));
        columns->setChecked(true);
        QVERIFY(left->isColumnHidden(0));
        QVERIFY(right->isColumnHidden(1));
        QVERIFY(!left->isColumnHidden(2));
        QVERIFY(!right->isColumnHidden(2));
        rows->setChecked(false);
        columns->setChecked(false);
        QCOMPARE(a->rowCount(), 3);
        QVERIFY(!left->isColumnHidden(0));
        QVERIFY(!session.save(&error));
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
        const QString screenshot = qEnvironmentVariable("LQ_TABLE_SCREENSHOT");
        if (!screenshot.isEmpty()) {
            widget->resize(1500, 800);
            widget->show();
            QTest::qWait(100);
            QVERIFY(widget->grab().save(screenshot));
        }
    }

    void raggedMissingVersusEmptyCell()
    {
        QTemporaryDir directory;
        const auto leftPath = directory.filePath("left.csv"), rightPath = directory.filePath("right.csv");
        writeFile(leftPath, "id,note\n1\n2,\n");
        writeFile(rightPath, "id,note\n1,\n2,\n");
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *a = widget->findChild<QTableView *>("leftTable")->model();
        auto *b = widget->findChild<QTableView *>("rightTable")->model();
        QCOMPARE(session.leftDocument().rows.at(0).size(), 1);
        QCOMPARE(session.rightDocument().rows.at(0).size(), 2);
        QCOMPARE(a->data(a->index(0, 1)).toString(), QString::fromUtf8("∅"));
        QCOMPARE(b->data(b->index(0, 1)).toString(), QString());
        QVERIFY(a->data(a->index(0, 1), Qt::ToolTipRole).toString().contains("Missing cell"));
        QCOMPARE(session.comparison().statistics.differentRows, 1);
        QCOMPARE(session.comparison().statistics.equalRows, 1);
        QCOMPARE(session.comparison().statistics.differentCells, 1);
    }

    void explicitKeyNumericAndIgnoredRules()
    {
        QTemporaryDir directory;
        const auto leftPath = directory.filePath("left.csv"), rightPath = directory.filePath("right.csv");
        writeFile(leftPath, "id,amount,note\n1,10.0,left\n2,20,old\n");
        writeFile(rightPath, "id,amount,note\n2,20.09,new\n1,10,right\n");
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        auto options = keyNumericRules();
        QString error;
        QVERIFY2(session.setComparisonOptions(options, &error), qPrintable(error));
        QCOMPARE(session.comparison().statistics.equalRows, 2);
        QCOMPARE(session.comparison().statistics.ignoredCells, 2);
        QVERIFY(session.comparison().differences.isEmpty());
        QCOMPARE(session.comparison().rows.at(0).left, 0);
        QCOMPARE(session.comparison().rows.at(0).right, 1);
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *model = widget->findChild<QTableView *>("rightTable")->model();
        QCOMPARE(model->data(model->index(0, 0)).toString(), QString("1"));
        QVERIFY(model->headerData(1, Qt::Horizontal).toString().contains("Numeric"));
        QVERIFY(model->headerData(2, Qt::Horizontal).toString().contains("Ignored"));
        QVERIFY(widget->findChild<QLabel *>("tableWarnings")->text().contains("Numeric rules"));
        options.columns[1].compareFormatting = true;
        QVERIFY(session.setComparisonOptions(options));
        QCOMPARE(session.comparison().statistics.differentRows, 2);
        QCOMPARE(session.comparison().statistics.differentCells, 2);
        QCOMPARE(session.sessionSettings()->value("table.columns").toList().size(), 3);
    }

    void duplicateKeyOccurrencesRemainVisible()
    {
        QTemporaryDir directory;
        const auto leftPath = directory.filePath("left.csv"), rightPath = directory.filePath("right.csv");
        writeFile(leftPath, "id,value\nx,a\nx,b\n");
        writeFile(rightPath, "id,value\nx,b\nx,c\nx,d\n");
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        auto options = keyNumericRules();
        options.columns.removeLast();
        options.columns[1].numeric = false;
        QVERIFY(session.setComparisonOptions(options));
        QSet<int> leftRows, rightRows;
        for (const auto &row : session.comparison().rows) {
            if (row.left >= 0) leftRows.insert(row.left);
            if (row.right >= 0) rightRows.insert(row.right);
            QVERIFY(row.duplicateKey);
        }
        QCOMPARE(leftRows, QSet<int>({0, 1}));
        QCOMPARE(rightRows, QSet<int>({0, 1, 2}));
        QCOMPARE(session.comparison().rows.size(), 3);
        QVERIFY(!session.comparison().warnings.isEmpty());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *model = widget->findChild<QTableView *>("leftTable")->model();
        QCOMPARE(model->rowCount(), 3);
        QVERIFY(model->data(model->index(0, 0), Qt::ToolTipRole).toString().contains("Duplicate key"));
    }

    void reloadKeepsUniqueSelectedDifferenceWhenRowsMove()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.csv");
        const auto rightPath = directory.filePath("right.csv");
        writeFile(leftPath, "id,value\na,old\nb,old\n");
        writeFile(rightPath, "id,value\na,changed\nb,changed\n");
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        auto options = session.comparisonOptions();
        options.alignment = Table::RowAlignment::Position;
        QVERIFY(session.setComparisonOptions(options));
        session.lastDifference();
        QCOMPARE(session.currentDifference(), 1);
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *table = widget->findChild<QTableView *>("leftTable");
        QVERIFY(table);
        QCOMPARE(table->currentIndex().data().toString(), QString("b"));

        writeFile(leftPath, "id,value\nnew,old\na,old\nb,old\n");
        writeFile(rightPath, "id,value\nnew,changed\na,changed\nb,changed\n");
        QVERIFY(session.reload());
        QCOMPARE(session.currentDifference(), 2);
        QCOMPARE(table->currentIndex().data().toString(), QString("b"));
    }

    void reloadAndPairFailureAreAtomic()
    {
        QTemporaryDir directory;
        const auto leftPath = directory.filePath("left.csv"), rightPath = directory.filePath("right.csv");
        const auto newLeft = directory.filePath("new-left.csv"), badRight = directory.filePath("bad-right.csv");
        writeFile(leftPath, "id,value\n1,left\n");
        writeFile(rightPath, "id,value\n1,left\n");
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        QVERIFY(session.comparison().differences.isEmpty());
        writeFile(rightPath, "id,value\n1,right\n");
        QVERIFY(session.reload());
        QCOMPARE(session.comparison().statistics.differentRows, 1);
        QCOMPARE(session.rightDocument().rows.at(0).at(1), QString("right"));
        const auto oldLeft = session.leftDocument().rows, oldRight = session.rightDocument().rows;
        writeFile(newLeft, "id,value\n9,new\n");
        writeFile(badRight, "id,value\n1,\"unterminated");
        QString error;
        QVERIFY(!session.setPaths(newLeft, badRight, &error));
        QVERIFY(error.contains("Right file"));
        QCOMPARE(session.leftPath(), leftPath);
        QCOMPARE(session.rightPath(), rightPath);
        QCOMPARE(session.leftDocument().rows, oldLeft);
        QCOMPARE(session.rightDocument().rows, oldRight);
        QVERIFY(!session.setPaths(newLeft, directory.filePath("missing.csv"), &error));
        QCOMPARE(session.leftPath(), leftPath);
        QCOMPARE(session.rightPath(), rightPath);
        QCOMPARE(session.leftDocument().rows, oldLeft);
        QCOMPARE(session.rightDocument().rows, oldRight);
        writeFile(leftPath, "id,value\n7,external\n");
        writeFile(rightPath, "id,value\n1,\"bad");
        QVERIFY(!session.reload(&error));
        QCOMPARE(session.leftDocument().rows, oldLeft);
        QCOMPARE(session.rightDocument().rows, oldRight);
        QCOMPARE(session.leftPath(), leftPath);
        QCOMPARE(session.rightPath(), rightPath);
        QCOMPARE(widget->findChild<QLineEdit *>("leftTablePath")->text(), leftPath);
        QCOMPARE(widget->findChild<QLineEdit *>("rightTablePath")->text(), rightPath);
    }

    void relativePathsRemainReloadableAfterDirectoryChange()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        CurrentDirectoryGuard restore;
        writeFile(directory.filePath("left.csv"), "id,value\n1,left\n");
        writeFile(directory.filePath("right.csv"), "id,value\n1,right\n");
        QVERIFY(QDir::setCurrent(directory.path()));
        const QString absoluteLeft = QDir::current().absoluteFilePath("left.csv");
        const QString absoluteRight = QDir::current().absoluteFilePath("right.csv");
        TableCompareSession session("left.csv", "right.csv");
        QString error;
        QVERIFY2(session.open(&error), qPrintable(error));
        QVERIFY(QDir::isAbsolutePath(session.leftPath()));
        QVERIFY(QDir::isAbsolutePath(session.rightPath()));
        QCOMPARE(session.leftPath(), absoluteLeft);
        QCOMPARE(session.rightPath(), absoluteRight);
        QCOMPARE(session.leftDocument().path, absoluteLeft);
        QCOMPARE(session.rightDocument().path, absoluteRight);
        QVERIFY(QDir::setCurrent(restore.original));
        writeFile(absoluteRight, "id,value\n1,left\n");
        QVERIFY2(session.reload(&error), qPrintable(error));
        QCOMPARE(session.leftPath(), absoluteLeft);
        QCOMPARE(session.rightPath(), absoluteRight);
        QCOMPARE(session.rightDocument().rows.at(0).at(1), QString("left"));
        QCOMPARE(session.comparison().statistics.equalRows, 1);
        QVERIFY(session.comparison().differences.isEmpty());
    }

    void unsupportedWorkbookIsExplicit()
    {
        QTemporaryDir directory;
        const auto path = directory.filePath("source.xlsx");
        writeFile(path, "id,value\n1,2\n");
        TableCompareSession session(path, {});
        QString error;
        QVERIFY(!session.open(&error));
        QVERIFY(error.contains("Excel"));
        QVERIFY(error.contains("not supported"));
        QCOMPARE(readFile(path), QByteArray("id,value\n1,2\n"));
    }

    void settingsRoundTripAndLiveApplication()
    {
        QTemporaryDir directory;
        const auto leftPath = directory.filePath("left.txt"), rightPath = directory.filePath("right.tsv");
        writeFile(leftPath, "id||amount||note\n1||10.0||left\n2||20||old\n");
        writeFile(rightPath, "id\tamount\tnote\n2\t20.09\tnew\n1\t10\tright\n");
        TableCompareSession original(leftPath, rightPath);
        Table::ParseOptions left, right;
        left.delimiter = "||";
        left.encoding = "UTF-8";
        right.delimiter = "\t";
        right.encoding = "UTF-8";
        QVERIFY(original.setParseOptions(left, right));
        QVERIFY(original.open());
        auto options = keyNumericRules();
        options.minimumSimilarity = 0.75;
        options.columns[1].relativeTolerance = 0.01;
        QVERIFY(original.setComparisonOptions(options));
        TableCompareSession restored(leftPath, rightPath);
        for (const QString &key : original.sessionSettings()->keys())
            QVERIFY(restored.sessionSettings()->setValue(key, original.sessionSettings()->value(key)));
        QVERIFY(restored.open());
        QCOMPARE(restored.parseOptions(true).delimiter, QString("||"));
        QCOMPARE(restored.parseOptions(false).delimiter, QString("\t"));
        QCOMPARE(restored.parseOptions(true).encoding, QByteArray("UTF-8"));
        QCOMPARE(restored.parseOptions(false).firstRowHeader, true);
        QCOMPARE(restored.comparisonOptions().alignment, Table::RowAlignment::Key);
        QCOMPARE(restored.comparisonOptions().columnMode, Table::ColumnMappingMode::Explicit);
        QCOMPARE(restored.comparisonOptions().minimumSimilarity, 0.75);
        QCOMPARE(restored.comparisonOptions().columns.at(1).absoluteTolerance, 0.1);
        QCOMPARE(restored.comparisonOptions().columns.at(1).relativeTolerance, 0.01);
        QCOMPARE(restored.comparisonOptions().columns.at(2).role, Table::ColumnRole::Ignore);
        QCOMPARE(restored.comparison().statistics.equalRows, 2);
        QVariantList columns = restored.sessionSettings()->value("table.columns").toList();
        QVariantMap numeric = columns[1].toMap();
        numeric["compareFormatting"] = true;
        columns[1] = numeric;
        QVERIFY(restored.sessionSettings()->setValue("table.columns", columns));
        QCOMPARE(restored.comparison().statistics.differentRows, 2);
        QVERIFY(!restored.isDirty());
    }

    void failedParseOptionsKeepDocumentsAndSettings()
    {
        QTemporaryDir directory;
        const auto leftPath = directory.filePath("left.csv"), rightPath = directory.filePath("right.csv");
        writeFile(leftPath, "id,value\n1,2\n");
        writeFile(rightPath, "id,value\n1,3\n");
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        const auto oldLeft = session.leftDocument().rows, oldRight = session.rightDocument().rows;
        Table::ParseOptions left, right;
        left.delimiter = ";";
        right.delimiter = "\"";
        QString error;
        QVERIFY(!session.setParseOptions(left, right, &error));
        QCOMPARE(session.parseOptions(true).delimiter, QString());
        QCOMPARE(session.parseOptions(false).delimiter, QString());
        QCOMPARE(session.leftDocument().rows, oldLeft);
        QCOMPARE(session.rightDocument().rows, oldRight);
        QCOMPARE(session.leftPath(), leftPath);
        QCOMPARE(session.rightPath(), rightPath);
        QSignalSpy errors(&session, &CompareSession::errorReported);
        session.sessionSettings()->setValue("table.right.delimiter", QString("\""));
        QCOMPARE(errors.count(), 1);
        QCOMPARE(session.sessionSettings()->value("table.right.delimiter").toString(), QString());
        QCOMPARE(session.parseOptions(false).delimiter, QString());
        QCOMPARE(session.leftDocument().rows, oldLeft);
        QCOMPARE(session.rightDocument().rows, oldRight);
    }

    void restoredLiteralDelimiterDoesNotBecomePreset()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.txt");
        const auto rightPath = directory.filePath("right.txt");
        writeFile(leftPath, "idAuto delimitervalue\naAuto delimiterleft\n");
        writeFile(rightPath, "idAuto delimitervalue\naAuto delimiterright\n");
        TableCompareSession session(leftPath, rightPath);
        Table::ParseOptions literal;
        literal.delimiter = QStringLiteral("Auto delimiter");
        QVERIFY(session.setParseOptions(literal, literal));
        QVERIFY(session.open());
        QCOMPARE(session.leftDocument().columnCount(), 2);
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *left = widget->findChild<QComboBox *>("leftTableDelimiter");
        auto *right = widget->findChild<QComboBox *>("rightTableDelimiter");
        auto *apply = button(widget.data(), "Apply formats");
        QVERIFY(left && right && apply);
        QCOMPARE(left->currentText(), literal.delimiter);
        QCOMPARE(right->currentText(), literal.delimiter);
        widget->show();
        QVERIFY(QTest::qWaitForWindowExposed(widget.data()));
        left->lineEdit()->setFocus();
        QTest::keyClick(left->lineEdit(), Qt::Key_Return);
        apply->setFocus();
        apply->click();
        QCOMPARE(session.parseOptions(true).delimiter, literal.delimiter);
        QCOMPARE(session.parseOptions(false).delimiter, literal.delimiter);
        QCOMPARE(session.leftDocument().columnCount(), 2);
        left->setCurrentIndex(0);
        apply->click();
        QVERIFY(session.parseOptions(true).delimiter.isEmpty());
        QCOMPARE(session.parseOptions(false).delimiter, literal.delimiter);
    }

    void pressingReturnKeepsTypedCustomDelimiterLiteral()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.txt");
        const auto rightPath = directory.filePath("right.txt");
        writeFile(leftPath, "id||value\n1||same\n");
        writeFile(rightPath, "id,value\n1,same\n");
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *left = widget->findChild<QComboBox *>("leftTableDelimiter");
        auto *apply = button(widget.data(), "Apply formats");
        QVERIFY(left && apply && left->lineEdit());
        const int presets = left->count();
        left->setEditText(QStringLiteral("||"));
        QTest::keyClick(left->lineEdit(), Qt::Key_Return);
        apply->click();
        QCOMPARE(session.parseOptions(true).delimiter, QStringLiteral("||"));
        QCOMPARE(session.leftDocument().columnCount(), 2);
        QCOMPARE(left->count(), presets);
    }

    void keyboardOpensReadOnlyDetailsForActiveCell()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.csv");
        const auto rightPath = directory.filePath("right.csv");
        writeFile(leftPath, "id,value\na,LEFT\n");
        writeFile(rightPath, "id,value\na,RIGHT\n");
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *left = widget->findChild<QTableView *>("leftTable");
        auto *right = widget->findChild<QTableView *>("rightTable");
        QVERIFY(left && right);
        widget->show();
        QApplication::setActiveWindow(widget.data());
        const auto openWithKey = [&](QTableView *view, Qt::Key key, Qt::KeyboardModifiers modifiers,
                                     bool autoRepeat = false) {
            view->setFocus();
            view->setCurrentIndex(view->model()->index(0, 1));
            QCoreApplication::processEvents();
            QString body;
            QTimer timer;
            timer.setSingleShot(true);
            connect(&timer, &QTimer::timeout, widget.data(), [&] {
                if (auto *dialog = widget->findChild<QDialog *>()) {
                    if (auto *text = dialog->findChild<QTextEdit *>(); text && text->isReadOnly())
                        body = text->toPlainText();
                    dialog->accept();
                }
            });
            timer.start(0);
            if (autoRepeat) {
                QKeyEvent repeat(QEvent::KeyPress, key, modifiers, QString(), true);
                QApplication::sendEvent(view, &repeat);
            } else {
                QTest::keyClick(view, key, modifiers);
            }
            return body;
        };
        QCOMPARE(openWithKey(left, Qt::Key_Return, Qt::NoModifier), QString("LEFT"));
        QCOMPARE(openWithKey(right, Qt::Key_Enter, Qt::KeypadModifier), QString("RIGHT"));
        QVERIFY(openWithKey(left, Qt::Key_Return, Qt::ControlModifier).isEmpty());
        QVERIFY(openWithKey(right, Qt::Key_Enter, Qt::KeypadModifier, true).isEmpty());
    }

    void formatControlsApplyIndependentDelimiters()
    {
        QTemporaryDir directory;
        const auto leftPath = directory.filePath("left.txt"), rightPath = directory.filePath("right.txt");
        writeFile(leftPath, "id||value\n1||same\n");
        writeFile(rightPath, "id;;value\n1;;same\n");
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *left = widget->findChild<QComboBox *>("leftTableDelimiter");
        auto *right = widget->findChild<QComboBox *>("rightTableDelimiter");
        QVERIFY(left && right);
        left->setEditText("||");
        right->setEditText(";;");
        auto *apply = button(widget.data(), "Apply formats");
        QVERIFY(apply);
        apply->click();
        QCOMPARE(session.parseOptions(true).delimiter, QString("||"));
        QCOMPARE(session.parseOptions(false).delimiter, QString(";;"));
        QCOMPARE(session.leftDocument().columnCount(), 2);
        QCOMPARE(session.rightDocument().columnCount(), 2);
        QCOMPARE(session.comparison().statistics.equalRows, 1);
        QVERIFY(session.comparison().ok());
        QVERIFY(widget->findChild<QLabel *>("tableWarnings")->text().contains("different parsing formats"));
    }

    void newTablePairStartsAtItsFirstDifference()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto oldLeft = directory.filePath("old-left.csv");
        const auto oldRight = directory.filePath("old-right.csv");
        const auto newLeft = directory.filePath("new-left.csv");
        const auto newRight = directory.filePath("new-right.csv");
        writeFile(oldLeft, "id,value\na,1\nb,2\nc,3\n");
        writeFile(oldRight, "id,value\na,4\nb,5\nc,6\n");
        writeFile(newLeft, "id,value\nx,10\ny,20\nz,30\n");
        TableCompareSession session(oldLeft, oldRight);
        QVERIFY(session.open());
        auto options = session.comparisonOptions();
        options.alignment = Table::RowAlignment::Position;
        QVERIFY(session.setComparisonOptions(options));
        session.lastDifference();
        QCOMPARE(session.currentDifference(), 2);
        QVERIFY(session.reload());
        QCOMPARE(session.currentDifference(), 2);
        QVERIFY(!session.setPaths(newLeft, newRight));
        QCOMPARE(session.currentDifference(), 2);

        writeFile(newRight, "id,value\nx,40\ny,50\nz,60\n");
        QVERIFY(session.setPaths(newLeft, newRight));
        QCOMPARE(session.comparison().differences.size(), 3);
        QCOMPARE(session.currentDifference(), 0);
    }

    void differenceButtonsDisableAtBoundaries()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto left = directory.filePath("left.csv");
        const auto right = directory.filePath("right.csv");
        writeFile(left, "id,value\na,one\nb,two\n");
        writeFile(right, "id,value\na,one\nb,two\n");
        TableCompareSession session(left, right);
        QVERIFY(session.open());
        auto options = session.comparisonOptions();
        options.alignment = Table::RowAlignment::Position;
        QVERIFY(session.setComparisonOptions(options));
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *prev = button(widget.data(), "Previous difference");
        auto *next = button(widget.data(), "Next difference");
        QVERIFY(prev && next);
        QVERIFY(!prev->isEnabled());
        QVERIFY(!next->isEnabled());

        writeFile(right, "id,value\na,changed-one\nb,changed-two\n");
        QVERIFY(session.reload());
        QCOMPARE(session.comparison().differences.size(), 2);
        QVERIFY(!prev->isEnabled());
        QVERIFY(next->isEnabled());
        next->click();
        QCOMPARE(session.currentDifference(), 1);
        QVERIFY(prev->isEnabled());
        QVERIFY(!next->isEnabled());
        prev->click();
        QCOMPARE(session.currentDifference(), 0);
        QVERIFY(!prev->isEnabled());
        QVERIFY(next->isEnabled());

        writeFile(right, "id,value\na,one\nb,two\n");
        QVERIFY(session.reload());
        QCOMPARE(session.currentDifference(), -1);
        QVERIFY(!prev->isEnabled());
        QVERIFY(!next->isEnabled());
    }

    void differenceNavigationSelectsAlignedRows()
    {
        QTemporaryDir directory;
        const auto leftPath = directory.filePath("left.csv"), rightPath = directory.filePath("right.csv");
        writeFile(leftPath, "id,value\n1,left\n2,same\n3,left\n4,same\n");
        writeFile(rightPath, "id,value\n1,right\n2,same\n3,right\n4,same\n");
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        auto options = session.comparisonOptions();
        options.alignment = Table::RowAlignment::Position;
        QVERIFY(session.setComparisonOptions(options));
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *left = widget->findChild<QTableView *>("leftTable");
        auto *right = widget->findChild<QTableView *>("rightTable");
        QCOMPARE(session.comparison().differences.size(), 2);
        session.firstDifference();
        QCOMPARE(session.currentDifference(), 0);
        QCOMPARE(left->selectionModel()->selectedRows().first().row(), 0);
        session.nextDifference();
        QCOMPARE(session.currentDifference(), 1);
        QCOMPARE(left->selectionModel()->selectedRows().first().row(), 2);
        QCOMPARE(right->selectionModel()->selectedRows().first().row(), 2);
        session.nextDifference();
        QCOMPARE(session.currentDifference(), 1);
        session.previousDifference();
        QCOMPARE(session.currentDifference(), 0);
        session.previousDifference();
        QCOMPARE(session.currentDifference(), 0);
        widget->findChild<QCheckBox *>("differenceOnly")->setChecked(true);
        session.lastDifference();
        QCOMPARE(left->selectionModel()->selectedRows().first().row(), 1);
        QCOMPARE(right->selectionModel()->selectedRows().first().row(), 1);
    }

    void gridKeyboardSelectionTracksDifference_data()
    {
        QTest::addColumn<bool>("leftSide");
        QTest::addColumn<bool>("filterRows");
        QTest::newRow("left-all") << true << false;
        QTest::newRow("right-all") << false << false;
        QTest::newRow("left-filtered") << true << true;
        QTest::newRow("right-filtered") << false << true;
    }

    void gridKeyboardSelectionTracksDifference()
    {
        QFETCH(bool, leftSide);
        QFETCH(bool, filterRows);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.csv");
        const auto rightPath = directory.filePath("right.csv");
        const QByteArray leftBytes = "id,value\n1,left1\n2,equal\n3,left3\n4,equal\n5,left5\n";
        const QByteArray rightBytes = "value,id\nright1,1\nequal,2\nright3,3\nequal,4\nright5,5\n";
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        auto options = session.comparisonOptions();
        options.columnMode = Table::ColumnMappingMode::AutoName;
        options.alignment = Table::RowAlignment::Position;
        QVERIFY(session.setComparisonOptions(options));
        QCOMPARE(session.comparison().differences, QVector<int>({0, 2, 4}));
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *active = widget->findChild<QTableView *>(leftSide ? "leftTable" : "rightTable");
        auto *other = widget->findChild<QTableView *>(leftSide ? "rightTable" : "leftTable");
        auto *next = button(widget.data(), "Next difference");
        auto *previous = button(widget.data(), "Previous difference");
        QVERIFY(active && other && next && previous);
        widget->resize(1100, 720);
        widget->show();
        widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        widget->findChild<QCheckBox *>("differenceOnly")->setChecked(filterRows);
        active->setFocus();
        QTRY_VERIFY(active->hasFocus());
        QCOMPARE(active->currentIndex().row(), 0);
        QCOMPARE(other->currentIndex().row(), 0);
        QCOMPARE(session.currentDifference(), 0);
        QVERIFY(!previous->isEnabled());
        QSignalSpy changed(&session, &TableCompareSession::currentDifferenceChanged);

        // Navigate and extend a row selection using the keyboard, not a mouse click.
        QTest::keyClick(active, Qt::Key_Down, Qt::ShiftModifier);
        QCOMPARE(active->currentIndex().row(), 1);
        if (!filterRows) {
            // Keep the existing last-difference state while on an equal row.
            QCOMPARE(session.currentDifference(), 0);
            QCOMPARE(other->currentIndex().row(), 0);
            QCOMPARE(changed.count(), 0);
            QTest::keyClick(active, Qt::Key_Down, Qt::ShiftModifier);
        }
        const int middle = filterRows ? 1 : 2;
        const int last = filterRows ? 2 : 4;
        QCOMPARE(active->currentIndex().row(), middle);
        QCOMPARE(session.currentDifference(), 1);
        QCOMPARE(other->currentIndex().row(), middle);
        QCOMPARE(changed.count(), 1);
        QCOMPARE(active->selectionModel()->selectedRows().size(), middle + 1);
        QCOMPARE(other->selectionModel()->selectedRows().size(), 1);
        QVERIFY(previous->isEnabled() && next->isEnabled());
        QTest::keySequence(active, QKeySequence::Copy);
        QString expected = leftSide ? QStringLiteral("1\tleft1\n") : QStringLiteral("1\tright1\n");
        if (!filterRows) expected += QStringLiteral("2\tequal\n");
        expected += leftSide ? QStringLiteral("3\tleft3") : QStringLiteral("3\tright3");
        QCOMPARE(QApplication::clipboard()->text(), expected);

        // Explicit difference navigation still selects just one row in each pane.
        next->click();
        QCOMPARE(session.currentDifference(), 2);
        QCOMPARE(active->currentIndex().row(), last);
        QCOMPARE(other->currentIndex().row(), last);
        QCOMPARE(active->selectionModel()->selectedRows().size(), 1);
        QCOMPARE(changed.count(), 2);
        QVERIFY(!next->isEnabled());
        active->setFocus();
        QTest::keyClick(active, Qt::Key_Up);
        if (!filterRows) {
            QCOMPARE(session.currentDifference(), 2);
            QTest::keyClick(active, Qt::Key_Up);
        }
        QCOMPARE(session.currentDifference(), 1);
        QCOMPARE(other->currentIndex().row(), middle);
        QCOMPARE(changed.count(), 3);

        // A normal mouse click also updates once, without duplicate signals.
        QTest::mouseClick(active->viewport(), Qt::LeftButton, Qt::NoModifier,
                          active->visualRect(active->model()->index(0, 0)).center());
        QCOMPARE(session.currentDifference(), 0);
        QCOMPARE(other->currentIndex().row(), 0);
        QCOMPARE(changed.count(), 4);
        QVERIFY(!session.isDirty() && !session.canSave());
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
    }

    void horizontalScrollSourceSurvivesPeerClamp_data()
    {
        QTest::addColumn<bool>("longLeft");
        QTest::addColumn<bool>("peerNoRange");
        QTest::newRow("left-longer") << true << false;
        QTest::newRow("right-longer") << false << false;
        QTest::newRow("left-narrow-peer-no-range") << true << true;
        QTest::newRow("right-narrow-peer-no-range") << false << true;
    }

    void horizontalScrollSourceSurvivesPeerClamp()
    {
        QFETCH(bool, longLeft);
        QFETCH(bool, peerNoRange);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto lp = directory.filePath("left.csv"), rp = directory.filePath("right.csv");
        QByteArray lb("id,name,constant,value\n"), rb("value,id,constant,name\n");
        for (int i = 0; i < 60; ++i) {
            const QByteArray id = QByteArray::number(i);
            const bool changed = (i % 2 == 0);
            const QByteArray lName = changed ? QByteArray("left-") + id : QByteArray("same-") + id;
            const QByteArray rName = changed ? QByteArray("right-") + id : lName;
            const QByteArray lValue = changed ? QByteArray("L") + id : QByteArray("E") + id;
            const QByteArray rValue = changed ? QByteArray("R") + id : lValue;
            lb += id + "," + lName + ",constant," + lValue + "\n";
            rb += rValue + "," + id + ",constant," + rName + "\n";
        }
        writeFile(lp, lb); writeFile(rp, rb);
        TableCompareSession session(lp, rp);
        QVERIFY(session.open());
        auto options = session.comparisonOptions();
        options.columnMode = Table::ColumnMappingMode::AutoName;
        options.alignment = Table::RowAlignment::Position;
        QVERIFY(session.setComparisonOptions(options));
        QCOMPARE(session.comparison().differences.size(), 30);
        QCOMPARE(session.comparison().columns[3].right, 0);
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *source = widget->findChild<QTableView *>(longLeft ? "leftTable" : "rightTable");
        auto *peer = widget->findChild<QTableView *>(longLeft ? "rightTable" : "leftTable");
        QVERIFY(source && peer);
        widget->resize(760, 720);
        widget->show();
        widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        // Real independent user-adjustable column widths imply unequal legal
        // horizontal offsets even when the two views show the same mapped cells.
        for (int col = 0; col < 4; ++col) {
            source->setColumnWidth(col, 400);
            peer->setColumnWidth(col, peerNoRange ? 50 : 155);
        }
        QCoreApplication::processEvents();
        auto *sh = source->horizontalScrollBar(), *ph = peer->horizontalScrollBar();
        auto *sv = source->verticalScrollBar(), *pv = peer->verticalScrollBar();
        QVERIFY(sh->maximum() > ph->maximum() + 200);
        if (peerNoRange) QCOMPARE(ph->maximum(), 0);
        else QVERIFY(ph->maximum() > 0);
        QVERIFY(sv->maximum() > 40 && pv->maximum() > 40);
        sh->setValue(0); ph->setValue(0);
        const auto far = source->model()->index(0, 3);
        QVERIFY(far.isValid());
        QCOMPARE(source->currentIndex().row(), 0);
        QCOMPARE(peer->currentIndex().row(), 0);
        QVERIFY(!source->viewport()->rect().intersects(source->visualRect(far)));
        QSignalSpy sourceMoved(sh, &QScrollBar::valueChanged);
        QSignalSpy peerMoved(ph, &QScrollBar::valueChanged);
        QSignalSpy navigation(&session, &TableCompareSession::currentDifferenceChanged);
        QSignalSpy comparisons(&session, &TableCompareSession::comparisonChanged);
        const quint64 revision = session.dirtyRevision();

        // A real scrollbar key action must be able to reach the source's own
        // maximum. The peer clamps once, not recursively driving the source back.
        QTest::keyClick(sh, Qt::Key_End);
        QCoreApplication::processEvents();
        qInfo() << "horizontal source/peer offsets" << sh->value() << sh->maximum()
                << ph->value() << ph->maximum() << "source signals" << sourceMoved.count()
                << "peer signals" << peerMoved.count() << "source cell" << source->visualRect(far)
                << "viewport" << source->viewport()->rect();
        QCOMPARE(sh->value(), sh->maximum());
        QCOMPARE(ph->value(), ph->maximum());
        QCOMPARE(sourceMoved.count(), 1);
        QCOMPARE(peerMoved.count(), peerNoRange ? 0 : 1);
        QCOMPARE(navigation.count(), 0);
        QCOMPARE(comparisons.count(), 0);
        const int rightmost = sh->value();

        const QRect visible = source->visualRect(far).intersected(source->viewport()->rect());
        QVERIFY(!visible.isEmpty());
        QCOMPARE(source->indexAt(visible.center()), far);
        QTest::mouseClick(source->viewport(), Qt::LeftButton, Qt::NoModifier, visible.center());
        QCOMPARE(source->currentIndex(), far);
        QTRY_VERIFY(source->hasFocus());
        QCOMPARE(sh->value(), rightmost);
        QCOMPARE(ph->value(), ph->maximum());
        QCOMPARE(navigation.count(), 0);
        auto *copy = source->findChild<QAction *>("tableCopyCell");
        QVERIFY(copy && copy->isEnabled());
        auto *clipboard = QApplication::clipboard();
        const QString previousClipboard = clipboard->text();
        copy->trigger();
        const QString copied = clipboard->text();
        clipboard->setText(previousClipboard);
        QCOMPARE(copied, longLeft ? QStringLiteral("L0") : QStringLiteral("R0"));

        // A normal row move on the source must not let the synchronized peer
        // (whose own current cell is still column zero) pan the source back.
        QTest::keyClick(source, Qt::Key_Down);
        QCOMPARE(source->currentIndex().row(), 1);
        QCOMPARE(source->currentIndex().column(), 3);
        QCOMPARE(session.currentDifference(), 0);
        // Qt's own scrollTo for a cell wider than its viewport can align the
        // cell's left edge rather than keep the scrollbar at absolute maximum.
        // This equal row does not invoke difference navigation. Use its actual
        // legal native position as the control, still beyond the peer's range.
        const int nativeSourceAfterEqual = sh->value();
        QVERIFY(nativeSourceAfterEqual > ph->maximum());
        QCOMPARE(ph->value(), ph->maximum());
        const QRect equalVisible = source->visualRect(source->currentIndex()).intersected(source->viewport()->rect());
        QVERIFY(!equalVisible.isEmpty());
        QCOMPARE(source->indexAt(equalVisible.center()), source->currentIndex());
        QTest::keyClick(source, Qt::Key_Down);
        QCOMPARE(source->currentIndex().row(), 2);
        QCOMPARE(source->currentIndex().column(), 3);
        QCOMPARE(session.currentDifference(), 1);
        QCOMPARE(peer->currentIndex().row(), 2);
        QCOMPARE(sh->value(), nativeSourceAfterEqual);
        const QRect differenceVisible = source->visualRect(source->currentIndex()).intersected(source->viewport()->rect());
        QVERIFY(!differenceVisible.isEmpty());
        QCOMPARE(source->indexAt(differenceVisible.center()), source->currentIndex());
        QCOMPARE(ph->value(), ph->maximum());
        QCOMPARE(navigation.count(), 1);
        QCOMPARE(comparisons.count(), 0);

        // When the shorter side is genuinely scrolled by the user, it becomes
        // the source in turn. A zero-range scrollbar has no movement to emit.
        if (!peerNoRange) {
            QTest::keyClick(ph, Qt::Key_Home);
            QCOMPARE(ph->value(), 0);
            QCOMPARE(sh->value(), 0);
            QTest::keyClick(ph, Qt::Key_End);
            QCOMPARE(ph->value(), ph->maximum());
            QCOMPARE(sh->value(), ph->value());
        }
        QTest::keyClick(sh, Qt::Key_Home);
        QCOMPARE(sh->value(), 0);
        QCOMPARE(ph->value(), 0);
        sv->setValue(10);
        QCOMPARE(pv->value(), 10);
        QTest::keyClick(sv, Qt::Key_Down);
        QVERIFY(sv->value() > 10);
        QCOMPARE(pv->value(), sv->value());
        QCOMPARE(source->currentIndex().row(), 2);
        QCOMPARE(source->currentIndex().column(), 3);
        QCOMPARE(peer->currentIndex().row(), 2);
        QCOMPARE(session.currentDifference(), 1);
        QCOMPARE(navigation.count(), 1);
        QCOMPARE(comparisons.count(), 0);
        QCOMPARE(session.dirtyRevision(), revision);
        QVERIFY(!session.isDirty() && !session.canSave());
        QCOMPARE(readFile(lp), lb); QCOMPARE(readFile(rp), rb);
    }

    void columnVisibilityPreservesSelectedRows_data()
    {
        QTest::addColumn<bool>("leftSide");
        QTest::addColumn<bool>("filterRows");
        QTest::addColumn<bool>("shiftRange");
        QTest::newRow("left-ctrl-current-column-hidden") << true << false << false;
        QTest::newRow("right-shift-current-column-visible") << false << false << true;
        QTest::newRow("left-filtered-ctrl") << true << true << false;
        QTest::newRow("right-filtered-shift") << false << true << true;
    }

    void columnVisibilityPreservesSelectedRows()
    {
        QFETCH(bool, leftSide);
        QFETCH(bool, filterRows);
        QFETCH(bool, shiftRange);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString leftPath = directory.filePath("left.csv"), rightPath = directory.filePath("right.csv");
        const QByteArray leftBytes = "id,name,constant,value\n"
            "1,left-one,same,L1\n2,equal-two,same,E2\n3,left-three,same,L3\n"
            "4,equal-four,same,E4\n5,left-five,same,L5\n";
        const QByteArray rightBytes = "value,id,constant,name\n"
            "R1,1,same,right-one\nE2,2,same,equal-two\nR3,3,same,right-three\n"
            "E4,4,same,equal-four\nR5,5,same,right-five\n";
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        auto options = session.comparisonOptions();
        options.columnMode = Table::ColumnMappingMode::AutoName;
        options.alignment = Table::RowAlignment::Position;
        QVERIFY(session.setComparisonOptions(options));
        QCOMPARE(session.comparison().differences, QVector<int>({0, 2, 4}));
        QCOMPARE(session.comparison().columns.size(), 4);
        QCOMPARE(session.comparison().columns[0].right, 1);
        QCOMPARE(session.comparison().columns[1].right, 3);
        QCOMPARE(session.comparison().columns[2].right, 2);
        QCOMPARE(session.comparison().columns[3].right, 0);

        QScopedPointer<QWidget> widget(session.createWidget());
        auto *active = widget->findChild<QTableView *>(leftSide ? "leftTable" : "rightTable");
        auto *other = widget->findChild<QTableView *>(leftSide ? "rightTable" : "leftTable");
        auto *cols = widget->findChild<QCheckBox *>("differenceColumnsOnly");
        auto *rows = widget->findChild<QCheckBox *>("differenceOnly");
        auto *previous = button(widget.data(), "Previous difference");
        QVERIFY(active && other && cols && rows && previous);
        auto *model = qobject_cast<TableGridModel *>(active->model());
        auto *otherModel = qobject_cast<TableGridModel *>(other->model());
        QVERIFY(model && otherModel);
        auto *copyCell = active->findChild<QAction *>("tableCopyCell");
        auto *copyRows = active->findChild<QAction *>("tableCopyRows");
        QVERIFY(copyCell && copyRows);
        widget->resize(shiftRange ? 760 : 1550, 720);
        widget->show();
        widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        if (shiftRange) {
            for (int column = 0; column < model->columnCount(); ++column) {
                active->setColumnWidth(column, 400);
                other->setColumnWidth(column, 155);
            }
            QCoreApplication::processEvents();
            QVERIFY(active->horizontalScrollBar()->maximum() > other->horizontalScrollBar()->maximum());
        }
        if (filterRows) QTest::mouseClick(rows, Qt::LeftButton);
        QCOMPARE(rows->isChecked(), filterRows);
        QCOMPARE(model->rowCount(), filterRows ? 3 : 5);
        QVERIFY(!cols->isChecked());
        const int startingColumn = shiftRange ? 3 : 0;
        auto click = [&](int row, Qt::KeyboardModifiers modifiers) {
            const QModelIndex target = model->index(row, startingColumn);
            if (!target.isValid() || active->isColumnHidden(startingColumn)) {
                qWarning() << "selection fixture target invalid or hidden" << row << startingColumn;
                return false;
            }
            // CI windows can be narrower than the requested top-level size.
            // A mapped cell at column 3 may be horizontally off-screen before
            // the first click. Scroll to the actual target just as a user would,
            // without selecting it or changing any comparison/filter settings.
            const QRect before = active->visualRect(target);
            active->scrollTo(target, QAbstractItemView::EnsureVisible);
            QCoreApplication::processEvents();
            const QRect viewport = active->viewport()->rect();
            const QRect cell = active->visualRect(target);
            const QRect visible = cell.intersected(viewport);
            if (visible.isEmpty()) {
                qWarning() << "selection fixture target still outside viewport"
                           << row << startingColumn << "before" << before
                           << "cell" << cell << "viewport" << viewport;
                return false;
            }
            // Use a genuinely visible part of the cell, even when a wide cell
            // itself is larger than a platform's available viewport.
            const QPoint pos = visible.center();
            const QModelIndex hit = active->indexAt(pos);
            qInfo() << "selection fixture target" << row << startingColumn
                    << "before" << before << "cell" << cell << "viewport" << viewport
                    << "visible" << visible << "click" << pos << "hit" << hit.row() << hit.column()
                    << "hscroll" << active->horizontalScrollBar()->value();
            if (!viewport.contains(pos) || hit != target) return false;
            QTest::mouseClick(active->viewport(), Qt::LeftButton, modifiers, pos);
            const QModelIndex current = active->currentIndex();
            if (current != target)
                qWarning() << "selection fixture click selected" << current.row() << current.column()
                           << "instead of" << row << startingColumn;
            return current == target;
        };
        QVERIFY(click(0, Qt::NoModifier));
        QTRY_VERIFY(active->hasFocus());
        if (shiftRange) {
            QTest::keyClick(active, Qt::Key_Down, Qt::ShiftModifier);
            QTest::keyClick(active, Qt::Key_Down, Qt::ShiftModifier);
        } else {
            QVERIFY(click(2, Qt::ControlModifier));
        }
        const auto selected = [](QTableView *table) {
            QVector<int> result;
            const auto *grid = qobject_cast<TableGridModel *>(table->model());
            for (const QModelIndex &index : table->selectionModel()->selectedRows()) {
                result.append(grid->resultRow(index.row()));
            }
            std::sort(result.begin(), result.end());
            return result;
        };
        const QVector<int> expected = filterRows
            ? (shiftRange ? QVector<int>{0, 2, 4} : QVector<int>{0, 4})
            : (shiftRange ? QVector<int>{0, 1, 2} : QVector<int>{0, 2});
        QCOMPARE(selected(active), expected);
        QCOMPARE(active->currentIndex().column(), startingColumn);
        QCOMPARE(model->resultRow(active->currentIndex().row()), expected.last());
        const auto otherSelection = selected(other);
        const int otherResultRow = otherModel->resultRow(other->currentIndex().row());
        const int originalOtherCol = other->currentIndex().column();
        const int currentDifference = session.currentDifference();
        QCOMPARE(currentDifference, filterRows ? 2 : 1);
        const int expectedColumn = shiftRange ? 3 : 1;

        QSignalSpy resetActive(model, &QAbstractItemModel::modelReset);
        QSignalSpy resetOther(otherModel, &QAbstractItemModel::modelReset);
        QSignalSpy navigation(&session, &TableCompareSession::currentDifferenceChanged);
        QSignalSpy recompare(&session, &TableCompareSession::comparisonChanged);
        auto *clipboard = QApplication::clipboard();
        const QString originalClipboard = clipboard->text();
        const auto tsv = [&](bool onlyDifferences) {
            QStringList records;
            const QStringList leftNames{"left-one", "equal-two", "left-three", "equal-four", "left-five"};
            const QStringList rightNames{"right-one", "equal-two", "right-three", "equal-four", "right-five"};
            const QStringList leftValues{"L1", "E2", "L3", "E4", "L5"};
            const QStringList rightValues{"R1", "E2", "R3", "E4", "R5"};
            for (int resultRow : expected) {
                const QString name = (leftSide ? leftNames : rightNames).at(resultRow);
                const QString value = (leftSide ? leftValues : rightValues).at(resultRow);
                records.append(onlyDifferences ? QStringList{name, value}.join(QLatin1Char('\t'))
                    : QStringList{QString::number(resultRow + 1), name, "same", value}.join(QLatin1Char('\t')));
            }
            return records.join(QLatin1Char('\n'));
        };
        const auto copy = [&]() {
            clipboard->setText(QStringLiteral("before table copy"));
            active->setFocus(Qt::OtherFocusReason);
            QTest::keySequence(active, QKeySequence::Copy);
            const QString copied = clipboard->text();
            clipboard->setText(originalClipboard);
            return copied;
        };

        QTest::mouseClick(cols, Qt::LeftButton);
        QTRY_VERIFY(cols->isChecked());
        for (auto *table : {active, other}) {
            QVERIFY(table->isColumnHidden(0) && !table->isColumnHidden(1));
            QVERIFY(table->isColumnHidden(2) && !table->isColumnHidden(3));
        }
        // Capture the real symptomatic copy before asserting the selection.
        const QString copied = copy();
        qInfo() << "column-only filter selected" << selected(active) << "expected" << expected
                << "model resets" << resetActive.count() << resetOther.count()
                << "actual TSV" << copied << "expected TSV" << tsv(true);
        QCOMPARE(copied, tsv(true));
        QCOMPARE(selected(active), expected);
        QCOMPARE(selected(other), otherSelection);
        QCOMPARE(model->resultRow(active->currentIndex().row()), expected.last());
        QCOMPARE(active->currentIndex().column(), expectedColumn);
        QCOMPARE(otherModel->resultRow(other->currentIndex().row()), otherResultRow);
        QCOMPARE(other->currentIndex().column(),
                 (originalOtherCol == 0 || originalOtherCol == 2) ? 1 : originalOtherCol);
        QCOMPARE(session.currentDifference(), currentDifference);
        QVERIFY(copyCell->isEnabled() && copyRows->isEnabled());
        const QString currentText = active->currentIndex().data(Qt::EditRole).toString();
        clipboard->setText(QStringLiteral("before current cell"));
        copyCell->trigger();
        const QString copiedCell = clipboard->text();
        clipboard->setText(originalClipboard);
        QCOMPARE(copiedCell, currentText);

        QTest::mouseClick(cols, Qt::LeftButton);
        QTRY_VERIFY(!cols->isChecked());
        for (auto *table : {active, other})
            for (int c = 0; c < 4; ++c) QVERIFY(!table->isColumnHidden(c));
        QCOMPARE(selected(active), expected);
        QCOMPARE(selected(other), otherSelection);
        QCOMPARE(model->resultRow(active->currentIndex().row()), expected.last());
        QCOMPARE(active->currentIndex().column(), expectedColumn);
        QCOMPARE(copy(), tsv(false));
        QCOMPARE(resetActive.count(), 0);
        QCOMPARE(resetOther.count(), 0);
        QCOMPARE(navigation.count(), 0);
        QCOMPARE(recompare.count(), 0);

        // A later explicit difference command still performs its ordinary
        // single-row navigation, instead of being frozen by the display filter.
        QVERIFY(previous->isEnabled());
        QTest::mouseClick(previous, Qt::LeftButton);
        QCOMPARE(session.currentDifference(), currentDifference - 1);
        const int previousRow = session.comparison().differences.at(currentDifference - 1);
        QCOMPARE(selected(active), QVector<int>{previousRow});
        QCOMPARE(selected(other), QVector<int>{previousRow});
        QCOMPARE(navigation.count(), 1);
        QVERIFY(!session.isDirty() && !session.canSave());
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
    }

    void allDifferenceColumnsHiddenPreserveSelection_data()
    {
        QTest::addColumn<bool>("selectRows");
        QTest::newRow("selected-rows") << true;
        QTest::newRow("no-selection") << false;
    }

    void allDifferenceColumnsHiddenPreserveSelection()
    {
        QFETCH(bool, selectRows);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString left = directory.filePath("left.csv"), right = directory.filePath("right.csv");
        const QByteArray bytes = "id,name,constant,value\n1,one,same,A\n2,two,same,B\n3,three,same,C\n4,four,same,D\n";
        writeFile(left, bytes); writeFile(right, bytes);
        TableCompareSession session(left, right);
        QVERIFY(session.open());
        QVERIFY(session.comparison().differences.isEmpty());
        QCOMPARE(session.currentDifference(), -1);
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *table = widget->findChild<QTableView *>("leftTable");
        auto *other = widget->findChild<QTableView *>("rightTable");
        auto *cols = widget->findChild<QCheckBox *>("differenceColumnsOnly");
        QVERIFY(table && other && cols);
        auto *copyCell = table->findChild<QAction *>("tableCopyCell");
        auto *copyRows = table->findChild<QAction *>("tableCopyRows");
        QVERIFY(copyCell && copyRows);
        widget->resize(1550, 720); widget->show(); widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        if (selectRows) {
            const auto first = table->model()->index(0, 2), last = table->model()->index(2, 2);
            QVERIFY(table->viewport()->rect().contains(table->visualRect(first).center()));
            QVERIFY(table->viewport()->rect().contains(table->visualRect(last).center()));
            QTest::mouseClick(table->viewport(), Qt::LeftButton, Qt::NoModifier, table->visualRect(first).center());
            QTest::mouseClick(table->viewport(), Qt::LeftButton, Qt::ControlModifier, table->visualRect(last).center());
            QCOMPARE(table->currentIndex(), last);
        }
        const auto selected = [table] {
            QVector<int> result;
            for (const auto &row : table->selectionModel()->selectedRows()) result.append(row.row());
            std::sort(result.begin(), result.end());
            return result;
        };
        const QVector<int> expected = selectRows ? QVector<int>{0, 2} : QVector<int>{};
        QCOMPARE(selected(), expected);
        // Compare row/column rather than persisting a QModelIndex across a
        // potential regression-caused model reset.
        const int oldRow = table->currentIndex().row(), oldColumn = table->currentIndex().column();
        QSignalSpy reset(table->model(), &QAbstractItemModel::modelReset);
        QSignalSpy resetOther(other->model(), &QAbstractItemModel::modelReset);
        QSignalSpy navigation(&session, &TableCompareSession::currentDifferenceChanged);
        QSignalSpy recompare(&session, &TableCompareSession::comparisonChanged);
        auto *clipboard = QApplication::clipboard();
        const QString originalClipboard = clipboard->text();

        QTest::mouseClick(cols, Qt::LeftButton);
        QTRY_VERIFY(cols->isChecked());
        for (auto *grid : {table, other})
            for (int c = 0; c < grid->model()->columnCount(); ++c) QVERIFY(grid->isColumnHidden(c));
        QVERIFY(!copyCell->isEnabled() && !copyRows->isEnabled());
        clipboard->setText(QStringLiteral("no visible columns"));
        table->setFocus(Qt::OtherFocusReason);
        QTest::keySequence(table, QKeySequence::Copy);
        const QString notCopied = clipboard->text();
        clipboard->setText(originalClipboard);
        QCOMPARE(notCopied, QStringLiteral("no visible columns"));
        qInfo() << "all columns hidden selected" << selected() << "expected" << expected
                << "current" << table->currentIndex().row() << table->currentIndex().column();
        QCOMPARE(selected(), expected);
        if (selectRows) {
            QCOMPARE(table->currentIndex().row(), oldRow);
            QCOMPARE(table->currentIndex().column(), oldColumn);
        }
        QTest::mouseClick(cols, Qt::LeftButton);
        QTRY_VERIFY(!cols->isChecked());
        QCOMPARE(selected(), expected);
        for (int c = 0; c < table->model()->columnCount(); ++c) QVERIFY(!table->isColumnHidden(c));
        if (selectRows) {
            QCOMPARE(table->currentIndex().row(), oldRow);
            QCOMPARE(table->currentIndex().column(), oldColumn);
            QVERIFY(copyCell->isEnabled() && copyRows->isEnabled());
            clipboard->setText(QStringLiteral("before restored copy"));
            table->setFocus(Qt::OtherFocusReason);
            QTest::keySequence(table, QKeySequence::Copy);
            const QString copied = clipboard->text();
            clipboard->setText(originalClipboard);
            QCOMPARE(copied, QStringLiteral("1\tone\tsame\tA\n3\tthree\tsame\tC"));
        }
        QCOMPARE(reset.count(), 0);
        QCOMPARE(resetOther.count(), 0);
        QCOMPARE(navigation.count(), 0);
        QCOMPARE(recompare.count(), 0);
        QVERIFY(!session.isDirty() && !session.canSave());
        QCOMPARE(readFile(left), bytes);
        QCOMPARE(readFile(right), bytes);
    }

    void gridCopyRowsPreservesSourceTextAndMappedColumns_data()
    {
        QTest::addColumn<bool>("left");
        QTest::addColumn<bool>("filterRows");
        QTest::addColumn<bool>("filterColumns");
        QTest::newRow("left-all") << true << false << false;
        QTest::newRow("right-all-mapped") << false << false << false;
        QTest::newRow("left-difference-rows") << true << true << false;
        QTest::newRow("right-difference-columns") << false << false << true;
        QTest::newRow("left-both-filters") << true << true << true;
    }

    void gridCopyRowsPreservesSourceTextAndMappedColumns()
    {
        QFETCH(bool, left);
        QFETCH(bool, filterRows);
        QFETCH(bool, filterColumns);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.csv");
        const auto rightPath = directory.filePath("right.csv");
        const auto marker = QString(QChar(0x2205));
        const QByteArray leftBytes = "id,label,constant,value\n1,\"A\tB\",same,\"he said \"\"hi\"\"\"\n"
            "2,\"multi\r\nline\",same,\n3," + marker.toUtf8() + ",same,unchanged\n4,short,same\n";
        const QByteArray rightBytes = "value,id,constant,label\nother,1,same,one\n2nd,2,same,two\n"
            "unchanged,3,same," + marker.toUtf8() + "\nright-only,4,same,four\n";
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        auto options = session.comparisonOptions();
        options.alignment = Table::RowAlignment::Position;
        QVERIFY(session.setComparisonOptions(options));
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *table = widget->findChild<QTableView *>(left ? "leftTable" : "rightTable");
        QVERIFY(table);
        widget->findChild<QCheckBox *>("differenceOnly")->setChecked(filterRows);
        widget->findChild<QCheckBox *>("differenceColumnsOnly")->setChecked(filterColumns);
        widget->resize(1500, 700);
        widget->show();
        QCoreApplication::processEvents();
        table->setFocus();
        const int count = filterRows ? 3 : 4;
        QCOMPARE(table->model()->rowCount(), count);
        table->selectAll();
        QCOMPARE(table->selectionModel()->selectedRows().size(), count);
        auto *clipboard = QApplication::clipboard();
        clipboard->setText("not yet copied");
        QTest::keySequence(table, QKeySequence::Copy);

        QVector<QStringList> expected;
        if (left) {
            expected = {{"1", "A\tB", "same", "he said \"hi\""},
                        {"2", "multi\r\nline", "same", ""},
                        {"3", marker, "same", "unchanged"},
                        {"4", "short", "same", ""}};
        } else {
            expected = {{"1", "one", "same", "other"},
                        {"2", "two", "same", "2nd"},
                        {"3", marker, "same", "unchanged"},
                        {"4", "four", "same", "right-only"}};
        }
        if (filterRows) expected.removeAt(2);
        if (filterColumns)
            for (auto &row : expected) row = QStringList{row.at(1), row.at(3)};
        QStringList records;
        for (const auto &row : expected) {
            QStringList fields;
            for (auto field : row) {
                if (field.contains('\t') || field.contains('\r') || field.contains('\n') || field.contains('"')) {
                    field.replace("\"", "\"\"");
                    field = '"' + field + '"';
                }
                fields.append(field);
            }
            records.append(fields.join('\t'));
        }
        QCOMPARE(clipboard->text(), records.join('\n'));
        Table::ParseOptions tsv;
        tsv.delimiter = "\t";
        tsv.firstRowHeader = false;
        Table::Document pasted;
        QString error;
        QVERIFY2(Table::Document::parse(clipboard->text().toUtf8(), &pasted, &error, tsv, "clipboard.tsv"),
                 qPrintable(error));
        QCOMPARE(pasted.rows, expected);
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
        QVERIFY(!session.isDirty());
        QVERIFY(!session.canSave());
    }

    void gridMouseMultiRowSelectionSurvivesDifferenceNavigation()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.csv");
        const auto rightPath = directory.filePath("right.csv");
        const QByteArray leftBytes = "id,value\n1,left1\n2,left2\n3,left3\n4,left4\n";
        const QByteArray rightBytes = "id,value\n1,right1\n2,right2\n3,right3\n4,right4\n";
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        auto options = session.comparisonOptions();
        options.alignment = Table::RowAlignment::Position;
        QVERIFY(session.setComparisonOptions(options));
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *left = widget->findChild<QTableView *>("leftTable");
        auto *right = widget->findChild<QTableView *>("rightTable");
        QVERIFY(left && right);
        widget->resize(1200, 700);
        widget->show();
        QCoreApplication::processEvents();
        const auto click = [left](int row, Qt::KeyboardModifiers modifiers) {
            const auto cell = left->model()->index(row, 1);
            QTest::mouseClick(left->viewport(), Qt::LeftButton, modifiers, left->visualRect(cell).center());
        };
        click(0, Qt::NoModifier);
        click(2, Qt::ShiftModifier);
        QCOMPARE(session.currentDifference(), 2);
        QCOMPARE(right->currentIndex().row(), 2);
        QCOMPARE(left->selectionModel()->selectedRows().size(), 3);
        click(1, Qt::ControlModifier);
        QCOMPARE(left->selectionModel()->selectedRows().size(), 2);
        QTest::keySequence(left, QKeySequence::Copy);
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("1\tleft1\n3\tleft3"));
        session.nextDifference();
        QCOMPARE(left->selectionModel()->selectedRows().size(), 1);
        QCOMPARE(left->currentIndex().row(), right->currentIndex().row());
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
    }

    void findVisibleSourceCells_data()
    {
        QTest::addColumn<int>("mode");
        QTest::addColumn<bool>("leftSide");
        QTest::newRow("left-mapped-next-previous-wrap") << 0 << true;
        QTest::newRow("right-mapped-next-previous-wrap") << 0 << false;
        QTest::newRow("left-only-displayed-rows-columns") << 1 << true;
        QTest::newRow("right-only-displayed-rows-columns") << 1 << false;
        QTest::newRow("visual-column-order") << 2 << true;
        QTest::newRow("match-case-query-mode") << 3 << true;
        QTest::newRow("literal-missing-marker-and-raw-cell") << 4 << true;
        QTest::newRow("cancel-empty-and-miss-preserve-selection") << 5 << true;
        QTest::newRow("no-visible-columns") << 6 << true;
        QTest::newRow("same-row-peer-left") << 7 << true;
        QTest::newRow("same-row-peer-right") << 7 << false;
    }

    void findVisibleSourceCells()
    {
        QFETCH(int, mode);
        QFETCH(bool, leftSide);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.csv");
        const auto rightPath = directory.filePath("right.csv");
        QByteArray leftBytes = "id,Name,Note,Quiet\r\n"
            "A,common needle,steady,quiet needle\r\n"
            "B,Needle-L,needle left B,quiet needle\r\n"
            "C,needle left C,unchanged,quiet needle\r\n"
            "D,plain,left last,quiet needle\r\n";
        QByteArray rightBytes = "id,Note,Quiet,Name\r\n"
            "A,steady,quiet needle,common needle\r\n"
            "B,needle right B,quiet needle,Needle-R\r\n"
            "C,unchanged,quiet needle,needle right C\r\n"
            "D,right last,quiet needle,plain\r\n";
        const auto raw = QStringLiteral("prefix\tA\u00a0B\r\n\U0001F680");
        if (mode == 4) {
            leftBytes = "id,value\r\nA\r\nB," + QString(QChar(0x2205)).toUtf8()
                + "\r\nC,\"" + raw.toUtf8() + "\"\r\n";
            rightBytes = "id,value\r\nA,real\r\nB,other\r\nC,other\r\n";
        } else if (mode == 6) {
            rightBytes = leftBytes;
        }
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        auto options = session.comparisonOptions();
        options.alignment = Table::RowAlignment::Position;
        options.columnMode = Table::ColumnMappingMode::AutoName;
        options.columns.clear();
        QVERIFY(session.setComparisonOptions(options));
        QVERIFY(session.comparison().ok());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *table = widget->findChild<QTableView *>(leftSide ? "leftTable" : "rightTable");
        auto *peer = widget->findChild<QTableView *>(leftSide ? "rightTable" : "leftTable");
        QVERIFY(table && peer);
        auto *model = table->model();
        widget->resize(1100, 660);
        widget->show();
        widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        table->setFocus();
        QTRY_VERIFY(table->hasFocus());

        if (mode != 4 && mode != 6) {
            QCOMPARE(session.comparison().columns.at(1).right, 3);
            QCOMPARE(session.comparison().columns.at(2).right, 1);
            QCOMPARE(session.comparison().columns.at(3).right, 2);
            QCOMPARE(model->rowCount(), 4);
        }
        if (mode == 1) {
            auto *rows = widget->findChild<QCheckBox *>("differenceOnly");
            auto *columns = widget->findChild<QCheckBox *>("differenceColumnsOnly");
            QVERIFY(rows && columns);
            rows->click();
            columns->click();
            QCOMPARE(model->rowCount(), 3);
            QVERIFY(table->isColumnHidden(0) && table->isColumnHidden(3));
            QVERIFY(!table->isColumnHidden(1) && !table->isColumnHidden(2));
            table->setCurrentIndex(model->index(0, 1));
        } else if (mode == 4) {
            table->setCurrentIndex(model->index(0, 1));
            QCOMPARE(table->currentIndex().data(Qt::DisplayRole).toString(), QString(QChar(0x2205)));
            QVERIFY(!table->currentIndex().data(Qt::EditRole).isValid());
            QCOMPARE(model->index(1, 1).data(Qt::EditRole).toString(), QString(QChar(0x2205)));
        } else if (mode == 6) {
            auto *columns = widget->findChild<QCheckBox *>("differenceColumnsOnly");
            QVERIFY(columns);
            columns->click();
            QCOMPARE(table->horizontalHeader()->hiddenSectionCount(),
                     table->horizontalHeader()->count());
        } else {
            table->setColumnHidden(3, true);
            if (mode == 2) {
                table->horizontalHeader()->moveSection(2, 1);
                QCOMPARE(table->horizontalHeader()->logicalIndex(1), 2);
            }
            table->setCurrentIndex(model->index(1, 0));
        }
        table->setFocus();
        QTRY_VERIFY(table->hasFocus());
        auto *clipboard = QApplication::clipboard();
        const QString sentinel = QStringLiteral("keep the caller's clipboard");
        clipboard->setText(sentinel);
        const auto find = [&](const QString &query, bool matchCase = false, bool accept = true) {
            auto result = TestSupport::answerTableFindDialog(query, matchCase, accept, [&] {
                QTest::keySequence(table, QKeySequence::Find);
            });
            TestSupport::settleFindDialogOwner(widget.data());
            return result;
        };
        const auto at = [&](int row, int column) {
            return table->currentIndex() == model->index(row, column)
                && table->selectionModel()->isRowSelected(row, QModelIndex());
        };
        const auto assertUnchanged = [&] {
            return !session.isDirty() && !session.canSave()
                && readFile(leftPath) == leftBytes && readFile(rightPath) == rightBytes;
        };
        if (mode == 7) {
            const auto clickCell = [](QTableView *grid, int row, int column) {
                const auto cell = grid->model()->index(row, column);
                grid->scrollTo(cell, QAbstractItemView::EnsureVisible);
                QCoreApplication::processEvents();
                const QRect hit = grid->visualRect(cell).intersected(grid->viewport()->rect());
                if (hit.isEmpty() || grid->indexAt(hit.center()) != cell) return false;
                QTest::mouseClick(grid->viewport(), Qt::LeftButton, Qt::NoModifier, hit.center());
                return grid->currentIndex() == cell;
            };
            // The equal first row can be selected in the peer without moving
            // the active source's existing difference. An ordinary repeated
            // click of the same source cell already realigns the peer.
            QVERIFY(clickCell(table, 1, 1));
            QTRY_VERIFY(at(1, 1));
            QCOMPARE(session.currentDifference(), 0);
            QCOMPARE(peer->currentIndex().row(), 1);
            QVERIFY(clickCell(peer, 0, 2));
            QCOMPARE(session.currentDifference(), 0);
            QVERIFY(at(1, 1));
            QVERIFY(clickCell(table, 1, 1));
            QCOMPARE(peer->currentIndex().row(), 1);
            QVERIFY(clickCell(peer, 0, 2));
            table->setFocus(); // focus alone must not change current row
            QTRY_VERIFY(table->hasFocus());
            QVERIFY(at(1, 1));
            QCOMPARE(peer->currentIndex().row(), 0);
            QSignalSpy navigation(&session, &TableCompareSession::currentDifferenceChanged);
            const auto result = find(QStringLiteral("needle"));
            QVERIFY2(result.ok(true), qPrintable(result.diagnostic));
            QTRY_VERIFY(at(1, 1));
            QCOMPARE(peer->currentIndex().row(), 1);
            QCOMPARE(session.currentDifference(), 0);
            QCOMPARE(navigation.count(), 1);
            QVERIFY(QTest::qWaitForWindowActive(widget.data()));
            QTRY_VERIFY(table->hasFocus());

            QVERIFY(clickCell(peer, 0, 2));
            table->setFocus();
            QTRY_VERIFY(table->hasFocus());
            QVERIFY(at(1, 1));
            QCOMPARE(peer->currentIndex().row(), 0);
            navigation.clear();
            QTest::keyClick(table, Qt::Key_F3);
            QTRY_VERIFY(at(1, 2));
            QCOMPARE(peer->currentIndex().row(), 1);
            QCOMPARE(session.currentDifference(), 0);
            QCOMPARE(navigation.count(), 1);
            // With the peer already aligned, another same-row search needs
            // no navigation signal. Moving to a different row emits once.
            navigation.clear();
            QTest::keyClick(table, Qt::Key_F3, Qt::ShiftModifier);
            QTRY_VERIFY(at(1, 1));
            QCOMPARE(navigation.count(), 0);
            QTest::keyClick(table, Qt::Key_F3);
            QTRY_VERIFY(at(1, 2));
            QCOMPARE(navigation.count(), 0);
            QTest::keyClick(table, Qt::Key_F3);
            QTRY_VERIFY(at(2, 1));
            QCOMPARE(peer->currentIndex().row(), 2);
            QCOMPARE(session.currentDifference(), 1);
            QCOMPARE(navigation.count(), 1);
        } else if (mode == 6) {
            const auto old = table->currentIndex();
            const auto oldSelection = table->selectionModel()->selection();
            const int difference = session.currentDifference();
            const auto result = find(QStringLiteral("needle"));
            QVERIFY2(result.ok(true), qPrintable(result.diagnostic));
            QCOMPARE(table->currentIndex(), old);
            QVERIFY(table->selectionModel()->selection() == oldSelection);
            QCOMPARE(session.currentDifference(), difference);
            QVERIFY(session.statusText().contains("not found", Qt::CaseInsensitive)
                    || session.statusText().contains("no visible", Qt::CaseInsensitive));
        } else if (mode == 4) {
            const auto result = find(QString(QChar(0x2205)));
            QVERIFY2(result.ok(true), qPrintable(result.diagnostic));
            QTRY_VERIFY(at(1, 1));
            QVERIFY(table->currentIndex().data(Qt::EditRole).isValid());
            QCOMPARE(clipboard->text(), sentinel);
            QVERIFY(QTest::qWaitForWindowActive(widget.data()));
            QTRY_VERIFY(table->hasFocus());
            QTest::keyClick(table, Qt::Key_F3);
            QTRY_VERIFY(at(1, 1)); // the literal cell is the only real hit
            const auto unicode = find(QStringLiteral("A\u00a0B"));
            QVERIFY2(unicode.ok(true), qPrintable(unicode.diagnostic));
            QTRY_VERIFY(at(2, 1));
            QCOMPARE(table->currentIndex().data(Qt::EditRole).toString(), raw);
            QCOMPARE(clipboard->text(), sentinel);
            auto *copy = table->findChild<QAction *>("tableCopyCell");
            QVERIFY(copy && copy->isEnabled());
            copy->trigger();
            QCOMPARE(clipboard->text(), raw);
            clipboard->setText(sentinel);
        } else {
            const bool caseMode = mode == 3;
            const auto result = find(QStringLiteral("needle"), caseMode);
            QVERIFY2(result.ok(true), qPrintable(result.diagnostic));
            QVERIFY(!result.initialMatchCase);
            const int row = mode == 1 ? 0 : 1;
            const int firstColumn = mode == 2 || mode == 3 ? 2 : 1;
            QTRY_VERIFY(at(row, firstColumn));
            QCOMPARE(table->currentIndex().data(Qt::EditRole).toString(),
                     firstColumn == 1
                         ? (leftSide ? QStringLiteral("Needle-L") : QStringLiteral("Needle-R"))
                         : (leftSide ? QStringLiteral("needle left B") : QStringLiteral("needle right B")));
            QCOMPARE(peer->currentIndex().row(), row);
            QCOMPARE(clipboard->text(), sentinel);
            QVERIFY(QTest::qWaitForWindowActive(widget.data()));
            QTRY_VERIFY(table->hasFocus());
            if (mode == 5) {
                // Cancel and an accepted empty query retain the prior nonempty
                // query and its mode, without replacing a multi-row selection.
                table->selectionModel()->select(model->index(2, 0),
                    QItemSelectionModel::Select | QItemSelectionModel::Rows);
                const auto old = table->currentIndex();
                const auto selection = table->selectionModel()->selection();
                const int h = table->horizontalScrollBar()->value(), v = table->verticalScrollBar()->value();
                const int difference = session.currentDifference();
                const auto cancelled = find("never-match", true, false);
                QVERIFY2(cancelled.ok(false), qPrintable(cancelled.diagnostic));
                QCOMPARE(cancelled.initialText, QStringLiteral("needle"));
                QVERIFY(!cancelled.initialMatchCase);
                QCOMPARE(table->currentIndex(), old);
                QVERIFY(table->selectionModel()->selection() == selection);
                QCOMPARE(table->horizontalScrollBar()->value(), h);
                QCOMPARE(table->verticalScrollBar()->value(), v);
                QCOMPARE(session.currentDifference(), difference);
                // Native/offscreen activation may finish asynchronously after
                // closing a modal. Send the next real key only to the active,
                // actually focused grid, without forcing focus in the fixture.
                QVERIFY(QTest::qWaitForWindowActive(widget.data()));
                QTRY_VERIFY(table->hasFocus());
                const auto empty = find(QString(), true);
                QVERIFY2(empty.ok(true), qPrintable(empty.diagnostic));
                QCOMPARE(empty.initialText, QStringLiteral("needle"));
                QVERIFY(!empty.initialMatchCase);
                QCOMPARE(table->currentIndex(), old);
                QVERIFY(table->selectionModel()->selection() == selection);
                QCOMPARE(table->horizontalScrollBar()->value(), h);
                QCOMPARE(table->verticalScrollBar()->value(), v);
                QCOMPARE(session.currentDifference(), difference);
                QVERIFY(QTest::qWaitForWindowActive(widget.data()));
                QTRY_VERIFY(table->hasFocus());
                QTest::keyClick(table, Qt::Key_F3);
                QTRY_VERIFY(at(1, 2));
                const auto missIndex = table->currentIndex();
                const auto missSelection = table->selectionModel()->selection();
                const int missH = table->horizontalScrollBar()->value(), missV = table->verticalScrollBar()->value();
                const int missDifference = session.currentDifference();
                const auto miss = find("never-match", true);
                QVERIFY2(miss.ok(true), qPrintable(miss.diagnostic));
                QCOMPARE(table->currentIndex(), missIndex);
                QVERIFY(table->selectionModel()->selection() == missSelection);
                QCOMPARE(table->horizontalScrollBar()->value(), missH);
                QCOMPARE(table->verticalScrollBar()->value(), missV);
                QCOMPARE(session.currentDifference(), missDifference);
                QVERIFY(session.statusText().contains("not found", Qt::CaseInsensitive));
            } else if (caseMode) {
                QTest::keyClick(table, Qt::Key_F3);
                QTRY_VERIFY(at(2, 1)); // uppercase Needle-L was skipped
                QTest::keyClick(table, Qt::Key_F3, Qt::ShiftModifier);
                QTRY_VERIFY(at(1, 2));
                const auto capital = find(QStringLiteral("Needle"), true);
                QVERIFY2(capital.ok(true), qPrintable(capital.diagnostic));
                QCOMPARE(capital.initialText, QStringLiteral("needle"));
                QVERIFY(capital.initialMatchCase);
                QTRY_VERIFY(at(1, 1));
            } else {
                QTest::keyClick(table, Qt::Key_F3);
                QTRY_VERIFY(at(row, mode == 2 ? 1 : 2));
                QTest::keyClick(table, Qt::Key_F3);
                QTRY_VERIFY(at(row + 1, 1));
                QTest::keyClick(table, Qt::Key_F3, Qt::ShiftModifier);
                QTRY_VERIFY(at(row, mode == 2 ? 1 : 2));
                QTest::keyClick(table, Qt::Key_F3, Qt::ShiftModifier);
                QTRY_VERIFY(at(row, firstColumn));
                QTest::keyClick(table, Qt::Key_F3, Qt::ShiftModifier);
                if (mode == 1) {
                    QTRY_VERIFY(at(1, 1)); // wrap, excluding the equal A row and Quiet column
                    QVERIFY(session.statusText().contains("wrap", Qt::CaseInsensitive));
                } else {
                    QTRY_VERIFY(at(0, 1));
                }
            }
        }
        QCOMPARE(clipboard->text(), sentinel);
        QVERIFY(assertUnchanged());
    }

    void goToSourceRecordUsesActualDataRecord_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("right-key-reordered-record-shortcut") << 0;
        QTest::newRow("left-multiline-record-toolbar") << 1;
        QTest::newRow("right-only-record-shortcut") << 2;
        QTest::newRow("duplicate-key-record-by-original-number") << 3;
        QTest::newRow("filtered-equal-record-preserves-selection") << 4;
        QTest::newRow("cancel-preserves-multi-selection-toolbar") << 5;
        QTest::newRow("no-visible-columns-preserves-grid") << 6;
        QTest::newRow("same-record-resynchronizes-peer") << 7;
        QTest::newRow("existing-find-control") << 8;
        QTest::newRow("filtered-visible-record-not-display-row") << 9;
        QTest::newRow("remembered-find-query-survives-go-to-record") << 10;
    }

    void goToSourceRecordUsesActualDataRecord()
    {
        QFETCH(int, mode);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.csv");
        const auto rightPath = directory.filePath("right.csv");
        const QString multilineLeft = QStringLiteral("左设备\r\ntrace");
        const QString multilineRight = QStringLiteral("右设备\r\ntrace");
        const QByteArray leftBytes = QByteArray("id,Reading,Note\r\n"
            "A,stable,anchor\r\nB,10,left B\r\nC,20,\"")
            + multilineLeft.toUtf8() + "\"\r\nD,30,only-left\r\n"
            "K,40,duplicate first left\r\nK,41,duplicate second left\r\n";
        const QByteArray rightBytes = mode == 6 ? leftBytes
            : QByteArray("Note,id,Reading\r\n\"") + multilineRight.toUtf8()
            + "\",C,21\r\nonly-right,X,99\r\nanchor,A,stable\r\nright B,B,11\r\n"
            "duplicate first right,K,42\r\nduplicate second right,K,43\r\n";
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        Table::CompareOptions options;
        options.alignment = Table::RowAlignment::Key;
        options.columnMode = Table::ColumnMappingMode::Explicit;
        using Role = Table::ColumnRole;
        options.columns = mode == 6
            ? QVector<Table::ColumnRule>{{0,0,Role::Key},{1,1,Role::Compare},{2,2,Role::Compare}}
            : QVector<Table::ColumnRule>{{0,1,Role::Key},{1,2,Role::Compare},{2,0,Role::Compare}};
        QVERIFY(session.setComparisonOptions(options));
        QVERIFY(session.comparison().ok());
        QCOMPARE(session.leftDocument().rows.size(), 6);
        QCOMPARE(session.rightDocument().rows.size(), 6);
        QVERIFY(session.leftDocument().rows.at(2).at(2) == multilineLeft);
        if (mode != 6) {
            QVERIFY(session.rightDocument().rows.at(0).at(0) == multilineRight);
            QCOMPARE(session.comparison().rows.size(), 7);
        }
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *left = widget->findChild<QTableView *>("leftTable");
        auto *right = widget->findChild<QTableView *>("rightTable");
        auto *rowsOnly = widget->findChild<QCheckBox *>("differenceOnly");
        auto *colsOnly = widget->findChild<QCheckBox *>("differenceColumnsOnly");
        auto *status = widget->findChild<QLabel *>("tableFindStatus");
        QVERIFY(left && right && rowsOnly && colsOnly && status);
        const bool leftSide = mode == 1 || mode == 4 || mode == 5 || mode == 6;
        auto *table = leftSide ? left : right;
        auto *peer = leftSide ? right : left;
        widget->resize(1280, 730);
        widget->show();
        widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        const auto recordRow = [](QTableView *grid, int record) {
            const QString prefix = QString::number(record) + QStringLiteral(" · ");
            for (int row = 0; row < grid->model()->rowCount(); ++row)
                if (grid->model()->headerData(row, Qt::Vertical).toString().startsWith(prefix))
                    return row;
            return -1;
        };
        const auto clickCell = [](QTableView *grid, int row, int column,
                                  Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
            const auto cell = grid->model()->index(row, column);
            if (!cell.isValid()) return false;
            grid->scrollTo(cell, QAbstractItemView::EnsureVisible);
            QApplication::processEvents();
            const QRect hit = grid->visualRect(cell).intersected(grid->viewport()->rect());
            if (hit.isEmpty() || grid->indexAt(hit.center()) != cell) return false;
            QTest::mouseClick(grid->viewport(), Qt::LeftButton, modifiers, hit.center());
            return grid->currentIndex() == cell;
        };
        if (mode == 4 || mode == 9) rowsOnly->click();
        if (mode == 6) {
            colsOnly->click();
            QCOMPARE(table->horizontalHeader()->hiddenSectionCount(),
                     table->horizontalHeader()->count());
        }
        const int initialRecord = leftSide ? 2 : 4; // B on either source
        const int initialRow = recordRow(table, initialRecord);
        int record = 1;
        int column = mode == 2 ? 1 : 2;
        QString expected;
        if (mode == 0 || mode == 7 || mode == 9 || mode == 10) expected = multilineRight;
        if (mode == 1) { record = 3; expected = multilineLeft; }
        if (mode == 2) { record = 2; expected = QStringLiteral("99"); }
        if (mode == 3 || mode == 8) { record = 6; expected = QStringLiteral("duplicate second right"); }
        if (mode == 5) record = 3;
        const bool shouldNavigate = mode != 4 && mode != 5 && mode != 6;
        const int targetRow = recordRow(table, record);
        if (mode == 4) QCOMPARE(targetRow, -1); // A is semantically equal, filtered out
        else QVERIFY(targetRow >= 0);
        if (mode == 0 || mode == 1 || mode == 2 || mode == 9)
            QVERIFY(targetRow != record - 1); // true mapped alignment, not visual row number
        if (mode == 3) {
            QVERIFY(table->model()->headerData(targetRow, Qt::Vertical).toString().contains(QChar(0x26a0)));
            QCOMPARE(table->model()->index(targetRow, column).data(Qt::EditRole).toString(), expected);
        }
        if (mode != 6) {
            QVERIFY(initialRow >= 0 && clickCell(table, initialRow, column));
            if (mode == 4 || mode == 5) {
                const int cRow = recordRow(table, 3);
                QVERIFY(cRow >= 0 && clickCell(table, cRow, column, Qt::ControlModifier));
                QCOMPARE(table->selectionModel()->selectedRows().size(), 2);
            }
        }
        if (mode == 7) {
            // Ordinary source click aligns a differing row; a peer click on
            // the equal A row leaves that source current record untouched.
            QVERIFY(clickCell(table, targetRow, column));
            QCOMPARE(peer->currentIndex().row(), targetRow);
            QVERIFY(clickCell(peer, recordRow(peer, 1), 1));
            QVERIFY(peer->currentIndex().row() != targetRow);
            QCOMPARE(table->currentIndex(), table->model()->index(targetRow, column));
        }
        table->setFocus();
        QTRY_VERIFY(table->hasFocus());
        auto *clipboard = QApplication::clipboard();
        struct RestoreClipboard {
            QClipboard *clipboard;
            QString text;
            ~RestoreClipboard() { clipboard->setText(text); }
        } restore{clipboard, clipboard->text()};
        const QString sentinel = QStringLiteral("Go To does not change my clipboard");
        clipboard->setText(sentinel);
        if (mode == 10) {
            const auto search = TestSupport::answerTableFindDialog(QStringLiteral("duplicate"), true, true, [&] {
                QTest::keySequence(table, QKeySequence::Find);
            });
            QVERIFY2(search.ok(true), qPrintable(search.diagnostic));
            QCOMPARE(table->currentIndex().row(), recordRow(table, 5));
            QCOMPARE(table->currentIndex().data(Qt::EditRole).toString(), QStringLiteral("duplicate first right"));
            TestSupport::settleFindDialogOwner(widget.data());
            QVERIFY(QTest::qWaitForWindowActive(widget.data()));
            QTRY_VERIFY(table->hasFocus());
            QVERIFY(session.hasSearchText());
        }
        const bool hadSearch = session.hasSearchText();
        const auto leftCurrent = left->currentIndex(), rightCurrent = right->currentIndex();
        const auto leftSelection = left->selectionModel()->selection();
        const auto rightSelection = right->selectionModel()->selection();
        const int leftH = left->horizontalScrollBar()->value(), leftV = left->verticalScrollBar()->value();
        const int rightH = right->horizontalScrollBar()->value(), rightV = right->verticalScrollBar()->value();
        const int oldDifference = session.currentDifference();
        const bool rowsBefore = rowsOnly->isChecked(), columnsBefore = colsOnly->isChecked();
        const auto unchanged = [&] {
            return left->currentIndex() == leftCurrent && right->currentIndex() == rightCurrent
                && left->selectionModel()->selection() == leftSelection
                && right->selectionModel()->selection() == rightSelection
                && left->horizontalScrollBar()->value() == leftH && left->verticalScrollBar()->value() == leftV
                && right->horizontalScrollBar()->value() == rightH && right->verticalScrollBar()->value() == rightV
                && session.currentDifference() == oldDifference;
        };
        QSignalSpy navigation(&session, &TableCompareSession::currentDifferenceChanged);
        QSignalSpy resets(table->model(), &QAbstractItemModel::modelReset);
        QSignalSpy comparison(&session, &TableCompareSession::comparisonChanged);
        if (mode == 8) {
            // Existing actual Find workflow is an unchanged old-version control.
            auto result = TestSupport::answerTableFindDialog(expected, true, true, [&] {
                QTest::keySequence(table, QKeySequence::Find);
            });
            QVERIFY2(result.ok(true), qPrintable(result.diagnostic));
        } else {
            auto *go = widget->findChild<QPushButton *>(QStringLiteral("tableGoToRecord"));
            if (mode == 1 || mode == 5) {
                QVERIFY2(go && go->isVisible() && go->isEnabled(), "Missing usable Go to record toolbar action");
                QCOMPARE(widget->childAt(go->mapTo(widget.data(), go->rect().center())),
                         static_cast<QWidget *>(go));
            }
            const auto result = TestSupport::answerGoToRecordDialog(record, mode != 5, true, [&] {
                if (mode == 1 || mode == 5)
                    QTest::mouseClick(go, Qt::LeftButton, Qt::NoModifier, go->rect().center());
                else
                    QTest::keySequence(table, QKeySequence(Qt::CTRL | Qt::Key_G));
            });
            QVERIFY2(result.ok(mode != 5), qPrintable(result.diagnostic));
            QCOMPARE(result.minimum, 1);
            QCOMPARE(result.maximum, 6); // six DATA records; header and embedded CRLF excluded
            QVERIFY(result.label.contains(leftSide ? QStringLiteral("left") : QStringLiteral("right"),
                                          Qt::CaseInsensitive));
            QVERIFY(result.label.contains(QStringLiteral("record"), Qt::CaseInsensitive));
            const auto oldCurrent = leftSide ? leftCurrent : rightCurrent;
            if (oldCurrent.isValid()) {
                const QString previousHeader = table->model()->headerData(oldCurrent.row(), Qt::Vertical).toString();
                bool numeric = false;
                const int initial = previousHeader.section(QStringLiteral(" · "), 0, 0).toInt(&numeric);
                if (numeric) QCOMPARE(result.initial, initial);
            }
            if (mode != 5) QCOMPARE(result.chosen, record);
        }
        TestSupport::settleFindDialogOwner(widget.data());
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        if (shouldNavigate) {
            QTRY_COMPARE(table->currentIndex().row(), targetRow);
            QCOMPARE(table->currentIndex().column(), column);
            QCOMPARE(table->currentIndex().data(Qt::EditRole).toString(), expected);
            QVERIFY(table->selectionModel()->isRowSelected(targetRow, QModelIndex()));
            QCOMPARE(table->selectionModel()->selectedRows().size(), 1);
            QCOMPARE(peer->currentIndex().row(), targetRow);
            QTRY_VERIFY(table->hasFocus());
            const auto *gridModel = qobject_cast<TableGridModel *>(table->model());
            QVERIFY(gridModel);
            const int alignedRow = gridModel->resultRow(targetRow);
            QCOMPARE(session.currentDifference(), session.comparison().differences.indexOf(alignedRow));
            if (mode == 2) // right-only record, not a fabricated left source record
                QVERIFY(!peer->currentIndex().data(Qt::EditRole).isValid());
            if (mode == 7) QCOMPARE(navigation.count(), 1);
            if (mode != 8)
                QVERIFY(session.statusText().contains(QStringLiteral("record"), Qt::CaseInsensitive));
        } else {
            QVERIFY(unchanged());
            if (mode != 5) QTRY_VERIFY(table->hasFocus());
            QCOMPARE(navigation.count(), 0);
            if (mode == 4) {
                QVERIFY(session.statusText().contains(QStringLiteral("hidden"), Qt::CaseInsensitive));
                QVERIFY(session.statusText().contains(QStringLiteral("record"), Qt::CaseInsensitive));
            } else if (mode == 6) {
                QVERIFY(session.statusText().contains(QStringLiteral("visible"), Qt::CaseInsensitive));
                QVERIFY(session.statusText().contains(QStringLiteral("column"), Qt::CaseInsensitive));
            }
        }
        if (mode != 8) QCOMPARE(session.hasSearchText(), hadSearch);
        if (mode == 10) {
            QTest::keyClick(table, Qt::Key_F3);
            QTRY_COMPARE(table->currentIndex().row(), recordRow(table, 5));
            QCOMPARE(table->currentIndex().data(Qt::EditRole).toString(), QStringLiteral("duplicate first right"));
        }
        QCOMPARE(rowsOnly->isChecked(), rowsBefore);
        QCOMPARE(colsOnly->isChecked(), columnsBefore);
        QCOMPARE(resets.count(), 0);
        QCOMPARE(comparison.count(), 0);
        QCOMPARE(clipboard->text(), sentinel);
        QVERIFY(!session.isDirty() && !session.canSave());
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
    }

    void gridCopyCellActionUsesRawTextRatherThanMissingMarker()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.csv");
        const auto rightPath = directory.filePath("right.csv");
        const auto raw = QStringLiteral("tab\tquote\"\r\nA\u00a0B\U0001F680");
        QString escaped = raw;
        escaped.replace("\"", "\"\"");
        const QByteArray leftBytes = "id,value\n1,\"" + escaped.toUtf8() + "\"\n2\n";
        const QByteArray rightBytes = "id,value\n1,other\n2,present\n";
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        auto options = session.comparisonOptions();
        options.alignment = Table::RowAlignment::Position;
        QVERIFY(session.setComparisonOptions(options));
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *left = widget->findChild<QTableView *>("leftTable");
        QVERIFY(left);
        auto *copyCell = left->findChild<QAction *>("tableCopyCell");
        auto *copyRows = left->findChild<QAction *>("tableCopyRows");
        QVERIFY(copyCell && copyRows);
        QVERIFY(left->actions().contains(copyCell));
        QVERIFY(left->actions().contains(copyRows));
        QCOMPARE(left->contextMenuPolicy(), Qt::ActionsContextMenu);
        left->setCurrentIndex(left->model()->index(0, 1));
        QVERIFY(copyCell->isEnabled());
        copyCell->trigger();
        QCOMPARE(QApplication::clipboard()->text(), raw);
        left->setCurrentIndex(left->model()->index(1, 1));
        QCOMPARE(left->currentIndex().data(Qt::DisplayRole).toString(), QString(QChar(0x2205)));
        QVERIFY(copyCell->isEnabled());
        copyCell->trigger();
        QCOMPARE(QApplication::clipboard()->text(), QString());
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
    }

    void gridCopySingleColumnRetainsFinalEmptyRecord()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.csv");
        const auto rightPath = directory.filePath("right.csv");
        const QByteArray leftBytes = "value\npresent\n\"\"\n";
        const QByteArray rightBytes = "value\nother\n\"\"\n";
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        auto options = session.comparisonOptions();
        options.alignment = Table::RowAlignment::Position;
        QVERIFY(session.setComparisonOptions(options));
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *left = widget->findChild<QTableView *>("leftTable");
        QVERIFY(left);
        widget->show();
        QCoreApplication::processEvents();
        left->setFocus();
        left->selectAll();
        QTest::keySequence(left, QKeySequence::Copy);
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("present\n\"\""));
        Table::ParseOptions tsv;
        tsv.delimiter = "\t";
        tsv.firstRowHeader = false;
        Table::Document pasted;
        QVERIFY(Table::Document::parse(QApplication::clipboard()->text().toUtf8(), &pasted, nullptr, tsv, "clipboard.tsv"));
        QCOMPARE(pasted.rows, session.leftDocument().rows);
        left->clearSelection();
        QApplication::clipboard()->setText("keep clipboard");
        QTest::keySequence(left, QKeySequence::Copy);
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("keep clipboard"));
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
    }

    void cellDetailsCopyPreservesOriginalCharacters()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.csv");
        const auto rightPath = directory.filePath("right.csv");
        const auto raw = QStringLiteral("A\u00a0B\r\nC\u2028D\u2029E\r\n\U0001F680Z");
        writeFile(leftPath, "id,value\na,\"" + raw.toUtf8() + "\"\n");
        writeFile(rightPath, "id,value\na,other\n");
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *left = widget->findChild<QTableView *>("leftTable");
        QVERIFY(left);
        const auto index = left->model()->index(0, 1);
        QCOMPARE(index.data(Qt::EditRole).toString(), raw);
        QString full, reverse, afterTwoBreaks;
        int textLength = -1;
        QTimer timer;
        timer.setSingleShot(true);
        connect(&timer, &QTimer::timeout, widget.data(), [&] {
            auto *dialog = widget->findChild<QDialog *>();
            if (!dialog) return;
            if (auto *editor = dialog->findChild<QTextEdit *>()) {
                textLength = editor->document()->characterCount() - 1;
                editor->selectAll();
                editor->copy();
                full = QApplication::clipboard()->text();
                // 反向选择横跨第一个 CRLF；第二次选在两个 CRLF 之后。
                auto cursor = editor->textCursor();
                cursor.setPosition(5);
                cursor.setPosition(2, QTextCursor::KeepAnchor);
                editor->setTextCursor(cursor);
                editor->copy();
                reverse = QApplication::clipboard()->text();
                cursor.setPosition(10);
                cursor.setPosition(12, QTextCursor::KeepAnchor);
                editor->setTextCursor(cursor);
                editor->copy();
                afterTwoBreaks = QApplication::clipboard()->text();
            }
            dialog->accept();
        });
        timer.start(0);
        QVERIFY(QMetaObject::invokeMethod(left, "doubleClicked", Q_ARG(QModelIndex, index)));
        QCOMPARE(textLength, raw.size() - 2);
        QCOMPARE(full, raw);
        QCOMPARE(reverse, QStringLiteral("B\r\nC"));
        QCOMPARE(afterTwoBreaks, QStringLiteral("\U0001F680"));
    }

    void cellDetailsKeepMetadataOutOfCopyableContent()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.csv");
        const auto rightPath = directory.filePath("right.csv");
        writeFile(leftPath, "id,value\na,\"first line\nsecond line\"\nb\nc,\n");
        writeFile(rightPath, "id,value\na,other\nb,filled\nc,filled\n");
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        auto options = session.comparisonOptions();
        options.alignment = Table::RowAlignment::Position;
        QVERIFY(session.setComparisonOptions(options));
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *left = widget->findChild<QTableView *>("leftTable");
        QVERIFY(left);
        const auto inspect = [&](int row, QString &body, QString &metadata) {
            bool seen = false;
            QTimer timer;
            timer.setSingleShot(true);
            connect(&timer, &QTimer::timeout, widget.data(), [&] {
                auto *dialog = widget->findChild<QDialog *>();
                if (!dialog)
                    return;
                auto *editor = dialog->findChild<QTextEdit *>();
                if (editor && editor->isReadOnly()) {
                    editor->selectAll();
                    body = editor->textCursor().selection().toPlainText();
                    for (auto *label : dialog->findChildren<QLabel *>())
                        metadata += label->text();
                    seen = true;
                }
                dialog->accept();
            });
            timer.start(0);
            return QMetaObject::invokeMethod(left, "doubleClicked", Q_ARG(QModelIndex, left->model()->index(row, 1))) && seen;
        };
        QString body, metadata;
        QVERIFY(inspect(0, body, metadata));
        QCOMPARE(body, QString("first line\nsecond line"));
        QVERIFY(metadata.contains(QString("Source record 1, column 2")));
        metadata.clear();
        QVERIFY(inspect(1, body, metadata));
        QVERIFY(body.isEmpty());
        QVERIFY(metadata.contains(QString("Missing cell")));
        metadata.clear();
        QVERIFY(inspect(2, body, metadata));
        QVERIFY(body.isEmpty());
        QVERIFY(!metadata.contains(QString("Missing cell")));
    }
    void columnDialogAppliesRulesAndPreservesTinyTolerance()
    {
        QTemporaryDir directory;
        const auto leftPath = directory.filePath("left.csv"), rightPath = directory.filePath("right.csv");
        writeFile(leftPath, "id,amount,note\nK1,1,left\n");
        writeFile(rightPath, "amount,note,id\n1.0000000000005,right,K1\n");
        TableCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        auto position = session.comparisonOptions();
        position.columnMode = Table::ColumnMappingMode::Position;
        QVERIFY(session.setComparisonOptions(position));
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *openRules = widget->findChild<QPushButton *>("tableColumnRules");
        QVERIFY(openRules);
        bool callbackRan = false;
        bool duplicateRejected = false;
        bool duplicateMessage = false;
        bool selectionIndependent = false;
        QTimer::singleShot(0, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog) qFatal("Column rules dialog did not open");
            auto *grid = dialog->findChild<QTableWidget *>();
            auto *buttons = dialog->findChild<QDialogButtonBox *>();
            if (!grid || !buttons || grid->rowCount() != 3)
                qFatal("Column rules controls are missing");
            auto *keyRight = qobject_cast<QComboBox *>(grid->cellWidget(0, 1));
            auto *valueRight = qobject_cast<QComboBox *>(grid->cellWidget(1, 1));
            auto *noteRight = qobject_cast<QComboBox *>(grid->cellWidget(2, 1));
            auto *absolute = qobject_cast<QLineEdit *>(grid->cellWidget(1, 4));
            auto *relative = qobject_cast<QLineEdit *>(grid->cellWidget(1, 5));
            if (!keyRight || !valueRight || !noteRight || !absolute || !relative)
                qFatal("Column rules editor types changed");
            keyRight->setCurrentIndex(keyRight->findData(0));
            valueRight->setCurrentIndex(valueRight->findData(0));
            buttons->button(QDialogButtonBox::Ok)->click();
            duplicateRejected = dialog->isVisible();
            for (QLabel *label : dialog->findChildren<QLabel *>())
                duplicateMessage = duplicateMessage || label->text().contains("used more than once");
            keyRight->setCurrentIndex(keyRight->findData(2));
            valueRight->setCurrentIndex(valueRight->findData(0));
            noteRight->setCurrentIndex(noteRight->findData(1));
            selectionIndependent = keyRight->currentData().toInt() == 2
                && valueRight->currentData().toInt() == 0 && noteRight->currentData().toInt() == 1;
            qobject_cast<QComboBox *>(grid->cellWidget(0, 2))->setCurrentIndex(int(Table::ColumnRole::Key));
            qobject_cast<QComboBox *>(grid->cellWidget(1, 3))->setCurrentIndex(1);
            qobject_cast<QComboBox *>(grid->cellWidget(2, 2))->setCurrentIndex(int(Table::ColumnRole::Ignore));
            absolute->setText("1e-12");
            relative->setText("0");
            for (QCheckBox *check : dialog->findChildren<QCheckBox *>())
                if (check->text().startsWith("Align rows")) check->setChecked(true);
            callbackRan = true;
            buttons->button(QDialogButtonBox::Ok)->click();
            // A validation regression must fail a test rather than strand its modal loop.
            if (dialog->isVisible()) dialog->reject();
        });
        openRules->click();
        QVERIFY(callbackRan);
        QVERIFY(duplicateRejected);
        QVERIFY(duplicateMessage);
        QVERIFY(selectionIndependent);
        QCOMPARE(session.comparisonOptions().columnMode, Table::ColumnMappingMode::Explicit);
        QCOMPARE(session.comparisonOptions().alignment, Table::RowAlignment::Key);
        QCOMPARE(session.comparisonOptions().columns.at(0).right, 2);
        QCOMPARE(session.comparisonOptions().columns.at(1).right, 0);
        QCOMPARE(session.comparisonOptions().columns.at(2).right, 1);
        QCOMPARE(session.comparisonOptions().columns.at(1).absoluteTolerance, 1e-12);
        QCOMPARE(session.comparison().statistics.equalRows, 1);
        QCOMPARE(session.comparison().statistics.ignoredCells, 1);
        QCOMPARE(session.sessionSettings()->value("table.columns").toList().at(1).toMap()
                 .value("absoluteTolerance").toDouble(), 1e-12);
        double reopenedTolerance = 0;
        QTimer::singleShot(0, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog) qFatal("Column rules dialog did not reopen");
            auto *grid = dialog->findChild<QTableWidget *>();
            reopenedTolerance = qobject_cast<QLineEdit *>(grid->cellWidget(1, 4))->text().toDouble();
            dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
            if (dialog->isVisible()) dialog->reject();
        });
        openRules->click();
        QCOMPARE(reopenedTolerance, 1e-12);
        QCOMPARE(session.comparisonOptions().columns.at(1).absoluteTolerance, 1e-12);
        QCOMPARE(session.comparison().statistics.equalRows, 1);
    }
};

QTEST_MAIN(TableViewTests)
#include "tst_tableview.moc"
