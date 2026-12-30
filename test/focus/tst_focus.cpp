#include "textcomparesession.h"
#include "textcompareview.h"

#include <QtTest>
#include <QCheckBox>
#include <QLabel>
#include <QPushButton>
#include <QScrollBar>
#include <QTableView>
#include <QTextBlock>

using namespace LqCompare;

class FocusTests : public QObject {
    Q_OBJECT

    QTemporaryDir dir;
    const QString left = dir.filePath("before.txt");
    const QString right = dir.filePath("after.txt");

    static void writeFile(const QString &path, const QByteArray &bytes)
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(bytes), qint64(bytes.size()));
    }

    static QStringList highlighted(const TextPane *pane, int row)
    {
        QStringList values;
        for (const auto &item : pane->extraSelections()) {
            if (item.cursor.blockNumber() == row && item.cursor.hasSelection())
                values.append(item.cursor.selectedText());
        }
        return values;
    }

    static void showView(QWidget *widget)
    {
        widget->resize(1440, 780);
        widget->show();
        QApplication::processEvents();
    }

private slots:
    void jumpPastInsertionsAndCopyOneLine()
    {
        const QByteArray extra = (QByteArray(180, 'z') + "\r\n").repeated(1000);
        const QByteArray suffix(180, 'x');
        QByteArray before, after(extra);
        for (int i = 0; i < 8; ++i) {
            const auto field = "setting_" + QByteArray::number(i) + " = ";
            before += field + "1 # " + suffix + "\n";
            after += field + "2 # " + suffix + "\r\n";
        }
        writeFile(left, before);
        writeFile(right, after);
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        showView(widget.data());
        auto *focus = widget->findChild<QCheckBox *>("focusModifications");
        auto *table = widget->findChild<QTableView *>("modifiedLines");
        auto *a = widget->findChild<TextPane *>("leftTextPane");
        auto *b = widget->findChild<TextPane *>("rightTextPane");
        auto *counts = widget->findChild<QLabel *>("textLineCounts");
        auto *copy = widget->findChild<QPushButton *>("copyToRight");
        QVERIFY(a && b && counts && focus && table && copy);
        QCOMPARE(session.differenceCount(), 1);
        QVERIFY(counts->text().contains("1000 inserted"));
        QVERIFY(counts->text().contains("8 modified"));
        QVERIFY(!table->isVisible());
        focus->click();
        QApplication::processEvents();
        QVERIFY(table->isVisible());
        QCOMPARE(session.differenceCount(), 8);
        QCOMPARE(table->model()->rowCount(), 8);
        QCOMPARE(table->model()->index(0, 0).data().toInt(), 1);
        QCOMPARE(table->model()->index(0, 2).data().toInt(), 1001);
        QCOMPARE(table->model()->index(0, 1).data().toString(), QString("Col 13  1"));
        QCOMPARE(table->model()->index(0, 3).data().toString(), QString("Col 13  2"));
        QCOMPARE(a->textCursor().blockNumber(), 1000);
        QCOMPARE(b->textCursor().positionInBlock(), 12);
        QCOMPARE(highlighted(a, 1000), QStringList{"1"});
        QCOMPARE(highlighted(b, 1000), QStringList{"2"});
        for (const auto &selection : b->extraSelections())
            QVERIFY(selection.cursor.blockNumber() >= 1000);
        session.nextDifference();
        QCOMPARE(table->currentIndex().row(), 1);
        QCOMPARE(b->textCursor().blockNumber(), 1001);
        session.lastDifference();
        QCOMPARE(session.currentDifference(), 7);
        session.previousDifference();
        QCOMPARE(session.currentDifference(), 6);
        table->selectRow(3);
        QCOMPARE(session.currentDifference(), 3);
        QCOMPARE(a->textCursor().blockNumber(), 1003);
        session.setReadOnly(false, true);
        QVERIFY(!copy->isEnabled());
        QVERIFY(!session.copyDifference(true));
        session.setReadOnly(false, false);
        const auto original = session.rightDocument().lines();
        auto expected = original;
        expected[1003].text = session.leftDocument().lines()[3].text;
        QVERIFY(copy->isEnabled());
        copy->click();
        QVERIFY(session.rightDocument().lines() == expected);
        QCOMPARE(session.differenceCount(), 7);
        QCOMPARE(table->model()->rowCount(), 7);
        QCOMPARE(a->textCursor().blockNumber(), 1004);
        session.undo();
        QVERIFY(session.rightDocument().lines() == original);
        session.redo();
        QVERIFY(session.rightDocument().lines() == expected);
        QFile target(right);
        QVERIFY(target.open(QIODevice::ReadOnly));
        QCOMPARE(target.readAll(), after);
        focus->click();
        QCOMPARE(session.currentDifference(), -1);
        QVERIFY(!copy->isEnabled());
        QVERIFY(!session.copyDifference(true));
    }

    void separatedSpansAndEmptySpan()
    {
        writeFile(left, "if (qty > 10 && enabled) return 3;\npath=src/file.txt\n");
        writeFile(right, "if (qty > 17 && enabled) return 52;\npath=src/new/file.txt\n");
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        showView(widget.data());
        auto *a = widget->findChild<TextPane *>("leftTextPane");
        auto *b = widget->findChild<TextPane *>("rightTextPane");
        auto *table = widget->findChild<QTableView *>("modifiedLines");
        QVERIFY(a && b && table);
        QCOMPARE(highlighted(a, 0), (QStringList{"0", "3"}));
        QCOMPARE(highlighted(b, 0), (QStringList{"7", "52"}));
        QVERIFY(highlighted(a, 1).isEmpty());
        QCOMPARE(highlighted(b, 1), QStringList{"new/"});
        session.setFocusModifications(true);
        QVERIFY(table->model()->index(1, 1).data().toString().contains(QChar(0x2205)));
        QVERIFY(table->model()->index(1, 3).data().toString().contains("new/"));
        session.lastDifference();
        QVERIFY(session.copyDifference(false));
        QCOMPARE(session.leftDocument().lines().at(1).text, QString("path=src/new/file.txt"));
        QCOMPARE(session.leftDocument().lines().at(0).text, QString("if (qty > 10 && enabled) return 3;"));
        QCOMPARE(session.differenceCount(), 1);
    }

    void unpairedLinesClearCopyAndAnchorNavigation()
    {
        writeFile(left, "alpha = 1\nsame\nomega = 3\n");
        writeFile(right, "alpha = 2\nsame\nextra\nomega = 4\n");
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        showView(widget.data());
        session.setFocusModifications(true);
        QCOMPARE(session.differenceCount(), 2);
        QVERIFY(session.goToLine(3, false));
        QCOMPARE(session.currentDifference(), -1);
        QVERIFY(!session.copyDifference(false));
        session.nextDifference();
        QCOMPARE(session.currentDifference(), 1);
        QVERIFY(session.goToLine(2, true));
        session.previousDifference();
        QCOMPARE(session.currentDifference(), 0);
        auto options = session.comparisonOptions();
        options.alignSimilarLines = false;
        session.setComparisonOptions(options);
        QCOMPARE(session.differenceCount(), 0);
        QVERIFY(!session.copyDifference(false));
        session.nextDifference();
        QVERIFY(session.statusText().contains("No paired modifications"));
        session.setFocusModifications(false);
        QCOMPARE(session.differenceCount(), 2);
        session.lastDifference();
        QVERIFY(session.copyDifference(false));
        QCOMPARE(session.leftDocument().lines().at(2).text, QString("extra"));
        QCOMPARE(session.leftDocument().lines().at(3).text, QString("omega = 4"));
    }

    void endingsAndIgnoredRows()
    {
        writeFile(left, "header\nrow\r\nlimit=5");
        writeFile(right, "HEADER\nrow\nlimit=6\n");
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto rules = session.comparisonOptions();
        rules.ignoreCase = true;
        rules.ignoreEol = false;
        rules.ignoreFinalNewline = true;
        session.setComparisonOptions(rules);
        session.setFocusModifications(true);
        auto *table = widget->findChild<QTableView *>("modifiedLines");
        QVERIFY(table);
        QCOMPARE(table->model()->rowCount(), 2);
        QCOMPARE(table->model()->index(0, 0).data().toInt(), 2);
        QCOMPARE(table->model()->index(0, 1).data().toString(), QString("CRLF"));
        QCOMPARE(table->model()->index(0, 3).data().toString(), QString("LF"));
        QVERIFY(session.copyDifference(false));
        QCOMPARE(session.leftDocument().lines().at(1).eol, Text::Eol::LF);
        QCOMPARE(session.differenceCount(), 1);
        QVERIFY(session.copyDifference(false));
        QCOMPARE(session.leftDocument().lines().last().text, QString("limit=6"));
        QCOMPARE(session.leftDocument().lines().last().eol, Text::Eol::None);
        QCOMPARE(session.leftDocument().lines().first().text, QString("header"));
        QCOMPARE(session.currentDifference(), -1);
        QCOMPARE(session.differenceCount(), 0);
    }

    void configurationReview()
    {
        const QByteArray header = "[routes]\n";
        const QByteArray common = "default = enabled\n\n[network]\n";
        QByteArray extra;
        for (int i = 0; i < 1000; ++i)
            extra += "route_" + QByteArray::number(i) + " = /archive/" + QByteArray::number(i) + "\n";
        writeFile(left, header + common +
            "timeout = 15, retries = 3\ncache_limit = 64 MB\nprotocol = https\n"
            "proxy = internal\nport = 8080\n\n[logging]\nlevel = info\nkeep_days = 7\n");
        writeFile(right, header + extra + common +
            "timeout = 30, retries = 5\ncache_limit = 96 MB\nprotocol = https\n"
            "proxy = internal\nport = 8443\n\n[logging]\nlevel = info\nkeep_days = 14\n");
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        showView(widget.data());
        session.setFocusModifications(true);
        QApplication::processEvents();
        auto *table = widget->findChild<QTableView *>("modifiedLines");
        QVERIFY(table);
        QCOMPARE(table->model()->rowCount(), 4);
        QCOMPARE(table->model()->index(0, 0).data().toInt(), 5);
        QCOMPARE(table->model()->index(0, 2).data().toInt(), 1005);
        QCOMPARE(table->model()->index(0, 1).data().toString(), QString("Col 11  15    |    Col 25  3"));
        QCOMPARE(table->model()->index(0, 3).data().toString(), QString("Col 11  30    |    Col 25  5"));
        QCOMPARE(table->model()->index(1, 1).data().toString(), QString("Col 15  64"));
        QCOMPARE(table->model()->index(1, 3).data().toString(), QString("Col 15  96"));
        if (qEnvironmentVariableIsSet("LQCOMPARE_CAPTURE_FOCUS"))
            QVERIFY(widget->grab().save("checks/focus-preview.png"));
        table->setFocus();
        QTest::keyClick(table, Qt::Key_F8);
        QCOMPARE(session.currentDifference(), 1);
        QTest::keyClick(table, Qt::Key_F7);
        QCOMPARE(session.currentDifference(), 0);
    }

    void scrollingRefreshesVisibleSpans()
    {
        QByteArray before, after;
        for (int i = 0; i < 1200; ++i) {
            const auto key = "option_" + QByteArray::number(i);
            before += key + "=5\n";
            after += key + "=6\n";
        }
        writeFile(left, before);
        writeFile(right, after);
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        showView(widget.data());
        auto *a = widget->findChild<TextPane *>("leftTextPane");
        auto *b = widget->findChild<TextPane *>("rightTextPane");
        QVERIFY(a && b);
        QVERIFY(a->extraSelections().size() < 400);
        QCOMPARE(highlighted(a, 0), QStringList{"5"});
        a->verticalScrollBar()->setValue(630);
        QApplication::processEvents();
        QCOMPARE(highlighted(b, 635), QStringList{"6"});
        QCOMPARE(highlighted(a, 635), QStringList{"5"});
        QVERIFY(highlighted(a, 0).isEmpty());
        session.setFocusModifications(true);
        session.lastDifference();
        QCOMPARE(highlighted(b, 1199), QStringList{"6"});
        QCOMPARE(b->textCursor().blockNumber(), 1199);
    }
};

QTEST_MAIN(FocusTests)
#include "tst_focus.moc"
