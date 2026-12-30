#include "MainWindow.h"
#include "sessionarea.h"
#include "textcomparesession.h"
#include "picturecomparesession.h"
#include "tablecomparesession.h"
#include "clioptions.h"
#include "session.h"
#include <QClipboard>
#include <QInputDialog>
#include <QLineEdit>
#include <QMenu>
#include <QTabBar>
#include <QToolButton>
#include <QtTest>

using namespace LqCompare;

class Workspace : public QObject
{
    Q_OBJECT
    QTemporaryDir temp;
    QString left = temp.filePath("one.txt"), right = temp.filePath("two.txt");
    static QAction *lookup(SessionArea *area, const QString &name)
    {
        auto *menu = area->findChild<QToolButton *>("sessionTools")->menu();
        menu->aboutToShow();
        for (auto *action : menu->findChildren<QAction *>())
            if (action->text().startsWith(name)) return action;
        return nullptr;
    }

    static bool run(SessionArea *area, const QString &name)
    {
        auto *action = lookup(area, name);
        if (!action || !action->isEnabled()) return false;
        action->trigger();
        return true;
    }

private slots:
    void initTestCase()
    {
        for (const auto &path : {left, right}) {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QVERIFY(f.write(path.toUtf8()) > 0);
        }
    }

    void reopenAndSwap()
    {
        MainWindow window;
        auto *area = window.findChild<SessionArea *>();
        const auto request = Cli::parse({"--type=text", "--left-read-only", "--left-encoding=ISO-8859-1", left, right});
        QVERIFY2(request.ok(), qPrintable(request.error));
        QVERIFY(window.openRequest(request.request));
        QVERIFY(run(area, "Duplicate comparison"));
        QCOMPARE(area->sessionCount(), 2);
        QVERIFY(run(area, "Swap sides"));
        auto *session = qobject_cast<TextCompareSession *>(area->currentSession());
        QVERIFY(session);
        QCOMPARE(session->leftPath(), right);
        QCOMPARE(session->rightPath(), left);
        QVERIFY(session->isSideReadOnly(false));
        QVERIFY(!session->isSideReadOnly(true));
        QCOMPARE(session->sessionSettings()->value("text.rightEncoding").toString(), QString("ISO-8859-1"));
        QVERIFY(!run(area, "Compare parent folders"));
        QVERIFY(!run(area, "Hex Compare"));
        QVERIFY(area->closeSession(area->currentIndex()));
        QVERIFY(run(area, "Reopen closed"));
        QCOMPARE(area->sessionCount(), 3);
        auto *restored = qobject_cast<TextCompareSession *>(area->currentSession());
        QVERIFY(restored && restored->isSideReadOnly(false));
        QCOMPARE(restored->rightPath(), left);
    }

    void noTemporaryHistory()
    {
        MainWindow window;
        auto *area = window.findChild<SessionArea *>();
        window.openComparison("text", left, right, true);
        QVERIFY(!run(area, "Duplicate comparison"));
        QVERIFY(area->closeSession(1));
        QVERIFY(!run(area, "Reopen closed"));
    }

    void switchViews()
    {
        MainWindow window;
        auto *area = window.findChild<SessionArea *>();
        auto *first = window.openComparison("text", left, right);
        QVERIFY(run(area, "Copy input paths"));
        QCOMPARE(QDir::fromNativeSeparators(QApplication::clipboard()->text()), left + "\n" + right);
        QVERIFY(run(area, "Hex Compare"));
        QCOMPARE(area->currentSession()->typeId(), QString("hex"));
        QVERIFY(run(area, "Last active"));
        QCOMPARE(area->currentSession(), first);
        QVERIFY(run(area, "Compare parent folders"));
        QCOMPARE(area->currentSession()->typeId(), QString("folder"));
        QVERIFY(run(area, "Home"));
        QVERIFY(area->isHomeCurrent());
        QVERIFY(run(area, "Last active"));
        QCOMPARE(area->currentSession()->typeId(), QString("folder"));
    }

    void arrangeAndClose()
    {
        MainWindow window;
        auto *area = window.findChild<SessionArea *>();
        auto *first = window.openComparison("text", left, right);
        QVERIFY(run(area, "Pin against"));
        auto *second = window.openComparison("hex", left, right);
        auto *third = window.openComparison("text", right, left);
        QVERIFY(run(area, "Move to front"));
        QCOMPARE(area->sessionAt(1), third);
        QVERIFY(run(area, "Move to end"));
        QCOMPARE(area->sessionAt(3), third);
        QVERIFY(run(area, "Group by"));
        QCOMPARE(area->sessionAt(1), second);
        QCOMPARE(area->sessionAt(2), first);
        QVERIFY(run(area, "Close to the left"));
        QCOMPARE(area->sessionCount(), 2);
        QCOMPARE(area->sessionAt(1), first);
        area->setCurrentIndex(1);
        QVERIFY(run(area, "Unpin tab"));
        window.openComparison("hex", right, left);
        area->setCurrentIndex(2);
        QVERIFY(run(area, "Close others of this type"));
        QCOMPARE(area->sessionCount(), 2);
        QVERIFY(run(area, "Close other comparison types"));
        QCOMPARE(area->sessionCount(), 1);
        QCOMPARE(area->currentSession(), third);
        window.openComparison("text", left, right);
        QVERIFY(run(area, "Close other unmodified"));
        QCOMPARE(area->sessionCount(), 1);
    }

    void swapAlignedPictures()
    {
        const QString a = temp.filePath("a.png");
        const QString b = temp.filePath("b.png");
        QImage image(8, 6, QImage::Format_ARGB32);
        image.fill(Qt::green);
        QVERIFY(image.save(a));
        QVERIFY(image.save(b));
        MainWindow window;
        auto *area = window.findChild<SessionArea *>();
        auto *first = qobject_cast<PictureCompareSession *>(window.openComparison("picture", a, b));
        QVERIFY(first);
        auto options = first->comparisonOptions();
        options.offset = QPoint(1, -2);
        QVERIFY(first->setComparisonOptions(options));
        QVERIFY(run(area, "Swap sides"));
        auto *second = qobject_cast<PictureCompareSession *>(area->currentSession());
        QVERIFY(second && second != first);
        QCOMPARE(second->leftPath(), b);
        QCOMPARE(second->comparisonOptions().offset, QPoint(-1, 2));
        options.quarterTurns = 1;
        QVERIFY(second->setComparisonOptions(options));
        QVERIFY(!run(area, "Swap sides"));
        QCOMPARE(area->sessionCount(), 2);
    }

    void swapDifferentTableFormats()
    {
        const auto a = temp.filePath("a.tsv");
        const auto b = temp.filePath("b.csv");
        for (const auto &path : {a, b}) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QVERIFY(file.write(path == a ? "key\tvalue\n1\talpha\n" : "value,key\nALPHA,1\n") > 0);
        }
        MainWindow window;
        auto *area = window.findChild<SessionArea *>();
        auto *first = qobject_cast<TableCompareSession *>(window.openComparison("table", a, b));
        QVERIFY(first);
        QVERIFY(first->setParseOptions({"\t", "ISO-8859-1", true}, {",", "UTF-8", true}));
        Table::CompareOptions options;
        options.columnMode = Table::ColumnMappingMode::Explicit;
        options.alignment = Table::RowAlignment::Key;
        options.columns = {{0, 1, Table::ColumnRole::Key}, {1, 0}};
        options.columns[1].ignoreCase = true;
        QVERIFY(first->setComparisonOptions(options));
        QVERIFY(run(area, "Swap sides"));
        auto *second = qobject_cast<TableCompareSession *>(area->currentSession());
        QVERIFY(second && second != first);
        QCOMPARE(second->leftPath(), b);
        QCOMPARE(second->parseOptions(true).delimiter, QString(","));
        QCOMPARE(second->parseOptions(false).encoding, QByteArray("ISO-8859-1"));
        const auto rules = second->comparisonOptions().columns;
        QCOMPARE(rules.size(), 2);
        QCOMPARE(rules[0].left, 1);
        QCOMPARE(rules[0].right, 0);
        QVERIFY(rules[1].ignoreCase);
        QVERIFY(second->comparison().differences.isEmpty());
    }

    void middleButton()
    {
        MainWindow window;
        auto *area = window.findChild<SessionArea *>();
        window.openComparison("text", left, right);
        QVERIFY(run(area, "Pin against"));
        window.openComparison("hex", left, right);
        auto *bar = area->tabBar();
        QTest::mouseClick(bar, Qt::MiddleButton, {}, bar->tabRect(1).center());
        QCOMPARE(area->sessionCount(), 2);
        QTest::mousePress(bar, Qt::MiddleButton, {}, bar->tabRect(1).center());
        QTest::mouseRelease(bar, Qt::MiddleButton, {}, bar->tabRect(2).center());
        QCOMPARE(area->sessionCount(), 2);
        QTest::mouseClick(bar, Qt::MiddleButton, {}, bar->tabRect(2).center());
        QCOMPARE(area->sessionCount(), 1);
    }

    void searchAndRename()
    {
        MainWindow window;
        auto *area = window.findChild<SessionArea *>();
        auto *first = window.openComparison("text", left, right);
        QTimer::singleShot(0, [] {
            auto *dialog = qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
            if (!dialog) return;
            dialog->setTextValue("ZZ customer");
            dialog->accept();
        });
        QVERIFY(run(area, "Rename tab"));
        QCOMPARE(area->tabText(1), QString("ZZ customer"));
        window.openComparison("hex", left, right);
        QVERIFY(run(area, "Sort by title"));
        QTimer::singleShot(0, [] {
            auto *dialog = QApplication::activeModalWidget();
            auto *search = dialog->findChild<QLineEdit *>();
            search->setText("CUSTOMER");
            QTest::keyClick(search, Qt::Key_Return);
        });
        QVERIFY(run(area, "Switch comparison"));
        QCOMPARE(area->currentSession(), first);
    }
};

QTEST_MAIN(Workspace)
#include "tst_workspace.moc"
