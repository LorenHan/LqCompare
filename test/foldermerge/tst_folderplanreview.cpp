#include "foldermergesession.h"
#include "foldermergeview.h"

#include <QtTest>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTreeWidget>

using namespace LqCompare;
using namespace LqCompare::FolderMerge;

namespace {
bool put(const QString &path, const QByteArray &text)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(text) == text.size();
}

struct Fixture {
    QTemporaryDir temp;
    Paths paths{temp.filePath("base"), temp.filePath("left"), temp.filePath("right"), temp.filePath("out")};
    bool conflict() const
    {
        return put(paths.base + "/src/item", "original")
            && put(paths.left + "/src/item", "left")
            && put(paths.right + "/src/item", "right");
    }
};

QTreeWidgetItem *itemAtPath(QTreeWidget *tree, const QString &path)
{
    for (QTreeWidgetItemIterator it(tree); *it; ++it)
        if ((*it)->data(0, Qt::UserRole).toString() == path) return *it;
    return nullptr;
}
}

class FolderPlanReview : public QObject {
    Q_OBJECT
private slots:
    void failedPathEditsPreserveChoices();
    void invalidTextHandoff_data();
    void invalidTextHandoff();
    void cannotImplicitlyOverwriteManualChoices();
    void escapedPreview();
    void sourceChanges();
    void modifiedAmongNewDirectories();
    void verifyMissingSide();
    void noBaseAndPartialScans();
};

void FolderPlanReview::failedPathEditsPreserveChoices()
{
    Fixture f;
    QVERIFY(f.conflict());
    const auto &p = f.paths;
    FolderMergeSession session(p.base, p.left, p.right, p.output);
    QVERIFY(session.open());
    QTRY_VERIFY(!session.isScanning());
    QVERIFY(session.setDecision("src/item", Decision::TakeRight));
    QSignalSpy changed(&session, &FolderMergeSession::pathsChanged);
    const QString before = session.plan().previewText();
    QString error;
    QVERIFY(!session.setPaths(p.base, p.left + "/missing", p.right, p.output, &error, true));
    QVERIFY(!error.isEmpty());
    QVERIFY(!session.setPaths(p.base + "/missing", p.left, p.right, p.output, &error, true));
    QVERIFY(!session.setPaths(p.base, p.left, p.right, {}, &error, true));
    QVERIFY(!session.setPaths(p.base, p.left, p.right, p.base + "/src/item", &error, true));
    QCOMPARE(session.plan().previewText(), before);
    QCOMPARE(session.leftPath(), p.left);
    QCOMPARE(changed.count(), 0);
    QVERIFY(session.isDirty());
}

void FolderPlanReview::invalidTextHandoff_data()
{
    QTest::addColumn<QString>("location");
    QTest::newRow("output-is-file") << QString("out");
    QTest::newRow("parent-is-file") << QString("out/src");
    QTest::newRow("target-is-directory") << QString("out/src/item/keep");
    QTest::newRow("base-changed") << QString("base/src/item");
    QTest::newRow("left-changed") << QString("left/src/item");
    QTest::newRow("right-changed") << QString("right/src/item");
}

void FolderPlanReview::invalidTextHandoff()
{
    QFETCH(QString, location);
    Fixture f;
    QVERIFY(f.conflict());
    const auto &p = f.paths;
    FolderMergeSession session(p.base, p.left, p.right, p.output);
    QVERIFY(session.open());
    QTRY_VERIFY(!session.isScanning());
    QSignalSpy requests(&session, &FolderMergeSession::textMergeRequested);
    QString error;
    QVERIFY2(session.requestTextMerge("src/item", &error), qPrintable(error));
    QCOMPARE(requests.count(), 1);
    QVERIFY(!QFileInfo::exists(p.output));
    const QString path = f.temp.filePath(location);
    QVERIFY(put(path, "changed after scan"));
    QVERIFY(!session.requestTextMerge("src/item", &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(requests.count(), 1);
    QFile check(path);
    QVERIFY(check.open(QIODevice::ReadOnly));
    QCOMPARE(check.readAll(), QByteArray("changed after scan"));
    QVERIFY(!session.isDirty());
}

void FolderPlanReview::cannotImplicitlyOverwriteManualChoices()
{
    Fixture f;
    QVERIFY(f.conflict());
    Plan plan = buildPlan(f.paths);
    QVERIFY(setDecision(plan, "src/item", Decision::TakeRight));
    const QString before = plan.previewText();
    QString error;
    QVERIFY(!setDecision(plan, "src", Decision::TakeLeft, static_cast<DirectoryPolicy>(99), &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(plan.previewText(), before);
}

void FolderPlanReview::escapedPreview()
{
    Plan plan;
    Entry entry;
    entry.relativePath = QStringLiteral("a\u2028b\u2029c\u0085d");
    plan.entries.append(entry);
    QVERIFY(plan.previewText().contains("a\\u2028b\\u2029c\\u0085d"));
}

void FolderPlanReview::sourceChanges()
{
    Fixture f;
    const auto &p = f.paths;
    QVERIFY(f.conflict());
    for (const QString &root : {p.left, p.base, p.right}) {
        QVERIFY(put(root + "/src/unchanged", "same"));
        QVERIFY(put(root + "/src/left", root == p.left ? "changed" : "old"));
        QVERIFY(put(root + "/src/right", root == p.right ? "changed" : "old"));
        QVERIFY(put(root + "/src/common", root == p.base ? "before" : "after"));
    }
    QVERIFY(put(p.base + "/src/removed", "content"));
    QVERIFY(put(p.left + "/src/removed", "content"));
    QVERIFY(put(p.base + "/src/both-removed", "content"));
    QVERIFY(put(p.left + "/src/new", "first"));
    QVERIFY(put(p.right + "/src/new", "second"));
    QVERIFY(put(p.base + "/docs", "text"));
    QVERIFY(put(p.left + "/docs", "text"));
    QVERIFY(put(p.right + "/docs/help", "help"));
    Plan plan = buildPlan(p);
    QVERIFY(plan.complete);
    QCOMPARE(plan.find("src/unchanged")->origin, Origin::Unchanged);
    QCOMPARE(plan.find("src/left")->origin, Origin::LeftOnly);
    QCOMPARE(plan.find("src/left")->decision, Decision::TakeLeft);
    QCOMPARE(plan.find("src/right")->origin, Origin::RightOnly);
    QCOMPARE(plan.find("src/right")->decision, Decision::TakeRight);
    QCOMPARE(plan.find("src/common")->origin, Origin::BothSame);
    QCOMPARE(plan.find("src/item")->origin, Origin::BothDifferent);
    QCOMPARE(plan.find("src/new")->origin, Origin::BothDifferent);
    QCOMPARE(plan.find("src/removed")->decision, Decision::Delete);
    QCOMPARE(plan.find("src/both-removed")->decision, Decision::Delete);
    QCOMPARE(plan.find("docs")->conflict, Conflict::Type);
    QVERIFY(plan.find("docs/help")->blockedByAncestor);
    for (const auto &name : {"src/unchanged", "src/new", "src/removed", "src/both-removed", "docs", "docs/help"})
        QVERIFY(!plan.find(name)->modifiedFile());
    for (const auto &name : {"src/left", "src/right", "src/common", "src/item"})
        QVERIFY(plan.find(name)->modifiedFile());
    QVERIFY(setDecision(plan, "src/item", Decision::TakeBase));
    QCOMPARE(plan.find("src/item")->origin, Origin::BothDifferent);
    QVERIFY(plan.find("src/item")->modifiedFile());
    QVERIFY(setDecision(plan, "docs", Decision::TakeRight));
    QVERIFY(!plan.find("docs/help")->blockedByAncestor);
    QVERIFY(!QFileInfo::exists(p.output));
}

void FolderPlanReview::modifiedAmongNewDirectories()
{
    Fixture f;
    const auto &p = f.paths;
    for (int i = 0; i < 250; ++i)
        QVERIFY(put(p.left + QString("/generated/batch-%1/result.json").arg(i), "{}\n"));
    for (const QString &root : {p.left, p.base, p.right}) {
        QVERIFY(put(root + "/src/cache/store.cpp", root == p.left ? "return 21;" : "return 11;"));
        QVERIFY(put(root + "/src/cache/check.cpp", root == p.right ? "if (valid)" : "if (ok)"));
        QVERIFY(put(root + "/src/config/settings.ini", root == p.base ? "size=4" : "size=8"));
        QVERIFY(put(root + "/src/config/defaults.ini", "mode=auto"));
        QVERIFY(put(root + "/docs/release.md", QFileInfo(root).fileName().toUtf8()));
    }
    QVERIFY(put(p.base + "/docs/draft.md", "chapter one"));
    QVERIFY(put(p.right + "/docs/draft.md", "chapter two"));
    QVERIFY(put(p.base + "/docs/removed.md", "no longer needed"));
    QVERIFY(put(p.left + "/docs/removed.md", "no longer needed"));
    QVERIFY(put(p.left + "/tools", "command"));
    QVERIFY(put(p.right + "/tools/helper", "command"));
    FolderMergeSession session(p.base, p.left, p.right, p.output);
    QWidget container;
    auto *view = session.createWidget(&container);
    QVERIFY(session.open());
    QTRY_VERIFY_WITH_TIMEOUT(!session.isScanning(), 30000);
    QVERIFY(session.plan().complete);
    auto *tree = view->findChild<QTreeWidget *>("folderMergeTree");
    auto *review = view->findChild<QComboBox *>("folderMergeReview");
    auto *count = view->findChild<QLabel *>("folderMergeCount");
    auto *preview = view->findChild<QPushButton *>("folderMergePreview");
    auto *find = view->findChild<QLineEdit *>("folderMergeFind");
    QVERIFY(tree && review && count && preview && find);
    tree->collapseAll();
    review->setCurrentText("Modified files vs base");
    QCOMPARE(count->text(), QString("Matches 5 · Conflicts 2"));
    QVERIFY(itemAtPath(tree, "src/cache")->isExpanded());
    QVERIFY(itemAtPath(tree, "src")->isExpanded());
    QVERIFY(itemAtPath(tree, "generated")->isHidden());
    QVERIFY(itemAtPath(tree, "docs/removed.md")->isHidden());
    QVERIFY(itemAtPath(tree, "src/config/defaults.ini")->isHidden());
    QVERIFY(!itemAtPath(tree, "docs/draft.md")->isHidden());
    tree->setCurrentItem(itemAtPath(tree, "src/cache/store.cpp"));
    if (!qEnvironmentVariableIsEmpty("LQCOMPARE_CAPTURE_REVIEW")) {
        view->resize(1320, 850);
        container.resize(view->size());
        container.show();
        QCoreApplication::processEvents();
        QVERIFY(view->grab().save("folder-merge-review.png"));
    }
    QString filtered, full;
    QTimer::singleShot(0, view, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog) return;
        auto *editor = dialog->findChild<QPlainTextEdit *>("folderMergePreviewText");
        auto *toggle = dialog->findChild<QCheckBox *>("folderMergePreviewFiltered");
        if (editor && editor->isReadOnly() && toggle && toggle->isChecked()) {
            filtered = editor->toPlainText();
            toggle->setChecked(false);
            full = editor->toPlainText();
        }
        dialog->reject();
    });
    preview->click();
    QVERIFY(filtered.contains("Filtered preview (5 of "));
    QVERIFY(filtered.contains("src/cache/store.cpp"));
    QVERIFY(filtered.contains("Modified on left"));
    QVERIFY(!filtered.contains("defaults.ini"));
    QVERIFY(!filtered.contains("generated/batch-"));
    QVERIFY(full.contains("generated/batch-249/result.json"));
    review->setCurrentIndex(0);
    QVERIFY(!itemAtPath(tree, "src")->isExpanded());
    review->setCurrentText("Added since base");
    QCOMPARE(count->text(), QString("Matches 503 · Conflicts 2"));
    review->setCurrentText("Removed since base");
    QCOMPARE(count->text(), QString("Matches 2 · Conflicts 1"));
    review->setCurrentText("Type conflicts");
    QCOMPARE(count->text(), QString("Matches 1 · Conflicts 1"));
    find->setText("src/cache/");
    review->setCurrentText("Changed on left only");
    QCOMPARE(count->text(), QString("Matches 1 · Conflicts 0"));
    QVERIFY(itemAtPath(tree, "src/cache/check.cpp")->isHidden());
    review->setCurrentText("Changed on right only");
    QVERIFY(itemAtPath(tree, "src/cache/store.cpp")->isHidden());
    find->setText(".ini");
    review->setCurrentText("Identical changes");
    QCOMPARE(count->text(), QString("Matches 1 · Conflicts 0"));
    find->setText(".md");
    review->setCurrentText("Different changes");
    QCOMPARE(count->text(), QString("Matches 2 · Conflicts 2"));
    QVERIFY(!QFileInfo::exists(p.output));
}

void FolderPlanReview::verifyMissingSide()
{
#ifdef Q_OS_WIN
    // Qt 5 在 Windows 使用离屏插件展示消息框时会访问空系统菜单。
    if (QApplication::platformName() != QStringLiteral("windows"))
        QSKIP("Use QT_QPA_PLATFORM=windows to exercise native confirmation buttons.");
#endif
    Fixture f;
    QVERIFY(f.conflict());
    const auto &p = f.paths;
    QVERIFY(put(p.base + "/src/readme", "before"));
    QVERIFY(put(p.right + "/src/readme", "after"));
    FolderMergeSession session(p.base, p.left, p.right, p.output);
    QWidget container;
    auto *view = session.createWidget(&container);
    QVERIFY(session.open());
    QTRY_VERIFY(!session.isScanning());
    auto *tree = view->findChild<QTreeWidget *>("folderMergeTree");
    auto *takeLeft = view->findChild<QPushButton *>("folderMergeTakeLeft");
    QVERIFY(tree && takeLeft);
    QString message;
    auto choose = [&](const QString &path, QMessageBox::StandardButton answer) {
        message.clear();
        tree->setCurrentItem(itemAtPath(tree, path));
        QTimer::singleShot(0, view, [&, answer] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box) return;
            if (box->defaultButton() == box->button(QMessageBox::Cancel))
                message = box->text() + box->informativeText();
            if (!qEnvironmentVariableIsEmpty("LQCOMPARE_CAPTURE_REVIEW") && answer == QMessageBox::Ok)
                box->grab().save("folder-merge-omit.png");
            box->button(answer)->click();
        });
        takeLeft->click();
    };
    choose("src", QMessageBox::Cancel);
    QVERIFY(message.contains("would be omitted") && message.contains("(1)"));
    QVERIFY(!session.isDirty());
    choose("src/readme", QMessageBox::Cancel);
    QVERIFY(message.contains("src/readme"));
    QCOMPARE(session.plan().find("src/readme")->decision, Decision::Unresolved);
    choose("src/readme", QMessageBox::Ok);
    QCOMPARE(session.plan().find("src/readme")->decision, Decision::Delete);
    QCOMPARE(session.plan().manualCount(), 1);
    QVERIFY(QFileInfo::exists(p.right + "/src/readme"));
    QVERIFY(!QFileInfo::exists(p.output));
}

void FolderPlanReview::noBaseAndPartialScans()
{
    Fixture f;
    QVERIFY(f.conflict());
    QVERIFY(put(f.paths.left + "/src/extra", "added"));
    Folder::Options options;
    options.maximumDepth = 0;
    const Plan partial = buildPlan(f.paths, options);
    QVERIFY(!partial.complete);
    for (const auto &entry : partial.entries) QCOMPARE(entry.origin, Origin::Unknown);
    f.paths.base.clear();
    const auto two = buildPlan(f.paths);
    QVERIFY(two.complete);
    for (const auto &entry : two.entries) QCOMPARE(entry.origin, Origin::Unknown);
    QVERIFY(two.find("src/extra")->changeLabel().isEmpty());
}

QTEST_MAIN(FolderPlanReview)
#include "tst_folderplanreview.moc"
