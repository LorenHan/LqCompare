#include <QtTest>
#include <cmath>
#include <limits>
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
#include "foldercomparesession.h"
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

bool putAt(const QString &path, const QByteArray &bytes, qint64 time)
{
    if (!put(path, bytes)) return false;
    QFile file(path);
    return file.open(QIODevice::ReadWrite)
        && file.setFileTime(QDateTime::fromMSecsSinceEpoch(time, Qt::UTC), QFileDevice::FileModificationTime);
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
    void searchBothActualPaths();
    void sortByDisplayedName();
    void modifiedFilesOnly();
    void sortByOriginalTime();
    void compareEvidence();
    void fullRecheckAfterQuickScan();
    void locateInsertionsAndAppends();
    void compareAcrossByteLimits();
    void exactPrefixLimit();
    void verifyMetadataFilters();
    void unscannedFoldersStayVisible();
    void emptyFolderScope();
    void staleActivation();
    void mergeReview();
    void blockedMergeEntries();
    void syncReview();
    void readonlyWarning();
    void syncOptions();
};

void FolderReview::fullRecheckAfterQuickScan()
{
    Fixture f;
    const qint64 time = 1712345678000LL;
    const QByteArray bytes(256 * 1024 + 1, 'x');
    QVERIFY(putAt(f.left + "/item.bin", bytes + "A", time));
    QVERIFY(putAt(f.right + "/item.bin", bytes + "B", time));
    QVERIFY(put(f.left + "/skip.txt", "left"));
    QVERIFY(put(f.right + "/skip.txt", "right"));
    FolderCompareSession session(f.left, f.right);
    std::unique_ptr<QWidget> widget(session.createWidget());
    Folder::Options options;
    options.scanMaskDeclaration = "*.BIN";
    options.nameCaseSensitivity = Qt::CaseInsensitive;
    options.compareContent = false;
    options.compareFirstBytes = 4096;
    options.timeToleranceMs = 5;
    QVERIFY(session.setComparisonOptions(options));
    auto *view = session.view();
    auto *content = view->findChild<QCheckBox *>("folderCompareContent");
    auto *prefix = view->findChild<QComboBox *>("folderByteLimit");
    auto *recheck = view->findChild<QPushButton *>("folderVerifyContent");
    auto *source = view->findChild<QLineEdit *>("folderLeftPath");
    auto *review = view->findChild<QComboBox *>("folderReviewFilter");
    QVERIFY(content && prefix && recheck && source && review);
    QVERIFY(!prefix->isEnabled());
    QSignalSpy finished(&session, &FolderCompareSession::scanFinished);
    QSignalSpy rescans(view, &FolderCompareView::rescanRequested);
    QVERIFY(session.open());
    QTRY_COMPARE(finished.count(), 1);
    QCOMPARE(session.result().entries.first().contentEvidence, Folder::ContentEvidence::NotCompared);
    review->setCurrentText("Unverified file pairs");
    QCOMPARE(review->currentText(), QString("Unverified file pairs"));
    QCOMPARE(view->visibleDifferenceCount(), 1);
    content->click();
    QTRY_COMPARE(finished.count(), 2);
    QVERIFY(prefix->isEnabled());
    QVERIFY(session.result().entries.first().partialComparison());
    QCOMPARE(view->visibleDifferenceCount(), 1);
    prefix->setCurrentText("First 64 KiB");
    QTRY_COMPARE(finished.count(), 3);
    QCOMPARE(session.resultOptions().compareFirstBytes, qint64(65536));
    source->setText(f.base);
    recheck->click();
    QTRY_COMPARE(finished.count(), 4);
    QCOMPARE(rescans.count(), 3);
    QCOMPARE(session.leftPath(), f.left);
    QCOMPARE(session.resultOptions().compareFirstBytes, qint64(0));
    QCOMPARE(session.resultOptions().scanMaskDeclaration, options.scanMaskDeclaration);
    QCOMPARE(session.resultOptions().nameCaseSensitivity, options.nameCaseSensitivity);
    QCOMPARE(session.resultOptions().timeToleranceMs, 5);
    QCOMPARE(session.result().entries.size(), 2);
    const auto &found = session.result().entries.first();
    QCOMPARE(found.firstDifference, qint64(bytes.size()));
    QCOMPARE(found.contentEvidence, Folder::ContentEvidence::ByteDifferent);
    QCOMPARE(found.timeRelation, Folder::TimeRelation::Same);
    QVERIFY(session.result().entries.last().excludedByMask);
    QCOMPARE(view->visibleDifferenceCount(), 0);
    review->setCurrentText("Equal size and time, bytes differ");
    QCOMPARE(view->visibleDifferenceCount(), 1);
    QVERIFY(putAt(f.right + "/item.bin", bytes + "A", time));
    recheck->click();
    QTRY_COMPARE(finished.count(), 5);
    QCOMPARE(session.result().entries.first().contentEvidence, Folder::ContentEvidence::ByteIdentical);
    QCOMPARE(view->visibleDifferenceCount(), 0);
}

void FolderReview::locateInsertionsAndAppends()
{
    Fixture f;
    const QByteArray firstBlock(256 * 1024, 'A');
    const QByteArray inserted = QByteArray("new line\n").repeated(4096);
    QVERIFY(put(f.left + "/append", firstBlock));
    QVERIFY(put(f.right + "/append", firstBlock + inserted));
    QVERIFY(put(f.left + "/empty", "start"));
    QVERIFY(put(f.right + "/empty", ""));
    QVERIFY(put(f.left + "/insert", firstBlock + "prefix\ntail\n"));
    QVERIFY(put(f.right + "/insert", firstBlock + "prefix\n" + inserted + "tail\n"));
    FolderCompareSession session(f.left, f.right);
    std::unique_ptr<QWidget> widget(session.createWidget());
    auto *recheck = widget->findChild<QPushButton *>("folderVerifyContent");
    auto *limit = widget->findChild<QComboBox *>("folderByteLimit");
    auto *review = widget->findChild<QComboBox *>("folderReviewFilter");
    auto *copy = widget->findChild<QAction *>("folderCopyResultsJson");
    QVERIFY(recheck && limit && review && copy);
    QSignalSpy finished(&session, &FolderCompareSession::scanFinished);
    QVERIFY(session.open());
    QTRY_COMPARE(finished.count(), 1);
    QCOMPARE(session.result().entries.size(), 3);
    for (const auto &entry : session.result().entries) {
        QCOMPARE(entry.status, Folder::Status::Different);
        QCOMPARE(entry.firstDifference, qint64(-1));
    }
    recheck->click();
    QTRY_COMPARE(finished.count(), 2);
    const QString locateKey = "folder.locateSizeDifferences";
    QVERIFY(session.sessionSettings()->value(locateKey).toBool());
    FolderCompareSession restored(f.left, f.right);
    QVERIFY(restored.sessionSettings()->setValue(locateKey, true));
    QVERIFY(restored.comparisonOptions().locateSizeDifferences);
    QVERIFY(restored.setComparisonOptions(Folder::Options()));
    QVERIFY(!restored.sessionSettings()->value(locateKey).isValid());
    const auto &entries = session.result().entries;
    QCOMPARE(entries.size(), 3);
    QCOMPARE(entries.at(0).firstDifference, qint64(firstBlock.size()));
    QCOMPARE(entries.at(1).firstDifference, qint64(0));
    QCOMPARE(entries.at(2).firstDifference, qint64(firstBlock.size() + 7));
    for (const auto &entry : entries) {
        QCOMPARE(entry.status, Folder::Status::Different);
        QCOMPARE(entry.contentEvidence, Folder::ContentEvidence::ByteDifferent);
    }
    review->setCurrentText("Only trailing bytes differ");
    copy->trigger();
    auto rows = clipboardJson().array();
    QCOMPARE(rows.size(), 2);
    QCOMPARE(rows.first().toObject().value("path").toString(), QString("append"));
    QCOMPARE(rows.last().toObject().value("path").toString(), QString("empty"));
    review->setCurrentText("Changed before shorter file ends");
    copy->trigger();
    rows = clipboardJson().array();
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows.first().toObject().value("path").toString(), QString("insert"));
    QCOMPARE(rows.first().toObject().value("firstDifference").toString(), QString::number(firstBlock.size() + 7));
    limit->setCurrentText("First 4 KiB");
    QTRY_COMPARE(finished.count(), 3);
    for (const auto &entry : session.result().entries) {
        QCOMPARE(entry.status, Folder::Status::Different);
        QCOMPARE(entry.firstDifference, qint64(-1));
        QCOMPARE(entry.contentEvidence, Folder::ContentEvidence::NotCompared);
    }
}

void FolderReview::compareAcrossByteLimits()
{
    Fixture f;
    const QList<int> offsets{0, 1, 4095, 4096, 4097, 65535, 65536, 65537,
                             262143, 262144, 262145, 1048575, 1048576, 1048577};
    for (int offset : offsets) {
        const QString path = "/" + QString::number(offset);
        const QByteArray common(offset, '\0');
        QVERIFY(put(f.left + path, common + "X"));
        QVERIFY(put(f.right + path, common + "Y"));
    }
    for (qint64 limit : {4096, 65536, 1048576, 0}) {
        Folder::Options options;
        options.compareFirstBytes = limit;
        const auto result = Folder::compare(f.left, f.right, options);
        QCOMPARE(result.entries.size(), offsets.size());
        for (const auto &entry : result.entries) {
            const qint64 offset = entry.relativePath.toLongLong();
            const bool partial = limit > 0 && offset >= limit;
            QCOMPARE(entry.firstDifference, partial ? qint64(-1) : offset);
            QCOMPARE(entry.status, partial ? Folder::Status::Unknown : Folder::Status::Different);
            QCOMPARE(entry.partialComparison(), partial);
        }
    }
}

void FolderReview::exactPrefixLimit()
{
    Fixture f;
    FolderCompareSession session(f.left, f.right);
    std::unique_ptr<QWidget> widget(session.createWidget());
    const QString key = "folder.compareFirstBytes";
    const qint64 precise = 9007199254740993LL;
    QVERIFY(session.sessionSettings()->setValue(key, precise));
    QCOMPARE(session.comparisonOptions().compareFirstBytes, precise);
    QCOMPARE(session.view()->options().compareFirstBytes, precise);
    const qint64 largest = std::numeric_limits<qint64>::max();
    QVERIFY(session.sessionSettings()->setValue(key, largest));
    QCOMPARE(session.view()->options().compareFirstBytes, largest);
    QString error;
    QVERIFY(session.sessionSettings()->setValue(key, std::numeric_limits<quint64>::max()));
    QVERIFY(!session.open(&error));
    QVERIFY(error.contains(key));
    QVERIFY(session.sessionSettings()->setValue(key, std::ldexp(1.0, 63)));
    QVERIFY(!session.open(&error));
    QVERIFY(error.contains(key));
}

void FolderReview::verifyMetadataFilters()
{
    Fixture f;
    const qint64 time = 1712345678000LL;
    QVERIFY(putAt(f.left + "/equal", "ab", time));
    QVERIFY(putAt(f.right + "/equal", "ac", time + 2));
    QVERIFY(putAt(f.left + "/newer", "ab", time));
    QVERIFY(putAt(f.right + "/newer", "ab", time + 3));
    QVERIFY(putAt(f.left + "/empty", "", time));
    QVERIFY(putAt(f.right + "/empty", "", time + 2));
    Folder::Options options;
    options.timeToleranceMs = 2;
    FolderCompareView view;
    view.setResult(Folder::compare(f.left, f.right, options));
    auto *review = view.findChild<QComboBox *>("folderReviewFilter");
    auto *copy = view.findChild<QAction *>("folderCopyResultsJson");
    QVERIFY(review && copy);
    review->setCurrentText("Equal size and time, bytes differ");
    copy->trigger();
    auto rows = clipboardJson().array();
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows.first().toObject().value("path").toString(), QString("equal"));
    review->setCurrentText("Equal bytes, different times");
    copy->trigger();
    rows = clipboardJson().array();
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows.first().toObject().value("path").toString(), QString("newer"));
    options.timeToleranceMs = 3;
    view.setResult(Folder::compare(f.left, f.right, options));
    copy->trigger();
    QVERIFY(clipboardJson().array().isEmpty());
    options.compareTimestamps = false;
    view.setResult(Folder::compare(f.left, f.right, options));
    review->setCurrentText("Equal size and time, bytes differ");
    copy->trigger();
    QVERIFY(clipboardJson().array().isEmpty());
}

void FolderReview::unscannedFoldersStayVisible()
{
    Fixture f;
    QVERIFY(put(f.left + "/nonempty/nested", "item"));
    Folder::Options options;
    options.recursive = false;
    FolderCompareView view;
    view.setResult(Folder::compare(f.left, f.right, options));
    auto *hide = view.findChild<QCheckBox *>("folderHideEmpty");
    QVERIFY(hide);
    QCOMPARE(view.visibleDifferenceCount(), 1);
    hide->setChecked(true);
    QCOMPARE(view.visibleDifferenceCount(), 1);
}

void FolderReview::emptyFolderScope()
{
    Fixture f;
    QVERIFY(QDir().mkpath(f.left + "/both"));
    QVERIFY(QDir().mkpath(f.right + "/both"));
    QVERIFY(QDir().mkpath(f.left + "/single"));
    QVERIFY(put(f.left + "/masked/ignored.tmp", "item"));
    QVERIFY(put(f.left + "/Conflict", "item"));
    QVERIFY(QDir().mkpath(f.right + "/conflict"));
    Folder::Options options;
    options.scanMaskDeclaration = "-*.tmp";
    options.nameCaseSensitivity = Qt::CaseInsensitive;
    const auto result = Folder::compare(f.left, f.right, options);
    FolderCompareView view;
    view.setResult(result);
    auto *review = view.findChild<QComboBox *>("folderReviewFilter");
    auto *copy = view.findChild<QAction *>("folderCopyResultsJson");
    QVERIFY(review && copy);
    review->setCurrentText("Empty folders");
    copy->trigger();
    const auto rows = clipboardJson().array();
    QCOMPARE(rows.size(), 2);
    QCOMPARE(rows.first().toObject().value("path").toString(), QString("both"));
    QCOMPARE(rows.last().toObject().value("path").toString(), QString("single"));
    review->setCurrentText("Name case differs");
    copy->trigger();
    const auto conflicts = clipboardJson().array();
    QCOMPARE(conflicts.size(), 1);
    QCOMPARE(conflicts.first().toObject().value("leftPath").toString(), QString("Conflict"));
    QCOMPARE(conflicts.first().toObject().value("rightPath").toString(), QString("conflict"));
}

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

void FolderReview::searchBothActualPaths()
{
    Fixture f;
    QVERIFY(put(f.left + "/SRC/Main.TxT", "left"));
    QVERIFY(put(f.right + "/src/main.txt", "right"));
    QVERIFY(put(f.right + "/src/added.txt", ""));
    Folder::Options options;
    options.nameCaseSensitivity = Qt::CaseInsensitive;
    FolderCompareView view;
    const auto result = Folder::compare(f.left, f.right, options);
    QCOMPARE(result.entries.size(), 3);
    view.setResult(result);
    auto *query = view.findChild<QLineEdit *>("folderPathFilter");
    auto *mode = view.findChild<QComboBox *>("folderMatchMode");
    auto *review = view.findChild<QComboBox *>("folderReviewFilter");
    auto *matchCase = view.findChild<QCheckBox *>("folderMatchCase");
    auto *invert = view.findChild<QCheckBox *>("folderInvertMatch");
    auto *copy = view.findChild<QAction *>("folderCopyResultsJson");
    QVERIFY(query && mode && review && matchCase && invert && copy);
    QSignalSpy rescan(&view, &FolderCompareView::rescanRequested);
    review->setCurrentText("Files");
    matchCase->setChecked(true);
    query->setText("src/main.txt");
    QCOMPARE(view.visibleDifferenceCount(), 1);
    copy->trigger();
    const auto rows = clipboardJson().array();
    QCOMPARE(rows.size(), 1);
    const auto row = rows.first().toObject();
    QCOMPARE(row.value("path").toString(), QString("SRC/Main.TxT"));
    QCOMPARE(row.value("leftPath").toString(), QString("SRC/Main.TxT"));
    QCOMPARE(row.value("rightPath").toString(), QString("src/main.txt"));
    QVERIFY(row.value("nameCaseDifference").toBool());
    query->setText(QDir::toNativeSeparators("src/main.txt"));
    QCOMPARE(view.visibleDifferenceCount(), 1);
    query->setText("SRC/main.txt");
    QCOMPARE(view.visibleDifferenceCount(), 0);
    query->setText("src/added.txt");
    QCOMPARE(view.visibleDifferenceCount(), 1);
    copy->trigger();
    const auto added = clipboardJson().array().first().toObject();
    QVERIFY(!added.contains("leftPath"));
    QCOMPARE(added.value("rightPath").toString(), QString("src/added.txt"));
    query->setText("SRC/added.txt");
    QCOMPARE(view.visibleDifferenceCount(), 0);
    mode->setCurrentText("Exact name");
    query->setText("main.txt");
    QCOMPARE(view.visibleDifferenceCount(), 1);
    invert->setChecked(true);
    copy->trigger();
    QCOMPARE(clipboardJson().array().first().toObject(), added);
    invert->setChecked(false);
    mode->setCurrentText("Name wildcard");
    query->setText("m?in.*");
    QCOMPARE(view.visibleDifferenceCount(), 1);
    mode->setCurrentText("Extension");
    query->setText(".txt");
    QCOMPARE(view.visibleDifferenceCount(), 2);
    query->setText("TxT");
    QCOMPARE(view.visibleDifferenceCount(), 1);
    QVERIFY(rescan.isEmpty());
}

void FolderReview::sortByDisplayedName()
{
    Fixture f;
    QVERIFY(put(f.left + "/Z.txt", "left"));
    QVERIFY(put(f.left + "/a.txt", "left"));
    QVERIFY(put(f.right + "/z.txt", "right"));
    QVERIFY(put(f.right + "/A.txt", "right"));
    Folder::Options options;
    options.nameCaseSensitivity = Qt::CaseInsensitive;
    FolderCompareView view;
    view.setResult(Folder::compare(f.left, f.right, options));
    auto *model = view.leftTree()->model();
    QCOMPARE(model->rowCount(), 2);
    view.leftTree()->sortByColumn(0, Qt::AscendingOrder);
    QCOMPARE(model->index(0, 0).data().toString(), QString("Z.txt"));
    view.rightTree()->sortByColumn(4, Qt::AscendingOrder);
    QCOMPARE(model->index(0, 4).data().toString(), QString("A.txt"));
    QCOMPARE(model->index(0, 0).data().toString(), QString("a.txt"));
}

void FolderReview::modifiedFilesOnly()
{
    Fixture f;
    QVERIFY(put(f.left + "/src/value.txt", "value = 1"));
    QVERIFY(put(f.right + "/src/value.txt", "value = 2"));
    QVERIFY(put(f.left + "/empty", ""));
    QVERIFY(put(f.right + "/empty", "new"));
    QVERIFY(put(f.left + "/same", "same"));
    QVERIFY(put(f.right + "/same", "same"));
    QVERIFY(put(f.left + "/removed", "old"));
    QVERIFY(put(f.right + "/added", "added"));
    QVERIFY(put(f.left + "/type", "file"));
    QVERIFY(QDir().mkpath(f.right + "/type"));
    FolderCompareView view;
    view.setResult(Folder::compare(f.left, f.right));
    auto *review = view.findChild<QComboBox *>("folderReviewFilter");
    auto *copy = view.findChild<QAction *>("folderCopyResultsJson");
    QVERIFY(review && copy);
    review->setCurrentText("Modified files");
    QCOMPARE(view.visibleDifferenceCount(), 2);
    copy->trigger();
    const auto rows = clipboardJson().array();
    QCOMPARE(rows.size(), 2);
    QCOMPARE(rows.at(0).toObject().value("path").toString(), QString("empty"));
    QCOMPARE(rows.at(1).toObject().value("path").toString(), QString("src/value.txt"));
    view.selectAllDifferences();
    QCOMPARE(view.leftTree()->selectionModel()->selectedRows().size(), 2);
    Folder::Options options;
    options.compareFirstBytes = 2;
    view.setResult(Folder::compare(f.left, f.right, options));
    QCOMPARE(view.visibleDifferenceCount(), 1);
    QVERIFY(put(f.right + "/empty", ""));
    view.setResult(Folder::compare(f.left, f.right));
    QCOMPARE(view.visibleDifferenceCount(), 1);
    copy->trigger();
    QCOMPARE(clipboardJson().array().first().toObject().value("path").toString(), QString("src/value.txt"));
}

void FolderReview::sortByOriginalTime()
{
    Folder::Result result;
    constexpr qint64 epoch = 1700000000000000000LL;
    for (int i = 0; i < 3; ++i) {
        Folder::Entry entry;
        entry.relativePath = QString("file-%1").arg(i);
        entry.left.info.name = entry.right.info.name = entry.relativePath;
        entry.left.kind = entry.right.kind = Folder::Kind::File;
        entry.left.info.exists = entry.right.info.exists = true;
        entry.left.info.lastModified = Files::FileTime::fromNanosecondsSinceEpoch(epoch + 2 - i);
        entry.right.info.lastModified = Files::FileTime::fromNanosecondsSinceEpoch(epoch + i);
        entry.status = Folder::Status::Same;
        entry.contentEvidence = Folder::ContentEvidence::ByteIdentical;
        result.entries.append(entry);
    }
    FolderCompareView view;
    view.setResult(result);
    auto *model = view.leftTree()->model();
    view.leftTree()->sortByColumn(2, Qt::AscendingOrder);
    QCOMPARE(model->index(0, 0).data().toString(), QString("file-2"));
    view.rightTree()->sortByColumn(6, Qt::AscendingOrder);
    QCOMPARE(model->index(0, 0).data().toString(), QString("file-0"));
    auto *copy = view.findChild<QAction *>("folderCopyResultsJson");
    QVERIFY(copy);
    copy->trigger();
    const auto row = clipboardJson().array().first().toObject();
    QCOMPARE(row.value("leftModifiedNs").toString(), QString::number(epoch + 2));
    QCOMPARE(row.value("rightModifiedNs").toString(), QString::number(epoch));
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
