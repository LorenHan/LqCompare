#include <QtTest>
#include <QAction>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTreeView>
#include <QTreeWidget>
#include "foldercompareview.h"
#include "foldermergeview.h"
#include "foldermergesession.h"
#include "syncpreviewdialog.h"

using namespace LqCompare;

namespace {
struct Fixture {
    QTemporaryDir temp;
    QString left = temp.filePath("left");
    QString right = temp.filePath("right");
    QString base = temp.filePath("base");
    QString backup = temp.filePath("backups");
    Fixture()
    {
        QDir().mkpath(left);
        QDir().mkpath(right);
        QDir().mkpath(base);
    }
};

bool put(const QString &path, const QByteArray &bytes)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

QJsonDocument clipboardJson()
{
    return QJsonDocument::fromJson(QApplication::clipboard()->text().toUtf8());
}
}

class FolderReview : public QObject {
    Q_OBJECT
private slots:
    void restoreGuard();
    void exclusionScope();
    void compareFilters();
    void compareEvidence();
    void staleActivation();
    void mergeReview();
    void blockedMergeEntries();
    void syncReview();
    void readonlyWarning();
    void syncOptions();
};

void FolderReview::restoreGuard()
{
    Fixture f;
    const QString target = f.right + "/file";
    QVERIFY(put(f.left + "/file", "new"));
    QVERIFY(put(target, "old"));
    Sync::Options options;
    options.mode = Sync::Mode::Mirror;
    const auto plan = Sync::preview(f.left, f.right, options);
    QVERIFY2(plan.executable(), qPrintable(plan.error));
    Sync::Executor executor(f.backup);
    const auto report = executor.execute(plan, {Sync::confirmationDigest(plan), true, false});
    QCOMPARE(report.succeededCount(), 1);
    const auto result = report.items.first();
    QVERIFY(result.hasVerifiedBackup());
    QVERIFY(executor.restoreBackup(result));
    QCOMPARE(readFile(target), QByteArray("old"));

    // 模拟提交后、采集校验指纹前，用户已写入独立内容。
    QVERIFY(put(target, "user"));
    auto raced = result;
    raced.outcome = Sync::Outcome::Failed;
    raced.resultingTarget = Sync::preview(f.left, f.right, options).items.first().right;
    QVERIFY(!raced.hasVerifiedBackup());
    QVERIFY(!executor.restoreBackup(raced));
    QCOMPARE(readFile(target), QByteArray("user"));
    QVERIFY(QFile::remove(target));
    raced.resultingTarget = {};
    QVERIFY(!executor.restoreBackup(raced));
    QVERIFY(!QFileInfo::exists(target));
}

void FolderReview::exclusionScope()
{
    Fixture f;
    QVERIFY(put(f.right + QStringLiteral("/cafe\u0301/keep"), "original"));
    Sync::Options options;
    options.mode = Sync::Mode::Mirror;
    options.excludedPaths << QStringLiteral("caf\u00e9/keep");
    const auto plan = Sync::preview(f.left, f.right, options);
    QVERIFY2(plan.executable(), qPrintable(plan.error));
    QCOMPARE(plan.items.size(), 2);
    QCOMPARE(plan.items.first().reasonCode, QString("deletion-protected"));
    QCOMPARE(plan.items.last().reasonCode, QString("excluded"));
    QCOMPARE(Sync::summarize(plan).deletions, 0);
}

void FolderReview::compareFilters()
{
    Fixture f;
    QVERIFY(put(f.left + "/nested/one.TXT", "xyz"));
    QVERIFY(put(f.right + "/nested/one.TXT", "xyZ"));
    QVERIFY(put(f.left + "/root.tar.gz", "abc"));
    QVERIFY(put(f.right + "/root.tar.gz", "a"));
    QVERIFY(put(f.left + "/empty", ""));
    FolderCompareView view;
    view.setResult(Folder::compare(f.left, f.right));
    auto *query = view.findChild<QLineEdit *>("folderPathFilter");
    auto *mode = view.findChild<QComboBox *>("folderMatchMode");
    auto *review = view.findChild<QComboBox *>("folderReviewFilter");
    auto *matchCase = view.findChild<QCheckBox *>("folderMatchCase");
    auto *invert = view.findChild<QCheckBox *>("folderInvertMatch");
    auto *copy = view.findChild<QAction *>("folderCopyResultsJson");
    QVERIFY(query && mode && review && matchCase && invert && copy);
    QSignalSpy rescan(&view, &FolderCompareView::rescanRequested);
    mode->setCurrentText("Exact name");
    query->setText("one");
    QCOMPARE(view.visibleDifferenceCount(), 0);
    query->setText("one.txt");
    QCOMPARE(view.visibleDifferenceCount(), 1);
    matchCase->setChecked(true);
    QCOMPARE(view.visibleDifferenceCount(), 0);
    mode->setCurrentText("Name wildcard");
    query->setText("o?e.*");
    QCOMPARE(view.visibleDifferenceCount(), 1);
    copy->trigger();
    auto rows = clipboardJson().array();
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows.first().toObject().value("path").toString(), QString("nested/one.TXT"));
    QCOMPARE(rows.first().toObject().value("firstDifference").toString(), QString("2"));
    mode->setCurrentText("Extension");
    query->setText("tar.gz");
    QCOMPARE(view.visibleDifferenceCount(), 1);
    invert->setChecked(true);
    QCOMPARE(view.visibleDifferenceCount(), 2);
    auto *select = view.findChild<QAction *>("folderSelectFiles");
    auto *flip = view.findChild<QAction *>("folderInvertFiles");
    QVERIFY(select && flip);
    select->trigger();
    QCOMPARE(view.leftTree()->selectionModel()->selectedRows().size(), 2);
    view.resetDisplayFilters();
    QCOMPARE(view.visibleDifferenceCount(), 3);
    QCOMPARE(view.leftTree()->selectionModel()->selectedRows().size(), 2);
    QVERIFY(!invert->isChecked() && !matchCase->isChecked() && query->text().isEmpty());
    review->setCurrentText("Equal size, bytes differ");
    QCOMPARE(view.visibleDifferenceCount(), 1);
    review->setCurrentText("Different sizes");
    copy->trigger();
    QCOMPARE(clipboardJson().array().first().toObject().value("path").toString(), QString("root.tar.gz"));
    review->setCurrentText("Empty files");
    copy->trigger();
    QCOMPARE(clipboardJson().array().first().toObject().value("path").toString(), QString("empty"));
    select->trigger();
    QCOMPARE(view.leftTree()->selectionModel()->selectedRows().size(), 1);
    review->setCurrentIndex(0);
    flip->trigger();
    QCOMPARE(view.leftTree()->selectionModel()->selectedRows().size(), 2);
    QCOMPARE(view.rightTree()->selectionModel()->selectedRows().size(), 0);
    QVERIFY(rescan.isEmpty());
}

void FolderReview::compareEvidence()
{
    Folder::Result result;
    Folder::Entry sample;
    sample.left.kind = sample.right.kind = Folder::Kind::File;
    sample.left.info.exists = sample.right.info.exists = true;
    sample.left.info.size = sample.right.info.size = 8;
    sample.relativePath = "partial";
    sample.contentEvidence = Folder::ContentEvidence::Partial;
    sample.timeRelation = Folder::TimeRelation::LeftNewer;
    result.entries.append(sample);
    sample.relativePath = "Case";
    sample.nameCaseDifference = true;
    sample.contentEvidence = Folder::ContentEvidence::ByteIdentical;
    sample.timeRelation = Folder::TimeRelation::RightNewer;
    result.entries.append(sample);
    Folder::Entry link;
    link.relativePath = "link";
    link.left.kind = Folder::Kind::SymbolicLink;
    link.left.info.exists = true;
    result.entries.append(link);
    FolderCompareView view;
    view.setResult(result);
    auto *review = view.findChild<QComboBox *>("folderReviewFilter");
    auto *copy = view.findChild<QAction *>("folderCopyResultsJson");
    QVERIFY(review && copy);
    const auto matches = [review, copy](const QString &filter) {
        review->setCurrentText(filter);
        copy->trigger();
        QStringList paths;
        for (const auto &row : clipboardJson().array()) paths << row.toObject().value("path").toString();
        return paths;
    };
    QCOMPARE(matches("Partially compared"), QStringList{"partial"});
    QCOMPARE(matches("Newer on left"), QStringList{"partial"});
    QCOMPARE(matches("Newer on right"), QStringList{"Case"});
    QCOMPARE(matches("Name case differs"), QStringList{"Case"});
    QCOMPARE(matches("Symbolic links"), QStringList{"link"});
    QCOMPARE(matches("Files").size(), 2);
    QVERIFY(matches("Folders").isEmpty());
}

void FolderReview::staleActivation()
{
    Fixture f;
    QVERIFY(put(f.left + "/a", "a"));
    QVERIFY(put(f.right + "/a", "b"));
    FolderCompareView view;
    view.setResult(Folder::compare(f.left, f.right));
    auto *tree = view.leftTree();
    const auto index = tree->model()->index(0, 0);
    QSignalSpy opened(&view, &FolderCompareView::compareFilesRequested);
    view.setScanning(true);
    tree->activated(index);
    QCOMPARE(opened.count(), 0);
    view.setScanning(false);
    tree->activated(index);
    QCOMPARE(opened.count(), 1);
    QVERIFY(QFile::remove(f.right + "/a"));
    tree->activated(index);
    QCOMPARE(opened.count(), 1);
}

void FolderReview::mergeReview()
{
    Fixture f;
    for (const auto &name : {"/d/a", "/d/b"}) {
        QVERIFY(put(f.left + name, "left"));
        QVERIFY(put(f.right + name, "right"));
        QVERIFY(put(f.base + name, "base"));
    }
    QVERIFY(put(f.base + "/deleted", "base"));
    QVERIFY(put(f.right + "/deleted", "changed"));
    FolderMergeSession session(f.base, f.left, f.right, f.temp.filePath("output"));
    QWidget parent;
    auto *view = qobject_cast<FolderMergeView *>(session.createWidget(&parent));
    QVERIFY(view && session.open());
    QTRY_VERIFY(!session.isScanning());
    auto *find = view->findChild<QLineEdit *>("folderMergeFind");
    auto *review = view->findChild<QComboBox *>("folderMergeReview");
    auto *next = view->findChild<QPushButton *>("folderMergeNextConflict");
    auto *previous = view->findChild<QPushButton *>("folderMergePreviousConflict");
    auto *left = view->findChild<QLineEdit *>("folderMergeLeftPath");
    auto *useLeft = view->findChild<QPushButton *>("folderMergeTakeLeft");
    auto *revert = view->findChild<QPushButton *>("folderMergeRevertPaths");
    auto *tree = view->findChild<QTreeWidget *>("folderMergeTree");
    QVERIFY(find && review && next && previous && left && useLeft && revert && tree);
    review->setCurrentText("Delete / modify");
    next->click();
    QCOMPARE(view->selectedPath(), QString("deleted"));
    review->setCurrentText("Text merge candidates");
    QVERIFY(view->selectedPath().isEmpty());
    next->click();
    QCOMPARE(view->selectedPath(), QString("d/a"));
    previous->click();
    QCOMPARE(view->selectedPath(), QString("d/b"));
    find->setText("D/A");
    QVERIFY(view->selectedPath().isEmpty());
    next->click();
    QCOMPARE(view->selectedPath(), QString("d/a"));
    QVERIFY(tree->currentItem()->parent()->isExpanded());
    left->setText(f.base);
    QVERIFY(!useLeft->isEnabled());
    revert->click();
    QCOMPARE(left->text(), f.left);
    QVERIFY(useLeft->isEnabled());
    useLeft->click();
    QVERIFY(view->selectedPath().isEmpty());
    review->setCurrentText("Manual decisions");
    auto *folder = tree->topLevelItem(0);
    QVERIFY(!folder->isHidden() && !folder->child(0)->isHidden());
    tree->setCurrentItem(folder);
    QVERIFY(!useLeft->isEnabled());
    tree->setCurrentItem(folder->child(0));
    QVERIFY(useLeft->isEnabled());
    view->findChild<QPushButton *>("folderMergeIgnore")->click();
    review->setCurrentText("Ignored items");
    QVERIFY(!tree->topLevelItem(0)->child(0)->isHidden());
    QCOMPARE(session.plan().manualCount(), 1);
    QVERIFY(!QFileInfo::exists(session.outputPath()));
}

void FolderReview::blockedMergeEntries()
{
    Fixture f;
    QVERIFY(put(f.base + "/d/file", "base"));
    QVERIFY(put(f.right + "/d/file", "changed"));
    FolderMergeSession session(f.base, f.left, f.right, f.temp.filePath("output"));
    QWidget parent;
    auto *view = qobject_cast<FolderMergeView *>(session.createWidget(&parent));
    QVERIFY(view && session.open());
    QTRY_VERIFY(!session.isScanning());
    auto *review = view->findChild<QComboBox *>("folderMergeReview");
    auto *next = view->findChild<QPushButton *>("folderMergeNextConflict");
    QVERIFY(review && next);
    review->setCurrentText("Blocked by parent");
    next->click();
    QCOMPARE(view->selectedPath(), QString("d/file"));
    QVERIFY(session.setDecision("d", FolderMerge::Decision::TakeRight));
    QVERIFY(!next->isEnabled());
    QVERIFY(view->selectedPath().isEmpty());
}

void FolderReview::syncReview()
{
    Fixture f;
    QVERIFY(put(f.left + "/pair", "new"));
    QVERIFY(put(f.right + "/pair", "old"));
    QVERIFY(put(f.left + "/new", "added"));
    QVERIFY(put(f.right + "/old", "retained"));
    SyncPreviewDialog dialog;
    QVERIFY(dialog.setExecutor(std::make_shared<Sync::Executor>(f.backup)));
    Sync::Options options;
    options.mode = Sync::Mode::Mirror;
    dialog.setDirectories(f.left, f.right);
    dialog.setOptions(options);
    QVERIFY(dialog.startPreview());
    QTRY_VERIFY(!dialog.isBusy());
    QVERIFY2(dialog.hasValidPlan(), qPrintable(dialog.statusText()));
    auto *keep = dialog.findChild<QAction *>("syncUncheckDeletes");
    auto *preserve = dialog.findChild<QAction *>("syncUncheckOverwrites");
    auto *copy = dialog.findChild<QAction *>("syncCopyPlanJson");
    auto *plan = dialog.findChild<QTreeWidget *>("syncPlanTree");
    QVERIFY(keep && preserve && copy && plan);
    bool warning = false;
    for (QTreeWidgetItemIterator it(plan); *it; ++it)
        if ((*it)->text(1) == "pair") warning = (*it)->text(5).contains("Same size") && !(*it)->icon(0).isNull();
    QVERIFY(warning);
    keep->trigger();
    QCOMPARE(Sync::summarize(dialog.currentPlan()).deletions, 0);
    QCOMPARE(Sync::summarize(dialog.currentPlan()).copies, 2);
    preserve->trigger();
    QCOMPARE(Sync::summarize(dialog.currentPlan()).copies, 1);
    copy->trigger();
    const auto rows = clipboardJson().object().value("items").toArray();
    QCOMPARE(rows.size(), 3);
    for (const auto &row : rows)
        QCOMPARE(row.toObject().value("selected").toBool(), row.toObject().value("path").toString() == "new");
    dialog.setConfirmationHandler([](auto kind, const QString &) {
        return kind == SyncPreviewDialog::ConfirmationKind::Execute;
    });
    QVERIFY(dialog.executePlan());
    QTRY_VERIFY(!dialog.isBusy());
    QCOMPARE(dialog.lastReport().succeededCount(), 1);
    QCOMPARE(readFile(f.right + "/pair"), QByteArray("old"));
    QCOMPARE(readFile(f.right + "/old"), QByteArray("retained"));
    QCOMPARE(readFile(f.right + "/new"), QByteArray("added"));
    auto *path = dialog.findChild<QLineEdit *>("syncReportPath");
    auto *problems = dialog.findChild<QCheckBox *>("syncReportProblems");
    auto *report = dialog.findChild<QTreeWidget *>("syncReportTree");
    auto *json = dialog.findChild<QPushButton *>("syncCopyReportJson");
    QVERIFY(path && problems && report && json);
    path->setText("NEW");
    QCOMPARE(report->topLevelItemCount(), 3);
    for (int i = 0; i < report->topLevelItemCount(); ++i)
        QCOMPARE(report->topLevelItem(i)->isHidden(), report->topLevelItem(i)->text(1) != "new");
    problems->setChecked(true);
    for (int i = 0; i < report->topLevelItemCount(); ++i) QVERIFY(report->topLevelItem(i)->isHidden());
    json->click();
    QCOMPARE(clipboardJson().object().value("items").toArray().size(), 3);
    QCOMPARE(clipboardJson().object().value("succeeded").toInt(), 1);
}

void FolderReview::readonlyWarning()
{
    Fixture f;
    const auto target = f.right + "/readonly";
    QVERIFY(put(f.left + "/readonly", "source"));
    QVERIFY(put(target, "old"));
    const auto permissions = QFile::permissions(target);
    QVERIFY(QFile::setPermissions(target, QFileDevice::ReadOwner | QFileDevice::ReadUser));
    SyncPreviewDialog dialog;
    Sync::Options options;
    options.mode = Sync::Mode::Mirror;
    dialog.setDirectories(f.left, f.right);
    dialog.setOptions(options);
    QVERIFY(dialog.startPreview());
    QTRY_VERIFY(!dialog.isBusy());
    QVERIFY(QFile::setPermissions(target, permissions));
    auto *plan = dialog.findChild<QTreeWidget *>("syncPlanTree");
    QVERIFY(plan && plan->topLevelItemCount() == 1);
    auto *row = plan->topLevelItem(0)->child(0);
    QVERIFY(row && row->text(5).contains("Read-only") && !row->icon(0).isNull());
    QCOMPARE(readFile(target), QByteArray("old"));
}

void FolderReview::syncOptions()
{
    Fixture f;
    SyncPreviewDialog dialog;
    Sync::Options options;
    for (int i = 0; i < 5000; ++i) options.excludedPaths << QString("keep/%1").arg(i);
    dialog.setOptions(options);
    QCOMPARE(dialog.options().excludedPaths, options.excludedPaths);
    options.excludedPaths.clear();
    options.deletion = static_cast<Sync::Deletion>(555);
    dialog.setDirectories(f.left, f.right);
    dialog.setOptions(options);
    QCOMPARE(dialog.options().deletion, options.deletion);
    QVERIFY(dialog.startPreview());
    QTRY_VERIFY(!dialog.isBusy());
    QVERIFY(!dialog.hasValidPlan());
}

QTEST_MAIN(FolderReview)
#include "tst_folderreview.moc"
