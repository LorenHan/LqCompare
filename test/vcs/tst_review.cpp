#include <QtTest>
#include <QCheckBox>
#include <QClipboard>
#include <QFileDialog>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTableView>
#include <QTreeWidget>
#include "blameview.h"
#include "reviewtools.h"
#include "vcsview.h"

using namespace LqCompare;
using namespace LqCompare::Vcs;

namespace {
QByteArray bytes(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// 所有 Git 写入只发生在当前用例独有的临时仓库。
struct Fixture {
    QTemporaryDir root;
    GitBackend backend;
    QString path(const QString &relative = {}) const { return root.filePath(relative); }

    bool command(QStringList arguments, int expected = 0)
    {
        QProcess git;
        git.setWorkingDirectory(root.path());
        auto env = QProcessEnvironment::systemEnvironment();
        for (const auto &key : env.keys())
            if (key.startsWith("GIT_", Qt::CaseInsensitive)) env.remove(key);
        env.insert("GIT_CONFIG_NOSYSTEM", "1");
        env.insert("GIT_CONFIG_GLOBAL", path(".no-global-config"));
        git.setProcessEnvironment(env);
        git.start("git", arguments);
        if (!git.waitForFinished(15000) || git.exitStatus() != QProcess::NormalExit || git.exitCode() != expected) {
            qWarning() << arguments << git.readAllStandardError();
            return false;
        }
        return true;
    }
    bool write(const QString &name, const QByteArray &text)
    {
        QFile file(path(name));
        return file.open(QIODevice::WriteOnly) && file.write(text) == text.size() && file.flush();
    }
    bool commit(const QString &summary)
    {
        return command({"add", "-A"}) && command({"commit", "-q", "-m", summary});
    }
    bool init()
    {
        return root.isValid() && command({"init", "-q", "--template=", "-b", "main"})
            && command({"config", "user.name", "Review Test"})
            && command({"config", "user.email", "review@example.invalid"})
            && command({"config", "core.autocrlf", "false"})
            && write("old.txt", "First\nneedle\nthird\n") && commit("Initial text");
    }
    bool rename()
    {
        return command({"mv", "old.txt", "new.txt"}) && write("new.txt", "First\nneedle\nthird\nNEEDLE\n")
            && commit("Rename file\n\nLong body");
    }
    bool diverge()
    {
        return command({"branch", "side"}) && write("old.txt", "ours\n") && commit("Ours")
            && command({"checkout", "-q", "side"}) && write("old.txt", "theirs\n") && commit("Theirs")
            && command({"checkout", "-q", "main"}) && command({"merge", "--no-edit", "side"}, 1);
    }
};

QAction *action(QWidget &widget, const QString &name)
{
    auto *item = widget.findChild<QAction *>(name);
    if (!item) qFatal("The requested review action was not found");
    return item;
}

void chooseReport(const QString &path)
{
    QTimer::singleShot(0, [path] {
        auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
        if (!dialog) qFatal("Expected a file dialog");
        dialog->selectFile(path);
        static_cast<QDialog *>(dialog)->accept();
    });
}
}

class ReviewTests final : public QObject {
    Q_OBJECT
private slots:
    void protectReportInputs()
    {
        Fixture f;
        QVERIFY(f.command({"init", "-q"}));
        QVERIFY(f.write("source.json", "original"));
        Repository repo;
        repo.root = f.root.path();
        repo.gitDirectory = f.path(".git");
        const auto head = bytes(f.path(".git/HEAD"));
        QVERIFY(!head.isEmpty());
        const QJsonDocument report(QJsonObject{{"result", "review"}});
        QVERIFY(!ReviewTools::saveReport(f.path("source.json"), report, repo, {"source.json"}).isEmpty());
        QVERIFY(!ReviewTools::saveReport(f.path(".git/HEAD"), report, repo, {}).isEmpty());
        QCOMPARE(bytes(f.path("source.json")), QByteArray("original"));
        QCOMPARE(bytes(f.path(".git/HEAD")), head);
        QVERIFY(ReviewTools::saveReport(f.path("report.json"), report, repo, {"source.json"}).isEmpty());
        QCOMPARE(bytes(f.path("report.json")), report.toJson());
    }

    void conflicts_data()
    {
        QTest::addColumn<bool>("matchHead");
        QTest::newRow("conflict-markers") << false;
        QTest::newRow("unresolved-same-as-head") << true;
    }
    void conflicts()
    {
        QFETCH(bool, matchHead);
        Fixture f;
        QVERIFY(f.init() && f.diverge());
        if (matchHead) QVERIFY(f.write("old.txt", "ours\n"));
        const auto index = bytes(f.path(".git/index"));
        const auto repo = f.backend.detectRepo(f.root.path());
        QVERIFY(repo.ok());
        const auto changes = f.backend.diff(repo.value, Source::at("HEAD"), Source::workingTree());
        QVERIFY2(changes.ok(), qPrintable(changes.error.message));
        QCOMPARE(changes.value.size(), 1);
        QVERIFY(changes.value.first().conflict);
        VcsView view(f.root.path());
        QSignalSpy opened(&view, &VcsView::compareRequested);
        auto *files = view.findChild<QTreeWidget *>("vcsChanges");
        QTRY_COMPARE_WITH_TIMEOUT(files->topLevelItemCount(), 1, 12000);
        const auto check = [&](const QString &name, const QByteArray &a, const QByteArray &b) {
            action(view, name)->trigger();
            QTRY_COMPARE_WITH_TIMEOUT(opened.size(), 1, 10000);
            const auto snapshot = qvariant_cast<Comparison>(opened.takeFirst().at(0));
            QCOMPARE(bytes(snapshot.leftPath), a);
            QCOMPARE(bytes(snapshot.rightPath), b);
        };
        check("vcsOursTheirs", "ours\n", "theirs\n");
        check("vcsBaseOurs", "First\nneedle\nthird\n", "ours\n");
        check("vcsBaseTheirs", "First\nneedle\nthird\n", "theirs\n");
        QCOMPARE(bytes(f.path(".git/index")), index);
        QVERIFY(f.command({"add", "old.txt"}));
        const auto stale = f.backend.compare(repo.value, "old.txt", Source::index(2), "old.txt", Source::index(3));
        QCOMPARE(stale.error.code, ErrorCode::StaleSource);
        QVERIFY(!stale.value.lifetime);
    }

    void staleAdditions_data()
    {
        QTest::addColumn<bool>("staged");
        QTest::newRow("untracked-then-staged") << false;
        QTest::newRow("staged-then-unstaged") << true;
    }
    void staleAdditions()
    {
        QFETCH(bool, staged);
        Fixture f;
        QVERIFY(f.init() && f.write("added.txt", ""));
        if (staged) QVERIFY(f.command({"add", "added.txt"}));
        VcsView view(f.root.path());
        view.setMode(staged ? VcsView::Staged : VcsView::Index);
        QSignalSpy opened(&view, &VcsView::compareRequested);
        QSignalSpy errors(&view, &VcsView::errorOccurred);
        auto *files = view.findChild<QTreeWidget *>("vcsChanges");
        auto *compare = view.findChild<QPushButton *>("vcsCompare");
        QTRY_COMPARE_WITH_TIMEOUT(files->topLevelItemCount(), 1, 12000);
        compare->click();
        QTRY_COMPARE_WITH_TIMEOUT(opened.count(), 1, 10000);
        QCOMPARE(errors.count(), 0);
        if (staged) QVERIFY(f.command({"rm", "--cached", "added.txt"}));
        else QVERIFY(f.command({"add", "added.txt"}) && f.write("added.txt", "edited\n"));
        const auto index = bytes(f.path(".git/index"));
        compare->click();
        QTRY_COMPARE_WITH_TIMEOUT(errors.count(), 1, 10000);
        QVERIFY(errors.first().at(0).toString().contains("Refresh"));
        QCOMPARE(opened.count(), 1);
        QCOMPARE(bytes(f.path(".git/index")), index);
    }

    void intentToAddStillOpens()
    {
        Fixture f;
        QVERIFY(f.init() && f.write("pending.txt", "planned\n") && f.command({"add", "-N", "pending.txt"}));
        VcsView view(f.root.path());
        view.setMode(VcsView::Index);
        QSignalSpy opened(&view, &VcsView::compareRequested);
        auto *files = view.findChild<QTreeWidget *>("vcsChanges");
        QTRY_COMPARE_WITH_TIMEOUT(files->topLevelItemCount(), 1, 12000);
        view.findChild<QPushButton *>("vcsCompare")->click();
        QTRY_COMPARE_WITH_TIMEOUT(opened.count(), 1, 10000);
        const auto snapshot = qvariant_cast<Comparison>(opened.takeFirst().at(0));
        QCOMPARE(bytes(snapshot.leftPath), QByteArray());
        QCOMPARE(bytes(snapshot.rightPath), QByteArray("planned\n"));
    }

    void incompleteBlameText()
    {
        Fixture f;
        QVERIFY(f.init() && f.write("old.txt", QByteArray::fromHex("61e282")) && f.commit("Incomplete"));
        BlameView view(f.path("old.txt"));
        QSignalSpy errors(&view, &BlameView::errorOccurred);
        QTRY_COMPARE_WITH_TIMEOUT(errors.size(), 1, 12000);
        QVERIFY(errors.first().at(0).toString().contains("Incomplete UTF-8"));
        QCOMPARE(view.findChild<QTableView *>("blameLines")->model()->rowCount(), 0);
    }

    void logFilters()
    {
        Fixture f;
        QVERIFY(f.init() && f.diverge() && f.write("old.txt", "resolved") && f.commit("Merged"));
        const auto repo = f.backend.detectRepo(f.root.path());
        QVERIFY(repo.ok());
        LogQuery query;
        query.author = "review test";
        query.message = "theirs";
        const auto exact = f.backend.log(repo.value, query);
        QVERIFY(exact.ok() && exact.value.isEmpty());
        query.ignoreCase = true;
        QCOMPARE(f.backend.log(repo.value, query).value.size(), 1);
        query = {};
        query.mergesOnly = true;
        const auto merges = f.backend.log(repo.value, query);
        QCOMPARE(merges.value.size(), 1);
        QCOMPARE(merges.value.first().parents.size(), 2);
        query.mergesOnly = false;
        query.firstParent = true;
        QCOMPARE(f.backend.log(repo.value, query).value.size(), 3);
        query.skip = 1;
        query.limit = 1;
        const auto second = f.backend.log(repo.value, query);
        QCOMPARE(second.value.size(), 1);
        QCOMPARE(second.value.first().subject, QString("Ours"));
    }

    void historySnapshotsAndReports()
    {
        Fixture f;
        QVERIFY(f.init() && f.rename());
        const auto original = bytes(f.path("new.txt"));
        QVERIFY(f.write("new.txt", "staged\n") && f.command({"add", "new.txt"}) && f.write("new.txt", "working\n"));
        VcsView view(f.root.path());
        view.setMode(VcsView::History);
        QSignalSpy opened(&view, &VcsView::compareRequested);
        auto *files = view.findChild<QTreeWidget *>("vcsChanges");
        QTRY_COMPARE_WITH_TIMEOUT(files->topLevelItemCount(), 1, 15000);
        QCOMPARE(files->currentItem()->text(1), QString("old.txt"));
        const auto check = [&](const QString &name, const QByteArray &target) {
            action(view, name)->trigger();
            QTRY_COMPARE_WITH_TIMEOUT(opened.count(), 1, 12000);
            const auto snapshot = qvariant_cast<Comparison>(opened.takeFirst().at(0));
            QCOMPARE(bytes(snapshot.leftPath), original);
            QCOMPARE(bytes(snapshot.rightPath), target);
        };
        check("vcsHistoryWorking", "working\n");
        check("vcsHistoryIndex", "staged\n");
        action(view, "vcsCopyCommit")->trigger();
        const auto head = f.backend.detectRepo(f.root.path()).value.head;
        QCOMPARE(QApplication::clipboard()->text(), head);
        action(view, "vcsCopyMessage")->trigger();
        QVERIFY(QApplication::clipboard()->text().contains("Long body"));
        chooseReport(f.path("commits.json"));
        action(view, "vcsExportHistory")->trigger();
        const auto history = QJsonDocument::fromJson(bytes(f.path("commits.json"))).object();
        QCOMPARE(history.value("commits").toArray().size(), 2);
        QCOMPARE(history.value("revision").toString(), head);
        action(view, "vcsFilterAuthor")->trigger();
        QCOMPARE(view.findChild<QLineEdit *>("vcsHistoryAuthorFilter")->text(), QString("<review@example.invalid>"));
        QTRY_COMPARE_WITH_TIMEOUT(files->topLevelItemCount(), 1, 15000);
        auto *list = view.findChild<QTreeWidget *>("vcsCommits");
        QCOMPARE(list->topLevelItemCount(), 2);
        view.findChild<QLineEdit *>("vcsHistoryMessageFilter")->setText("LONG BODY");
        view.findChild<QPushButton *>("vcsApplyHistoryFilters")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 12000);
        QCOMPARE(list->topLevelItemCount(), 0);
        action(view, "vcsHistoryIgnoreCase")->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(files->topLevelItemCount(), 1, 12000);
        QCOMPARE(list->topLevelItemCount(), 1);
        action(view, "vcsHistoryFirstParent")->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(files->topLevelItemCount(), 1, 12000);
        QCOMPARE(list->topLevelItemCount(), 1);
        action(view, "vcsHistoryMerges")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 12000);
        QCOMPARE(list->topLevelItemCount(), 0);
    }

    void pathFiltersAndReports()
    {
        Fixture f;
        QVERIFY(f.init() && f.rename());
        QVERIFY(f.write("new.txt", "modified\n") && QDir(f.root.path()).mkdir("Folder") && f.write("Folder/New.cpp", "one"));
        VcsView view(f.root.path());
        auto *files = view.findChild<QTreeWidget *>("vcsChanges");
        auto *path = view.findChild<QLineEdit *>("vcsChangePathFilter");
        QTRY_COMPARE_WITH_TIMEOUT(files->topLevelItemCount(), 2, 12000);
        path->setText("folder");
        action(view, "vcsCopyVisible")->trigger();
        QCOMPARE(QApplication::clipboard()->text(), QString("Folder/New.cpp"));
        action(view, "vcsFileNameOnly")->trigger();
        QVERIFY(files->topLevelItem(0)->isHidden() && files->topLevelItem(1)->isHidden());
        path->setText("New");
        QVERIFY(!files->topLevelItem(0)->isHidden() && !files->topLevelItem(1)->isHidden());
        action(view, "vcsMatchCase")->trigger();
        QVERIFY(files->topLevelItem(0)->isHidden() && !files->topLevelItem(1)->isHidden());
        action(view, "vcsClearFilters")->trigger();
        action(view, "vcsHideUntracked")->trigger();
        QVERIFY(!files->topLevelItem(0)->isHidden() && files->topLevelItem(1)->isHidden());
        files->setCurrentItem(files->topLevelItem(0));
        action(view, "vcsCopyPath")->trigger();
        QCOMPARE(QApplication::clipboard()->text(), QString("new.txt"));
        chooseReport(f.path("changes.json"));
        action(view, "vcsExportChanges")->trigger();
        const auto changes = QJsonDocument::fromJson(bytes(f.path("changes.json"))).object().value("changes").toArray();
        QCOMPARE(changes.size(), 1);
        QCOMPARE(changes.first().toObject().value("path").toString(), QString("new.txt"));
        view.setMode(VcsView::Revisions);
        QTRY_VERIFY_WITH_TIMEOUT(!view.isBusy(), 12000);
        view.findChild<QToolButton *>("vcsSwapRevisions")->click();
        QCOMPARE(view.findChild<QLineEdit *>("vcsLeftRevision")->text(), QString("HEAD"));
        QCOMPARE(view.findChild<QLineEdit *>("vcsRightRevision")->text(), QString("HEAD~1"));
        QCOMPARE(files->topLevelItem(0)->text(1), QString("old.txt"));
    }

    void blameSearchAndSnapshots()
    {
        Fixture f;
        QVERIFY(f.init() && f.rename());
        const auto original = bytes(f.path("new.txt"));
        QVERIFY(f.write("new.txt", "working\n"));
        BlameView view(f.path("new.txt"));
        QSignalSpy opened(&view, &BlameView::compareRequested);
        auto *table = view.findChild<QTableView *>("blameLines");
        auto *fold = view.findChild<QCheckBox *>("blameFoldBlocks");
        QTRY_COMPARE_WITH_TIMEOUT(table->model()->rowCount(), 4, 15000);
        fold->setChecked(true);
        QCOMPARE(table->model()->rowCount(), 2);
        view.findChild<QLineEdit *>("blameFindText")->setText("needle");
        action(view, "blameFindNext")->trigger();
        action(view, "blameCopyLocation")->trigger();
        QVERIFY(QApplication::clipboard()->text().endsWith(":old.txt:2"));
        action(view, "blameFindNext")->trigger();
        action(view, "blameCopyLine")->trigger();
        QCOMPARE(QApplication::clipboard()->text(), QString("NEEDLE"));
        action(view, "blameFindPrevious")->trigger();
        action(view, "blameMatchCase")->trigger();
        action(view, "blameFindNext")->trigger();
        action(view, "blameCopyLine")->trigger();
        QCOMPARE(QApplication::clipboard()->text(), QString("needle"));
        const auto check = [&](const QString &name, const QByteArray &target) {
            action(view, name)->trigger();
            QTRY_COMPARE_WITH_TIMEOUT(opened.count(), 1, 12000);
            const auto snapshot = qvariant_cast<Comparison>(opened.takeFirst().at(0));
            QCOMPARE(bytes(snapshot.leftPath), QByteArray("First\nneedle\nthird\n"));
            QCOMPARE(bytes(snapshot.rightPath), target);
        };
        check("blameCompareWorking", "working\n");
        check("blameCompareLoaded", original);
        action(view, "blameOnlyOriginalPath")->trigger();
        QCOMPARE(table->model()->rowCount(), 1);
        chooseReport(f.path("blame.json"));
        action(view, "blameExport")->trigger();
        const auto lines = QJsonDocument::fromJson(bytes(f.path("blame.json"))).object().value("lines").toArray();
        QCOMPARE(lines.size(), 3);
        QCOMPARE(lines.at(1).toObject().value("text").toString(), QString("needle"));
        action(view, "blameResetFilters")->trigger();
        QCOMPARE(table->model()->rowCount(), 2);
        QTimer::singleShot(0, [] {
            auto *dialog = qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
            dialog->setIntValue(4);
            dialog->accept();
        });
        action(view, "blameGoToLine")->trigger();
        action(view, "blameOnlyCommit")->trigger();
        QCOMPARE(table->model()->rowCount(), 1);
        action(view, "blameCopyLine")->trigger();
        QCOMPARE(QApplication::clipboard()->text(), QString("NEEDLE"));
        action(view, "blameResetFilters")->trigger();
        QTimer::singleShot(0, [] {
            auto *dialog = qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
            dialog->setTextValue("initial");
            dialog->accept();
        });
        action(view, "blameSummary")->trigger();
        QCOMPARE(table->model()->rowCount(), 1);
        QVERIFY(!table->currentIndex().isValid());
    }
};

int main(int argc, char **argv)
{
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    ReviewTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_review.moc"
