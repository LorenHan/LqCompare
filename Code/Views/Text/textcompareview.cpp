#include "textcompareview.h"
#include "intraline.h"
#include "linesimilarity.h"
#include "textcomparesession.h"
#include "confirmedsavepath.h"
#include "saveapproval.h"
#include "edittools.h"

#include <QAbstractTableModel>
#include <QCache>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QTableView>
#include <QTextBlock>
#include <QTextOption>
#include <QVBoxLayout>

namespace LqCompare {
namespace {
class Gutter : public QWidget {
public:
    explicit Gutter(TextPane *pane) : QWidget(pane), m_pane(pane) {}
    void paintEvent(QPaintEvent *event) override { m_pane->paintGutter(event); }
private:
    TextPane *m_pane;
};
QColor colorFor(Text::Change change, bool left)
{
    switch (change) {
    case Text::Change::Insert: return left ? QColor(239, 241, 244) : QColor(218, 246, 224);
    case Text::Change::Delete: return left ? QColor(253, 221, 221) : QColor(239, 241, 244);
    case Text::Change::Replace: return QColor(255, 238, 194);
    case Text::Change::Ignored: return QColor(237, 240, 246);
    case Text::Change::Equal: return {};
    }
    return {};
}
QString displayLine(QString text)
{
    // QTextDocument treats these Unicode characters as document separators.
    // Show their presence without introducing fictitious comparison rows.
    text.replace(QChar(0x2028), QChar(0x21b5));
    text.replace(QChar(0x2029), QChar(0x00b6));
    return text;
}
// 下拉里第 index 行对应哪一个模式。查到表外（下拉与表脱节）时退到默认模式，
// 并让调用方拿到它——界面不允许产生一个引擎不认识的空白模式。
Text::Whitespace whitespaceAt(int index)
{
    const QVector<Text::Whitespace> modes = Text::availableWhitespaces();
    if (index < 0 || index >= modes.size()) return Text::defaultWhitespace();
    return modes.at(index);
}
int whitespaceIndexOf(Text::Whitespace mode)
{
    const int index = Text::availableWhitespaces().indexOf(mode);
    return index < 0 ? 0 : index;
}
// BOM 策略同一套做法：下拉按 `availableBomPolicies()` 铺、按同一张表读回。
// 与空白模式那两处一样，序号不参与任何判定。
Text::BomPolicy bomPolicyAt(int index)
{
    const QVector<Text::BomPolicy> policies = Text::availableBomPolicies();
    if (index < 0 || index >= policies.size()) return Text::defaultBomPolicy();
    return policies.at(index);
}
int bomPolicyIndexOf(Text::BomPolicy policy)
{
    const int index = Text::availableBomPolicies().indexOf(policy);
    return index < 0 ? 0 : index;
}
Text::BomSavePolicy bomSavePolicyAt(int index)
{
    const QVector<Text::BomSavePolicy> policies = Text::availableBomSavePolicies();
    if (index < 0 || index >= policies.size()) return Text::defaultBomSavePolicy();
    return policies.at(index);
}
int bomSavePolicyIndexOf(Text::BomSavePolicy policy)
{
    const int index = Text::availableBomSavePolicies().indexOf(policy);
    return index < 0 ? 0 : index;
}
}

// 单个空白模式的界面文案。
//
// 写成 `switch` 而不是一张与枚举平行的字符串数组，是为了让「枚举与文案错位」变成
// 构建期问题：加第四个模式时 `-Wswitch` 会在这里报警，而并行数组只会静默错位
// ——那正是这一整块（下拉的铺法 + 读回）从原来「按序号」改成「按表」要防的事。
//
// `tr` 要写限定名：这里是类外定义，类内那个静态 `tr` 不在作用域里。
QString TextCompareView::whitespaceLabel(Text::Whitespace mode)
{
    switch (mode) {
    case Text::Whitespace::Exact: return TextCompareView::tr("Exact whitespace");
    case Text::Whitespace::IgnoreChanges: return TextCompareView::tr("Ignore whitespace changes");
    case Text::Whitespace::IgnoreAll: return TextCompareView::tr("Ignore all whitespace");
    }
    return TextCompareView::tr("Exact whitespace");
}

// 主窗格和修改列表共用同一组字符边界，只计算可见行，滚动时复用最近的结果。
class ModifiedLinesModel : public QAbstractTableModel {
public:
    ModifiedLinesModel(TextCompareSession *session, QObject *parent)
        : QAbstractTableModel(parent), m_session(session) {}

    void refresh()
    {
        beginResetModel();
        m_cache.clear();
        m_count = m_session->modifiedRows().size();
        endResetModel();
    }
    int rowCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : m_count; }
    int columnCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : 4; }
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole) return {};
        switch (section) {
        case 0: return tr("Left line");
        case 1: return tr("Before");
        case 2: return tr("Right line");
        case 3: return tr("After");
        }
        return {};
    }
    const Text::InlineResult &changesAt(int alignedRow) const
    {
        if (auto *found = m_cache.object(alignedRow)) return *found;
        const auto &row = m_session->comparison().rows.at(alignedRow);
        auto *result = new Text::InlineResult(Text::inlineChanges(
            m_session->leftDocument().lines().at(row.leftLine).text,
            m_session->rightDocument().lines().at(row.rightLine).text));
        m_cache.insert(alignedRow, result);
        return *result;
    }
    QVariant data(const QModelIndex &index, int role) const override
    {
        if (!index.isValid() || role != Qt::DisplayRole) return {};
        const int aligned = m_session->modifiedRows().at(index.row());
        const auto &row = m_session->comparison().rows.at(aligned);
        if (index.column() == 0) return row.leftLine + 1;
        if (index.column() == 2) return row.rightLine + 1;
        const bool left = index.column() == 1;
        const auto &line = left ? m_session->leftDocument().lines().at(row.leftLine)
                                : m_session->rightDocument().lines().at(row.rightLine);
        const auto &diff = changesAt(aligned);
        QStringList parts;
        if (diff.limited) parts << tr("Approx.");
        for (const auto &change : diff.changes) {
            const int start = left ? change.leftStart : change.rightStart;
            const int length = left ? change.leftLength : change.rightLength;
            QString value = length ? displayLine(line.text.mid(start, length)) : QStringLiteral("∅");
            value.replace(QLatin1Char(' '), QChar(0x00b7));
            value.replace(QLatin1Char('\t'), QChar(0x2192));
            parts << tr("Col %1  %2").arg(start + 1).arg(value);
        }
        if (m_session->lineEndingDiffers(row)) {
            switch (line.eol) {
            case Text::Eol::CRLF: parts << QStringLiteral("CRLF"); break;
            case Text::Eol::LF: parts << QStringLiteral("LF"); break;
            case Text::Eol::CR: parts << QStringLiteral("CR"); break;
            case Text::Eol::None: parts << tr("No newline"); break;
            }
        }
        return parts.join(QStringLiteral("    |    "));
    }

private:
    TextCompareSession *m_session;
    int m_count = 0;
    mutable QCache<int, Text::InlineResult> m_cache{256};
};

TextPane::TextPane(QWidget *parent) : QPlainTextEdit(parent), m_gutter(new Gutter(this))
{
    setReadOnly(true);
    // Comparison panes remain read-only: the separate Edit command owns changes.
    // Enable native caret movement and keyboard selection/Copy, exactly as in Merge.
    setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    setLineWrapMode(QPlainTextEdit::NoWrap);
    setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    setTabStopDistance(fontMetrics().horizontalAdvance(QLatin1Char(' ')) * 4);
    connect(this, &QPlainTextEdit::blockCountChanged, this, [this] { updateGutter(); });
    connect(this, &QPlainTextEdit::updateRequest, this, [this](const QRect &, int) { m_gutter->update(); });
    updateGutter();
}

void TextPane::setLineNumbers(const QVector<int> &numbers, const QHash<int, QString> &clipboardSources)
{
    m_numbers = numbers;
    m_clipboardSources = clipboardSources;
    updateGutter();
}
void TextPane::updateGutter()
{
    int largest = 1;
    for (int number : m_numbers) largest = qMax(largest, number + 1);
    m_gutterWidth = 18 + fontMetrics().horizontalAdvance(QString::number(largest));
    setViewportMargins(m_gutterWidth, 0, 0, 0);
    const QRect rect = contentsRect();
    m_gutter->setGeometry(rect.left(), rect.top(), m_gutterWidth, rect.height());
    m_gutter->update();
}
void TextPane::resizeEvent(QResizeEvent *event)
{
    QPlainTextEdit::resizeEvent(event);
    updateGutter();
    emit viewportResized();
}
void TextPane::focusInEvent(QFocusEvent *event) { QPlainTextEdit::focusInEvent(event); emit activated(); }
QMimeData *TextPane::createMimeDataFromSelection() const
{
    const QTextCursor cursor = textCursor();
    if (!cursor.hasSelection() || m_numbers.size() != document()->blockCount())
        return QPlainTextEdit::createMimeDataFromSelection();

    const int start = cursor.selectionStart(), end = cursor.selectionEnd();
    QTextBlock block = document()->findBlock(start);
    auto special = block;
    while (special.isValid() && special.position() <= end
           && m_numbers.at(special.blockNumber()) >= 0 && !m_clipboardSources.contains(special.blockNumber()))
        special = special.next();
    if (!special.isValid() || special.position() > end)
        return QPlainTextEdit::createMimeDataFromSelection();

    QStringList lines;
    for (; block.isValid() && block.position() <= end; block = block.next()) {
        if (m_numbers.at(block.blockNumber()) < 0) continue;
        // 对齐占位没有原文行号；真实空行仍占选区中的一行。
        // 显示替代符与原字符同为一个 UTF-16 单元，按原文切片，不反向猜替代符。
        const auto original = m_clipboardSources.constFind(block.blockNumber());
        const QString line = original == m_clipboardSources.cend() ? block.text() : original.value();
        const int from = qBound(0, start - block.position(), line.size());
        const int to = qBound(0, end - block.position(), line.size());
        lines.append(line.mid(from, to - from));
    }

    auto *data = new QMimeData;
    data->setText(lines.join(QLatin1Char('\n')));
    return data;
}

void TextPane::paintGutter(QPaintEvent *event)
{
    QPainter painter(m_gutter);
    painter.fillRect(event->rect(), palette().alternateBase());
    auto numberColor = palette().color(QPalette::Text);
    numberColor.setAlpha(180);
    painter.setPen(numberColor);
    QTextBlock block = firstVisibleBlock();
    while (block.isValid()) {
        const QRectF geometry = blockBoundingGeometry(block).translated(contentOffset());
        if (geometry.top() > event->rect().bottom()) break;
        if (geometry.bottom() >= event->rect().top()) {
            const int number = block.blockNumber();
            if (number < m_numbers.size() && m_numbers[number] >= 0)
                painter.drawText(0, qRound(geometry.top()), m_gutterWidth - 7, fontMetrics().height(),
                                 Qt::AlignRight, QString::number(m_numbers[number] + 1));
        }
        block = block.next();
    }
}

TextCompareView::TextCompareView(TextCompareSession *session, QWidget *parent)
    : QWidget(parent), m_session(session)
{
    setObjectName(QStringLiteral("textCompareView"));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 6, 8, 6);
    auto *toolbar = new QHBoxLayout;
    const auto command = [this, toolbar](const QString &label, const QString &name, auto callback) {
        auto *button = new QPushButton(label, this);
        button->setObjectName(name);
        toolbar->addWidget(button);
        connect(button, &QPushButton::clicked, this, callback);
        return button;
    };
    command(tr("Compare"), QStringLiteral("compareFiles"), [this] {
        QString error;
        // 初次打开失败后 setPaths 只暂存路径；重试还需要真正打开会话。
        if (!m_session->setPaths(m_paths[0]->text(), m_paths[1]->text(), &error)
            || (m_session->state() != CompareSession::State::Open && !m_session->open(&error))) {
            showError(error);
            return;
        }
        // 只有明确提交后，才把等价的输入写法替换为实际打开的路径。
        const QString opened[] = {m_session->leftPath(), m_session->rightPath()};
        for (int side = 0; side < 2; ++side)
            if (m_paths[side]->text() != opened[side]) m_paths[side]->setText(opened[side]);
    });
    command(tr("First"), QStringLiteral("firstDifference"), [session] { session->firstDifference(); });
    command(tr("Previous"), QStringLiteral("previousDifference"), [session] { session->previousDifference(); });
    command(tr("Next"), QStringLiteral("nextDifference"), [session] { session->nextDifference(); });
    command(tr("Last"), QStringLiteral("lastDifference"), [session] { session->lastDifference(); });
    m_copyToRight = command(tr("Copy →"), QStringLiteral("copyToRight"), [this] {
        QString error; if (!m_session->copyDifference(true, &error)) showError(error);
    });
    m_copyToRight->setToolTip(tr("Copy the selected difference into the right buffer. Save writes it to disk."));
    m_copyToLeft = command(tr("← Copy"), QStringLiteral("copyToLeft"), [this] {
        QString error; if (!m_session->copyDifference(false, &error)) showError(error);
    });
    m_copyToLeft->setToolTip(tr("Copy the selected difference into the left buffer. Save writes it to disk."));
    m_undo = command(tr("Undo"), QStringLiteral("undoText"), [session] { session->undo(); });
    m_redo = command(tr("Redo"), QStringLiteral("redoText"), [session] { session->redo(); });
    auto *findButton = command(tr("Find…"), QStringLiteral("findText"), [session] { session->findText(); });
    findButton->setToolTip(tr("Find text in the active file. Default shortcuts: F3 for the next match, Shift+F3 for the previous match."));
    toolbar->addStretch();
    auto *showWhitespace = new QCheckBox(tr("Show whitespace"), this);
    showWhitespace->setObjectName(QStringLiteral("showWhitespace"));
    showWhitespace->setToolTip(tr("Show spaces and tabs in both panes without changing the comparison or file contents."));
    toolbar->addWidget(showWhitespace);
    auto *linkHorizontal = new QCheckBox(tr("Link horizontal scroll"), this);
    linkHorizontal->setObjectName(QStringLiteral("syncHorizontalScroll"));
    linkHorizontal->setToolTip(tr("Scroll both text panes horizontally together. Turn off to scroll them independently."));
    toolbar->addWidget(linkHorizontal);
    layout->addLayout(toolbar);

    auto *rules = new QHBoxLayout;
    m_ignoreCase = new QCheckBox(tr("Ignore case"), this);
    m_ignoreCase->setObjectName(QStringLiteral("ignoreCase"));
    m_ignoreEol = new QCheckBox(tr("Ignore line endings"), this);
    m_ignoreFinal = new QCheckBox(tr("Ignore final newline"), this);
    m_alignSimilar = new QCheckBox(tr("Align similar lines"), this);
    m_alignSimilar->setObjectName(QStringLiteral("alignSimilarLines"));
    m_similarity = new QSpinBox(this);
    m_similarity->setObjectName(QStringLiteral("similarityThreshold"));
    // 上界取 `MaximumSimilarity` 而不是写死 100：规格说「阈值可配置（0–100）」，
    // 而 100 这个数在引擎里有一个名字。写死一处、改另一处就是两个答案。
    m_similarity->setRange(0, Text::MaximumSimilarity);
    m_similarity->setSuffix(tr("%"));
    m_similarity->setToolTip(tr("Two lines count as a modification when they are at least this similar."));
    m_whitespace = new QComboBox(this);
    m_whitespace->setObjectName(QStringLiteral("whitespace"));
    // 下拉的内容来自模式表，不在这里写死三行文案：文案与枚举的对应关系写死过一次
    // 就是一份隐式的第二事实来源（见 `textdiff.h` 里 `WhitespaceDescriptor` 的说明）。
    for (Text::Whitespace mode : Text::availableWhitespaces())
        m_whitespace->addItem(whitespaceLabel(mode));
    rules->addWidget(m_ignoreCase);
    rules->addWidget(m_whitespace);
    rules->addWidget(m_ignoreEol);
    rules->addWidget(m_ignoreFinal);
    // BOM 策略（TXT-015 第 1 条）。规格写的入口是「会话设置 → 格式中的 BOM 相关项」，
    // 而那张设置页（`OPT-007`）还没落地——与 `DIR-003` 的档位下拉、`DIR-012` 的
    // 配色下拉同一处置：把它放在**离它最近、且已经存在**的界面上（这里与其余
    // 比较规则同排），等设置页落地时再搬。这样本轮不必为了一个下拉去落一张设置页，
    // 也不会把这条规则塞进 `general` 另起一个与规格无关的键。
    m_bomPolicy = new QComboBox(this);
    m_bomPolicy->setObjectName(QStringLiteral("bomPolicy"));
    m_bomPolicy->setToolTip(tr("Whether a byte order mark counts as a difference. "
                               "\"By encoding\" ignores a redundant UTF-8 BOM but counts "
                               "a UTF-16/UTF-32 byte order mark."));
    for (Text::BomPolicy policy : Text::availableBomPolicies())
        m_bomPolicy->addItem(Text::bomPolicyLabel(policy));
    rules->addWidget(m_bomPolicy);
    rules->addWidget(m_alignSimilar);
    rules->addWidget(m_similarity);
    auto *advanced = new QPushButton(tr("Rules"), this);
    advanced->setObjectName(QStringLiteral("textAdvancedRules"));
    auto *menu = new QMenu(advanced);
    advanced->setMenu(menu);
    auto *patience = menu->addAction(tr("Patience alignment"));
    patience->setCheckable(true);
    connect(patience, &QAction::triggered, session, [session](bool enabled) {
        auto options = session->comparisonOptions();
        options.alignment = enabled ? Text::Alignment::Patience : Text::Alignment::Myers;
        session->setComparisonOptions(options);
    });
    menu->addSeparator();
    const auto addRule = [menu, session](const QString &label, Text::ReplacementRule rule) {
        auto *action = menu->addAction(label);
        action->setObjectName(QString::fromLatin1(Text::replacementRuleIdentifier(rule)));
        action->setCheckable(true);
        connect(action, &QAction::triggered, session, [session, rule](bool enabled) {
            auto options = session->comparisonOptions();
            options.replacements.setEnabled(rule, enabled);
            session->setComparisonOptions(options);
        });
        connect(menu, &QMenu::aboutToShow, session, [session, action, rule] {
            action->setChecked(session->comparisonOptions().replacements.isEnabled(rule));
        });
    };
    addRule(tr("Ignore list numbering"), Text::ReplacementRule::LeadingNumber);
    addRule(tr("Ignore dates and timestamps"), Text::ReplacementRule::DateTime);
    addRule(tr("Ignore GUIDs"), Text::ReplacementRule::Guid);
    addRule(tr("Ignore 0x addresses"), Text::ReplacementRule::HexAddress);
    menu->addSeparator();
    menu->addAction(tr("Reset comparison rules"), session, [session] {
        session->setComparisonOptions(Text::CompareOptions());
    });
    const auto syncRules = [session, patience, advanced] {
        const auto options = session->comparisonOptions();
        patience->setChecked(options.alignment == Text::Alignment::Patience);
        const int count = options.replacements.enabledRules().size() + int(patience->isChecked());
        advanced->setText(count ? tr("Rules (%1)").arg(count) : tr("Rules"));
    };
    connect(session, &TextCompareSession::comparisonChanged, advanced, syncRules);
    syncRules();
    rules->addWidget(advanced);
    rules->addStretch();
    layout->addLayout(rules);
    const auto optionsChanged = [this] {
        auto options = m_session->comparisonOptions();
        options.ignoreCase = m_ignoreCase->isChecked();
        options.ignoreEol = m_ignoreEol->isChecked();
        options.ignoreFinalNewline = m_ignoreFinal->isChecked();
        options.whitespace = whitespaceAt(m_whitespace->currentIndex());
        options.alignSimilarLines = m_alignSimilar->isChecked();
        options.similarityThreshold = m_similarity->value();
        options.bomPolicy = bomPolicyAt(m_bomPolicy->currentIndex());
        m_session->setComparisonOptions(options);
    };
    connect(m_ignoreCase, &QCheckBox::toggled, this, optionsChanged);
    connect(m_ignoreEol, &QCheckBox::toggled, this, optionsChanged);
    connect(m_ignoreFinal, &QCheckBox::toggled, this, optionsChanged);
    connect(m_whitespace, QOverload<int>::of(&QComboBox::currentIndexChanged), this, optionsChanged);
    connect(m_bomPolicy, QOverload<int>::of(&QComboBox::currentIndexChanged), this, optionsChanged);
    connect(m_alignSimilar, &QCheckBox::toggled, this, optionsChanged);
    connect(m_similarity, QOverload<int>::of(&QSpinBox::valueChanged), this, optionsChanged);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setObjectName(QStringLiteral("textSplitter"));
    splitter->addWidget(makeSide(true));
    splitter->addWidget(makeSide(false));
    splitter->setChildrenCollapsible(false);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 1);
    layout->addWidget(splitter, 1);
    connect(linkHorizontal, &QCheckBox::toggled, this, [this](bool enabled) {
        m_linkHorizontalScroll = enabled;
        if (enabled) {
            // The last focused text pane, not the checkbox, determines the
            // initial position when the user explicitly links independent panes.
            m_horizontalScrollSource = m_activeSide;
            syncHorizontalScroll(m_horizontalScrollSource);
        }
    });
    connect(showWhitespace, &QCheckBox::toggled, this, [this](bool visible) {
        const int vertical[] = {m_panes[0]->verticalScrollBar()->value(), m_panes[1]->verticalScrollBar()->value()};
        const int horizontal[] = {m_panes[0]->horizontalScrollBar()->value(), m_panes[1]->horizontalScrollBar()->value()};
        // This is only a display option. Preserve the existing layout flags,
        // cursor selections, and the two scroll positions during relayout.
        const QScopedValueRollback<bool> scrolling(m_scrolling, true);
        const QScopedValueRollback<bool> horizontalLayout(m_linkingHorizontalScroll, true);
        for (TextPane *pane : m_panes) {
            auto option = pane->document()->defaultTextOption();
            auto flags = option.flags();
            flags.setFlag(QTextOption::ShowTabsAndSpaces, visible);
            option.setFlags(flags);
            pane->document()->setDefaultTextOption(option);
            pane->viewport()->update();
        }
        for (int side = 0; side < 2; ++side) {
            m_panes[side]->verticalScrollBar()->setValue(vertical[side]);
            m_panes[side]->horizontalScrollBar()->setValue(horizontal[side]);
        }
    });
    auto *review = new QHBoxLayout;
    m_focusEdits = new QCheckBox(tr("Focus edits"), this);
    m_focusEdits->setObjectName(QStringLiteral("focusModifications"));
    m_focusEdits->setToolTip(tr("Review and copy one modified line at a time. F7 and F8 skip additions and deletions."));
    m_lineCounts = new QLabel(this);
    m_lineCounts->setObjectName(QStringLiteral("textLineCounts"));
    review->addWidget(m_focusEdits);
    review->addWidget(m_lineCounts);
    m_moveNumber = new QSpinBox(this);
    m_moveNumber->setObjectName(QStringLiteral("moveNumber"));
    m_moveNumber->setPrefix(tr("Move "));
    m_moveNumber->setToolTip(tr("Locations of matching text in deleted and inserted lines. Line endings may differ."));
    m_moveNumber->setKeyboardTracking(false);
    m_moveSource = new QPushButton(this);
    m_moveSource->setObjectName(QStringLiteral("moveSource"));
    m_moveTarget = new QPushButton(this);
    m_moveTarget->setObjectName(QStringLiteral("moveTarget"));
    review->addWidget(m_moveNumber);
    review->addWidget(m_moveSource);
    review->addWidget(m_moveTarget);
    connect(m_moveNumber, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] {
        refreshMoveButtons();
        showMove(true);
    });
    connect(m_moveSource, &QPushButton::clicked, this, [this] { showMove(true); });
    connect(m_moveTarget, &QPushButton::clicked, this, [this] { showMove(false); });
    review->addStretch();
    layout->addLayout(review);
    m_modifications = new QTableView(this);
    m_modifications->setObjectName(QStringLiteral("modifiedLines"));
    m_modifications->setAccessibleName(tr("Modified lines"));
    m_modifications->setToolTip(tr("Select a row to review the original text. Columns use UTF-16 positions. "
                                  "∅ marks an empty span. A dot marks a space and an arrow marks a tab."));
    m_modifiedLines = new ModifiedLinesModel(session, m_modifications);
    m_modifications->setModel(m_modifiedLines);
    m_modifications->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_modifications->setSelectionMode(QAbstractItemView::SingleSelection);
    m_modifications->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_modifications->setWordWrap(false);
    m_modifications->setAlternatingRowColors(true);
    m_modifications->verticalHeader()->hide();
    m_modifications->verticalHeader()->setDefaultSectionSize(fontMetrics().height() + 8);
    m_modifications->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_modifications->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    m_modifications->setMaximumHeight((fontMetrics().height() + 8) * 6);
    layout->addWidget(m_modifications);
    connect(m_focusEdits, &QCheckBox::toggled, session, &TextCompareSession::setFocusModifications);
    connect(session, &TextCompareSession::focusModificationsChanged, this, &TextCompareView::refreshReview);
    connect(m_modifications, &QTableView::doubleClicked, this, [this](const QModelIndex &index) {
        locate(index.row());
    });
    connect(m_modifications->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, [this](const QModelIndex &current) {
        if (current.isValid() && m_session->focusModifications()
                && current.row() != m_session->currentDifference())
            m_session->selectDifference(current.row());
    });
    m_summary = new QLabel(this);
    m_summary->setWordWrap(true);
    m_summary->setObjectName(QStringLiteral("textComparisonSummary"));
    layout->addWidget(m_summary);

    for (int side = 0; side < 2; ++side) {
        const auto updateNavigationAnchor = [this, side] {
            const int row = m_panes[side]->textCursor().blockNumber();
            m_session->setNavigationAnchor(row >= 0 && row < m_session->comparison().rows.size() ? row : -1);
            return row;
        };
        connect(m_panes[side], &TextPane::activated, this, [this, side, updateNavigationAnchor] {
            m_activeSide = side;
            // 仅切换窗格也要从该窗格的光标走，但不改变当前可合并的差异。
            updateNavigationAnchor();
        });
        auto *vertical = m_panes[side]->verticalScrollBar();
        const auto syncVertical = [this, side](int value) {
            if (m_scrolling) return;
            auto *peer = m_panes[1 - side]->verticalScrollBar();
            const int clamped = qBound(peer->minimum(), value, peer->maximum());
            if (peer->value() == clamped) return;
            const QScopedValueRollback<bool> scrolling(m_scrolling, true);
            peer->setValue(clamped);
        };
        connect(vertical, &QScrollBar::valueChanged, this, syncVertical);
        const auto paintVisible = [this] {
            if (!m_scrolling && m_session->comparison().rows.size() > 256) highlight();
        };
        connect(vertical, &QScrollBar::valueChanged, this, paintVisible);
        connect(m_panes[side], &TextPane::viewportResized, this, paintVisible);
        connect(vertical, &QScrollBar::actionTriggered, this, [vertical, syncVertical](int action) {
            if (action == QAbstractSlider::SliderNoAction
                || vertical->minimum() == vertical->maximum()) return;
            // QPlainTextEdit handles native page/track actions itself and may
            // update the vertical slider without a public valueChanged signal.
            // Relay the originating legal position without moving the source.
            syncVertical(qBound(vertical->minimum(), vertical->sliderPosition(), vertical->maximum()));
        });
        auto *horizontal = m_panes[side]->horizontalScrollBar();
        connect(horizontal, &QScrollBar::actionTriggered, this, [this, side, horizontal](int action) {
            if (!m_linkHorizontalScroll || m_linkingHorizontalScroll
                || action == QAbstractSlider::SliderNoAction
                || horizontal->minimum() == horizontal->maximum()) return;
            // A real scrollbar action can make either pane authoritative.
            // Qt may publish actionTriggered before the new value, or after
            // its own text-control handler has already applied the position.
            m_horizontalScrollSource = side;
            if (horizontal->value() == horizontal->sliderPosition())
                syncHorizontalScroll(side);
        });
        connect(horizontal, &QScrollBar::valueChanged, this, [this, side](int) {
            if (!m_linkHorizontalScroll || m_linkingHorizontalScroll
                || side != m_horizontalScrollSource) return;
            // Late range/layout changes on the shorter peer are not new user
            // gestures. Only the established source may drive the link.
            syncHorizontalScroll(side);
        });
        connect(m_panes[side], &QPlainTextEdit::cursorPositionChanged, this, [this, side, updateNavigationAnchor] {
            // Actual caret movement in the active pane may expose a new
            // horizontal region even without a scrollbar action. Neither
            // focus alone nor the peer's programmatic layout is a new source.
            if (m_linkHorizontalScroll && !m_linkingHorizontalScroll && side == m_activeSide) {
                m_horizontalScrollSource = side;
                syncHorizontalScroll(side);
            }
            const int row = updateNavigationAnchor();
            const auto &result = m_session->comparison();
            if (row < 0 || row >= result.rows.size()) return;
            const int difference = m_session->differenceIndexAtRow(row);
            if (difference >= 0 && difference != m_session->currentDifference()) {
                m_selectingText = true;
                m_session->selectDifference(difference);
                m_selectingText = false;
            }
        });
    }
    connect(session, &TextCompareSession::comparisonChanged, this, &TextCompareView::refresh);
    connect(session, &TextCompareSession::readOnlyChanged, this, &TextCompareView::refreshActions);
    connect(session, &TextCompareSession::localShortcutsChanged, this, &TextCompareView::setUseLocalShortcuts);
    connect(session, &TextCompareSession::currentDifferenceChanged, this, &TextCompareView::locate);
    const auto syncAppliedPaths = [this] {
        const QString applied[] = {m_session->leftPath(), m_session->rightPath()};
        for (int side = 0; side < 2; ++side) {
            // 只在已打开路径确实改变时更新输入框，不覆盖用户尚未提交的路径。
            if (m_appliedPaths[side] == applied[side])
                continue;
            m_appliedPaths[side] = applied[side];
            m_paths[side]->setText(applied[side]);
        }
    };
    connect(session, &TextCompareSession::pathsChanged, this, syncAppliedPaths);
    syncAppliedPaths();
    connect(session, &CompareSession::statusTextChanged, m_summary, &QLabel::setText);
    auto *next = new QShortcut(QKeySequence(Qt::Key_F8), this);
    next->setContext(Qt::WidgetWithChildrenShortcut);
    connect(next, &QShortcut::activated, session, &TextCompareSession::nextDifference);
    auto *previous = new QShortcut(QKeySequence(Qt::Key_F7), this);
    previous->setContext(Qt::WidgetWithChildrenShortcut);
    connect(previous, &QShortcut::activated, session, &TextCompareSession::previousDifference);
    auto *find = new QShortcut(QKeySequence::Find, this);
    find->setContext(Qt::WidgetWithChildrenShortcut);
    connect(find, &QShortcut::activated, this, &TextCompareView::promptFind);
    auto *findNext = new QShortcut(QKeySequence(Qt::Key_F3), this);
    findNext->setObjectName(QStringLiteral("textFindNextShortcut"));
    findNext->setContext(Qt::WidgetWithChildrenShortcut);
    findNext->setAutoRepeat(false);
    connect(findNext, &QShortcut::activated, session, &TextCompareSession::findNext);
    auto *findPrevious = new QShortcut(QKeySequence(Qt::SHIFT | Qt::Key_F3), this);
    findPrevious->setObjectName(QStringLiteral("textFindPreviousShortcut"));
    findPrevious->setContext(Qt::WidgetWithChildrenShortcut);
    findPrevious->setAutoRepeat(false);
    connect(findPrevious, &QShortcut::activated, session, &TextCompareSession::findPrevious);
    m_repeatShortcuts = {findNext, findPrevious};
    auto *undo = new QShortcut(QKeySequence::Undo, this);
    undo->setContext(Qt::WidgetWithChildrenShortcut);
    connect(undo, &QShortcut::activated, session, &TextCompareSession::undo);
    auto *redo = new QShortcut(QKeySequence::Redo, this);
    redo->setContext(Qt::WidgetWithChildrenShortcut);
    connect(redo, &QShortcut::activated, session, &TextCompareSession::redo);
    m_shortcuts = {next, previous, find, undo, redo};
    setUseLocalShortcuts(session->usesLocalShortcuts());
    refresh();
}

QWidget *TextCompareView::makeSide(bool left)
{
    const int side = left ? 0 : 1;
    auto *widget = new QWidget(this);
    auto *layout = new QVBoxLayout(widget);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *pathRow = new QHBoxLayout;
    pathRow->addWidget(new QLabel(left ? tr("Left") : tr("Right"), widget));
    m_paths[side] = new QLineEdit(widget);
    m_paths[side]->setObjectName(left ? QStringLiteral("leftPath") : QStringLiteral("rightPath"));
    m_paths[side]->setPlaceholderText(tr("Empty side, or enter a file path"));
    pathRow->addWidget(m_paths[side], 1);
    auto *browse = new QPushButton(tr("Browse…"), widget);
    connect(browse, &QPushButton::clicked, this, [this, side] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Choose text file"), m_paths[side]->text());
        if (!path.isEmpty()) m_paths[side]->setText(path);
    });
    pathRow->addWidget(browse);
    layout->addLayout(pathRow);
    auto *actions = new QHBoxLayout;
    m_edit[side] = new QPushButton(tr("Edit…"), widget);
    m_edit[side]->setObjectName(left ? QStringLiteral("editLeft") : QStringLiteral("editRight"));
    m_edit[side]->setToolTip(tr("Edit original text, without comparison padding. Apply changes to the buffer, then save."));
    connect(m_edit[side], &QPushButton::clicked, this, [this, left] { edit(left); });
    actions->addWidget(m_edit[side]);
    m_save[side] = new QPushButton(tr("Save"), widget);
    m_save[side]->setObjectName(left ? QStringLiteral("saveLeft") : QStringLiteral("saveRight"));
    connect(m_save[side], &QPushButton::clicked, this, [this, left] { save(left, false); });
    actions->addWidget(m_save[side]);
    auto *saveAs = new QPushButton(tr("Save As…"), widget);
    m_saveAs[side] = saveAs;
    saveAs->setObjectName(left ? QStringLiteral("saveAsLeft") : QStringLiteral("saveAsRight"));
    connect(saveAs, &QPushButton::clicked, this, [this, left] { save(left, true); });
    actions->addWidget(saveAs);
    auto *encoding = new QComboBox(widget);
    m_encodings[side] = encoding;
    encoding->setObjectName(left ? QStringLiteral("encodingLeft") : QStringLiteral("encodingRight"));
    encoding->addItems({tr("Decode as…"), QStringLiteral("UTF-8"), QStringLiteral("UTF-16LE"),
                       QStringLiteral("UTF-16BE"), QStringLiteral("UTF-32LE"), QStringLiteral("UTF-32BE"),
                       QStringLiteral("GB18030"), QStringLiteral("GBK"),
                       QStringLiteral("Big5"), QStringLiteral("ISO-8859-1")});
    connect(encoding, QOverload<int>::of(&QComboBox::activated), this, [this, left, encoding](int index) {
        if (!index) return;
        QString error;
        if (!m_session->setEncoding(left, encoding->itemText(index).toLatin1(), &error)) showError(error);
        encoding->setCurrentIndex(0);
    });
    actions->addWidget(encoding);
    auto *ending = new QComboBox(widget);
    m_endings[side] = ending;
    ending->setObjectName(left ? QStringLiteral("lineEndingLeft") : QStringLiteral("lineEndingRight"));
    ending->addItems({tr("Line endings…"), QStringLiteral("LF"), QStringLiteral("CRLF"), QStringLiteral("CR")});
    connect(ending, QOverload<int>::of(&QComboBox::activated), this, [this, left, ending](int index) {
        if (index) m_session->setLineEnding(left, static_cast<Text::Eol>(index));
        ending->setCurrentIndex(0);
    });
    actions->addWidget(ending);
    // 保存侧的 BOM 策略（TXT-015 第 3 条）。放在行尾下拉旁边而不是比较规则那一排：
    // 那两个是**按侧**的（每一侧的保存目的可以不同），比较规则那一排是**成对**的。
    auto *bomSave = new QComboBox(widget);
    m_bomSaves[side] = bomSave;
    bomSave->setObjectName(left ? QStringLiteral("bomSaveLeft") : QStringLiteral("bomSaveRight"));
    for (Text::BomSavePolicy policy : Text::availableBomSavePolicies())
        bomSave->addItem(Text::bomSavePolicyLabel(policy));
    bomSave->setToolTip(tr("How the byte order mark is written when this side is saved. "
                           "Removing it is impossible for UTF-16/UTF-32, where the mark "
                           "is what states the byte order."));
    connect(bomSave, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this, left](int index) {
                m_session->setBomSavePolicy(left, bomSavePolicyAt(index));
            });
    actions->addWidget(bomSave);
    actions->addStretch();
    layout->addLayout(actions);
    m_panes[side] = new TextPane(widget);
    m_panes[side]->setObjectName(left ? QStringLiteral("leftTextPane") : QStringLiteral("rightTextPane"));
    layout->addWidget(m_panes[side], 1);
    m_metadata[side] = new QLabel(widget);
    // 与路径框、窗格、编码下拉同样的处置：给一个稳定的对象名，
    // 「这一行写了什么」才验得到。元数据行是 BOM 保存策略见不到效果时
    // 唯一的解释出口，它必须有名字。
    m_metadata[side]->setObjectName(left ? QStringLiteral("leftMetadata")
                                         : QStringLiteral("rightMetadata"));
    m_metadata[side]->setWordWrap(true);
    layout->addWidget(m_metadata[side]);
    return widget;
}

void TextCompareView::syncHorizontalScroll(int source)
{
    const QScopedValueRollback<bool> linking(m_linkingHorizontalScroll, true);
    // The peer clamps to its own legal range. Suppress its synchronous reverse
    // callback so that the source retains its full range.
    m_panes[1 - source]->horizontalScrollBar()->setValue(m_panes[source]->horizontalScrollBar()->value());
}

void TextCompareView::refreshMoveButtons()
{
    const bool visible = !m_session->focusModifications() && !m_moves.sections.isEmpty();
    m_moveNumber->setVisible(visible);
    m_moveSource->setVisible(visible);
    m_moveTarget->setVisible(visible);
    if (!visible) return;
    const auto &section = m_moves.sections.at(m_moveNumber->value() - 1);
    const auto &rows = m_session->comparison().rows;
    const auto range = [&](int start) {
        if (section.count == 1) return QString::number(start + 1);
        return tr("%1–%2").arg(start + 1).arg(start + section.count);
    };
    m_moveSource->setText(tr("From L%1").arg(range(rows.at(section.fromRow).leftLine)));
    m_moveTarget->setText(tr("To R%1").arg(range(rows.at(section.toRow).rightLine)));
}

void TextCompareView::showMove(bool source)
{
    if (m_session->focusModifications() || m_moves.sections.isEmpty()) return;
    const auto &section = m_moves.sections.at(m_moveNumber->value() - 1);
    const int row = source ? section.fromRow : section.toRow;
    m_session->previewRow(row);
    m_activeSide = source ? 0 : 1;
    for (TextPane *pane : m_panes) {
        const QSignalBlocker blocker(pane);
        pane->setTextCursor(QTextCursor(pane->document()->findBlockByNumber(row)));
        pane->centerCursor();
    }
    m_session->setStatusText(tr("Move %1 of %2 • %3 line(s) • %4 → %5 • Select a difference before copying")
                             .arg(m_moveNumber->value()).arg(m_moves.sections.size()).arg(section.count)
                             .arg(m_moveSource->text(), m_moveTarget->text()));
    highlight();
}

void TextCompareView::refreshReview()
{
    const QSignalBlocker focusBlocker(m_focusEdits);
    const bool focused = m_session->focusModifications();
    m_focusEdits->setChecked(focused);
    refreshMoveButtons();
    m_modifications->setVisible(focused && m_modifiedLines->rowCount() > 0);
    selectModifiedRow(m_session->currentDifference());
    m_copyToLeft->setText(focused ? tr("← Copy line") : tr("← Copy"));
    m_copyToRight->setText(focused ? tr("Copy line →") : tr("Copy →"));
}

void TextCompareView::refresh()
{
    const QScopedValueRollback<bool> scrolling(m_scrolling, true);
    m_modifiedLines->refresh();
    m_moves = Text::findMoves(m_session->comparison(), m_session->leftDocument().lines(),
                             m_session->rightDocument().lines());
    const QSignalBlocker moveBlocker(m_moveNumber);
    m_moveNumber->setRange(1, qMax(1, m_moves.sections.size()));
    m_moveNumber->setSuffix(tr(" of %1").arg(m_moves.sections.size()));
    m_moveNumber->setValue(1);
    refreshReview();
    int inserted = 0, deleted = 0;
    for (const auto &block : m_session->comparison().blocks) {
        if (block.change == Text::Change::Insert) inserted += block.rightCount;
        if (block.change == Text::Change::Delete) deleted += block.leftCount;
    }
    m_lineCounts->setText(tr("%1 modified   •   %2 inserted   •   %3 deleted")
                          .arg(m_modifiedLines->rowCount()).arg(inserted).arg(deleted));
    if (m_moves.lineCount)
        m_lineCounts->setText(m_lineCounts->text() + tr("   (%1 moved)").arg(m_moves.lineCount));
    // Rebuilding documents can temporarily reset ranges and scrollbar values.
    // Preserve both pane offsets while laying out, then intentionally restore
    // the link from the last real source's current legal position.
    const QScopedValueRollback<bool> horizontalLayout(m_linkingHorizontalScroll, true);
    const QSignalBlocker b1(m_ignoreCase), b2(m_ignoreEol), b3(m_ignoreFinal), b4(m_whitespace),
        b5(m_alignSimilar), b6(m_similarity), b7(m_bomPolicy);
    const auto options = m_session->comparisonOptions();
    m_ignoreCase->setChecked(options.ignoreCase);
    m_ignoreEol->setChecked(options.ignoreEol);
    m_ignoreFinal->setChecked(options.ignoreFinalNewline);
    m_whitespace->setCurrentIndex(whitespaceIndexOf(options.whitespace));
    m_bomPolicy->setCurrentIndex(bomPolicyIndexOf(options.bomPolicy));
    m_alignSimilar->setChecked(options.alignSimilarLines);
    m_similarity->setValue(Text::clampSimilarityThreshold(options.similarityThreshold));
    // 关掉总开关时阈值没有任何作用，把它一起禁用——留着可改会让人以为「调了阈值
    // 却没反应」，而那正是这个功能最容易被误判成坏掉的方式。
    m_similarity->setEnabled(options.alignSimilarLines);
    const bool samePair = m_displayedPaths[0] == m_appliedPaths[0]
        && m_displayedPaths[1] == m_appliedPaths[1];
    for (int side = 0; side < 2; ++side) {
        const auto &document = side == 0 ? m_session->leftDocument() : m_session->rightDocument();
        // 保存策略下拉要在**屏蔽信号**的情况下铺：`setCurrentIndex()` 会发
        // `currentIndexChanged`，那个槽会回调 `setBomSavePolicy()` 再触发一次
        // `comparisonChanged` → `refresh()`。不屏蔽就是一次「刷新触发刷新」，
        // 而且会在用户没动过手的情况下把设置写一遍。
        const QSignalBlocker savePolicyBlocker(m_bomSaves[side]);
        m_bomSaves[side]->setCurrentIndex(bomSavePolicyIndexOf(m_session->bomSavePolicy(side == 0)));
        QStringList content;
        QVector<int> numbers;
        QHash<int, QString> clipboardSources;
        bool hasNonbreakingSpace = false;
        for (const auto &row : m_session->comparison().rows) {
            const int line = side == 0 ? row.leftLine : row.rightLine;
            numbers.append(line);
            if (line < 0) {
                content.append(QString());
                continue;
            }
            const auto &sourceLine = document.lines()[line].text;
            const QString display = displayLine(sourceLine);
            // Qt 默认纯文本复制会把不间断空格替换成普通空格。
            const bool containsNonbreakingSpace = sourceLine.contains(QChar(0x00a0));
            hasNonbreakingSpace |= containsNonbreakingSpace;
            if (display != sourceLine || containsNonbreakingSpace)
                clipboardSources.insert(numbers.size() - 1, sourceLine);
            content.append(display);
        }
        const int position = m_panes[side]->verticalScrollBar()->value();
        const int horizontal = m_panes[side]->horizontalScrollBar()->value();
        m_hasNonbreakingSpace[side] = hasNonbreakingSpace;
        const QSignalBlocker paneBlocker(m_panes[side]);
        // 规则没有改变对齐文本或原文行映射时，不重建文档，保留光标和选择。
        const auto *paneDocument = m_panes[side]->document();
        bool unchanged = samePair && m_panes[side]->lineNumbers() == numbers
            && paneDocument->blockCount() == content.size();
        for (QTextBlock block = paneDocument->firstBlock(); unchanged && block.isValid(); block = block.next())
            unchanged = block.text() == content.at(block.blockNumber());
        if (!unchanged) {
            int anchorRow = -1, anchorColumn = 0, caretRow = -1, caretColumn = 0;
            auto *pane = m_panes[side];
            if (samePair && m_session->isRefreshingRules()) {
                const auto cursor = pane->textCursor();
                const auto oldNumbers = pane->lineNumbers();
                // 对齐重排时按原文行号和列恢复选区两端，不把占位行当成原文。
                const auto map = [&](int position, int &row, int &column) {
                    const auto block = paneDocument->findBlock(position);
                    if (!block.isValid()) return;
                    const int original = oldNumbers.value(block.blockNumber(), -1);
                    if (original < 0) return;
                    row = numbers.indexOf(original);
                    column = position - block.position();
                };
                map(cursor.anchor(), anchorRow, anchorColumn);
                map(cursor.position(), caretRow, caretColumn);
            }
            pane->setPlainText(content.join(QLatin1Char('\n')));
            if (anchorRow >= 0 && caretRow >= 0) {
                const auto anchor = paneDocument->findBlockByNumber(anchorRow);
                const auto caret = paneDocument->findBlockByNumber(caretRow);
                if (anchor.isValid() && caret.isValid()) {
                    QTextCursor restored(anchor);
                    restored.setPosition(anchor.position() + qMin(anchorColumn, anchor.length() - 1));
                    restored.setPosition(caret.position() + qMin(caretColumn, caret.length() - 1), QTextCursor::KeepAnchor);
                    pane->setTextCursor(restored);
                }
            }
        }
        m_displayedPaths[side] = m_appliedPaths[side];
        m_panes[side]->setLineNumbers(numbers, clipboardSources);
        m_panes[side]->verticalScrollBar()->setValue(position);
        m_panes[side]->horizontalScrollBar()->setValue(horizontal);
        QString metadata = tr("%1 lines • %2%3 • %4 • %5")
            .arg(document.lines().size()).arg(QString::fromLatin1(document.codecName()))
            .arg(document.hasBom() ? tr(" BOM") : QString())
            .arg(document.eolDescription())
            .arg(document.lines().isEmpty() || document.lines().last().eol == Text::Eol::None
                 ? tr("No final newline") : tr("Final newline"));
        if (document.isModified()) metadata += tr(" • Unsaved");
        // BOM 的**保存**状态（TXT-015 第 3 条）。「这次保存会写/不写 BOM」与
        // 「文件里现在有没有 BOM」是两件事，用户改完策略最需要知道的正是会不会变；
        // 而「策略在这个编码上做不到」更要写出来——不写的话，用户按了
        // 「不写入 BOM」又看到文件头还有它，只能判断成这个功能坏了。
        if (document.bomWillBeWritten() != document.hasBom())
            metadata += tr(" • BOM will change on save");
        if (!Text::bomSavePolicyApplies(document.bomSavePolicy(), document.codecName()))
            metadata += tr(" • BOM option does not apply to this encoding");
        if (!document.warning().isEmpty()) metadata += tr(" • %1").arg(document.warning());
        m_metadata[side]->setText(metadata);
    }
    if (m_linkHorizontalScroll)
        syncHorizontalScroll(m_horizontalScrollSource);
    highlight();
    refreshActions();
    m_summary->setText(m_session->statusText());
}

void TextCompareView::refreshActions()
{
    for (int side = 0; side < 2; ++side) {
        const bool writable = !m_session->isSideReadOnly(side == 0);
        const auto &document = side == 0 ? m_session->leftDocument() : m_session->rightDocument();
        m_edit[side]->setEnabled(writable && document.canEdit());
        m_save[side]->setEnabled(writable && document.isModified());
        m_saveAs[side]->setEnabled(writable && document.canEdit());
        // 重新解码会重新读取两侧文件；任一侧未保存时均不可用。
        m_encodings[side]->setEnabled(writable && !m_session->isDirty());
        m_endings[side]->setEnabled(writable && document.canEdit());
        m_bomSaves[side]->setEnabled(writable && document.canEdit());
    }
    const bool hasDifference = m_session->currentDifference() >= 0;
    m_copyToLeft->setEnabled(hasDifference && !m_session->isSideReadOnly(true)
                            && m_session->leftDocument().canEdit() && m_session->rightDocument().canEdit());
    m_copyToRight->setEnabled(hasDifference && !m_session->isSideReadOnly(false)
                             && m_session->leftDocument().canEdit() && m_session->rightDocument().canEdit());
    m_undo->setEnabled(m_session->canUndo());
    m_redo->setEnabled(m_session->canRedo());
}

void TextCompareView::setUseLocalShortcuts(bool enabled)
{
    for (QShortcut *shortcut : m_shortcuts) shortcut->setEnabled(enabled);
    for (QShortcut *shortcut : m_repeatShortcuts) shortcut->setEnabled(enabled && hasSearchText());
}

void TextCompareView::highlight()
{
    const auto &result = m_session->comparison();
    const int current = m_session->currentDifference();
    const int currentFirst = m_session->differenceFirstBlock(current);
    const int currentLast = m_session->differenceLastBlock(current);
    const bool focused = m_session->focusModifications();
    const int currentRow = focused ? m_session->modifiedRows().value(current, -1) : -1;
    for (int side = 0; side < 2; ++side) {
        QList<QTextEdit::ExtraSelection> selections;
        auto *pane = m_panes[side];
        int first = 0, last = result.rows.size();
        if (last > 256) {
            // 大文件只着色可见区域及上下缓冲区，避免每次定位扫描全文。
            first = qMax(0, pane->cursorForPosition(QPoint(0, 0)).blockNumber() - 12);
            const int bottom = pane->cursorForPosition(QPoint(0, pane->viewport()->height())).blockNumber();
            last = qMin(last, bottom + 13);
        }
        for (int row = first; row < last; ++row) {
            const auto &entry = result.rows[row];
            if (entry.change == Text::Change::Equal) continue;
            if (focused && entry.change != Text::Change::Replace) continue;
            QTextEdit::ExtraSelection selection;
            const auto block = pane->document()->findBlockByNumber(row);
            selection.cursor = QTextCursor(block);
            selection.format.setProperty(QTextFormat::FullWidthSelection, true);
            QColor color = colorFor(entry.change, side == 0);
            const int move = m_moves.sectionAtRow.value(row, -1);
            if (move >= 0 && (side == 0 ? entry.leftLine : entry.rightLine) >= 0)
                color = move == m_moveNumber->value() - 1 ? QColor(151, 222, 234) : QColor(206, 238, 247);
            const bool inRun = currentFirst >= 0 && entry.block >= currentFirst && entry.block <= currentLast;
            if (focused ? row == currentRow : inRun) color = color.darker(106);
            selection.format.setBackground(color);
            selection.format.setForeground(QColor(28, 34, 43));
            selections.append(selection);
            if (entry.change != Text::Change::Replace || entry.leftLine < 0 || entry.rightLine < 0) continue;
            selection.format.clearProperty(QTextFormat::FullWidthSelection);
            selection.format.setBackground(side == 0 ? QColor(255, 159, 149) : QColor(122, 226, 166));
            for (const auto &span : m_modifiedLines->changesAt(row).changes) {
                const int length = side == 0 ? span.leftLength : span.rightLength;
                if (!length) continue;
                const int start = block.position() + (side == 0 ? span.leftStart : span.rightStart);
                selection.cursor.setPosition(start);
                selection.cursor.setPosition(start + length, QTextCursor::KeepAnchor);
                selections.append(selection);
            }
        }
        pane->setExtraSelections(selections);
    }
}

void TextCompareView::selectModifiedRow(int difference)
{
    if (!m_session->focusModifications()) return;
    if (difference < 0) m_modifications->selectionModel()->clear();
    else m_modifications->selectRow(difference);
}

void TextCompareView::locate(int difference)
{
    refreshActions();
    selectModifiedRow(difference);
    if (m_selectingText || difference < 0) { highlight(); return; }
    const auto &result = m_session->comparison();
    if (difference >= m_session->differenceCount()) return;
    const int first = m_session->differenceFirstBlock(difference);
    if (first < 0 || first >= result.blocks.size()) return;
    const bool focused = m_session->focusModifications();
    const int row = focused ? m_session->modifiedRows().at(difference) : result.blocks[first].firstRow;
    int columns[] = {0, 0};
    if (focused) {
        const auto &changes = m_modifiedLines->changesAt(row).changes;
        if (!changes.isEmpty()) {
            columns[0] = changes.first().leftStart;
            columns[1] = changes.first().rightStart;
        }
    }
    const QScopedValueRollback<bool> horizontalNavigation(m_linkingHorizontalScroll, true);
    for (int side = 0; side < 2; ++side) {
        auto *pane = m_panes[side];
        const QSignalBlocker blocker(pane);
        QTextCursor cursor(pane->document()->findBlockByNumber(row));
        cursor.setPosition(cursor.position() + columns[side]);
        pane->setTextCursor(cursor);
        pane->centerCursor();
    }
    if (m_linkHorizontalScroll)
        syncHorizontalScroll(m_horizontalScrollSource);
    highlight();
}

void TextCompareView::showError(const QString &message)
{
    QMessageBox::warning(this, tr("Text comparison"), message);
}

void TextCompareView::edit(bool left)
{
    if (m_session->isSideReadOnly(left)) {
        m_session->setStatusText(tr("This side is read-only."));
        return;
    }
    const auto &document = left ? m_session->leftDocument() : m_session->rightDocument();
    if (!document.canEdit()) { showError(document.warning()); return; }
    const SaveDocumentApproval original(document);
    const QPointer<TextCompareSession> session(m_session);
    QDialog dialog(this);
    dialog.setWindowTitle(left ? tr("Edit left file") : tr("Edit right file"));
    dialog.resize(900, 640);
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(new QLabel(tr("Apply changes to the comparison buffer. Use Save to write the file."), &dialog));
    auto *editor = new QPlainTextEdit(&dialog);
    editor->setObjectName(QStringLiteral("textBufferEditor"));
    editor->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    editor->setLineWrapMode(QPlainTextEdit::NoWrap);
    editor->setPlainText(document.normalizedText());
    auto *bar = new QMenuBar(&dialog);
    bar->setNativeMenuBar(false);
    addEditorTools(bar->addMenu(tr("Edit tools")), editor);
    layout->addWidget(bar);
    layout->addWidget(editor, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);
    connect(buttons->button(QDialogButtonBox::Apply), &QPushButton::clicked, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted || !editor->document()->isModified()) return;
    if (!session || session->state() != CompareSession::State::Open) return;
    // 模态编辑期间可能重新加载或修改了原缓冲区，不允许直接覆盖新内容。
    if (!original.matches(left ? session->leftDocument() : session->rightDocument())) {
        showError(tr("This file changed while the editor was open. Reopen it before applying changes."));
        return;
    }
    QString text = editor->document()->toRawText();
    text.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    QString error;
    if (!m_session->setText(left, text, &error)) showError(error);
}

void TextCompareView::save(bool left, bool saveAs)
{
    if (m_session->isSideReadOnly(left)) {
        m_session->setStatusText(tr("This side is read-only and cannot be saved."));
        return;
    }
    const auto &document = left ? m_session->leftDocument() : m_session->rightDocument();
    QString error;
    if (saveAs || document.path().isEmpty()) {
        const QPointer<TextCompareView> owner(this);
        const QPointer<TextCompareSession> session(m_session);
        const SaveTabApproval original(session.data());
        const SaveDocumentApproval source(document);
        Merge::OutputFile approval;
        if (!chooseConfirmedSavePath(this, tr("Save text file"), document.path(), &approval, &error)) {
            if (owner && !error.isEmpty()) showError(error);
            return;
        }
        if (!owner || !original.isCurrent()) return;
        if (session->isSideReadOnly(left)
            || !source.matches(left ? session->leftDocument() : session->rightDocument())) {
            showError(saveSourceChangedMessage());
            return;
        }
        const bool saved = session->saveSideAs(left, approval.path(), true, &error, &approval);
        if (owner && !saved) showError(error);
    } else if (!m_session->saveSide(left, &error)) showError(error);
}

bool TextCompareView::findText(const QString &text, bool backward, bool caseSensitive)
{
    // Keep the existing public API a new substring query.
    return findTextWithMode(text, backward, caseSensitive, false);
}

bool TextCompareView::findTextWithMode(const QString &text, bool backward, bool caseSensitive,
                                       bool wholeWords)
{
    if (text.isEmpty()) return false;
    const bool firstQuery = !hasSearchText();
    m_searchText = text;
    m_searchCaseSensitive = caseSensitive;
    m_searchWholeWords = wholeWords;
    if (firstQuery) {
        setUseLocalShortcuts(m_session->usesLocalShortcuts());
        emit searchAvailabilityChanged();
    }
    TextPane *pane = m_panes[m_activeSide];
    QTextDocument::FindFlags flags;
    if (backward) flags |= QTextDocument::FindBackward;
    if (caseSensitive) flags |= QTextDocument::FindCaseSensitively;
    // 在文档的临时光标上查找，只有命中才移动窗格光标，避免失败时改变待合并的差异。
    auto *document = pane->document();
    const bool containsDisplayMarker = text.contains(QChar(0x2028)) || text.contains(QChar(0x2029))
        || text.contains(QChar(0x21b5)) || text.contains(QChar(0x00b6));
    // Qt 查找会把文档中的不间断空格当作普通空格，必要时直接查原文。
    const bool spaceCanBeConfused = text.contains(QChar(0x00a0))
        || (m_hasNonbreakingSpace[m_activeSide] && text.contains(QLatin1Char(' ')));
    const auto find = [&](const QTextCursor &from) -> QTextCursor {
        if (!wholeWords && !containsDisplayMarker && !spaceCanBeConfused)
            return document->find(text, from, flags);
        // 显示替代符和原文不同，但两者的 UTF-16 偏移相同。
        const bool left = m_activeSide == 0;
        const auto &original = (left ? m_session->leftDocument() : m_session->rightDocument()).lines();
        const auto &rows = m_session->comparison().rows;
        const auto sensitivity = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
        const int origin = backward ? from.selectionStart() : from.selectionEnd();
        for (auto block = document->findBlock(origin); block.isValid();
             block = backward ? block.previous() : block.next()) {
            const int row = block.blockNumber();
            if (row < 0 || row >= rows.size()) continue;
            const int source = left ? rows.at(row).leftLine : rows.at(row).rightLine;
            if (source < 0 || source >= original.size()) continue;
            const auto &line = original.at(source).text;
            const int column = qBound(0, origin - block.position(), int(line.size()));
            const int lastStart = column - text.size();
            int found = backward
                ? (lastStart < 0 ? -1 : line.lastIndexOf(text, lastStart, sensitivity))
                : line.indexOf(text, column, sensitivity);
            // In whole-word mode, the actual source text defines both the
            // literal match and its boundaries. Continue within the same
            // source row after a rejected partial occurrence in either
            // direction; never pass a negative offset to lastIndexOf.
            while (wholeWords && found >= 0 && !wholeWordAt(line, found, text.size())) {
                found = backward
                    ? (found > 0 ? line.lastIndexOf(text, found - 1, sensitivity) : -1)
                    : line.indexOf(text, found + 1, sensitivity);
            }
            if (found < 0) continue;
            QTextCursor result(block);
            result.setPosition(block.position() + found);
            result.setPosition(block.position() + found + text.size(), QTextCursor::KeepAnchor);
            return result;
        }
        return {};
    };
    QTextCursor match = find(pane->textCursor());
    if (!match.isNull()) {
        pane->setTextCursor(match);
        pane->setFocus();
        // Do not leave the previous wrap or no-match message on a normal hit.
        m_session->setStatusText(tr("Found text in the %1 file.")
            .arg(m_activeSide == 0 ? tr("left") : tr("right")));
        return true;
    }
    QTextCursor boundary(document);
    boundary.movePosition(backward ? QTextCursor::End : QTextCursor::Start);
    match = find(boundary);
    if (!match.isNull()) {
        pane->setTextCursor(match);
        pane->setFocus();
        m_session->setStatusText(tr("Search wrapped to the %1 of the %2 file.")
            .arg(backward ? tr("end") : tr("start"), m_activeSide == 0 ? tr("left") : tr("right")));
        return true;
    }
    m_session->setStatusText(tr("Text not found in the %1 file: %2")
        .arg(m_activeSide == 0 ? tr("left") : tr("right"), text));
    return false;
}

bool TextCompareView::repeatFind(bool backward)
{
    if (!hasSearchText() || m_session->state() != CompareSession::State::Open) return false;
    return findTextWithMode(m_searchText, backward, m_searchCaseSensitive, m_searchWholeWords);
}

bool TextCompareView::goToLine(int oneBasedLine, bool left)
{
    const int side = left ? 0 : 1;
    const auto &rows = m_session->comparison().rows;
    for (int i = 0; i < rows.size(); ++i) {
        if ((left ? rows[i].leftLine : rows[i].rightLine) != oneBasedLine - 1 || oneBasedLine < 1) continue;
        m_panes[side]->setTextCursor(QTextCursor(m_panes[side]->document()->findBlockByNumber(i)));
        m_panes[side]->centerCursor();
        m_panes[side]->setFocus();
        m_session->setStatusText(tr("%1 file, line %2").arg(left ? tr("Left") : tr("Right")).arg(oneBasedLine));
        return true;
    }
    m_session->setStatusText(tr("Line %1 is outside this file.").arg(oneBasedLine));
    return false;
}

void TextCompareView::promptFind()
{
    QString initialText = m_searchText;
    const TextPane *pane = m_panes[m_activeSide];
    const auto cursor = pane->textCursor();
    if (cursor.hasSelection()) {
        const auto block = pane->document()->findBlock(cursor.selectionStart());
        // This dialog searches a single source line. A selection spanning
        // multiple aligned rows (or a placeholder) keeps the previous query.
        if (block.isValid() && cursor.selectionEnd() < block.position() + block.length()) {
            const int sourceLine = pane->lineNumbers().value(block.blockNumber(), -1);
            const auto &lines = (m_activeSide == 0 ? m_session->leftDocument()
                                                   : m_session->rightDocument()).lines();
            const int from = cursor.selectionStart() - block.position();
            const int length = cursor.selectionEnd() - cursor.selectionStart();
            if (sourceLine >= 0 && sourceLine < lines.size()
                && from >= 0 && length <= lines.at(sourceLine).text.size() - from) {
                // Display markers and original text have the same UTF-16
                // offsets; use the source, not the painted substitute or clipboard.
                initialText = lines.at(sourceLine).text.mid(from, length);
            }
        }
    }
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("textFindDialog"));
    dialog.setWindowTitle(tr("Find text"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *label = new QLabel(m_activeSide == 0 ? tr("Find in left file:") : tr("Find in right file:"), &dialog);
    auto *input = new QLineEdit(&dialog);
    input->setObjectName(QStringLiteral("findTextInput"));
    input->setText(initialText);
    label->setBuddy(input);
    layout->addWidget(label);
    layout->addWidget(input);
    auto *matchCase = new QCheckBox(tr("Match case"), &dialog);
    matchCase->setObjectName(QStringLiteral("findMatchCase"));
    matchCase->setChecked(m_searchCaseSensitive);
    matchCase->setToolTip(tr("Distinguish uppercase and lowercase letters when finding text."));
    layout->addWidget(matchCase);
    auto *wholeWords = new QCheckBox(tr("Whole words"), &dialog);
    wholeWords->setObjectName(QStringLiteral("findWholeWords"));
    wholeWords->setChecked(m_searchWholeWords);
    wholeWords->setToolTip(tr("Match complete words or identifiers, not text adjacent to letters, "
                               "numbers, combining marks or connectors such as underscore."));
    layout->addWidget(wholeWords);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setDefault(true);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    input->setFocus(Qt::OtherFocusReason);
    input->selectAll();
    // Only an accepted nonempty query changes the remembered term and modes.
    if (dialog.exec() == QDialog::Accepted)
        findTextWithMode(input->text(), false, matchCase->isChecked(), wholeWords->isChecked());
}

void TextCompareView::promptGoToLine()
{
    const int side = m_activeSide;
    const bool left = side == 0;
    const int count = (left ? m_session->leftDocument() : m_session->rightDocument()).lines().size();
    if (!count) { m_session->setStatusText(tr("This file is empty.")); return; }

    // 对齐视图的空位没有原文件行号；优先用它后面最近的正文行，末尾空位用最后一行。
    const auto &rows = m_session->comparison().rows;
    int currentLine = count;
    for (int row = qMax(0, m_panes[side]->textCursor().blockNumber()); row < rows.size(); ++row) {
        const int sourceLine = left ? rows[row].leftLine : rows[row].rightLine;
        if (sourceLine >= 0) { currentLine = sourceLine + 1; break; }
    }
    bool accepted = false;
    const int line = QInputDialog::getInt(this, tr("Go to line"),
        left ? tr("Left line number:") : tr("Right line number:"), currentLine, 1, count, 1, &accepted);
    if (accepted) goToLine(line, left);
}

}
