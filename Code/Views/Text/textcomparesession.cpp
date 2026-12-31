#include "textcomparesession.h"
#include "linesimilarity.h"
#include "textcompareview.h"

#include <QFileInfo>
#include <QSignalBlocker>
#include <QScopedValueRollback>
#include <algorithm>
#include <array>
#include <optional>

namespace LqCompare {
namespace {
bool reject(QString *error, const QString &message)
{
    if (error) *error = message;
    return false;
}
using DifferenceRange = std::array<int, 4>;
DifferenceRange sourceRange(const Text::Result &result, const Text::DifferenceRun &run)
{
    const auto &head = result.blocks.at(run.firstBlock);
    const auto &tail = result.blocks.at(run.lastBlock);
    return {head.leftStart, tail.leftStart + tail.leftCount,
            head.rightStart, tail.rightStart + tail.rightCount};
}
}

TextCompareSession::TextCompareSession(QObject *parent)
    : TextCompareSession({}, {}, parent) {}

TextCompareSession::TextCompareSession(const QString &left, const QString &right, QObject *parent)
    : CompareSession(QStringLiteral("text"), parent), m_leftPath(left), m_rightPath(right)
{
    updateTitle();
    connect(sessionSettings(), &SessionSettings::changed, this, [this](const QString &) {
        auto *settings = sessionSettings();
        m_options.ignoreCase = settings->value(QStringLiteral("text.ignoreCase"), false).toBool();
        m_options.ignoreEol = settings->value(QStringLiteral("text.ignoreEol"), true).toBool();
        m_options.ignoreFinalNewline = settings->value(QStringLiteral("text.ignoreFinalNewline"), false).toBool();
        m_options.whitespace = static_cast<Text::Whitespace>(qBound(0,
            settings->value(QStringLiteral("text.whitespace"), 0).toInt(), 2));
        // 出厂值从 `CompareOptions` 取，不在这一行再写一个 true / 50：
        // 默认值只能有一个来源，否则界面、命令行与文档会各说各话。
        const Text::CompareOptions defaults;
        m_options.alignment = settings->value("text.alignment").toString() == "patience"
            ? Text::Alignment::Patience : Text::Alignment::Myers;
        for (auto rule : Text::availableReplacementRules()) {
            const auto key = QStringLiteral("text.ignore.") + Text::replacementRuleIdentifier(rule);
            m_options.replacements.setEnabled(rule, settings->value(key, false).toBool());
        }
        m_options.alignSimilarLines = settings->value(QStringLiteral("text.alignSimilarLines"),
                                                      defaults.alignSimilarLines).toBool();
        // 阈值走 `clampSimilarityThreshold()`：会话文件是用户手改得动的，
        // 落在外面的值要压回边界（命令行那条路会直接报错，见 clioptions.cpp）。
        m_options.similarityThreshold = Text::clampSimilarityThreshold(
            settings->value(QStringLiteral("text.similarityThreshold"),
                            defaults.similarityThreshold).toInt());
        // BOM 策略按**标识符**存取，不按枚举序号。序号是隐式的第二事实来源：
        // 往枚举中间插一个取值，设置文件里那个整数就会换一个含义，
        // 而现象是「升级之后比较规则自己变了」，没有任何东西会红。
        // 认不出来的标识符由 `bomPolicyFromIdentifier()` 退回默认档
        // （返回值是「认不认识」，档本身走输出参数——刻意不把两者混成一个值，
        // 否则「认不出来」就只能表达成某一个**合法**档，调用方再也分不清）。
        Text::bomPolicyFromIdentifier(
            settings->value(QStringLiteral("text.bomPolicy"),
                            QString::fromLatin1(Text::bomPolicyIdentifier(defaults.bomPolicy)))
                .toString(),
            &m_options.bomPolicy);
        if (state() == State::Open) recompute(true);
    });
}

bool TextCompareSession::setPaths(const QString &left, const QString &right, QString *error)
{
    if (state() == State::Closed) return reject(error, tr("This session has been closed."));
    if (isDirty()) return reject(error, tr("Save or discard your changes before choosing other files."));
    if (state() == State::Open) return loadPair(left, right, error);
    m_leftPath = left;
    m_rightPath = right;
    updateTitle();
    emit pathsChanged();
    if (error) error->clear();
    return true;
}

bool TextCompareSession::loadPair(const QString &left, const QString &right, QString *error)
{
    Text::Document nextLeft, nextRight;
    QString reason;
    if (!Text::Document::load(left, &nextLeft, &reason, m_leftCodec))
        return reject(error, tr("Left file: %1").arg(reason));
    if (!Text::Document::load(right, &nextRight, &reason, m_rightCodec))
        return reject(error, tr("Right file: %1").arg(reason));
    m_left = nextLeft;
    m_right = nextRight;
    // 保存侧的 BOM 策略跨重新加载保留：它是会话级偏好，而 `Document` 在每次
    // `loadPair()` 时都会被整体替换。忘了这一句的表现是「改了策略、
    // 一重新加载就悄悄回到默认」，而用户只会在保存之后才发现文件带了 BOM。
    m_left.setBomSavePolicy(m_leftBomSavePolicy);
    m_right.setBomSavePolicy(m_rightBomSavePolicy);
    m_undo.clear();
    m_redo.clear();
    m_leftPath = m_left.path();
    m_rightPath = m_right.path();
    setDirty(false);
    updateTitle();
    emit pathsChanged();
    recompute();
    if (error) error->clear();
    return true;
}

QWidget *TextCompareSession::createView(QWidget *parent)
{
    auto *view = new TextCompareView(this, parent);
    connect(view, &TextCompareView::searchAvailabilityChanged, this, &TextCompareSession::searchAvailabilityChanged);
    return view;
}
bool TextCompareSession::doOpen(QString *error)
{
    const auto previousLeftCodec = m_leftCodec;
    const auto previousRightCodec = m_rightCodec;
    if (!m_leftReadOnly || state() != State::Open)
        m_leftCodec = sessionSettings()->value(QStringLiteral("text.leftEncoding")).toByteArray();
    if (!m_rightReadOnly || state() != State::Open)
        m_rightCodec = sessionSettings()->value(QStringLiteral("text.rightEncoding")).toByteArray();
    if (loadPair(m_leftPath, m_rightPath, error)) return true;
    // 读盘或解码失败时，和当前文档一起保留最后一次成功使用的编码。
    m_leftCodec = previousLeftCodec;
    m_rightCodec = previousRightCodec;
    return false;
}
bool TextCompareSession::doReload(QString *error) { return doOpen(error); }

void TextCompareSession::updateTitle()
{
    const QString left = m_leftPath.isEmpty() ? tr("Empty") : QFileInfo(m_leftPath).fileName();
    const QString right = m_rightPath.isEmpty() ? tr("Empty") : QFileInfo(m_rightPath).fileName();
    setTitle(tr("%1 ↔ %2").arg(left, right));
}

void TextCompareSession::setComparisonOptions(const Text::CompareOptions &options)
{
    // The settings signal is the one route for both UI and restored definitions.
    auto *settings = sessionSettings();
    const QSignalBlocker blocker(settings);
    settings->setValue(QStringLiteral("text.ignoreCase"), options.ignoreCase);
    settings->setValue("text.alignment", QString::fromLatin1(Text::alignmentIdentifier(options.alignment)));
    for (auto rule : Text::availableReplacementRules()) {
        const auto key = QStringLiteral("text.ignore.") + Text::replacementRuleIdentifier(rule);
        settings->setValue(key, options.replacements.isEnabled(rule));
    }
    settings->setValue(QStringLiteral("text.ignoreEol"), options.ignoreEol);
    settings->setValue(QStringLiteral("text.ignoreFinalNewline"), options.ignoreFinalNewline);
    settings->setValue(QStringLiteral("text.whitespace"), static_cast<int>(options.whitespace));
    settings->setValue(QStringLiteral("text.alignSimilarLines"), options.alignSimilarLines);
    settings->setValue(QStringLiteral("text.similarityThreshold"),
                       Text::clampSimilarityThreshold(options.similarityThreshold));
    // 表外取值退回默认档的标识符，**不写一个空串**：空串读回来虽然也会落到默认档，
    // 但设置文件里会留下一处「有键无值」，排查时看不出它是有意的还是一处损坏。
    const char *policyIdentifier = Text::bomPolicyIdentifier(options.bomPolicy);
    settings->setValue(QStringLiteral("text.bomPolicy"),
                       QString::fromLatin1(policyIdentifier
                                               ? policyIdentifier
                                               : Text::bomPolicyIdentifier(Text::defaultBomPolicy())));
    m_options = options;
    recompute(true);
}

void TextCompareSession::recompute(bool ruleRefresh)
{
    // 只改规则时用左右原文区间识别合并目标，不能沿用差异序号。
    std::optional<DifferenceRange> selectedRange;
    if (ruleRefresh && !m_focusModifications && m_currentDifference >= 0 && m_currentDifference < m_differenceRuns.size())
        selectedRange = sourceRange(m_result, m_differenceRuns.at(m_currentDifference));
    auto result = Text::compare(m_left.lines(), m_right.lines(), m_options);
    // 只有纯规则刷新、两侧行映射都没有变化时，窗格才仍保有原来的光标。
    const bool retainedAlignment = ruleRefresh && m_navigationAnchor >= 0
        && m_result.rows.size() == result.rows.size()
        && m_navigationAnchor < result.rows.size()
        && std::equal(m_result.rows.cbegin(), m_result.rows.cend(), result.rows.cbegin(),
                      [](const Text::Row &before, const Text::Row &after) {
            return before.leftLine == after.leftLine && before.rightLine == after.rightLine;
        });
    if (!retainedAlignment) m_navigationAnchor = -1;
    m_result = std::move(result);
    // 把引擎的块列表归并成「一处改动」：判据与理由见 `Text::differenceRuns()`。
    // 归并逻辑只此一份——命令行摘要数「差异数」时走的也是它。
    m_differenceRuns = Text::differenceRuns(m_result);
    m_modifiedRows.clear();
    for (int i = 0; i < m_result.rows.size(); ++i) {
        const auto &row = m_result.rows.at(i);
        if (row.change == Text::Change::Replace && row.leftLine >= 0 && row.rightLine >= 0)
            m_modifiedRows.append(i);
    }
    // 如果原光标所在行现在属于差异，不让旧锚点覆盖当前的合并目标。
    if (m_navigationAnchor >= 0 && differenceIndexAtRow(m_navigationAnchor) >= 0)
        m_navigationAnchor = -1;
    if (ruleRefresh) {
        // 原区间已被忽略、拆分或合并时取消选择，不让复制命令改到另一处。
        m_currentDifference = -1;
        if (selectedRange) {
            for (int i = 0; i < m_differenceRuns.size(); ++i) {
                if (sourceRange(m_result, m_differenceRuns.at(i)) != *selectedRange) continue;
                if (m_currentDifference >= 0) { m_currentDifference = -1; break; }
                m_currentDifference = i;
            }
        }
    } else {
        m_currentDifference = differenceCount() == 0 ? -1
            : qBound(0, m_currentDifference, differenceCount() - 1);
    }
    const QScopedValueRollback<bool> refreshing(m_refreshingRules, ruleRefresh);
    refreshComparisonState(!ruleRefresh);
}

void TextCompareSession::refreshComparisonState(bool contentMayHaveChanged)
{
    // 只改保存状态时复用现有比较结果，不会隐式选中另一处差异。
    const bool dirty = m_left.isModified() || m_right.isModified();
    // Pure rule or save-state refreshes do not introduce unsaved edits.
    // Do not invalidate the approval revision of unchanged dirty content.
    if (contentMayHaveChanged || dirty != isDirty()) setDirty(dirty);
    emit comparisonChanged();
    updateStatus();
}

void TextCompareSession::setFocusModifications(bool enabled)
{
    if (enabled == m_focusModifications) return;
    m_focusModifications = enabled;
    m_navigationAnchor = -1;
    // 离开逐行模式时取消选择，避免同一个复制按钮直接覆盖整段。
    m_currentDifference = enabled && !m_modifiedRows.isEmpty() ? 0 : -1;
    emit focusModificationsChanged();
    updateStatus();
    emit currentDifferenceChanged(m_currentDifference);
}

int TextCompareSession::differenceIndexAtRow(int row) const
{
    if (row < 0 || row >= m_result.rows.size()) return -1;
    if (!m_focusModifications) return differenceIndexOfBlock(m_result.rows.at(row).block);
    const auto it = std::lower_bound(m_modifiedRows.cbegin(), m_modifiedRows.cend(), row);
    return it != m_modifiedRows.cend() && *it == row ? int(it - m_modifiedRows.cbegin()) : -1;
}

void TextCompareSession::previewRow(int row)
{
    // 查看片段不能顺带选中整块作为复制目标。
    m_navigationAnchor = row;
    m_currentDifference = -1;
    updateStatus();
    emit currentDifferenceChanged(-1);
}

void TextCompareSession::setNavigationAnchor(int row)
{
    m_navigationAnchor = row;
    if (m_focusModifications && m_currentDifference >= 0 && differenceIndexAtRow(row) < 0) {
        m_currentDifference = -1;
        updateStatus();
        emit currentDifferenceChanged(-1);
    }
}

bool TextCompareSession::lineEndingDiffers(const Text::Row &row) const
{
    const auto left = m_left.lines().at(row.leftLine).eol;
    const auto right = m_right.lines().at(row.rightLine).eol;
    if (left == right) return false;
    if (left != Text::Eol::None && right != Text::Eol::None) return !m_options.ignoreEol;
    return !m_options.ignoreFinalNewline || row.leftLine != m_left.lines().size() - 1
        || row.rightLine != m_right.lines().size() - 1;
}

int TextCompareSession::differenceFirstBlock(int index) const
{
    if (index < 0 || index >= differenceCount()) return -1;
    if (m_focusModifications) return m_result.rows.at(m_modifiedRows.at(index)).block;
    return m_differenceRuns[index].firstBlock;
}

int TextCompareSession::differenceLastBlock(int index) const
{
    if (index < 0 || index >= differenceCount()) return -1;
    if (m_focusModifications) return differenceFirstBlock(index);
    return m_differenceRuns[index].lastBlock;
}

int TextCompareSession::differenceIndexOfBlock(int block) const
{
    if (m_focusModifications) {
        if (block < 0 || block >= m_result.blocks.size()) return -1;
        return differenceIndexAtRow(m_result.blocks.at(block).firstRow);
    }
    for (int index = 0; index < m_differenceRuns.size(); ++index) {
        const Text::DifferenceRun &run = m_differenceRuns.at(index);
        if (block >= run.firstBlock && block <= run.lastBlock) return index;
    }
    return -1;
}

void TextCompareSession::updateStatus()
{
    QString status = tr("%1 difference block(s), %2 ignored • Left: %3, %4 • Right: %5, %6")
        .arg(m_differenceRuns.size()).arg(m_result.ignoredBlocks)
        .arg(QString::fromLatin1(m_left.codecName()), m_left.eolDescription(),
             QString::fromLatin1(m_right.codecName()), m_right.eolDescription());
    if (m_focusModifications) {
        if (m_modifiedRows.isEmpty()) status += tr(" • No paired modifications");
        else if (m_currentDifference >= 0)
            status += tr(" • Modified line %1 of %2").arg(m_currentDifference + 1).arg(m_modifiedRows.size());
    }
    if (m_currentDifference < 0 && differenceCount() > 0)
        status += tr(" • Select a difference before copying");
    if (m_options.ignoreEol) status += tr(" • Line endings ignored");
    if (m_options.ignoreFinalNewline) status += tr(" • Final newline ignored");
    // BOM 这一维的结论（TXT-015 第 2 条）。原来这里写死的是一句
    // 「BOM differs (metadata only)」——它把「两侧 BOM 不同」**无条件**说成
    // 只是元数据、与结论无关。那正是规格不允许的：BOM 差异算不算差异
    // 由策略决定，而这句文案必须说清它落在了哪一档（被忽略 / 计为不同）。
    // 措辞取自 `Text::bomConclusionSummary()`，不在界面这一层另写一份。
    const Text::BomVerdict bom = bomVerdict();
    if (bom.differs()) status += QStringLiteral(" • ") + Text::bomConclusionSummary(bom.conclusion);
    if (m_left.codecName() != m_right.codecName()) status += tr(" • Encoding differs (metadata only)");
    if (m_result.alignmentLimited) status += tr(" • Alignment work limit reached. Matching lines recovered where possible.");
    // 相似度配对没做成（工作量超限）与对齐受限是两件事，各自有各自的提示：
    // 合成一句会让用户按错误的旋钮去调（见 `Result::similarityPairingLimited`）。
    if (m_result.similarityPairingLimited) status += tr(" • Large changes use approximate line pairing.");
    if (!m_left.warning().isEmpty()) status += tr(" • Left: %1").arg(m_left.warning());
    if (!m_right.warning().isEmpty()) status += tr(" • Right: %1").arg(m_right.warning());
    if (m_leftReadOnly) status += tr(" • Left read-only");
    if (m_rightReadOnly) status += tr(" • Right read-only");
    // 行尾混合时把严重度抬到 `Warning`（状态栏据此亮警告图标，TXT-010 第 4 条）。
    // 判据取自 `Document::hasMixedEndings()` 而不是在这里嗅 `eolDescription()` 的
    // 文字——文案是给用户看的，判定不该跟着文案走。
    //
    // **两侧任意一侧混合就警告**：混合行尾本身是要处理的问题（提交进版本库后
    // 会让 diff 工具反复报同一批行），而状态栏只有一行，没法按侧分别亮两个图标。
    // 到底哪一侧混合，文本里两个 `eolDescription()` 已经分别写清楚了。
    const StatusSeverity severity = (m_left.hasMixedEndings() || m_right.hasMixedEndings()
                                     // 被判成「真差异」的 BOM 差异也要抬到 `Warning`：
                                     // 此时行级差异块是 0，状态栏若按普通信息显示，
                                     // 用户看到的是一行「0 difference block(s)」再加一句
                                     // 被淹没在里面的说明——而「这两份文件其实不同」
                                     // 恰恰是最需要显眼的一件事。
                                     || bom.countedAsDifference())
        ? StatusSeverity::Warning : StatusSeverity::Normal;
    setStatusText(status, severity);
}

Text::BomVerdict TextCompareSession::bomVerdict() const
{
    // 未打开（或打开失败、已关闭）时不下结论：那时候 `m_left` / `m_right` 只是两个
    // 默认构造的文档，「两侧都没有 BOM」会被读成「BOM 状态相同」，
    // 于是状态栏在打开之前就印出一句关于 BOM 的话。
    return Text::evaluateBom(m_options.bomPolicy,
                             Text::observeBom(m_left, m_right, state() == State::Open));
}

Text::Conclusion TextCompareSession::conclusion() const
{
    return Text::conclude(m_result, bomVerdict());
}

void TextCompareSession::setBomSavePolicy(bool left, Text::BomSavePolicy policy)
{
    if (left) m_leftBomSavePolicy = policy;
    else m_rightBomSavePolicy = policy;
    (left ? m_left : m_right).setBomSavePolicy(policy);
    // BOM 保存策略只影响待写字节；刷新脏标记和界面即可，不重新选择合并目标。
    refreshComparisonState();
}

Text::BomSavePolicy TextCompareSession::bomSavePolicy(bool left) const
{
    return left ? m_leftBomSavePolicy : m_rightBomSavePolicy;
}

bool TextCompareSession::setText(bool left, const QString &text, QString *error)
{
    if (state() != State::Open) return reject(error, tr("Open the session before editing."));
    if (isSideReadOnly(left)) return reject(error, tr("This side is read-only."));
    const auto before = bufferState();
    if (!(left ? m_left : m_right).setNormalizedText(text, error)) return false;
    recordChange(before);
    recompute();
    return true;
}

bool TextCompareSession::saveSide(bool left, QString *error)
{
    if (state() != State::Open) return reject(error, tr("This session is not open."));
    if (isSideReadOnly(left)) return reject(error, tr("This side is read-only and cannot be saved."));
    Text::Document &document = left ? m_left : m_right;
    if (!document.isModified()) { if (error) error->clear(); return true; }
    if (!document.save(error)) return false;
    refreshComparisonState(false);
    return true;
}

bool TextCompareSession::saveSideAs(bool left, const QString &path, bool overwrite, QString *error,
                                    const Merge::OutputFile *approval)
{
    if (state() != State::Open) return reject(error, tr("This session is not open."));
    if (isSideReadOnly(left)) return reject(error, tr("This side is read-only and cannot be saved."));
    Text::Document &document = left ? m_left : m_right;
    const Text::Document &other = left ? m_right : m_left;
    if (other.refersToPath(path))
        return reject(error, tr("Save As cannot overwrite the other side of this comparison. Copy the difference into that side and save it instead."));
    if (!document.saveAs(path, overwrite, error, approval)) return false;
    if (left) m_leftPath = document.path(); else m_rightPath = document.path();
    updateTitle();
    emit pathsChanged();
    refreshComparisonState(false);
    return true;
}

bool TextCompareSession::doSave(QString *error)
{
    const bool saveLeft = m_left.isModified();
    const bool saveRight = m_right.isModified();
    if ((m_leftReadOnly && saveLeft) || (m_rightReadOnly && saveRight))
        return reject(error, tr("A modified side is read-only and cannot be saved."));
    // Preflight every changed side before the first write, so a known conflict
    // cannot produce a partially saved comparison.
    if (saveLeft && !m_left.checkUnchangedOnDisk(error)) return false;
    if (saveRight && !m_right.checkUnchangedOnDisk(error)) return false;
    if (saveLeft && saveRight && (m_left.refersToPath(m_right.path()) || m_right.refersToPath(m_left.path())))
        return reject(error, tr("Both sides refer to the same file. Save one side to a different file first."));
    QString conversion;
    if (saveLeft) { m_left.bytes(&conversion); if (!conversion.isEmpty()) return reject(error, conversion); }
    if (saveRight) { m_right.bytes(&conversion); if (!conversion.isEmpty()) return reject(error, conversion); }

    // Document writes are synchronous and do not emit session signals. Save
    // only the originally approved sides before notifying any observers;
    // a notification between the writes could edit even an initially clean
    // right side and otherwise authorize that new content by accident.
    if (saveLeft && !m_left.save(error)) return false;
    if (saveRight && !m_right.save(error)) {
        if (saveLeft) {
            if (error) *error = tr("The left side was saved, but the right side was not: %1").arg(*error);
            // The committed left side is real even when the right write
            // fails; publish the partial state without swallowing the error.
            refreshComparisonState(false);
        }
        return false;
    }
    refreshComparisonState(false);
    return true;
}

bool TextCompareSession::setEncoding(bool left, const QByteArray &codec, QString *error)
{
    if (state() != State::Open) return reject(error, tr("Open the session before changing its encoding."));
    if (isSideReadOnly(left)) return reject(error, tr("This side is read-only; its encoding cannot be changed."));
    if (isDirty()) return reject(error, tr("Save changes before decoding the files again."));
    const QByteArray previous = left ? m_leftCodec : m_rightCodec;
    if (left) m_leftCodec = codec; else m_rightCodec = codec;
    if (!loadPair(m_leftPath, m_rightPath, error)) {
        if (left) m_leftCodec = previous; else m_rightCodec = previous;
        return false;
    }
    sessionSettings()->setValue(left ? QStringLiteral("text.leftEncoding") : QStringLiteral("text.rightEncoding"), codec);
    return true;
}

void TextCompareSession::setLineEnding(bool left, Text::Eol eol)
{
    if (state() != State::Open) return;
    if (isSideReadOnly(left)) {
        setStatusText(tr("This side is read-only; its line endings cannot be changed."));
        return;
    }
    const auto before = bufferState();
    (left ? m_left : m_right).setEol(eol);
    recordChange(before);
    recompute();
}

bool TextCompareSession::copyDifference(bool leftToRight, QString *error)
{
    if (state() != State::Open || m_currentDifference < 0)
        return reject(error, tr("Select a difference first."));
    if (isSideReadOnly(!leftToRight))
        return reject(error, tr("The destination side is read-only."));
    const Text::Document &source = leftToRight ? m_left : m_right;
    if (!source.canEdit())
        return reject(error, tr("The source cannot be copied safely: %1").arg(source.warning()));
    Text::Document &destination = leftToRight ? m_right : m_left;
    const auto before = bufferState();
    if (m_focusModifications) {
        const auto &row = m_result.rows.at(m_modifiedRows.at(m_currentDifference));
        const int target = leftToRight ? row.rightLine : row.leftLine;
        auto line = source.lines().at(leftToRight ? row.leftLine : row.rightLine);
        if (!lineEndingDiffers(row)) line.eol = destination.lines().at(target).eol;
        if (!destination.replaceLines(target, 1, {line}, error)) return false;
    } else {
        // 普通模式仍复制整处改动，包含相邻的增删块。
        const auto range = sourceRange(m_result, m_differenceRuns.at(m_currentDifference));
        const int from = leftToRight ? 0 : 2;
        const int to = 2 - from;
        const auto lines = source.lines().mid(range[from], range[from + 1] - range[from]);
        if (!destination.replaceLines(range[to], range[to + 1] - range[to], lines, error)) return false;
    }
    recordChange(before);
    recompute();
    if (m_currentDifference >= 0) emit currentDifferenceChanged(m_currentDifference);
    return true;
}

void TextCompareSession::selectDifference(int index)
{
    if (index < 0 || index >= differenceCount()) {
        if (m_focusModifications && m_modifiedRows.isEmpty()) {
            setStatusText(tr("No paired modifications. Turn off Focus edits to review insertions and deletions."));
            return;
        }
        setStatusText(m_differenceRuns.isEmpty() ? tr("No differences under the current comparison rules.")
            : tr("Reached the %1 difference.").arg(index < 0 ? tr("first") : tr("last")));
        return;
    }
    m_navigationAnchor = -1;
    m_currentDifference = index;
    updateStatus();
    emit currentDifferenceChanged(index);
}
int TextCompareSession::adjacentDifferenceAtAnchor(bool backward) const
{
    if (m_focusModifications) {
        const auto begin = m_modifiedRows.cbegin(), end = m_modifiedRows.cend();
        if (backward) return int(std::lower_bound(begin, end, m_navigationAnchor) - begin) - 1;
        return int(std::upper_bound(begin, end, m_navigationAnchor) - begin);
    }
    const auto begin = m_differenceRuns.cbegin();
    const auto end = m_differenceRuns.cend();
    const auto it = std::upper_bound(begin, end, m_navigationAnchor,
        [this](int row, const Text::DifferenceRun &run) {
            return row < m_result.blocks.at(run.firstBlock).firstRow;
        });
    const int next = int(it - begin);
    if (!backward || next == 0)
        return backward ? -1 : next;
    const auto &lastBlock = m_result.blocks.at((it - 1)->lastBlock);
    // 光标若位于差异段内，“上一处”须跨过整段，而不是回到该段的开头。
    return m_navigationAnchor < lastBlock.firstRow + lastBlock.rowCount ? next - 2 : next - 1;
}

void TextCompareSession::previousDifference()
{
    selectDifference(m_navigationAnchor < 0 ? m_currentDifference - 1 : adjacentDifferenceAtAnchor(true));
}

void TextCompareSession::nextDifference()
{
    selectDifference(m_navigationAnchor < 0 ? m_currentDifference + 1 : adjacentDifferenceAtAnchor(false));
}
void TextCompareSession::firstDifference() { selectDifference(0); }
void TextCompareSession::lastDifference() { selectDifference(differenceCount() - 1); }

void TextCompareSession::appendHistory(QVector<BufferState> &history, const BufferState &buffers)
{
    history.append(buffers);
    // Keep at least the latest operation undoable; cap older snapshots at 32 MiB.
    qint64 cost = 0;
    int keepFrom = history.size() - 1;
    for (int i = history.size() - 1; i >= 0 && history.size() - i <= 50; --i) {
        qint64 entryCost = 0;
        for (const auto &line : history[i].left) entryCost += sizeof(Text::Line) + qint64(line.text.size()) * 2;
        for (const auto &line : history[i].right) entryCost += sizeof(Text::Line) + qint64(line.text.size()) * 2;
        if (i < history.size() - 1 && cost + entryCost > 32 * 1024 * 1024) break;
        cost += entryCost;
        keepFrom = i;
    }
    if (keepFrom > 0) history.remove(0, keepFrom);
}

void TextCompareSession::recordChange(const BufferState &before)
{
    if (before.left == m_left.lines() && before.right == m_right.lines()) return;
    appendHistory(m_undo, before);
    m_redo.clear();
}

void TextCompareSession::restoreBuffers(const BufferState &buffers)
{
    // Only content is restored. Paths, original disk snapshots and encoding stay
    // current so Undo after Save correctly becomes an unsaved content change.
    if (buffers.left != m_left.lines()) m_left.replaceLines(0, m_left.lines().size(), buffers.left);
    if (buffers.right != m_right.lines()) m_right.replaceLines(0, m_right.lines().size(), buffers.right);
    recompute();
    if (m_focusModifications) emit currentDifferenceChanged(m_currentDifference);
}

bool TextCompareSession::canRestoreBuffers(const BufferState &buffers) const
{
    return (!m_leftReadOnly || buffers.left == m_left.lines())
        && (!m_rightReadOnly || buffers.right == m_right.lines());
}

bool TextCompareSession::canUndo() const
{
    return state() == State::Open && !m_undo.isEmpty() && canRestoreBuffers(m_undo.last());
}

bool TextCompareSession::canRedo() const
{
    return state() == State::Open && !m_redo.isEmpty() && canRestoreBuffers(m_redo.last());
}

void TextCompareSession::undo()
{
    if (state() != State::Open || m_undo.isEmpty()) return;
    if (!canUndo()) { setStatusText(tr("Undo would change a read-only side.")); return; }
    appendHistory(m_redo, bufferState());
    restoreBuffers(m_undo.takeLast());
}

void TextCompareSession::redo()
{
    if (state() != State::Open || m_redo.isEmpty()) return;
    if (!canRedo()) { setStatusText(tr("Redo would change a read-only side.")); return; }
    appendHistory(m_undo, bufferState());
    restoreBuffers(m_redo.takeLast());
}

bool TextCompareSession::findText(const QString &text, bool backward, bool caseSensitive)
{
    auto *view = qobject_cast<TextCompareView *>(widget());
    return view && view->findText(text, backward, caseSensitive);
}
bool TextCompareSession::hasSearchText() const
{
    const auto *view = qobject_cast<TextCompareView *>(widget());
    return view && view->hasSearchText();
}
bool TextCompareSession::goToLine(int oneBasedLine, bool left)
{
    auto *view = qobject_cast<TextCompareView *>(widget());
    return view && view->goToLine(oneBasedLine, left);
}
void TextCompareSession::findText()
{
    if (auto *view = qobject_cast<TextCompareView *>(widget())) view->promptFind();
}
void TextCompareSession::findNext()
{
    if (auto *view = qobject_cast<TextCompareView *>(widget())) view->repeatFind(false);
}
void TextCompareSession::findPrevious()
{
    if (auto *view = qobject_cast<TextCompareView *>(widget())) view->repeatFind(true);
}
void TextCompareSession::goToLine()
{
    if (auto *view = qobject_cast<TextCompareView *>(widget())) view->promptGoToLine();
}
void TextCompareSession::editSide(bool left)
{
    if (isSideReadOnly(left)) { setStatusText(tr("This side is read-only.")); return; }
    if (auto *view = qobject_cast<TextCompareView *>(widget())) view->edit(left);
}

void TextCompareSession::setReadOnly(bool left, bool right)
{
    if (m_leftReadOnly == left && m_rightReadOnly == right) return;
    m_leftReadOnly = left;
    m_rightReadOnly = right;
    updateStatus();
    emit readOnlyChanged();
}

bool TextCompareSession::canSaveNow() const
{
    return isDirty() && !(m_leftReadOnly && m_left.isModified())
        && !(m_rightReadOnly && m_right.isModified());
}

void TextCompareSession::setUseLocalShortcuts(bool enabled)
{
    if (m_useLocalShortcuts == enabled) return;
    m_useLocalShortcuts = enabled;
    emit localShortcutsChanged(enabled);
}

}
