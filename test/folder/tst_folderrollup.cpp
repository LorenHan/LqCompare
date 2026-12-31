#include "folderrollup.h"

#include <QtTest>
#include <QClipboard>
#include <QComboBox>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTableView>

using namespace LqCompare;

namespace {

struct Fixture
{
    QTemporaryDir temporary;
    QString left = temporary.filePath("left");
    QString right = temporary.filePath("right");

    Fixture()
    {
        QDir().mkpath(left);
        QDir().mkpath(right);
    }

    bool put(const QString &root, const QString &path, const QByteArray &data)
    {
        QFile file(root + '/' + path);
        if (!QDir().mkpath(QFileInfo(file).absolutePath())) return false;
        return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
    }

    bool pair(const QString &path, const QByteArray &a = "before", const QByteArray &b = "after")
    {
        return put(left, path, a) && put(right, path, b);
    }

    Folder::Result scan(const Folder::Options &options = {}) const
    {
        return Folder::compare(left, right, options);
    }
};

QJsonArray rows(const FolderRollupDialog &dialog)
{
    return QJsonDocument::fromJson(dialog.json()).object().value("groups").toArray();
}

QJsonObject findRow(const FolderRollupDialog &dialog, const QString &key)
{
    for (const auto row : rows(dialog)) {
        if (row.toObject().value("key").toString() == key)
            return row.toObject();
    }
    return {};
}

struct Controls
{
    explicit Controls(FolderRollupDialog &dialog)
        : grouping(dialog.findChild<QComboBox *>("folderRollupGrouping")),
          scope(dialog.findChild<QComboBox *>("folderRollupScope")),
          search(dialog.findChild<QLineEdit *>("folderRollupSearch")),
          table(dialog.findChild<QTableView *>("folderRollupTable")),
          show(dialog.findChild<QPushButton *>("folderRollupShowFiles")),
          copy(dialog.findChild<QPushButton *>("folderRollupCopy")),
          save(dialog.findChild<QPushButton *>("folderRollupExport"))
    {
    }

    QComboBox *grouping;
    QComboBox *scope;
    QLineEdit *search;
    QTableView *table;
    QPushButton *show;
    QPushButton *copy;
    QPushButton *save;
};

}

class FolderRollupTests : public QObject
{
    Q_OBJECT
private slots:
    void nestedFoldersWithoutDoubleCounting();
    void extensionsAndRootFiles();
    void preserveDistinctFolderNames();
    void changedReviewAndBaseline();
    void numericSortAndMultipleGroups();
    void drillIntoCell();
    void emptyAndIncompleteScans();
    void reportExport();
    void realComparisonScreenshots();
};

void FolderRollupTests::nestedFoldersWithoutDoubleCounting()
{
    Fixture f;
    QVERIFY(f.pair("src/editor/text/main.cpp"));
    QVERIFY(f.pair("src/editor/notes.txt", "same", "same"));
    QVERIFY(f.put(f.left, "src/helpers/check.h", "left only"));
    QVERIFY(f.put(f.right, "src/helpers/read.h", "right only"));
    QVERIFY(f.pair("src-copy/editor/main.cpp"));
    QVERIFY(f.pair("src/helpers/ignore.bin"));
    QVERIFY(f.put(f.left, "src/blocked", "file"));
    QVERIFY(QDir().mkpath(f.right + "/src/blocked"));
    QVERIFY(QDir().mkpath(f.right + "/empty"));
    Folder::Options options;
    options.scanMaskDeclaration = "-*.bin";
    const auto result = f.scan(options);
    QCOMPARE(result.excludedCount, 1);
    FolderRollupDialog dialog(result);
    Controls ui(dialog);
    QCOMPARE(rows(dialog).size(), 2);
    const auto group = rows(dialog).first().toObject();
    QCOMPARE(group.value("key").toString(), QString("src"));
    QCOMPARE(group.value("files").toInt(), 5);
    QCOMPARE(group.value("changed").toInt(), 4);
    QCOMPARE(group.value("modified").toInt(), 1);
    QCOMPARE(group.value("leftOnly").toInt(), 1);
    QCOMPARE(group.value("rightOnly").toInt(), 1);
    QCOMPARE(group.value("conflicts").toInt(), 1);
    QCOMPARE(group.value("matching").toInt(), 1);
    const QSet<QString> changed{"src/editor/text/main.cpp", "src/helpers/check.h", "src/helpers/read.h", "src/blocked"};
    QCOMPARE(dialog.selectedPaths(), changed);
    QVERIFY(dialog.selectionLabel().contains("src/"));
    ui.scope->setCurrentText("All files");
    QCOMPARE(dialog.selectedPaths().size(), 5);
    ui.grouping->setCurrentText("Containing folder");
    QCOMPARE(rows(dialog).size(), 5);
    ui.search->setText("SRC/editor/");
    QCOMPARE(rows(dialog).size(), 2);
    ui.table->selectAll();
    const QSet<QString> editor{"src/editor/text/main.cpp", "src/editor/notes.txt"};
    QCOMPARE(dialog.selectedPaths(), editor);
    ui.scope->setCurrentText("Modified pairs");
    QCOMPARE(dialog.selectedPaths(), QSet<QString>{"src/editor/text/main.cpp"});
    ui.scope->setCurrentText("Left only");
    QVERIFY(!ui.show->isEnabled());
    ui.search->setText("missing");
    QVERIFY(rows(dialog).isEmpty());
    QVERIFY(dialog.selectedPaths().isEmpty());
    QVERIFY(!ui.copy->isEnabled() && !ui.save->isEnabled());
    QVERIFY(!dialog.findChild<QLabel *>("folderRollupEmpty")->isHidden());
    ui.search->clear();
    QVERIFY(dialog.findChild<QLabel *>("folderRollupEmpty")->isHidden());
}

void FolderRollupTests::extensionsAndRootFiles()
{
    Fixture f;
    QVERIFY(f.pair(".profile"));
    QVERIFY(f.pair("README"));
    QVERIFY(f.pair("lib.v2/.env.local"));
    QVERIFY(f.pair("lib.v2/codec.CPP"));
    QVERIFY(f.pair("lib.v2/deep/tool.cpp"));
    QVERIFY(f.pair("lib.v2/deep/archive.tar.gz"));
    QVERIFY(f.pair("lib.v2/deep/noext"));
    FolderRollupDialog dialog(f.scan());
    Controls ui(dialog);
    QCOMPARE(findRow(dialog, "").value("files").toInt(), 2);
    ui.grouping->setCurrentText("File type");
    QCOMPARE(rows(dialog).size(), 4);
    QCOMPARE(findRow(dialog, "").value("files").toInt(), 3);
    QCOMPARE(findRow(dialog, ".local").value("files").toInt(), 1);
    QCOMPARE(findRow(dialog, ".gz").value("files").toInt(), 1);
    ui.search->setText(".CpP");
    QCOMPARE(rows(dialog).size(), 1);
    const QSet<QString> expected{"lib.v2/codec.CPP", "lib.v2/deep/tool.cpp"};
    QCOMPARE(dialog.selectedPaths(), expected);
    QVERIFY(dialog.selectionLabel().contains(".cpp"));
    ui.show->click();
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
}

void FolderRollupTests::changedReviewAndBaseline()
{
    Fixture f;
    QVERIFY(f.pair("group/equal", "match", "match"));
    QVERIFY(f.pair("group/changed", "more", "less"));
    QVERIFY(f.pair("group/unchecked", "same1", "same2"));
    QVERIFY(f.pair("group/error", "left", "right"));
    Folder::Options options;
    options.compareFirstBytes = 4;
    auto result = f.scan(options);
    for (auto &entry : result.entries) {
        if (entry.relativePath == "group/equal") entry.status = Folder::Status::BothChanged;
        if (entry.relativePath == "group/changed") entry.status = Folder::Status::Conflict;
        if (entry.relativePath == "group/error") entry.status = Folder::Status::Error;
    }
    FolderRollupDialog dialog(result);
    Controls ui(dialog);
    const auto group = findRow(dialog, "group");
    QCOMPARE(group.value("files").toInt(), 4);
    QCOMPARE(group.value("review").toInt(), 2);
    QCOMPARE(group.value("matching").toInt(), 1);
    QCOMPARE(group.value("changed").toInt(), 1);
    QCOMPARE(group.value("conflicts").toInt(), 1);
    QCOMPARE(dialog.selectedPaths(), QSet<QString>{"group/changed"});
    ui.scope->setCurrentText("Needs review");
    const QSet<QString> pending{"group/unchecked", "group/error"};
    QCOMPARE(dialog.selectedPaths(), pending);
    ui.scope->setCurrentText("Matching pairs");
    QCOMPARE(dialog.selectedPaths(), QSet<QString>{"group/equal"});
}

void FolderRollupTests::preserveDistinctFolderNames()
{
    Fixture f;
    QVERIFY(f.put(f.left, "Lib/file.hpp", "left"));
    QVERIFY(f.put(f.right, "lib/file.hpp", "right"));
    QVERIFY(f.put(f.right, "Library/file.hpp", "separate"));
    FolderRollupDialog dialog(f.scan());
    Controls ui(dialog);
    QCOMPARE(rows(dialog).size(), 3);
    ui.search->setText("lib/");
    QCOMPARE(rows(dialog).size(), 2);
    ui.table->sortByColumn(0, Qt::AscendingOrder);
    ui.table->selectRow(0);
    QCOMPARE(dialog.selectedPaths(), QSet<QString>{"Lib/file.hpp"});
    ui.table->selectRow(1);
    QCOMPARE(dialog.selectedPaths(), QSet<QString>{"lib/file.hpp"});
    ui.table->selectAll();
    QCOMPARE(dialog.selectedPaths().size(), 2);
    ui.grouping->setCurrentText("File type");
    QCOMPARE(rows(dialog).size(), 1);
    QCOMPARE(dialog.selectedPaths().size(), 3);
}

void FolderRollupTests::numericSortAndMultipleGroups()
{
    Fixture f;
    for (int count : {2, 10, 17}) {
        for (int i = 0; i < count; ++i)
            QVERIFY(f.pair(QString("group%1/a%2.txt").arg(count).arg(i)));
    }
    FolderRollupDialog dialog(f.scan());
    Controls ui(dialog);
    QCOMPARE(rows(dialog).first().toObject().value("changed").toInt(), 17);
    QCOMPARE(rows(dialog).last().toObject().value("changed").toInt(), 2);
    ui.table->sortByColumn(1, Qt::AscendingOrder);
    QCOMPARE(rows(dialog).first().toObject().value("changed").toInt(), 2);
    QCOMPARE(rows(dialog).at(1).toObject().value("changed").toInt(), 10);
    QCOMPARE(dialog.selectedPaths().size(), 17);
    ui.table->selectRow(0);
    const auto second = ui.table->model()->index(1, 0);
    ui.table->selectionModel()->select(second, QItemSelectionModel::Select | QItemSelectionModel::Rows);
    QCOMPARE(dialog.selectedPaths().size(), 12);
    QVERIFY(dialog.selectionLabel().contains("2 groups"));
    ui.search->setText("group1");
    QCOMPARE(rows(dialog).size(), 2);
    ui.table->selectAll();
    QCOMPARE(dialog.selectedPaths().size(), 27);
}

void FolderRollupTests::drillIntoCell()
{
    Fixture f;
    QVERIFY(f.pair("a/edit.txt"));
    QVERIFY(f.put(f.left, "a/removed.txt", "old"));
    QVERIFY(f.put(f.right, "a/new.txt", "new"));
    FolderRollupDialog dialog(f.scan());
    Controls ui(dialog);
    dialog.show();
    QCoreApplication::processEvents();
    const auto index = ui.table->model()->index(0, 4);
    const QPoint point = ui.table->visualRect(index).center();
    QTest::mouseClick(ui.table->viewport(), Qt::LeftButton, {}, point);
    QTest::mouseDClick(ui.table->viewport(), Qt::LeftButton, {}, point);
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QCOMPARE(dialog.selectedPaths(), QSet<QString>{"a/new.txt"});
}

void FolderRollupTests::emptyAndIncompleteScans()
{
    Fixture f;
    FolderRollupDialog empty(f.scan());
    Controls controls(empty);
    QVERIFY(!controls.show->isEnabled() && !controls.copy->isEnabled() && !controls.save->isEnabled());
    QVERIFY(empty.selectedPaths().isEmpty());
    QVERIFY(f.pair("group/item", "same1", "same2"));
    Folder::Options options;
    options.compareContent = false;
    auto result = f.scan(options);
    FolderRollupDialog dialog(result);
    Controls ui(dialog);
    QCOMPARE(ui.scope->currentText(), QString("Needs review"));
    QCOMPARE(dialog.selectedPaths(), QSet<QString>{"group/item"});
    QCOMPARE(findRow(dialog, "group").value("changed").toInt(), 0);
    QVERIFY(!QJsonDocument::fromJson(dialog.json()).object().value("scanComplete").toBool());
    result.cancelled = true;
    FolderRollupDialog cancelled(result);
    QVERIFY(cancelled.findChild<QLabel *>("folderRollupDetails")->text().contains("Cancelled"));
    QVERIFY(QJsonDocument::fromJson(cancelled.json()).object().value("cancelled").toBool());
}

void FolderRollupTests::reportExport()
{
    Fixture f;
    QVERIFY(f.pair(QStringLiteral("=x,\u00e9/a.txt")));
    QVERIFY(f.pair("other/b.txt"));
    const auto result = f.scan();
    FolderRollupDialog dialog(result);
    Controls ui(dialog);
    ui.search->setText("=x");
    ui.copy->click();
    const auto report = QJsonDocument::fromJson(QApplication::clipboard()->text().toUtf8()).object();
    QCOMPARE(report.value("groups").toArray().size(), 1);
    QCOMPARE(report.value("groups").toArray().first().toObject().value("key").toString(), QStringLiteral("=x,\u00e9"));
    QCOMPARE(report.value("filter").toString(), QString("=x"));
    const QByteArray csv = dialog.csv();
    QVERIFY(csv.startsWith("\xef\xbb\xbf" "Folder,Changed,Modified"));
    QVERIFY(csv.contains(QStringLiteral("\"'=x,\u00e9/\"").toUtf8()));
    QVERIFY(!csv.contains("other"));
    QString error;
    for (bool asCsv : {false, true}) {
        const QString path = f.temporary.filePath(asCsv ? "groups.csv" : "groups.json");
        QVERIFY2(dialog.saveReport(path, asCsv, &error), qPrintable(error));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), asCsv ? csv : dialog.json());
    }
    QVERIFY(!dialog.saveReport(f.temporary.filePath("missing/out.csv"), true, &error));
    QVERIFY(!error.isEmpty());
}

void FolderRollupTests::realComparisonScreenshots()
{
    Fixture f;
    struct Sample { const char *folder; const char *suffix; int modified; int left; int right; int same; };
    const Sample samples[] = {
        {"editor/layout", "cpp", 19, 4, 6, 27}, {"editor/theme", "css", 7, 1, 2, 18},
        {"import/csv", "cpp", 10, 2, 6, 14}, {"tests/fixtures", "json", 8, 1, 5, 22},
        {"assets/icons", "svg", 4, 3, 4, 35}, {"manual", "md", 6, 1, 2, 13},
        {"reports", "html", 4, 1, 1, 9}, {"config", "ini", 3, 0, 2, 7},
        {"scripts", "py", 2, 0, 1, 11}, {"locale", "ts", 1, 0, 0, 15},
        {"vendor", "h", 0, 0, 0, 10}
    };
    for (const auto &sample : samples) {
        const int rightEnd = sample.modified + sample.left + sample.right;
        for (int i = 0; i < rightEnd + sample.same; ++i) {
            const QString path = QString("%1/item_%2.%3").arg(sample.folder).arg(i).arg(sample.suffix);
            if (i < sample.modified) QVERIFY(f.pair(path, "version 1", "version 2"));
            else if (i < sample.modified + sample.left) QVERIFY(f.put(f.left, path, "previous"));
            else if (i < rightEnd) QVERIFY(f.put(f.right, path, "added"));
            else QVERIFY(f.pair(path, "same", "same"));
        }
    }
    QVERIFY(f.pair("README.md"));
    QVERIFY(f.pair("editor/cache.tmp"));
    QVERIFY(f.put(f.left, "reports/summary.html", "report"));
    QVERIFY(QDir().mkpath(f.right + "/reports/summary.html"));
    QVERIFY(f.pair("assets/icons/logo.svg", "shared prefix and version 1", "shared prefix and version 2"));
    QVERIFY(f.pair("tests/fixtures/extra.json", "shared prefix and version 1", "shared prefix and version 2"));
    Folder::Options options;
    options.scanMaskDeclaration = "-*.tmp";
    options.compareFirstBytes = 16;
    const auto result = f.scan(options);
    QVERIFY(!result.complete);
    FolderRollupDialog dialog(result);
    Controls ui(dialog);
    QCOMPARE(rows(dialog).size(), 11);
    QCOMPARE(findRow(dialog, "assets").value("review").toInt(), 1);
    QCOMPARE(findRow(dialog, "reports").value("conflicts").toInt(), 1);
    QCOMPARE(dialog.selectedPaths().size(), 39);
    QVERIFY(dialog.csv().contains("\"editor/\",39,26,5,8,0,0,45,84"));
    int changed = 0;
    int matching = 0;
    int review = 0;
    for (const auto &row : rows(dialog)) {
        const auto group = row.toObject();
        changed += group.value("changed").toInt();
        matching += group.value("matching").toInt();
        review += group.value("review").toInt();
    }
    QCOMPARE(changed, 108);
    QCOMPARE(matching, 181);
    QCOMPARE(review, 2);
    ui.grouping->setCurrentText("File type");
    QCOMPARE(dialog.selectedPaths().size(), 47);
    QCOMPARE(rows(dialog).first().toObject().value("key").toString(), QString(".cpp"));
    QVERIFY(dialog.csv().contains("\".cpp\",47,29,6,12,0,0,41,88"));
    const QString directory = qEnvironmentVariable("LQ_FOLDER_ROLLUP_SHOTS");
    if (directory.isEmpty()) return;
    QVERIFY(QDir().mkpath(directory));
    dialog.show();
    for (const auto &mode : {QString("Top-level folder"), QString("File type")}) {
        ui.grouping->setCurrentText(mode);
        QCoreApplication::processEvents();
        for (int column = 1; column < ui.table->model()->columnCount(); ++column) {
            const auto title = ui.table->model()->headerData(column, Qt::Horizontal).toString();
            QVERIFY(ui.table->horizontalHeader()->fontMetrics().horizontalAdvance(title) < ui.table->columnWidth(column));
        }
        const QString base = QDir(directory).filePath(mode == "File type" ? "types" : "folders");
        QVERIFY(dialog.grab().save(base + ".png"));
        QVERIFY(dialog.saveReport(base + ".json", false));
        QVERIFY(dialog.saveReport(base + ".csv", true));
    }
}

QTEST_MAIN(FolderRollupTests)
#include "tst_folderrollup.moc"
