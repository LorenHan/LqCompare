#include "relocationdialog.h"
#include <QtTest>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTableView>

using namespace LqCompare;

namespace {
bool put(const QString &path, const QByteArray &data)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size()) return false;
    file.close();
    std::unique_ptr<Files::FileSystem> fs(Files::createNativeFileSystem());
    return fs->setTimes(path, Files::FileTime::fromMillisecondsSinceEpoch(1500000), {});
}
}

class RelocationCheck : public QObject {
    Q_OBJECT
private slots:
    void verifyContent_data()
    {
        QTest::addColumn<QString>("mode");
        for (const auto &mode : {"unchanged", "changed-left", "changed-right", "changed-both", "same-name"})
            QTest::newRow(mode) << QString(mode);
    }

    void verifyContent()
    {
        QFETCH(QString, mode);
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto left = temp.filePath("left");
        const auto right = temp.filePath("right");
        const auto a = left + "/old/source.bin";
        const auto b = right + (mode == "same-name" ? "/new/source.bin" : "/new/target.bin");
        const QByteArray bytes(1024 * 1024, 'a');
        auto changed = bytes;
        changed[changed.size() - 1] = 'b';
        QVERIFY(put(a, bytes));
        QVERIFY(put(b, mode == "same-name" ? changed : bytes));
        const auto scan = Folder::compare(left, right);
        QVERIFY(scan.complete);
        const auto review = Folder::findRelocations(scan, Qt::CaseSensitive);
        QCOMPARE(review.pairs.size(), 1);
        const auto pair = review.pairs.first();
        QVERIFY(Folder::pairStillCurrent(scan, pair));
        std::atomic_bool stop{true};
        QVERIFY(!Folder::pairStillCurrent(scan, pair, &stop));
        QVERIFY(Folder::findRelocations(scan, Qt::CaseSensitive, &stop).cancelled);

        RelocationDialog dialog(scan, Qt::CaseSensitive, nullptr);
        auto *table = dialog.findChild<QTableView *>("relocationTable");
        auto *open = dialog.findChild<QPushButton *>("openRelocation");
        auto *search = dialog.findChild<QLineEdit *>("relocationSearch");
        auto *note = dialog.findChild<QLabel *>("relocationNote");
        QVERIFY(table && open && search && note);
        QSignalSpy opened(&dialog, &RelocationDialog::comparePair);
        dialog.show();
        QTRY_VERIFY_WITH_TIMEOUT(table->model(), 10000);
        search->setText("new/");
        QCOMPARE(table->model()->rowCount(), 1);
        table->selectRow(0);
        QVERIFY(open->isEnabled());
        // 只改末尾一个字节，保留文件长度和修改时间。两边同时修改仍不得沿用旧配对。
        if (mode == "changed-left" || mode == "changed-both" || mode == "same-name") QVERIFY(put(a, changed));
        if (mode == "changed-right" || mode == "changed-both") QVERIFY(put(b, changed));
        QCOMPARE(Folder::pairStillCurrent(scan, pair), mode == "unchanged");
        open->click();
        QVERIFY(!open->isEnabled());
        QVERIFY(!search->isEnabled());
        open->click();
        QCOMPARE(opened.size(), 0);
        if (mode == "unchanged") {
            QTRY_COMPARE_WITH_TIMEOUT(opened.size(), 1, 10000);
            QCOMPARE(QDir::fromNativeSeparators(opened.first().at(0).toString()), a);
            QCOMPARE(QDir::fromNativeSeparators(opened.first().at(1).toString()), b);
        } else {
            QTRY_VERIFY_WITH_TIMEOUT(open->isEnabled(), 10000);
            QCOMPARE(opened.size(), 0);
            QVERIFY(note->text().contains("changed"));
            QVERIFY(search->isEnabled());
        }
    }
};

QTEST_MAIN(RelocationCheck)
#include "tst_relocationcheck.moc"
