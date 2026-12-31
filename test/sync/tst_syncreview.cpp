#include "syncpreviewdialog.h"
#include <QtTest>
#include <QComboBox>
#include <QLineEdit>
#include <QPushButton>
#include <QTabWidget>
#include <QTreeWidget>

using namespace LqCompare;

namespace {
void writeFile(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    if (!QDir().mkpath(QFileInfo(path).absolutePath()) || !file.open(QIODevice::WriteOnly)
        || file.write(bytes) != bytes.size()) qFatal("Could not create the test file.");
    file.close();
    std::unique_ptr<Files::FileSystem> fs(Files::createNativeFileSystem());
    if (!fs->setTimes(path, Files::FileTime::fromMillisecondsSinceEpoch(1500000), {}))
        qFatal("Could not set the test modification time.");
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

class TestTrash final : public Files::TrashService {
public:
    explicit TestTrash(const QString &root) : folder(root) {}
    QDir folder;
    mutable int moved = 0;
    QString displayLocation() const override { return folder.path(); }
    QString platformName() const override { return "Temporary directory"; }
    Files::TrashAvailability availabilityFor(const QString &) const override { return Files::TrashAvailability::Available; }
    bool undoLastDelete(Files::ErrorCode *) const override { return false; }
protected:
    Files::TrashReport trashPaths(const QStringList &paths) const override
    {
        Files::TrashReport report;
        for (const auto &path : paths) {
            Files::TrashRecord record;
            record.originalPath = path;
            record.trashedPath = folder.filePath(QString::number(++moved));
            if (!QDir().rename(path, record.trashedPath)) record.error = Files::FileSystemError::Unknown;
            report.records << record;
        }
        return report;
    }
};

struct Fixture {
    QTemporaryDir temp;
    QString left = temp.filePath("left");
    QString right = temp.filePath("right");
    TestTrash trash{temp.filePath("trash")};
    Sync::Executor executor{temp.filePath("backup"), &trash};
    Fixture() {
        if (!temp.isValid() || !QDir().mkdir(left) || !QDir().mkdir(right) || !QDir().mkdir(trash.folder.path()))
            qFatal("Could not create test folders.");
    }
    Sync::Report run(const Sync::Plan &plan) {
        return executor.execute(plan, {Sync::confirmationDigest(plan), true, true});
    }
};

QTreeWidgetItem *rowFor(SyncPreviewDialog &dialog, const QString &path)
{
    auto *tree = dialog.findChild<QTreeWidget *>("syncPlanTree");
    return tree->findItems(path, Qt::MatchExactly | Qt::MatchRecursive, 1).value(0);
}
}

class SyncReview : public QObject {
    Q_OBJECT
private slots:
    void showCaseDifferences()
    {
        Fixture f;
        Sync::Options options;
        options.mode = Sync::Mode::TwoWay;
        for (const auto &root : {f.left, f.right}) {
            writeFile(root + "/Docs/Notes.txt", "shared");
            writeFile(root + "/settings.ini", "mode=release");
            writeFile(root + "/src/main.cpp", "int version = 1;");
        }
        const auto base = Sync::commonBaseline(Sync::preview(f.left, f.right, options));
        QVERIFY(base.complete);
        QVERIFY(QDir().rename(f.left + "/Docs", f.left + "/temp"));
        QVERIFY(QDir().rename(f.left + "/temp", f.left + "/DOCS"));
        writeFile(f.left + "/DOCS/Notes.txt", "edited");
        QVERIFY(QFile::rename(f.right + "/settings.ini", f.temp.filePath("removed")));
        QVERIFY(QFile::rename(f.left + "/settings.ini", f.left + "/temp"));
        QVERIFY(QFile::rename(f.left + "/temp", f.left + "/SETTINGS.ini"));
        writeFile(f.left + "/src/main.cpp", "int version = 2;");
        writeFile(f.right + "/src/config.h", "#pragma once");
        SyncPreviewDialog dialog;
        dialog.setDirectories(f.left, f.right);
        dialog.setOptions(options);
        dialog.setBaseline(base);
        QVERIFY(dialog.startPreview());
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isBusy(), 10000);
        QVERIFY(dialog.hasValidPlan());
        auto *scope = dialog.findChild<QComboBox *>("syncPlanScope");
        auto *left = dialog.findChild<QTreeWidget *>("syncLeftTree");
        auto *right = dialog.findChild<QTreeWidget *>("syncRightTree");
        QVERIFY(scope && left && right);
        scope->setCurrentText("Conflicts");
        QCOMPARE(Sync::summarize(dialog.currentPlan()).conflicts, 3);
        QCOMPARE(left->findItems("DOCS", Qt::MatchExactly).size(), 1);
        QCOMPARE(right->findItems("Docs", Qt::MatchExactly).size(), 1);
        auto *rename = rowFor(dialog, "SETTINGS.ini");
        QVERIFY(rename && !rename->isHidden() && rename->text(5).contains("settings.ini"));
        if (!qEnvironmentVariableIsEmpty("LQCOMPARE_CAPTURE_REVIEW")) {
            dialog.resize(1680, 810);
            dialog.show();
            QCoreApplication::processEvents();
            QVERIFY(dialog.grab().save("SyncCaseReview.png"));
        }
    }

    void filterDuringConfirmation()
    {
        Fixture f;
        writeFile(f.left + "/one", "one");
        writeFile(f.left + "/two", "two");
        SyncPreviewDialog dialog;
        QVERIFY(dialog.setExecutor(std::make_shared<Sync::Executor>(f.temp.filePath("backup"), &f.trash)));
        dialog.setDirectories(f.left, f.right);
        QVERIFY(dialog.startPreview());
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isBusy(), 10000);
        auto *path = dialog.findChild<QLineEdit *>("syncPlanPath");
        QVERIFY(path);
        dialog.setConfirmationHandler([&](auto, const auto &) {
            path->setText("one");
            return true;
        });
        QVERIFY(!dialog.executePlan());
        QVERIFY(!QFileInfo::exists(f.right + "/one"));
        QVERIFY(!QFileInfo::exists(f.right + "/two"));
    }

    void filteredNewSubtree()
    {
        Fixture f;
        writeFile(f.left + "/docs/guides/setup.md", "guide");
        writeFile(f.left + "/docs/guides/other.md", "untouched");
        writeFile(f.left + "/docs/index.md", "untouched");
        SyncPreviewDialog dialog;
        QVERIFY(dialog.setExecutor(std::make_shared<Sync::Executor>(f.temp.filePath("backup"), &f.trash)));
        dialog.setDirectories(f.left, f.right);
        QVERIFY(dialog.startPreview());
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isBusy(), 10000);
        QVERIFY(dialog.hasValidPlan());
        auto *path = dialog.findChild<QLineEdit *>("syncPlanPath");
        auto *uncheck = dialog.findChild<QPushButton *>("syncUncheckHidden");
        QVERIFY(path && uncheck);
        path->setText("setup.md");
        for (const auto &name : {"docs", "docs/guides", "docs/guides/setup.md"}) {
            auto *row = rowFor(dialog, name);
            QVERIFY(row && !row->isHidden());
        }
        uncheck->click();
        const auto summary = Sync::summarize(dialog.currentPlan());
        QCOMPARE(summary.directories, 2);
        QCOMPARE(summary.copies, 1);
        dialog.setConfirmationHandler([](auto, const auto &) { return true; });
        QVERIFY(dialog.executePlan());
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isBusy(), 10000);
        QCOMPARE(dialog.lastReport().succeededCount(), 3);
        QCOMPARE(readFile(f.right + "/docs/guides/setup.md"), QByteArray("guide"));
        QVERIFY(!QFileInfo::exists(f.right + "/docs/guides/other.md"));
        QVERIFY(!QFileInfo::exists(f.right + "/docs/index.md"));
    }

    void staleAfterConfirmation()
    {
        Fixture f;
        for (const auto &path : {"/api/app.conf", "/api/build.conf", "/api/database.conf"}) {
            writeFile(f.left + path, "new");
            writeFile(f.right + path, "old");
        }
        SyncPreviewDialog dialog;
        QVERIFY(dialog.setExecutor(std::make_shared<Sync::Executor>(f.temp.filePath("backup"), &f.trash)));
        Sync::Options options;
        options.mode = Sync::Mode::Mirror;
        dialog.setDirectories(f.left, f.right);
        dialog.setOptions(options);
        QVERIFY(dialog.startPreview());
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isBusy(), 10000);
        QVERIFY(dialog.hasValidPlan());
        dialog.setConfirmationHandler([&](auto, const auto &) {
            writeFile(f.right + "/api/database.conf", "alt");
            return true;
        });
        QVERIFY(dialog.executePlan());
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isBusy(), 10000);
        const auto result = dialog.lastReport();
        QVERIFY(result.error.contains("api/database.conf"));
        QCOMPARE(result.succeededCount(), 0);
        QVERIFY(result.journalPath.isEmpty());
        QCOMPARE(readFile(f.right + "/api/app.conf"), QByteArray("old"));
        QCOMPARE(readFile(f.right + "/api/build.conf"), QByteArray("old"));
        QCOMPARE(readFile(f.right + "/api/database.conf"), QByteArray("alt"));
        auto *tabs = dialog.findChild<QTabWidget *>("syncTabs");
        auto *execute = dialog.findChild<QPushButton *>("syncExecute");
        QVERIFY(tabs && execute);
        QCOMPARE(tabs->currentIndex(), 1);
        QVERIFY(!execute->isEnabled());
        QVERIFY(!dialog.executePlan());
        tabs->setCurrentIndex(0);
        QVERIFY(execute->isEnabled());
        tabs->setCurrentIndex(1);
        if (!qEnvironmentVariableIsEmpty("LQCOMPARE_CAPTURE_REVIEW")) {
            dialog.resize(1550, 780);
            dialog.show();
            QCoreApplication::processEvents();
            QVERIFY(dialog.grab().save("SyncStaleReview.png"));
        }
    }

    void inspectFilteredPlan()
    {
        Fixture f;
        for (const auto &name : {"/client/app.js", "/client/layout.css", "/api/metrics.json", "/api/routes.json"}) {
            writeFile(f.left + name, "new release");
            writeFile(f.right + name, "old release");
        }
        writeFile(f.right + "/previous.ini", "do not delete");
        writeFile(f.left + "/changelog.md", "do not copy");
        writeFile(f.left + "/README.md", "unchanged");
        writeFile(f.right + "/README.md", "unchanged");
        SyncPreviewDialog dialog;
        Sync::Options options;
        options.mode = Sync::Mode::Mirror;
        QVERIFY(dialog.setExecutor(std::make_shared<Sync::Executor>(f.temp.filePath("backup"), &f.trash)));
        dialog.setDirectories(f.left, f.right);
        dialog.setOptions(options);
        int confirmations = 0;
        dialog.setConfirmationHandler([&](auto, const auto &) { ++confirmations; return true; });
        QVERIFY(dialog.startPreview());
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isBusy(), 10000);
        QVERIFY(dialog.hasValidPlan());
        auto *path = dialog.findChild<QLineEdit *>("syncPlanPath");
        auto *scope = dialog.findChild<QComboBox *>("syncPlanScope");
        auto *reset = dialog.findChild<QPushButton *>("syncShowAll");
        auto *uncheck = dialog.findChild<QPushButton *>("syncUncheckHidden");
        auto *execute = dialog.findChild<QPushButton *>("syncExecute");
        QVERIFY(path && scope && reset && uncheck && execute);
        const auto original = Sync::confirmationDigest(dialog.currentPlan());
        auto *app = rowFor(dialog, "client/app.js");
        auto *routes = rowFor(dialog, "api/routes.json");
        auto *previous = rowFor(dialog, "previous.ini");
        QVERIFY(app && routes && previous);
        scope->setCurrentText("Deletions");
        QVERIFY(!previous->isHidden() && routes->isHidden());
        scope->setCurrentText("Overwrites");
        QVERIFY(previous->isHidden() && !routes->isHidden());
        path->setText("CLIENT/");
        QVERIFY(routes->isHidden() && !app->isHidden());
        QCOMPARE(Sync::confirmationDigest(dialog.currentPlan()), original);
        QVERIFY(uncheck->isEnabled());
        QVERIFY(!execute->isEnabled());
        QVERIFY(!dialog.executePlan());
        QCOMPARE(confirmations, 0);
        reset->click();
        QCOMPARE(Sync::confirmationDigest(dialog.currentPlan()), original);
        QVERIFY(execute->isEnabled());
        QVERIFY(!routes->isHidden() && !previous->isHidden());
        scope->setCurrentText("Overwrites");
        path->setText("client/");
        if (!qEnvironmentVariableIsEmpty("LQCOMPARE_CAPTURE_REVIEW")) {
            dialog.resize(1640, 880);
            dialog.show();
            QCoreApplication::processEvents();
            QVERIFY(dialog.grab().save("SyncFilteredReview.png"));
        }
        uncheck->click();
        QVERIFY(!uncheck->isEnabled());
        QCOMPARE(Sync::summarize(dialog.currentPlan()).copies, 2);
        QCOMPARE(Sync::summarize(dialog.currentPlan()).deletions, 0);
        QVERIFY(execute->isEnabled());
        QVERIFY(dialog.executePlan());
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isBusy(), 10000);
        QCOMPARE(confirmations, 1);
        const auto report = dialog.lastReport();
        QCOMPARE(report.succeededCount(), 2);
        QCOMPARE(report.failedCount(), 0);
        QCOMPARE(readFile(f.right + "/client/app.js"), QByteArray("new release"));
        QCOMPARE(readFile(f.right + "/client/layout.css"), QByteArray("new release"));
        QCOMPARE(readFile(f.right + "/api/routes.json"), QByteArray("old release"));
        QCOMPARE(readFile(f.right + "/api/metrics.json"), QByteArray("old release"));
        QCOMPARE(readFile(f.right + "/previous.ini"), QByteArray("do not delete"));
        QVERIFY(!QFileInfo::exists(f.right + "/changelog.md"));
        QCOMPARE(f.trash.moved, 0);
        if (!qEnvironmentVariableIsEmpty("LQCOMPARE_CAPTURE_REVIEW")) {
            QCoreApplication::processEvents();
            QVERIFY(dialog.grab().save("SyncFilteredReport.png"));
        }
    }

    void caseRename_data()
    {
        QTest::addColumn<bool>("deleteOther");
        QTest::addColumn<bool>("folder");
        QTest::addColumn<bool>("reverse");
        for (const auto &side : {"left", "right"})
            for (const auto &other : {"present", "deleted"})
                for (const auto &kind : {"file", "folder"})
                    QTest::newRow((QByteArray(side) + "-" + other + "-" + kind).constData())
                        << (QByteArray(other) == "deleted") << (QByteArray(kind) == "folder") << (QByteArray(side) == "right");
    }

    void caseRename()
    {
        QFETCH(bool, deleteOther);
        QFETCH(bool, folder);
        QFETCH(bool, reverse);
        Fixture f;
        Sync::Options options;
        options.mode = Sync::Mode::TwoWay;
        const auto suffix = folder ? QString("/data.txt") : QString();
        for (const auto &root : {f.left, f.right})
            writeFile(root + "/Docs" + suffix, "original");
        const auto baseline = Sync::commonBaseline(Sync::preview(f.left, f.right, options));
        QVERIFY(baseline.complete);
        const auto renamed = reverse ? f.right : f.left;
        const auto other = reverse ? f.left : f.right;
        QVERIFY(QDir().rename(renamed + "/Docs", renamed + "/temp"));
        QVERIFY(QDir().rename(renamed + "/temp", renamed + "/DOCS"));
        if (deleteOther) QVERIFY(QDir().rename(other + "/Docs", f.temp.filePath("removed")));
        writeFile(renamed + "/DOCS" + suffix, "modified");
        writeFile(renamed + "/unrelated", "unrelated");
        const auto plan = Sync::preview(f.left, f.right, options, &baseline);
        QVERIFY2(plan.executable(), qPrintable(plan.error));
        QVERIFY(plan.baselineUsed);
        QCOMPARE(Sync::summarize(plan).conflicts, folder ? 2 : 1);
        QCOMPARE(Sync::summarize(plan).copies, 1);
        QCOMPARE(Sync::summarize(plan).deletions, 0);
        const auto result = f.run(plan);
        QCOMPARE(result.succeededCount(), 1);
        QCOMPARE(result.failedCount(), 0);
        QCOMPARE(readFile(other + "/unrelated"), QByteArray("unrelated"));
        QCOMPARE(readFile(renamed + "/DOCS" + suffix), QByteArray("modified"));
        if (deleteOther) QVERIFY(!QFileInfo::exists(other + "/DOCS"));
        else QCOMPARE(readFile(other + "/Docs" + suffix), QByteArray("original"));
        QVERIFY(!result.baselineEligible);
    }

    void excludedCaseVariants()
    {
        Fixture f;
        writeFile(f.left + "/Build/out.txt", "source");
        writeFile(f.right + "/build/OUT.txt", "target");
        writeFile(f.left + "/BuildNotes", "new");
        Sync::Options options;
        options.mode = Sync::Mode::Mirror;
        options.excludedPaths << "BUILD";
        const auto plan = Sync::preview(f.left, f.right, options);
        QVERIFY2(plan.executable(), qPrintable(plan.error));
        QCOMPARE(Sync::summarize(plan).copies, 1);
        QCOMPARE(Sync::summarize(plan).skipped, 2);
        QCOMPARE(Sync::summarize(plan).conflicts, 0);
        QCOMPARE(f.run(plan).succeededCount(), 1);
        QCOMPARE(readFile(f.right + "/build/OUT.txt"), QByteArray("target"));
        QCOMPARE(readFile(f.right + "/BuildNotes"), QByteArray("new"));
    }

    void staleComparison_data()
    {
        QTest::addColumn<bool>("sourceChanged");
        QTest::addColumn<bool>("initiallySame");
        QTest::newRow("source-no-longer-identical") << true << true;
        QTest::newRow("target-no-longer-identical") << false << true;
        QTest::newRow("source-no-longer-different") << true << false;
        QTest::newRow("target-no-longer-different") << false << false;
    }

    void staleComparison()
    {
        QFETCH(bool, sourceChanged);
        QFETCH(bool, initiallySame);
        Fixture f;
        writeFile(f.left + "/config", "abc");
        writeFile(f.right + "/config", initiallySame ? "abc" : "xyz");
        writeFile(f.left + "/pending", "hold");
        Sync::Options options;
        options.mode = Sync::Mode::Mirror;
        const auto plan = Sync::preview(f.left, f.right, options, nullptr, nullptr,
            [&](int, const QString &path) {
                if (path != "config") return;
                if (sourceChanged) writeFile(f.left + "/config", "xyz");
                else writeFile(f.right + "/config", initiallySame ? "xyz" : "abc");
            });
        const auto result = f.run(plan);
        QVERIFY(!plan.executable());
        QVERIFY(plan.error.contains("config"));
        QVERIFY(!result.error.isEmpty());
        QCOMPARE(result.succeededCount(), 0);
        QVERIFY(!QFileInfo::exists(f.right + "/pending"));
        const auto fresh = Sync::preview(f.left, f.right, options);
        QVERIFY(fresh.executable());
        QCOMPARE(Sync::summarize(fresh).copies, initiallySame ? 2 : 1);
    }

    void changedDuringExecution_data()
    {
        QTest::addColumn<bool>("sourceChanged");
        QTest::newRow("source-changed") << true;
        QTest::newRow("target-changed") << false;
    }

    void changedDuringExecution()
    {
        QFETCH(bool, sourceChanged);
        Fixture f;
        writeFile(f.left + "/first", "new");
        writeFile(f.left + "/later", "one");
        writeFile(f.right + "/later", "two");
        Sync::Options options;
        options.mode = Sync::Mode::Mirror;
        const auto plan = Sync::preview(f.left, f.right, options);
        QVERIFY(plan.executable());
        const auto result = f.executor.execute(plan, {Sync::confirmationDigest(plan), true, true}, nullptr,
            [&](int, int, const QString &path) {
                if (path == "first") writeFile((sourceChanged ? f.left : f.right) + "/later", "alt");
            });
        QCOMPARE(result.failedCount(), 1);
        QCOMPARE(result.succeededCount(), 1);
        QCOMPARE(readFile(f.right + "/later"), sourceChanged ? QByteArray("two") : QByteArray("alt"));
        QVERIFY(!result.baselineEligible);
    }

    void directoryDeletion_data()
    {
        QTest::addColumn<bool>("leftDeleted");
        QTest::addColumn<QString>("change");
        for (const auto &side : {"left", "right"})
            for (const auto &change : {"edit", "add", "new-directory", "replace", "unchanged"})
                QTest::newRow((QByteArray(side) + "-" + change).constData()) << (QByteArray(side) == "left") << QString(change);
    }

    void directoryDeletion()
    {
        QFETCH(bool, leftDeleted);
        QFETCH(QString, change);
        Fixture f;
        Sync::Options options;
        options.mode = Sync::Mode::TwoWay;
        for (const auto &root : {f.left, f.right}) {
            writeFile(root + "/tree/nested/data", "old");
            writeFile(root + "/tree/sibling", "keep");
        }
        const auto baseline = Sync::commonBaseline(Sync::preview(f.left, f.right, options));
        QVERIFY(baseline.complete);
        const QString missing = leftDeleted ? f.left : f.right;
        const QString survivor = leftDeleted ? f.right : f.left;
        QVERIFY(QDir().rename(missing + "/tree", f.temp.filePath("removed")));
        if (change == "edit") writeFile(survivor + "/tree/nested/data", "new");
        if (change == "add") writeFile(survivor + "/tree/nested/extra", "new");
        if (change == "new-directory") QVERIFY(QDir().mkdir(survivor + "/tree/new"));
        if (change == "replace") {
            QVERIFY(QFile::rename(survivor + "/tree/nested/data", f.temp.filePath("previous")));
            QVERIFY(QDir().mkdir(survivor + "/tree/nested/data"));
        }
        writeFile(survivor + "/tree-neighbor/new", "independent");
        const auto plan = Sync::preview(f.left, f.right, options, &baseline);
        QVERIFY2(plan.executable(), qPrintable(plan.error));
        QVERIFY(plan.baselineUsed);
        const auto report = f.run(plan);
        const bool clean = change == "unchanged";
        QCOMPARE(f.trash.moved, clean ? 4 : 0);
        QCOMPARE(report.failedCount(), 0);
        QCOMPARE(report.succeededCount(), clean ? 6 : 2);
        QCOMPARE(Sync::summarize(plan).deletions, clean ? 4 : 0);
        QCOMPARE(readFile(missing + "/tree-neighbor/new"), QByteArray("independent"));
        QVERIFY(!QFileInfo::exists(missing + "/tree"));
        if (clean) {
            QVERIFY(!QFileInfo::exists(survivor + "/tree"));
            return;
        }
        QCOMPARE(readFile(survivor + "/tree/sibling"), QByteArray("keep"));
        for (const auto &item : plan.items) {
            if (item.relativePath != "tree" && !item.relativePath.startsWith("tree/")) continue;
            QCOMPARE(item.action, Sync::Action::Conflict);
            QVERIFY(!item.selected);
        }
        QVERIFY(!report.baselineEligible);
    }

    void sameTimestamp_data()
    {
        QTest::addColumn<bool>("reverse");
        QTest::newRow("left-to-right") << false;
        QTest::newRow("right-to-left") << true;
    }

    void sameTimestamp()
    {
        QFETCH(bool, reverse);
        Fixture f;
        writeFile(f.left + "/data", "abc");
        writeFile(f.right + "/data", "xyz");
        Sync::Options options;
        if (reverse) options.direction = Sync::Direction::RightToLeft;
        auto plan = Sync::preview(f.left, f.right, options);
        QVERIFY(plan.executable());
        QCOMPARE(plan.items.size(), 1);
        QCOMPARE(plan.items.first().action, Sync::Action::Conflict);
        QCOMPARE(plan.items.first().reasonCode, QString("same-time-different-content"));
        QVERIFY(!plan.items.first().selected);
        QCOMPARE(f.run(plan).succeededCount(), 0);
        QCOMPARE(readFile(f.left + "/data"), QByteArray("abc"));
        QCOMPARE(readFile(f.right + "/data"), QByteArray("xyz"));
        options.mode = Sync::Mode::Mirror;
        plan = Sync::preview(f.left, f.right, options);
        const auto report = f.run(plan);
        QCOMPARE(report.succeededCount(), 1);
        QCOMPARE(readFile(f.left + "/data"), reverse ? QByteArray("xyz") : QByteArray("abc"));
        QVERIFY(report.items.first().hasVerifiedBackup());
        QCOMPARE(readFile(report.items.first().backupPath), reverse ? QByteArray("abc") : QByteArray("xyz"));
    }

    void reviewMixedWorkspace()
    {
        Fixture f;
        Sync::Options options;
        options.mode = Sync::Mode::TwoWay;
        for (const auto &root : {f.left, f.right}) {
            writeFile(root + "/docs/intro.md", "# Setup instructions");
            writeFile(root + "/docs/index.md", "# Documentation");
            writeFile(root + "/api/version.txt", "1.0");
            writeFile(root + "/client/theme.css", "body { color: navy }");
            writeFile(root + "/obsolete.ini", "legacy=true");
            writeFile(root + "/README.md", "# Starter project");
        }
        const auto baseline = Sync::commonBaseline(Sync::preview(f.left, f.right, options));
        QVERIFY(baseline.complete);
        QVERIFY(QDir().rename(f.left + "/docs", f.temp.filePath("previous-docs")));
        QVERIFY(QFile::rename(f.right + "/obsolete.ini", f.temp.filePath("previous-settings")));
        writeFile(f.right + "/docs/intro.md", "# Getting started");
        writeFile(f.left + "/api/version.txt", "1.1");
        writeFile(f.left + "/api/changes.md", "# Added search");
        writeFile(f.right + "/client/theme.css", "body { color: blue }");
        writeFile(f.right + "/client/app.js", "renderPage()");
        SyncPreviewDialog dialog;
        dialog.setDirectories(f.left, f.right);
        dialog.setOptions(options);
        dialog.setBaseline(baseline);
        QVERIFY(dialog.startPreview());
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isBusy(), 10000);
        QVERIFY(dialog.hasValidPlan());
        const auto summary = Sync::summarize(dialog.currentPlan());
        QCOMPARE(summary.conflicts, 3);
        QCOMPARE(summary.deletions, 1);
        QCOMPARE(summary.copies, 4);
        auto *row = rowFor(dialog, "docs/index.md");
        QVERIFY(row && !(row->flags() & Qt::ItemIsUserCheckable));
        QVERIFY(row->text(5).contains("docs"));
        auto *overwrite = rowFor(dialog, "api/version.txt");
        QVERIFY(overwrite && overwrite->text(0).contains("Back up"));
        auto *deletion = rowFor(dialog, "obsolete.ini");
        QVERIFY(deletion && deletion->text(0).contains("Trash"));
        if (!qEnvironmentVariableIsEmpty("LQCOMPARE_CAPTURE_REVIEW")) {
            dialog.resize(1640, 920);
            dialog.show();
            QCoreApplication::processEvents();
            QVERIFY(dialog.grab().save("SyncReview.png"));
        }
    }

    void incompleteSelection_data()
    {
        QTest::addColumn<bool>("remove");
        QTest::newRow("unchecked-created-parent") << false;
        QTest::newRow("unchecked-deleted-child") << true;
    }

    void incompleteSelection()
    {
        QFETCH(bool, remove);
        Fixture f;
        writeFile((remove ? f.right : f.left) + "/tree/nested/data", "original");
        writeFile(f.left + "/separate", "source");
        writeFile(f.right + "/separate", "target");
        Sync::Options options;
        options.mode = Sync::Mode::Mirror;
        SyncPreviewDialog dialog;
        dialog.setDirectories(f.left, f.right);
        dialog.setOptions(options);
        QVERIFY(dialog.startPreview());
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isBusy(), 10000);
        QVERIFY(dialog.hasValidPlan());
        auto *execute = dialog.findChild<QPushButton *>("syncExecute");
        QVERIFY(execute && execute->isEnabled());
        auto *row = rowFor(dialog, remove ? "tree/nested/data" : "tree");
        QVERIFY(row);
        row->setCheckState(0, Qt::Unchecked);
        const auto report = f.run(dialog.currentPlan());
        QCOMPARE(readFile(f.right + "/separate"), QByteArray("target"));
        QCOMPARE(f.trash.moved, 0);
        QVERIFY(!report.error.isEmpty());
        QVERIFY(report.journalPath.isEmpty());
        QVERIFY(!execute->isEnabled());
        QVERIFY(execute->toolTip().contains("tree"));
        bool prompted = false;
        dialog.setConfirmationHandler([&](auto, const auto &) { prompted = true; return false; });
        QVERIFY(!dialog.executePlan());
        QVERIFY(!prompted);
        row->setCheckState(0, Qt::Checked);
        QVERIFY(execute->isEnabled());
        const auto fixed = f.run(dialog.currentPlan());
        QCOMPARE(fixed.failedCount(), 0);
        QCOMPARE(readFile(f.right + "/separate"), QByteArray("source"));
        QCOMPARE(f.trash.moved, remove ? 3 : 0);
    }
};

QTEST_MAIN(SyncReview)
#include "tst_syncreview.moc"
