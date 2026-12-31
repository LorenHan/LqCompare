#include "../reviewcapture.h"
#include "MainWindow.h"
#include "foldercomparesession.h"
#include "foldercompareview.h"
#include "hexcomparesession.h"
#include "sessionarea.h"
#include "textcomparesession.h"

#include <QtTest>
#include <QTableWidget>
#include <QTreeView>

using namespace LqCompare;

class FolderInspectTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_settings;

    static void put(const QString &path, const QByteArray &data)
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(data), qint64(data.size()));
    }

    static void selectFile(FolderCompareSession *folder, const QString &name)
    {
        auto *tree = folder->view()->leftTree();
        const auto found = tree->model()->match(tree->model()->index(0, 0), Qt::DisplayRole,
                                                 name, 1, Qt::MatchExactly);
        QCOMPARE(found.size(), 1);
        tree->setFocus();
        tree->setCurrentIndex(found.first());
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_settings.isValid());
        QCoreApplication::setOrganizationName("LqComparePreviewTests");
        QCoreApplication::setApplicationName("FolderInspect");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settings.path());
        QStandardPaths::setTestModeEnabled(true);
    }

    void inspectSelectedLocation()
    {
        QTemporaryDir temp;
        const auto left = temp.filePath("v2");
        const auto right = temp.filePath("v3");
        QVERIFY(QDir().mkpath(left));
        QVERIFY(QDir().mkpath(right));
        QByteArray added;
        for (int i = 0; i < 3000; ++i)
            added += "service_" + QByteArray::number(i) + " = enabled\n";
        const QByteArray base = "[services]\n";
        const QByteArray tail = "default = auto\n\n[cache]\n";
        put(left + "/server.ini", base + tail +
            "port = 8000\ntimeout = 15, retries = 3\nmax_clients = 128\n");
        put(right + "/server.ini", base + added + tail +
            "port = 8443\ntimeout = 30, retries = 5\nmax_clients = 256\n");
        QByteArray bytes(16384, '\0');
        put(left + "/settings.bin", bytes);
        bytes[13027] = 'k';
        put(right + "/settings.bin", bytes);
        put(left + "/legacy.ini", "enabled = true\n");
        put(right + "/version.txt", "v3\n");
        put(left + "/readme.txt", "Reference\n");
        put(right + "/readme.txt", "Reference\n");
        MainWindow window;
        window.resize(1660, 970);
        window.show();
        auto *area = window.findChild<SessionArea *>();
        QVERIFY(area && window.openPaths({left, right}));
        auto *folder = qobject_cast<FolderCompareSession *>(area->currentSession());
        QVERIFY(folder);
        QTRY_VERIFY(!folder->isScanning());
        auto *table = folder->view()->findChild<QTableWidget *>("folderPreviewRows");
        QVERIFY(table);
        selectFile(folder, "server.ini");
        QTRY_COMPARE(table->rowCount(), 3);
        QCOMPARE(table->item(1, 0)->text(), QString("6"));
        QCOMPARE(table->item(1, 2)->text(), QString("3006"));
        table->setCurrentCell(1, 1);
        table->setFocus();
        QVERIFY(captureReview(&window, "24-app-folder.png"));
        QTest::keyClick(table, Qt::Key_Return);
        QTRY_VERIFY(area->currentSession() != folder);
        auto *text = qobject_cast<TextCompareSession *>(area->currentSession());
        QVERIFY(text && text->focusModifications());
        QCOMPARE(text->currentDifference(), 1);
        QCOMPARE(text->differenceCount(), 3);
        const auto &row = text->comparison().rows.at(text->modifiedRows().at(1));
        QCOMPARE(row.leftLine, 5);
        QCOMPARE(row.rightLine, 3005);
        QVERIFY(captureReview(&window, "25-app-text.png"));

        QVERIFY(window.openPaths({left, right}));
        folder = qobject_cast<FolderCompareSession *>(area->currentSession());
        QVERIFY(folder);
        QTRY_VERIFY(!folder->isScanning());
        table = folder->view()->findChild<QTableWidget *>("folderPreviewRows");
        QVERIFY(table);
        selectFile(folder, "settings.bin");
        QTRY_COMPARE(table->rowCount(), 1);
        QCOMPARE(table->item(0, 2)->text(), QString("13027"));
        const auto point = table->visualItemRect(table->item(0, 3)).center();
        QTest::mouseClick(table->viewport(), Qt::LeftButton, {}, point);
        QTest::mouseDClick(table->viewport(), Qt::LeftButton, {}, point);
        QTRY_VERIFY(area->currentSession() != folder);
        auto *hex = qobject_cast<HexCompareSession *>(area->currentSession());
        QVERIFY(hex);
        QCOMPARE(hex->currentOffset(), qint64(13027));
        QVERIFY(captureReview(&window, "26-app-hex.png"));
    }
};

QTEST_MAIN(FolderInspectTest)
#include "tst_folderinspect.moc"
