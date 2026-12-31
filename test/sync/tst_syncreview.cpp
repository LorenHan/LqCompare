#include "syncpreviewdialog.h"
#include <QtTest>
#include <QPushButton>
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
