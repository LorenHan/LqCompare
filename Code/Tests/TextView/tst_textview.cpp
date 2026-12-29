#include <QtTest>
#include <QFile>
#include <QImage>
#include "../Support/savefilepickerdriver.h"
#include "../Support/finddialogdriver.h"
#include <QClipboard>
#include <QTemporaryDir>
#include <QScopedPointer>
#include <QScrollBar>
#include <QStyleOptionSlider>
#include <QCheckBox>
#include <QDialog>
#include <QInputDialog>
#include <QSpinBox>
#include <QDialogButtonBox>
#include <QPushButton>
#include <QTimer>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QShortcut>
#include <QTextEdit>
#include <QSplitter>
#include <QElapsedTimer>
#include <QAbstractTextDocumentLayout>
#include <QTextBlock>
#include <QTextOption>
#include "textcomparesession.h"
#include "mergeoutput.h"
#include "textcompareview.h"

using namespace LqCompare;
namespace {
void writeFile(const QString &path, const QByteArray &bytes)
{
    QFile file(path); if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) qFatal("fixture write failed");
}
QByteArray readFile(const QString &path)
{
    QFile file(path); file.open(QIODevice::ReadOnly); return file.readAll();
}
// 行号 → 该行**实际生效**的底色。
//
// 读控件里的 `extraSelections`，而不是另抄一份调色板：抄一份就有了第二份事实来源，
// 改一边不会让另一边红（本仓已经把「同一件事两份实现」列为坑，见 handoff §6）。
// 顺带这也回答了「视图到底画了什么」这个问题——只有真正进了 `extraSelections`
// 的行才会被填色，跳过某个 Change 的实现会在这里露出「这一行没有标记」。
QHash<int, QColor> rowColours(const TextPane *pane)
{
    QHash<int, QColor> colours;
    for (const QTextEdit::ExtraSelection &selection : pane->extraSelections())
        colours.insert(selection.cursor.blockNumber(), selection.format.background().color());
    return colours;
}
// 「弱」的可比量：底色带多少彩度（最大通道 − 最小通道）。
//
// 不用「到白色的距离」或亮度：忽略色 (237,240,246) 的亮度比某些差异色还高，
// 拿亮度比会得出「忽略比差异更显眼」这种与直觉相反的结论。彩色差异色与
// 忽略色的真正区别在**有没有颜色**上，所以彩度才是这里该比的量。
int chromaOf(const QColor &colour)
{
    return qMax(qMax(colour.red(), colour.green()), colour.blue())
         - qMin(qMin(colour.red(), colour.green()), colour.blue());
}
// 单个文档行在窗格里占的像素高度。
//
// `QPlainTextEdit::blockBoundingGeometry()` 是 protected 的——`TextPane` 自己在
// `paintGutter()` 里能用，从外面不行——所以走文档布局层取同一个量（行高由字体决定，
// 两处问的是同一件事）。TXT-001 标准 2 的「行高严格对齐」要靠它比出来。
int rowHeightOf(const QPlainTextEdit *pane, int blockNumber)
{
    const QTextBlock block = pane->document()->findBlockByNumber(blockNumber);
    return qRound(pane->document()->documentLayout()->blockBoundingRect(block).height());
}
// Exercise the actual style-provided scrollbar track/line controls rather than
// sending text-movement keys to a QPlainTextEdit's internal scrollbar.
bool mouseScrollStep(QScrollBar *bar, bool towardMaximum)
{
    if (!bar || !bar->isVisible() || bar->minimum() == bar->maximum()) return false;
    const int before = bar->value();
    if (towardMaximum ? before >= bar->maximum() : before <= bar->minimum()) return false;
    QStyleOptionSlider option;
    option.initFrom(bar);
    option.orientation = bar->orientation();
    option.minimum = bar->minimum();
    option.maximum = bar->maximum();
    option.sliderPosition = bar->sliderPosition();
    option.sliderValue = before;
    option.singleStep = bar->singleStep();
    option.pageStep = bar->pageStep();
    option.upsideDown = bar->invertedAppearance();
    auto control = towardMaximum ? QStyle::SC_ScrollBarAddPage : QStyle::SC_ScrollBarSubPage;
    QRect target = bar->style()->subControlRect(QStyle::CC_ScrollBar, &option, control, bar);
    if (target.isEmpty() && bar->singleStep() > 0) {
        control = towardMaximum ? QStyle::SC_ScrollBarAddLine : QStyle::SC_ScrollBarSubLine;
        target = bar->style()->subControlRect(QStyle::CC_ScrollBar, &option, control, bar);
    }
    const QPoint pos = target.center();
    if (target.isEmpty() || !bar->rect().contains(pos) ||
        bar->style()->hitTestComplexControl(QStyle::CC_ScrollBar, &option, pos, bar) != control) {
        qWarning() << "scroll gesture has no actual track/line target" << bar->orientation()
                   << "value" << before << "range" << bar->minimum() << bar->maximum()
                   << "target" << target << "bar" << bar->rect()
                   << "page/line steps" << bar->pageStep() << bar->singleStep();
        return false;
    }
    QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, pos);
    QCoreApplication::processEvents();
    qInfo() << "actual scrollbar gesture" << bar->orientation() << "toward max" << towardMaximum
            << "value" << before << "->" << bar->value() << "maximum" << bar->maximum()
            << "target" << target;
    return towardMaximum ? bar->value() > before : bar->value() < before;
}

bool mouseScrollToEdge(QScrollBar *bar, bool towardMaximum)
{
    const int target = towardMaximum ? bar->maximum() : bar->minimum();
    for (int i = 0; i < 100 && bar->value() != target; ++i) {
        // These are deliberate consecutive user scroll actions, not retries:
        // any non-moving gesture fails immediately.
        if (!mouseScrollStep(bar, towardMaximum)) return false;
    }
    return bar->value() == target;
}
}
class TextViewTests : public QObject {
    Q_OBJECT
private slots:
    void ruleRefreshRetainsExactMergeTarget()
    {
        QTemporaryDir dir;
        const QString left = dir.filePath("left.txt"), right = dir.filePath("right.txt");
        writeFile(left, "TITLE\nanchor-one\nleft-middle\nanchor-two\nleft-last\n");
        const QByteArray original("Title\nanchor-one\nright-middle\nanchor-two\nright-last\n");
        writeFile(right, original);
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *copyRight = widget->findChild<QPushButton *>("copyToRight");
        QVERIFY(copyRight);
        const auto defaults = session.comparisonOptions();
        auto ignored = defaults;
        ignored.ignoreCase = true;
        QCOMPARE(session.differenceCount(), 3);
        session.selectDifference(1);
        session.setComparisonOptions(ignored);
        QCOMPARE(session.differenceCount(), 2);
        const int retainedIndex = session.currentDifference();
        QVERIFY(copyRight->isEnabled());
        copyRight->click();
        QCOMPARE(session.rightDocument().lines().at(2).text, QStringLiteral("left-middle"));
        QCOMPARE(session.rightDocument().lines().at(4).text, QStringLiteral("right-last"));
        QCOMPARE(readFile(right), original);
        QCOMPARE(retainedIndex, 0);

        session.undo();
        session.setComparisonOptions(defaults);
        session.firstDifference();
        session.sessionSettings()->setValue(QStringLiteral("text.ignoreCase"), true);
        QCOMPARE(session.currentDifference(), -1);
        QVERIFY(!copyRight->isEnabled());
        QVERIFY(session.statusText().contains(QStringLiteral("Select a difference")));
        QVERIFY(!session.copyDifference(true));
        QCOMPARE(session.rightDocument().lines().at(2).text, QStringLiteral("right-middle"));
        session.setComparisonOptions(defaults);
        QCOMPARE(session.currentDifference(), -1);
        session.firstDifference();
        QCOMPARE(session.currentDifference(), 0);
        QVERIFY(copyRight->isEnabled());
    }

    void bomSaveAndSaveKeepClearedMergeTarget()
    {
        QTemporaryDir dir;
        const QString left = dir.filePath("left.txt"), right = dir.filePath("right.txt");
        writeFile(left, "TITLE\nanchor\nleft-only\n");
        const QByteArray body("Title\nanchor\nright-only\n");
        const QByteArray withBom = QByteArray::fromHex("efbbbf") + body;
        writeFile(right, withBom);
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *copyRight = widget->findChild<QPushButton *>("copyToRight");
        auto *saveRight = widget->findChild<QPushButton *>("saveRight");
        auto *bomSave = widget->findChild<QComboBox *>("bomSaveRight");
        QVERIFY(copyRight && saveRight && bomSave);
        QCOMPARE(session.differenceCount(), 2);
        session.firstDifference();
        auto options = session.comparisonOptions();
        options.ignoreCase = true;
        session.setComparisonOptions(options);
        QCOMPARE(session.differenceCount(), 1);
        QCOMPARE(session.currentDifference(), -1);
        QVERIFY(!copyRight->isEnabled());
        const int never = Text::availableBomSavePolicies().indexOf(Text::BomSavePolicy::NeverWrite);
        QVERIFY(never >= 0);
        bomSave->setCurrentIndex(never);
        QVERIFY(saveRight->isEnabled());
        QCOMPARE(readFile(right), withBom);
        QCOMPARE(session.currentDifference(), -1);
        QVERIFY(!copyRight->isEnabled());
        QVERIFY(!session.copyDifference(true));
        saveRight->click();
        QCOMPARE(readFile(right), body);
        QVERIFY(!saveRight->isEnabled());
        QCOMPARE(session.currentDifference(), -1);
        QVERIFY(!copyRight->isEnabled());
        const QString savedAs = dir.filePath("output.txt");
        QVERIFY(session.saveSideAs(false, savedAs, false));
        QCOMPARE(session.rightPath(), savedAs);
        QCOMPARE(readFile(savedAs), body);
        QCOMPARE(session.currentDifference(), -1);
        QVERIFY(!copyRight->isEnabled());
        session.firstDifference();
        QVERIFY(copyRight->isEnabled());
        copyRight->click();
        QCOMPARE(session.rightDocument().lines().at(2).text, QStringLiteral("left-only"));
        QCOMPARE(readFile(right), body);
    }

    void compareButtonRecoversFailedInitialOpen()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto left = directory.filePath(QStringLiteral("left.txt"));
        const auto right = directory.filePath(QStringLiteral("right.txt"));
        const auto missing = directory.filePath(QStringLiteral("missing.txt"));
        writeFile(left, "old\n");
        writeFile(right, "new\n");
        TextCompareSession session(left, missing);
        QScopedPointer<QWidget> widget(session.createWidget());
        QString error;
        QVERIFY(!session.open(&error));
        QVERIFY(!error.isEmpty());

        auto *rightPath = widget->findChild<QLineEdit *>(QStringLiteral("rightPath"));
        auto *compare = widget->findChild<QPushButton *>(QStringLiteral("compareFiles"));
        QVERIFY(rightPath && compare);
        rightPath->setText(right);
        compare->click();

        QCOMPARE(session.state(), CompareSession::State::Open);
        QCOMPARE(session.rightPath(), right);
        QCOMPARE(session.rightDocument().normalizedText(), QStringLiteral("new\n"));
        QCOMPARE(session.differenceCount(), 1);
    }

    void emptySessionAndRealFiles()
    {
        TextCompareSession session;
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        QVERIFY(widget->findChild<TextPane *>("leftTextPane"));
        QVERIFY(widget->findChild<TextPane *>("rightTextPane"));
        QTemporaryDir directory;
        const QString left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        writeFile(left, "a\nb\nc\nd\n"); writeFile(right, "a\nnew\nb\nchanged\nd\n");
        QVERIFY(session.setPaths(left, right));
        QCOMPARE(session.leftPath(), left);
        // 差异**块**是 3 块（新增 `new`、删除 `c`、新增 `changed`），
        // 而「一处改动」是 2 处（`new` 那处插入，以及 `c`→`changed` 那处改写）。
        // 两个数都要断言：TXT-005 之后块的粒度可以比「一处改动」更细，
        // 界面上的导航/状态栏/复制全都按后者算，只盯块数会把这条契约漏掉。
        QCOMPARE(session.comparison().differences.size(), 3);
        QCOMPARE(session.differenceCount(), 2);
        auto *a = widget->findChild<TextPane *>("leftTextPane");
        auto *b = widget->findChild<TextPane *>("rightTextPane");
        QCOMPARE(a->blockCount(), b->blockCount());
        QVERIFY(a->isReadOnly()); QVERIFY(b->isReadOnly());
        session.firstDifference(); QCOMPARE(session.currentDifference(), 0);
        session.nextDifference(); QCOMPARE(session.currentDifference(), 1);
        session.nextDifference(); QCOMPARE(session.currentDifference(), 1);
        QVERIFY(session.statusText().contains("last"));
        session.previousDifference(); QCOMPARE(session.currentDifference(), 0);
        const QString screenshot = qEnvironmentVariable("LQCOMPARE_TEXT_SCREENSHOT_PATH");
        if (!screenshot.isEmpty()) {
            widget->resize(1280, 720);
            widget->show();
            QTest::qWait(100);
            QVERIFY(widget->grab().save(screenshot));
        }
    }
    void clipboardKeepsOriginalUnicodeSeparators()
    {
        QTemporaryDir temp;
        const QString left = temp.filePath("left.txt"), right = temp.filePath("right.txt");
        const QString original = QStringLiteral("a\u2028b\u2029c\u21b5\u00b6z");
        const QString rendered = QStringLiteral("a\u21b5b\u00b6c\u21b5\u00b6z");
        writeFile(left, (original + QStringLiteral("\n\nomega\n")).toUtf8());
        writeFile(right, (original + QStringLiteral("\nINSERT\n\nomega\n")).toUtf8());
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QCOMPARE(session.leftDocument().lines().first().text, original);
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *pane = widget->findChild<TextPane *>("leftTextPane");
        QVERIFY(pane);
        QCOMPARE(pane->lineNumbers(), QVector<int>({0, -1, 1, 2}));
        const auto document = pane->document();
        QCOMPARE(document->firstBlock().text(), rendered);

        QTextCursor cursor(document);
        cursor.setPosition(1);
        cursor.setPosition(7, QTextCursor::KeepAnchor);
        pane->setTextCursor(cursor);
        pane->copy();
        const QString withinLine = QApplication::clipboard()->text();

        const auto omega = document->findBlockByNumber(3);
        cursor.setPosition(omega.position() + 2);
        cursor.setPosition(3, QTextCursor::KeepAnchor);
        pane->setTextCursor(cursor);
        pane->copy();
        const QString acrossGap = QApplication::clipboard()->text();
        QCOMPARE(QStringList({withinLine, acrossGap}),
                 QStringList({original.mid(1, 6), original.mid(3) + QStringLiteral("\n\nom")}));

        // 显示相同的新原文也必须刷新复制数据，不能继续还原上一份文件。
        writeFile(left, (rendered + QStringLiteral("\n\nomega\n")).toUtf8());
        QVERIFY(session.reload());
        cursor = QTextCursor(document);
        cursor.setPosition(1);
        cursor.setPosition(7, QTextCursor::KeepAnchor);
        pane->setTextCursor(cursor);
        pane->copy();
        QCOMPARE(QApplication::clipboard()->text(), rendered.mid(1, 6));
    }

    void clipboardPreservesNonBreakingSpaces()
    {
        QTemporaryDir temp;
        const QString left = temp.filePath("left.txt"), right = temp.filePath("right.txt");
        const QString line = QStringLiteral("a\u00a0b c");
        writeFile(left, (line + QStringLiteral("\nomega\n")).toUtf8());
        writeFile(right, (line + QStringLiteral("\nINSERT\nomega\n")).toUtf8());
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *pane = widget->findChild<TextPane *>("leftTextPane");
        QVERIFY(pane);
        QCOMPARE(pane->lineNumbers(), QVector<int>({0, -1, 1}));
        QTextCursor cursor(pane->document());
        cursor.setPosition(1);
        cursor.setPosition(4, QTextCursor::KeepAnchor);
        pane->setTextCursor(cursor);
        pane->copy();
        QCOMPARE(QApplication::clipboard()->text(), line.mid(1, 3));
        pane->selectAll();
        pane->copy();
        QCOMPARE(QApplication::clipboard()->text(), line + QStringLiteral("\nomega"));
    }

    void clipboardSkipsAlignmentGapsButKeepsRealBlankLines()
    {
        QTemporaryDir temp;
        const QString left = temp.filePath("left.txt"), right = temp.filePath("right.txt");
        writeFile(left, "alpha\n\ncommon\nomega\n");
        writeFile(right, "PREFIX\nalpha\n\ncommon\nINSERT\nomega\nSUFFIX\n");
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *pane = widget->findChild<TextPane *>("leftTextPane");
        QVERIFY(pane);
        QCOMPARE(pane->lineNumbers(), QVector<int>({-1, 0, 1, 2, -1, 3, -1}));
        pane->selectAll();
        pane->copy();
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("alpha\n\ncommon\nomega"));
        const auto document = pane->document();
        const auto common = document->findBlockByNumber(3);
        const auto omega = document->findBlockByNumber(5);
        QTextCursor reversed(document);
        reversed.setPosition(omega.position() + 2);
        reversed.setPosition(common.position() + 2, QTextCursor::KeepAnchor);
        pane->setTextCursor(reversed);
        pane->copy();
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("mmon\nom"));
        reversed.setPosition(omega.position());
        reversed.setPosition(common.position() + 2, QTextCursor::KeepAnchor);
        pane->setTextCursor(reversed);
        pane->copy();
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("mmon\n"));
    }

    void copyThenSaveIsExplicit()
    {
        QTemporaryDir directory;
        const QString left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        writeFile(left, "a\nleft\nc\n"); writeFile(right, "a\nright\nc\n");
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QVERIFY(session.copyDifference(true));
        QVERIFY(session.isDirty());
        QCOMPARE(readFile(right), QByteArray("a\nright\nc\n"));
        QVERIFY(session.comparison().differences.isEmpty());
        QVERIFY(!session.reload());
        QVERIFY(!session.setPaths({}, {}));
        QVERIFY(session.save());
        QVERIFY(!session.isDirty());
        QCOMPARE(readFile(right), readFile(left));
    }
    void dirtyExternalConflictAndFailedReload()
    {
        QTemporaryDir directory;
        const QString left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        writeFile(left, "left\n"); writeFile(right, "right\n");
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QVERIFY(session.setText(true, "edited left\n"));
        QVERIFY(session.setText(false, "edited right\n"));
        writeFile(right, "external\n");
        QString error;
        QVERIFY(!session.save(&error));
        QCOMPARE(readFile(left), QByteArray("left\n"));
        QCOMPARE(readFile(right), QByteArray("external\n"));
        QVERIFY(session.isDirty());
        QVERIFY(!session.setEncoding(true, "ISO-8859-1", &error));
        session.setDirty(false); // Explicit discard authorized by shell.
        QVERIFY(session.reload());
        QCOMPARE(session.leftDocument().normalizedText(), QStringLiteral("left\n"));
        QVERIFY(!session.setPaths(directory.filePath("missing"), right, &error));
        QCOMPARE(session.leftPath(), left);
        QCOMPARE(session.leftDocument().normalizedText(), QStringLiteral("left\n"));
    }
    void ruleUiChangesActualResult()
    {
        TextCompareSession session;
        QVERIFY(session.open());
        QVERIFY(session.setText(true, "Hello\n"));
        QVERIFY(session.setText(false, "hello\n"));
        QScopedPointer<QWidget> widget(session.createWidget());
        QCOMPARE(session.comparison().differences.size(), 1);
        widget->findChild<QCheckBox *>("ignoreCase")->setChecked(true);
        QCOMPARE(session.comparison().differences.size(), 0);
        QCOMPARE(session.comparison().ignoredBlocks, 1);
        QCOMPARE(session.leftDocument().normalizedText(), QStringLiteral("Hello\n"));
        QCOMPARE(session.sessionSettings()->value("text.ignoreCase").toBool(), true);
    }
    void standaloneSaveAsWithNoTabContainer()
    {
        struct RestoreDialogs {
            bool old = QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
            ~RestoreDialogs() { QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, old); }
        } restore;
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        const auto target = directory.filePath("copy.txt");
        writeFile(left, "left source\n");
        writeFile(right, "right source\n");
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QVERIFY(session.setText(false, QStringLiteral("standalone edit\n")));
        QScopedPointer<QWidget> view(session.createWidget());
        view->show();
        auto *button = view->findChild<QPushButton *>(QStringLiteral("saveAsRight"));
        QVERIFY(button && button->isEnabled());
        const auto picker = TestSupport::saveNewFileThroughPicker(target, [&] { button->click(); });
        QVERIFY2(picker.ok(), qPrintable(picker.diagnostic));
        QCOMPARE(readFile(target), QByteArray("standalone edit\n"));
        QCOMPARE(session.rightPath(), target);
        QVERIFY(!session.isDirty());
        QCOMPARE(readFile(left), QByteArray("left source\n"));
        QCOMPARE(readFile(right), QByteArray("right source\n"));
    }

    void saveAsCarriesDestinationSnapshotIntoWriter_data()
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
    void saveAsCarriesDestinationSnapshotIntoWriter()
    {
        QFETCH(int, scenario);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        const auto target = directory.filePath("target.txt"), backup = directory.filePath("backup.txt");
        const auto different = directory.filePath("different.txt");
        writeFile(left, "left source\n");
        writeFile(right, "right source\n");
        if (scenario != 4 && scenario != 6) writeFile(target, "existing\n");
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QVERIFY(session.setText(false, QStringLiteral("approved content\n")));

        Merge::OutputFile approval;
        QString error;
        QVERIFY2(approval.setPath(target, {}, &error), qPrintable(error));
        if (scenario == 1 || scenario == 4) writeFile(target, "external data\n");
        if (scenario == 2) QVERIFY(QFile::remove(target));
        if (scenario == 3) {
            QVERIFY(QFile::rename(target, backup));
            writeFile(target, "existing\n");
        }

        const bool allowed = scenario == 0 || scenario == 6;
        QCOMPARE(session.saveSideAs(false, scenario == 5 ? different : target, true, &error, &approval), allowed);
        QCOMPARE(readFile(left), QByteArray("left source\n"));
        QCOMPARE(readFile(right), QByteArray("right source\n"));
        QVERIFY(!QFileInfo::exists(different));
        if (allowed) {
            QCOMPARE(readFile(target), QByteArray("approved content\n"));
            QCOMPARE(session.rightPath(), target);
            QVERIFY(!session.isDirty());
        } else {
            QVERIFY(!error.isEmpty());
            QCOMPARE(session.rightPath(), right);
            QVERIFY(session.isDirty());
            QCOMPARE(session.rightDocument().normalizedText(), QStringLiteral("approved content\n"));
            if (scenario == 2) QVERIFY(!QFileInfo::exists(target));
            else QCOMPARE(readFile(target), (scenario == 1 || scenario == 4)
                ? QByteArray("external data\n") : QByteArray("existing\n"));
            if (scenario == 3) QCOMPARE(readFile(backup), QByteArray("existing\n"));
        }
    }

    void saveAsProtectsOtherSide()
    {
        QTemporaryDir directory;
        const QString left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        writeFile(left, "left"); writeFile(right, "right");
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QString error;
        QVERIFY(!session.saveSideAs(true, right, true, &error));
        QCOMPARE(readFile(right), QByteArray("right"));
        const auto output = directory.filePath("output.txt");
        QVERIFY(session.saveSideAs(true, output, false, &error));
        QCOMPARE(session.leftPath(), output);
    }
    void rejectedDecoderReloadKeepsPreviouslyWorkingEncoding()
    {
        QTemporaryDir directory;
        const auto initial = directory.filePath("initial.txt");
        const auto replacement = directory.filePath("replacement.txt");
        const auto right = directory.filePath("right.txt");
        writeFile(initial, QByteArray::fromHex("e90a"));
        writeFile(replacement, QByteArray::fromHex("e90a"));
        writeFile(right, "right");
        TextCompareSession session(initial, right);
        const auto key = QStringLiteral("text.leftEncoding");
        session.sessionSettings()->setValue(key, QByteArray("ISO-8859-1"));
        QVERIFY(session.open());
        QCOMPARE(session.leftDocument().codecName(), QByteArray("ISO-8859-1"));
        session.sessionSettings()->setValue(key, QByteArray("not-an-encoding"));
        QString error;
        QVERIFY(!session.reload(&error));
        QVERIFY(error.contains(QStringLiteral("Unsupported text encoding")));
        QCOMPARE(session.leftPath(), initial);
        QCOMPARE(session.leftDocument().codecName(), QByteArray("ISO-8859-1"));
        QVERIFY2(session.setPaths(replacement, right, &error), qPrintable(error));
        QCOMPARE(session.leftPath(), replacement);
        QCOMPARE(session.leftDocument().codecName(), QByteArray("ISO-8859-1"));
        session.sessionSettings()->setValue(key, QByteArray("windows-1252"));
        QVERIFY2(session.reload(&error), qPrintable(error));
        QCOMPARE(session.leftDocument().codecName().toLower(), QByteArray("windows-1252"));
    }
    void decodeControlsRequireBothBuffersSaved()
    {
        QTemporaryDir directory;
        const auto left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        writeFile(left, "left\n"); writeFile(right, "right\n");
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *leftDecode = widget->findChild<QComboBox *>("encodingLeft");
        auto *rightDecode = widget->findChild<QComboBox *>("encodingRight");
        auto *ending = widget->findChild<QComboBox *>("lineEndingRight");
        auto *bom = widget->findChild<QComboBox *>("bomSaveRight");
        auto *save = widget->findChild<QPushButton *>("saveRight");
        QVERIFY(leftDecode && rightDecode && ending && bom && save);
        QVERIFY(leftDecode->isEnabled() && rightDecode->isEnabled());
        QVERIFY(session.setText(false, QStringLiteral("right changed\n")));
        QVERIFY(!leftDecode->isEnabled());
        QVERIFY(!rightDecode->isEnabled());
        QVERIFY(ending->isEnabled() && bom->isEnabled() && save->isEnabled());
        save->click();
        QCOMPARE(readFile(right), QByteArray("right changed\n"));
        QVERIFY(leftDecode->isEnabled() && rightDecode->isEnabled());
        const int latin = leftDecode->findText(QStringLiteral("ISO-8859-1"));
        QVERIFY(latin > 0);
        QVERIFY(QMetaObject::invokeMethod(leftDecode, "activated", Q_ARG(int, latin)));
        QCOMPARE(session.leftDocument().codecName(), QByteArray("ISO-8859-1"));
        QCOMPARE(session.rightDocument().bytes(), QByteArray("right changed\n"));
    }
    void editorAppliesWithoutWritingPadding()
    {
        QTemporaryDir directory;
        const QString path = directory.filePath("right.txt");
        writeFile(path, "one\r\ntwo\r\n");
        TextCompareSession session({}, path);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->resize(1280, 700);
        widget->show();
        QTimer::singleShot(0, [] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog) qFatal("Editor did not open");
            auto *editor = dialog->findChild<QPlainTextEdit *>("textBufferEditor");
            if (!editor) qFatal("Editor missing");
            editor->selectAll();
            editor->insertPlainText(QStringLiteral("one\ntwo changed\n"));
            dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Apply)->click();
        });
        widget->findChild<QPushButton *>("editRight")->click();
        QVERIFY(session.isDirty());
        QCOMPARE(session.rightDocument().bytes(), QByteArray("one\r\ntwo changed\r\n"));
        QCOMPARE(readFile(path), QByteArray("one\r\ntwo\r\n"));
        QVERIFY(session.saveSide(false));
        QCOMPARE(readFile(path), QByteArray("one\r\ntwo changed\r\n"));
    }
    void scrollingUsesAlignedRows()
    {
        TextCompareSession session;
        QVERIFY(session.open());
        QString left, right;
        for (int i = 0; i < 180; ++i) {
            const QString line = QStringLiteral("line %1\n").arg(i);
            left += line;
            if (i % 8 == 0) right += QStringLiteral("inserted\n");
            right += line;
        }
        QVERIFY(session.setText(true, left)); QVERIFY(session.setText(false, right));
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->resize(1280, 700); widget->show(); QTest::qWait(30);
        auto *a = widget->findChild<TextPane *>("leftTextPane");
        auto *b = widget->findChild<TextPane *>("rightTextPane");
        a->verticalScrollBar()->setValue(80);
        QCOMPARE(a->verticalScrollBar()->value(), b->verticalScrollBar()->value());
        QCOMPARE(a->blockCount(), b->blockCount());
        QCOMPARE(a->blockCount(), session.comparison().rows.size());
    }
    void undoRedoSurvivesRuleAndSaveChanges()
    {
        QTemporaryDir directory;
        const auto path = directory.filePath("right.txt");
        writeFile(path, "original\r\n");
        TextCompareSession session({}, path);
        QVERIFY(session.open());
        QVERIFY(!session.canUndo());
        QVERIFY(session.setText(false, "first\n"));
        QVERIFY(session.setText(false, "second\n"));
        QVERIFY(session.canUndo()); QVERIFY(!session.canRedo());
        session.undo();
        QCOMPARE(session.rightDocument().bytes(), QByteArray("first\r\n"));
        QVERIFY(session.canRedo());
        auto options = session.comparisonOptions(); options.ignoreCase = true;
        session.setComparisonOptions(options);
        QVERIFY(session.canRedo());
        session.redo();
        QCOMPARE(session.rightDocument().bytes(), QByteArray("second\r\n"));
        QVERIFY(session.save()); QVERIFY(!session.isDirty());
        session.undo(); QVERIFY(session.isDirty());
        QCOMPARE(session.rightDocument().bytes(), QByteArray("first\r\n"));
        QCOMPARE(readFile(path), QByteArray("second\r\n"));
        session.redo(); QVERIFY(!session.isDirty());
        session.setLineEnding(false, Text::Eol::LF);
        QCOMPARE(session.rightDocument().bytes(), QByteArray("second\n"));
        session.undo(); QCOMPARE(session.rightDocument().bytes(), QByteArray("second\r\n"));
    }
    void failedSearchDoesNotChangeMergeSelection()
    {
        TextCompareSession session;
        QVERIFY(session.open());
        QVERIFY(session.setText(true, QStringLiteral("Unique L1\nanchor one\nL2\nanchor two\nL3\n")));
        QVERIFY(session.setText(false, QStringLiteral("R1\nanchor one\nR2\nanchor two\nR3\n")));
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->resize(900, 500);
        widget->show();
        widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        auto *left = widget->findChild<TextPane *>(QStringLiteral("leftTextPane"));
        QVERIFY(left);
        QCOMPARE(session.differenceCount(), 3);
        session.lastDifference();
        QVERIFY(session.goToLine(4, true));
        QTRY_VERIFY(left->hasFocus());
        const auto before = left->textCursor();
        QCOMPARE(session.currentDifference(), 2);
        QVERIFY(!session.findText(QStringLiteral("no such term")));
        QCOMPARE(left->textCursor().position(), before.position());
        QCOMPARE(left->textCursor().anchor(), before.anchor());
        QCOMPARE(session.currentDifference(), 2);
        QVERIFY(session.statusText().contains(QStringLiteral("not found")));
        QVERIFY(session.findText(QStringLiteral("unique l1")));
        QCOMPARE(left->textCursor().selectedText(), QStringLiteral("Unique L1"));
        QVERIFY(session.statusText().contains(QStringLiteral("wrapped")));
        QCOMPARE(session.currentDifference(), 0);
    }

    void repeatFindShortcutNavigatesAndWraps()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.txt"), rightPath = directory.filePath("right.txt");
        const QByteArray leftBytes("top\nNeedle one needle two\nanchor\nNeedle three\nend\n");
        const QByteArray rightBytes("top\nneedle right first\nanchor\nneedle right second\nend\n");
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        TextCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->resize(1250, 700);
        widget->show();
        widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        auto *left = widget->findChild<TextPane *>("leftTextPane");
        auto *right = widget->findChild<TextPane *>("rightTextPane");
        QVERIFY(left && right);
        const auto location = [](TextPane *pane) {
            const auto cursor = pane->textCursor();
            return qMakePair(pane->lineNumbers().value(cursor.blockNumber(), -1),
                             cursor.selectionStart() - cursor.block().position());
        };

        QVERIFY(session.goToLine(1, true));
        QTRY_VERIFY(left->hasFocus());
        const auto initial = left->textCursor();
        QTest::keyClick(left, Qt::Key_F3);
        QCOMPARE(left->textCursor().position(), initial.position());
        QCOMPARE(left->textCursor().anchor(), initial.anchor());

        const auto openFind = [&](const QString &text, bool accepted) {
            return TestSupport::answerFindDialog(text, accepted, [&] {
                QTest::keySequence(left, QKeySequence::Find);
            });
        };
        const auto first = openFind(QStringLiteral("needle"), true);
        QVERIFY2(first.ok(true), qPrintable(first.diagnostic));
        QCOMPARE(left->textCursor().selectedText(), QStringLiteral("Needle"));
        QCOMPARE(location(left), qMakePair(1, 0));
        TestSupport::settleFindDialogOwner(widget.data());
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        QTRY_VERIFY(left->hasFocus());

        QTest::keyClick(left, Qt::Key_F3);
        QTRY_COMPARE(location(left), qMakePair(1, 11));
        QCOMPARE(left->textCursor().selectedText(), QStringLiteral("needle"));
        QTest::keyClick(left, Qt::Key_F3);
        QTRY_COMPARE(location(left), qMakePair(3, 0));
        QTest::keyClick(left, Qt::Key_F3);
        QTRY_COMPARE(location(left), qMakePair(1, 0));
        QVERIFY(session.statusText().contains(QStringLiteral("wrapped")));
        QTest::keyClick(left, Qt::Key_F3, Qt::ShiftModifier);
        QTRY_COMPARE(location(left), qMakePair(3, 0));
        QVERIFY(session.statusText().contains(QStringLiteral("wrapped")));
        QTest::keyClick(left, Qt::Key_F3, Qt::ShiftModifier);
        QTRY_COMPARE(location(left), qMakePair(1, 11));
        QVERIFY(!session.statusText().contains(QStringLiteral("wrapped")));

        const auto cancelled = openFind(QStringLiteral("other"), false);
        QVERIFY2(cancelled.ok(false), qPrintable(cancelled.diagnostic));
        QCOMPARE(location(left), qMakePair(1, 11));
        TestSupport::settleFindDialogOwner(widget.data());
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        QTRY_VERIFY(left->hasFocus());
        QTest::keyClick(left, Qt::Key_F3);
        QTRY_COMPARE(location(left), qMakePair(3, 0));
        const auto empty = openFind(QString(), true);
        QVERIFY2(empty.ok(true), qPrintable(empty.diagnostic));
        TestSupport::settleFindDialogOwner(widget.data());
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        QTRY_VERIFY(left->hasFocus());
        QTest::keyClick(left, Qt::Key_F3);
        QTRY_COMPARE(location(left), qMakePair(1, 0));

        // The search term belongs to this comparison. The user chooses which
        // file to search by moving focus, without reopening the Find dialog.
        QVERIFY(session.goToLine(1, false));
        QTRY_VERIFY(right->hasFocus());
        QTest::keyClick(right, Qt::Key_F3);
        QTRY_COMPARE(location(right), qMakePair(1, 0));
        QCOMPARE(right->textCursor().selectedText(), QStringLiteral("needle"));
        QTest::keyClick(right, Qt::Key_F3);
        QTRY_COMPARE(location(right), qMakePair(3, 0));
        QTest::keyClick(right, Qt::Key_F3, Qt::ShiftModifier);
        QTRY_COMPARE(location(right), qMakePair(1, 0));
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
        QVERIFY(!session.isDirty());
    }

    void findDialogPrefillsOriginalSelectedText_data()
    {
        QTest::addColumn<bool>("leftSide");
        QTest::addColumn<QString>("query");
        QTest::addColumn<QString>("decoy");
        QTest::addColumn<QString>("selection");
        QTest::addColumn<bool>("accept");
        const auto raw = QStringLiteral("A\u2028B\u2029C");
        const auto marker = QStringLiteral("A\u21b5B\u00b6C");
        QTest::newRow("left-single") << true << QStringLiteral("needle") << QStringLiteral("other")
                                     << QStringLiteral("single") << true;
        QTest::newRow("right-reversed") << false << QStringLiteral("汉字\U00020bb7") << QStringLiteral("other")
                                        << QStringLiteral("reversed") << true;
        QTest::newRow("source-separators") << true << raw << marker << QStringLiteral("single") << true;
        QTest::newRow("literal-display-markers") << false << marker << raw << QStringLiteral("single") << true;
        QTest::newRow("source-nonbreaking-space") << false << QStringLiteral("A\u00a0B") << QStringLiteral("A B")
                                                 << QStringLiteral("single") << true;
        QTest::newRow("cancel-prefilled") << true << QStringLiteral("needle") << QStringLiteral("other")
                                          << QStringLiteral("single") << false;
        QTest::newRow("no-selection-fallback") << true << QStringLiteral("needle") << QStringLiteral("other")
                                               << QStringLiteral("none") << false;
        QTest::newRow("multiline-fallback") << false << QStringLiteral("needle") << QStringLiteral("other")
                                            << QStringLiteral("multiline") << false;
    }

    void findDialogPrefillsOriginalSelectedText()
    {
        QFETCH(bool, leftSide);
        QFETCH(QString, query);
        QFETCH(QString, decoy);
        QFETCH(QString, selection);
        QFETCH(bool, accept);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.txt"), rightPath = directory.filePath("right.txt");
        const QString body = QStringLiteral("top\nremember\nprefix ") + query
            + QStringLiteral(" suffix\nprefix ") + decoy
            + QStringLiteral(" suffix\nprefix ") + query
            + QStringLiteral(" suffix\nremember\nend\n");
        const QByteArray leftBytes = body.toUtf8();
        const QByteArray rightBytes = (QStringLiteral("inserted on right\n") + body).toUtf8();
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        TextCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *pane = widget->findChild<TextPane *>(leftSide ? "leftTextPane" : "rightTextPane");
        QVERIFY(pane);
        widget->resize(1250, 700);
        widget->show();
        widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        const int sourceOffset = leftSide ? 0 : 1;
        const auto sourceLine = [pane] {
            return pane->lineNumbers().value(pane->textCursor().blockNumber(), -1);
        };
        QVERIFY(session.goToLine(1 + sourceOffset, leftSide));
        QTRY_VERIFY(pane->hasFocus());
        QVERIFY(session.findText(QStringLiteral("remember")));
        QVERIFY(session.goToLine(3 + sourceOffset, leftSide));
        QCOMPARE(sourceLine(), 2 + sourceOffset);
        QTextCursor cursor = pane->textCursor();
        const int start = cursor.block().position() + 7; // after "prefix "
        const int end = start + query.size();
        if (selection == QStringLiteral("reversed")) {
            cursor.setPosition(end);
            cursor.setPosition(start, QTextCursor::KeepAnchor);
        } else if (selection == QStringLiteral("multiline")) {
            cursor.setPosition(start);
            cursor.setPosition(cursor.block().next().position() + 2, QTextCursor::KeepAnchor);
        } else if (selection == QStringLiteral("single")) {
            cursor.setPosition(start);
            cursor.setPosition(end, QTextCursor::KeepAnchor);
        }
        pane->setTextCursor(cursor);
        // Opening Find must not use or alter the user's clipboard.
        const QString clipboard = QStringLiteral("find-dialog clipboard sentinel");
        QApplication::clipboard()->setText(clipboard);
        const auto result = TestSupport::answerFindDialog(QString(), accept, [&] {
            QTest::keySequence(pane, QKeySequence::Find);
        }, true);
        QVERIFY2(result.ok(accept), qPrintable(result.diagnostic));
        const bool prefill = selection == QStringLiteral("single") || selection == QStringLiteral("reversed");
        QCOMPARE(result.initialText, prefill ? query : QStringLiteral("remember"));
        QCOMPARE(QApplication::clipboard()->text(), clipboard);
        TestSupport::settleFindDialogOwner(widget.data());
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        QTRY_VERIFY(pane->hasFocus());
        if (accept) {
            // The visually similar source decoy is not a match. Repeat Find
            // now uses the accepted original query, including its raw characters.
            QCOMPARE(sourceLine(), 4 + sourceOffset);
            QTest::keyClick(pane, Qt::Key_F3);
            QTRY_COMPARE(sourceLine(), 2 + sourceOffset);
        } else {
            QCOMPARE(pane->textCursor().position(), cursor.position());
            QCOMPARE(pane->textCursor().anchor(), cursor.anchor());
            QTest::keyClick(pane, Qt::Key_F3);
            QTRY_COMPARE(sourceLine(), 5 + sourceOffset);
            QCOMPARE(pane->textCursor().selectedText(), QStringLiteral("remember"));
        }
        QVERIFY(!session.isDirty());
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
    }

    void showWhitespaceDisplaysBothTextPanes()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.txt"), rightPath = directory.filePath("right.txt");
        const QByteArray leftBytes("\tvalue\nstable\n"), rightBytes("    value\nstable\n");
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        TextCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *left = widget->findChild<TextPane *>("leftTextPane");
        auto *right = widget->findChild<TextPane *>("rightTextPane");
        QVERIFY(left && right);
        widget->resize(1250, 700);
        widget->show();
        widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        auto *toggle = widget->findChild<QCheckBox *>(QStringLiteral("showWhitespace"));
        QVERIFY(toggle && toggle->isVisible() && toggle->isEnabled());
        QVERIFY(!toggle->isChecked());
        QVERIFY(session.differenceCount() > 0);
        QVERIFY(session.goToLine(2, true));
        QVERIFY(session.goToLine(2, false));
        toggle->setFocus();
        QCoreApplication::processEvents();

        const auto flagsLeft = left->document()->defaultTextOption().flags();
        const auto flagsRight = right->document()->defaultTextOption().flags();
        QVERIFY(!flagsLeft.testFlag(QTextOption::ShowTabsAndSpaces));
        QVERIFY(!flagsRight.testFlag(QTextOption::ShowTabsAndSpaces));
        const auto indentation = [](TextPane *pane, int chars) {
            const auto row = pane->lineNumbers().indexOf(0);
            const auto block = pane->document()->findBlockByNumber(row);
            if (row < 0 || !block.isValid()) return QRect();
            QTextCursor first(block), end(block);
            end.setPosition(block.position() + chars);
            const QRect from = pane->cursorRect(first), to = pane->cursorRect(end);
            return QRect(from.left(), from.top(), to.left() - from.left(), from.height());
        };
        const QRect leftIndent = indentation(left, 1), rightIndent = indentation(right, 4);
        QVERIFY(leftIndent.isValid() && left->viewport()->rect().contains(leftIndent));
        QVERIFY(rightIndent.isValid() && right->viewport()->rect().contains(rightIndent));
        const QImage beforeLeft = left->viewport()->grab(leftIndent).toImage();
        const QImage beforeRight = right->viewport()->grab(rightIndent).toImage();
        QVERIFY(!beforeLeft.isNull() && !beforeRight.isNull());

        QTest::mouseClick(toggle, Qt::LeftButton);
        QTRY_VERIFY(toggle->isChecked());
        QCoreApplication::processEvents();
        QCOMPARE(left->document()->defaultTextOption().flags(), flagsLeft | QTextOption::ShowTabsAndSpaces);
        QCOMPARE(right->document()->defaultTextOption().flags(), flagsRight | QTextOption::ShowTabsAndSpaces);
        QCOMPARE(indentation(left, 1), leftIndent);
        QCOMPARE(indentation(right, 4), rightIndent);
        // Inspect the actual rendered indentation, not merely a setting bit.
        const QImage shownLeft = left->viewport()->grab(leftIndent).toImage();
        const QImage shownRight = right->viewport()->grab(rightIndent).toImage();
        QCOMPARE(shownLeft.size(), beforeLeft.size());
        QCOMPARE(shownRight.size(), beforeRight.size());
        QVERIFY(shownLeft != beforeLeft);
        QVERIFY(shownRight != beforeRight);

        QTest::mouseClick(toggle, Qt::LeftButton);
        QTRY_VERIFY(!toggle->isChecked());
        QCoreApplication::processEvents();
        QCOMPARE(left->document()->defaultTextOption().flags(), flagsLeft);
        QCOMPARE(right->document()->defaultTextOption().flags(), flagsRight);
        QCOMPARE(left->viewport()->grab(leftIndent).toImage(), beforeLeft);
        QCOMPARE(right->viewport()->grab(rightIndent).toImage(), beforeRight);
        QVERIFY(!session.isDirty());
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
    }

    void showWhitespacePreservesSelectionsScrollAndExactSource()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.txt"), rightPath = directory.filePath("right.txt");
        const QString prefix = QStringLiteral("\t A\u00a0B\u2028C ");
        const QString tail(200, QLatin1Char('x'));
        QStringList leftRows, rightRows;
        for (int i = 0; i < 120; ++i) {
            const QString row = prefix + QString::number(i) + tail;
            leftRows.append(row);
            rightRows.append(i == 49 ? row + QStringLiteral("right") : row);
        }
        const QByteArray leftBytes = (leftRows.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8();
        const QByteArray rightBytes = (rightRows.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8();
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        TextCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *left = widget->findChild<TextPane *>("leftTextPane");
        auto *right = widget->findChild<TextPane *>("rightTextPane");
        auto *toggle = widget->findChild<QCheckBox *>(QStringLiteral("showWhitespace"));
        widget->resize(1250, 700);
        widget->show();
        widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        QVERIFY(left && right && toggle && toggle->isVisible());
        QVERIFY(!toggle->isChecked());
        for (TextPane *pane : {left, right}) {
            const auto row = pane->lineNumbers().indexOf(49);
            QVERIFY(row >= 0);
            const auto block = pane->document()->findBlockByNumber(row);
            QVERIFY(block.isValid());
            QTextCursor cursor(block);
            cursor.setPosition(block.position() + prefix.size());
            cursor.setPosition(block.position(), QTextCursor::KeepAnchor);
            pane->setTextCursor(cursor);
            QVERIFY(pane->horizontalScrollBar()->maximum() > 30);
            QVERIFY(pane->verticalScrollBar()->maximum() > 15);
        }
        left->verticalScrollBar()->setValue(15);
        left->horizontalScrollBar()->setValue(30);
        right->horizontalScrollBar()->setValue(40);
        toggle->setFocus();
        QCoreApplication::processEvents();

        const auto leftCursor = left->textCursor(), rightCursor = right->textCursor();
        const auto leftRaw = left->document()->toRawText(), rightRaw = right->document()->toRawText();
        const auto leftNumbers = left->lineNumbers(), rightNumbers = right->lineNumbers();
        const auto leftColors = rowColours(left), rightColors = rowColours(right);
        const auto leftVertical = left->verticalScrollBar()->value(), rightVertical = right->verticalScrollBar()->value();
        const auto leftHorizontal = left->horizontalScrollBar()->value(), rightHorizontal = right->horizontalScrollBar()->value();
        QVERIFY(leftVertical > 0 && rightVertical > 0 && leftHorizontal > 0 && rightHorizontal > 0);
        const int count = session.differenceCount(), current = session.currentDifference();
        const quint64 revision = session.dirtyRevision();
        QSignalSpy comparisons(&session, &TextCompareSession::comparisonChanged);
        for (bool enabled : {true, false, true}) {
            QTest::mouseClick(toggle, Qt::LeftButton);
            QTRY_COMPARE(toggle->isChecked(), enabled);
            QCoreApplication::processEvents();
            QCOMPARE(left->document()->defaultTextOption().flags().testFlag(QTextOption::ShowTabsAndSpaces), enabled);
            QCOMPARE(right->document()->defaultTextOption().flags().testFlag(QTextOption::ShowTabsAndSpaces), enabled);
            QCOMPARE(left->textCursor().position(), leftCursor.position());
            QCOMPARE(left->textCursor().anchor(), leftCursor.anchor());
            QCOMPARE(right->textCursor().position(), rightCursor.position());
            QCOMPARE(right->textCursor().anchor(), rightCursor.anchor());
            QCOMPARE(left->verticalScrollBar()->value(), leftVertical);
            QCOMPARE(right->verticalScrollBar()->value(), rightVertical);
            QCOMPARE(left->horizontalScrollBar()->value(), leftHorizontal);
            QCOMPARE(right->horizontalScrollBar()->value(), rightHorizontal);
            QCOMPARE(left->lineNumbers(), leftNumbers);
            QCOMPARE(right->lineNumbers(), rightNumbers);
            QCOMPARE(left->document()->toRawText(), leftRaw);
            QCOMPARE(right->document()->toRawText(), rightRaw);
            QCOMPARE(rowColours(left), leftColors);
            QCOMPARE(rowColours(right), rightColors);
            QCOMPARE(session.currentDifference(), current);
            QCOMPARE(session.differenceCount(), count);
            QCOMPARE(session.dirtyRevision(), revision);
            QCOMPARE(comparisons.count(), 0);
            QVERIFY(!session.isDirty());
        }
        // Copy from the actual view while native marks are visible. The tab,
        // NBSP, and Unicode line separator must stay original characters.
        left->setFocus();
        QTRY_VERIFY(left->hasFocus());
        QTest::keySequence(left, QKeySequence::Copy);
        QCOMPARE(QApplication::clipboard()->text(), prefix);
        right->setFocus();
        QTRY_VERIFY(right->hasFocus());
        QTest::keySequence(right, QKeySequence::Copy);
        QCOMPARE(QApplication::clipboard()->text(), prefix);

        // Ordinary buffered edit + real Save control writes the original
        // characters, and changing/reloading data keeps this view's option.
        const QString edited = QStringLiteral("\t edited  value\n");
        QVERIFY(session.setText(false, edited));
        QVERIFY(session.isDirty() && toggle->isChecked());
        const auto dirtyRevision = session.dirtyRevision();
        QSignalSpy whileDirty(&session, &TextCompareSession::comparisonChanged);
        QTest::mouseClick(toggle, Qt::LeftButton);
        QTRY_VERIFY(!toggle->isChecked());
        QTest::mouseClick(toggle, Qt::LeftButton);
        QTRY_VERIFY(toggle->isChecked());
        QCOMPARE(session.dirtyRevision(), dirtyRevision);
        QCOMPARE(whileDirty.count(), 0);
        auto *save = widget->findChild<QPushButton *>(QStringLiteral("saveRight"));
        QVERIFY(save && save->isEnabled());
        save->click();
        QVERIFY(!session.isDirty());
        QCOMPARE(readFile(rightPath), edited.toUtf8());
        QCOMPARE(readFile(leftPath), leftBytes);
        QVERIFY(session.reload());
        QVERIFY(toggle->isChecked());
        QVERIFY(left->document()->defaultTextOption().flags().testFlag(QTextOption::ShowTabsAndSpaces));
        QVERIFY(right->document()->defaultTextOption().flags().testFlag(QTextOption::ShowTabsAndSpaces));
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), edited.toUtf8());
    }

    void findDialogMatchCaseControlsRepeatNavigation_data()
    {
        QTest::addColumn<bool>("leftSide");
        QTest::newRow("left") << true;
        QTest::newRow("right") << false;
    }

    void findDialogMatchCaseControlsRepeatNavigation()
    {
        QFETCH(bool, leftSide);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.txt"), rightPath = directory.filePath("right.txt");
        const QByteArray leftBytes("Needle left first\nneedle left lower\nNeedle left third\nneedle left last\n");
        const QByteArray rightBytes("Needle right first\nneedle right lower\nNeedle right third\nneedle right last\n");
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        TextCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *pane = widget->findChild<TextPane *>(leftSide ? "leftTextPane" : "rightTextPane");
        QVERIFY(pane);
        widget->resize(1250, 700);
        widget->show();
        widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        QVERIFY(session.goToLine(1, leftSide));
        QTRY_VERIFY(pane->hasFocus());
        const auto line = [pane] {
            return pane->lineNumbers().value(pane->textCursor().blockNumber(), -1);
        };
        const auto findDialog = [&](const QString &text, bool accept, bool caseSensitive, bool keepInitial = false,
                                    bool requireInitialFocus = false) {
            return TestSupport::answerFindDialog(text, accept, [&] {
                QTest::keySequence(pane, QKeySequence::Find);
            }, keepInitial, caseSensitive, requireInitialFocus);
        };

        const auto initial = findDialog(QStringLiteral("Needle"), true, true, false, true);
        QVERIFY2(initial.ok(true), qPrintable(initial.diagnostic));
        QVERIFY(initial.matchCaseAvailable);
        QVERIFY2(initial.inputFocused && initial.logicalInputFocus && initial.inputModalActive,
                 qPrintable(initial.focusDiagnostic));
        QVERIFY(!initial.initialMatchCase);
        QCOMPARE(line(), 0);
        QCOMPARE(pane->textCursor().selectedText(), QStringLiteral("Needle"));
        TestSupport::settleFindDialogOwner(widget.data());
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        QTRY_VERIFY(pane->hasFocus());
        QTest::keyClick(pane, Qt::Key_F3);
        QTRY_COMPARE(line(), 2);
        QTest::keyClick(pane, Qt::Key_F3, Qt::ShiftModifier);
        QTRY_COMPARE(line(), 0);

        // The option belongs to the accepted search, not to an unapproved
        // dialog edit. Cancel and accepted empty queries keep the old mode.
        const auto beforeCancel = pane->textCursor();
        const auto cancelled = findDialog(QStringLiteral("needle"), false, false);
        QVERIFY2(cancelled.ok(false), qPrintable(cancelled.diagnostic));
        QVERIFY(cancelled.matchCaseAvailable && cancelled.initialMatchCase);
        QCOMPARE(cancelled.initialText, QStringLiteral("Needle"));
        QCOMPARE(pane->textCursor().position(), beforeCancel.position());
        QCOMPARE(pane->textCursor().anchor(), beforeCancel.anchor());
        TestSupport::settleFindDialogOwner(widget.data());
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        QTRY_VERIFY(pane->hasFocus());
        QTest::keyClick(pane, Qt::Key_F3);
        QTRY_COMPARE(line(), 2);
        const auto empty = findDialog(QString(), true, false);
        QVERIFY2(empty.ok(true), qPrintable(empty.diagnostic));
        QVERIFY(empty.initialMatchCase);
        TestSupport::settleFindDialogOwner(widget.data());
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        QTRY_VERIFY(pane->hasFocus());
        QTest::keyClick(pane, Qt::Key_F3);
        QTRY_COMPARE(line(), 0);

        // Accepting the switched option now includes differently cased matches.
        const auto insensitive = findDialog(QString(), true, false, true);
        QVERIFY2(insensitive.ok(true), qPrintable(insensitive.diagnostic));
        QVERIFY(insensitive.initialMatchCase);
        QCOMPARE(insensitive.initialText, QStringLiteral("Needle"));
        QCOMPARE(line(), 1);
        QCOMPARE(pane->textCursor().selectedText(), QStringLiteral("needle"));
        TestSupport::settleFindDialogOwner(widget.data());
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        QTRY_VERIFY(pane->hasFocus());
        QTest::keyClick(pane, Qt::Key_F3);
        QTRY_COMPARE(line(), 2);
        QTest::keyClick(pane, Qt::Key_F3, Qt::ShiftModifier);
        QTRY_COMPARE(line(), 1);
        const auto remembered = findDialog(QString(), false, false, true);
        QVERIFY2(remembered.ok(false), qPrintable(remembered.diagnostic));
        QVERIFY(!remembered.initialMatchCase);
        QVERIFY(!session.isDirty());
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
    }

    void wholeWordsIdentifierBoundaries_data()
    {
        QTest::addColumn<bool>("leftSide");
        QTest::addColumn<bool>("caseSensitive");
        QTest::newRow("left-insensitive") << true << false;
        QTest::newRow("right-insensitive") << false << false;
        QTest::newRow("left-sensitive") << true << true;
        QTest::newRow("right-sensitive") << false << true;
    }

    void wholeWordsIdentifierBoundaries()
    {
        QFETCH(bool, leftSide);
        QFETCH(bool, caseSensitive);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto lp=dir.filePath("left.txt"), rp=dir.filePath("right.txt");
        const QStringList source{
            QStringLiteral("foobar _foo foo_bar xfoo foo2"),
            QStringLiteral("foo\u0301 \u0301foo \U00010400foo foo\U00010400 foo\uff11 foo\u203fbar"),
            QStringLiteral("prefix (foo) / FOO suffix"),
            QStringLiteral("foo_bar following"),
            QStringLiteral(" \u00a0foo; FOO!"),
            QStringLiteral("tail foo2")
        };
        auto peer=source;
        peer.insert(1,QStringLiteral("peer alignment insertion"));
        const QByteArray activeBytes=(source.join(QLatin1Char('\n'))+QLatin1Char('\n')).toUtf8();
        const QByteArray peerBytes=(peer.join(QLatin1Char('\n'))+QLatin1Char('\n')).toUtf8();
        const QByteArray lb=leftSide?activeBytes:peerBytes, rb=leftSide?peerBytes:activeBytes;
        writeFile(lp,lb); writeFile(rp,rb);
        TextCompareSession session(lp,rp);
        QVERIFY(session.open());
        session.setReadOnly(true,true);
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->resize(1250,700); widget->show(); widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        auto *pane=widget->findChild<TextPane *>(leftSide?"leftTextPane":"rightTextPane");
        QVERIFY(pane && pane->isReadOnly());
        QVERIFY(pane->lineNumbers().contains(-1));
        QVERIFY(session.goToLine(1,leftSide));
        QTRY_VERIFY(pane->hasFocus());
        const auto line=[&]{return pane->lineNumbers().value(pane->textCursor().blockNumber(),-1);};
        const auto column=[&]{
            const int start=pane->textCursor().selectionStart();
            return start-pane->document()->findBlock(start).position();
        };
        const auto findDialog=[&](const QString &text,bool accept,bool sensitive,bool whole,
                                  bool keepInitial=false,bool initialFocus=false) {
            return TestSupport::answerFindDialog(text,accept,[&]{
                QTest::keySequence(pane,QKeySequence::Find);
            },keepInitial,sensitive,initialFocus,whole);
        };
        const quint64 revision=session.dirtyRevision();
        QSignalSpy comparisons(&session,&TextCompareSession::comparisonChanged);
        const auto initial=findDialog(QStringLiteral("foo"),true,caseSensitive,true,false,true);
        QVERIFY2(initial.ok(true),qPrintable(initial.diagnostic));
        QVERIFY2(initial.inputFocused && initial.logicalInputFocus && initial.inputModalActive,
                 qPrintable(initial.focusDiagnostic));
        // On the old implementation actual Ctrl+F finds "foo" in "foobar".
        // Check the resulting real source selection before checking the new UI.
        QCOMPARE(line(),2); QCOMPARE(column(),8);
        QCOMPARE(pane->textCursor().selectedText(),QStringLiteral("foo"));
        QVERIFY(initial.wholeWordsAvailable && !initial.initialWholeWords);
        QVERIFY(initial.matchCaseAvailable && !initial.initialMatchCase);
        TestSupport::settleFindDialogOwner(widget.data());
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        QTRY_VERIFY(pane->hasFocus());

        if (!caseSensitive) {
            QTest::keyClick(pane,Qt::Key_F3);
            QTRY_COMPARE(line(),2); QCOMPARE(column(),15);
            QCOMPARE(pane->textCursor().selectedText(),QStringLiteral("FOO"));
        }
        QTest::keyClick(pane,Qt::Key_F3);
        QTRY_COMPARE(line(),4); QCOMPARE(column(),2);
        QCOMPARE(pane->textCursor().selectedText(),QStringLiteral("foo"));
        if (!caseSensitive) {
            QTest::keyClick(pane,Qt::Key_F3);
            QTRY_COMPARE(line(),4); QCOMPARE(column(),7);
            QCOMPARE(pane->textCursor().selectedText(),QStringLiteral("FOO"));
        }
        QTest::keyClick(pane,Qt::Key_F3);
        QTRY_COMPARE(line(),2); QCOMPARE(column(),8);
        QVERIFY(session.statusText().contains(QStringLiteral("wrapped")));
        QTest::keyClick(pane,Qt::Key_F3,Qt::ShiftModifier);
        QTRY_COMPARE(line(),4); QCOMPARE(column(),caseSensitive?2:7);
        QVERIFY(session.statusText().contains(QStringLiteral("wrapped")));

        const auto selected=pane->textCursor();
        const auto cancelled=findDialog(QStringLiteral("other"),false,!caseSensitive,false);
        QVERIFY2(cancelled.ok(false),qPrintable(cancelled.diagnostic));
        QVERIFY(cancelled.initialWholeWords && cancelled.wholeWordsAvailable);
        QCOMPARE(cancelled.initialMatchCase,caseSensitive);
        QCOMPARE(pane->textCursor().position(),selected.position());
        QCOMPARE(pane->textCursor().anchor(),selected.anchor());
        TestSupport::settleFindDialogOwner(widget.data());
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        QTRY_VERIFY(pane->hasFocus());
        QTest::keyClick(pane,Qt::Key_F3);
        QTRY_COMPARE(line(),2); QCOMPARE(column(),8);

        const auto empty=findDialog(QString(),true,!caseSensitive,false);
        QVERIFY2(empty.ok(true),qPrintable(empty.diagnostic));
        QVERIFY(empty.initialWholeWords);
        QCOMPARE(empty.initialMatchCase,caseSensitive);
        TestSupport::settleFindDialogOwner(widget.data());
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        QTRY_VERIFY(pane->hasFocus());
        QTest::keyClick(pane,Qt::Key_F3);
        QTRY_COMPARE(line(),caseSensitive?4:2); QCOMPARE(column(),caseSensitive?2:15);

        // "oob" exists as a substring inside foobar but has no whole word
        // match. An accepted miss, and F3 repeating it, retain the actual
        // selection/caret and current difference instead of jumping.
        const auto beforeMiss=pane->textCursor();
        const int difference=session.currentDifference();
        const auto miss=findDialog(QStringLiteral("oob"),true,caseSensitive,true);
        QVERIFY2(miss.ok(true),qPrintable(miss.diagnostic));
        QVERIFY(miss.initialWholeWords);
        QVERIFY(session.statusText().contains(QStringLiteral("not found")));
        QCOMPARE(pane->textCursor().anchor(),beforeMiss.anchor());
        QCOMPARE(pane->textCursor().position(),beforeMiss.position());
        QCOMPARE(session.currentDifference(),difference);
        TestSupport::settleFindDialogOwner(widget.data());
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        QTRY_VERIFY(pane->hasFocus());
        QTest::keyClick(pane,Qt::Key_F3);
        QTRY_VERIFY(session.statusText().contains(QStringLiteral("not found")));
        QCOMPARE(pane->textCursor().anchor(),beforeMiss.anchor());
        QCOMPARE(pane->textCursor().position(),beforeMiss.position());
        QCOMPARE(session.currentDifference(),difference);

        // The existing three-argument public API retains substring semantics,
        // even after a whole-word query was remembered by the dialog.
        QVERIFY(session.goToLine(1,leftSide));
        QVERIFY(session.findText(QStringLiteral("foo"),false,caseSensitive));
        QCOMPARE(line(),0); QCOMPARE(column(),0);
        const auto direct=findDialog(QString(),false,caseSensitive,false,true);
        QVERIFY2(direct.ok(false),qPrintable(direct.diagnostic));
        QVERIFY(direct.wholeWordsAvailable && !direct.initialWholeWords);
        QCOMPARE(session.dirtyRevision(),revision); QCOMPARE(comparisons.count(),0);
        QVERIFY(!session.isDirty());
        QCOMPARE(readFile(lp),lb); QCOMPARE(readFile(rp),rb);
    }

    void wholeWordsChineseText_data()
    {
        QTest::addColumn<bool>("leftSide");
        QTest::newRow("left") << true;
        QTest::newRow("right") << false;
    }

    void wholeWordsChineseText()
    {
        QFETCH(bool,leftSide);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto lp=dir.filePath("left.txt"),rp=dir.filePath("right.txt");
        const QStringList lines{
            QStringLiteral("前测试 测试值"),
            QStringLiteral("\U00010400测试 测试\u0301"),
            QStringLiteral("【测试】"),
            QStringLiteral("测试_码"),
            QStringLiteral("空格\u00a0测试!"),
            QStringLiteral("结束")
        };
        auto other=lines;
        other.insert(1,QStringLiteral("仅另一侧插入"));
        const QByteArray source=(lines.join(QLatin1Char('\n'))+QLatin1Char('\n')).toUtf8();
        const QByteArray peer=(other.join(QLatin1Char('\n'))+QLatin1Char('\n')).toUtf8();
        const QByteArray lb=leftSide?source:peer,rb=leftSide?peer:source;
        writeFile(lp,lb); writeFile(rp,rb);
        TextCompareSession session(lp,rp); QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->resize(1250,700); widget->show(); widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        auto *pane=widget->findChild<TextPane *>(leftSide?"leftTextPane":"rightTextPane");
        QVERIFY(pane && pane->lineNumbers().contains(-1));
        QVERIFY(session.goToLine(1,leftSide)); QTRY_VERIFY(pane->hasFocus());
        const auto row=[&]{return pane->lineNumbers().value(pane->textCursor().blockNumber(),-1);};
        const auto col=[&]{const int start=pane->textCursor().selectionStart();
            return start-pane->document()->findBlock(start).position();};
        const auto result=TestSupport::answerFindDialog(QStringLiteral("测试"),true,[&]{
            QTest::keySequence(pane,QKeySequence::Find);
        },false,false,true,true);
        QVERIFY2(result.ok(true),qPrintable(result.diagnostic));
        QCOMPARE(row(),2); QCOMPARE(col(),1);
        QCOMPARE(pane->textCursor().selectedText(),QStringLiteral("测试"));
        QVERIFY(result.wholeWordsAvailable&&!result.initialWholeWords);
        TestSupport::settleFindDialogOwner(widget.data());
        QVERIFY(QTest::qWaitForWindowActive(widget.data())); QTRY_VERIFY(pane->hasFocus());
        QTest::keyClick(pane,Qt::Key_F3);
        QTRY_COMPARE(row(),4); QCOMPARE(col(),3);
        QTest::keyClick(pane,Qt::Key_F3);
        QTRY_COMPARE(row(),2); QCOMPARE(col(),1);
        QTest::keyClick(pane,Qt::Key_F3,Qt::ShiftModifier);
        QTRY_COMPARE(row(),4); QCOMPARE(col(),3);
        QVERIFY(!session.isDirty());
        QCOMPARE(readFile(lp),lb); QCOMPARE(readFile(rp),rb);
    }

    void wholeWordsUsesOriginalLineSeparators_data()
    {
        QTest::addColumn<bool>("paragraph");
        QTest::addColumn<bool>("leftSide");
        QTest::newRow("line-separator-left") << false << true;
        QTest::newRow("paragraph-separator-right") << true << false;
    }

    void wholeWordsUsesOriginalLineSeparators()
    {
        QFETCH(bool,paragraph); QFETCH(bool,leftSide);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto lp=dir.filePath("left.txt"),rp=dir.filePath("right.txt");
        const QString raw=QStringLiteral("foo")+QChar(paragraph?0x2029:0x2028)+QStringLiteral("bar");
        const QString literal=QStringLiteral("foo")+QChar(paragraph?0x00b6:0x21b5)+QStringLiteral("bar");
        const QStringList lines{QStringLiteral("x")+raw,literal,
            QStringLiteral(" ")+raw+QStringLiteral(" "),raw+QStringLiteral("_"),
            QStringLiteral("x ")+raw+QStringLiteral("!")};
        auto other=lines;
        other.insert(1,QStringLiteral("peer alignment insertion"));
        const QByteArray source=(lines.join(QLatin1Char('\n'))+QLatin1Char('\n')).toUtf8();
        const QByteArray peer=(other.join(QLatin1Char('\n'))+QLatin1Char('\n')).toUtf8();
        const QByteArray lb=leftSide?source:peer,rb=leftSide?peer:source;
        writeFile(lp,lb); writeFile(rp,rb);
        TextCompareSession session(lp,rp); QVERIFY(session.open());
        session.setReadOnly(true,true);
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->resize(1250,700); widget->show(); widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        auto *pane=widget->findChild<TextPane *>(leftSide?"leftTextPane":"rightTextPane");
        QVERIFY(pane && pane->lineNumbers().contains(-1));
        QVERIFY(session.goToLine(1,leftSide)); QTRY_VERIFY(pane->hasFocus());
        const auto row=[&]{return pane->lineNumbers().value(pane->textCursor().blockNumber(),-1);};
        const auto col=[&]{const int start=pane->textCursor().selectionStart();
            return start-pane->document()->findBlock(start).position();};
        const auto find=[&](const QString &text,bool accept=true,bool keepInitial=false){
            return TestSupport::answerFindDialog(text,accept,[&]{
                QTest::keySequence(pane,QKeySequence::Find);
            },keepInitial,true,false,true);
        };
        const auto initial=find(raw);
        QVERIFY2(initial.ok(true),qPrintable(initial.diagnostic));
        QCOMPARE(row(),2); QCOMPARE(col(),1);
        QVERIFY(initial.wholeWordsAvailable && !initial.initialWholeWords);
        TestSupport::settleFindDialogOwner(widget.data());
        QVERIFY(QTest::qWaitForWindowActive(widget.data())); QTRY_VERIFY(pane->hasFocus());
        auto *clipboard=QApplication::clipboard();
        struct ClipboardRestore { QClipboard *cb; QString original; ~ClipboardRestore(){ cb->setText(original); } };
        const ClipboardRestore restore{clipboard,clipboard->text()};
        clipboard->setText(QStringLiteral("raw-word-copy-sentinel"));
        QTest::keySequence(pane,QKeySequence::Copy);
        QCOMPARE(clipboard->text(),raw);
        QTest::keyClick(pane,Qt::Key_F3);
        QTRY_COMPARE(row(),4); QCOMPARE(col(),2);
        QTest::keyClick(pane,Qt::Key_F3,Qt::ShiftModifier);
        QTRY_COMPARE(row(),2); QCOMPARE(col(),1);
        const auto before=pane->textCursor();
        const auto prefilled=find(QString(),false,true);
        QVERIFY2(prefilled.ok(false),qPrintable(prefilled.diagnostic));
        QVERIFY(prefilled.initialWholeWords);
        QCOMPARE(prefilled.initialText,raw);
        QCOMPARE(pane->textCursor().anchor(),before.anchor());
        QCOMPARE(pane->textCursor().position(),before.position());
        TestSupport::settleFindDialogOwner(widget.data());
        QVERIFY(QTest::qWaitForWindowActive(widget.data())); QTRY_VERIFY(pane->hasFocus());

        // Searching the literal visible marker is a different raw query,
        // although the aligned source view paints both using the same symbol.
        QVERIFY(session.goToLine(1,leftSide));
        const auto marker=find(literal);
        QVERIFY2(marker.ok(true),qPrintable(marker.diagnostic));
        QCOMPARE(row(),1); QCOMPARE(col(),0);
        TestSupport::settleFindDialogOwner(widget.data());
        QVERIFY(QTest::qWaitForWindowActive(widget.data())); QTRY_VERIFY(pane->hasFocus());
        clipboard->setText(QStringLiteral("literal-word-copy-sentinel"));
        QTest::keySequence(pane,QKeySequence::Copy);
        QCOMPARE(clipboard->text(),literal);
        QTest::keyClick(pane,Qt::Key_F3);
        QTRY_COMPARE(row(),1); QCOMPARE(col(),0);
        QVERIFY(session.statusText().contains(QStringLiteral("wrapped")));
        QVERIFY(!session.isDirty());
        QCOMPARE(readFile(lp),lb); QCOMPARE(readFile(rp),rb);
    }

    void wholeWordsDefaultKeepsSubstringNavigation()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto lp=dir.filePath("left.txt"),rp=dir.filePath("right.txt");
        const QByteArray lb("foobar\nfoo\nfoo_bar\n"),rb("foobar\nfoo\nfoo_bar\nend\n");
        writeFile(lp,lb); writeFile(rp,rb);
        TextCompareSession session(lp,rp); QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->resize(1250,700); widget->show(); widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        auto *pane=widget->findChild<TextPane *>("leftTextPane");
        QVERIFY(pane && session.goToLine(1,true)); QTRY_VERIFY(pane->hasFocus());
        const auto line=[&]{return pane->lineNumbers().value(pane->textCursor().blockNumber(),-1);};
        // No request to enable whole words: legacy and new UI both perform
        // the original substring search from the starting source line.
        const auto result=TestSupport::answerFindDialog(QStringLiteral("foo"),true,[&]{
            QTest::keySequence(pane,QKeySequence::Find);
        },false,false,true);
        QVERIFY2(result.ok(true),qPrintable(result.diagnostic));
        QVERIFY(!result.initialWholeWords);
        QCOMPARE(line(),0);
        TestSupport::settleFindDialogOwner(widget.data());
        QVERIFY(QTest::qWaitForWindowActive(widget.data())); QTRY_VERIFY(pane->hasFocus());
        QTest::keyClick(pane,Qt::Key_F3);
        QTRY_COMPARE(line(),1);
        QVERIFY(session.goToLine(1,true));
        QVERIFY(session.findText(QStringLiteral("foo"),false,false));
        QCOMPARE(line(),0);
        QVERIFY(!session.isDirty());
        QCOMPARE(readFile(lp),lb); QCOMPARE(readFile(rp),rb);
    }

    void repeatFindRetainsCaseModeAndMissPreservesSelection()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.txt"), rightPath = directory.filePath("right.txt");
        const QByteArray leftBytes("top\nNeedle one\nneedle lowercase\nNeedle two\nend\n");
        const QByteArray rightBytes("top\nneedle lower only\nanchor\nelse\nend\n");
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        TextCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        session.setReadOnly(true, true);
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->resize(1200, 700);
        widget->show();
        widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        auto *left = widget->findChild<TextPane *>("leftTextPane");
        auto *right = widget->findChild<TextPane *>("rightTextPane");
        QVERIFY(left && right);
        QVERIFY(session.goToLine(1, true));
        QTRY_VERIFY(left->hasFocus());
        QVERIFY(session.findText(QStringLiteral("Needle"), false, true));
        QCOMPARE(left->lineNumbers().value(left->textCursor().blockNumber()), 1);
        QTest::keyClick(left, Qt::Key_F3);
        QTRY_COMPARE(left->lineNumbers().value(left->textCursor().blockNumber()), 3);
        QCOMPARE(left->textCursor().selectedText(), QStringLiteral("Needle"));

        // Repeating a case-sensitive query in a read-only pane without a
        // matching case must keep both the caret and the merge selection.
        QVERIFY(session.goToLine(2, false));
        QTRY_VERIFY(right->hasFocus());
        const auto cursor = right->textCursor();
        const auto difference = session.currentDifference();
        QTest::keyClick(right, Qt::Key_F3);
        QTRY_VERIFY(session.statusText().contains(QStringLiteral("not found")));
        QCOMPARE(right->textCursor().position(), cursor.position());
        QCOMPARE(right->textCursor().anchor(), cursor.anchor());
        QCOMPARE(session.currentDifference(), difference);
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
        QVERIFY(!session.isDirty());
    }

    void repeatFindLocalShortcutsRespectDelegation()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.txt"), rightPath = directory.filePath("right.txt");
        const QByteArray leftBytes("top\nmatch first\nmatch second\nend\n");
        const QByteArray rightBytes("top\nmatch other\nelse\nend\n");
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        TextCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->show();
        widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        auto *left = widget->findChild<TextPane *>("leftTextPane");
        QVERIFY(left && session.goToLine(1, true));
        QTRY_VERIFY(left->hasFocus());
        QVERIFY(session.findText(QStringLiteral("match")));
        const auto before = left->textCursor();
        session.setUseLocalShortcuts(false);
        QTest::keyClick(left, Qt::Key_F3);
        QCOMPARE(left->textCursor().position(), before.position());
        QCOMPARE(left->textCursor().anchor(), before.anchor());
        session.setUseLocalShortcuts(true);
        QTest::keyClick(left, Qt::Key_F3);
        QTRY_COMPARE(left->lineNumbers().value(left->textCursor().blockNumber()), 2);
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
    }

    void findDistinguishesNormalAndNonbreakingSpace()
    {
        QTemporaryDir temp;
        const QString left = temp.filePath("left.txt"), right = temp.filePath("right.txt");
        const QString noBreak = QStringLiteral("A\u00a0B"), regular = QStringLiteral("A B");
        const QString start = QStringLiteral("above\n"), middle = QStringLiteral("\nanchor\n");
        const QString end = QStringLiteral("\nbelow\n");
        writeFile(left, (start + noBreak + middle + regular + end).toUtf8());
        writeFile(right, (start + regular + middle + noBreak + end).toUtf8());
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->show();
        QVERIFY(QTest::qWaitForWindowExposed(widget.data()));
        for (const bool onLeft : {true, false}) {
            auto *pane = widget->findChild<TextPane *>(onLeft ? "leftTextPane" : "rightTextPane");
            QVERIFY(pane);
            QVERIFY(session.goToLine(1, onLeft));
            QTRY_VERIFY(pane->hasFocus());
            const auto findRow = [&](const QString &value, int fromLine, bool backward) {
                if (!session.goToLine(fromLine, onLeft) || !session.findText(value, backward, true))
                    return -1;
                return pane->lineNumbers().at(pane->textCursor().blockNumber());
            };
            const int noBreakRow = onLeft ? 1 : 3;
            const int regularRow = onLeft ? 3 : 1;
            QCOMPARE(QList<int>({findRow(regular, 1, false), findRow(noBreak, 1, false),
                                 findRow(noBreak, 5, true), findRow(regular, 1, true)}),
                     QList<int>({regularRow, noBreakRow, noBreakRow, regularRow}));
            QVERIFY(session.statusText().contains(QStringLiteral("wrapped")));
            session.lastDifference();
            const int previousDifference = session.currentDifference();
            const auto cursor = pane->textCursor();
            QVERIFY(!session.findText(QStringLiteral("A\u00a0X")));
            QCOMPARE(pane->textCursor().position(), cursor.position());
            QCOMPARE(pane->textCursor().anchor(), cursor.anchor());
            QCOMPARE(session.currentDifference(), previousDifference);
        }
    }

    void findsUnicodeSourceInsteadOfDisplaySubstitutes()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("left.txt");
        const auto other = directory.filePath("right.txt");
        const auto source = QStringLiteral("A\u2028B\u2029C");
        const auto marker = QStringLiteral("a\u21b5b\u00b6c");
        writeFile(path, (QStringLiteral("top\n") + source + QStringLiteral("\nanchor\n")
                         + marker + QStringLiteral("\nend\n")).toUtf8());
        writeFile(other, (QStringLiteral("top\n") + marker + QStringLiteral("\nanchor\n")
                          + source + QStringLiteral("\nend\n")).toUtf8());
        TextCompareSession session(path, other);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->show();
        QVERIFY(QTest::qWaitForWindowExposed(widget.data()));
        const auto *pane = widget->findChild<TextPane *>(QStringLiteral("leftTextPane"));
        QVERIFY(pane);
        QVERIFY(session.goToLine(1, true));
        QTRY_VERIFY(pane->hasFocus());
        QVERIFY(session.findText(marker));
        QCOMPARE(pane->lineNumbers().at(pane->textCursor().blockNumber()), 3);
        const auto before = pane->textCursor();
        QVERIFY(!session.findText(source.toLower(), true, true));
        QCOMPARE(pane->textCursor().position(), before.position());
        QCOMPARE(pane->textCursor().anchor(), before.anchor());
        QVERIFY(session.findText(source.toLower(), true));
        QCOMPARE(pane->lineNumbers().at(pane->textCursor().blockNumber()), 1);
        QVERIFY(session.findText(marker, true));
        QCOMPARE(pane->lineNumbers().at(pane->textCursor().blockNumber()), 3);
        QVERIFY(session.statusText().contains(QStringLiteral("wrapped")));
        const auto *rightPane = widget->findChild<TextPane *>(QStringLiteral("rightTextPane"));
        QVERIFY(rightPane);
        QVERIFY(session.goToLine(1, false));
        QTRY_VERIFY(rightPane->hasFocus());
        QVERIFY(session.findText(marker));
        QCOMPARE(rightPane->lineNumbers().at(rightPane->textCursor().blockNumber()), 1);
        QVERIFY(session.findText(source));
        QCOMPARE(rightPane->lineNumbers().at(rightPane->textCursor().blockNumber()), 3);
    }

    void textPathsKeepDraftAcrossRuleChangeAndReload()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto original = directory.filePath(QStringLiteral("before.txt"));
        const auto replacement = directory.filePath(QStringLiteral("draft.txt"));
        writeFile(original, "before\n");
        writeFile(replacement, "after\n");
        TextCompareSession session({}, original);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *right = widget->findChild<QLineEdit *>(QStringLiteral("rightPath"));
        auto *compare = widget->findChild<QPushButton *>(QStringLiteral("compareFiles"));
        QVERIFY(right);
        QVERIFY(compare);
        QCOMPARE(right->text(), original);
        right->setText(replacement);
        auto options = session.comparisonOptions();
        options.ignoreCase = !options.ignoreCase;
        session.setComparisonOptions(options);
        QCOMPARE(session.rightPath(), original);
        QCOMPARE(right->text(), replacement);
        QVERIFY(session.reload());
        QCOMPARE(right->text(), replacement);
        compare->click();
        QCOMPARE(session.rightPath(), replacement);
        QCOMPARE(right->text(), replacement);
        QCOMPARE(session.rightDocument().normalizedText(), QStringLiteral("after\n"));

        // 主动确认即使仍是同一文件，也将输入框同步为已应用的规范路径。
        right->setText(directory.path() + QStringLiteral("/./draft.txt"));
        compare->click();
        QCOMPARE(session.rightPath(), replacement);
        QCOMPARE(right->text(), replacement);
    }

    void ruleRefreshKeepsSelectionWhenAlignedSourceIsUnchanged()
    {
        TextCompareSession session;
        QVERIFY(session.open());
        QVERIFY(session.setText(true, QStringLiteral("L1\nanchor one\nL2\nanchor two\nL3\n")));
        QVERIFY(session.setText(false, QStringLiteral("R1\nanchor one\nR2\nanchor two\nR3\n")));
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *left = widget->findChild<TextPane *>(QStringLiteral("leftTextPane"));
        QVERIFY(left);
        QCOMPARE(session.differenceCount(), 3);
        session.firstDifference();
        QVERIFY(session.goToLine(4, true));
        QVERIFY(session.findText(QStringLiteral("anchor two")));
        QCOMPARE(left->textCursor().selectedText(), QStringLiteral("anchor two"));
        const int oldAnchor = left->textCursor().anchor();
        const int oldPosition = left->textCursor().position();
        const auto oldNumbers = left->lineNumbers();
        const int oldDifference = session.currentDifference();
        auto options = session.comparisonOptions();
        options.ignoreCase = !options.ignoreCase;
        session.setComparisonOptions(options);
        QCOMPARE(left->lineNumbers(), oldNumbers);
        QCOMPARE(left->textCursor().anchor(), oldAnchor);
        QCOMPARE(left->textCursor().position(), oldPosition);
        QCOMPARE(left->textCursor().selectedText(), QStringLiteral("anchor two"));
        QCOMPARE(session.currentDifference(), oldDifference);
    }

    void nativeVerticalTrackScrollMirrorsAlignedRows_data()
    {
        QTest::addColumn<bool>("leftFirst");
        QTest::addColumn<bool>("horizontalLinked");
        QTest::newRow("left-horizontal-independent") << true << false;
        QTest::newRow("right-horizontal-independent") << false << false;
        QTest::newRow("left-horizontal-linked") << true << true;
        QTest::newRow("right-horizontal-linked") << false << true;
    }

    void nativeVerticalTrackScrollMirrorsAlignedRows()
    {
        QFETCH(bool, leftFirst);
        QFETCH(bool, horizontalLinked);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto lp = directory.filePath("left.txt"), rp = directory.filePath("right.txt");
        const QString prefix = QStringLiteral("\t A\u00a0B\u2028C ");
        const QString tail(220, QLatin1Char('x'));
        QStringList leftRows, rightRows;
        for (int i = 0; i < 128; ++i) {
            const QString line = prefix + QString::number(i).rightJustified(3, QLatin1Char('0')) + tail;
            leftRows.append(line);
            rightRows.append(i == 18 || i == 76 ? line + QStringLiteral(" changed") : line);
            if (i == 52) leftRows.append(QStringLiteral("left only ") + tail);
            if (i == 94) rightRows.append(QStringLiteral("right only ") + tail);
        }
        const QByteArray lb = (leftRows.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8();
        const QByteArray rb = (rightRows.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8();
        writeFile(lp, lb);
        writeFile(rp, rb);
        TextCompareSession session(lp, rp);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->resize(1280, 680);
        widget->show();
        widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        auto *left = widget->findChild<TextPane *>("leftTextPane");
        auto *right = widget->findChild<TextPane *>("rightTextPane");
        auto *link = widget->findChild<QCheckBox *>("syncHorizontalScroll");
        QVERIFY(left && right && link && link->isVisible());
        QVERIFY(!link->isChecked());
        const auto leftNumbers = left->lineNumbers(), rightNumbers = right->lineNumbers();
        QCOMPARE(leftNumbers.size(), rightNumbers.size());
        QVERIFY(leftNumbers.contains(-1) && rightNumbers.contains(-1));
        QVERIFY(session.differenceCount() >= 3);
        session.firstDifference();
        // Retain a genuine original selection inside an aligned unchanged row.
        // Scrollbar movement is navigation of the viewport, not of the cursor.
        for (auto *pane : {left, right}) {
            const int row = pane->lineNumbers().indexOf(35);
            QVERIFY(row >= 0);
            QTextCursor cursor(pane->document()->findBlockByNumber(row));
            const int start = cursor.position();
            cursor.setPosition(start + prefix.size());
            cursor.setPosition(start, QTextCursor::KeepAnchor);
            pane->setTextCursor(cursor);
        }
        TextPane *sourcePane = leftFirst ? left : right;
        TextPane *peerPane = leftFirst ? right : left;
        sourcePane->setFocus();
        QTRY_VERIFY(sourcePane->hasFocus());
        auto *sv = sourcePane->verticalScrollBar(), *pv = peerPane->verticalScrollBar();
        auto *lh = left->horizontalScrollBar(), *rh = right->horizontalScrollBar();
        QVERIFY(sv->maximum() > 40 && pv->maximum() > 40);
        QVERIFY(lh->maximum() > 300 && rh->maximum() > 300);
        lh->setValue(80);
        rh->setValue(170);
        if (horizontalLinked) {
            const int authoritative = leftFirst ? lh->value() : rh->value();
            QTest::mouseClick(link, Qt::LeftButton);
            QTRY_VERIFY(link->isChecked());
            QCOMPARE(lh->value(), authoritative);
            QCOMPARE(rh->value(), authoritative);
        }
        const int leftHorizontal = lh->value(), rightHorizontal = rh->value();
        QCOMPARE(link->isChecked(), horizontalLinked);
        if (!horizontalLinked) QVERIFY(leftHorizontal != rightHorizontal);

        // Keep the existing programmatic/signal-driven synchronization as its
        // own positive control. These calls establish the fixture's starting
        // offset; the defect below is triggered by real native input instead.
        sv->setValue(12);
        QCOMPARE(sv->value(), 12);
        QCOMPARE(pv->value(), 12);
        pv->setValue(13);
        QCOMPARE(pv->value(), 13);
        QCOMPARE(sv->value(), 13);
        sv->setValue(12);
        QCOMPARE(pv->value(), 12);
        const auto leftCursor = left->textCursor(), rightCursor = right->textCursor();
        const auto leftRaw = left->document()->toRawText(), rightRaw = right->document()->toRawText();
        const int difference = session.currentDifference(), count = session.differenceCount();
        const quint64 revision = session.dirtyRevision();
        QSignalSpy comparisons(&session, &TextCompareSession::comparisonChanged);
        QSignalSpy navigation(&session, &TextCompareSession::currentDifferenceChanged);
        QSignalSpy sourceActions(sv, &QScrollBar::actionTriggered);
        QSignalSpy sourceValues(sv, &QScrollBar::valueChanged);
        QSignalSpy peerValues(pv, &QScrollBar::valueChanged);

        const int sourceBefore = sv->value(), peerBefore = pv->value();
        QVERIFY(mouseScrollStep(sv, true));
        QVERIFY(sv->value() > sourceBefore);
        QVERIFY(!sourceActions.isEmpty());
        qInfo() << "native vertical source/peer"
                << sourceBefore << "->" << sv->value() << "max" << sv->maximum()
                << peerBefore << "->" << pv->value() << "max" << pv->maximum()
                << "native action/value signals" << sourceActions.count() << sourceValues.count() << peerValues.count();
        // Qt may move QPlainTextEdit's vertical scrollbar inside its native
        // page-action handler without a public valueChanged signal. Regardless
        // of which signal is emitted, the visible aligned peer must follow.
        QCOMPARE(pv->value(), qBound(pv->minimum(), sv->value(), pv->maximum()));
        if (sv->value() == pv->value())
            QCOMPARE(sourcePane->cursorForPosition(QPoint(1, 1)).blockNumber(),
                     peerPane->cursorForPosition(QPoint(1, 1)).blockNumber());

        // The other pane is now the real input source, not a mirror callback.
        const int reverseBefore = pv->value();
        QSignalSpy reverseActions(pv, &QScrollBar::actionTriggered);
        QVERIFY(mouseScrollStep(pv, false));
        QVERIFY(pv->value() < reverseBefore);
        QVERIFY(!reverseActions.isEmpty());
        QCOMPARE(sv->value(), qBound(sv->minimum(), pv->value(), sv->maximum()));

        // Native track/line clicks also reach the actual scrollbar end points.
        // The peer is clamped to its own legal range; never truncate the source.
        QVERIFY(mouseScrollToEdge(sv, true));
        QCOMPARE(sv->value(), sv->maximum());
        QCOMPARE(pv->value(), qBound(pv->minimum(), sv->value(), pv->maximum()));
        QVERIFY(mouseScrollToEdge(pv, false));
        QCOMPARE(pv->value(), pv->minimum());
        QCOMPARE(sv->value(), qBound(sv->minimum(), pv->value(), sv->maximum()));

        QCOMPARE(left->textCursor().position(), leftCursor.position());
        QCOMPARE(left->textCursor().anchor(), leftCursor.anchor());
        QCOMPARE(right->textCursor().position(), rightCursor.position());
        QCOMPARE(right->textCursor().anchor(), rightCursor.anchor());
        QCOMPARE(left->lineNumbers(), leftNumbers);
        QCOMPARE(right->lineNumbers(), rightNumbers);
        QCOMPARE(left->document()->toRawText(), leftRaw);
        QCOMPARE(right->document()->toRawText(), rightRaw);
        QCOMPARE(lh->value(), leftHorizontal);
        QCOMPARE(rh->value(), rightHorizontal);
        QCOMPARE(link->isChecked(), horizontalLinked);
        QCOMPARE(session.currentDifference(), difference);
        QCOMPARE(session.differenceCount(), count);
        QCOMPARE(session.dirtyRevision(), revision);
        QCOMPARE(comparisons.count(), 0);
        QCOMPARE(navigation.count(), 0);
        QVERIFY(!session.isDirty());

        sourcePane->setFocus();
        QTRY_VERIFY(sourcePane->hasFocus());
        auto *clipboard = QApplication::clipboard();
        const QString oldClipboard = clipboard->text();
        clipboard->setText(QStringLiteral("vertical-copy-sentinel"));
        QTest::keySequence(sourcePane, QKeySequence::Copy);
        const QString copied = clipboard->text();
        clipboard->setText(oldClipboard);
        QCOMPARE(copied, prefix);
        QCOMPARE(session.leftDocument().bytes(), lb);
        QCOMPARE(session.rightDocument().bytes(), rb);
        QCOMPARE(readFile(lp), lb);
        QCOMPARE(readFile(rp), rb);
    }

    void horizontalScrollLinkUsesActivePaneAndRealScrollbars_data()
    {
        QTest::addColumn<bool>("leftActive");
        QTest::newRow("left-active") << true;
        QTest::newRow("right-active") << false;
    }

    void horizontalScrollLinkUsesActivePaneAndRealScrollbars()
    {
        QFETCH(bool, leftActive);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto lp = directory.filePath("left.txt"), rp = directory.filePath("right.txt");
        const QString prefix = QStringLiteral("\t A\u00a0B\u2028C ");
        QStringList leftRows, rightRows;
        for (int i = 0; i < 80; ++i) {
            const QString row = prefix + QString::number(i) + QString(220, QLatin1Char('x'));
            leftRows.append(row);
            rightRows.append(i == 35 ? row + QStringLiteral(" changed") : row);
        }
        const QByteArray lb = (leftRows.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8();
        const QByteArray rb = (rightRows.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8();
        writeFile(lp, lb); writeFile(rp, rb);
        TextCompareSession session(lp, rp);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->resize(1280, 680);
        widget->show(); widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        auto *left = widget->findChild<TextPane *>("leftTextPane");
        auto *right = widget->findChild<TextPane *>("rightTextPane");
        auto *link = widget->findChild<QCheckBox *>("syncHorizontalScroll");
        QVERIFY(left && right);
        QScrollBar *lh = left->horizontalScrollBar(), *rh = right->horizontalScrollBar();
        QScrollBar *lv = left->verticalScrollBar(), *rv = right->verticalScrollBar();
        QVERIFY(lh->maximum() > 300 && rh->maximum() > 300);
        QVERIFY(lv->maximum() > 10 && rv->maximum() > 10);
        for (auto *pane : {left, right}) {
            const auto row = pane->lineNumbers().indexOf(35);
            QVERIFY(row >= 0);
            QTextCursor selected(pane->document()->findBlockByNumber(row));
            const int start = selected.position();
            selected.setPosition(start + prefix.size());
            selected.setPosition(start, QTextCursor::KeepAnchor);
            pane->setTextCursor(selected);
        }
        const auto lc = left->textCursor(), rc = right->textCursor();
        const auto lr = left->document()->toRawText(), rr = right->document()->toRawText();
        const auto count = session.differenceCount(), current = session.currentDifference();
        QCOMPARE(count, 1);
        const quint64 revision = session.dirtyRevision();
        QSignalSpy comparisons(&session, &TextCompareSession::comparisonChanged);
        lh->setValue(70); rh->setValue(160);
        lv->setValue(12);
        QCOMPARE(lv->value(), rv->value());

        const int peerIndependent = rh->value(), beforeLeft = lh->value();
        // Real scrollbar track/line click: preserve the original independent
        // behavior until the user explicitly links the panes.
        QVERIFY(mouseScrollStep(lh, true));
        QTRY_VERIFY(lh->value() > beforeLeft);
        QCOMPARE(rh->value(), peerIndependent);
        QVERIFY2(link && link->isVisible(), "No discoverable horizontal scroll link control");
        QVERIFY(!link->isChecked());

        auto *active = leftActive ? left : right;
        auto *activeH = leftActive ? lh : rh;
        auto *peerH = leftActive ? rh : lh;
        active->setFocus();
        QTRY_VERIFY(active->hasFocus());
        // Focus can expose the caret; capture actual legal offsets immediately
        // before the checkbox action rather than assuming fixed pixel positions.
        lh->setValue(70); rh->setValue(160);
        const int authoritative = activeH->value();
        QVERIFY(activeH->value() != peerH->value());
        QTest::mouseClick(link, Qt::LeftButton);
        QTRY_VERIFY(link->isChecked());
        QCOMPARE(activeH->value(), authoritative);
        QTRY_COMPARE(peerH->value(), authoritative);

        const int previous = lh->value();
        QVERIFY(mouseScrollStep(lh, true));
        QTRY_VERIFY(lh->value() > previous);
        QTRY_COMPARE(rh->value(), lh->value());
        const int reverse = rh->value();
        QVERIFY(mouseScrollStep(rh, false));
        QTRY_VERIFY(rh->value() < reverse);
        QTRY_COMPARE(lh->value(), rh->value());

        // Vertical linkage is intentionally independent of this option.
        // A native page action can move QPlainTextEdit without valueChanged;
        // the peer must still follow via the native scrollbar action.
        const int oldVertical = lv->value();
        QSignalSpy leftVerticalActions(lv, &QScrollBar::actionTriggered);
        QSignalSpy leftVerticalValues(lv, &QScrollBar::valueChanged);
        QVERIFY(mouseScrollStep(lv, true));
        QTRY_VERIFY(lv->value() > oldVertical);
        QVERIFY(leftVerticalActions.count() > 0);
        QCOMPARE(rv->value(), qBound(rv->minimum(), lv->value(), rv->maximum()));
        qInfo() << "native vertical track behavior while linked horizontally"
                << lv->value() << rv->value() << "value signals" << leftVerticalValues.count();
        // Explicitly exercise the existing valueChanged synchronization route too.
        const int leftSignalValue = lv->value() - 1;
        QVERIFY(leftSignalValue >= lv->minimum() && leftSignalValue != rv->value());
        leftVerticalValues.clear();
        lv->setValue(leftSignalValue);
        QCOMPARE(lv->value(), leftSignalValue);
        QVERIFY(!leftVerticalValues.isEmpty());
        QCOMPARE(rv->value(), leftSignalValue);
        const int oldHorizontal = lh->value();
        QTest::mouseClick(link, Qt::LeftButton);
        QTRY_VERIFY(!link->isChecked());
        QCOMPARE(lh->value(), oldHorizontal);
        QCOMPARE(rh->value(), oldHorizontal);
        QVERIFY(mouseScrollStep(rh, true));
        QTRY_VERIFY(rh->value() > oldHorizontal);
        QCOMPARE(lh->value(), oldHorizontal);
        const int oldRightVertical = rv->value();
        QSignalSpy rightVerticalActions(rv, &QScrollBar::actionTriggered);
        QSignalSpy rightVerticalValues(rv, &QScrollBar::valueChanged);
        QVERIFY(mouseScrollStep(rv, false));
        QTRY_VERIFY(rv->value() < oldRightVertical);
        QVERIFY(rightVerticalActions.count() > 0);
        QCOMPARE(lv->value(), qBound(lv->minimum(), rv->value(), lv->maximum()));
        qInfo() << "native vertical track behavior while unlinked horizontally"
                << rv->value() << lv->value() << "value signals" << rightVerticalValues.count();
        const int rightSignalValue = rv->value() + 1;
        QVERIFY(rightSignalValue <= rv->maximum() && rightSignalValue != lv->value());
        rightVerticalValues.clear();
        rv->setValue(rightSignalValue);
        QCOMPARE(rv->value(), rightSignalValue);
        QVERIFY(!rightVerticalValues.isEmpty());
        QCOMPARE(lv->value(), rightSignalValue);

        QCOMPARE(left->textCursor().position(), lc.position());
        QCOMPARE(left->textCursor().anchor(), lc.anchor());
        QCOMPARE(right->textCursor().position(), rc.position());
        QCOMPARE(right->textCursor().anchor(), rc.anchor());
        QCOMPARE(left->document()->toRawText(), lr);
        QCOMPARE(right->document()->toRawText(), rr);
        QCOMPARE(session.currentDifference(), current);
        QCOMPARE(session.differenceCount(), count);
        QCOMPARE(session.dirtyRevision(), revision);
        QCOMPARE(comparisons.count(), 0);
        QVERIFY(!session.isDirty());

        active->setFocus();
        QTRY_VERIFY(active->hasFocus());
        auto *clipboard = QApplication::clipboard();
        const QString oldClipboard = clipboard->text();
        clipboard->setText(QStringLiteral("link-copy-sentinel"));
        QTest::keySequence(active, QKeySequence::Copy);
        const QString copied = clipboard->text();
        clipboard->setText(oldClipboard);
        QCOMPARE(copied, prefix);
        QCOMPARE(session.leftDocument().bytes(), lb);
        QCOMPARE(session.rightDocument().bytes(), rb);
        QCOMPARE(readFile(lp), lb);
        QCOMPARE(readFile(rp), rb);
    }

    void horizontalScrollLinkClampsWithoutFeedback_data()
    {
        QTest::addColumn<bool>("longLeft");
        QTest::addColumn<bool>("noPeerRange");
        QTest::newRow("left-longer") << true << false;
        QTest::newRow("right-longer") << false << false;
        QTest::newRow("short-peer-no-range") << true << true;
    }

    void horizontalScrollLinkClampsWithoutFeedback()
    {
        QFETCH(bool, longLeft);
        QFETCH(bool, noPeerRange);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto lp = directory.filePath("left.txt"), rp = directory.filePath("right.txt");
        const QByteArray longer = QByteArray("anchor\n") + QByteArray(650, 'x') + "\ntail\n";
        const QByteArray shorter = QByteArray("anchor\n") + QByteArray(noPeerRange ? 5 : 230, 'x') + "\ntail\n";
        const QByteArray lb = longLeft ? longer : shorter;
        const QByteArray rb = longLeft ? shorter : longer;
        writeFile(lp, lb); writeFile(rp, rb);
        TextCompareSession session(lp, rp);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->resize(1280, 680);
        widget->show(); widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        auto *longPane = widget->findChild<TextPane *>(longLeft ? "leftTextPane" : "rightTextPane");
        auto *shortPane = widget->findChild<TextPane *>(longLeft ? "rightTextPane" : "leftTextPane");
        auto *link = widget->findChild<QCheckBox *>("syncHorizontalScroll");
        QVERIFY(longPane && shortPane);
        auto *source = longPane->horizontalScrollBar(), *peer = shortPane->horizontalScrollBar();
        QVERIFY(source->maximum() > peer->maximum() + 100);
        if (noPeerRange) QCOMPARE(peer->maximum(), 0);
        else QVERIFY(peer->maximum() > 10);
        longPane->setFocus();
        QTRY_VERIFY(longPane->hasFocus());
        // Start beyond the shorter pane's range but with actual track room
        // remaining for a genuine scrollbar gesture toward the maximum.
        const int room = qMax(40, qMin(source->pageStep(),
                                       (source->maximum() - peer->maximum()) / 2));
        source->setValue(source->maximum() - room);
        QVERIFY(source->value() > peer->maximum());
        peer->setValue(0);
        const int expected = source->value();
        QVERIFY2(link && link->isVisible(), "No discoverable horizontal scroll link control");
        QTest::mouseClick(link, Qt::LeftButton);
        QTRY_VERIFY(link->isChecked());
        QCOMPARE(source->value(), expected);
        QTRY_COMPARE(peer->value(), peer->maximum());

        // When the short scrollbar clamps, it must not feed its reduced value
        // back into the source pane; repeat real user scrolling in both directions.
        QVERIFY(mouseScrollToEdge(source, true));
        QTRY_COMPARE(source->value(), source->maximum());
        QCOMPARE(peer->value(), peer->maximum());
        const int max = source->value();
        QVERIFY(mouseScrollStep(source, false));
        QTRY_VERIFY(source->value() < max);
        QVERIFY(source->value() > peer->maximum());
        QCOMPARE(peer->value(), peer->maximum());
        if (!noPeerRange) {
            QVERIFY(mouseScrollToEdge(peer, false));
            QTRY_COMPARE(peer->value(), 0);
            QTRY_COMPARE(source->value(), 0);
            QVERIFY(mouseScrollToEdge(source, true));
            QTRY_COMPARE(source->value(), source->maximum());
            QCOMPARE(peer->value(), peer->maximum());
        }
        const int retained = source->value();
        const int peerRetained = peer->value();
        QTest::mouseClick(link, Qt::LeftButton);
        QTRY_VERIFY(!link->isChecked());
        QCOMPARE(source->value(), retained);
        QCOMPARE(peer->value(), peerRetained);
        QVERIFY(mouseScrollToEdge(source, false));
        QTRY_COMPARE(source->value(), 0);
        QCOMPARE(peer->value(), peerRetained);
        QVERIFY(!session.isDirty());
        QCOMPARE(session.leftDocument().bytes(), lb);
        QCOMPARE(session.rightDocument().bytes(), rb);
        QCOMPARE(readFile(lp), lb);
        QCOMPARE(readFile(rp), rb);
    }

    void horizontalScrollLinkSurvivesDisplayAndRecompare()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto lp = directory.filePath("left.txt"), rp = directory.filePath("right.txt");
        const QByteArray lb = QByteArray("\t title ") + QByteArray(650, 'x') + "\nanchor\n";
        const QByteArray rb = QByteArray("\t title ") + QByteArray(180, 'x') + "\nanchor\n";
        writeFile(lp, lb); writeFile(rp, rb);
        TextCompareSession session(lp, rp);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->resize(1280, 680);
        widget->show(); widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        auto *left = widget->findChild<TextPane *>("leftTextPane");
        auto *right = widget->findChild<TextPane *>("rightTextPane");
        auto *link = widget->findChild<QCheckBox *>("syncHorizontalScroll");
        auto *whitespace = widget->findChild<QCheckBox *>("showWhitespace");
        auto *ignoreCase = widget->findChild<QCheckBox *>("ignoreCase");
        QVERIFY(left && right && whitespace && ignoreCase);
        auto *lh = left->horizontalScrollBar(), *rh = right->horizontalScrollBar();
        QVERIFY(lh->maximum() > rh->maximum() + 100 && rh->maximum() > 0);
        left->setFocus();
        QTRY_VERIFY(left->hasFocus());
        QTextCursor selected(left->document()->firstBlock());
        selected.setPosition(selected.position() + 6, QTextCursor::KeepAnchor);
        left->setTextCursor(selected);
        const auto cursor = left->textCursor();
        const int current = session.currentDifference(), count = session.differenceCount();
        const quint64 revision = session.dirtyRevision();
        lh->setValue(lh->maximum() - 30);
        rh->setValue(0);
        const int wanted = lh->value();
        QVERIFY2(link && link->isVisible(), "No discoverable horizontal scroll link control");
        QTest::mouseClick(link, Qt::LeftButton);
        QTRY_VERIFY(link->isChecked());
        QCOMPARE(lh->value(), wanted);
        QCOMPARE(rh->value(), rh->maximum());

        QSignalSpy comparisons(&session, &TextCompareSession::comparisonChanged);
        for (bool enabled : {true, false}) {
            QTest::mouseClick(whitespace, Qt::LeftButton);
            QTRY_COMPARE(whitespace->isChecked(), enabled);
            QCOMPARE(lh->value(), qMin(wanted, lh->maximum()));
            QCOMPARE(rh->value(), rh->maximum());
            QCOMPARE(left->textCursor().position(), cursor.position());
            QCOMPARE(left->textCursor().anchor(), cursor.anchor());
            QCOMPARE(session.currentDifference(), current);
            QCOMPARE(session.differenceCount(), count);
            QCOMPARE(session.dirtyRevision(), revision);
            QCOMPARE(comparisons.count(), 0);
        }
        QTest::mouseClick(ignoreCase, Qt::LeftButton);
        QTRY_VERIFY(ignoreCase->isChecked());
        QCOMPARE(comparisons.count(), 1);
        QCOMPARE(lh->value(), qMin(wanted, lh->maximum()));
        QCOMPARE(rh->value(), rh->maximum());
        QCOMPARE(left->textCursor().position(), cursor.position());
        QCOMPARE(left->textCursor().anchor(), cursor.anchor());
        QCOMPARE(session.currentDifference(), current);
        QCOMPARE(session.differenceCount(), count);
        QVERIFY(session.reload());
        QCoreApplication::processEvents();
        QVERIFY(link->isChecked());
        QCOMPARE(lh->value(), qMin(wanted, lh->maximum()));
        QCOMPARE(rh->value(), rh->maximum());
        const int before = lh->value();
        QVERIFY(mouseScrollToEdge(lh, false));
        QTRY_COMPARE(lh->value(), 0);
        QVERIFY(before > 0);
        QTRY_COMPARE(rh->value(), 0);
        QVERIFY(!session.isDirty());
        QCOMPARE(readFile(lp), lb); QCOMPARE(readFile(rp), rb);

        TextCompareSession another(lp, rp);
        QVERIFY(another.open());
        QScopedPointer<QWidget> second(another.createWidget());
        auto *otherLink = second->findChild<QCheckBox *>("syncHorizontalScroll");
        QVERIFY(otherLink && !otherLink->isChecked());
        QVERIFY(link->isChecked()); // tab/view-local, not global settings
    }

    void readOnlyKeyboardCaretChoosesDifference_data()
    {
        QTest::addColumn<bool>("leftSide");
        QTest::newRow("left") << true;
        QTest::newRow("right") << false;
    }

    void readOnlyKeyboardCaretChoosesDifference()
    {
        QFETCH(bool, leftSide);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath(QStringLiteral("left.txt"));
        const auto rightPath = directory.filePath(QStringLiteral("right.txt"));
        const QByteArray leftBytes("config alpha=1\nanchor one\nconfig beta=2\nanchor two\nconfig gamma=3\n");
        const QByteArray rightBytes("config alpha=7\nanchor one\nconfig beta=8\nanchor two\nconfig gamma=9\n");
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        TextCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->resize(1100, 550);
        widget->show();
        widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        auto *pane = widget->findChild<TextPane *>(leftSide ? "leftTextPane" : "rightTextPane");
        auto *other = widget->findChild<TextPane *>(leftSide ? "rightTextPane" : "leftTextPane");
        auto *copy = widget->findChild<QPushButton *>(leftSide ? "copyToRight" : "copyToLeft");
        QVERIFY(pane && other && copy);
        QCOMPARE(session.differenceCount(), 3);
        QCOMPARE(pane->lineNumbers(), QVector<int>({0, 1, 2, 3, 4}));
        QCOMPARE(other->lineNumbers(), pane->lineNumbers());
        QVERIFY(pane->isReadOnly());
        session.firstDifference();
        QVERIFY(session.goToLine(1, leftSide));
        QTRY_VERIFY(pane->hasFocus());
        QCOMPARE(pane->textCursor().blockNumber(), 0);
        QCOMPARE(session.currentDifference(), 0);
        const int otherPosition = other->textCursor().position();

        // Use native focused keyboard navigation, not setTextCursor/goToLine to
        // synthesize the expected new destination. An unchanged row is a navigation
        // anchor without replacing the currently selected copy target.
        QTest::keyClick(pane, Qt::Key_Down);
        QTRY_COMPARE(pane->textCursor().blockNumber(), 1);
        QCOMPARE(session.currentDifference(), 0);
        QTest::keyClick(pane, Qt::Key_Down);
        QTRY_COMPARE(pane->textCursor().blockNumber(), 2);
        QCOMPARE(session.currentDifference(), 1);
        QCOMPARE(other->textCursor().position(), otherPosition);

        QTest::keyClick(pane, Qt::Key_Up);
        QTRY_COMPARE(pane->textCursor().blockNumber(), 1);
        QCOMPARE(session.currentDifference(), 1);
        // From the unchanged line immediately before the second difference, F8
        // must select the second (not third) run despite the retained target.
        QTest::keyClick(pane, Qt::Key_F8);
        QTRY_COMPARE(session.currentDifference(), 1);
        QCOMPARE(pane->textCursor().blockNumber(), 2);
        QTest::keyClick(pane, Qt::Key_Up);
        QTRY_COMPARE(pane->textCursor().blockNumber(), 1);
        QTest::keyClick(pane, Qt::Key_F7);
        QTRY_COMPARE(session.currentDifference(), 0);
        QCOMPARE(pane->textCursor().blockNumber(), 0);
        QTest::keyClick(pane, Qt::Key_Down);
        QTest::keyClick(pane, Qt::Key_Down);
        QTRY_COMPARE(session.currentDifference(), 1);

        QCOMPARE(session.leftDocument().bytes(), leftBytes);
        QCOMPARE(session.rightDocument().bytes(), rightBytes);
        QVERIFY(!session.isDirty());
        QVERIFY(copy->isEnabled());
        QTest::mouseClick(copy, Qt::LeftButton);
        const QByteArray copiedLeft("config alpha=1\nanchor one\nconfig beta=8\nanchor two\nconfig gamma=3\n");
        const QByteArray copiedRight("config alpha=7\nanchor one\nconfig beta=2\nanchor two\nconfig gamma=9\n");
        QCOMPARE(session.leftDocument().bytes(), leftSide ? leftBytes : copiedLeft);
        QCOMPARE(session.rightDocument().bytes(), leftSide ? copiedRight : rightBytes);
        QVERIFY(session.isDirty());
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
        session.undo();
        QCOMPARE(session.leftDocument().bytes(), leftBytes);
        QCOMPARE(session.rightDocument().bytes(), rightBytes);
        QVERIFY(!session.isDirty());
    }

    void readOnlyKeyboardSelectionCopiesRawSource_data()
    {
        QTest::addColumn<bool>("leftSide");
        QTest::addColumn<bool>("acrossGap");
        QTest::newRow("left-line") << true << false;
        QTest::newRow("right-line") << false << false;
        QTest::newRow("left-gap-and-blank") << true << true;
        QTest::newRow("right-gap-and-blank") << false << true;
    }

    void readOnlyKeyboardSelectionCopiesRawSource()
    {
        QFETCH(bool, leftSide);
        QFETCH(bool, acrossGap);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath(QStringLiteral("left.txt"));
        const auto rightPath = directory.filePath(QStringLiteral("right.txt"));
        const QString raw = QStringLiteral("a\u00a0b\u2028c\u2029d");
        const QByteArray fewer = (raw + QStringLiteral("\n\nomega\n")).toUtf8();
        const QByteArray more = (raw + QStringLiteral("\nINSERT\n\nomega\n")).toUtf8();
        const QByteArray leftBytes = leftSide ? fewer : more;
        const QByteArray rightBytes = leftSide ? more : fewer;
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        TextCompareSession session(leftPath, rightPath);
        // A file-side read-only policy must still permit caret navigation and
        // copying of the original content from either source pane.
        session.setReadOnly(true, true);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->resize(1100, 550);
        widget->show();
        widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        auto *pane = widget->findChild<TextPane *>(leftSide ? "leftTextPane" : "rightTextPane");
        QVERIFY(pane);
        QVERIFY(pane->isReadOnly());
        QCOMPARE(pane->lineNumbers(), QVector<int>({0, -1, 1, 2}));
        QCOMPARE(pane->document()->firstBlock().text(), QStringLiteral("a\u00a0b\u21b5c\u00b6d"));
        QVERIFY(session.goToLine(1, leftSide));
        QTRY_VERIFY(pane->hasFocus());
        QCOMPARE(pane->textCursor().position(), 0);
        if (acrossGap) {
            // First visual line → alignment placeholder → real blank → next
            // source line. Keyboard selection traverses the real aligned view;
            // copied plain text omits only the synthetic placeholder.
            for (int i = 0; i < 3; ++i)
                QTest::keyClick(pane, Qt::Key_Down, Qt::ShiftModifier);
            QTRY_COMPARE(pane->textCursor().blockNumber(), 3);
            QCOMPARE(pane->textCursor().positionInBlock(), 0);
        } else {
            // Select to line end with the native platform shortcut (Shift+End on
            // Windows/Linux; corresponding standard shortcut on macOS).
            const auto bindings = QKeySequence::keyBindings(QKeySequence::SelectEndOfLine);
            QVERIFY(!bindings.isEmpty());
            QTest::keySequence(pane, bindings.first());
            QTRY_COMPARE(pane->textCursor().positionInBlock(), raw.size());
        }
        QVERIFY(pane->textCursor().hasSelection());
        QCOMPARE(pane->textCursor().anchor(), 0);
        auto *clipboard = QApplication::clipboard();
        const QString previous = clipboard->text();
        clipboard->setText(QStringLiteral("keyboard-copy-sentinel"));
        QTest::keySequence(pane, QKeySequence::Copy);
        const QString actual = clipboard->text();
        clipboard->setText(previous);
        QCOMPARE(actual, acrossGap ? raw + QStringLiteral("\n\n") : raw);
        QVERIFY(!session.isDirty());
        QCOMPARE(session.leftDocument().bytes(), leftBytes);
        QCOMPARE(session.rightDocument().bytes(), rightBytes);
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
    }

    void readOnlyKeyboardLineEndsAndCannotEdit_data()
    {
        QTest::addColumn<bool>("leftSide");
        QTest::newRow("left-writable-file-readonly-pane") << true;
        QTest::newRow("right-writable-file-readonly-pane") << false;
    }

    void readOnlyKeyboardLineEndsAndCannotEdit()
    {
        QFETCH(bool, leftSide);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath(QStringLiteral("left.txt"));
        const auto rightPath = directory.filePath(QStringLiteral("right.txt"));
        const QByteArray bytes("first line\nmiddle line\nlast line\n");
        writeFile(leftPath, bytes);
        writeFile(rightPath, bytes);
        TextCompareSession session(leftPath, rightPath);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->resize(1100, 550);
        widget->show();
        widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        auto *pane = widget->findChild<TextPane *>(leftSide ? "leftTextPane" : "rightTextPane");
        QVERIFY(pane);
        QVERIFY(pane->isReadOnly());
        QVERIFY(!session.isSideReadOnly(leftSide));
        QVERIFY(session.goToLine(2, leftSide));
        QTRY_VERIFY(pane->hasFocus());
        const auto end = QKeySequence::keyBindings(QKeySequence::MoveToEndOfLine);
        const auto home = QKeySequence::keyBindings(QKeySequence::MoveToStartOfLine);
        QVERIFY(!end.isEmpty() && !home.isEmpty());
        QTest::keySequence(pane, end.first());
        QTRY_COMPARE(pane->textCursor().positionInBlock(), int(QStringLiteral("middle line").size()));
        QCOMPARE(pane->textCursor().blockNumber(), 1);
        QTest::keySequence(pane, home.first());
        QTRY_COMPARE(pane->textCursor().positionInBlock(), 0);
        QCOMPARE(pane->textCursor().blockNumber(), 1);
        QTest::keyClick(pane, Qt::Key_Right, Qt::ShiftModifier);
        QTest::keyClick(pane, Qt::Key_Right, Qt::ShiftModifier);
        QTRY_COMPARE(pane->textCursor().selectedText(), QStringLiteral("mi"));

        const QString displayed = pane->toPlainText();
        QTest::keyClicks(pane, "unexpected typing");
        QTest::keyClick(pane, Qt::Key_Backspace);
        QTest::keyClick(pane, Qt::Key_Delete);
        QCOMPARE(pane->toPlainText(), displayed);
        QVERIFY(pane->isReadOnly());
        QVERIFY(!pane->textInteractionFlags().testFlag(Qt::TextEditable));
        QVERIFY(pane->textInteractionFlags().testFlag(Qt::TextSelectableByMouse));
        QVERIFY(!session.isDirty());
        QVERIFY(!session.canUndo());
        QCOMPARE(session.leftDocument().bytes(), bytes);
        QCOMPARE(session.rightDocument().bytes(), bytes);
        QCOMPARE(readFile(leftPath), bytes);
        QCOMPARE(readFile(rightPath), bytes);
    }

    void nextAndPreviousUseCursorOnUnchangedLine()
    {
        TextCompareSession session;
        QVERIFY(session.open());
        QVERIFY(session.setText(true, QStringLiteral("L1\nanchor one\nL2\nanchor two\nL3\n")));
        QVERIFY(session.setText(false, QStringLiteral("R1\nanchor one\nR2\nanchor two\nR3\n")));
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *next = widget->findChild<QPushButton *>(QStringLiteral("nextDifference"));
        auto *previous = widget->findChild<QPushButton *>(QStringLiteral("previousDifference"));
        QVERIFY(next);
        QVERIFY(previous);
        QCOMPARE(session.differenceCount(), 3);
        session.firstDifference();
        QVERIFY(session.goToLine(4, true));
        next->click();
        QCOMPARE(session.currentDifference(), 2);
        QVERIFY(session.goToLine(2, false));
        previous->click();
        QCOMPARE(session.currentDifference(), 0);
    }

    void ruleRefreshKeepsNavigationAtRetainedCaret()
    {
        TextCompareSession session;
        QVERIFY(session.open());
        QVERIFY(session.setText(true, QStringLiteral("L1\nanchor one\nL2\nanchor two\nL3\n")));
        QVERIFY(session.setText(false, QStringLiteral("R1\nanchor one\nR2\nanchor two\nR3\n")));
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *left = widget->findChild<TextPane *>(QStringLiteral("leftTextPane"));
        auto *right = widget->findChild<TextPane *>(QStringLiteral("rightTextPane"));
        QVERIFY(left);
        QVERIFY(right);
        QCOMPARE(session.differenceCount(), 3);
        auto toggleCase = [&] {
            auto options = session.comparisonOptions();
            options.ignoreCase = !options.ignoreCase;
            session.setComparisonOptions(options);
        };
        session.firstDifference();
        QVERIFY(session.goToLine(4, true));
        toggleCase();
        QCOMPARE(left->textCursor().blockNumber(), 3);
        QCOMPARE(session.currentDifference(), 0);
        session.nextDifference();
        QCOMPARE(session.currentDifference(), 2);

        QVERIFY(session.goToLine(2, false));
        toggleCase();
        QCOMPARE(right->textCursor().blockNumber(), 1);
        QCOMPARE(session.currentDifference(), 2);
        session.previousDifference();
        QCOMPARE(session.currentDifference(), 0);

        // 文本被实际替换后，旧光标不能继续决定下一处差异。
        QVERIFY(session.goToLine(4, true));
        QVERIFY(session.setText(true, QStringLiteral("new L1\nanchor one\nL2\nanchor two\nL3\n")));
        session.nextDifference();
        QCOMPARE(session.currentDifference(), 1);
    }

    void ruleRefreshDiscardsCaretThatBecomesDifference()
    {
        TextCompareSession session;
        QVERIFY(session.open());
        QVERIFY(session.setText(true, QStringLiteral("L1\nanchor one\nL2\nanchor two\nL3\n")));
        QVERIFY(session.setText(false, QStringLiteral("R1\nanchor one\nR2\nAnchor two\nR3\n")));
        QScopedPointer<QWidget> widget(session.createWidget());
        auto options = session.comparisonOptions();
        options.ignoreCase = true;
        session.setComparisonOptions(options);
        QCOMPARE(session.differenceCount(), 3);
        session.firstDifference();
        QVERIFY(session.goToLine(4, true));

        options.ignoreCase = false;
        session.setComparisonOptions(options);
        // 原锚点与前后差异合并，下一处应仍从当前差异开始算。
        session.nextDifference();
        QCOMPARE(session.currentDifference(), 1);
    }

    void focusOnlyPaneSwitchUsesItsOwnNavigationCaret_data()
    {
        QTest::addColumn<int>("key");
        QTest::addColumn<int>("expected");
        QTest::newRow("next-f8") << int(Qt::Key_F8) << 2;
        QTest::newRow("previous-f7") << int(Qt::Key_F7) << 1;
        QTest::newRow("next-toolbar") << 0 << 2;
    }

    void focusOnlyPaneSwitchUsesItsOwnNavigationCaret()
    {
        QFETCH(int, key);
        QFETCH(int, expected);
        TextCompareSession session;
        QVERIFY(session.open());
        QVERIFY(session.setText(true, QStringLiteral("L1\nanchor one\nL2\nanchor two\nL3\n")));
        QVERIFY(session.setText(false, QStringLiteral("R1\nanchor one\nR2\nanchor two\nR3\n")));
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->resize(1100, 550);
        widget->show();
        widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        auto *left = widget->findChild<TextPane *>(QStringLiteral("leftTextPane"));
        auto *right = widget->findChild<TextPane *>(QStringLiteral("rightTextPane"));
        auto *next = widget->findChild<QPushButton *>(QStringLiteral("nextDifference"));
        QVERIFY(left);
        QVERIFY(right);
        QVERIFY(next);
        QCOMPARE(session.differenceCount(), 3);
        session.firstDifference();
        QVERIFY(session.goToLine(4, true));
        QVERIFY(session.goToLine(2, false));
        QTRY_VERIFY(right->hasFocus());
        const int leftPosition = left->textCursor().position();
        const int rightPosition = right->textCursor().position();
        left->setFocus(Qt::TabFocusReason);
        QTRY_VERIFY(left->hasFocus());
        QCOMPARE(left->textCursor().position(), leftPosition);
        QCOMPARE(right->textCursor().position(), rightPosition);
        QCOMPARE(session.currentDifference(), 0);
        if (key)
            QTest::keyClick(left, Qt::Key(key));
        else
            QTest::mouseClick(next, Qt::LeftButton);
        QTRY_COMPARE(session.currentDifference(), expected);

        if (expected == 2) {
            session.nextDifference();
            QCOMPARE(session.currentDifference(), 2);
            QVERIFY(session.statusText().contains(QStringLiteral("last")));
        } else {
            session.previousDifference();
            QCOMPARE(session.currentDifference(), 0);
            session.previousDifference();
            QCOMPARE(session.currentDifference(), 0);
            QVERIFY(session.statusText().contains(QStringLiteral("first")));
        }
    }

    void focusAtDifferentRunDoesNotChangeTheMergeTarget()
    {
        TextCompareSession session;
        QVERIFY(session.open());
        QVERIFY(session.setText(true, QStringLiteral("L1\nsame one\nL2\nsame two\nL3\n")));
        QVERIFY(session.setText(false, QStringLiteral("R1\nsame one\nR2\nsame two\nR3\n")));
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->show();
        widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        auto *right = widget->findChild<TextPane *>(QStringLiteral("rightTextPane"));
        QVERIFY(right);
        QCOMPARE(session.differenceCount(), 3);
        session.firstDifference();
        QVERIFY(session.goToLine(5, false));
        QCOMPARE(session.currentDifference(), 2);
        QVERIFY(session.goToLine(2, true));
        QVERIFY(session.goToLine(1, true));
        QCOMPARE(session.currentDifference(), 0);

        right->setFocus(Qt::TabFocusReason);
        QTRY_VERIFY(right->hasFocus());
        QCOMPARE(right->textCursor().blockNumber(), 4);
        QCOMPARE(session.currentDifference(), 0); // 只获取焦点，不改待合并的差异。
        session.previousDifference();
        QCOMPARE(session.currentDifference(), 1);
    }

    void searchAndLineJumpUseOriginalLineNumbers()
    {
        TextCompareSession session;
        QVERIFY(session.open());
        QVERIFY(session.setText(true, "a\nb\nsearch target\nd\n"));
        QVERIFY(session.setText(false, "a\ninserted\nb\nchanged\nd\n"));
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->resize(1280, 700); widget->show();
        auto *left = widget->findChild<TextPane *>("leftTextPane");
        left->setFocus();
        QVERIFY(session.findText(QStringLiteral("target")));
        QCOMPARE(left->textCursor().selectedText(), QStringLiteral("target"));
        QVERIFY(!session.findText(QStringLiteral("missing")));
        QVERIFY(session.goToLine(3, true));
        QCOMPARE(left->textCursor().blockNumber(), 3); // Row 1 is an insertion gap.
        QVERIFY(!session.goToLine(20, true));
        QVERIFY(!session.goToLine(0, true));
    }
    void goToLineDialogStartsAtTheActiveFilesSourceLine()
    {
        TextCompareSession session;
        QVERIFY(session.open());
        QVERIFY(session.setText(true, "A\nB\nC\nD\n"));
        QVERIFY(session.setText(false, "A\nINSERT\nB\nC\nD\n"));
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->show();
        auto *left = widget->findChild<TextPane *>("leftTextPane");
        auto *right = widget->findChild<TextPane *>("rightTextPane");
        QVERIFY(left);
        QVERIFY(right);
        widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        auto prompt = [&](bool accept) {
            int value = -1;
            QTimer::singleShot(0, widget.data(), [&] {
                auto *dialog = qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
                if (!dialog) return;
                if (auto *spin = dialog->findChild<QSpinBox *>()) value = spin->value();
                if (accept) dialog->accept();
                else dialog->reject();
            });
            session.goToLine();
            return value;
        };
        QVERIFY(session.goToLine(4, true));
        QCOMPARE(left->textCursor().blockNumber(), 4);
        QCOMPARE(prompt(true), 4);
        QCOMPARE(left->textCursor().blockNumber(), 4);

        widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        QVERIFY(session.goToLine(3, false));
        QTRY_VERIFY(right->hasFocus());
        QCOMPARE(right->textCursor().blockNumber(), 2);
        const auto previousDifference = session.currentDifference();
        QCOMPARE(prompt(false), 3);
        QCOMPARE(right->textCursor().blockNumber(), 2);
        QCOMPARE(session.currentDifference(), previousDifference);

        widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.data()));
        left->setFocus();
        QTRY_VERIFY(left->hasFocus());
        left->setTextCursor(QTextCursor(left->document()->findBlockByNumber(1)));
        QCOMPARE(prompt(false), 2);
        QCOMPARE(left->textCursor().blockNumber(), 1);
    }

    void ruleRealignmentRemapsSourceSelection()
    {
        TextCompareSession session;
        QVERIFY(session.open());
        auto options = session.comparisonOptions();
        options.alignSimilarLines = false;
        options.ignoreCase = false;
        session.setComparisonOptions(options);
        QVERIFY(session.setText(true, "TOP\nANCHOR\nonly-left\nkeep me\nold\nTAIL\n"));
        QVERIFY(session.setText(false, "TOP\nonly-right\nanchor\nkeep me\nnew\nTAIL\n"));
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *left = widget->findChild<TextPane *>("leftTextPane");
        auto *ignoreCase = widget->findChild<QCheckBox *>("ignoreCase");
        QVERIFY(left);
        QVERIFY(ignoreCase);
        QVERIFY(session.goToLine(4, true));
        const int oldRow = left->textCursor().blockNumber();
        const auto oldNumbers = left->lineNumbers();
        auto cursor = left->textCursor();
        // 反向选择，光标和锚点的顺序也应保留。
        cursor.setPosition(cursor.position() + 7);
        cursor.setPosition(cursor.position() - 5, QTextCursor::KeepAnchor);
        left->setTextCursor(cursor);
        QCOMPARE(left->textCursor().selectedText(), QStringLiteral("ep me"));
        ignoreCase->setChecked(true);
        const auto newNumbers = left->lineNumbers();
        QVERIFY(oldNumbers != newNumbers);
        const int expectedRow = newNumbers.indexOf(3);
        QVERIFY(expectedRow >= 0);
        QVERIFY(oldRow != expectedRow);
        QCOMPARE(left->textCursor().blockNumber(), expectedRow);
        QCOMPARE(left->textCursor().selectedText(), QStringLiteral("ep me"));
        QCOMPARE(left->textCursor().positionInBlock(), 2);
        QCOMPARE(left->textCursor().anchor() - left->textCursor().block().position(), 7);
        QCOMPARE(session.currentDifference(), -1);
    }

    void restoredRuleSettingsRecompute()
    {
        TextCompareSession session;
        session.sessionSettings()->setValue(QStringLiteral("text.ignoreCase"), true);
        session.sessionSettings()->setValue(QStringLiteral("text.whitespace"), 2);
        QVERIFY(session.open());
        QVERIFY(session.setText(true, "HELLO world\n"));
        QVERIFY(session.setText(false, "helloworld\n"));
        QVERIFY(session.comparison().differences.isEmpty());
        QCOMPARE(session.comparison().ignoredBlocks, 1);
        session.sessionSettings()->setValue(QStringLiteral("text.ignoreCase"), false);
        QCOMPARE(session.comparison().differences.size(), 1);
    }
    void cannotCopyDamagedDecoding()
    {
        QTemporaryDir directory;
        const auto path = directory.filePath("invalid.txt");
        writeFile(path, QByteArray::fromHex("6162ff63"));
        TextCompareSession session(path, {});
        QVERIFY(session.open());
        QVERIFY(!session.leftDocument().canEdit());
        QString error;
        QVERIFY(!session.copyDifference(true, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!session.isDirty());
        QVERIFY(session.setEncoding(true, "ISO-8859-1", &error));
        QVERIFY(session.leftDocument().canEdit());
        QVERIFY(session.copyDifference(true, &error));
        QVERIFY(session.isDirty());
    }
    void readOnlyIsEnforcedByEveryMutationApi()
    {
        QTemporaryDir directory;
        const auto left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        writeFile(left, "left\r\n"); writeFile(right, "right\r\n");
        TextCompareSession session(left, right);
        session.setReadOnly(true, true);
        QVERIFY(session.open());
        QVERIFY(session.isSideReadOnly(true)); QVERIFY(session.isSideReadOnly(false));
        QString error;
        for (bool side : {true, false}) {
            QVERIFY(!session.setText(side, "changed\n", &error));
            QVERIFY(error.contains("read-only"));
            QVERIFY(!session.saveSide(side, &error));
            QVERIFY(!session.saveSideAs(side, directory.filePath(side ? "copyLeft" : "copyRight"), true, &error));
            QVERIFY(!session.setEncoding(side, "ISO-8859-1", &error));
            session.setLineEnding(side, Text::Eol::LF);
        }
        QVERIFY(!session.copyDifference(true, &error));
        QVERIFY(!session.copyDifference(false, &error));
        QVERIFY(!session.isDirty()); QVERIFY(!session.canSave());
        QVERIFY(!session.save(&error));
        QCOMPARE(session.leftDocument().bytes(), QByteArray("left\r\n"));
        QCOMPARE(session.rightDocument().bytes(), QByteArray("right\r\n"));
        QCOMPARE(readFile(left), QByteArray("left\r\n"));
        QCOMPARE(readFile(right), QByteArray("right\r\n"));
        QVERIFY(!QFile::exists(directory.filePath("copyLeft")));
        QVERIFY(!QFile::exists(directory.filePath("copyRight")));
        session.sessionSettings()->setValue(QStringLiteral("text.leftEncoding"), QByteArray("ISO-8859-1"));
        QVERIFY(session.reload());
        QCOMPARE(session.leftDocument().codecName(), QByteArray("UTF-8"));
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *view = qobject_cast<TextCompareView *>(widget.data());
        QVERIFY(view);
        session.editSide(true);
        view->edit(false);
        QVERIFY(!QApplication::activeModalWidget());
        QVERIFY(session.findText(QStringLiteral("left")));
        QVERIFY(session.goToLine(1, false));
        session.firstDifference(); QCOMPARE(session.currentDifference(), 0);
        session.lastDifference(); QCOMPARE(session.currentDifference(), 0);
    }
    void readonlyUiCannotBypassServiceGuards()
    {
        TextCompareSession session;
        QVERIFY(session.open());
        QVERIFY(session.setText(true, "left\r\n"));
        QVERIFY(session.setText(false, "right\r\n"));
        QScopedPointer<QWidget> widget(session.createWidget());
        session.setReadOnly(true, true);
        const auto beforeLeft = session.leftDocument().bytes();
        const auto beforeRight = session.rightDocument().bytes();
        for (const QString &name : {QStringLiteral("editLeft"), QStringLiteral("editRight"),
                                   QStringLiteral("saveLeft"), QStringLiteral("saveRight"),
                                   QStringLiteral("saveAsLeft"), QStringLiteral("saveAsRight"),
                                   QStringLiteral("copyToLeft"), QStringLiteral("copyToRight")}) {
            auto *button = widget->findChild<QPushButton *>(name);
            QVERIFY(button); QVERIFY(!button->isEnabled());
        }
        for (const QString &name : {QStringLiteral("encodingLeft"), QStringLiteral("encodingRight"),
                                   QStringLiteral("lineEndingLeft"), QStringLiteral("lineEndingRight")})
            QVERIFY(!widget->findChild<QComboBox *>(name)->isEnabled());
        // Deliberately re-enable UI controls: service guards remain authoritative.
        auto *edit = widget->findChild<QPushButton *>("editLeft");
        edit->setEnabled(true); edit->click();
        auto *saveAs = widget->findChild<QPushButton *>("saveAsRight");
        saveAs->setEnabled(true); saveAs->click();
        QVERIFY(!QApplication::activeModalWidget());
        auto *copy = widget->findChild<QPushButton *>("copyToRight");
        copy->setEnabled(true);
        QTimer::singleShot(0, [] {
            if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) dialog->accept();
        });
        copy->click();
        auto *ending = widget->findChild<QComboBox *>("lineEndingLeft");
        ending->setEnabled(true);
        QVERIFY(QMetaObject::invokeMethod(ending, "activated", Qt::DirectConnection, Q_ARG(int, 3)));
        QCOMPARE(session.leftDocument().bytes(), beforeLeft);
        QCOMPARE(session.rightDocument().bytes(), beforeRight);
    }
    void writableSideSavesBesideReadonlySource()
    {
        QTemporaryDir directory;
        const auto left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        writeFile(left, "source\n"); writeFile(right, "destination\n");
        TextCompareSession session(left, right);
        session.setReadOnly(true, false);
        QVERIFY(session.open());
        QVERIFY(session.copyDifference(true));
        QVERIFY(session.canSave());
        QVERIFY(session.canUndo());
        session.undo();
        QCOMPARE(session.rightDocument().bytes(), QByteArray("destination\n"));
        QVERIFY(session.canRedo()); session.redo();
        QVERIFY(session.save());
        QCOMPARE(readFile(right), QByteArray("source\n"));
        QCOMPARE(readFile(left), QByteArray("source\n"));
        QVERIFY(session.setText(false, "a new target\n"));
        QString error;
        QVERIFY(!session.copyDifference(false, &error));
        QVERIFY(error.contains("read-only"));
    }
    void undoAndRedoCannotModifyLockedSides()
    {
        TextCompareSession session;
        QVERIFY(session.open());
        QVERIFY(session.setText(true, "left first\n"));
        QVERIFY(session.setText(false, "right first\n"));
        session.setReadOnly(true, false);
        QVERIFY(session.canUndo()); // Top operation only changes the right side.
        session.undo();
        QVERIFY(!session.canUndo());
        session.undo();
        QCOMPARE(session.leftDocument().normalizedText(), QStringLiteral("left first\n"));
        QVERIFY(session.canRedo()); session.redo();
        QCOMPARE(session.rightDocument().normalizedText(), QStringLiteral("right first\n"));
        session.setReadOnly(true, true);
        QVERIFY(!session.canUndo()); QVERIFY(!session.canSave());
        session.undo(); QCOMPARE(session.rightDocument().normalizedText(), QStringLiteral("right first\n"));
        session.setReadOnly(false, false);
        session.undo(); QVERIFY(session.canRedo());
        session.setReadOnly(false, true);
        QVERIFY(!session.canRedo());
        session.redo(); QVERIFY(session.rightDocument().lines().isEmpty());
        session.setReadOnly(false, false); QVERIFY(session.canRedo());
        session.redo(); QCOMPARE(session.rightDocument().normalizedText(), QStringLiteral("right first\n"));
    }
    void localShortcutsCanBeDelegatedBeforeAndAfterViewCreation()
    {
        TextCompareSession session;
        QVERIFY(session.open());
        QVERIFY(session.usesLocalShortcuts());
        session.setUseLocalShortcuts(false);
        QScopedPointer<QWidget> widget(session.createWidget());
        const auto shortcuts = widget->findChildren<QShortcut *>();
        QList<QKeySequence> required{QKeySequence(Qt::Key_F8), QKeySequence(Qt::Key_F7),
            QKeySequence(QKeySequence::Find), QKeySequence(QKeySequence::Undo), QKeySequence(QKeySequence::Redo),
            QKeySequence(Qt::Key_F3), QKeySequence(Qt::SHIFT | Qt::Key_F3)};
        QCOMPARE(shortcuts.size(), required.size());
        for (QShortcut *shortcut : shortcuts) {
            QVERIFY(required.removeOne(shortcut->key()));
            QVERIFY(!shortcut->isEnabled());
        }
        QVERIFY(required.isEmpty());
        session.setUseLocalShortcuts(true);
        for (QShortcut *shortcut : shortcuts) {
            const bool repeats = shortcut->key() == QKeySequence(Qt::Key_F3)
                || shortcut->key() == QKeySequence(Qt::SHIFT | Qt::Key_F3);
            QCOMPARE(shortcut->isEnabled(), !repeats);
        }
        // Even a query without a hit can be repeated after edits or a pane
        // change, but no prior query means there is nothing to repeat.
        QVERIFY(!session.findText(QStringLiteral("not found in this empty comparison")));
        for (QShortcut *shortcut : shortcuts) QVERIFY(shortcut->isEnabled());
        session.setUseLocalShortcuts(false);
        for (QShortcut *shortcut : shortcuts) QVERIFY(!shortcut->isEnabled());
        session.setUseLocalShortcuts(true);
        for (QShortcut *shortcut : shortcuts) QVERIFY(shortcut->isEnabled());
    }

    // TXT-008 标准 1 后半句：被忽略的差异**仍要在视图里留下弱化标记**。
    //
    // 为什么这一条非要有视图级用例：标准的前半句（不再算差异）服务层已经守住了，
    // 而「仍有弱化提示」只在**画出来的东西**上成立。一个把 `Change::Ignored`
    // 直接 `continue` 掉的 `highlight()` 能让服务层的所有用例全绿，
    // 界面上却表现为「明明有大小写差异，却干干净净什么都看不出来」——
    // 用户会以为文件完全一样，这正是本条要防的那种错。
    void ignoredRowsStayMarkedAndWeakerThanRealDifferences()
    {
        // ① 同一对文件里既有「仅大小写不同」的行，也有一处真差异：
        //    这样忽略色与真实差异色可以在**同一次渲染**里直接比。
        TextCompareSession session;
        QVERIFY(session.open());
        QVERIFY(session.setText(true, "Alpha\nkeep\nBravo\n"));
        QVERIFY(session.setText(false, "alpha\nkeep\nBravo2\n"));
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->resize(1280, 700);
        widget->show();
        // 关着时两行都算差异；开了之后只剩第 2 行那处真差异。
        QCOMPARE(session.comparison().differences.size(), 2);
        widget->findChild<QCheckBox *>("ignoreCase")->setChecked(true);
        QCOMPARE(session.comparison().differences.size(), 1);
        QCOMPARE(session.comparison().ignoredBlocks, 1);
        auto *left = widget->findChild<TextPane *>("leftTextPane");
        auto *right = widget->findChild<TextPane *>("rightTextPane");
        const auto leftColours = rowColours(left);
        const auto rightColours = rowColours(right);
        // 第 0 行是「仅大小写不同」→ 差异身份没了，但两侧都仍必须被标记。
        QVERIFY2(leftColours.contains(0), "左侧的被忽略行没有留下任何标记");
        QVERIFY2(rightColours.contains(0), "右侧的被忽略行没有留下任何标记");
        // 第 1 行真的相同，不该有标记——否则「有标记」这件事就不传递任何信息了。
        QVERIFY(!leftColours.contains(1));
        QVERIFY(!rightColours.contains(1));
        // 第 2 行是真差异，必须换一种底色。
        QVERIFY(leftColours.contains(2));
        QVERIFY(rightColours.contains(2));
        const QColor ignored = leftColours.value(0);
        const QColor replaced = leftColours.value(2);
        QVERIFY2(ignored != replaced, "被忽略的行与真实差异行用了同一种底色");
        // 「弱化」在这里的判据是彩度更低：忽略色的作用是让人**能看见但不去处理**，
        // 真实差异色的作用正相反。这条语料里真差异只会是 Replace（两侧行数相同、
        // 逐行对应），所以这个比较是确定的。
        QVERIFY2(chromaOf(ignored) < chromaOf(replaced),
                 qPrintable(QStringLiteral("忽略色 %1 的彩度不低于差异色 %2")
                                .arg(ignored.name(), replaced.name())));
        // 而且标记必须看得见：底色不能等于编辑区自己的底色（等于白底 = 没标记）。
        QVERIFY2(ignored != left->palette().base().color(),
                 "被忽略行的底色与编辑区底色相同，等于没有提示");

        // ② 上面只比过 Replace。把 Insert 与 Delete 的底色也采出来，
        //    断言忽略色与**每一种**真实差异色都不同——否则「弱化」可能只是
        //    恰好等于某个差异色，在别的语料里就看不出来了。
        QSet<QRgb> realDifferenceColours;
        const QVector<QPair<QString, QString>> fixtures{
            {QStringLiteral("A\ntwo\nC\n"), QStringLiteral("A\nXXX\nC\nNEW\n")},  // Replace + Insert
            {QStringLiteral("A\ntwo\nC\nZed\n"), QStringLiteral("A\nXXX\nC\n")},  // Replace + Delete
        };
        for (const auto &paths : fixtures) {
            TextCompareSession other;
            QVERIFY(other.open());
            QVERIFY(other.setText(true, paths.first));
            QVERIFY(other.setText(false, paths.second));
            QScopedPointer<QWidget> holder(other.createWidget());
            holder->resize(1280, 700);
            holder->show();
            for (const char *name : {"leftTextPane", "rightTextPane"}) {
                auto *pane = holder->findChild<TextPane *>(QString::fromLatin1(name));
                const auto colours = rowColours(pane);
                for (auto it = colours.constBegin(); it != colours.constEnd(); ++it)
                    realDifferenceColours.insert(it.value().rgb());
            }
        }
        // Insert 与 Delete 必须真的被采到，否则上面那句「与每一种都不同」是空话。
        QVERIFY2(realDifferenceColours.size() >= 3,
                 qPrintable(QStringLiteral("夹具没有造齐三种真实差异色（只采到 %1 种）")
                                .arg(realDifferenceColours.size())));
        QVERIFY(!realDifferenceColours.contains(ignored.rgb()));
    }
    // TXT-009 第 3、4 条在**视图这一侧**能验的那一半。
    //
    // 第 3 条原本的隐患不是「枚举不互斥」——枚举天生互斥——而是界面与枚举之间
    // 靠**序号**对应：下拉里写死三行文案，读回时 `static_cast<Whitespace>(currentIndex())`。
    // 那种写法下调换两条文案、或在枚举中间插一个取值，「忽略全部空白」会静默
    // 变成另一个模式，而构建、运行、既有用例**全都不红**。下面这组断言把
    // 界面上的第 i 行钉死在模式表的第 i 项上。
    //
    // 第 4 条只验「可视标记」那一半：视图里没有 View 页设置界面
    // （那属于 OPT-007 文本编辑与视图选项，尚未落地），所以「标记可被开关关闭」
    // 无从实现，issue #64 里已按「部分完成」记下这一半的依赖。
    void whitespaceComboFollowsTheModeTableAndMarksIgnoredRows()
    {
        TextCompareSession session;
        QVERIFY(session.open());
        // 语料按「两级开关的分水岭」挑：
        //   第 0 行 两侧只差**空白的数量**（一个空格 vs 两个）→ 第 1 级就判等；
        //   第 2 行 两侧差**空白的有无**（`gamma delta` vs `gammadelta`）→ 只有第 2 级判等。
        // 两行合起来，三个模式各自给出不同的结论，序号错位无处可藏。
        // 中间那行**必须**逐字符相同：`differences` 数的是**变更块**而不是行，
        // 相邻的两处替换会被并成一个块，那样三个模式的块数就分不出来了（本轮踩过）。
        QVERIFY(session.setText(true, "alpha beta\nkeep\ngamma delta\n"));
        QVERIFY(session.setText(false, "alpha  beta\nkeep\ngammadelta\n"));
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->resize(1280, 700);
        widget->show();
        auto *combo = widget->findChild<QComboBox *>("whitespace");
        QVERIFY2(combo, "空白模式下拉必须能被找到，否则这一条无从验起");

        const QVector<Text::Whitespace> modes = Text::availableWhitespaces();
        QCOMPARE(combo->count(), modes.size());
        // 先钉「界面第 i 行**显示的字**」↔「模式表第 i 项」。
        //
        // 这一条与下面那条（选了第 i 行、引擎用的就是表第 i 项）是一对，缺一不可：
        // 只钉值那一半的话，把下拉的铺法改成倒序（文案与序号脱钩）**不会让任何用例变红**
        // ——用户选「忽略全部空白」却得到「比较空白」的行为，而测试全绿。本轮实测漏检过。
        // 期望文案从视图自己的标签函数取，这样不复制任何界面字符串（同一件事两份文案
        // 是本仓记过的坑），同时顺序仍然由模式表决定，所以不是同义反复。
        for (int index = 0; index < modes.size(); ++index)
            QCOMPARE(combo->itemText(index),
                     TextCompareView::whitespaceLabel(modes.at(index)));
        // 三个文案还必须彼此不同，否则「用户选的是哪一行」在界面上根本分辨不出来
        // （三条一样的文案照样能通过上面那条逐项比对）。
        QCOMPARE(QSet<QString>({combo->itemText(0), combo->itemText(1), combo->itemText(2)}).size(), 3);
        // 逐行核对「界面第 i 行」↔「表第 i 项」↔「会话选项」↔「落盘的设置值」。
        // 最后那段是**故意**钉住「落盘存的整数就是枚举序号」这件事：
        // 表一旦重排，旧的会话设置会被解释成另一个模式，这是必须配迁移的破坏性改动，
        // 让它在这里红，比让用户在半年后发现「我的会话选项自己变了」要好。
        for (int index = 0; index < modes.size(); ++index) {
            combo->setCurrentIndex(index);
            QCOMPARE(session.comparisonOptions().whitespace, modes.at(index));
            QCOMPARE(session.sessionSettings()->value(QStringLiteral("text.whitespace")).toInt(),
                     static_cast<int>(modes.at(index)));
        }

        combo->setCurrentIndex(modes.indexOf(Text::Whitespace::Exact));
        QCOMPARE(session.comparison().differences.size(), 2);
        QCOMPARE(session.comparison().ignoredBlocks, 0);
        // 第 1 级：只有「数量不同」的那行被判等，且是**忽略**而不是相等。
        combo->setCurrentIndex(modes.indexOf(Text::Whitespace::IgnoreChanges));
        QCOMPARE(session.comparison().differences.size(), 1);
        QCOMPARE(session.comparison().ignoredBlocks, 1);
        // 第 2 级：空白的「有无」也不再算差异，两行都判等。
        combo->setCurrentIndex(modes.indexOf(Text::Whitespace::IgnoreAll));
        QVERIFY(session.comparison().differences.isEmpty());
        QCOMPARE(session.comparison().ignoredBlocks, 2);

        // 第 4 条那一半：被忽略的**空白**差异在两侧都必须留下看得见的标记。
        auto *left = widget->findChild<TextPane *>("leftTextPane");
        auto *right = widget->findChild<TextPane *>("rightTextPane");
        const auto leftColours = rowColours(left);
        const auto rightColours = rowColours(right);
        for (int row : {0, 2}) {
            QVERIFY2(leftColours.contains(row),
                     qPrintable(QStringLiteral("左侧第 %1 行被忽略却没有留下标记").arg(row)));
            QVERIFY2(rightColours.contains(row),
                     qPrintable(QStringLiteral("右侧第 %1 行被忽略却没有留下标记").arg(row)));
        }
        // 第 1 行真的相同，不该有标记——否则「有标记」这件事不传递任何信息。
        QVERIFY(!leftColours.contains(1));
        QVERIFY(!rightColours.contains(1));
        // 而且必须看得见：底色等于编辑区底色就等于没标记。
        QVERIFY2(leftColours.value(0) != left->palette().base().color(),
                 "被忽略空白差异的底色与编辑区底色相同，等于没有提示");
    }

    // =========================================================================
    // TXT-001 文本比对会话与双窗格视图骨架（issue #56）
    //
    // 这一条与 TXT-002 / TXT-008 属同一类：**实现早就在**——`TextCompareSession`
    // 与 `TextCompareView` 从会话框架落地那天起就是这套形状，issue 上却一直是「待实现」。
    // 因此本轮不新增模块，只把四条完成标准逐条变成**会真的红的断言**。
    //
    // 骨架最容易烂掉的方式不是「功能消失」，而是「两侧各自显示自己的文件」——
    // 那种状态看起来完全正常，既有用例也一条都不会红，却让所有对齐工作白做。
    // 所以下面每一条都尽量落到「两个窗格是同一个模型的两半」这件事上。
    // =========================================================================

    // 标准 1：可打开两个本地文本文件并显示并排双栏视图。
    //
    // 「并排」是这一条真正的要求，也最容易被满足成「都在界面上」——两块窗格上下
    // 堆叠同样能让「两个 TextPane 都找得到」的检查通过。因此这里断言的是**几何关系**
    // （水平排列、不重叠、纵向齐平），而不是存在性。
    void twoLocalFilesOpenSideBySide()
    {
        QTemporaryDir directory;
        const QString left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        writeFile(left, "alpha\nbravo\ncharlie\n");
        writeFile(right, "alpha\nBRAVO\ncharlie\ndelta\n");
        // 走「构造期就带上两个路径」这条路：规格的入口是「打开两个文本文件」，
        // 用户按的是这个。已有的 `emptySessionAndRealFiles` 覆盖的是另一条
        // （先开空会话、再在界面里选文件），两条都要有人在。
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->resize(1280, 700);
        widget->show();
        QTest::qWait(30);
        auto *a = widget->findChild<TextPane *>("leftTextPane");
        auto *b = widget->findChild<TextPane *>("rightTextPane");
        QVERIFY2(a && b, "双栏视图必须真的有两块编辑区");
        auto *splitter = widget->findChild<QSplitter *>("textSplitter");
        QVERIFY2(splitter, "双栏必须是可拖动的分栏，否则「并排」只写在文档里");
        QVERIFY2(splitter->orientation() == Qt::Horizontal, "两块窗格没有按水平方向排列");
        const QPoint aOrigin = a->mapTo(widget.data(), QPoint(0, 0));
        const QPoint bOrigin = b->mapTo(widget.data(), QPoint(0, 0));
        QVERIFY2(aOrigin.x() < bOrigin.x(), "左侧窗格不在右侧窗格左边（可能被上下堆叠了）");
        QCOMPARE(aOrigin.y(), bOrigin.y()); // 纵向齐平：不齐平的话翻到同一行也会错开
        QVERIFY2(a->width() > 100 && b->width() > 100, "两块窗格都必须有可见宽度");
        // 两侧读到的必须**是各自那个文件**，不是把同一个文件显示了两遍。
        QCOMPARE(session.leftDocument().normalizedText(), QStringLiteral("alpha\nbravo\ncharlie\n"));
        QCOMPARE(session.rightDocument().normalizedText(), QStringLiteral("alpha\nBRAVO\ncharlie\ndelta\n"));
        QVERIFY(a->toPlainText().contains(QStringLiteral("bravo")));
        QVERIFY(b->toPlainText().contains(QStringLiteral("BRAVO")));
    }

    // 标准 2：两个窗格共享同一个比对结果模型，行号与行高严格对齐。
    //
    // 语料里**必须**有填充行（下面右第 1 行是插入）：没有填充行时，
    // 「两侧各显示自己的文件」与「两侧共用模型」给出完全一样的结果，这一条就白验了。
    // 填充行让两者分家——共用模型时左窗格那一行只能是空行。
    void panesShareOneModelAndKeepRowGeometryAligned()
    {
        TextCompareSession session;
        QVERIFY(session.open());
        QVERIFY(session.setText(true, "one\ntwo\nfour\nfive\n"));
        QVERIFY(session.setText(false, "one\ninserted\ntwo\nFOUR\nfive\n"));
        QScopedPointer<QWidget> widget(session.createWidget());
        widget->resize(1280, 700);
        widget->show();
        QTest::qWait(30);
        auto *a = widget->findChild<TextPane *>("leftTextPane");
        auto *b = widget->findChild<TextPane *>("rightTextPane");
        const auto &result = session.comparison();
        QVERIFY(!result.rows.isEmpty());
        // 「共享同一个结果模型」的可观测形式：两侧的**视觉行数**都等于模型的行数。
        // 于是第 i 行在两个窗格里是同一个 `Row` 的两半，「行号对齐」才有意义。
        QCOMPARE(a->blockCount(), result.rows.size());
        QCOMPARE(b->blockCount(), result.rows.size());
        const QStringList leftRows = a->toPlainText().split(QLatin1Char('\n'));
        const QStringList rightRows = b->toPlainText().split(QLatin1Char('\n'));
        QCOMPARE(leftRows.size(), result.rows.size());
        QCOMPARE(rightRows.size(), result.rows.size());
        // 号码槽与正文是**两条链**，必须各钉一遍。只钉正文的话，「号码根本没传下去」
        // 或「号码传成了另一侧那份」都不会红，而用户看到的行号就会与真正显示的内容
        // 对不上——那正是「行号与行高严格对齐」这一条要防的东西。
        QCOMPARE(a->lineNumbers().size(), result.rows.size());
        QCOMPARE(b->lineNumbers().size(), result.rows.size());
        int paddingRows = 0;
        int lastLeftLine = -1, lastRightLine = -1;
        for (int row = 0; row < result.rows.size(); ++row) {
            const Text::Row &entry = result.rows.at(row);
            // 逐行核对「模型 → 两侧显示的文字」。行号那一半也在这里：
            // 窗格左侧的号码槽画的就是 `leftLine + 1` / `rightLine + 1`，
            // 所以「第几行显示的是第几行原文」被钉住，号码就不可能错位。
            QCOMPARE(leftRows.at(row), entry.leftLine >= 0
                         ? session.leftDocument().lines().at(entry.leftLine).text : QString());
            QCOMPARE(rightRows.at(row), entry.rightLine >= 0
                         ? session.rightDocument().lines().at(entry.rightLine).text : QString());
            QCOMPARE(a->lineNumbers().at(row), entry.leftLine);
            QCOMPARE(b->lineNumbers().at(row), entry.rightLine);
            // 顺序不变量：**有内容的**行下标只增不减（填充行的 -1 不参与）。
            // 两侧行数相同但整体错开一格时，上面两条逐行比对会红；这一条防的是
            // 更隐蔽的「同一个原文行在一列里出现两次」——那会让行号槽指着两行。
            if (entry.leftLine >= 0) {
                QVERIFY2(entry.leftLine > lastLeftLine, "左侧行下标没有严格递增");
                lastLeftLine = entry.leftLine;
            } else {
                ++paddingRows;
            }
            if (entry.rightLine >= 0) {
                QVERIFY2(entry.rightLine > lastRightLine, "右侧行下标没有严格递增");
                lastRightLine = entry.rightLine;
            }
        }
        QVERIFY2(paddingRows > 0, "夹具没有造出填充行，这一条验不到「共用模型」");
        // 行高的那一半：同一个 `Row` 在两侧必须占同一个高度。字体不同、或某一侧
        // 开了自动换行，行高就会分家，表现是「滚到下面越来越错位」。
        QCOMPARE(a->font(), b->font());
        QCOMPARE(a->fontMetrics().height(), b->fontMetrics().height());
        QCOMPARE(a->lineWrapMode(), b->lineWrapMode());
        QVERIFY2(a->lineWrapMode() == QPlainTextEdit::NoWrap,
                 "窗格一旦开了自动换行，一个模型行会占多行，「行高严格对齐」就不再成立");
        QCOMPARE(rowHeightOf(a, 0), rowHeightOf(b, 0));
        // 末尾那行的行高也要比：只比第一行的话，「某一侧最后一行被撑高」
        // （例如末尾多了一个换行）不会被发现，而它同样会让滚动同步错位。
        QCOMPARE(rowHeightOf(a, a->blockCount() - 1), rowHeightOf(b, b->blockCount() - 1));
    }

    // 标准 3：单侧为空（新文件）时另一侧全部行标记为新增/删除而不是报错。
    //
    // 「新文件」有两条来源：磁盘上真实存在的 0 字节文件，以及根本没有文件的那一侧。
    // 下面走前者（走真实文件路径才对得上规格里的入口），后者由既有的
    // `editorAppliesWithoutWritingPadding` 覆盖（那里左路径是空串）。
    void emptySideMarksEveryOtherRowAsInsertOrDeleteWithoutError()
    {
        QTemporaryDir directory;
        const QString blank = directory.filePath("new.txt"), filled = directory.filePath("filled.txt");
        writeFile(blank, QByteArray());
        writeFile(filled, "alpha\nbravo\ncharlie\n");
        {
            TextCompareSession session(blank, filled);
            QString error;
            QVERIFY2(session.open(&error), qPrintable(error));
            QVERIFY2(error.isEmpty(), qPrintable(error));
            // 空侧是「新文件」而不是「读不出来的文件」：0 行、可编辑。
            QVERIFY(session.leftDocument().lines().isEmpty());
            QVERIFY(session.leftDocument().canEdit());
            const auto &result = session.comparison();
            QCOMPARE(result.rows.size(), 3);
            for (int row = 0; row < result.rows.size(); ++row) {
                QCOMPARE(result.rows.at(row).leftLine, -1);
                QCOMPARE(result.rows.at(row).rightLine, row);
                QCOMPARE(result.rows.at(row).change, Text::Change::Insert);
            }
            // 整段是**一个**新增块，不是「替换成空」：`leftCount` 为 0 是这一条的分水岭，
            // 若实现走成 Replace，界面上会显示成「左边原来有内容被删掉了」。
            QCOMPARE(result.blocks.size(), 1);
            QCOMPARE(result.blocks.first().change, Text::Change::Insert);
            QCOMPARE(result.blocks.first().leftCount, 0);
            QCOMPARE(result.blocks.first().rightCount, 3);
            // 视图里两侧行数一致，且**两侧每一行**都被标记（左侧是填充行，
            // 它记的是「这一行在左边不存在」），一行都不许漏。
            QScopedPointer<QWidget> widget(session.createWidget());
            widget->resize(1280, 700);
            widget->show();
            QTest::qWait(30);
            auto *left = widget->findChild<TextPane *>("leftTextPane");
            auto *right = widget->findChild<TextPane *>("rightTextPane");
            QCOMPARE(left->blockCount(), 3);
            QCOMPARE(right->blockCount(), 3);
            QCOMPARE(left->toPlainText(), QStringLiteral("\n\n"));
            QCOMPARE(rowColours(left).size(), 3);
            QCOMPARE(rowColours(right).size(), 3);
        }
        {
            // 反向：右侧为空时全部是删除。两个方向都要验——只验一侧的话，
            // 把插入与删除写反（界面上表现为「新增的文件显示成被删除」）不会有人发现。
            TextCompareSession session(filled, blank);
            QString error;
            QVERIFY2(session.open(&error), qPrintable(error));
            const auto &result = session.comparison();
            QCOMPARE(result.rows.size(), 3);
            for (int row = 0; row < result.rows.size(); ++row) {
                QCOMPARE(result.rows.at(row).leftLine, row);
                QCOMPARE(result.rows.at(row).rightLine, -1);
                QCOMPARE(result.rows.at(row).change, Text::Change::Delete);
            }
            QCOMPARE(result.blocks.size(), 1);
            QCOMPARE(result.blocks.first().change, Text::Change::Delete);
            QCOMPARE(result.blocks.first().leftCount, 3);
            QCOMPARE(result.blocks.first().rightCount, 0);
        }
    }

    // 标准 4：两侧完全不相关时不发生算法退化（无超长耗时、无栈溢出）。
    //
    // 这一条在引擎层已经有人守着了（`Tests/Text` 的 `tenThousandUnrelatedLines`
    // 与 `boundedAdversarialInputIsReportedAsLimited`），这里补的是**会话层**：
    // 服务层的 `alignmentLimited` 必须一路走到用户看得见的状态栏文字上，
    // 否则「文件太大只做了粗略对齐」这件事只存在于一个没人读的字段里。
    void unrelatedFilesStayBoundedWithoutDegrading()
    {
        QTemporaryDir directory;
        const QString left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        // ① 两侧毫无公共行：必须走精确的快速路径，既不受限也不出错。
        {
            QString a, b;
            for (int i = 0; i < 4000; ++i) {
                a += QStringLiteral("left %1\n").arg(i);
                b += QStringLiteral("right %1\n").arg(i);
            }
            writeFile(left, a.toUtf8());
            writeFile(right, b.toUtf8());
        }
        {
            TextCompareSession session(left, right);
            QElapsedTimer timer;
            timer.start();
            // 「不相关」不是错误：打开必须成功，而不是拿「文件差异过大」把用户挡回去。
            QVERIFY2(session.open(), "两侧完全不相关时打开失败了");
            QVERIFY2(timer.elapsed() < 5000, "4000 行完全不相关的文件超过了 5s");
            const auto &result = session.comparison();
            QCOMPARE(result.blocks.size(), 1);
            QCOMPARE(result.blocks.first().change, Text::Change::Replace);
            QCOMPARE(result.blocks.first().leftCount, 4000);
            QCOMPARE(result.blocks.first().rightCount, 4000);
            QVERIFY2(!result.alignmentLimited, "无公共行是不消耗预算的精确路径，不该报告受限");
            QCOMPARE(result.rows.size(), 4000); // 一行都不许丢
            // 视图也要能起来，并且两侧行数一致——退化到栈溢出时这里根本走不到。
            QScopedPointer<QWidget> widget(session.createWidget());
            widget->resize(1280, 700);
            widget->show();
            QTest::qWait(30);
            auto *a = widget->findChild<TextPane *>("leftTextPane");
            auto *b = widget->findChild<TextPane *>("rightTextPane");
            QCOMPARE(a->blockCount(), 4000);
            QCOMPARE(b->blockCount(), 4000);
        }
        // ② 每隔一行共有一行：相邻相同段只有 1 行，是最容易把递归深度或工作量
        //    放大的形状。同样必须跑完、且结果结构完整。
        {
            QString a, b;
            for (int i = 0; i < 4000; ++i) {
                if (i % 2) { a += QStringLiteral("left %1\n").arg(i); b += QStringLiteral("right %1\n").arg(i); }
                else       { a += QStringLiteral("shared %1\n").arg(i); b += QStringLiteral("shared %1\n").arg(i); }
            }
            writeFile(left, a.toUtf8());
            writeFile(right, b.toUtf8());
        }
        {
            TextCompareSession session(left, right);
            QElapsedTimer timer;
            timer.start();
            QVERIFY(session.open());
            QVERIFY2(timer.elapsed() < 5000, "交错共享行的 4000 行输入超过了 5s");
            const auto &result = session.comparison();
            // 共享行必须被认出来。期望值 2000 **是可以推出来的**，不是照抄观测值：
            // 两侧的公共行只有那 2000 行 `shared i`（`left i` 与 `right i` 互不相同），
            // 因此最长公共子序列的长度就是 2000，任何正确的对齐都必须把这 2000 行
            // 报成 `Equal`。若哪天预算被调小、这一段退化成显式替换，这个数会变小——
            // 那时先确认是不是预算/算法真被改好了（那是好事），再改这里的期望值，
            // 而不要把这条删掉：它守的是「锚点要被找到」。
            int equalRows = 0;
            for (const Text::Row &row : result.rows) {
                if (row.change != Text::Change::Equal) continue;
                ++equalRows;
                // 顺带守一件事：`Equal` 必须是**真的**相同。把没比过的两行说成
                // 「一样」是最坏的一种错——它会让用户在界面上直接漏掉一处差异。
                QVERIFY(session.leftDocument().lines().at(row.leftLine).text
                        == session.rightDocument().lines().at(row.rightLine).text);
            }
            QCOMPARE(equalRows, 2000);
            int leftCursor = 0, rightCursor = 0;
            for (const Text::Block &block : result.blocks) {
                QCOMPARE(block.leftStart, leftCursor);
                QCOMPARE(block.rightStart, rightCursor);
                leftCursor += block.leftCount;
                rightCursor += block.rightCount;
            }
            QCOMPARE(leftCursor, 4000);
            QCOMPARE(rightCursor, 4000);
        }
        // ③ 预算真的用尽时：必须是**被报告**的受限，而不是一次静默的粗略对齐。
        //    构造与 `Tests/Text` 的同名用例一致（两侧各 2000 行互不相同、
        //    正中间共享一行）——没有那一行公共行时 `run()` 会走不耗预算的快速路径。
        {
            QString a, b;
            for (int i = 0; i < 2000; ++i) {
                a += QStringLiteral("L%1\n").arg(i);
                b += QStringLiteral("R%1\n").arg(i);
            }
            a += QStringLiteral("shared\n");
            b += QStringLiteral("shared\n");
            for (int i = 2000; i < 4000; ++i) {
                a += QStringLiteral("L%1\n").arg(i);
                b += QStringLiteral("R%1\n").arg(i);
            }
            writeFile(left, a.toUtf8());
            writeFile(right, b.toUtf8());
        }
        {
            TextCompareSession session(left, right);
            QVERIFY(session.open());
            const auto &result = session.comparison();
            QVERIFY2(result.alignmentLimited, "预算用尽的输入必须报告 alignmentLimited");
            // 会话层要把它说到用户看得见的地方：状态栏文字里必须有那句提示。
            // 只断言字段而不断言文字的话，把 `updateStatus()` 里那一行删掉不会有人发现，
            // 而用户看到的就是「两份大文件莫名显示成全都不一样」。
            QVERIFY2(session.statusText().contains(QStringLiteral("work limit")),
                     qPrintable(session.statusText()));
            // 受限不等于「放弃」：两侧的每一行仍然必须被某个块覆盖到，
            // 一行都不许在粗略对齐里凭空消失。夹具是 2000 + 1 + 2000 = 4001 行。
            int leftCursor = 0, rightCursor = 0;
            for (const Text::Block &block : result.blocks) {
                QCOMPARE(block.leftStart, leftCursor);
                QCOMPARE(block.rightStart, rightCursor);
                leftCursor += block.leftCount;
                rightCursor += block.rightCount;
            }
            QCOMPARE(leftCursor, 4001);
            QCOMPARE(rightCursor, 4001);
            QVERIFY(!result.rows.isEmpty());
        }
    }
    // TXT-010 第 3 条：开启「忽略行尾」时状态栏必须**明确说出来**。
    // 不说的话，用户看着「0 difference block(s)」会以为两份文件真的一模一样，
    // 而它们只是行尾风格不同（提交进版本库照样是一堆脏行）。
    void statusBarReportsIgnoredLineEndingsAndFinalNewline()
    {
        QTemporaryDir directory;
        const QString left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        // 两侧只差行尾风格（CRLF vs LF），行内容一字不差。
        writeFile(left, "one\r\ntwo\r\n");
        writeFile(right, "one\ntwo\n");
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QCOMPARE(session.comparisonOptions().ignoreEol, true);
        QVERIFY(session.comparison().differences.isEmpty());
        QVERIFY2(session.statusText().contains(QStringLiteral("Line endings ignored")),
                 qPrintable(session.statusText()));
        // 末尾换行那档出厂是**不忽略**，所以这句话不该出现——
        // 出现了就说明默认值被改过，而提示还照着老默认值说话。
        QVERIFY(!session.statusText().contains(QStringLiteral("Final newline ignored")));

        // 关掉忽略 → 差异显出来，提示也必须跟着消失。留着一句「已忽略行尾」
        // 而其实正在比较行尾，是**告诉用户一件不成立的事**——比不说还糟。
        auto options = session.comparisonOptions();
        options.ignoreEol = false;
        session.setComparisonOptions(options);
        QVERIFY(!session.comparison().differences.isEmpty());
        QVERIFY2(!session.statusText().contains(QStringLiteral("Line endings ignored")),
                 qPrintable(session.statusText()));

        // 反过来打开末尾换行忽略 → 对应的提示出现（两个开关各有各的一句话）。
        options.ignoreFinalNewline = true;
        session.setComparisonOptions(options);
        QVERIFY2(session.statusText().contains(QStringLiteral("Final newline ignored")),
                 qPrintable(session.statusText()));
    }
    // TXT-010 第 4 条：状态栏把两侧行尾报成 LF/CRLF/CR/混合，**混合时**
    // 把严重度抬到 `Warning`（状态栏据此亮警告图标），不混合时回落到 `Normal`。
    void mixedEndingsRaiseTheStatusSeverity()
    {
        QTemporaryDir directory;
        const QString left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        const QString mixed = directory.filePath("mixed.txt"), uniform = directory.filePath("uniform.txt");
        writeFile(mixed, "one\r\ntwo\n");   // LF + CRLF → 混合
        writeFile(uniform, "one\ntwo\n");   // 全 LF
        writeFile(left, "one\ntwo\n");
        writeFile(right, "one\ntwo\n");

        TextCompareSession session(left, right);
        QVERIFY(session.open());
        // 两侧都不混合 → 不警告，但行尾类型照样要报出来（这半句是第 4 条的前半句）。
        QCOMPARE(session.statusSeverity(), CompareSession::StatusSeverity::Normal);
        QVERIFY2(session.statusText().contains(QStringLiteral("Left: UTF-8, LF")),
                 qPrintable(session.statusText()));
        QVERIFY(!session.statusText().contains(QStringLiteral("Mixed")));

        // 直接连信号而不是用 QSignalSpy：Spy 要靠元类型表才能存下参数，
        // 这里只关心「发了几次」，直连更省事也更不容易被环境差异绊到。
        QVector<CompareSession::StatusSeverity> severities;
        connect(&session, &CompareSession::statusSeverityChanged, &session,
                [&severities](CompareSession::StatusSeverity severity) { severities << severity; });

        // 左侧换成混合文件 → 告警，且混合的计数要报出来（用户按这句话去数行）。
        QVERIFY(session.setPaths(mixed, uniform));
        // 三个计数**总是**都印出来（用不到的那档是 0），所以这里写全——
        // 写半句会让人以为「Mixed 后面只跟两种风格」。
        QVERIFY2(session.statusText().contains(QStringLiteral("Mixed (LF 1 / CRLF 1 / CR 0)")),
                 qPrintable(session.statusText()));
        QCOMPARE(session.statusSeverity(), CompareSession::StatusSeverity::Warning);
        QCOMPARE(severities.size(), 1);
        QCOMPARE(severities.last(), CompareSession::StatusSeverity::Warning);

        // 换回两侧都不混合 → 图标该灭。这条必须走一遍：只验「亮」不验「灭」的话，
        // 一个「一旦警告就再也回不去」的实现在测试里是全绿的。
        QVERIFY(session.setPaths(uniform, uniform));
        QCOMPARE(session.statusSeverity(), CompareSession::StatusSeverity::Normal);
        QCOMPARE(severities.size(), 2);
        QCOMPARE(severities.last(), CompareSession::StatusSeverity::Normal);

        // 混合出现在**右侧**时同样该警告（只测左侧的话，
        // 把判据写成「只看 m_left」不会有任何东西变红）。
        QVERIFY(session.setPaths(uniform, mixed));
        QCOMPARE(session.statusSeverity(), CompareSession::StatusSeverity::Warning);
        QCOMPARE(severities.size(), 3);
        QVERIFY2(session.statusText().contains(QStringLiteral("Mixed (LF 1 / CRLF 1 / CR 0)")),
                 qPrintable(session.statusText()));
    }
    // -----------------------------------------------------------------------
    // TXT-015 BOM 处理策略。两条端到端：结论档与状态栏文案（第 1、2 条）、
    // 以及保存之后磁盘上的实际字节（第 3 条）。纯逻辑那部分在
    // `Tests/CompareConclusion`，这里只验「服务层算出的东西真的到了界面/磁盘上」。
    // -----------------------------------------------------------------------

    void bomOnlyDifferenceIsRuleIdenticalNotIdentical()
    {
        QTemporaryDir directory;
        const QString left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        // 两份文件**逐字符相同**，只有左侧多一个 UTF-8 BOM。
        // 这正是规格第 2 条描述的那个场景：行级一个差异块都比不出来。
        writeFile(left, QByteArray::fromHex("efbbbf610a")); // BOM + "a\n"
        writeFile(right, QByteArray("a\n"));
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QCOMPARE(session.leftDocument().hasBom(), true);
        QCOMPARE(session.rightDocument().hasBom(), false);
        QVERIFY(session.comparison().differences.isEmpty());
        QCOMPARE(session.differenceCount(), 0);

        // 一、策略 = 忽略 BOM 差异 ⇒ 结论是**规则相同**，不是「相同」，
        // 也不是「字节完全一致」。状态栏必须把这个区分说出来。
        Text::CompareOptions options;
        options.bomPolicy = Text::BomPolicy::Ignore;
        session.setComparisonOptions(options);
        QCOMPARE(session.conclusion(), Text::Conclusion::RuleIdentical);
        QVERIFY2(session.statusText().contains(Text::bomConclusionSummary(Text::BomConclusion::Ignored)),
                 qPrintable(session.statusText()));
        QVERIFY2(session.statusText().contains(QStringLiteral("规则相同")),
                 qPrintable(session.statusText()));
        // 上面那条是拿 `bomConclusionSummary()` 跟它自己比——函数改了两边一起改，
        // 所以这里再钉一个**字面**断言：状态栏那一句必须真的说出「原始字节并不相同」。
        // 规格原话是「不得标成字节完全一致」，而用户读到的正是状态栏这一句。
        QVERIFY2(session.statusText().contains(QStringLiteral("并不相同")),
                 qPrintable(session.statusText()));
        // 旧文案把 BOM 差异**无条件**说成「只是元数据、与结论无关」——
        // 那正是规格不允许的，所以它必须彻底消失。
        QVERIFY2(!session.statusText().contains(QStringLiteral("metadata only")),
                 qPrintable(session.statusText()));
        QCOMPARE(session.statusSeverity(), CompareSession::StatusSeverity::Normal);

        // 二、策略 = 视为差异 ⇒ 结论是「不同」，**即使行级差异块还是 0**。
        options.bomPolicy = Text::BomPolicy::TreatAsDifference;
        session.setComparisonOptions(options);
        QCOMPARE(session.conclusion(), Text::Conclusion::Different);
        QCOMPARE(session.differenceCount(), 0);
        QVERIFY2(session.statusText().contains(Text::bomConclusionSummary(Text::BomConclusion::Difference)),
                 qPrintable(session.statusText()));
        // 此时行级一个差异块都没有，状态栏若按普通信息显示（不亮警告图标），
        // 用户看到的是一行「0 difference block(s)」——而这两份文件其实不同。
        QCOMPARE(session.statusSeverity(), CompareSession::StatusSeverity::Warning);

        // 三、两侧都没有 BOM ⇒ 这一维没有差异可谈，结论回到「相同」，
        // 状态栏里一个字都不该提 BOM。
        const QString plain = directory.filePath("plain.txt");
        writeFile(plain, QByteArray("a\n"));
        QVERIFY(session.setPaths(plain, right));
        QCOMPARE(session.conclusion(), Text::Conclusion::Identical);
        QCOMPARE(session.bomVerdict().differs(), false);
        QVERIFY2(!session.statusText().contains(QStringLiteral("BOM")),
                 qPrintable(session.statusText()));
    }

    void bomPolicyRoundTripsThroughSessionSettings()
    {
        QTemporaryDir directory;
        const QString left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        writeFile(left, QByteArray::fromHex("efbbbf61")); writeFile(right, QByteArray("a"));
        TextCompareSession session;
        QVERIFY(session.open());
        QVERIFY(session.setPaths(left, right));

        // 写下去的是**标识符**，不是枚举序号：序号是隐式的第二事实来源，
        // 往枚举中间插一个档就会让设置文件里那个整数换一个含义。
        for (const Text::BomPolicy policy : Text::availableBomPolicies()) {
            Text::CompareOptions options = session.comparisonOptions();
            options.bomPolicy = policy;
            session.setComparisonOptions(options);
            const QString stored =
                session.sessionSettings()->value(QStringLiteral("text.bomPolicy")).toString();
            QCOMPARE(stored, QString::fromLatin1(Text::bomPolicyIdentifier(policy)));
            QCOMPARE(session.comparisonOptions().bomPolicy, policy);
        }

        // 设置键那一侧改回来：会话必须跟着走（界面改设置走的就是这条路）。
        session.sessionSettings()->setValue(QStringLiteral("text.bomPolicy"),
                                            QStringLiteral("ignore"));
        QCOMPARE(session.comparisonOptions().bomPolicy, Text::BomPolicy::Ignore);
        QCOMPARE(session.conclusion(), Text::Conclusion::RuleIdentical);

        // 认不出来的标识符退回默认档，**不猜**成表里某一项。
        session.sessionSettings()->setValue(QStringLiteral("text.bomPolicy"),
                                            QStringLiteral("no-such-policy"));
        QCOMPARE(session.comparisonOptions().bomPolicy, Text::defaultBomPolicy());
    }

    void bomSavePolicyControlsTheBytesOnDisk()
    {
        QTemporaryDir directory;
        const QString left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        const QByteArray bom = QByteArray::fromHex("efbbbf"), payload("a\nb\n");
        writeFile(left, bom + payload);
        writeFile(right, payload);
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QCOMPARE(readFile(left), bom + payload); // 出厂策略是保留
        QVERIFY(!session.isDirty());

        // 一、强制不写：左去掉 BOM，右加上 BOM。两侧都落一次盘，逐字节看结果。
        session.setBomSavePolicy(true, Text::BomSavePolicy::NeverWrite);
        session.setBomSavePolicy(false, Text::BomSavePolicy::AlwaysWrite);
        // 去掉 BOM 是一次真实的改动：脏标记不抬起来的话 Save 会是灰的。
        QVERIFY(session.isDirty());
        QCOMPARE(session.leftDocument().bomWillBeWritten(), false);
        QCOMPARE(session.rightDocument().bomWillBeWritten(), true);
        QVERIFY(session.saveSide(true));
        QVERIFY(session.saveSide(false));
        QCOMPARE(readFile(left), payload);
        QCOMPARE(readFile(right), bom + payload);

        // 二、保留：重新加载之后两侧都回到文件里实际带的状态。
        // **这一条盯的是 `loadPair()` 里那两行**：`Document` 每次加载都会被整体
        // 替换，忘了把策略贴回去的话，这里会看到「策略悄悄回到 Preserve」。
        QCOMPARE(session.bomSavePolicy(true), Text::BomSavePolicy::NeverWrite);
        QCOMPARE(session.bomSavePolicy(false), Text::BomSavePolicy::AlwaysWrite);
        QVERIFY(session.reload());
        QCOMPARE(session.bomSavePolicy(true), Text::BomSavePolicy::NeverWrite);
        QCOMPARE(session.bomSavePolicy(false), Text::BomSavePolicy::AlwaysWrite);
        session.setBomSavePolicy(true, Text::BomSavePolicy::Preserve);
        session.setBomSavePolicy(false, Text::BomSavePolicy::Preserve);
        QVERIFY(!session.isDirty());
        QVERIFY(session.saveSide(true));
        QCOMPARE(readFile(left), payload);      // 文件本来就没有 BOM，保留 = 不写
        QCOMPARE(readFile(right), bom + payload); // 文件本来就有，保留 = 写
    }

    void preserveUsesLastSuccessfulSaveWithoutReload_data()
    {
        QTest::addColumn<bool>("addBom");
        QTest::addColumn<bool>("saveAs");
        QTest::newRow("add-save") << true << false;
        QTest::newRow("remove-save") << false << false;
        QTest::newRow("add-save-as") << true << true;
        QTest::newRow("remove-save-as") << false << true;
    }

    void preserveUsesLastSuccessfulSaveWithoutReload()
    {
        QFETCH(bool, addBom);
        QFETCH(bool, saveAs);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString left = dir.filePath("left.txt"), right = dir.filePath("right.txt");
        const QString target = saveAs ? dir.filePath("copy.txt") : left;
        const QByteArray bom = QByteArray::fromHex("efbbbf");
        const QByteArray body("first\r\n");
        const QByteArray before = addBom ? body : bom + body;
        const QByteArray after = addBom ? bom + body : body;
        writeFile(left, before);
        writeFile(right, after);
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        session.setBomSavePolicy(true, addBom ? Text::BomSavePolicy::AlwaysWrite
                                             : Text::BomSavePolicy::NeverWrite);
        QString error;
        // A rejected Save As must not adopt the pending marker or change either file.
        QVERIFY(!session.saveSideAs(true, dir.filePath("missing/copy.txt"), false, &error));
        QCOMPARE(session.leftDocument().hasBom(), !addBom);
        QCOMPARE(readFile(left), before);
        QCOMPARE(readFile(right), after);
        QVERIFY2(saveAs ? session.saveSideAs(true, target, false, &error)
                        : session.saveSide(true, &error), qPrintable(error));
        QCOMPARE(readFile(target), after);
        const bool savedBom = session.leftDocument().hasBom();
        session.setBomSavePolicy(true, Text::BomSavePolicy::Preserve);
        const bool modifiedByPreserve = session.isDirty();
        QVERIFY(session.setText(true, QStringLiteral("edited\n")));
        QVERIFY2(session.saveSide(true, &error), qPrintable(error));
        const QByteArray edited("edited\r\n");
        QCOMPARE(readFile(target), addBom ? bom + edited : edited);
        QCOMPARE(savedBom, addBom);
        QVERIFY(!modifiedByPreserve);
        QCOMPARE(readFile(right), after);
        if (saveAs) QCOMPARE(readFile(left), before);
    }

    void bomOptionIsReportedWhenTheEncodingCannotHonourIt()
    {
        QTemporaryDir directory;
        const QString left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        // UTF-16LE 的 BOM 就是字节序声明，去掉之后文件读不回来。
        const QByteArray utf16 = QByteArray::fromHex("fffe61000a00"); // "a\n"
        writeFile(left, utf16);
        writeFile(right, QByteArray::fromHex("fffe62000a00")); // "b\n"
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());

        session.setBomSavePolicy(true, Text::BomSavePolicy::NeverWrite);
        session.setBomSavePolicy(false, Text::BomSavePolicy::NeverWrite);
        // 策略做不到 ⇒ 降级成保留 ⇒ 文件一个字节都不会变，因此也**不该**变脏。
        // 变脏会更坏：用户会被引去点一次 Save，而那次保存什么也没改。
        QCOMPARE(session.leftDocument().bomWillBeWritten(), true);
        QCOMPARE(session.rightDocument().bomWillBeWritten(), true);
        QVERIFY(!session.isDirty());
        // 而且这件事必须在**界面上**看得见——不写的话，用户按了「不写入 BOM」
        // 又看到文件头还有它，只能判断成这个功能坏了。
        auto *metadata = widget->findChild<QLabel *>(QStringLiteral("leftMetadata"));
        QVERIFY(metadata);
        QVERIFY2(metadata->text().contains(QStringLiteral("does not apply")),
                 qPrintable(metadata->text()));
        // 右侧是同一件事的对照：它也带 BOM，也一样降级。
        auto *rightMetadata = widget->findChild<QLabel *>(QStringLiteral("rightMetadata"));
        QVERIFY(rightMetadata);
        QVERIFY2(rightMetadata->text().contains(QStringLiteral("does not apply")),
                 qPrintable(rightMetadata->text()));

        // UTF-8 那一侧同一句话**不**出现：策略在那里做得到。
        // 两侧都要切回 Preserve，否则左侧那句提示会因为「策略做不到」
        // 之外的另一个原因（编码仍是编码的）留着，这条对照就失去意义。
        session.setBomSavePolicy(true, Text::BomSavePolicy::Preserve);
        session.setBomSavePolicy(false, Text::BomSavePolicy::Preserve);
        const QString plain = directory.filePath("plain.txt");
        const QString other = directory.filePath("other.txt");
        writeFile(plain, QByteArray::fromHex("efbbbf61"));
        writeFile(other, QByteArray::fromHex("efbbbf62"));
        QVERIFY(session.setPaths(plain, other));
        QVERIFY(!session.isDirty());
        QVERIFY2(!metadata->text().contains(QStringLiteral("does not apply")),
                 qPrintable(metadata->text()));
        QVERIFY2(!rightMetadata->text().contains(QStringLiteral("does not apply")),
                 qPrintable(rightMetadata->text()));
    }

    void bomPolicyComboFollowsThePolicyTable()
    {
        QTemporaryDir directory;
        const QString left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        writeFile(left, QByteArray::fromHex("efbbbf61")); writeFile(right, QByteArray("a"));
        TextCompareSession session(left, right);
        QVERIFY(session.open());
        QScopedPointer<QWidget> widget(session.createWidget());
        auto *combo = widget->findChild<QComboBox *>(QStringLiteral("bomPolicy"));
        QVERIFY2(combo, "TXT-015 第 1 条要求的策略选择入口必须存在——规格写的住所是"
                        "会话设置的格式页，那张页尚未落地，因此它落在比较规则这一排");
        // 下拉里第 i 行显示的文案必须**就是**策略表第 i 项的文案。
        // 与空白模式那处同一条纪律：文案与取值脱钩时，值那条路照样对得上，
        // 只有用户看到的字变了，任何用例都不会红。
        const QVector<Text::BomPolicy> policies = Text::availableBomPolicies();
        QCOMPARE(combo->count(), policies.size());
        for (int i = 0; i < policies.size(); ++i)
            QCOMPARE(combo->itemText(i), Text::bomPolicyLabel(policies.at(i)));
        // 出厂选中项必须落在默认档上（否则界面显示的档与引擎在用的档不是同一个）。
        QCOMPARE(policies.at(combo->currentIndex()), Text::defaultBomPolicy());

        // 用户选一项 ⇒ 真的改了比较规则与结论。
        const int difference = policies.indexOf(Text::BomPolicy::TreatAsDifference);
        QVERIFY(difference >= 0);
        combo->setCurrentIndex(difference);
        QCOMPARE(session.comparisonOptions().bomPolicy, Text::BomPolicy::TreatAsDifference);
        QCOMPARE(session.conclusion(), Text::Conclusion::Different);

        // 会话把选项改回别处（例如恢复了一份会话文件）⇒ 下拉必须跟着回去。
        Text::CompareOptions options = session.comparisonOptions();
        options.bomPolicy = Text::BomPolicy::Ignore;
        session.setComparisonOptions(options);
        QCOMPARE(combo->currentIndex(), policies.indexOf(Text::BomPolicy::Ignore));
        QCOMPARE(session.conclusion(), Text::Conclusion::RuleIdentical);
    }
};
QTEST_MAIN(TextViewTests)
#include "tst_textview.moc"
