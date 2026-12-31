#include <QtTest>
#include <QComboBox>
#include <QLineEdit>
#include <QPushButton>
#include <QTableView>
#include <QTreeView>
#include "foldercompareview.h"
#include "relocationdialog.h"

using namespace LqCompare;

class FolderGallery : public QObject {
    Q_OBJECT

    static void put(const QString &name, const QByteArray &bytes)
    {
        QVERIFY(QDir().mkpath(QFileInfo(name).absolutePath()));
        QFile file(name);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(bytes), qint64(bytes.size()));
    }

    static void capture(QWidget *widget, const QString &name)
    {
        QApplication::processEvents();
        const auto dir = qEnvironmentVariable("LQCOMPARE_GALLERY");
        if (!dir.isEmpty()) QVERIFY(widget->grab().save(QDir(dir).filePath(name + ".png")));
    }

private slots:
    void reviewTree()
    {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const QString left = temporary.filePath("release-1.4");
        const QString right = temporary.filePath("release-1.5");
        for (const auto &root : {left, right}) {
            put(root + "/app/main.cpp", "int main() { return start(); }\n");
            put(root + "/config/base.ini", "[base]\nmode = auto\n");
            put(root + "/docs/manual.md", "# Quick start\n");
            put(root + "/assets/logo.bin", QByteArray(512, '\0'));
            QVERIFY(QDir().mkpath(root + "/empty"));
        }
        put(left + "/app/network.cpp", "int timeout = 15;\n");
        put(right + "/app/network.cpp", "int timeout = 45;\n");
        put(left + "/config/retry.ini", "attempts = 3\n");
        put(right + "/config/retry.ini", "attempts = 5\nbackoff = 250\n");
        put(left + "/config/production.json", "{\"workers\":4}\n");
        put(right + "/config/production.json", "{\"workers\":8}\n");
        put(left + "/assets/cache.bin", QByteArray(4096, '\0'));
        auto bytes = QByteArray(4096, '\0');
        bytes[4020] = 'K';
        put(right + "/assets/cache.bin", bytes);
        put(left + "/legacy/client.cpp", "void request() { send(); }\n");
        put(right + "/app/transport.cpp", "void request() { send(); }\n");
        put(left + "/legacy/limits.ini", "timeout = 30\nthreads = 4\nmode = test\n");
        put(right + "/config/limits.ini", "timeout = 60\nthreads = 4\nmode = test\n");
        put(left + "/legacy/locale.txt", "language = en\nfallback = auto\nregion = US\n");
        put(right + "/config/language.txt", "language = en\nfallback = auto\nregion = GB\n");
        put(left + "/legacy/obsolete.txt", "Legacy\n");
        put(right + "/docs/changes.md", "# Changes\n");
        put(right + "/app/logger.cpp", "void log() {}\n");
        const auto scan = Folder::compare(left, right);
        QVERIFY(scan.error.isEmpty());
        QVERIFY(scan.complete);
        FolderCompareView view;
        view.resize(1550, 755);
        view.setPaths(left, right);
        view.setResult(scan);
        view.show();
        view.leftTree()->expandAll();
        view.rightTree()->expandAll();
        capture(&view, "01-folders");
        auto *review = view.findChild<QComboBox *>("folderReviewFilter");
        QVERIFY(review);
        const int modified = review->findText("Modified files");
        QVERIFY(modified >= 0);
        review->setCurrentIndex(modified);
        view.leftTree()->expandAll();
        view.rightTree()->expandAll();
        QCOMPARE(view.visibleDifferenceCount(), 4);
        capture(&view, "02-modified-files");
        review->setCurrentText("Equal size and time, bytes differ");
        QCOMPARE(view.visibleDifferenceCount(), 3);
        capture(&view, "04-folder-deep-check");

        auto *find = view.findChild<QPushButton *>("folderFindMoves");
        QVERIFY(find && find->isEnabled());
        QSignalSpy opened(&view, &FolderCompareView::compareFilesRequested);
        find->click();
        QPointer<RelocationDialog> dialog = view.findChild<RelocationDialog *>();
        QVERIFY(dialog);
        auto *table = dialog->findChild<QTableView *>("relocationTable");
        auto *mode = dialog->findChild<QComboBox *>("relocationMode");
        auto *search = dialog->findChild<QLineEdit *>("relocationSearch");
        auto *open = dialog->findChild<QPushButton *>("openRelocation");
        QVERIFY(table && mode && search && open);
        QTRY_VERIFY(table->model());
        QCOMPARE(table->model()->rowCount(), 3);
        QCOMPARE(table->model()->index(0, 0).data().toString(), QString("legacy/client.cpp"));
        QCOMPARE(table->model()->index(0, 1).data().toString(), QString("app/transport.cpp"));
        QCOMPARE(table->model()->index(2, 5).data().toString(), QString("66%"));
        table->selectRow(2);
        capture(dialog, "03-folder-moves");
        mode->setCurrentIndex(1);
        QCOMPARE(table->model()->rowCount(), 2);
        mode->setCurrentIndex(4);
        QCOMPARE(table->model()->rowCount(), 1);
        search->setText("CONFIG\\language");
        QCOMPARE(table->model()->rowCount(), 1);
        search->setText("limits");
        QCOMPARE(table->model()->rowCount(), 0);
        QVERIFY(!open->isEnabled());
        mode->setCurrentIndex(3);
        QCOMPARE(table->model()->rowCount(), 1);
        table->selectRow(0);
        open->click();
        QCOMPARE(opened.size(), 1);
        QCOMPARE(QDir::fromNativeSeparators(opened.first()[0].toString()), left + "/legacy/limits.ini");
        QCOMPARE(QDir::fromNativeSeparators(opened.first()[1].toString()), right + "/config/limits.ini");
        QTRY_VERIFY(!dialog);
        find->click();
        dialog = view.findChild<RelocationDialog *>();
        QVERIFY(dialog);
        table = dialog->findChild<QTableView *>("relocationTable");
        QTRY_VERIFY(table->model());
        table->selectRow(0);
        put(left + "/legacy/client.cpp", "updated after the scan\n");
        dialog->findChild<QPushButton *>("openRelocation")->click();
        QCOMPARE(opened.size(), 1);
        view.setScanning(true);
        QVERIFY(!find->isEnabled());
        QTRY_VERIFY(!dialog);
        view.setScanning(false);
        find->click();
        view.setResult(scan);
        QTRY_VERIFY(!view.findChild<RelocationDialog *>());
    }
};

QTEST_MAIN(FolderGallery)
#include "tst_foldergallery.moc"
