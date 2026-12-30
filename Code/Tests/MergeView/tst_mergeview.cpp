#include <QtTest>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QListWidget>
#include <QLineEdit>
#include <QFile>
#include "../Support/savefilepickerdriver.h"
#include "../Support/finddialogdriver.h"
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QToolBar>
#include "textmergesession.h"
#include "commandactionbinder.h"

using namespace LqCompare;
using Merge::Resolution;
namespace {
bool writeFile(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}
QByteArray readFile(const QString &path)
{
    QFile file(path); file.open(QIODevice::ReadOnly); return file.readAll();
}
struct Fixture {
    QTemporaryDir directory;
    QString base = directory.filePath("base.txt"), left = directory.filePath("left.txt"),
        right = directory.filePath("right.txt"), output = directory.filePath("merged.txt");
    bool write(const QByteArray &b, const QByteArray &l, const QByteArray &r) {
        return writeFile(base,b) && writeFile(left,l) && writeFile(right,r);
    }
};
QVector<int> conflicts(const TextMergeSession &s)
{
    QVector<int> indexes;
    for (int i=0; i<s.mergeResult().blocks.size(); ++i)
        if (s.mergeResult().blocks[i].kind == Merge::Kind::Conflict) indexes << i;
    return indexes;
}
bool clickMergeSourceLine(QPlainTextEdit *editor, int line, int column)
{
    const auto block = editor->document()->findBlockByNumber(line);
    if (!block.isValid()) return false;
    QTextCursor cursor(block);
    cursor.setPosition(block.position() + qMin(column, block.length() - 1));
    const QPoint point = editor->cursorRect(cursor).center();
    if (!editor->viewport()->rect().contains(point)
        || editor->cursorForPosition(point).position() != cursor.position()) return false;
    QTest::mouseClick(editor->viewport(), Qt::LeftButton, Qt::NoModifier, point);
    return editor->textCursor().position() == cursor.position();
}
void verifyRanges(const TextMergeSession &s)
{
    int start=0;
    for (const auto &range:s.outputRanges()) { QCOMPARE(range.start,start); QVERIFY(range.length>=0); start+=range.length; }
    QCOMPARE(start,s.outputText().size());
}
}
class MergeViewTests : public QObject {
    Q_OBJECT
private slots:
    void init() { CommandRegistry::instance().clear(); }
    void cleanup() { CommandRegistry::instance().clear(); }
    void automaticMergeSavesWithoutEditing();
    void unresolvedSaveProtected();
    void choices_data();
    void choices();
    void mixedEolCombinedChoiceDoesNotDropBlankLine();
    void adjacentMixedEolAutoMergeIsResolvable();
    void editsAndDecisionsShareUndo();
    void navigationSkipsResolved();
    void editAcrossBlocksKeepsRanges();
    void selectingFirstBlockPreservesLaterManualEdits();
    void emptyInputsCanProduceOutput();
    void structuralEndOfFileConflict();
    void zeroWidthConflictAndMissingFinalNewline();
    void eolAndEncodingArePreserved();
    void externalChangeAndInputProtection();
    void standaloneSaveWithEmptyOutputPath();
    void savePickerHandlesFocusedFilename();
    void outputSelectionKeepsConfirmedDestinationSnapshot_data();
    void outputSelectionKeepsConfirmedDestinationSnapshot();
    void reselectingMergeOutputThroughParentAliasKeepsProtection();
    void reloadDoesNotAcceptExternalOutputChange();
    void failedReloadPreservesResult();
    void twoWayMode();
    void invalidInputs();
    void viewAndTyping();
    void typingAndPasteKeepCaretConflict_data();
    void typingAndPasteKeepCaretConflict();
    void explicitNavigationWinsOverPendingCursorRefresh();
    void plainCaretNavigationStillSelectsBlocks();
    void sourceCaretSelectsDecisionTarget_data();
    void sourceCaretSelectsDecisionTarget();
    void sourceCaretDoesNotUseStaleDecision_data();
    void sourceCaretDoesNotUseStaleDecision();
    void sameSourceCaretClickSelectsItsBlock();
    void typingIntoEmptyConflictKeepsSelection();
    void pasteIntoZeroWidthConflictPreservesItsOwnership();
    void typingKeepsNonbreakingSpaceInMergeOutput();
    void activePaneFindPreservesMergeDecisions_data();
    void activePaneFindPreservesMergeDecisions();
    void localShortcutsCanBeDelegated();
    void standaloneShortcutsExecuteOnce();
    void globalShortcutsExecuteOnce_data();
    void globalShortcutsExecuteOnce();
};
void MergeViewTests::automaticMergeSavesWithoutEditing()
{
    Fixture f; QVERIFY(f.write("a\nb\nc\n","A\nb\nc\n","a\nb\nC\n"));
    TextMergeSession s(f.base,f.left,f.right,f.output);
    QString error; QVERIFY2(s.open(&error),qPrintable(error));
    QCOMPARE(s.typeId(),QString("text-merge")); QCOMPARE(s.unresolvedCount(),0);
    QCOMPARE(s.outputText(),QString("A\nb\nC\n")); QVERIFY(s.canSave());
    QVERIFY2(s.save(&error),qPrintable(error)); QVERIFY(!s.isDirty());
    QCOMPARE(readFile(f.output),QByteArray("A\nb\nC\n"));
    QCOMPARE(readFile(f.base),QByteArray("a\nb\nc\n"));
    QCOMPARE(readFile(f.left),QByteArray("A\nb\nc\n"));
    QCOMPARE(readFile(f.right),QByteArray("a\nb\nC\n"));
    verifyRanges(s);
}
void MergeViewTests::unresolvedSaveProtected()
{
    Fixture f; QVERIFY(f.write("base\n","left\n","right\n"));
    QVERIFY(writeFile(f.output,"existing output\n"));
    TextMergeSession s(f.base,f.left,f.right,f.output); QVERIFY(s.open());
    QString error; QVERIFY(!s.save(&error)); QVERIFY(error.contains("1 unresolved"));
    QCOMPARE(readFile(f.output),QByteArray("existing output\n"));
    QCOMPARE(s.outputText(),QString("base\n"));
    QVERIFY(s.setOutputText("hand merged\n")); QCOMPARE(s.unresolvedCount(),1);
    QVERIFY(!s.save(&error));
    QVERIFY(s.markCurrentResolved(true)); QCOMPARE(s.unresolvedCount(),0);
    QVERIFY(s.save()); QCOMPARE(readFile(f.output),QByteArray("hand merged\n"));
    QVERIFY(s.markCurrentResolved(false)); QCOMPARE(s.unresolvedCount(),1);
    QVERIFY(!s.save()); QCOMPARE(readFile(f.output),QByteArray("hand merged\n"));
}
void MergeViewTests::choices_data()
{
    QTest::addColumn<int>("choice"); QTest::addColumn<QString>("expected");
    QTest::newRow("left") << int(Resolution::Left) << QString("left\n");
    QTest::newRow("right") << int(Resolution::Right) << QString("right\n");
    QTest::newRow("base") << int(Resolution::Base) << QString("base\n");
    QTest::newRow("left-right") << int(Resolution::LeftThenRight) << QString("left\nright\n");
    QTest::newRow("right-left") << int(Resolution::RightThenLeft) << QString("right\nleft\n");
}
void MergeViewTests::choices()
{
    QFETCH(int,choice); QFETCH(QString,expected);
    Fixture f; QVERIFY(f.write("base\n","left\n","right\n"));
    TextMergeSession s(f.base,f.left,f.right,f.output); QVERIFY(s.open());
    QVERIFY(s.resolveCurrent(static_cast<Resolution>(choice)));
    QCOMPARE(s.outputText(),expected); QCOMPARE(s.unresolvedCount(),0); verifyRanges(s);
    s.undo(); QCOMPARE(s.outputText(),QString("base\n")); QCOMPARE(s.unresolvedCount(),1);
    s.redo(); QCOMPARE(s.outputText(),expected); QCOMPARE(s.unresolvedCount(),0);
    QVERIFY(s.save()); QCOMPARE(readFile(f.output),expected.toUtf8());
}
void MergeViewTests::mixedEolCombinedChoiceDoesNotDropBlankLine()
{
    Fixture f; QVERIFY(f.write("base\n", "left\r", "\n"));
    TextMergeSession session(f.base, f.left, f.right, f.output);
    QVERIFY(session.open());
    QCOMPARE(session.unresolvedCount(), 1);
    const auto before = session.outputText();
    QString error;
    QVERIFY(!session.resolveCurrent(Resolution::LeftThenRight, &error));
    QVERIFY(error.contains(QStringLiteral("line endings")));
    QCOMPARE(session.outputText(), before);
    QCOMPARE(session.unresolvedCount(), 1);
    verifyRanges(session);
    QVERIFY(!QFile::exists(f.output));

    QVERIFY(session.resolveCurrent(Resolution::Left));
    QCOMPARE(session.outputText(), QStringLiteral("left\n"));
    QCOMPARE(session.unresolvedCount(), 0);
    verifyRanges(session);
    QVERIFY(session.save());
    QCOMPARE(readFile(f.output), QByteArray("left\r"));
}

void MergeViewTests::adjacentMixedEolAutoMergeIsResolvable()
{
    for (const auto choice : {Resolution::Left, Resolution::Right}) {
        Fixture f;
        QVERIFY(f.write("A\nB\nC\nD\n", "A\rB\nC\nleft-only\n", "A\n\nC\nD\n"));
        TextMergeSession session(f.base, f.left, f.right, f.output);
        QVERIFY(session.open());
        QCOMPARE(session.unresolvedCount(), 1);
        QCOMPARE(session.outputText(), QStringLiteral("A\nB\nC\nleft-only\n"));
        verifyRanges(session);
        QVERIFY(!session.save());
        QVERIFY(!QFile::exists(f.output));

        QVERIFY(session.resolveCurrent(choice));
        verifyRanges(session);
        QCOMPARE(session.unresolvedCount(), 0);
        QVERIFY(session.save());
        QCOMPARE(readFile(f.output), choice == Resolution::Left
                 ? QByteArray("A\rB\nC\nleft-only\n")
                 : QByteArray("A\n\nC\nleft-only\n"));
    }
}

void MergeViewTests::editsAndDecisionsShareUndo()
{
    Fixture f; QVERIFY(f.write("a\ncommon\nb\n","left-a\ncommon\nleft-b\n","right-a\ncommon\nright-b\n"));
    TextMergeSession s(f.base,f.left,f.right,f.output); QVERIFY(s.open());
    const auto ids=conflicts(s); QCOMPARE(ids.size(),2);
    QVERIFY(s.resolveBlock(ids[0],Resolution::Left));
    const QString decision=s.outputText();
    QVERIFY(s.setOutputText("custom-a\ncommon edited\nb\n"));
    const QString manual=s.outputText();
    QVERIFY(s.resolveBlock(ids[1],Resolution::Right));
    QCOMPARE(s.outputText(),QString("custom-a\ncommon edited\nright-b\n")); verifyRanges(s);
    s.undo(); QCOMPARE(s.outputText(),manual); QCOMPARE(s.unresolvedCount(),1);
    s.undo(); QCOMPARE(s.outputText(),decision);
    s.undo(); QCOMPARE(s.outputText(),QString("a\ncommon\nb\n")); QCOMPARE(s.unresolvedCount(),2);
    s.redo(); s.redo(); s.redo();
    QCOMPARE(s.outputText(),QString("custom-a\ncommon edited\nright-b\n")); verifyRanges(s);
}
void MergeViewTests::navigationSkipsResolved()
{
    Fixture f; QVERIFY(f.write("a\n-\nb\n-\nc\n","A\n-\nB\n-\nC\n","AA\n-\nBB\n-\nCC\n"));
    TextMergeSession s(f.base,f.left,f.right,f.output); QVERIFY(s.open());
    const auto ids=conflicts(s); QCOMPARE(ids.size(),3); QCOMPARE(s.currentBlock(),ids[0]);
    QVERIFY(s.resolveBlock(ids[1],Resolution::Left)); s.nextConflict(); QCOMPARE(s.currentBlock(),ids[2]);
    s.nextConflict(); QCOMPARE(s.currentBlock(),ids[2]); QVERIFY(s.statusText().contains("No later"));
    s.previousConflict(); QCOMPARE(s.currentBlock(),ids[0]);
    s.selectBlock(ids[1]); QCOMPARE(s.currentBlock(),ids[1]);
}
void MergeViewTests::editAcrossBlocksKeepsRanges()
{
    Fixture f; QVERIFY(f.write("a\nmid\nb\nend\n","A\nmid\nB\nend\n","AA\nmid\nBB\nend\n"));
    TextMergeSession s(f.base,f.left,f.right,f.output); QVERIFY(s.open());
    const auto ids=conflicts(s); QCOMPARE(ids.size(),2);
    QVERIFY(s.setOutputText("replacement\nend\n")); verifyRanges(s);
    QString error;
    QVERIFY(!s.resolveBlock(ids[0],Resolution::Left,&error));
    QVERIFY(error.contains("joined content"));
    QVERIFY(s.resolveBlock(ids[1],Resolution::Right)); verifyRanges(s);
    QVERIFY(s.outputText().contains("replacement\n")); QVERIFY(s.outputText().contains("BB\n"));
    QVERIFY(s.outputText().endsWith("end\n"));
    s.undo(); QCOMPARE(s.outputText(),QString("replacement\nend\n")); verifyRanges(s);
}
void MergeViewTests::selectingFirstBlockPreservesLaterManualEdits()
{
    Fixture f; QVERIFY(f.write("a\ncommon\nb\n","left-a\ncommon\nleft-b\n","right-a\ncommon\nright-b\n"));
    TextMergeSession s(f.base,f.left,f.right,f.output); QVERIFY(s.open());
    const auto ids=conflicts(s); QCOMPARE(ids.size(),2);
    QVERIFY(s.resolveBlock(ids[0],Resolution::Left));
    QVERIFY(s.setOutputText("custom-a\ncommon edited\nb\n"));
    QVERIFY(s.resolveBlock(ids[0],Resolution::Left));
    QCOMPARE(s.outputText(),QString("left-a\ncommon edited\nb\n")); verifyRanges(s);
}
void MergeViewTests::emptyInputsCanProduceOutput()
{
    Fixture f; QVERIFY(f.write("","",""));
    TextMergeSession s(f.base,f.left,f.right,f.output); QVERIFY(s.open());
    QVERIFY(s.setOutputText("created\n")); verifyRanges(s);
    QVERIFY(s.save()); QCOMPARE(readFile(f.output),QByteArray("created\n"));
    s.undo(); QCOMPARE(s.outputText(),QString());
}
void MergeViewTests::structuralEndOfFileConflict()
{
    Fixture f; QVERIFY(f.write("A\nB\n","A","A\nB\nR\n"));
    TextMergeSession s(f.base,f.left,f.right,f.output); QVERIFY(s.open());
    QCOMPARE(s.unresolvedCount(),1); verifyRanges(s);
    QVERIFY(s.resolveCurrent(Resolution::Right));
    QCOMPARE(s.outputText(),QString("A\nB\nR\n")); verifyRanges(s);
    QVERIFY(s.resolveCurrent(Resolution::Left)); QCOMPARE(s.outputText(),QString("A")); verifyRanges(s);
    s.undo(); QCOMPARE(s.outputText(),QString("A\nB\nR\n"));
}
void MergeViewTests::zeroWidthConflictAndMissingFinalNewline()
{
    Fixture f; QVERIFY(f.write("","left","right"));
    TextMergeSession s(f.base,f.left,f.right,f.output); QVERIFY(s.open()); QCOMPARE(s.outputText(),QString());
    QVERIFY(s.resolveCurrent(Resolution::LeftThenRight)); QCOMPARE(s.outputText(),QString("left\nright")); verifyRanges(s);
    s.undo(); QVERIFY(s.resolveCurrent(Resolution::RightThenLeft)); QCOMPARE(s.outputText(),QString("right\nleft"));
    QVERIFY(s.save()); QCOMPARE(readFile(f.output),QByteArray("right\nleft"));
}
void MergeViewTests::eolAndEncodingArePreserved()
{
    Fixture f; QVERIFY(f.write(QByteArray::fromHex("efbbbf")+"a\r\nb\r\n","A\r\nb\r\n","a\r\nB\n"));
    TextMergeSession s(f.base,f.left,f.right,f.output); QVERIFY(s.open()); QCOMPARE(s.unresolvedCount(),0);
    QVERIFY(s.save()); QCOMPARE(readFile(f.output),QByteArray::fromHex("efbbbf")+"A\r\nB\n");
}
void MergeViewTests::standaloneSaveWithEmptyOutputPath()
{
    struct RestoreDialogs {
        bool old = QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        ~RestoreDialogs() { QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, old); }
    } restore;
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    Fixture f;
    QVERIFY(f.write("base\n", "left\n", "right\n"));
    TextMergeSession session(f.base, f.left, f.right, {});
    QVERIFY(session.open());
    QVERIFY(session.resolveCurrent(Resolution::Left));
    QVERIFY(session.setOutputText(QStringLiteral("standalone merge\n")));
    QVERIFY(session.outputPath().isEmpty());
    QWidget owner;
    auto *view = session.createWidget(&owner);
    QVERIFY(view);
    owner.show();
    auto *save = view->findChild<QAction *>(QStringLiteral("mergeSave"));
    QVERIFY(save && save->isEnabled());
    const auto picker = TestSupport::saveNewFileThroughPicker(f.output, [&] { save->trigger(); });
    QVERIFY2(picker.ok(), qPrintable(picker.diagnostic));
    QCOMPARE(readFile(f.output), QByteArray("standalone merge\n"));
    QCOMPARE(session.outputPath(), f.output);
    QVERIFY(!session.isDirty());
    QCOMPARE(readFile(f.base), QByteArray("base\n"));
    QCOMPARE(readFile(f.left), QByteArray("left\n"));
    QCOMPARE(readFile(f.right), QByteArray("right\n"));
}

void MergeViewTests::savePickerHandlesFocusedFilename()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString initialDir = directory.filePath(QStringLiteral("initial"));
    const QString outputDir = directory.filePath(QStringLiteral("destination"));
    QVERIFY(QDir().mkpath(initialDir));
    QVERIFY(QDir().mkpath(outputDir));
    const QString target = QDir(outputDir).filePath(QStringLiteral("ordinary output.txt"));

    QFileDialog dialog;
    dialog.setOption(QFileDialog::DontUseNativeDialog);
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setFileMode(QFileDialog::AnyFile);
    dialog.setDirectory(initialDir);
    dialog.setModal(true);
    dialog.show();
    dialog.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&dialog));
    auto *fileName = dialog.findChild<QLineEdit *>(QStringLiteral("fileNameEdit"));
    QVERIFY(fileName && fileName->isVisible() && fileName->isEnabled());
    fileName->clear();
    fileName->setFocus(Qt::OtherFocusReason);
    QTRY_VERIFY(fileName->hasFocus());
    QVERIFY(fileName->text().isEmpty());
    QCOMPARE(dialog.selectedFiles().size(), 1);
    QVERIFY(QFileInfo(dialog.selectedFiles().first()).isDir());
    auto *box = dialog.findChild<QDialogButtonBox *>();
    auto *save = box ? box->button(QDialogButtonBox::Save) : nullptr;
    QVERIFY(save && !save->isEnabled());

    // Real focused filename field: Qt 5.15 selectFile() on a visible
    // dialog deliberately leaves this edit unchanged. The driver must
    // enter the filename as a user would, and accept only the exact file.
    bool focusedInModalLoop = false;
    const auto picker = TestSupport::saveNewFileThroughPicker(target, [&] {
        QTimer::singleShot(0, &dialog, [&] {
            fileName->setFocus(Qt::OtherFocusReason);
            focusedInModalLoop = dialog.isVisible() && fileName->hasFocus();
        });
        dialog.exec();
    });
    QVERIFY(focusedInModalLoop);
    QVERIFY2(picker.ok(), qPrintable(picker.diagnostic));
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QCOMPARE(dialog.selectedFiles(), QStringList{target});
    // Selecting an output path in the real picker does not itself write data.
    QVERIFY(!QFileInfo::exists(target));
}

void MergeViewTests::outputSelectionKeepsConfirmedDestinationSnapshot_data()
{
    QTest::addColumn<int>("scenario");
    QTest::newRow("confirmed-unchanged") << 0;
    QTest::newRow("changed-after-confirmation") << 1;
    QTest::newRow("deleted-after-confirmation") << 2;
    QTest::newRow("replaced-with-same-bytes") << 3;
    QTest::newRow("absent-then-created") << 4;
    QTest::newRow("mismatched-path") << 5;
    QTest::newRow("confirmed-absent") << 6;
}
void MergeViewTests::outputSelectionKeepsConfirmedDestinationSnapshot()
{
    QFETCH(int, scenario);
    Fixture f;
    QVERIFY(f.write("base\n", "left\n", "right\n"));
    const QString target = f.directory.filePath(QStringLiteral("target.txt"));
    const QString backup = f.directory.filePath(QStringLiteral("backup.txt"));
    const QString different = f.directory.filePath(QStringLiteral("different.txt"));
    if (scenario != 4 && scenario != 6) QVERIFY(writeFile(target, "existing\n"));
    TextMergeSession session(f.base, f.left, f.right, f.output);
    QVERIFY(session.open());
    QVERIFY(session.resolveCurrent(Resolution::Left));
    QVERIFY(session.isDirty());
    Merge::OutputFile approval;
    QString error;
    QVERIFY2(approval.setPath(target, {}, &error), qPrintable(error));
    if (scenario == 1 || scenario == 4) QVERIFY(writeFile(target, "external data\n"));
    if (scenario == 2) QVERIFY(QFile::remove(target));
    if (scenario == 3) {
        QVERIFY(QFile::rename(target, backup));
        QVERIFY(writeFile(target, "existing\n"));
    }
    const bool allowed = scenario == 0 || scenario == 6;
    QCOMPARE(session.setOutputPath(scenario == 5 ? different : target, true, &error, &approval), allowed);
    if (allowed) {
        QCOMPARE(session.outputPath(), target);
        QVERIFY2(session.save(&error), qPrintable(error));
        QCOMPARE(readFile(target), QByteArray("left\n"));
        QVERIFY(!session.isDirty());
    } else {
        QVERIFY(!error.isEmpty());
        QCOMPARE(session.outputPath(), f.output);
        QVERIFY(session.isDirty());
        QCOMPARE(session.outputText(), QStringLiteral("left\n"));
        if (scenario == 2) QVERIFY(!QFileInfo::exists(target));
        else QCOMPARE(readFile(target), (scenario == 1 || scenario == 4)
            ? QByteArray("external data\n") : QByteArray("existing\n"));
        if (scenario == 3) QCOMPARE(readFile(backup), QByteArray("existing\n"));
    }
    QCOMPARE(readFile(f.base), QByteArray("base\n"));
    QCOMPARE(readFile(f.left), QByteArray("left\n"));
    QCOMPARE(readFile(f.right), QByteArray("right\n"));
    QVERIFY(!QFileInfo::exists(f.output));
    QVERIFY(!QFileInfo::exists(different));
}

void MergeViewTests::externalChangeAndInputProtection()
{
    Fixture f; QVERIFY(f.write("b\n","L\n","b\n")); QVERIFY(writeFile(f.output,"old\n"));
    TextMergeSession s(f.base,f.left,f.right,f.output); QVERIFY(s.open());
    QVERIFY(writeFile(f.output,"new\n")); QString error; QVERIFY(!s.save(&error));
    QCOMPARE(readFile(f.output),QByteArray("new\n")); QVERIFY(!s.setOutputPath(f.output,true,&error));
    QVERIFY(!s.setOutputPath(f.left,true,&error)); QCOMPARE(readFile(f.left),QByteArray("L\n"));
    QVERIFY(s.setOutputPath(f.directory.filePath("other.txt"),false,&error)); QVERIFY(s.save(&error));
    QCOMPARE(readFile(s.outputPath()),QByteArray("L\n"));
}
void MergeViewTests::reloadDoesNotAcceptExternalOutputChange()
{
    Fixture f; QVERIFY(f.write("b\n","L\n","b\n"));
    TextMergeSession s(f.base,f.left,f.right,f.output);
    QString error;
    QVERIFY2(s.open(&error),qPrintable(error));
    QVERIFY2(s.save(&error),qPrintable(error));
    QVERIFY(s.hasSavedOutput());

    QVERIFY(writeFile(f.left,"new left\n"));
    QVERIFY2(s.reload(&error),qPrintable(error));
    QVERIFY(!s.hasSavedOutput());
    QVERIFY2(s.save(&error),qPrintable(error));
    QCOMPARE(readFile(f.output),QByteArray("new left\n"));

    QVERIFY(writeFile(f.output,"external output\n"));
    QVERIFY(writeFile(f.left,"latest left\n"));
    QVERIFY2(s.reload(&error),qPrintable(error));
    QCOMPARE(s.outputText(),QString("latest left\n"));
    QVERIFY(!s.save(&error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(readFile(f.output),QByteArray("external output\n"));

    const QString alternate = f.directory.filePath("alternate.txt");
    QVERIFY2(s.setOutputPath(alternate,false,&error),qPrintable(error));
    QVERIFY2(s.save(&error),qPrintable(error));
    QCOMPARE(readFile(alternate),QByteArray("latest left\n"));
    QCOMPARE(readFile(f.output),QByteArray("external output\n"));
}
void MergeViewTests::reselectingMergeOutputThroughParentAliasKeepsProtection()
{
#ifdef Q_OS_WIN
    QSKIP("QFile::link does not create a directory symlink on Windows");
#else
    Fixture f; QVERIFY(f.write("b\n","L\n","b\n"));
    QVERIFY(writeFile(f.output,"original output\n"));
    const auto alias = f.directory.filePath("parent-alias");
    if (!QFile::link(f.directory.path(), alias)) QSKIP("Directory symlinks are unavailable");
    const auto aliasOutput = alias + QStringLiteral("/merged.txt");
    QCOMPARE(readFile(aliasOutput),QByteArray("original output\n"));
    TextMergeSession s(f.base,f.left,f.right,f.output);
    QVERIFY(s.open());
    QVERIFY(writeFile(f.output,"edited outside LqCompare\n"));
    QString error;
    QVERIFY(!s.setOutputPath(aliasOutput,true,&error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(s.outputPath(),f.output);
    QVERIFY(!s.save(&error));
    QCOMPARE(readFile(f.output),QByteArray("edited outside LqCompare\n"));
#endif
}
void MergeViewTests::failedReloadPreservesResult()
{
    Fixture f; QVERIFY(f.write("b\n","L\n","b\n"));
    TextMergeSession s(f.base,f.left,f.right,f.output); QVERIFY(s.open());
    QVERIFY(QFile::remove(f.left)); QVERIFY(!s.reload()); QCOMPARE(s.outputText(),QString("L\n"));
    QCOMPARE(s.state(),CompareSession::State::Open);
}
void MergeViewTests::twoWayMode()
{
    Fixture f; QVERIFY(f.write("unused\n","same\nleft\n","same\nright\n"));
    TextMergeSession s({},f.left,f.right,f.output); QVERIFY(s.open()); QVERIFY(!s.hasBase());
    QCOMPARE(s.unresolvedCount(),1); QVERIFY(s.statusText().contains("two-way"));
    QVERIFY(!s.resolveCurrent(Resolution::Base)); QVERIFY(s.resolveCurrent(Resolution::Right));
    QCOMPARE(s.outputText(),QString("same\nright\n")); QVERIFY(s.save());
}
void MergeViewTests::invalidInputs()
{
    Fixture f; QVERIFY(f.write("base\n",QByteArray("a\0b",3),"right\n"));
    TextMergeSession s(f.base,f.left,f.right,f.output); QString error; QVERIFY(!s.open(&error));
    QVERIFY(error.contains("NUL")); QVERIFY(!QFile::exists(f.output));
    TextMergeSession empty; QVERIFY(!empty.open());
}
void MergeViewTests::viewAndTyping()
{
    Fixture f; QVERIFY(f.write("b\n","L\n","R\n"));
    TextMergeSession s(f.base,f.left,f.right,f.output); QVERIFY(s.open());
    QScopedPointer<QWidget> view(s.createWidget()); view->resize(1400,600); view->show();
    auto *left=view->findChild<QPlainTextEdit*>("mergeLeftPane");
    auto *right=view->findChild<QPlainTextEdit*>("mergeRightPane");
    auto *base=view->findChild<QPlainTextEdit*>("mergeBasePane");
    auto *output=view->findChild<QPlainTextEdit*>("mergeOutputPane");
    QVERIFY(left && right && base && output); QVERIFY(left->isReadOnly()); QVERIFY(right->isReadOnly()); QVERIFY(base->isReadOnly()); QVERIFY(!output->isReadOnly());
    view->findChild<QAction*>("mergeAcceptLeft")->trigger(); QCOMPARE(output->toPlainText(),QString("L\n"));
    auto cursor=output->textCursor(); cursor.movePosition(QTextCursor::End); output->setTextCursor(cursor);
    QTest::keyClicks(output,"tail"); QCOMPARE(s.outputText(),QString("L\ntail"));
    view->findChild<QAction*>("mergeUndo")->trigger(); QCOMPARE(s.outputText(),QString("L\ntai"));
    view->findChild<QAction*>("mergeRedo")->trigger(); QCOMPARE(s.outputText(),QString("L\ntail"));
    view->findChild<QAction*>("mergeShowBase")->setChecked(false); QVERIFY(!base->isVisible());
    QCOMPARE(s.outputText(),QString("L\ntail"));
    const QString screenshot = qEnvironmentVariable("LQ_MERGE_SCREENSHOT");
    if (!screenshot.isEmpty()) {
        view->findChild<QAction*>("mergeShowBase")->setChecked(true);
        QCoreApplication::processEvents();
        QVERIFY(view->grab().save(screenshot));
    }
    s.close(); QVERIFY(!view->isEnabled());
}
void MergeViewTests::typingAndPasteKeepCaretConflict_data()
{
    QTest::addColumn<bool>("second");
    QTest::addColumn<QString>("text");
    QTest::addColumn<bool>("paste");
    QTest::addColumn<bool>("flush");
    for (bool second : {false, true}) {
        for (int mode = 0; mode < 3; ++mode) {
            for (bool flush : {false, true}) {
                const QByteArray row = QByteArray(second ? "second-" : "first-")
                    + (mode == 0 ? "type" : mode == 1 ? "paste-short" : "paste-long")
                    + (flush ? "-event-loop" : "-immediate");
                QTest::newRow(row.constData()) << second
                    << QString::fromLatin1(mode == 0 ? "X" : mode == 1 ? "PASTE!" : "LONG_INPUT")
                    << (mode != 0) << flush;
            }
        }
    }
}
void MergeViewTests::typingAndPasteKeepCaretConflict()
{
    QFETCH(bool, second);
    QFETCH(QString, text);
    QFETCH(bool, paste);
    QFETCH(bool, flush);
    Fixture f;
    const QByteArray base("a\nmid\nb\ntail\n"), left("first left\nmid\nsecond left\ntail\n"),
        right("first right\nmid\nsecond right\ntail\n"), oldOutput("previous merged output");
    QVERIFY(f.write(base, left, right));
    QVERIFY(writeFile(f.output, oldOutput));
    TextMergeSession s(f.base, f.left, f.right, f.output);
    QVERIFY(s.open());
    const auto ids = conflicts(s);
    QCOMPARE(ids.size(), 2);
    const int selected = ids[second ? 1 : 0], other = ids[second ? 0 : 1];
    QScopedPointer<QWidget> view(s.createWidget());
    view->resize(1400, 600);
    view->show();
    auto *editor = view->findChild<QPlainTextEdit *>("mergeOutputPane");
    auto *leftAction = view->findChild<QAction *>("mergeAcceptLeft");
    auto *rightAction = view->findChild<QAction *>("mergeAcceptRight");
    QVERIFY(editor && leftAction && rightAction);
    auto caret = editor->textCursor();
    const int start = s.outputRanges()[selected].start + 1;
    caret.setPosition(start);
    editor->setTextCursor(caret);
    editor->setFocus();
    QCoreApplication::processEvents();
    QCOMPARE(s.currentBlock(), selected);
    QVERIFY(leftAction->isEnabled());
    QSignalSpy selectedBlocks(&s, &TextMergeSession::currentBlockChanged);
    if (paste) {
        QApplication::clipboard()->setText(text);
        QTest::keySequence(editor, QKeySequence::Paste);
    } else {
        QTest::keyClicks(editor, text);
    }
    if (flush) QCoreApplication::processEvents();

    const QString edited = second ? QStringLiteral("a\nmid\nb") + text + QStringLiteral("\ntail\n")
                                  : QStringLiteral("a") + text + QStringLiteral("\nmid\nb\ntail\n");
    QCOMPARE(s.outputText(), edited);
    QCOMPARE(editor->toPlainText(), edited);
    QCOMPARE(editor->textCursor().position(), start + text.size());
    const auto range = s.outputRanges()[selected];
    QVERIFY(editor->textCursor().position() >= range.start);
    QVERIFY(editor->textCursor().position() < range.start + range.length);
    QCOMPARE(s.currentBlock(), selected);
    for (const auto &event : selectedBlocks) QCOMPARE(event.at(0).toInt(), selected);
    QVERIFY(leftAction->isEnabled());
    leftAction->trigger();
    QCOMPARE(s.outputText(), second ? QStringLiteral("a\nmid\nsecond left\ntail\n")
                                   : QStringLiteral("first left\nmid\nb\ntail\n"));
    QCOMPARE(s.outputRanges()[selected].resolution, Resolution::Left);
    QCOMPARE(s.outputRanges()[other].resolution, Resolution::Unresolved);
    QCOMPARE(s.unresolvedCount(), 1);
    QCOMPARE(readFile(f.output), oldOutput);
    QVERIFY(s.selectBlock(other));
    QVERIFY(rightAction->isEnabled());
    rightAction->trigger();
    QCOMPARE(s.unresolvedCount(), 0);
    QVERIFY(s.save());
    QCOMPARE(readFile(f.output), second ? QByteArray("first right\nmid\nsecond left\ntail\n")
                                        : QByteArray("first left\nmid\nsecond right\ntail\n"));
    QCOMPARE(readFile(f.base), base);
    QCOMPARE(readFile(f.left), left);
    QCOMPARE(readFile(f.right), right);
    verifyRanges(s);
}

void MergeViewTests::explicitNavigationWinsOverPendingCursorRefresh()
{
    Fixture f;
    QVERIFY(f.write("a\nmid\nb\n", "first left\nmid\nsecond left\n",
                    "first right\nmid\nsecond right\n"));
    TextMergeSession s(f.base, f.left, f.right, f.output);
    QVERIFY(s.open());
    const auto ids = conflicts(s);
    QCOMPARE(ids.size(), 2);
    QScopedPointer<QWidget> view(s.createWidget());
    view->show();
    auto *editor = view->findChild<QPlainTextEdit *>("mergeOutputPane");
    auto *list = view->findChild<QListWidget *>("mergeConflictList");
    auto *rightAction = view->findChild<QAction *>("mergeAcceptRight");
    QVERIFY(editor && list && rightAction);
    auto caret = editor->textCursor();
    caret.setPosition(1);
    editor->setTextCursor(caret);
    editor->setFocus();
    QTest::keyClicks(editor, "X");
    // A later, explicit user selection must not be superseded by deferred caret refresh.
    list->setCurrentRow(1);
    QCoreApplication::processEvents();
    QCOMPARE(s.currentBlock(), ids[1]);
    QCOMPARE(editor->textCursor().position(), s.outputRanges()[ids[1]].start);
    QVERIFY(rightAction->isEnabled());
    rightAction->trigger();
    QCOMPARE(s.outputText(), QStringLiteral("aX\nmid\nsecond right\n"));
    QCOMPARE(s.outputRanges()[ids[0]].resolution, Resolution::Unresolved);
    QCOMPARE(s.unresolvedCount(), 1);
    QVERIFY(!QFile::exists(f.output));
}

void MergeViewTests::sourceCaretSelectsDecisionTarget_data()
{
    QTest::addColumn<QString>("paneName");
    QTest::addColumn<int>("method");
    QTest::newRow("left-mouse") << QStringLiteral("mergeLeftPane") << 0;
    QTest::newRow("right-mouse") << QStringLiteral("mergeRightPane") << 0;
    QTest::newRow("base-mouse") << QStringLiteral("mergeBasePane") << 0;
    QTest::newRow("left-keyboard") << QStringLiteral("mergeLeftPane") << 1;
    QTest::newRow("right-shift-selection") << QStringLiteral("mergeRightPane") << 2;
}

void MergeViewTests::sourceCaretSelectsDecisionTarget()
{
    QFETCH(QString, paneName);
    QFETCH(int, method);
    const QByteArray base("a\nmid\nb\ntail\n");
    const QByteArray left("first left\nmid\nsecond left\ntail\n");
    const QByteArray right("first right\nmid\nsecond right\ntail\n");
    const QByteArray oldOutput("existing output\n");
    Fixture f;
    QVERIFY(f.write(base, left, right));
    QVERIFY(writeFile(f.output, oldOutput));
    TextMergeSession s(f.base, f.left, f.right, f.output);
    QVERIFY(s.open());
    const auto ids = conflicts(s);
    QCOMPARE(ids.size(), 2);
    QCOMPARE(s.currentBlock(), ids[0]);
    QScopedPointer<QWidget> view(s.createWidget());
    view->resize(1700, 700);
    view->show();
    view->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(view.data()));
    auto *source = view->findChild<QPlainTextEdit *>(paneName);
    auto *output = view->findChild<QPlainTextEdit *>(QStringLiteral("mergeOutputPane"));
    auto *list = view->findChild<QListWidget *>(QStringLiteral("mergeConflictList"));
    auto *choice = view->findChild<QAction *>(QStringLiteral("mergeAcceptLeft"));
    auto *bar = view->findChild<QToolBar *>(QStringLiteral("mergeActions"));
    QVERIFY(source && output && list && choice && bar);
    QVERIFY(source->isReadOnly());
    if (method == 0) {
        QVERIFY(clickMergeSourceLine(source, 2, 1));
    } else {
        QVERIFY(clickMergeSourceLine(source, 0, 0));
        const auto modifiers = method == 2 ? Qt::ShiftModifier : Qt::NoModifier;
        QTest::keyClick(source, Qt::Key_Down, modifiers);
        QCOMPARE(source->textCursor().blockNumber(), 1);
        QTest::keyClick(source, Qt::Key_Down, modifiers);
        if (method == 2) {
            QVERIFY(source->textCursor().hasSelection());
            QCOMPARE(source->textCursor().anchor(), 0);
        }
    }
    QCOMPARE(source->textCursor().blockNumber(), 2);
    const int selectedBeforeDecision = s.currentBlock();
    const int listBeforeDecision = list->currentRow();
    const int outputBeforeDecision = output->textCursor().position();
    QVERIFY(!s.isDirty());
    QVERIFY(!s.canUndo());
    QVERIFY(choice->isEnabled());
    auto *button = bar->widgetForAction(choice);
    QVERIFY(button && button->isVisible());
    QTest::mouseClick(button, Qt::LeftButton);
    // Test the actual decision (not just the selected model row). The old
    // behaviour changed the first conflict when the second source was clicked.
    QCOMPARE(readFile(f.base), base);
    QCOMPARE(readFile(f.left), left);
    QCOMPARE(readFile(f.right), right);
    QCOMPARE(readFile(f.output), oldOutput);
    QCOMPARE(s.outputText(), QStringLiteral("a\nmid\nsecond left\ntail\n"));
    QCOMPARE(selectedBeforeDecision, ids[1]);
    QCOMPARE(listBeforeDecision, 1);
    QCOMPARE(outputBeforeDecision, s.outputRanges()[ids[1]].start);
    QCOMPARE(s.outputRanges()[ids[0]].resolution, Resolution::Unresolved);
    QCOMPARE(s.outputRanges()[ids[1]].resolution, Resolution::Left);
    QCOMPARE(s.unresolvedCount(), 1);
    verifyRanges(s);
}

void MergeViewTests::sourceCaretDoesNotUseStaleDecision_data()
{
    QTest::addColumn<int>("mode");
    QTest::newRow("equal-left") << 0;
    QTest::newRow("equal-right") << 1;
    QTest::newRow("equal-base") << 2;
    QTest::newRow("phantom-tail") << 3;
    QTest::newRow("empty-base") << 4;
    QTest::newRow("zero-width-base-tail") << 5;
}

void MergeViewTests::sourceCaretDoesNotUseStaleDecision()
{
    QFETCH(int, mode);
    QByteArray base("a\nmid\nb\ntail\n"), left("first left\nmid\nsecond left\ntail\n"),
        right("first right\nmid\nsecond right\ntail\n");
    if (mode == 4) { base.clear(); left = "left"; right = "right"; }
    if (mode == 5) { base = "tail\n"; left = "left\ntail\n"; right = "right\ntail\n"; }
    const QByteArray oldOutput("existing output\n");
    Fixture f;
    QVERIFY(f.write(base, left, right));
    QVERIFY(writeFile(f.output, oldOutput));
    TextMergeSession s(f.base, f.left, f.right, f.output);
    QVERIFY(s.open());
    const auto ids = conflicts(s);
    QVERIFY(!ids.isEmpty());
    QCOMPARE(s.currentBlock(), ids[0]);
    const int unresolved = s.unresolvedCount();
    const QString before = s.outputText();
    QScopedPointer<QWidget> view(s.createWidget());
    view->resize(1700, 700);
    view->show();
    view->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(view.data()));
    const QString paneName = mode == 0 ? QStringLiteral("mergeLeftPane")
        : mode == 1 || mode == 3 ? QStringLiteral("mergeRightPane") : QStringLiteral("mergeBasePane");
    auto *source = view->findChild<QPlainTextEdit *>(paneName);
    auto *list = view->findChild<QListWidget *>(QStringLiteral("mergeConflictList"));
    auto *choice = view->findChild<QAction *>(QStringLiteral("mergeAcceptLeft"));
    auto *bar = view->findChild<QToolBar *>(QStringLiteral("mergeActions"));
    QVERIFY(source && list && choice && bar);
    int expected = -1;
    if (mode <= 2) expected = ids[0] + 1;
    if (mode == 5) {
        QCOMPARE(s.mergeResult().blocks[ids[0]].baseCount, 0);
        expected = ids[0] + 1;
    }
    if (expected >= 0)
        QCOMPARE(s.mergeResult().blocks[expected].kind, Merge::Kind::Unchanged);
    const int line = mode == 3 ? source->document()->lastBlock().blockNumber()
        : mode >= 4 ? 0 : 1;
    QVERIFY(clickMergeSourceLine(source, line, mode == 3 || mode == 4 ? 0 : 1));
    const int selected = s.currentBlock();
    const bool choiceDisabled = !choice->isEnabled();
    auto *button = bar->widgetForAction(choice);
    QVERIFY(button && button->isVisible());
    QTest::mouseClick(button, Qt::LeftButton);
    QCOMPARE(readFile(f.base), base);
    QCOMPARE(readFile(f.left), left);
    QCOMPARE(readFile(f.right), right);
    QCOMPARE(readFile(f.output), oldOutput);
    QCOMPARE(s.outputText(), before);
    QCOMPARE(s.unresolvedCount(), unresolved);
    QCOMPARE(selected, expected);
    QCOMPARE(list->currentRow(), -1);
    QVERIFY(choiceDisabled);
    QVERIFY(!s.isDirty());
    QVERIFY(!s.canUndo());
}

void MergeViewTests::sameSourceCaretClickSelectsItsBlock()
{
    Fixture f;
    const QByteArray base("a\nmid\nb\ntail\n"), left("first left\nmid\nsecond left\ntail\n"),
        right("first right\nmid\nsecond right\ntail\n");
    QVERIFY(f.write(base, left, right));
    TextMergeSession s(f.base, f.left, f.right, f.output);
    QVERIFY(s.open());
    const auto ids = conflicts(s);
    QCOMPARE(ids.size(), 2);
    QScopedPointer<QWidget> view(s.createWidget());
    view->resize(1700, 700);
    view->show();
    view->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(view.data()));
    auto *source = view->findChild<QPlainTextEdit *>(QStringLiteral("mergeLeftPane"));
    auto *output = view->findChild<QPlainTextEdit *>(QStringLiteral("mergeOutputPane"));
    auto *choice = view->findChild<QAction *>(QStringLiteral("mergeAcceptLeft"));
    QVERIFY(source && output && choice);
    QVERIFY(clickMergeSourceLine(source, 0, 0));
    QVERIFY(clickMergeSourceLine(output, 2, 0));
    QCOMPARE(s.currentBlock(), ids[1]);
    QCOMPARE(source->textCursor().position(), 0);
    // Clicking the unchanged caret position must still select the source block.
    QVERIFY(clickMergeSourceLine(source, 0, 0));
    const int selectedBeforeDecision = s.currentBlock();
    QVERIFY(choice->isEnabled());
    choice->trigger();
    QCOMPARE(readFile(f.base), base);
    QCOMPARE(readFile(f.left), left);
    QCOMPARE(readFile(f.right), right);
    QVERIFY(!QFile::exists(f.output));
    QCOMPARE(s.outputText(), QStringLiteral("first left\nmid\nb\ntail\n"));
    QCOMPARE(selectedBeforeDecision, ids[0]);
    QCOMPARE(s.outputRanges()[ids[1]].resolution, Resolution::Unresolved);
}

void MergeViewTests::plainCaretNavigationStillSelectsBlocks()
{
    Fixture f;
    QVERIFY(f.write("a\nmid\nb\ntail\n", "left-a\nmid\nleft-b\ntail\n",
                    "right-a\nmid\nright-b\ntail\n"));
    TextMergeSession s(f.base, f.left, f.right, f.output);
    QVERIFY(s.open());
    const auto ids = conflicts(s);
    QCOMPARE(ids.size(), 2);
    QScopedPointer<QWidget> view(s.createWidget());
    view->resize(1400, 600);
    view->show();
    auto *editor = view->findChild<QPlainTextEdit *>("mergeOutputPane");
    auto *leftAction = view->findChild<QAction *>("mergeAcceptLeft");
    QVERIFY(editor && leftAction);
    editor->setFocus();
    auto cursor = editor->textCursor();
    cursor.setPosition(s.outputRanges()[ids[0]].start);
    editor->setTextCursor(cursor);
    QCoreApplication::processEvents();
    QCOMPARE(s.currentBlock(), ids[0]);
    QVERIFY(leftAction->isEnabled());
    QTest::keyClick(editor, Qt::Key_Down);
    QCoreApplication::processEvents();
    QCOMPARE(s.currentBlock(), ids[0] + 1);
    QVERIFY(!leftAction->isEnabled());
    QTest::keyClick(editor, Qt::Key_Down);
    QCoreApplication::processEvents();
    QCOMPARE(s.currentBlock(), ids[1]);
    QVERIFY(leftAction->isEnabled());
    QVERIFY(!s.isDirty());
}

void MergeViewTests::typingIntoEmptyConflictKeepsSelection()
{
    Fixture f;
    QVERIFY(f.write("", "left", "right"));
    TextMergeSession s(f.base, f.left, f.right, f.output);
    QVERIFY(s.open());
    const auto ids = conflicts(s);
    QCOMPARE(ids.size(), 1);
    QScopedPointer<QWidget> view(s.createWidget());
    auto *editor = view->findChild<QPlainTextEdit *>("mergeOutputPane");
    auto *resolve = view->findChild<QAction *>("mergeMarkResolved");
    QVERIFY(editor && resolve);
    QTest::keyClicks(editor, "M");
    QCOMPARE(s.currentBlock(), ids[0]);
    QCOMPARE(s.outputText(), QStringLiteral("M"));
    QCOMPARE(editor->textCursor().position(), 1);
    QVERIFY(resolve->isEnabled());
    resolve->trigger();
    QVERIFY(s.save());
    QCOMPARE(readFile(f.output), QByteArray("M"));
    QCOMPARE(readFile(f.base), QByteArray());
    QCOMPARE(readFile(f.left), QByteArray("left"));
    QCOMPARE(readFile(f.right), QByteArray("right"));
}

void MergeViewTests::pasteIntoZeroWidthConflictPreservesItsOwnership()
{
    Fixture f;
    const QByteArray base("tail\n"), left("left\ntail\n"), right("right\ntail\n");
    QVERIFY(f.write(base, left, right));
    TextMergeSession s(f.base, f.left, f.right, f.output);
    QVERIFY(s.open());
    const auto ids = conflicts(s);
    QCOMPARE(ids.size(), 1);
    const int conflict = ids[0];
    QCOMPARE(s.outputRanges()[conflict].length, 0);
    QScopedPointer<QWidget> view(s.createWidget());
    auto *editor = view->findChild<QPlainTextEdit *>("mergeOutputPane");
    auto *markResolved = view->findChild<QAction *>("mergeMarkResolved");
    QVERIFY(editor && markResolved);
    QVERIFY(s.selectBlock(conflict));
    QCOMPARE(editor->textCursor().position(), 0);
    QApplication::clipboard()->setText(QStringLiteral("custom\n"));
    QTest::keySequence(editor, QKeySequence::Paste);
    QCOMPARE(s.outputText(), QStringLiteral("custom\ntail\n"));
    QCOMPARE(editor->textCursor().position(), 7);
    verifyRanges(s);
    // The first edit selected the zero-width conflict, not the following
    // unchanged block. Keep the edited draft in the conflict's own range.
    QCOMPARE(s.outputRanges()[conflict].length, 7);
    QVERIFY(s.selectBlock(conflict));
    QVERIFY(markResolved->isEnabled());
    markResolved->trigger();
    QCOMPARE(s.outputText(), QStringLiteral("custom\ntail\n"));
    QCOMPARE(s.unresolvedCount(), 0);
    QVERIFY(s.save());
    QCOMPARE(readFile(f.output), QByteArray("custom\ntail\n"));
    QCOMPARE(readFile(f.base), base);
    QCOMPARE(readFile(f.left), left);
    QCOMPARE(readFile(f.right), right);
}

void MergeViewTests::typingKeepsNonbreakingSpaceInMergeOutput()
{
    Fixture f;
    const QString original = QStringLiteral("a\u00a0b\n");
    QVERIFY(f.write(original.toUtf8(), original.toUtf8(), original.toUtf8()));
    TextMergeSession session(f.base, f.left, f.right, f.output);
    QVERIFY(session.open());
    QScopedPointer<QWidget> view(session.createWidget());
    auto *output = view->findChild<QPlainTextEdit *>(QStringLiteral("mergeOutputPane"));
    QVERIFY(output);
    QCOMPARE(session.outputText(), original);
    auto cursor = output->textCursor();
    cursor.movePosition(QTextCursor::End);
    output->setTextCursor(cursor);
    QTest::keyClicks(output, "tail");
    QCOMPARE(session.outputText(), original + QStringLiteral("tail"));
    QVERIFY(session.save());
    QFile written(f.output);
    QVERIFY(written.open(QIODevice::ReadOnly));
    QCOMPARE(written.readAll(), original.toUtf8() + QByteArray("tail"));
}

void MergeViewTests::activePaneFindPreservesMergeDecisions_data()
{
    QTest::addColumn<int>("mode");
    QTest::newRow("left-case-repeat-wrap") << 0;
    QTest::newRow("base-case-repeat-wrap") << 1;
    QTest::newRow("right-case-repeat-wrap") << 2;
    QTest::newRow("output-case-repeat-wrap") << 3;
    QTest::newRow("cancel-empty-miss-preserve-all-cursors") << 4;
    QTest::newRow("raw-nbsp-line-separator-and-emoji") << 5;
    QTest::newRow("found-source-real-second-conflict-decision") << 6;
    QTest::newRow("output-real-hit-not-adjacent-zero-width-conflict") << 7;
    QTest::newRow("hidden-base-repeat-visible-right") << 8;
    QTest::newRow("existing-native-source-navigation-control") << 9;
}

void MergeViewTests::activePaneFindPreservesMergeDecisions()
{
    QFETCH(int, mode);
    QByteArray base("B Needle first\nsame needle lower\nB Needle second\nstable tail\n"),
        left("L Needle first\nsame needle lower\nL Needle second\nstable tail\n"),
        right("R Needle first\nsame needle lower\nR Needle second\nstable tail\n");
    if (mode == 5) {
        const auto anchor = QStringLiteral("equal a\u00a0b · sep\u2028end \U0001f600\n").toUtf8();
        base = QByteArray("B a b\n") + anchor + "B second\nstable tail\n";
        left = QByteArray("L a b\n") + anchor + "L second\nstable tail\n";
        right = QByteArray("R a b\n") + anchor + "R second\nstable tail\n";
    } else if (mode == 7) {
        base = "tail\n";
        left = "left insertion\ntail\n";
        right = "right insertion\ntail\n";
    }
    const QByteArray oldOutput("existing destination untouched\n");
    Fixture f;
    QVERIFY(f.write(base, left, right));
    QVERIFY(writeFile(f.output, oldOutput));
    TextMergeSession s(f.base, f.left, f.right, f.output);
    QVERIFY(s.open());
    const auto ids = conflicts(s);
    QCOMPARE(ids.size(), mode == 7 ? 1 : 2);
    QScopedPointer<QWidget> view(s.createWidget());
    QVERIFY(view);
    view->resize(1700, 700);
    view->show();
    view->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(view.data()));
    const QStringList names{QStringLiteral("mergeLeftPane"), QStringLiteral("mergeBasePane"),
        QStringLiteral("mergeRightPane"), QStringLiteral("mergeOutputPane")};
    const QStringList labels{QStringLiteral("left"), QStringLiteral("base"), QStringLiteral("right"), QStringLiteral("output")};
    QList<QPlainTextEdit *> panes;
    for (const auto &name : names) {
        auto *pane = view->findChild<QPlainTextEdit *>(name);
        QVERIFY(pane && pane->isVisible());
        panes.append(pane);
    }
    auto *choice = view->findChild<QAction *>(QStringLiteral("mergeAcceptLeft"));
    auto *bar = view->findChild<QToolBar *>(QStringLiteral("mergeActions"));
    auto *list = view->findChild<QListWidget *>(QStringLiteral("mergeConflictList"));
    QVERIFY(choice && bar && list);
    QVERIFY(panes[0]->isReadOnly() && panes[1]->isReadOnly() && panes[2]->isReadOnly() && !panes[3]->isReadOnly());
    const int paneNumber = mode <= 3 ? mode : mode == 7 ? 3 : mode == 8 ? 1 : 0;
    auto *active = panes[paneNumber];
    QVERIFY(clickMergeSourceLine(active, 0, 0));
    QTRY_VERIFY(active->hasFocus());
    QCoreApplication::processEvents();
    const auto outputBefore = s.outputText();
    const auto revision = s.dirtyRevision();
    const auto undoBefore = s.canUndo(), redoBefore = s.canRedo(), dirtyBefore = s.isDirty();
    const int unresolvedBefore = s.unresolvedCount();
    auto ranges = [&] {
        QVector<qint64> result;
        for (const auto &range : s.outputRanges())
            result << range.start << range.length << int(range.resolution) << int(range.manuallyEdited) << int(range.manualGroup);
        return result;
    };
    const auto rangesBefore = ranges();
    const QString clipboardBefore = QStringLiteral("merge Find clipboard sentinel");
    QApplication::clipboard()->setText(clipboardBefore);
    QSignalSpy changes(&s, &TextMergeSession::mergeChanged);
    auto unchanged = [&] {
        return s.outputText() == outputBefore && s.dirtyRevision() == revision && s.isDirty() == dirtyBefore
            && s.canUndo() == undoBefore && s.canRedo() == redoBefore
            && s.unresolvedCount() == unresolvedBefore && ranges() == rangesBefore && changes.isEmpty()
            && readFile(f.base) == base && readFile(f.left) == left && readFile(f.right) == right
            && readFile(f.output) == oldOutput && QApplication::clipboard()->text() == clipboardBefore;
    };
    auto cursorState = [&] {
        QVector<int> result;
        for (auto *pane : panes) {
            const auto cursor = pane->textCursor();
            result << cursor.position() << cursor.anchor() << pane->horizontalScrollBar()->value()
                   << pane->verticalScrollBar()->value();
        }
        result << s.currentBlock() << list->currentRow();
        return result;
    };
    auto hit = [&](QPlainTextEdit *pane, int line, const QString &needle) {
        const auto block = pane->document()->findBlockByNumber(line);
        const auto cursor = pane->textCursor();
        const auto raw = pane->document()->toRawText();
        const int col = block.text().indexOf(needle, 0, Qt::CaseSensitive);
        return block.isValid() && col >= 0 && cursor.hasSelection()
            && cursor.selectionStart() == block.position() + col
            && cursor.selectionEnd() == cursor.selectionStart() + needle.size()
            && raw.mid(cursor.selectionStart(), needle.size()) == needle;
    };
    auto find = [&](const QString &needle, bool matchCase, bool accept = true) {
        auto result = TestSupport::answerFindDialog(needle, accept, [&] {
            QTest::keySequence(active, QKeySequence::Find);
        }, false, matchCase, true);
        TestSupport::settleFindDialogOwner(view.data());
        return result;
    };
    auto ready = [&] {
        return QTest::qWaitForWindowActive(view.data()) && active->hasFocus();
    };
    if (mode == 9) {
        // A genuine old workflow remains able to locate the second conflict.
        QVERIFY(clickMergeSourceLine(active, 2, 0));
        QCOMPARE(s.currentBlock(), ids[1]);
        QCOMPARE(list->currentRow(), 1);
        QVERIFY(choice->isEnabled());
        QVERIFY(unchanged());
        return;
    }
    const QString firstQuery = mode == 5 ? QStringLiteral("a\u00a0b")
        : mode == 6 ? QStringLiteral("L Needle second")
        : mode == 7 ? QStringLiteral("tail") : QStringLiteral("Needle");
    const auto first = find(firstQuery, true);
    QVERIFY2(first.ok(true), qPrintable(first.diagnostic + first.focusDiagnostic));
    QVERIFY(first.matchCaseAvailable && !first.initialMatchCase && first.inputFocused);
    QVERIFY(first.initialText.isEmpty());
    QVERIFY2(first.dialogTitle.contains(labels[paneNumber], Qt::CaseInsensitive), qPrintable(first.dialogTitle));
    QVERIFY(QTest::qWaitForWindowActive(view.data()));
    QTRY_VERIFY(active->hasFocus());
    if (mode == 7) {
        QCOMPARE(s.outputRanges()[ids[0]].length, 0);
        QVERIFY(hit(active, 0, firstQuery));
        // At the same offset as a zero-width unresolved insertion conflict,
        // the real tail text belongs to a different positive-length range.
        int actual = -1;
        for (int i = 0; i < s.outputRanges().size(); ++i) {
            const auto &range = s.outputRanges()[i];
            if (range.length > 0 && range.start <= active->textCursor().selectionStart()
                && range.start + range.length >= active->textCursor().selectionEnd()) {
                QVERIFY(actual < 0);
                actual = i;
            }
        }
        QVERIFY(actual >= 0 && actual != ids[0]);
        QCOMPARE(s.mergeResult().blocks[actual].kind, Merge::Kind::Unchanged);
        QCOMPARE(s.currentBlock(), actual);
        QVERIFY(!choice->isEnabled() && list->currentRow() == -1);
        QVERIFY(unchanged());
        return;
    }
    if (mode == 5) {
        QVERIFY(hit(active, 1, firstQuery)); // ordinary ASCII space on line 1 is not NBSP.
        QVERIFY(!choice->isEnabled());
        QVERIFY(unchanged());
        for (const auto &rawNeedle : {QStringLiteral("sep\u2028end"), QStringLiteral("\U0001f600")}) {
            QVERIFY(ready());
            const auto answer = find(rawNeedle, true);
            QVERIFY2(answer.ok(true), qPrintable(answer.diagnostic));
            QVERIFY(QTest::qWaitForWindowActive(view.data()));
            QTRY_VERIFY(active->hasFocus());
            QVERIFY(hit(active, 1, rawNeedle));
            QVERIFY(!choice->isEnabled() && unchanged());
        }
        return;
    }
    if (mode == 6) {
        QVERIFY(hit(active, 2, firstQuery));
        QCOMPARE(s.currentBlock(), ids[1]);
        QCOMPARE(list->currentRow(), 1);
        QVERIFY(choice->isEnabled() && unchanged());
        auto *button = bar->widgetForAction(choice);
        QVERIFY(button && button->isVisible() && button->isEnabled());
        QTest::mouseClick(button, Qt::LeftButton);
        QCOMPARE(s.outputText(), QStringLiteral("B Needle first\nsame needle lower\nL Needle second\nstable tail\n"));
        QCOMPARE(s.outputRanges()[ids[0]].resolution, Resolution::Unresolved);
        QCOMPARE(s.outputRanges()[ids[1]].resolution, Resolution::Left);
        QCOMPARE(s.unresolvedCount(), 1);
        QCOMPARE(readFile(f.base), base);
        QCOMPARE(readFile(f.left), left);
        QCOMPARE(readFile(f.right), right);
        QCOMPARE(readFile(f.output), oldOutput);
        verifyRanges(s);
        return;
    }
    QVERIFY(hit(active, 0, firstQuery));
    QCOMPARE(s.currentBlock(), ids[0]);
    QVERIFY(unchanged());
    if (mode == 8) {
        auto *showBase = view->findChild<QAction *>(QStringLiteral("mergeShowBase"));
        QVERIFY(showBase && showBase->isChecked());
        QWidget *toggle = nullptr;
        for (auto *toolbar : view->findChildren<QToolBar *>()) {
            if (auto *candidate = toolbar->widgetForAction(showBase)) { toggle = candidate; break; }
        }
        QVERIFY(toggle && toggle->isVisible() && toggle->isEnabled());
        QTest::mouseClick(toggle, Qt::LeftButton);
        QVERIFY(!panes[1]->isVisible());
        active = panes[2];
        QVERIFY(clickMergeSourceLine(active, 0, 0));
        QTRY_VERIFY(active->hasFocus());
        QTest::keyClick(active, Qt::Key_F3);
        QTRY_VERIFY(hit(active, 0, firstQuery));
        const auto answer = find(QStringLiteral("Needle"), true, false);
        QVERIFY2(answer.ok(false), qPrintable(answer.diagnostic));
        QVERIFY(answer.dialogTitle.contains(QStringLiteral("right"), Qt::CaseInsensitive));
        QVERIFY(unchanged());
        return;
    }
    if (mode == 4) {
        const auto stable = cursorState();
        const auto cancelled = find(QStringLiteral("replacement query"), false, false);
        QVERIFY2(cancelled.ok(false), qPrintable(cancelled.diagnostic));
        QVERIFY(cancelled.initialMatchCase);
        QVERIFY(QTest::qWaitForWindowActive(view.data()));
        QTRY_VERIFY(active->hasFocus());
        QVERIFY(cursorState() == stable && unchanged());
        const auto empty = find(QString(), false, true);
        QVERIFY2(empty.ok(true), qPrintable(empty.diagnostic));
        QVERIFY(empty.initialMatchCase);
        QCOMPARE(empty.initialText, firstQuery);
        QVERIFY(QTest::qWaitForWindowActive(view.data()));
        QTRY_VERIFY(active->hasFocus());
        QVERIFY(cursorState() == stable && unchanged());
        QTest::keyClick(active, Qt::Key_F3);
        QTRY_VERIFY(hit(active, 2, firstQuery));
        const auto atSecond = cursorState();
        const auto miss = find(QStringLiteral("absent literal token"), true);
        QVERIFY2(miss.ok(true), qPrintable(miss.diagnostic));
        QVERIFY(QTest::qWaitForWindowActive(view.data()));
        QTRY_VERIFY(active->hasFocus());
        QVERIFY(cursorState() == atSecond && unchanged());
        QVERIFY(s.statusText().contains(QStringLiteral("not found"), Qt::CaseInsensitive));
        QTest::keyClick(active, Qt::Key_F3);
        QVERIFY(cursorState() == atSecond && unchanged());
        return;
    }
    QTest::keyClick(active, Qt::Key_F3);
    QTRY_VERIFY(hit(active, 2, firstQuery)); // case-sensitive repeat skips lowercase equal row
    QCOMPARE(s.currentBlock(), ids[1]);
    QCOMPARE(list->currentRow(), 1);
    QVERIFY(unchanged());
    QTest::keyClick(active, Qt::Key_F3);
    QTRY_VERIFY(hit(active, 0, firstQuery));
    QVERIFY(s.statusText().contains(QStringLiteral("wrapped"), Qt::CaseInsensitive));
    QCOMPARE(s.currentBlock(), ids[0]);
    QTest::keyClick(active, Qt::Key_F3, Qt::ShiftModifier);
    QTRY_VERIFY(hit(active, 2, firstQuery));
    QVERIFY(s.statusText().contains(QStringLiteral("wrapped"), Qt::CaseInsensitive));
    QCOMPARE(s.currentBlock(), ids[1]);
    QVERIFY(unchanged());
}

void MergeViewTests::localShortcutsCanBeDelegated()
{
    Fixture f; QVERIFY(f.write("base\n","left\n","base\n"));
    TextMergeSession s(f.base,f.left,f.right,f.output); QVERIFY(s.open());
    QVERIFY(s.usesLocalShortcuts());
    QSignalSpy changed(&s,&TextMergeSession::localShortcutsChanged);
    s.setUseLocalShortcuts(false);
    s.setUseLocalShortcuts(false);
    QCOMPARE(changed.count(),1);
    QScopedPointer<QWidget> view(s.createWidget());
    auto *save=view->findChild<QAction*>("mergeSave"); QVERIFY(save);
    QVERIFY(save->shortcuts().isEmpty()); QVERIFY(save->isEnabled());
    s.setUseLocalShortcuts(true); QCOMPARE(save->shortcut(),QKeySequence(QKeySequence::Save));
    s.setUseLocalShortcuts(false); QVERIFY(save->shortcuts().isEmpty());
    QCOMPARE(changed.count(),3);
    // Turning off fixed bindings never disables the visible action itself.
    save->trigger(); QVERIFY(s.hasSavedOutput()); QCOMPARE(readFile(f.output),QByteArray("left\n"));
}
void MergeViewTests::standaloneShortcutsExecuteOnce()
{
    Fixture f; QVERIFY(f.write("base\n","left\n","base\n"));
    TextMergeSession s(f.base,f.left,f.right,f.output); QVERIFY(s.open());
    QScopedPointer<QWidget> view(s.createWidget()); view->resize(1400,600);
    auto *editor=view->findChild<QPlainTextEdit*>("mergeOutputPane"); QVERIFY(editor);
    view->show(); view->activateWindow(); editor->setFocus();
    QTRY_COMPARE(QApplication::activeWindow(),view.data());
    QTRY_VERIFY(editor->hasFocus());
    auto *save=view->findChild<QAction*>("mergeSave");
    QSignalSpy saves(save,&QAction::triggered);
    QTest::keySequence(editor,QKeySequence::Save);
    QCOMPARE(saves.count(),1); QVERIFY(s.hasSavedOutput());
    QVERIFY(s.setOutputText("first\n")); QVERIFY(s.setOutputText("second\n"));
    QSignalSpy changes(&s,&TextMergeSession::mergeChanged);
    QTest::keySequence(editor,QKeySequence::Undo);
    QCOMPARE(changes.count(),1); QCOMPARE(s.outputText(),QString("first\n"));
    QTest::keySequence(editor,QKeySequence::Redo);
    QCOMPARE(changes.count(),2); QCOMPARE(s.outputText(),QString("second\n"));
}
void MergeViewTests::globalShortcutsExecuteOnce_data()
{
    QTest::addColumn<bool>("disableBeforeView");
    QTest::newRow("before-view") << true;
    QTest::newRow("after-view") << false;
}
void MergeViewTests::globalShortcutsExecuteOnce()
{
    QFETCH(bool,disableBeforeView);
    Fixture f; QVERIFY(f.write("base\n","left\n","base\n"));
    TextMergeSession s(f.base,f.left,f.right,f.output); QVERIFY(s.open());
    if (disableBeforeView) s.setUseLocalShortcuts(false);
    QScopedPointer<QWidget> view(s.createWidget()); view->resize(1400,600);
    if (!disableBeforeView) s.setUseLocalShortcuts(false);
    auto *editor=view->findChild<QPlainTextEdit*>("mergeOutputPane"); QVERIFY(editor);
    auto *localSave=view->findChild<QAction*>("mergeSave");
    QSignalSpy localSaves(localSave,&QAction::triggered);
    auto &registry=CommandRegistry::instance();
    int saves=0, undos=0, redos=0;
    QString saveError;
    const auto add=[&](const QString &id,QKeySequence::StandardKey key,std::function<void()> handler) {
        Command command; command.id=id; command.shortcut=QKeySequence(key); command.handler=std::move(handler);
        return registry.add(command);
    };
    QVERIFY(add("file.save",QKeySequence::Save,[&] { ++saves; s.save(&saveError); }));
    QVERIFY(add("edit.undo",QKeySequence::Undo,[&] { ++undos; s.undo(); }));
    QVERIFY(add("edit.redo",QKeySequence::Redo,[&] { ++redos; s.redo(); }));
    auto *binder=CommandActionBinder::forWindow(view.data());
    binder->createAction("file.save",view.data());
    binder->createAction("file.save",view.data());
    binder->createAction("edit.undo",view.data());
    binder->createAction("edit.redo",view.data());
    view->show(); view->activateWindow(); editor->setFocus();
    QTRY_COMPARE(QApplication::activeWindow(),view.data());
    QTRY_VERIFY(editor->hasFocus());
    QVERIFY(!s.isDirty()); QVERIFY(s.canSave());
    QTest::keySequence(editor,QKeySequence::Save);
    QCOMPARE(saves,1); QCOMPARE(localSaves.count(),0); QVERIFY2(saveError.isEmpty(),qPrintable(saveError));
    QVERIFY(s.hasSavedOutput()); QCOMPARE(readFile(f.output),QByteArray("left\n"));
    QVERIFY(s.setOutputText("first\n")); QVERIFY(s.setOutputText("second\n"));
    QSignalSpy changes(&s,&TextMergeSession::mergeChanged);
    QTest::keySequence(editor,QKeySequence::Undo);
    QCOMPARE(undos,1); QCOMPARE(changes.count(),1); QCOMPARE(s.outputText(),QString("first\n"));
    QTest::keySequence(editor,QKeySequence::Redo);
    QCOMPARE(redos,1); QCOMPARE(changes.count(),2); QCOMPARE(s.outputText(),QString("second\n"));
    // A remapped global command must not leave a hidden fixed local binding.
    const QKeySequence custom(Qt::CTRL | Qt::SHIFT | Qt::Key_U);
    QVERIFY(registry.setShortcuts("edit.undo",{custom}));
    QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
    QTest::keySequence(editor,QKeySequence::Undo);
    QCOMPARE(undos,1); QCOMPARE(changes.count(),2); QCOMPARE(s.outputText(),QString("second\n"));
    QTest::keySequence(editor,custom);
    QCOMPARE(undos,2); QCOMPARE(changes.count(),3); QCOMPARE(s.outputText(),QString("first\n"));
    // The standard Undo/Redo keys can be reassigned to a different command;
    // the editor must not impose its former hard-coded meaning on them.
    QVERIFY(registry.applyShortcutOverrides({
        {"file.save",{QKeySequence(QKeySequence::Undo),QKeySequence(QKeySequence::Redo)}},
        {"edit.undo",{custom}}, {"edit.redo",{QKeySequence(Qt::Key_F6)}}
    }));
    QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
    QTest::keySequence(editor,QKeySequence::Undo);
    QCOMPARE(saves,2); QCOMPARE(undos,2); QVERIFY2(saveError.isEmpty(),qPrintable(saveError));
    QCOMPARE(s.outputText(),QString("first\n"));
    QVERIFY(s.setOutputText("third\n"));
    QTest::keySequence(editor,QKeySequence::Redo);
    QCOMPARE(saves,3); QCOMPARE(redos,1); QVERIFY2(saveError.isEmpty(),qPrintable(saveError));
    QCOMPARE(readFile(f.output),QByteArray("third\n"));
    QTest::keySequence(editor,QKeySequence::Save);
    QCOMPARE(saves,3); QCOMPARE(localSaves.count(),0); QCOMPARE(changes.count(),4);
    QVERIFY(registry.setEnabled("file.save",false));
    QVERIFY(registry.setEnabled("edit.undo",false));
    QVERIFY(registry.setEnabled("edit.redo",false));
    QTest::keySequence(editor,QKeySequence::Save);
    QTest::keySequence(editor,QKeySequence::Undo);
    QTest::keySequence(editor,QKeySequence::Redo);
    QCOMPARE(saves,3); QCOMPARE(undos,2); QCOMPARE(redos,1); QCOMPARE(changes.count(),4);
}
QTEST_MAIN(MergeViewTests)
#include "tst_mergeview.moc"
