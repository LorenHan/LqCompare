#include <QtTest>
#include <QComboBox>
#include <QCheckBox>
#include <QLabel>
#include <QTableWidget>
#include <QLineEdit>
#include <QPushButton>
#include <QTableView>
#include <QTreeView>
#include "foldercompareview.h"
#include "relocationdialog.h"
#include "folderrollup.h"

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
    void previewLargeInsertionsAndLateBinaryChange()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto left = temp.filePath("stable");
        const auto right = temp.filePath("candidate");
        QByteArray inserted;
        for (int i = 0; i < 4096; ++i)
            inserted += "route_" + QByteArray::number(i) + " = /events/" + QByteArray::number(i) + "\n";
        const QByteArray header = "[routes]\n";
        const QByteArray common = "default = enabled\n\n[network]\n";
        put(left + "/gateway.ini", header + common +
            "timeout = 15, retries = 3\ncache_limit = 64 MB\nprotocol = https\nport = 8080\n");
        put(right + "/gateway.ini", header + inserted + common +
            "timeout = 30, retries = 5\ncache_limit = 96 MB\nprotocol = https\nport = 8443\n");
        put(left + "/release.txt", "channel=light\nbuild=2201\n");
        put(right + "/release.txt", "channel=light\nbuild=2202\n");
        QByteArray data(1024 * 1024, '\0');
        put(left + "/data.bin", data);
        data[999999] = 'X';
        put(right + "/data.bin", data);
        put(left + "/logs.dat", data);
        put(right + "/logs.dat", data + "END");
        put(left + "/matching.bin", data);
        put(right + "/matching.bin", data);
        const QByteArray prefix(300, 'A');
        put(left + "/indent.txt", prefix + "end\n");
        put(right + "/indent.txt", prefix + QByteArray(128, ' ') + "end\n");
        put(left + "/format.csv", "key,value\n");
        put(right + "/format.csv", "key,value\r\n");
        put(right + "/right-only.md", "# Title\n");
        Folder::Options options;
        options.locateSizeDifferences = true;
        const auto scan = Folder::compare(left, right, options);
        QVERIFY(scan.complete);
        FolderCompareView view;
        view.resize(1550, 690);
        view.setPaths(left, right);
        view.setOptions(options);
        view.setResult(scan);
        view.setStatus("Full content comparison complete");
        view.show();
        auto *tree = view.leftTree();
        auto *table = view.findChild<QTableWidget *>("folderPreviewRows");
        auto *summary = view.findChild<QLabel *>("folderPreviewSummary");
        auto *toggle = view.findChild<QCheckBox *>("folderQuickPreview");
        QVERIFY(toggle && toggle->isChecked() && table && summary);
        auto select = [&](const QString &file) {
            const auto index = tree->model()->match(tree->model()->index(0, 0), Qt::DisplayRole,
                                                    file, 1, Qt::MatchExactly);
            QCOMPARE(index.size(), 1);
            tree->setFocus();
            tree->setCurrentIndex(index.front());
        };
        select("gateway.ini");
        QTRY_COMPARE(table->rowCount(), 3);
        QVERIFY(summary->text().contains("3 modified lines"));
        QVERIFY(summary->text().contains("4096 added"));
        QCOMPARE(table->item(0, 0)->text(), QString("5"));
        QCOMPARE(table->item(0, 2)->text(), QString("4101"));
        QCOMPARE(table->item(0, 1)->text(), QString("Col 11  15   |   Col 25  3"));
        QCOMPARE(table->item(0, 3)->text(), QString("Col 11  30   |   Col 25  5"));
        capture(&view, "09-folder-preview");
        select("data.bin");
        QTRY_VERIFY(summary->text().contains("offset 999999"));
        QCOMPARE(table->rowCount(), 1);
        QVERIFY(table->item(0, 1)->text().contains("[00]"));
        QVERIFY(table->item(0, 3)->text().contains("[58]"));
        capture(&view, "10-folder-binary");
        select("matching.bin");
        QTRY_VERIFY(summary->text().contains("verified identical"));
        QCOMPARE(table->rowCount(), 0);
        select("indent.txt");
        QTRY_COMPARE(table->rowCount(), 1);
        QVERIFY(table->item(0, 3)->text().contains("[128 spaces]"));
        QVERIFY(summary->text().contains("Preview shortened"));
        select("logs.dat");
        QTRY_COMPARE(table->rowCount(), 1);
        QCOMPARE(table->item(0, 0)->text(), QString("1048576"));
        QVERIFY(table->item(0, 1)->text().contains("[EOF]"));
        QVERIFY(table->item(0, 3)->text().contains("[45]"));
        select("format.csv");
        QTRY_COMPARE(table->rowCount(), 1);
        QCOMPARE(table->item(0, 1)->text(), QString("LF"));
        QCOMPARE(table->item(0, 3)->text(), QString("CRLF"));
        select("data.bin");
        select("gateway.ini");
        select("release.txt");
        QTRY_VERIFY(summary->text().contains("1 modified line"));
        QVERIFY(summary->text().contains("release.txt"));
        QCOMPARE(table->rowCount(), 1);
        toggle->setChecked(false);
        QVERIFY(!table->isVisible());
        put(right + "/release.txt", "replaced\n");
        toggle->setChecked(true);
        QTRY_VERIFY(summary->text().contains("Run the comparison again"));
        QCOMPARE(table->rowCount(), 0);
        select("gateway.ini");
        view.setScanning(true);
        QVERIFY(!summary->isVisible());
        view.setScanning(false);
        QTRY_COMPARE(table->rowCount(), 3);
    }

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
        view.setStatus("Full content comparison complete");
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
        auto *groups = view.findChild<QPushButton *>("folderGroupChanges");
        auto *clear = view.findChild<QPushButton *>("folderClearGroup");
        QVERIFY(groups && clear && groups->isEnabled() && !clear->isVisible());
        groups->click();
        QPointer<FolderRollupDialog> summary = view.findChild<FolderRollupDialog *>();
        QVERIFY(summary);
        auto *filter = summary->findChild<QLineEdit *>("folderRollupSearch");
        auto *select = summary->findChild<QPushButton *>("folderRollupShowFiles");
        QVERIFY(filter && select);
        filter->setText("config");
        QTRY_COMPARE(summary->selectedPaths().size(), 4);
        select->click();
        QTRY_VERIFY(!summary);
        QCOMPARE(view.visibleDifferenceCount(), 4);
        QCOMPARE(view.leftTree()->model()->rowCount(), 1);
        QCOMPARE(view.leftTree()->model()->index(0, 0).data().toString(), QString("config"));
        QVERIFY(clear->isVisible());
        QVERIFY(clear->text().contains("config"));
        capture(&view, "23-drill-down");
        review->setCurrentText("Modified files");
        QCOMPARE(view.visibleDifferenceCount(), 2);
        clear->click();
        QCOMPARE(view.visibleDifferenceCount(), 4);
        QVERIFY(!clear->isVisible());
        groups->click();
        summary = view.findChild<FolderRollupDialog *>();
        QVERIFY(summary);
        summary->reject();
        QTRY_VERIFY(!summary);
        QCOMPARE(view.visibleDifferenceCount(), 4);
        groups->click();
        summary = view.findChild<FolderRollupDialog *>();
        QVERIFY(summary);
        summary->findChild<QPushButton *>("folderRollupShowFiles")->click();
        QTRY_VERIFY(!summary);
        QVERIFY(clear->isVisible());
        view.setResult(scan);
        QVERIFY(!clear->isVisible());
        review->setCurrentText("Modified files");
        QCOMPARE(view.visibleDifferenceCount(), 4);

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
        QTRY_COMPARE(opened.size(), 1);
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
        open = dialog->findChild<QPushButton *>("openRelocation");
        open->click();
        QTRY_VERIFY(dialog && open->isEnabled());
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
