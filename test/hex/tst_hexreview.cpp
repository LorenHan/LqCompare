#include "hexcomparesession.h"

#include <QtTest>
#include <QAbstractScrollArea>
#include <QAction>
#include <QClipboard>
#include <QComboBox>
#include <QFileDialog>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMimeData>
#include <QPushButton>
#include <QScrollBar>
#include <QSplitter>
#include <QTableWidget>
#include <QTemporaryDir>

using namespace LqCompare;

namespace {
void writeFile(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.flush())
        qFatal("Cannot write test fixture");
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) qFatal("Cannot read test fixture");
    return file.readAll();
}

struct Fixture {
    QTemporaryDir dir;
    QString left = dir.filePath("left.bin");
    QString right = dir.filePath("right.bin");
    HexCompareSession session{left, right};
    QScopedPointer<QWidget> view;

    Fixture(const QByteArray &a = "ABCD", const QByteArray &b = "AZWDQ")
    {
        writeFile(left, a);
        writeFile(right, b);
        if (!session.open()) qFatal("Cannot open comparison");
        view.reset(session.createWidget());
        view->resize(1260, 820);
        view->show();
        QApplication::processEvents();
    }
    template<typename T>
    T *widget(const QString &name) const
    {
        T *item = view->findChild<T *>(name);
        if (!item) qFatal("Missing control: %s", qPrintable(name));
        return item;
    }
    void action(const QString &name) { widget<QAction>(name)->trigger(); }
    QAbstractScrollArea *pane(bool isLeft = true) const
    {
        return widget<QAbstractScrollArea>(isLeft ? "hexLeftPane" : "hexRightPane");
    }
    QString feedback() const { return widget<QLabel>("hexCopyDifferenceStatus")->text(); }
    void jump(const QString &text)
    {
        auto *offset = widget<QLineEdit>("hexOffsetInput");
        offset->setText(text);
        QTest::keyClick(offset, Qt::Key_Return);
    }
    void range(const QString &value)
    {
        QTimer::singleShot(0, [value] {
            auto *dialog = qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
            if (!dialog) qFatal("Missing range dialog");
            dialog->setTextValue(value);
            dialog->accept();
        });
        action("hexSelectRange");
    }
    void save(const QString &name)
    {
        QTimer::singleShot(0, [name] {
            auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
            if (!dialog) qFatal("Missing save dialog");
            dialog->setDirectory(QFileInfo(name).absolutePath());
            dialog->selectFile(QFileInfo(name).fileName());
            QTimer::singleShot(2000, dialog, &QDialog::reject);
            QMetaObject::invokeMethod(dialog, "accept");
        });
        action("hexExportBytes");
    }
    QByteArray copied()
    {
        action("hexCopyBytes");
        const auto *mime = QApplication::clipboard()->mimeData();
        return mime ? mime->data("application/octet-stream") : QByteArray();
    }
};

QString clip() { return QApplication::clipboard()->text().replace("\r\n", "\n"); }
}

class HexReviewTest : public QObject {
    Q_OBJECT
private slots:
    void dragAndShiftSelection()
    {
        Fixture f;
        auto *pane = f.pane();
        QCOMPARE(pane->horizontalScrollBar()->value(), 0);
        const int cw = pane->fontMetrics().horizontalAdvance('0');
        QTest::mousePress(pane->viewport(), Qt::LeftButton, {}, QPoint(20 * cw, 5));
        QMouseEvent move(QEvent::MouseMove, QPointF(14 * cw, 5), Qt::NoButton, Qt::LeftButton, {});
        QApplication::sendEvent(pane->viewport(), &move);
        QTest::mouseRelease(pane->viewport(), Qt::LeftButton, {}, QPoint(14 * cw, 5));
        QCOMPARE(f.copied(), QByteArray("BCD"));
        QVERIFY(f.feedback().contains("3 bytes"));
        QTest::keyClick(pane, Qt::Key_Right, Qt::ShiftModifier);
        QCOMPARE(f.copied(), QByteArray("CD"));
        f.action("hexClearSelection");
        QCOMPARE(f.copied(), QByteArray("C"));
        QTest::keyClick(pane, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(pane, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(clip(), QString("41 42 43 44"));
    }
    void preciseRangeValidation()
    {
        Fixture f;
        f.range("1 + 0x2");
        QCOMPARE(f.copied(), QByteArray("BC"));
        f.range("0 + 0");
        QVERIFY(f.feedback().contains("at least one"));
        f.range("0x7fffffffffffffff + 9223372036854775807");
        QCOMPARE(f.copied(), QByteArray("BC"));
        f.range("1+2+3");
        QVERIFY(f.feedback().contains("start + length"));
        f.session.setSearchLeftSide(false);
        QCOMPARE(f.copied(), QByteArray("ZW"));
    }
    void rowAndRegion()
    {
        Fixture f("abcdefghijk", "abcd6789");
        f.session.setBytesPerRow(8);
        f.session.lastByte();
        f.action("hexSelectRow");
        QCOMPARE(f.copied(), QByteArray("ijk"));
        f.action("hexSelectRegion");
        QCOMPARE(f.copied(), QByteArray("efghijk"));
        f.session.firstByte();
        f.action("hexSelectRegion");
        QVERIFY(f.feedback().contains("difference first"));
    }
    void snapshotAndSerialization()
    {
        Fixture f(QByteArray::fromHex("0041FF"), "XYZ");
        writeFile(f.left, "changed");
        f.action("hexSelectAll");
        QCOMPARE(f.copied(), QByteArray::fromHex("0041FF"));
        QCOMPARE(clip(), QString("00 41 FF"));
        f.action("hexCopyDump");
        QVERIFY(clip().startsWith("0x0"));
        QVERIFY(clip().contains("00 41 FF"));
        QVERIFY(clip().endsWith(".A.\n"));
        f.action("hexCopyCArray");
        QCOMPARE(clip(), QString("const unsigned char data[] = {\n    0x00, 0x41, 0xFF\n};"));
        f.action("hexCopyXor");
        QCOMPARE(clip(), QString("58 18 A5"));
        f.session.lastByte();
        f.action("hexCopyAddress");
        QCOMPARE(clip(), QString("0x2"));
    }
    void exportCreatesOnlyFreshFiles()
    {
        Fixture f;
        f.action("hexSelectAll");
        writeFile(f.left, "new source content");
        const auto output = f.dir.filePath("out.bin");
        f.save(output);
        QVERIFY2(QFile::exists(output), qPrintable(f.feedback()));
        QCOMPARE(readFile(output), QByteArray("ABCD"));
        writeFile(output, "existing");
        f.save(output);
        QCOMPARE(readFile(output), QByteArray("existing"));
        QVERIFY(f.feedback().contains("Cannot create"));
        QVERIFY(QFile::remove(f.left));
        f.save(f.left);
        QVERIFY(!QFile::exists(f.left));
        QVERIFY(f.feedback().contains("different file"));
    }
    void unavailableSelectionPreservesClipboard()
    {
        Fixture f;
        QApplication::clipboard()->setText("preserve");
        f.session.setSearchLeftSide(false);
        f.action("hexSelectAll");
        f.action("hexCopyXor");
        QCOMPARE(clip(), QString("preserve"));
        QVERIFY(f.feedback().contains("exceeds"));
        f.session.setSearchLeftSide(true);
        f.action("hexCopyDump");
        QCOMPARE(clip(), QString("preserve"));
        f.action("hexSideEnd");
        QCOMPARE(f.session.currentOffset(), qint64(3));
    }
    void oversizedSelection()
    {
        Fixture f(QByteArray(Hex::Comparison::MaximumReadBytes + 1, 'a'), "");
        f.action("hexSelectAll");
        QApplication::clipboard()->setText("unchanged");
        f.action("hexCopyBytes");
        QCOMPARE(clip(), QString("unchanged"));
        QVERIFY(f.feedback().contains("1 MiB"));
        f.action("hexSearchSelection");
        QVERIFY(f.feedback().contains("4096"));
    }
    void statisticsAndSummary()
    {
        Fixture f("ABAB", "ABYZQ");
        f.action("hexSelectAll");
        f.action("hexSelectionStats");
        QVERIFY(f.feedback().contains("2 changed"));
        QVERIFY(f.feedback().contains("4 printable"));
        QVERIFY(f.feedback().contains("2 distinct"));
        QVERIFY(f.feedback().contains("1.000 bits/byte"));
        f.action("hexRegionSummary");
        QVERIFY(f.feedback().contains("First 0x2, last 0x4"));
        QVERIFY(f.feedback().contains("60.000%"));
        QVERIFY(f.feedback().contains("1 unpaired"));
    }
    void bookmarksOwnRangesAndExpireOnReload()
    {
        Fixture f;
        QTest::keyClick(f.pane(), Qt::Key_Right, Qt::ShiftModifier);
        f.action("hexBookmark");
        f.session.jumpToOffset(3);
        f.action("hexBookmark");
        f.action("hexNextBookmark");
        QCOMPARE(f.copied(), QByteArray("AB"));
        f.action("hexPreviousBookmark");
        QCOMPARE(f.session.currentOffset(), qint64(3));
        f.action("hexClearBookmarks");
        f.action("hexNextBookmark");
        QVERIFY(f.feedback().contains("No bookmarks"));
        f.action("hexBookmark");
        QVERIFY(f.session.reload());
        f.action("hexPreviousBookmark");
        QVERIFY(f.feedback().contains("No bookmarks"));
    }
    void relativeJumpAndPaging()
    {
        Fixture f(QByteArray(4096, 'A'), "");
        f.jump("+0x20");
        QCOMPARE(f.session.currentOffset(), qint64(32));
        f.jump("-17");
        QCOMPARE(f.session.currentOffset(), qint64(15));
        f.jump("+9223372036854775807");
        QCOMPARE(f.session.currentOffset(), qint64(15));
        QVERIFY(f.widget<QLabel>("hexError")->isVisible());
        f.jump("-16");
        QCOMPARE(f.session.currentOffset(), qint64(15));
        auto *pane = f.pane();
        const auto page = pane->verticalScrollBar()->pageStep() * f.session.bytesPerRow();
        QTest::keyClick(pane, Qt::Key_PageDown);
        QCOMPARE(f.session.currentOffset(), qint64(15 + page));
        QTest::keyClick(pane, Qt::Key_PageUp);
        QCOMPARE(f.session.currentOffset(), qint64(15));
    }
    void inspectorEndianAndFollow()
    {
        Fixture f(QByteArray::fromHex("040000000000803F"), QByteArray::fromHex("FF"));
        f.action("hexInspectorVisible");
        auto *label = f.widget<QLabel>("hexInspector");
        QVERIFY(label->isVisible());
        QVERIFY(label->text().contains("Bits 00000100"));
        QVERIFY(label->text().contains("u32 4 "));
        QVERIFY(label->text().contains("i8 -1"));
        QVERIFY(label->text().contains("f64"));
        f.action("hexBigEndian");
        QVERIFY(label->text().contains("u32 67108864"));
        f.action("hexFollowPointer");
        QCOMPARE(f.session.currentOffset(), qint64(0));
        f.action("hexBigEndian");
        f.action("hexFollowPointer");
        QCOMPARE(f.session.currentOffset(), qint64(4));
        QVERIFY(label->text().contains("f32 1\n"));
        QVERIFY(label->text().contains("Unavailable"));
        QVERIFY(!label->text().contains("f64"));
        f.session.lastByte();
        f.action("hexFollowPointer");
        QVERIFY(f.feedback().contains("four bytes"));
    }
    void differenceBrowserAndReport()
    {
        Fixture f;
        f.action("hexShowRegions");
        auto *table = f.widget<QTableWidget>("hexRegionTable");
        QCOMPARE(table->rowCount(), 2);
        QCOMPARE(table->item(0, 0)->text(), QString("0x1"));
        QCOMPARE(table->item(0, 1)->text(), QString("2"));
        QCOMPARE(table->item(1, 2)->text(), QString("EOF"));
        table->cellDoubleClicked(0, 2);
        QCOMPARE(f.copied(), QByteArray("BC"));
        f.action("hexSplitRegions");
        QCOMPARE(table->rowCount(), 3);
        QCOMPARE(table->item(1, 3)->text(), QString("57"));
        table->cellDoubleClicked(1, 1);
        QCOMPARE(f.copied(), QByteArray("C"));
        f.action("hexCopyRegions");
        QCOMPARE(clip(), QString("Offset,Length,LeftFirst8,RightFirst8\n1,2,42 43,5A 57\n4,1,EOF,51\n"));
        writeFile(f.right, "ABCD");
        QVERIFY(f.session.reload());
        QCOMPARE(table->rowCount(), 0);
    }
    void boundedRegionEnumeration()
    {
        Fixture f(QByteArray("ab").repeated(5000), QByteArray("ac").repeated(5000));
        f.action("hexShowRegions");
        auto *table = f.widget<QTableWidget>("hexRegionTable");
        QCOMPARE(table->rowCount(), 256);
        QVERIFY(table->horizontalHeaderItem(0)->text().contains("256 of 5000"));
        QCOMPARE(table->item(255, 0)->text(), QString("0x1FF"));
        QApplication::clipboard()->setText("prior");
        f.action("hexCopyRegions");
        QVERIFY(f.feedback().contains("4096"));
        QCOMPARE(clip(), QString("prior"));
    }
    void selectionAsSearchAndHistory()
    {
        Fixture f("ABxxAB", "other");
        QTest::keyClick(f.pane(), Qt::Key_Right, Qt::ShiftModifier);
        f.action("hexSearchSelection");
        auto *query = f.widget<QComboBox>("hexSearchQuery");
        QCOMPARE(query->currentText(), QString("41 42"));
        QCOMPARE(f.widget<QComboBox>("hexSearchKind")->currentIndex(), 1);
        f.widget<QPushButton>("hexFindNext")->click();
        QTRY_COMPARE(f.session.currentOffset(), qint64(4));
        f.session.setSearchLeftSide(false);
        f.action("hexSelectHit");
        QVERIFY(f.session.searchLeftSide());
        QCOMPARE(f.copied(), QByteArray("AB"));
        QVERIFY(query->count());
        f.action("hexClearSearchHistory");
        QCOMPARE(query->count(), 0);
        QCOMPARE(query->currentText(), QString("41 42"));
        QVERIFY(f.session.sessionSettings()->value("hex.searchHistory").toStringList().isEmpty());
    }
    void utf16Search()
    {
        Fixture f(QByteArray::fromHex("FF4100A903FF004103A9"), "");
        auto *kind = f.widget<QComboBox>("hexSearchKind");
        auto *query = f.widget<QComboBox>("hexSearchQuery");
        auto *run = f.widget<QPushButton>("hexFindNext");
        kind->setCurrentIndex(2);
        query->setEditText(QString("A") + QChar(0x03A9));
        run->click();
        QTRY_COMPARE(f.session.currentOffset(), qint64(1));
        QCOMPARE(f.session.searchResult().length, 4);
        kind->setCurrentIndex(3);
        run->click();
        QTRY_COMPARE(f.session.currentOffset(), qint64(6));
        query->setEditText(QString(2049, 'A'));
        run->click();
        QVERIFY(f.widget<QLabel>("hexSearchStatus")->text().contains("2048"));
    }
    void repeatAfterManualMoveOrSideChange()
    {
        Fixture f("ABxxAB", "ABxxAB");
        QVERIFY(f.session.findHex("41 42"));
        QTRY_COMPARE(f.session.searchResult().state, Hex::SearchState::Found);
        f.session.jumpToOffset(4);
        f.session.findNext();
        QTRY_VERIFY(!f.session.isSearching());
        QCOMPARE(f.session.currentOffset(), qint64(4));
        f.session.setSearchLeftSide(false);
        f.session.findPrevious();
        QTRY_VERIFY(!f.session.isSearching());
        QCOMPARE(f.session.currentOffset(), qint64(4));
        f.session.findPrevious();
        QTRY_COMPARE(f.session.currentOffset(), qint64(0));
    }
    void geometryAndDisplay()
    {
        Fixture f(QByteArray(128, 'A'), QByteArray(128, 'B'));
        f.action("hexStacked");
        QCOMPARE(f.view->findChild<QSplitter *>()->orientation(), Qt::Vertical);
        auto *pane = f.pane();
        const auto initial = pane->font().pointSize();
        f.action("hexZoomIn");
        QCOMPARE(pane->font().pointSize(), initial + 1);
        f.action("hexZoomReset");
        QCOMPARE(pane->font().pointSize(), initial);
        const int cw = pane->fontMetrics().horizontalAdvance('0');
        f.action("hexAddresses");
        f.action("hexGroup4");
        QTest::mouseClick(pane->viewport(), Qt::LeftButton, {}, QPoint(14 * cw, 4));
        QCOMPARE(f.session.currentOffset(), qint64(4));
        QTest::mouseClick(pane->viewport(), Qt::LeftButton, {}, QPoint(13 * cw, 4));
        QCOMPARE(f.session.currentOffset(), qint64(4));
        QTest::mouseClick(pane->viewport(), Qt::LeftButton, {}, QPoint(56 * cw, 4));
        QCOMPARE(f.session.currentOffset(), qint64(3));
        f.action("hexAsciiColumn");
        QTest::mouseClick(pane->viewport(), Qt::LeftButton, {}, QPoint(57 * cw, 4));
        QCOMPARE(f.session.currentOffset(), qint64(3));
        f.action("hexAddresses");
        f.action("hexDecimal");
        f.action("hexClassColors");
        f.action("hexStripes");
        QVERIFY(!pane->viewport()->grab().isNull());
        QCOMPARE(f.session.sessionSettings()->value("hex.grouping").toInt(), 4);
        QVERIFY(f.session.sessionSettings()->value("hex.hexDecimal").toBool());
    }
    void linkedHorizontalAndAsciiFocus()
    {
        Fixture f(QByteArray(128, 'a'), QByteArray(128, 'b'));
        f.session.setBytesPerRow(64);
        auto *a = f.pane();
        auto *b = f.pane(false);
        auto *scroll = a->horizontalScrollBar();
        const int previous = b->horizontalScrollBar()->value();
        scroll->setValue(128);
        QCOMPARE(b->horizontalScrollBar()->value(), previous);
        f.action("hexLinkScroll");
        QCOMPARE(b->horizontalScrollBar()->value(), scroll->value());
        scroll->setValue(256);
        QCOMPARE(b->horizontalScrollBar()->value(), 256);
        const int cw = a->fontMetrics().horizontalAdvance('0');
        scroll->setValue(qMin(scroll->maximum(), b->horizontalScrollBar()->maximum()));
        const int asciiScroll = scroll->value();
        const int x = (12 + 3 * 64 + 63) * cw - scroll->value();
        QTest::mouseClick(a->viewport(), Qt::LeftButton, {}, QPoint(x, 5));
        QCOMPARE(f.session.currentOffset(), qint64(63));
        QCOMPARE(scroll->value(), asciiScroll);
    }
    void scrollClampDoesNotMoveSource()
    {
        Fixture f(QByteArray(4096, 'a'), QByteArray(4096, 'b'));
        f.session.setBytesPerRow(64);
        auto *splitter = f.view->findChild<QSplitter *>();
        QVERIFY(splitter);
        splitter->setSizes({300, 900});
        QApplication::processEvents();
        f.action("hexLinkScroll");
        auto *a = f.pane()->horizontalScrollBar();
        auto *b = f.pane(false)->horizontalScrollBar();
        QVERIFY(a->maximum() > b->maximum());
        a->setValue(0);
        a->setValue(a->maximum());
        QCOMPARE(a->value(), a->maximum());
        QCOMPARE(b->value(), b->maximum());
    }
    void keyboardFocusChoosesSide()
    {
        Fixture f;
        QFocusEvent event(QEvent::FocusIn, Qt::TabFocusReason);
        QApplication::sendEvent(f.pane(false), &event);
        QVERIFY(!f.session.searchLeftSide());
        QCOMPARE(f.copied(), QByteArray("A"));
        f.session.lastByte();
        QCOMPARE(f.copied(), QByteArray("Q"));
    }
    void emptyComparisonAndClose()
    {
        Fixture f("", "");
        f.action("hexBookmark");
        QVERIFY(f.feedback().contains("no bytes"));
        f.action("hexSelectAll");
        f.action("hexRegionSummary");
        QVERIFY(f.feedback().contains("All bytes"));
        f.action("hexInspectorVisible");
        QVERIFY(f.widget<QLabel>("hexInspector")->text().contains("Unavailable"));
        QApplication::clipboard()->setText("empty");
        f.action("hexCopyBytes");
        QCOMPARE(clip(), QString("empty"));
        f.session.close();
        QVERIFY(f.widget<QLabel>("hexInspector")->text().isEmpty());
        f.action("hexCopyBytes");
        QCOMPARE(clip(), QString("empty"));
    }
};
int main(int argc, char **argv)
{
    // 剪贴板及保存对话框仅在测试进程内运行。
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    HexReviewTest suite;
    return QTest::qExec(&suite, argc, argv);
}
#include "tst_hexreview.moc"
