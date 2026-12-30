#include <QtTest>
#include <QAbstractScrollArea>
#include <QApplication>
#include <QClipboard>
#include <QMimeData>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRandomGenerator>
#include <QScrollBar>
#include <QTemporaryDir>
#include <algorithm>
#include <limits>
#include <memory>

#include "hexdiff.h"
#include "hexcomparesession.h"

using LqCompare::Hex::Comparison;
using LqCompare::Hex::Difference;

namespace {
void writeFile(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)
        || file.write(bytes) != bytes.size() || !file.flush())
        qFatal("Cannot create binary test fixture: %s", qPrintable(file.errorString()));
}

void createSparseFile(const QString &path, qint64 size)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || !file.resize(size))
        qFatal("Cannot create sparse binary test fixture: %s", qPrintable(file.errorString()));
}

void patchByte(const QString &path, qint64 offset, char byte)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadWrite) || !file.seek(offset) || file.write(&byte, 1) != 1)
        qFatal("Cannot patch binary test fixture: %s", qPrintable(file.errorString()));
}


QByteArray readBinaryFixture(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        qFatal("Cannot read binary test fixture: %s", qPrintable(file.errorString()));
    return file.readAll();
}

// The tests own only the local clipboard while exercising a deliberate
// native copy action. Restore all previous formats even on assertion exit.
class ScopedHexClipboard {
public:
    ScopedHexClipboard() : clipboard(QApplication::clipboard())
    {
        if (const auto *current = clipboard->mimeData(QClipboard::Clipboard)) {
            saved = std::make_unique<QMimeData>();
            for (const QString &format : current->formats())
                saved->setData(format, current->data(format));
        }
    }
    ~ScopedHexClipboard()
    {
        if (saved) clipboard->setMimeData(saved.release(), QClipboard::Clipboard);
        else clipboard->clear(QClipboard::Clipboard);
    }
    QClipboard *const clipboard;
private:
    std::unique_ptr<QMimeData> saved;
};

bool showNativeHexFixture(QWidget &container, QWidget *view)
{
    if (!view) return false;
    view->resize(1460, 790);
    container.resize(view->size());
    container.show();
    view->show();
    container.activateWindow();
    return QTest::qWaitForWindowActive(&container);
}

QVector<Difference> expectedRegions(const QByteArray &mask)
{
    QVector<Difference> result;
    for (int offset = 0; offset < mask.size(); ++offset) {
        if (mask.at(offset) != '1') continue;
        if (!result.isEmpty() && result.last().offset + result.last().length == offset)
            ++result.last().length;
        else result.append({offset, 1});
    }
    return result;
}
}

class SpecialHexTests : public QObject {
    Q_OBJECT
private slots:
    void unloadedComparison()
    {
        Comparison comparison;
        QVERIFY(!comparison.isLoaded());
        QCOMPARE(comparison.extent(), qint64(0));
        QCOMPARE(comparison.bitmapBytes(), qint64(0));
        QCOMPARE(comparison.differentBytes(), qint64(0));
        QCOMPARE(comparison.differenceRegions(), qint64(0));
        QVERIFY(comparison.path(true).isEmpty());
        QVERIFY(!comparison.differs(0));
        QVERIFY(!comparison.firstDifference().isValid());
        QVERIFY(!comparison.lastDifference().isValid());
        QVERIFY(!comparison.nextDifference(-1).isValid());
        QVERIFY(!comparison.previousDifference(0).isValid());
        QString error;
        QVERIFY(comparison.read(true, 0, 0, &error).isEmpty());
        QVERIFY(!error.isEmpty());
    }

    void preservesEveryByteValue()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QByteArray allBytes(256, '\0');
        for (int i = 0; i < allBytes.size(); ++i) allBytes[i] = char(i);
        const QString left = directory.filePath("all-values.bin");
        const QString right = directory.filePath("identical.bin");
        writeFile(left, allBytes);
        writeFile(right, allBytes);
        Comparison comparison;
        QString error = QStringLiteral("stale error");
        QVERIFY2(comparison.load(left, right, &error), qPrintable(error));
        QVERIFY(error.isEmpty());
        QCOMPARE(comparison.read(true, 0, 256, &error), allBytes);
        QCOMPARE(comparison.read(false, 0, 256, &error), allBytes);
        QCOMPARE(comparison.read(true, 127, 3, &error), allBytes.mid(127, 3));
        QCOMPARE(comparison.size(true), qint64(256));
        QCOMPARE(comparison.bitmapBytes(), qint64(32));
        QCOMPARE(comparison.differentBytes(), qint64(0));
        QCOMPARE(comparison.differenceRegions(), qint64(0));
        QVERIFY(!comparison.firstDifference().isValid());
        QCOMPARE(comparison.path(true), QFileInfo(left).absoluteFilePath());
        QFile source(left);
        QVERIFY(source.open(QIODevice::ReadOnly));
        QCOMPARE(source.readAll(), allBytes);
    }

    void absoluteOffsetDifferences_data()
    {
        QTest::addColumn<QByteArray>("left");
        QTest::addColumn<QByteArray>("right");
        QTest::addColumn<QByteArray>("mask");
        QTest::newRow("both-empty") << QByteArray() << QByteArray() << QByteArray();
        QTest::newRow("left-empty") << QByteArray() << QByteArray("abc") << QByteArray("111");
        QTest::newRow("right-empty") << QByteArray("abc") << QByteArray() << QByteArray("111");
        QTest::newRow("equal") << QByteArray("abcdefghi") << QByteArray("abcdefghi") << QByteArray("000000000");
        QTest::newRow("first-byte") << QByteArray("abcdefghi") << QByteArray("Abcdefghi") << QByteArray("100000000");
        QTest::newRow("last-byte") << QByteArray("abcdefghi") << QByteArray("abcdefghI") << QByteArray("000000001");
        QTest::newRow("both-ends") << QByteArray("abcdefghi") << QByteArray("AbcdefghI") << QByteArray("100000001");
        QTest::newRow("all-different") << QByteArray("abcdefghi") << QByteArray("ABCDEFGHI") << QByteArray("111111111");
        QTest::newRow("contiguous") << QByteArray("abcdefghi") << QByteArray("abCDEFghi") << QByteArray("001111000");
        QTest::newRow("alternating") << QByteArray("abcdefghi") << QByteArray("AbCdEfGhI") << QByteArray("101010101");
        QTest::newRow("insert-absolute-offset") << QByteArray("abcdef") << QByteArray("abXcdef") << QByteArray("0011111");
        QTest::newRow("delete-absolute-offset") << QByteArray("abcdef") << QByteArray("abdef") << QByteArray("001111");
        QTest::newRow("longer-left") << QByteArray("abcdefghi") << QByteArray("abc") << QByteArray("000111111");
        QTest::newRow("longer-right") << QByteArray("abc") << QByteArray("abcdefghi") << QByteArray("000111111");
        QTest::newRow("partial-bitmap-byte") << QByteArray("abc") << QByteArray("ABC") << QByteArray("111");
        QTest::newRow("embedded-null") << QByteArray("a\0b\0", 4) << QByteArray("a\1b\0", 4) << QByteArray("0100");
    }

    void absoluteOffsetDifferences()
    {
        QFETCH(QByteArray, left);
        QFETCH(QByteArray, right);
        QFETCH(QByteArray, mask);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        writeFile(directory.filePath("left.bin"), left);
        writeFile(directory.filePath("right.bin"), right);
        Comparison comparison;
        QString error;
        QVERIFY2(comparison.load(directory.filePath("left.bin"), directory.filePath("right.bin"), &error), qPrintable(error));
        QCOMPARE(comparison.size(true), qint64(left.size()));
        QCOMPARE(comparison.size(false), qint64(right.size()));
        QCOMPARE(comparison.extent(), qint64(mask.size()));
        QCOMPARE(comparison.differentBytes(), qint64(mask.count('1')));
        const auto regions = expectedRegions(mask);
        QCOMPARE(comparison.differenceRegions(), qint64(regions.size()));
        for (int i = 0; i < mask.size(); ++i) {
            QCOMPARE(comparison.differs(i), mask.at(i) == '1');
            const Difference actual = comparison.differenceAt(i);
            const auto expected = std::find_if(regions.cbegin(), regions.cend(), [i](Difference region) {
                return i >= region.offset && i < region.offset + region.length;
            });
            QCOMPARE(actual.isValid(), expected != regions.cend());
            if (actual.isValid()) {
                QCOMPARE(actual.offset, expected->offset);
                QCOMPARE(actual.length, expected->length);
            }
        }
        Difference cursor = comparison.firstDifference();
        for (const Difference &region : regions) {
            QCOMPARE(cursor.offset, region.offset);
            QCOMPARE(cursor.length, region.length);
            cursor = comparison.nextDifference(cursor.offset);
        }
        QVERIFY(!cursor.isValid());
        cursor = comparison.lastDifference();
        for (int i = regions.size() - 1; i >= 0; --i) {
            QCOMPARE(cursor.offset, regions.at(i).offset);
            QCOMPARE(cursor.length, regions.at(i).length);
            cursor = comparison.previousDifference(cursor.offset);
        }
        QVERIFY(!cursor.isValid());
        QVERIFY(!comparison.differs(-1));
        QVERIFY(!comparison.differs(mask.size()));
        QCOMPARE(comparison.read(true, 0, 1024), left);
        QCOMPARE(comparison.read(false, 0, 1024), right);
    }

    void randomizedNavigationMatchesByteOracle()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QRandomGenerator random(0x584548U);
        // Vary the final bitmap byte and seek from both equal bytes and inside blocks.
        for (int trial = 0; trial < 48; ++trial) {
            const int length = trial * 11 + 1;
            QByteArray left(length, '\0'), right(length + trial % 7, '\0');
            for (int i = 0; i < length; ++i) left[i] = right[i] = char(random.generate());
            for (int i = 0; i < right.size(); ++i)
                if (random.bounded(4) == 0) right[i] = char(uchar(right.at(i)) ^ 0xff);
            QByteArray mask(right.size(), '0');
            for (int i = 0; i < mask.size(); ++i)
                if (i >= left.size() || left.at(i) != right.at(i)) mask[i] = '1';
            const auto regions = expectedRegions(mask);
            writeFile(directory.filePath("left.bin"), left);
            writeFile(directory.filePath("right.bin"), right);
            Comparison comparison;
            QVERIFY(comparison.load(directory.filePath("left.bin"), directory.filePath("right.bin")));
            QCOMPARE(comparison.differentBytes(), qint64(mask.count('1')));
            QCOMPARE(comparison.differenceRegions(), qint64(regions.size()));
            for (int offset = -1; offset <= mask.size(); ++offset) {
                Difference expectedNext, expectedPrevious;
                for (const auto &region : regions) {
                    if (region.offset > offset) { expectedNext = region; break; }
                }
                for (const auto &region : regions)
                    if (region.offset + region.length <= offset) expectedPrevious = region;
                const Difference next = comparison.nextDifference(offset);
                const Difference previous = comparison.previousDifference(offset);
                QCOMPARE(next.offset, expectedNext.offset);
                QCOMPARE(next.length, expectedNext.length);
                QCOMPARE(previous.offset, expectedPrevious.offset);
                QCOMPARE(previous.length, expectedPrevious.length);
            }
        }
    }

    void continuousDifferenceAcrossScanBoundary()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const int boundary = Comparison::MaximumReadBytes;
        QByteArray left(boundary + 64, 'a'), right = left;
        right[0] = 'b';
        for (int offset = boundary - 9; offset < boundary + 11; ++offset) right[offset] = 'b';
        right[right.size() - 2] = right[right.size() - 1] = 'b';
        writeFile(directory.filePath("left.bin"), left);
        writeFile(directory.filePath("right.bin"), right);
        Comparison comparison;
        QVERIFY(comparison.load(directory.filePath("left.bin"), directory.filePath("right.bin")));
        QCOMPARE(comparison.differentBytes(), qint64(23));
        QCOMPARE(comparison.differenceRegions(), qint64(3));
        const Difference middle = comparison.nextDifference(0);
        QCOMPARE(middle.offset, qint64(boundary - 9));
        QCOMPARE(middle.length, qint64(20));
        QCOMPARE(comparison.differenceAt(boundary + 7).offset, middle.offset);
        QCOMPARE(comparison.previousDifference(left.size() - 1).offset, middle.offset);
        QCOMPARE(comparison.read(false, boundary - 9, 20), QByteArray(20, 'b'));
    }

    void navigationDoesNotWrapAtIntegerLimits()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        writeFile(directory.filePath("left.bin"), "abcde");
        writeFile(directory.filePath("right.bin"), "AbcdE");
        Comparison comparison;
        QVERIFY(comparison.load(directory.filePath("left.bin"), directory.filePath("right.bin")));
        QVERIFY(!comparison.nextDifference(4).isValid());
        QVERIFY(!comparison.nextDifference(5).isValid());
        QVERIFY(!comparison.previousDifference(0).isValid());
        QVERIFY(!comparison.previousDifference(-1).isValid());
        QVERIFY(!comparison.nextDifference(std::numeric_limits<qint64>::max()).isValid());
        QVERIFY(!comparison.previousDifference(std::numeric_limits<qint64>::min()).isValid());
    }

    void pageRequestsAreBounded()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        writeFile(directory.filePath("left.bin"), "abcd");
        writeFile(directory.filePath("right.bin"), "ab");
        Comparison comparison;
        QVERIFY(comparison.load(directory.filePath("left.bin"), directory.filePath("right.bin")));
        QString error = QStringLiteral("stale error");
        QCOMPARE(comparison.read(true, 2, 100, &error), QByteArray("cd"));
        QVERIFY(error.isEmpty());
        QVERIFY(comparison.read(true, 4, 100, &error).isEmpty());
        QVERIFY(error.isEmpty());
        QVERIFY(comparison.read(true, 0, 0, &error).isEmpty());
        QVERIFY(error.isEmpty());
        QVERIFY(comparison.read(true, -1, 1, &error).isEmpty());
        QVERIFY(!error.isEmpty());
        QVERIFY(comparison.read(false, 3, 1, &error).isEmpty());
        QVERIFY(!error.isEmpty());
        QVERIFY(comparison.read(true, 0, -1, &error).isEmpty());
        QVERIFY(!error.isEmpty());
        QVERIFY(comparison.read(true, 0, Comparison::MaximumReadBytes + 1, &error).isEmpty());
        QVERIFY(!error.isEmpty());
        QCOMPARE(comparison.read(false, 0, 2, &error), QByteArray("ab"));
        QVERIFY(error.isEmpty());
    }

    void hundredMiBRemainsNavigable()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const qint64 bytes = 100LL * 1024 * 1024;
        const QString left = directory.filePath("left-100MiB.bin");
        const QString right = directory.filePath("right-100MiB.bin");
        createSparseFile(left, bytes);
        createSparseFile(right, bytes);
        for (qint64 offset : {qint64(0), bytes / 2, bytes - 1}) patchByte(right, offset, char(0xff));
        LqCompare::HexCompareSession session(left, right);
        const Comparison &comparison = session.comparison();
        QElapsedTimer timer;
        timer.start();
        QString error;
        QVERIFY2(session.open(&error), qPrintable(error));
        const qint64 loadMilliseconds = timer.elapsed();
        QCOMPARE(comparison.extent(), bytes);
        QCOMPARE(comparison.bitmapBytes(), bytes / 8);
        QVERIFY(comparison.bitmapBytes() <= 125LL * 1024 * 1024 / 10);
        QCOMPARE(comparison.differenceRegions(), qint64(3));
        QCOMPARE(comparison.differentBytes(), qint64(3));
        timer.restart();
        QCOMPARE(comparison.firstDifference().offset, qint64(0));
        QCOMPARE(comparison.nextDifference(0).offset, bytes / 2);
        QCOMPARE(comparison.nextDifference(bytes / 2).offset, bytes - 1);
        QCOMPARE(comparison.previousDifference(bytes - 1).offset, bytes / 2);
        QCOMPARE(comparison.previousDifference(bytes / 2).offset, qint64(0));
        QCOMPARE(comparison.lastDifference().offset, bytes - 1);
        const qint64 navigationMilliseconds = timer.elapsed();
        QVERIFY2(navigationMilliseconds < 5000, "Sparse 100 MiB navigation exceeded five seconds.");
        QByteArray expected(16, '\0');
        expected[8] = char(0xff);
        QCOMPARE(comparison.read(false, bytes / 2 - 8, expected.size(), &error), expected);
        QCOMPARE(comparison.read(true, bytes - Comparison::MaximumReadBytes, Comparison::MaximumReadBytes, &error), QByteArray(Comparison::MaximumReadBytes, '\0'));
        QVERIFY(comparison.read(true, 0, Comparison::MaximumReadBytes + 1, &error).isEmpty());
        QVERIFY(!error.isEmpty());
        QWidget container;
        QWidget *view = session.createWidget(&container);
        QVERIFY(view);
        view->resize(1460, 790);
        container.resize(view->size());
        container.show();
        view->show();
        QVERIFY(session.jumpToOffset(bytes - 1));
        QCoreApplication::processEvents();
        auto *paneLeft = view->findChild<QAbstractScrollArea *>(QStringLiteral("hexLeftPane"));
        auto *paneRight = view->findChild<QAbstractScrollArea *>(QStringLiteral("hexRightPane"));
        QVERIFY(paneLeft && paneRight);
        QCOMPARE(session.currentOffset(), bytes - 1);
        QVERIFY(paneLeft->verticalScrollBar()->value() > 6000000);
        QCOMPARE(paneRight->verticalScrollBar()->value(), paneLeft->verticalScrollBar()->value());
        QVERIFY(!view->grab().isNull());
        qInfo("100 MiB comparison: load %lld ms; four sparse navigation traversals %lld ms; bitmap %lld bytes",
              static_cast<long long>(loadMilliseconds), static_cast<long long>(navigationMilliseconds),
              static_cast<long long>(comparison.bitmapBytes()));
    }

    void oversizedSparseFileRejected()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString huge = directory.filePath("513MiB.bin");
        const QString small = directory.filePath("small.bin");
        createSparseFile(huge, 513LL * 1024 * 1024);
        writeFile(small, "abc");
        Comparison comparison;
        QString error;
        QVERIFY(!comparison.load(huge, small, &error));
        QVERIFY(error.contains(QStringLiteral("512 MiB")));
        QVERIFY(!comparison.isLoaded());
        QCOMPARE(comparison.bitmapBytes(), qint64(0));
        QVERIFY(!comparison.load(small, huge, &error));
        QVERIFY(error.contains(QStringLiteral("512 MiB")));
        QVERIFY(!comparison.isLoaded());
    }

    void snapshotsSurviveSourceChanges()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString left = directory.filePath("left.bin"), right = directory.filePath("right.bin");
        writeFile(left, "left\n");
        writeFile(right, "right\n");
        Comparison comparison;
        QVERIFY(comparison.load(left, right));
        const qint64 differences = comparison.differentBytes();
        writeFile(left, "12345"); // Same-size overwrite must not leak into the snapshot.
        QVERIFY(QFile::remove(right));
        QCOMPARE(comparison.read(true, 0, 100), QByteArray("left\n"));
        QCOMPARE(comparison.read(false, 0, 100), QByteArray("right\n"));
        writeFile(left, "");
        QCOMPARE(comparison.size(true), qint64(5));
        QCOMPARE(comparison.size(false), qint64(6));
        QCOMPARE(comparison.read(true, 0, 100), QByteArray("left\n"));
        QCOMPARE(comparison.differentBytes(), differences);
    }

    void failedLoadPreservesPreviousSnapshot()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString left = directory.filePath("left.bin"), right = directory.filePath("right.bin");
        writeFile(left, "abc");
        writeFile(right, "aBc");
        Comparison comparison;
        QVERIFY(comparison.load(left, right));
        const QString previousPath = comparison.path(true);
        writeFile(left, "replacement");
        QString error;
        const QString missing = directory.filePath("missing.bin");
        const QVector<QPair<QString, QString>> invalid = {
            {left, missing}, {missing, right}, {QString(), right}, {left, directory.path()}
        };
        for (const auto &paths : invalid) {
            QVERIFY(!comparison.load(paths.first, paths.second, &error));
            QVERIFY(!error.isEmpty());
            QVERIFY(comparison.isLoaded());
            QCOMPARE(comparison.path(true), previousPath);
            QCOMPARE(comparison.read(true, 0, 100), QByteArray("abc"));
            QCOMPARE(comparison.read(false, 0, 100), QByteArray("aBc"));
            QCOMPARE(comparison.firstDifference().offset, qint64(1));
            QCOMPARE(comparison.differentBytes(), qint64(1));
        }
    }

    void parseOffset_data()
    {
        QTest::addColumn<QString>("text");
        QTest::addColumn<bool>("valid");
        QTest::addColumn<qint64>("expected");
        QTest::newRow("zero") << QStringLiteral("0") << true << qint64(0);
        QTest::newRow("decimal") << QStringLiteral("12345") << true << qint64(12345);
        QTest::newRow("decimal-leading-zero") << QStringLiteral("010") << true << qint64(10);
        QTest::newRow("hex") << QStringLiteral("0xFf") << true << qint64(255);
        QTest::newRow("hex-uppercase-prefix") << QStringLiteral("0X10") << true << qint64(16);
        QTest::newRow("trimmed") << QStringLiteral("  0x20 \t") << true << qint64(32);
        QTest::newRow("decimal-max") << QStringLiteral("9223372036854775807") << true << std::numeric_limits<qint64>::max();
        QTest::newRow("hex-max") << QStringLiteral("0x7fffffffffffffff") << true << std::numeric_limits<qint64>::max();
        for (const char *bad : {"", " ", "-1", "+1", "0x-1", "0x", "1.0", "0xgg", "1 0", "FF", "9223372036854775808", "0x8000000000000000", "18446744073709551616"})
            QTest::newRow(bad[0] ? bad : "empty") << QString::fromLatin1(bad) << false << qint64(-47);
        QTest::newRow("unicode-digits") << QString::fromUtf8("１２") << false << qint64(-47);
    }

    void parseOffset()
    {
        QFETCH(QString, text);
        QFETCH(bool, valid);
        QFETCH(qint64, expected);
        qint64 result = -47;
        QString error = QStringLiteral("stale error");
        QCOMPARE(Comparison::parseOffset(text, &result, &error), valid);
        QCOMPARE(result, expected);
        QCOMPARE(error.isEmpty(), valid);
    }

    void parseOffsetRejectsNullOutput()
    {
        QString error;
        QVERIFY(!Comparison::parseOffset(QStringLiteral("42"), nullptr, &error));
        QVERIFY(!error.isEmpty());
    }

    void sessionIsStrictlyReadOnly()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString left = directory.filePath("left.bin"), right = directory.filePath("right.bin");
        writeFile(left, "abc");
        writeFile(right, "aBc");
        LqCompare::HexCompareSession session(left, right);
        QCOMPARE(session.typeId(), QStringLiteral("hex"));
        QVERIFY(!session.canSave());
        QString error;
        QVERIFY2(session.open(&error), qPrintable(error));
        QCOMPARE(session.state(), LqCompare::CompareSession::State::Open);
        QVERIFY(!session.isDirty());
        QVERIFY(!session.canSave());
        QVERIFY(!session.save(&error));
        QVERIFY(!error.isEmpty());
        // Even the public base-class dirty flag cannot enable byte writes.
        session.setDirty(true);
        QVERIFY(!session.canSave());
        QVERIFY(!session.save(&error));
        session.setDirty(false);
        QFile source(left);
        QVERIFY(source.open(QIODevice::ReadOnly));
        QCOMPARE(source.readAll(), QByteArray("abc"));
        QVERIFY(session.statusText().contains(QStringLiteral("Read-only")));
        session.close();
        QVERIFY(!session.comparison().isLoaded());
        QVERIFY(!session.jumpToOffset(qint64(0), &error));
        QVERIFY(!session.setPaths(left, right, &error));
        QVERIFY(!session.open(&error));
    }

    void sessionFailedReplacementKeepsPathsDataAndPosition()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString left = directory.filePath("left.bin"), right = directory.filePath("right.bin");
        writeFile(left, "abcdef");
        writeFile(right, "aBcdeF");
        LqCompare::HexCompareSession session(left, right);
        QVERIFY(session.open());
        QVERIFY(session.jumpToOffset(qint64(4)));
        const QString title = session.title();
        QSignalSpy changed(&session, &LqCompare::HexCompareSession::comparisonChanged);
        QSignalSpy pathsChanged(&session, &LqCompare::HexCompareSession::pathsChanged);
        QString error;
        writeFile(left, "replacement");
        QVERIFY(!session.setPaths(left, directory.filePath("missing.bin"), &error));
        QVERIFY(!error.isEmpty());
        QCOMPARE(session.state(), LqCompare::CompareSession::State::Open);
        QCOMPARE(session.leftPath(), left);
        QCOMPARE(session.rightPath(), right);
        QCOMPARE(session.title(), title);
        QCOMPARE(session.currentOffset(), qint64(4));
        QCOMPARE(session.comparison().read(true, 0, 100), QByteArray("abcdef"));
        QCOMPARE(session.comparison().read(false, 0, 100), QByteArray("aBcdeF"));
        QCOMPARE(changed.count(), 0);
        QCOMPARE(pathsChanged.count(), 0);
        QVERIFY(QFile::remove(right));
        QVERIFY(!session.reload(&error));
        QCOMPARE(session.currentOffset(), qint64(4));
        QCOMPARE(session.comparison().read(true, 0, 100), QByteArray("abcdef"));
        writeFile(right, "replacement");
        QVERIFY2(session.setPaths(left, right, &error), qPrintable(error));
        QVERIFY(error.isEmpty());
        QCOMPARE(session.currentOffset(), qint64(0));
        QCOMPARE(session.comparison().read(true, 0, 100), QByteArray("replacement"));
        QCOMPARE(session.comparison().differentBytes(), qint64(0));
        QCOMPARE(changed.count(), 1);
        QCOMPARE(pathsChanged.count(), 1);
    }

    void successfulHexReloadPreservesOrClampsOffset()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto left = directory.filePath(QStringLiteral("left.bin"));
        const auto right = directory.filePath(QStringLiteral("right.bin"));
        writeFile(left, "abcdef");
        writeFile(right, "ABCDEF");
        LqCompare::HexCompareSession session(left, right);
        QVERIFY(session.open());
        QVERIFY(session.jumpToOffset(qint64(4)));
        writeFile(left, "abcdeg");
        QVERIFY(session.reload());
        QCOMPARE(session.currentOffset(), qint64(4));
        QCOMPARE(session.comparison().read(true, 0, 6), QByteArray("abcdeg"));

        writeFile(left, "ab");
        writeFile(right, "ABC");
        QVERIFY(session.reload());
        QCOMPARE(session.currentOffset(), qint64(2));
        QCOMPARE(session.comparison().extent(), qint64(3));
        QVERIFY(session.setPaths(left, right));
        QCOMPARE(session.currentOffset(), qint64(0));
    }

    void hexViewReloadPreservesDraftPathsUntilCompare()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto left = directory.filePath(QStringLiteral("left.bin"));
        const auto right = directory.filePath(QStringLiteral("right.bin"));
        const auto draft = directory.filePath(QStringLiteral("draft.bin"));
        const auto missing = directory.filePath(QStringLiteral("missing.bin"));
        writeFile(left, "abcdef");
        writeFile(right, "ABCDEF");
        writeFile(draft, "UVWXYZ");
        LqCompare::HexCompareSession session(left, right);
        QVERIFY(session.open());
        QWidget container;
        QWidget *view = session.createWidget(&container);
        QVERIFY(view);
        auto *leftPath = view->findChild<QLineEdit *>(QStringLiteral("hexLeftPath"));
        auto *rightPath = view->findChild<QLineEdit *>(QStringLiteral("hexRightPath"));
        auto *compare = view->findChild<QPushButton *>(QStringLiteral("hexCompareButton"));
        auto *error = view->findChild<QLabel *>(QStringLiteral("hexError"));
        QVERIFY(leftPath && rightPath && compare && error);

        QVERIFY(session.jumpToOffset(qint64(4)));
        rightPath->setText(draft);
        writeFile(right, "ABCXEF");
        QVERIFY(session.reload());
        QCOMPARE(session.rightPath(), right);
        QCOMPARE(session.comparison().read(false, 0, 6), QByteArray("ABCXEF"));
        QCOMPARE(session.currentOffset(), qint64(4));
        QCOMPARE(rightPath->text(), draft);

        leftPath->setText(missing);
        compare->click();
        QVERIFY(!error->text().isEmpty());
        QCOMPARE(leftPath->text(), missing);
        QCOMPARE(rightPath->text(), draft);
        QCOMPARE(session.rightPath(), right);
        QCOMPARE(session.currentOffset(), qint64(4));

        leftPath->setText(directory.filePath(QStringLiteral("./left.bin")));
        compare->click();
        QVERIFY(error->text().isEmpty());
        QCOMPARE(leftPath->text(), left);
        QCOMPARE(rightPath->text(), draft);
        QCOMPARE(session.rightPath(), draft);
        QCOMPARE(session.comparison().read(false, 0, 6), QByteArray("UVWXYZ"));
        QCOMPARE(session.currentOffset(), qint64(0));

        rightPath->setText(right);
        QVERIFY(session.setPaths(draft, draft));
        QCOMPARE(leftPath->text(), draft);
        QCOMPARE(rightPath->text(), right);
    }

    void sessionOffsetBoundariesAndDifferenceNavigation()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        writeFile(directory.filePath("left.bin"), "abcdefghij");
        writeFile(directory.filePath("right.bin"), "aBCdefGhIJ");
        LqCompare::HexCompareSession session(directory.filePath("left.bin"), directory.filePath("right.bin"));
        QVERIFY(session.open());
        QString error;
        QVERIFY(session.jumpToOffset(QStringLiteral("0x4"), &error));
        QCOMPARE(session.currentOffset(), qint64(4));
        QSignalSpy offsets(&session, &LqCompare::HexCompareSession::currentOffsetChanged);
        for (qint64 invalid : {qint64(-1), qint64(10), std::numeric_limits<qint64>::max()}) {
            QVERIFY(!session.jumpToOffset(invalid, &error));
            QVERIFY(!error.isEmpty());
            QCOMPARE(session.currentOffset(), qint64(4));
        }
        QVERIFY(!session.jumpToOffset(QStringLiteral("-1"), &error));
        QCOMPARE(session.currentOffset(), qint64(4));
        QCOMPARE(offsets.count(), 0);
        session.firstDifference(); QCOMPARE(session.currentOffset(), qint64(1));
        session.previousDifference(); QCOMPARE(session.currentOffset(), qint64(1));
        session.nextDifference(); QCOMPARE(session.currentOffset(), qint64(6));
        session.nextDifference(); QCOMPARE(session.currentOffset(), qint64(8));
        session.nextDifference(); QCOMPARE(session.currentOffset(), qint64(8));
        session.previousDifference(); QCOMPARE(session.currentOffset(), qint64(6));
        session.lastDifference(); QCOMPARE(session.currentOffset(), qint64(8));
        session.lastByte(); QCOMPARE(session.currentOffset(), qint64(9));
        session.nextByte(); QCOMPARE(session.currentOffset(), qint64(9));
        session.firstByte(); QCOMPARE(session.currentOffset(), qint64(0));
        session.previousByte(); QCOMPARE(session.currentOffset(), qint64(0));
        session.nextByte(); QCOMPARE(session.currentOffset(), qint64(1));
        QVERIFY(session.jumpToOffset(QStringLiteral("7"), &error));
        QCOMPARE(session.currentOffset(), qint64(7));
        QVERIFY(error.isEmpty());
        QVERIFY(session.statusText().contains(QStringLiteral("0x7 (7)")));
    }

    void emptySessionCanChooseFilesLater()
    {
        LqCompare::HexCompareSession session;
        QVERIFY(session.open());
        QCOMPARE(session.state(), LqCompare::CompareSession::State::Open);
        QVERIFY(!session.comparison().isLoaded());
        QString error;
        QVERIFY(!session.jumpToOffset(qint64(0), &error));
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        writeFile(directory.filePath("empty-left.bin"), {});
        writeFile(directory.filePath("empty-right.bin"), {});
        QVERIFY(session.setPaths(directory.filePath("empty-left.bin"), directory.filePath("empty-right.bin"), &error));
        QVERIFY(session.comparison().isLoaded());
        QVERIFY(!session.jumpToOffset(qint64(0), &error));
        session.firstDifference();
        session.lastDifference();
        session.firstByte();
        session.lastByte();
        QCOMPARE(session.currentOffset(), qint64(0));
    }

    void widgetNavigationSettingsAndRendering()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QByteArray left(2048, '\0');
        for (int i = 0; i < left.size(); ++i) left[i] = char(i);
        QByteArray right = left;
        for (int i = 18; i < 24; ++i) right[i] = char(0xff);
        right.replace(64, 8, QByteArray("LQ HEX!!"));
        right.append("tail");
        writeFile(directory.filePath("reference.bin"), left);
        writeFile(directory.filePath("modified.bin"), right);
        LqCompare::HexCompareSession session(directory.filePath("reference.bin"), directory.filePath("modified.bin"));
        QVERIFY(session.open());
        QWidget container;
        QWidget *view = session.createWidget(&container);
        QVERIFY(view);
        QVERIFY(session.createWidget(&container) == view);
        auto *paneLeft = view->findChild<QAbstractScrollArea *>(QStringLiteral("hexLeftPane"));
        auto *paneRight = view->findChild<QAbstractScrollArea *>(QStringLiteral("hexRightPane"));
        auto *rowWidth = view->findChild<QComboBox *>(QStringLiteral("hexBytesPerRow"));
        auto *offset = view->findChild<QLineEdit *>(QStringLiteral("hexOffsetInput"));
        auto *address = view->findChild<QLabel *>(QStringLiteral("hexAddress"));
        auto *error = view->findChild<QLabel *>(QStringLiteral("hexError"));
        QVERIFY(paneLeft && paneRight && rowWidth && offset && address && error);
        view->resize(1460, 790);
        container.resize(view->size());
        container.show();
        view->show();
        QCoreApplication::processEvents();
        QTest::keyClick(paneLeft, Qt::Key_Right);
        QCOMPARE(session.currentOffset(), qint64(1));
        QTest::keyClick(paneLeft, Qt::Key_Down);
        QCOMPARE(session.currentOffset(), qint64(17));
        QTest::keyClick(paneRight, Qt::Key_End);
        QCOMPARE(session.currentOffset(), qint64(31));
        offset->setText(QStringLiteral("0x30"));
        QTest::keyClick(offset, Qt::Key_Return);
        QCOMPARE(session.currentOffset(), qint64(48));
        QCOMPARE(address->text(), QStringLiteral("0x30 = 48 bytes"));
        offset->setText(QStringLiteral("99999999"));
        QTest::keyClick(offset, Qt::Key_Return);
        QCOMPARE(session.currentOffset(), qint64(48));
        QVERIFY(error->isVisible());
        QVERIFY(!error->text().isEmpty());
        for (int width : {8, 16, 32, 64}) {
            rowWidth->setCurrentIndex(rowWidth->findData(width));
            QCOMPARE(session.bytesPerRow(), width);
            QCOMPARE(session.sessionSettings()->value(QStringLiteral("hex.bytesPerRow")).toInt(), width);
        }
        session.setBytesPerRow(7);
        QCOMPARE(session.bytesPerRow(), 64);
        view->resize(1000, 790);
        container.resize(view->size());
        QCoreApplication::processEvents();
        QVERIFY(session.jumpToOffset(qint64(63)));
        QVERIFY(paneLeft->horizontalScrollBar()->value() > 0);
        QVERIFY(paneRight->horizontalScrollBar()->value() > 0);
        view->resize(1460, 790);
        container.resize(view->size());
        session.sessionSettings()->setValue(QStringLiteral("hex.bytesPerRow"), 16);
        QCOMPARE(session.bytesPerRow(), 16);
        QCOMPARE(rowWidth->currentData().toInt(), 16);
        QVERIFY(paneLeft->verticalScrollBar()->maximum() > 0);
        paneLeft->verticalScrollBar()->setValue(20);
        QCOMPARE(paneRight->verticalScrollBar()->value(), 20);
        paneRight->verticalScrollBar()->setValue(5);
        QCOMPARE(paneLeft->verticalScrollBar()->value(), 5);
        session.lastByte();
        QVERIFY(paneLeft->verticalScrollBar()->value() > 5);
        QCOMPARE(paneRight->verticalScrollBar()->value(), paneLeft->verticalScrollBar()->value());
        offset->setText(QStringLiteral("0x12"));
        QTest::keyClick(offset, Qt::Key_Return);
        QVERIFY(!error->isVisible());
        QCOMPARE(session.currentOffset(), qint64(18));
        // Capture the complete offset/hex/ASCII columns for visual review.
        view->resize(1760, 850);
        container.resize(view->size());
        paneLeft->verticalScrollBar()->setValue(0);
        paneLeft->horizontalScrollBar()->setValue(0);
        paneRight->horizontalScrollBar()->setValue(0);
        QCoreApplication::processEvents();
        const QPixmap rendered = view->grab();
        QVERIFY(!rendered.isNull());
        const QString screenshot = qEnvironmentVariable("LQCOMPARE_HEX_SCREENSHOT",
            QDir(QDir::tempPath()).filePath(QStringLiteral("lqcompare-special-hex.png")));
        QVERIFY2(rendered.save(screenshot), qPrintable(screenshot));
        qInfo("HEX screenshot: %s", qPrintable(screenshot));
        QVERIFY(!session.isDirty());
        QVERIFY(!session.canSave());
    }


    void copyCurrentDifferenceHex_data()
    {
        QTest::addColumn<bool>("copyLeft");
        QTest::newRow("explicit-left-from-right-pane") << true;
        QTest::newRow("explicit-right-from-left-pane") << false;
    }

    void copyCurrentDifferenceHex()
    {
        QFETCH(bool, copyLeft);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString leftPath = directory.filePath("left.bin"), rightPath = directory.filePath("right.bin");
        const QByteArray left = QByteArray::fromHex("1100ff8077223344");
        const QByteArray right = QByteArray::fromHex("11aa7f017722ee44");
        writeFile(leftPath, left);
        writeFile(rightPath, right);
        const QDateTime leftMtime = QFileInfo(leftPath).lastModified();
        const QDateTime rightMtime = QFileInfo(rightPath).lastModified();
        LqCompare::HexCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        QCOMPARE(session.comparison().differenceRegions(), qint64(2));
        QCOMPARE(session.comparison().differentBytes(), qint64(4));
        QWidget container;
        QWidget *view = session.createWidget(&container);
        QVERIFY(showNativeHexFixture(container, view));
        auto *copy = view->findChild<QPushButton *>(copyLeft ? "hexCopyLeftDifference" : "hexCopyRightDifference");
        auto *other = view->findChild<QPushButton *>(copyLeft ? "hexCopyRightDifference" : "hexCopyLeftDifference");
        auto *feedback = view->findChild<QLabel *>("hexCopyDifferenceStatus");
        auto *pane = view->findChild<QAbstractScrollArea *>(copyLeft ? "hexRightPane" : "hexLeftPane");
        QVERIFY2(copy && other && feedback && pane, "The actual side-specific hex difference copy controls are missing");
        QVERIFY(copy->isVisible() && other->isVisible());
        QVERIFY(copy->focusPolicy() & Qt::TabFocus);
        QVERIFY(!(copy->focusPolicy() & Qt::ClickFocus));

        // Click the middle byte in the opposite actual hex pane. The
        // explicit copy side must not silently follow search/pane side.
        const int cw = qMax(1, pane->fontMetrics().horizontalAdvance(QLatin1Char('0')));
        const int rh = pane->fontMetrics().height() + 6;
        const QPoint middle((11 + 2 * 3) * cw + cw - pane->horizontalScrollBar()->value(), rh / 2);
        QVERIFY(pane->viewport()->rect().contains(middle));
        QTest::mouseClick(pane->viewport(), Qt::LeftButton, Qt::NoModifier, middle);
        QCOMPARE(session.currentOffset(), qint64(2));
        QCOMPARE(session.searchLeftSide(), !copyLeft);
        QWidget *const paneFocus = QApplication::focusWidget();
        QVERIFY(paneFocus && (paneFocus == pane || pane->isAncestorOf(paneFocus)));
        QVERIFY(copy->isEnabled() && other->isEnabled());
        const QString summary = session.statusText();
        QSignalSpy comparisonChanges(&session, &LqCompare::HexCompareSession::comparisonChanged);
        QSignalSpy offsetChanges(&session, &LqCompare::HexCompareSession::currentOffsetChanged);
        QSignalSpy searchChanges(&session, &LqCompare::HexCompareSession::searchChanged);
        ScopedHexClipboard clipboard;
        clipboard.clipboard->setText(QStringLiteral("unchanged until explicit copy"));
        QTest::mouseClick(copy, Qt::LeftButton);
        QCOMPARE(clipboard.clipboard->text(), copyLeft ? QStringLiteral("00 FF 80") : QStringLiteral("AA 7F 01"));
        QCOMPARE(session.currentOffset(), qint64(2)); // whole run, not remainder or single byte
        QVERIFY(QApplication::focusWidget() == paneFocus);
        QCOMPARE(session.searchLeftSide(), !copyLeft);
        QCOMPARE(session.statusText(), summary);
        QCOMPARE(comparisonChanges.count(), 0);
        QCOMPARE(offsetChanges.count(), 0);
        QCOMPARE(searchChanges.count(), 0);
        QVERIFY2(feedback->text().contains(copyLeft ? QStringLiteral("left") : QStringLiteral("right"), Qt::CaseInsensitive)
            && feedback->text().contains(QStringLiteral("0x1"), Qt::CaseInsensitive)
            && feedback->text().contains(QStringLiteral("3 bytes"), Qt::CaseInsensitive), qPrintable(feedback->text()));

        // The normal pane difference keyboard navigation remains live, and
        // a keyboard-focused native copy control is still operable.
        QTest::keyClick(paneFocus, Qt::Key_F7);
        QTRY_COMPARE(session.currentOffset(), qint64(6));
        copy->setFocus(Qt::TabFocusReason);
        QVERIFY(copy->hasFocus());
        clipboard.clipboard->setText(QStringLiteral("before keyboard copy"));
        QTest::keyClick(copy, Qt::Key_Space);
        QCOMPARE(clipboard.clipboard->text(), copyLeft ? QStringLiteral("33") : QStringLiteral("EE"));
        QVERIFY(copy->hasFocus());
        QCOMPARE(session.currentOffset(), qint64(6));
        QCOMPARE(session.comparison().differenceRegions(), qint64(2));
        QCOMPARE(session.comparison().differentBytes(), qint64(4));
        QVERIFY(!session.isDirty() && !session.canSave());
        QCOMPARE(readBinaryFixture(leftPath), left);
        QCOMPARE(readBinaryFixture(rightPath), right);
        QCOMPARE(QFileInfo(leftPath).lastModified(), leftMtime);
        QCOMPARE(QFileInfo(rightPath).lastModified(), rightMtime);
    }

    void copyCurrentDifferenceHexBoundaries_data()
    {
        QTest::addColumn<int>("scenario");
        QTest::newRow("unloaded") << 0;
        QTest::newRow("both-empty") << 1;
        QTest::newRow("equal-current-byte") << 2;
        QTest::newRow("partial-left-at-eof") << 3;
        QTest::newRow("partial-right-at-eof") << 4;
        QTest::newRow("fully-missing-left") << 5;
        QTest::newRow("exact-one-MiB") << 6;
        QTest::newRow("one-MiB-plus-one") << 7;
    }

    void copyCurrentDifferenceHexBoundaries()
    {
        QFETCH(int, scenario);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString leftPath = directory.filePath("left.bin"), rightPath = directory.filePath("right.bin");
        QByteArray left, right;
        if (scenario == 2) left = right = QByteArray("same");
        if (scenario == 3 || scenario == 4) {
            left = QByteArray::fromHex("1100ff");
            right = QByteArray::fromHex("11aa7f1234");
            if (scenario == 4) std::swap(left, right);
        }
        if (scenario == 5) right = QByteArray::fromHex("00ff");
        if (scenario == 6 || scenario == 7) {
            const int length = Comparison::MaximumReadBytes + (scenario == 7 ? 1 : 0);
            left = QByteArray(length, '\0');
            right = QByteArray(length, char(0xff));
        }
        writeFile(leftPath, left);
        writeFile(rightPath, right);
        const QDateTime leftMtime = QFileInfo(leftPath).lastModified(), rightMtime = QFileInfo(rightPath).lastModified();
        LqCompare::HexCompareSession session(scenario == 0 ? QString() : leftPath,
                                             scenario == 0 ? QString() : rightPath);
        QVERIFY(session.open());
        QWidget container;
        QWidget *view = session.createWidget(&container);
        QVERIFY(showNativeHexFixture(container, view));
        auto *copyLeft = view->findChild<QPushButton *>("hexCopyLeftDifference");
        auto *copyRight = view->findChild<QPushButton *>("hexCopyRightDifference");
        auto *feedback = view->findChild<QLabel *>("hexCopyDifferenceStatus");
        auto *offset = view->findChild<QLineEdit *>("hexOffsetInput");
        QVERIFY2(copyLeft && copyRight && feedback && offset, "The actual side-specific hex difference copy controls are missing");
        auto *selected = scenario == 4 ? copyRight : copyLeft;
        if (scenario == 3 || scenario == 4) {
            offset->setText(QStringLiteral("2"));
            QTest::keyClick(offset, Qt::Key_Return);
            QCOMPARE(session.currentOffset(), qint64(2));
            const auto region = session.comparison().differenceAt(session.currentOffset());
            QCOMPARE(region.offset, qint64(1));
            QCOMPARE(region.length, qint64(4));
        }
        const auto beforeOffset = session.currentOffset();
        const auto beforeRegions = session.comparison().differenceRegions();
        const auto beforeBytes = session.comparison().differentBytes();
        const auto beforeSummary = session.statusText();
        ScopedHexClipboard clipboard;
        const QString sentinel = QStringLiteral("original clipboard must remain for rejected copy");
        clipboard.clipboard->setText(sentinel);
        if (scenario == 6) {
            QVERIFY(selected->isEnabled());
            QTest::mouseClick(selected, Qt::LeftButton);
            const QString expected = QString::fromLatin1(left.toHex(' ').toUpper());
            const QString actual = clipboard.clipboard->text();
            QCOMPARE(actual.size(), 3 * Comparison::MaximumReadBytes - 1);
            QVERIFY2(actual == expected, "The full allowed difference region must copy exact hex bytes");
        } else {
            QTest::mouseClick(selected, Qt::LeftButton);
            QCOMPARE(clipboard.clipboard->text(), sentinel);
            const QString explanation = feedback->text() + QLatin1Char(' ') + selected->toolTip();
            if (scenario <= 2) {
                QVERIFY2(!selected->isEnabled() || !feedback->text().isEmpty(), qPrintable(explanation));
                QVERIFY2(explanation.contains(QStringLiteral("difference"), Qt::CaseInsensitive)
                    || explanation.contains(QStringLiteral("empty"), Qt::CaseInsensitive)
                    || explanation.contains(QStringLiteral("open"), Qt::CaseInsensitive)
                    || explanation.contains(QStringLiteral("compare"), Qt::CaseInsensitive), qPrintable(explanation));
            } else if (scenario <= 5) {
                QVERIFY2(explanation.contains(QStringLiteral("EOF"), Qt::CaseInsensitive)
                    || explanation.contains(QStringLiteral("missing"), Qt::CaseInsensitive)
                    || explanation.contains(QStringLiteral("outside"), Qt::CaseInsensitive)
                    || explanation.contains(QStringLiteral("absent"), Qt::CaseInsensitive), qPrintable(explanation));
                // Only the long side contains the whole actual range. No
                // truncated prefix or synthetic padding is copied for the short side.
                auto *longer = scenario == 4 ? copyLeft : copyRight;
                QVERIFY(longer->isEnabled());
                QTest::mouseClick(longer, Qt::LeftButton);
                QCOMPARE(clipboard.clipboard->text(), scenario == 5 ? QStringLiteral("00 FF") : QStringLiteral("AA 7F 12 34"));
            } else {
                QVERIFY2(explanation.contains(QStringLiteral("1 MiB"), Qt::CaseInsensitive)
                    || explanation.contains(QStringLiteral("limit"), Qt::CaseInsensitive)
                    || explanation.contains(QStringLiteral("too large"), Qt::CaseInsensitive), qPrintable(explanation));
            }
        }
        QCOMPARE(session.currentOffset(), beforeOffset);
        QCOMPARE(session.comparison().differenceRegions(), beforeRegions);
        QCOMPARE(session.comparison().differentBytes(), beforeBytes);
        QCOMPARE(session.statusText(), beforeSummary);
        QVERIFY(!session.isDirty() && !session.canSave());
        QCOMPARE(readBinaryFixture(leftPath), left);
        QCOMPARE(readBinaryFixture(rightPath), right);
        QCOMPARE(QFileInfo(leftPath).lastModified(), leftMtime);
        QCOMPARE(QFileInfo(rightPath).lastModified(), rightMtime);
    }

    void copyCurrentDifferenceHexUsesLoadedSnapshot()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString leftPath = directory.filePath("left.bin"), rightPath = directory.filePath("right.bin");
        const QString missing = directory.filePath("missing.bin");
        const QByteArray oldLeft = QByteArray::fromHex("1100ff8077");
        const QByteArray changedLeft = QByteArray::fromHex("11abcd8077");
        const QByteArray right = QByteArray::fromHex("11aa7f0177");
        writeFile(leftPath, oldLeft);
        writeFile(rightPath, right);
        LqCompare::HexCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        QWidget container;
        QWidget *view = session.createWidget(&container);
        QVERIFY(showNativeHexFixture(container, view));
        auto *copy = view->findChild<QPushButton *>("hexCopyLeftDifference");
        auto *feedback = view->findChild<QLabel *>("hexCopyDifferenceStatus");
        auto *offset = view->findChild<QLineEdit *>("hexOffsetInput");
        auto *leftField = view->findChild<QLineEdit *>("hexLeftPath");
        auto *compare = view->findChild<QPushButton *>("hexCompareButton");
        auto *error = view->findChild<QLabel *>("hexError");
        QVERIFY2(copy && feedback && offset && leftField && compare && error, "The actual side-specific hex difference copy controls are missing");
        offset->setText(QStringLiteral("2"));
        QTest::keyClick(offset, Qt::Key_Return);
        QCOMPARE(session.currentOffset(), qint64(2));
        ScopedHexClipboard clipboard;
        const QString sentinel = QStringLiteral("no automatic copy on file change");
        const auto copyAndCheck = [&](const QString &expected) {
            QVERIFY(copy->isEnabled());
            clipboard.clipboard->setText(sentinel);
            QTest::mouseClick(copy, Qt::LeftButton);
            QCOMPARE(clipboard.clipboard->text(), expected);
            QCOMPARE(session.currentOffset(), qint64(2));
            QVERIFY(!session.isDirty() && !session.canSave());
        };
        copyAndCheck(QStringLiteral("00 FF 80"));
        if (QTest::currentTestFailed()) return;

        // A deliberate fixture writer changes the live source; the existing
        // review remains the loaded immutable snapshot until explicit reload.
        clipboard.clipboard->setText(sentinel);
        writeFile(leftPath, changedLeft);
        const QDateTime changedMtime = QFileInfo(leftPath).lastModified();
        QCOMPARE(clipboard.clipboard->text(), sentinel);
        copyAndCheck(QStringLiteral("00 FF 80"));
        if (QTest::currentTestFailed()) return;
        leftField->setText(missing);
        clipboard.clipboard->setText(sentinel);
        QTest::mouseClick(compare, Qt::LeftButton);
        QVERIFY(!error->text().isEmpty());
        QCOMPARE(session.leftPath(), leftPath);
        QCOMPARE(clipboard.clipboard->text(), sentinel);
        copyAndCheck(QStringLiteral("00 FF 80"));
        if (QTest::currentTestFailed()) return;

        leftField->setText(leftPath);
        clipboard.clipboard->setText(sentinel);
        QString reloadError;
        QVERIFY2(session.reload(&reloadError), qPrintable(reloadError));
        QCOMPARE(clipboard.clipboard->text(), sentinel);
        QCOMPARE(session.currentOffset(), qint64(2));
        copyAndCheck(QStringLiteral("AB CD 80"));
        if (QTest::currentTestFailed()) return;
        QCOMPARE(readBinaryFixture(leftPath), changedLeft);
        QCOMPARE(readBinaryFixture(rightPath), right);
        QCOMPARE(QFileInfo(leftPath).lastModified(), changedMtime);

        // A retained independent view of a closed session must not use
        // stale snapshot data, even after the actual copy button is clicked.
        clipboard.clipboard->setText(sentinel);
        session.close();
        QVERIFY(session.state() == LqCompare::CompareSession::State::Closed);
        QVERIFY(!session.comparison().isLoaded());
        QTest::mouseClick(copy, Qt::LeftButton);
        QCOMPARE(clipboard.clipboard->text(), sentinel);
        QVERIFY(!copy->isEnabled() || !feedback->text().isEmpty());
        QVERIFY(!session.canSave());
        QCOMPARE(readBinaryFixture(leftPath), changedLeft);
        QCOMPARE(readBinaryFixture(rightPath), right);
    }

    void viewSurvivesSessionDestruction()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        writeFile(directory.filePath("left.bin"), QByteArray(128, 'a'));
        writeFile(directory.filePath("right.bin"), QByteArray(128, 'b'));
        QWidget independentOwner;
        auto *session = new LqCompare::HexCompareSession(directory.filePath("left.bin"), directory.filePath("right.bin"));
        QVERIFY(session->open());
        QWidget *view = session->createWidget(&independentOwner);
        QVERIFY(view);
        delete view;
        QVERIFY(!session->widget());
        view = session->createWidget(&independentOwner);
        QVERIFY(view);
        view->resize(1460, 790);
        independentOwner.resize(view->size());
        independentOwner.show();
        view->show();
        QCoreApplication::processEvents();
        delete session;
        QVERIFY(!view->isEnabled());
        auto *width = view->findChild<QComboBox *>(QStringLiteral("hexBytesPerRow"));
        auto *offset = view->findChild<QLineEdit *>(QStringLiteral("hexOffsetInput"));
        auto *pane = view->findChild<QAbstractScrollArea *>(QStringLiteral("hexLeftPane"));
        QVERIFY(width && offset && pane);
        // Programmatic signals can still fire on disabled children; receivers
        // must not retain the deleted session through captured raw pointers.
        width->setCurrentIndex(width->findData(64));
        offset->setText(QStringLiteral("0x10"));
        QVERIFY(QMetaObject::invokeMethod(offset, "returnPressed", Qt::DirectConnection));
        view->resize(1200, 600);
        view->show();
        pane->viewport()->update();
        QCoreApplication::processEvents();
        QVERIFY(!view->grab().isNull());
        delete view;
        QCoreApplication::processEvents();
    }
};

QTEST_MAIN(SpecialHexTests)
#include "tst_specialhex.moc"
