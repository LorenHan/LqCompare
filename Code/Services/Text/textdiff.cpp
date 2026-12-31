#include "textdiff.h"
#include "intraline.h"
#include "linesimilarity.h"

#include <QBitArray>
#include <QHash>
#include <QPair>
#include <QSet>
#include <QVarLengthArray>
#include <algorithm>

namespace LqCompare { namespace Text {
namespace {
QVector<QString> keys(const QVector<Line> &lines, const QVector<Line> &other,
                      const CompareOptions &options)
{
    QVector<QString> result;
    result.reserve(lines.size());
    for (int i = 0; i < lines.size(); ++i) {
        Eol eol = lines[i].eol;
        if (options.ignoreFinalNewline && i + 1 == lines.size() && eol == Eol::None
            && !other.isEmpty()) eol = other.last().eol;
        // Absence of a final newline is independent of the LF/CRLF/CR rule.
        int ending = static_cast<int>(eol);
        if (options.ignoreEol && ending) ending = 1;
        result.append(normalizedLine(lines[i].text, options) + QChar(0) + QChar(ending));
    }
    return result;
}

struct Range { int a; int n; int b; int m; bool equal; };

// 对齐区间的收集器。Myers 与 Patience **共用**它，一起把结论追加到同一份区间表里。
//
// 共用不是为了少写几行，而是为了让「切换算法不改变视图契约」在结构上成立：
// 两者产出的区间在同一个容器里按同一条规则合并，然后由同一个收尾循环翻译成
// blocks / rows。若两种算法各攒各的区间再拼起来，块边界会在拼接处出现两套口径。
//
// 预算与「受限」标记也放在这里。Patience 的锚点之间会嵌 Myers 回退，
// 若两边各记一份预算，同一份输入在两种算法下的 `alignmentLimited` 就会不一致——
// 而那是界面判断要不要提示「只做了粗略对齐」的唯一依据。
class AlignmentBuilder
{
public:
    QVector<Range> ranges;
    qint64 budget = 12000000;
    bool limited = false;

    void append(int ai, int n, int bi, int m, bool equal)
    {
        if (!n && !m) return;
        if (!ranges.isEmpty() && ranges.last().equal == equal) {
            ranges.last().n += n;
            ranges.last().m += m;
        } else ranges.append({ai, n, bi, m, equal});
    }
};

class Myers
{
public:
    const QVector<QString> &a;
    const QVector<QString> &b;
    AlignmentBuilder *out;

    // Return the meeting point of forward/reverse furthest-reaching paths.
    // The vectors die before recursive calls, keeping peak memory linear.
    QPair<int, int> bisect(int ai, int n, int bi, int m)
    {
        const int maxD = (n + m + 1) / 2;
        const int offset = maxD + 1;
        QVector<int> forward(2 * maxD + 3, -1), reverse(2 * maxD + 3, -1);
        forward[offset + 1] = reverse[offset + 1] = 0;
        const int delta = n - m;
        const bool odd = (delta % 2 != 0);
        int fStart = 0, fEnd = 0, rStart = 0, rEnd = 0;
        for (int d = 0; d <= maxD && out->budget > 0; ++d) {
            for (int k = -d + fStart; k <= d - fEnd; k += 2) {
                if (--out->budget <= 0) break;
                const int index = offset + k;
                int x = k == -d || (k != d && forward[index - 1] < forward[index + 1])
                    ? forward[index + 1] : forward[index - 1] + 1;
                int y = x - k;
                while (x < n && y < m && x >= 0 && y >= 0 && a[ai + x] == b[bi + y]) {
                    ++x; ++y; --out->budget;
                }
                forward[index] = x;
                if (x > n) fEnd += 2;
                else if (y > m) fStart += 2;
                else if (odd) {
                    const int reverseIndex = offset + delta - k;
                    if (reverseIndex >= 0 && reverseIndex < reverse.size()
                        && reverse[reverseIndex] != -1 && x >= n - reverse[reverseIndex])
                        return {x, y};
                }
            }
            for (int k = -d + rStart; k <= d - rEnd; k += 2) {
                if (--out->budget <= 0) break;
                const int index = offset + k;
                int x = k == -d || (k != d && reverse[index - 1] < reverse[index + 1])
                    ? reverse[index + 1] : reverse[index - 1] + 1;
                int y = x - k;
                while (x < n && y < m && x >= 0 && y >= 0
                       && a[ai + n - x - 1] == b[bi + m - y - 1]) {
                    ++x; ++y; --out->budget;
                }
                reverse[index] = x;
                if (x > n) rEnd += 2;
                else if (y > m) rStart += 2;
                else if (!odd) {
                    const int forwardIndex = offset + delta - k;
                    if (forwardIndex >= 0 && forwardIndex < forward.size()
                        && forward[forwardIndex] != -1) {
                        const int fx = forward[forwardIndex];
                        const int fy = fx - (delta - k);
                        if (fx >= n - x) return {fx, fy};
                    }
                }
            }
        }
        return {-1, -1};
    }

    void run(int ai, int n, int bi, int m, int depth = 0)
    {
        int prefix = 0;
        while (prefix < n && prefix < m && a[ai + prefix] == b[bi + prefix]) ++prefix;
        out->append(ai, prefix, bi, prefix, true);
        ai += prefix; bi += prefix; n -= prefix; m -= prefix;
        int suffix = 0;
        while (suffix < n && suffix < m && a[ai + n - suffix - 1] == b[bi + m - suffix - 1]) ++suffix;
        const int nn = n - suffix, mm = m - suffix;
        if (!nn || !mm) out->append(ai, nn, bi, mm, false);
        else if (depth >= 96 || out->budget <= 0) {
            out->limited = true;
            out->append(ai, nn, bi, mm, false);
        } else {
            // Avoid quadratic work for completely unrelated files/ranges.
            QSet<QString> common;
            for (int i = 0; i < nn; ++i) common.insert(a[ai + i]);
            bool any = false;
            for (int i = 0; i < mm && !any; ++i) any = common.contains(b[bi + i]);
            common.clear();
            common.squeeze();
            if (!any) out->append(ai, nn, bi, mm, false);
            else {
                const auto split = bisect(ai, nn, bi, mm);
                if (split.first < 0 || (split.first == 0 && split.second == 0)
                    || (split.first == nn && split.second == mm)) {
                    out->limited = true;
                    out->append(ai, nn, bi, mm, false);
                } else {
                    run(ai, split.first, bi, split.second, depth + 1);
                    run(ai + split.first, nn - split.first, bi + split.second, mm - split.second, depth + 1);
                }
            }
        }
        out->append(ai + nn, suffix, bi + mm, suffix, true);
    }
};

// 严格递增的最长子序列，返回**下标**（Patience 挑选锚点的那一步）。
//
// 为什么不用更短的写法：
//  * 按值排序 / 非严格递增的比较会把同一个右侧位置用两次，于是「一个锚点」变成
//    「两条边指向同一行」，收尾时行覆盖会出现重叠；
//  * 用 `QSet`/`QHash` 的迭代顺序来打破并列，会让同一份输入两次跑出不同的块边界。
//    本仓已经吃过一次「两个不同的量在夹具上恰好重合」的亏——不确定性比错误更难查，
//    因为它只在某些样本上出现，而回归测试恰好不覆盖那些样本。
// 因此这里用标准的 patience sorting（`tails[k]` 记录长度为 k+1 的候选子序列里
// 结尾最小的那个下标），比较写成 `<` 以保证严格递增。
//
// 补一句「为什么这里的严格性**当前**推不出差别」：候选的右侧下标天然互不相同
// ——每个候选来自一个两侧都唯一的键，而唯一键在右侧只出现一次，两个不同的键
// 不可能落在同一行。所以把 `<` 改成 `<=` 在这份实现里是等价变异，跑不出来。
// 仍然写 `<`：这条不变量由**调用方**（`uniqueAnchors` 的计数判定）保证，
// 上层一旦放宽，非严格的最长「递增」子序列会把同一个右侧位置用两次，
// 而锚点循环是按「右下标严格递增」推进的，重复取值会让下一段的右侧长度算成负数。
// 反向验证时如果这一处报「漏检」，先怀疑是不是上层被改宽了，不要先改这里。
QVector<int> longestStrictlyIncreasing(const QVector<int> &values)
{
    QVector<int> tails;
    QVector<int> previous(values.size(), -1);
    for (int i = 0; i < values.size(); ++i) {
        int low = 0, high = tails.size();
        while (low < high) {
            const int mid = low + (high - low) / 2;
            if (values[tails[mid]] < values[i]) low = mid + 1;
            else high = mid;
        }
        previous[i] = low > 0 ? tails[low - 1] : -1;
        if (low == tails.size()) tails.append(i);
        else tails[low] = i;
    }
    QVector<int> result(tails.size());
    int cursor = tails.isEmpty() ? -1 : tails.last();
    for (int k = tails.size() - 1; k >= 0; --k) {
        result[k] = cursor;
        cursor = previous[cursor];
    }
    return result;
}

// Myers 超出预算后只在未决区间内重找相同行。出现次数相同的重复行按
// 出现次序配对，最后保留单调子序列。所有确认相等的行都来自完整对齐键。
void recoverEqualLines(const QVector<QString> &a, const QVector<QString> &b, AlignmentBuilder &builder)
{
    QVector<Range> ranges;
    ranges.swap(builder.ranges);
    for (const auto &r : ranges) {
        if (r.equal || !r.n || !r.m) {
            builder.append(r.a, r.n, r.b, r.m, r.equal);
            continue;
        }
        struct Positions { int count = 0; int next = -1; int available = 0; };
        QHash<QString, Positions> index;
        for (int i = 0; i < r.n; ++i) ++index[a[r.a + i]].count;
        QVector<int> next(r.m, -1);
        for (int j = r.m - 1; j >= 0; --j) {
            auto found = index.find(b[r.b + j]);
            if (found == index.end()) continue;
            next[j] = found->next;
            found->next = j;
            ++found->available;
        }
        QVector<int> from, to;
        for (int i = 0; i < r.n; ++i) {
            auto &positions = index[a[r.a + i]];
            if (positions.count != positions.available) continue;
            from.append(i);
            to.append(positions.next);
            positions.next = next[positions.next];
        }
        int left = 0, right = 0;
        for (int k : longestStrictlyIncreasing(to)) {
            builder.append(r.a + left, from[k] - left, r.b + right, to[k] - right, false);
            builder.append(r.a + from[k], 1, r.b + to[k], 1, true);
            left = from[k] + 1;
            right = to[k] + 1;
        }
        builder.append(r.a + left, r.n - left, r.b + right, r.m - right, false);
    }
}

// 大量增删夹着少量改写时，先按两侧出现次数相同的标识符和行首尾片段
// 建立候选，再核对实际相似度。每个特征在同一行只计一次。
QStringList lineFeatures(const QString &text)
{
    QStringList features;
    if (text.size() >= 10) {
        features << QLatin1Char('<') + text.left(10) << QLatin1Char('>') + text.right(10);
    }
    for (int i = 0; i < text.size() && features.size() < 10;) {
        if (!text[i].isLetterOrNumber() && text[i] != '_') { ++i; continue; }
        const int start = i++;
        while (i < text.size() && (text[i].isLetterOrNumber() || text[i] == '_')) ++i;
        const int length = i - start;
        if (length > 64 || (length == 1 && !text[start].isLetter())) continue;
        const auto token = text.mid(start, length);
        if (!features.contains(token)) features.append(token);
    }
    // 生成代码中的序号可能在长标识符或多层条件之后，前几个单词常常完全相同。
    for (int i = 0; i < text.size() && features.size() < 14;) {
        if (!text[i].isDigit()) { ++i; continue; }
        const int start = i++;
        while (i < text.size() && text[i].isDigit()) ++i;
        if (i - start < 2 || i - start > 32) continue;
        const auto digits = QLatin1Char('#') + text.mid(start, i - start);
        if (!features.contains(digits)) features.append(digits);
    }
    // 对短表达式保留操作符所在的位置和长度。标点本身变化时仍能找到同形候选。
    if (text.size() <= 80) {
        QString shape = text;
        bool hasOperator = false;
        for (auto &ch : shape)
            if (!ch.isLetterOrNumber() && !ch.isSpace() && ch != '_') {
                ch = QLatin1Char('.');
                hasOperator = true;
            }
        if (hasOperator) features.append(QLatin1Char('=') + shape);
    }
    return features;
}

int sparseScore(const QString &source, const QString &target, int threshold, qint64 &budget)
{
    const int shorter = qMin(source.size(), target.size());
    const qint64 total = qint64(source.size()) + target.size();
    if (total > budget) return -1;
    if (source == target) return 100;
    const auto percentage = [total](int common) { return int((200LL * common + total / 2) / total); };
    if (!isSimilarEnough(percentage(shorter), threshold)) return -1;
    int prefix = 0, suffix = 0;
    while (prefix < shorter && source[prefix] == target[prefix]) ++prefix;
    while (suffix < shorter - prefix &&
           source[source.size() - 1 - suffix] == target[target.size() - 1 - suffix]) ++suffix;
    const int common = prefix + suffix;
    const qint64 work = qint64(source.size() - common) * (target.size() - common) + total + 1;
    if (work <= budget && work <= 4000000) {
        budget -= work;
        return lineSimilarityPercent(source, target);
    }
    // 两个远隔的字符变化会让整段 LCS 矩阵超限。用有界行内差异确认公共子序列，
    // 即使结果只保留部分公共片段，分值也是保守下界，不能把不同的行算成百分之百相同。
    const qint64 bounded = total + 262144;
    if (bounded > budget) return -1;
    budget -= bounded;
    const auto changes = inlineChanges(source, target);
    if (changes.changes.isEmpty()) return 100;
    int matched = source.size();
    for (const auto &change : changes.changes) matched -= change.leftLength;
    return qMin(99, percentage(matched));
}

QVector<SimilarityPair> sparsePairs(const QVector<QString> &a, const QVector<QString> &b,
                                    const Range &range, int threshold, qint64 &budget,
                                    bool uniqueIdentifiersOnly = false)
{
    const bool flip = range.n > range.m;
    const int n = flip ? range.m : range.n, m = flip ? range.n : range.m;
    const auto text = [&](bool small, int row) {
        const QString &key = small != flip ? a[range.a + row] : b[range.b + row];
        return key.left(key.size() - 2); // 去掉对齐键末尾的分隔符与行尾标记。
    };
    struct Occurrence {
        int smallCount = 0;
        int largeCount = 0;
        int last = -1;
        QVector<int> earlier;
    };
    QHash<QString, Occurrence> index;
    constexpr int maximumFeatures = 200000;
    // 先给每一行的记录编号预留位置。否则前面的行占满全部索引后，后半段会失去
    // 标识符，只能靠文件首尾的位置猜测。实际出现次数仍由下面的完整扫描统计。
    if (!uniqueIdentifiersOnly && n > maximumFeatures / 15) {
        for (int i = 0; i < n && index.size() < maximumFeatures; ++i) {
            const auto features = lineFeatures(text(true, i));
            // 类型名也可能含有数字。优先保留较长的编号，同长则取更完整的标识符。
            QString identifier;
            int bestDigits = 0;
            for (const auto &feature : features) {
                if (!feature.front().isLetter() && feature.front() != '#') continue;
                int run = 0, digits = 0;
                for (const auto c : feature) {
                    run = c.isDigit() ? run + 1 : 0;
                    digits = qMax(digits, run);
                }
                if (digits > bestDigits || (digits && digits == bestDigits && feature.size() > identifier.size())) {
                    identifier = feature;
                    bestDigits = digits;
                }
            }
            if (!identifier.isEmpty()) index.insert(identifier, Occurrence{});
        }
    }
    for (int i = 0; i < n; ++i) {
        for (const auto &feature : lineFeatures(text(true, i))) {
            if (uniqueIdentifiersOnly && (feature.size() < 4 || !feature.at(0).isLetter())) continue;
            if (index.size() >= maximumFeatures && !index.contains(feature)) continue;
            ++index[feature].smallCount;
        }
    }
    // 逆序记录位置，取出时按原始行序一一对应。唯一特征无需单独分配数组。
    for (int j = m - 1; j >= 0 && !index.isEmpty(); --j) {
        for (const auto &feature : lineFeatures(text(false, j))) {
            auto it = index.find(feature);
            if (it == index.end()) continue;
            if (uniqueIdentifiersOnly && it->smallCount != 1) continue;
            ++it->largeCount;
            if (it->largeCount > it->smallCount) continue;
            if (it->last < 0) it->last = j;
            else it->earlier.append(j);
        }
    }

    QVector<int> smallRows, largeRows;
    for (int i = 0; i < n && budget > 0; ++i) {
        const auto source = text(true, i);
        QVector<int> candidates;
        QVarLengthArray<int, 16> unique;
        for (const auto &feature : lineFeatures(source)) {
            auto hit = index.find(feature);
            if (hit == index.end() || hit->smallCount != hit->largeCount) continue;
            const int j = hit->earlier.isEmpty() ? hit->last : hit->earlier.takeLast();
            if (!candidates.contains(j)) candidates.append(j);
            if (hit->smallCount == 1) unique.append(j);
        }
        // 补上从首尾两端对齐的候选，重复行没有唯一标识符时仍能保留连续的改写。
        if (!uniqueIdentifiersOnly) {
            if (!candidates.contains(i)) candidates.append(i);
            if (!candidates.contains(m - n + i)) candidates.append(m - n + i);
        }
        int best = -1, bestScore = -1;
        for (const int j : candidates) {
            const auto target = text(false, j);
            if (uniqueIdentifiersOnly && source == target) continue;
            const int score = sparseScore(source, target, threshold, budget);
            if (!isSimilarEnough(score, threshold)) continue;
            // 相似度接近时优先两侧各出现一次的标识符，重复模板不能挤掉原记录。
            const int rank = score + (unique.contains(j) ? 4 : 0);
            if (rank > bestScore) {
                bestScore = rank;
                best = j;
            }
        }
        if (best >= 0) {
            smallRows.append(i);
            largeRows.append(best);
        }
    }
    QVector<SimilarityPair> result;
    for (int k : longestStrictlyIncreasing(largeRows)) {
        if (flip) result.append({largeRows[k], smallRows[k]});
        else result.append({smallRows[k], largeRows[k]});
    }
    return result;
}

// ── Patience（TXT-003）─────────────────────────────────────────────────────
//
// 为什么值得单独一套：Myers 求的是「最短编辑脚本」，它对**重复行**没有偏好。
// 于是一份「把某个函数搬到文件另一处」的改动，Myers 会在几十个 `}` / `}` / 空行里
// 挑一组最省事的配对，界面上表现为「一大片毫不相干的代码被标成改了」。
// Patience 先把**两侧都只出现一次**的行配起来当锚点——唯一行不会配错，
// 它没有同一个候选的第二个副本——锚点之间再递归。
//
// 关键取舍一：**锚点之间仍然递归走 Patience，而那一段没有唯一行时就交给 Myers**。
// 回退不是异常路径而是常规路径：真实文件里「唯一行」可能只占少数（压缩过的 JSON、
// 日志、生成代码、大段重复的表格行），若把「没有唯一行」当成「没有对齐」，
// 这些文件反而比 Myers 更差——会退化成一堆零匹配的大替换块。完成标准第 2 条
// 「平滑回退到 Myers，而不是退化为零匹配」说的就是这件事。
//
// 关键取舍二：**回归深度到顶时也交给 Myers，而不是产出一个大替换块**。
// Myers 自己有深度上限（96）与预算兜底，它的最坏情况是有界的；直接产出替换块
// 不会更快，只会更不准。因此这里没有「patience 自己宣布受限」的分支，
// `alignmentLimited` 永远由 Myers 的预算或深度决定——只有一个来源，不会互相矛盾。
//
// 关键取舍三：**唯一行靠「计数 == 1」判定，不靠「文本出现过一次」**。
// 计数用规范化后的键（`keys()` 已经按 ignoreCase / whitespace / EOL 全部处理过），
// 因此「忽略大小写后变成唯一行」与「不忽略时是重复行」两种情形都能正确归位，
// 不需要在本文件里再解一遍选项。
class Patience
{
public:
    const QVector<QString> &a;
    const QVector<QString> &b;
    AlignmentBuilder *out;

    // 锚点递归的深度上限。它不是防御性代码：恶意输入可以让每一层只剥离一两条唯一行，
    // 那时递归深度就与行数同阶、栈深也跟着同阶。到顶交给 Myers（见上面取舍二）。
    static constexpr int MaximumDepth = 64;

    // 返回本段里「两侧都只出现一次、且右侧下标递增」的锚点（左侧下标、右侧下标）。
    QVector<QPair<int, int>> uniqueAnchors(int ai, int n, int bi, int m) const
    {
        QHash<QString, int> countA, countB, indexB;
        countA.reserve(n);
        countB.reserve(m);
        indexB.reserve(m);
        for (int i = 0; i < n; ++i) ++countA[a[ai + i]];
        for (int j = 0; j < m; ++j) {
            ++countB[b[bi + j]];
            // 只用来给「唯一」的键定位，因此重复键留下的是最后一次出现的位置——
            // 但重复键根本不会被查（下面先判计数），所以这个值不会被用到。
            indexB.insert(b[bi + j], j);
        }
        // 按左侧顺序收集候选，于是「左侧下标递增」天然成立，LIS 只需要管右侧。
        QVector<int> candidateLeft, candidateRight;
        for (int i = 0; i < n; ++i) {
            const QString &key = a[ai + i];
            if (countA.value(key) != 1 || countB.value(key) != 1) continue;
            candidateLeft.append(i);
            candidateRight.append(indexB.value(key));
        }
        if (candidateRight.isEmpty()) return {};
        const QVector<int> picked = longestStrictlyIncreasing(candidateRight);
        QVector<QPair<int, int>> anchors;
        anchors.reserve(picked.size());
        for (int index : picked)
            anchors.append({ai + candidateLeft[index], bi + candidateRight[index]});
        return anchors;
    }

    void run(int ai, int n, int bi, int m, int depth = 0)
    {
        int prefix = 0;
        while (prefix < n && prefix < m && a[ai + prefix] == b[bi + prefix]) ++prefix;
        out->append(ai, prefix, bi, prefix, true);
        ai += prefix; bi += prefix; n -= prefix; m -= prefix;
        int suffix = 0;
        while (suffix < n && suffix < m && a[ai + n - suffix - 1] == b[bi + m - suffix - 1]) ++suffix;
        const int nn = n - suffix, mm = m - suffix;
        if (!nn || !mm) out->append(ai, nn, bi, mm, false);
        else if (depth >= MaximumDepth) {
            Myers{a, b, out}.run(ai, nn, bi, mm);
        } else {
            const QVector<QPair<int, int>> anchors = uniqueAnchors(ai, nn, bi, mm);
            if (anchors.isEmpty()) {
                Myers{a, b, out}.run(ai, nn, bi, mm);
            } else {
                int pa = ai, pb = bi;
                for (const QPair<int, int> &anchor : anchors) {
                    run(pa, anchor.first - pa, pb, anchor.second - pb, depth + 1);
                    out->append(anchor.first, 1, anchor.second, 1, true);
                    pa = anchor.first + 1;
                    pb = anchor.second + 1;
                }
                run(pa, ai + nn - pa, pb, bi + mm - pb, depth + 1);
            }
        }
        out->append(ai + nn, suffix, bi + mm, suffix, true);
    }
};

// 相同函数体可能先对到了新加的函数，导致真正修改的签名落到另一段。
// 只在已配对行还出现在增删区间时尝试重新定位，且必须保留短侧每个原有相同行。
void refineRepeatedLines(const QVector<QString> &a, const QVector<QString> &b, AlignmentBuilder &builder,
                         Alignment alignment, int threshold)
{
    if (builder.limited || builder.ranges.size() < 2 || a.size() == b.size()) return;
    const bool flip = a.size() > b.size();
    const auto &larger = flip ? a : b;
    const auto changed = [flip](const Range &range) { return !range.equal && (flip ? range.m : range.n); };
    if (std::none_of(builder.ranges.cbegin(), builder.ranges.cend(), changed)) return;
    QSet<QString> unpaired;
    for (const auto &range : builder.ranges) {
        if (range.equal) continue;
        const int start = flip ? range.a : range.b;
        const int length = flip ? range.n : range.m;
        for (int j = 0; j < length; ++j) unpaired.insert(larger.at(start + j));
    }
    bool ambiguous = false;
    for (const auto &range : builder.ranges) {
        if (!range.equal) continue;
        for (int i = 0; i < range.n && !ambiguous; ++i)
            ambiguous = unpaired.contains(a.at(range.a + i));
        if (ambiguous) break;
    }
    if (!ambiguous) return;
    unpaired.clear();

    qint64 budget = similarityPairingBudget();
    const auto anchors = sparsePairs(a, b, {0, a.size(), 0, b.size(), false}, qMax(65, threshold), budget, true);
    if (anchors.isEmpty()) return;
    AlignmentBuilder segment;
    segment.budget = builder.budget;
    QVector<Range> ranges;
    int ai = 0, bi = 0;
    const auto appendUntil = [&](int x, int y) {
        if (alignment == Alignment::Patience)
            Patience{a, b, &segment}.run(ai, x - ai, bi, y - bi);
        else Myers{a, b, &segment}.run(ai, x - ai, bi, y - bi);
        ranges += segment.ranges;
        segment.ranges.clear();
    };
    for (const auto &anchor : anchors) {
        appendUntil(anchor.left, anchor.right);
        if (segment.limited) return;
        ranges.append({anchor.left, 1, anchor.right, 1, false});
        ai = anchor.left + 1;
        bi = anchor.right + 1;
    }
    appendUntil(a.size(), b.size());
    if (segment.limited) return;
    QBitArray retained(qMin(a.size(), b.size()));
    for (const auto &range : ranges)
        if (range.equal)
            for (int i = 0; i < range.n; ++i) retained.setBit((flip ? range.b : range.a) + i);
    for (const auto &range : builder.ranges) {
        if (!range.equal) continue;
        for (int i = 0; i < range.n; ++i)
            if (!retained.testBit((flip ? range.b : range.a) + i)) return;
    }
    builder.ranges.swap(ranges);
}

// 表里具名的那一条是不是「已实现」。`availableAlignments()` 与 `compare()` 的取值
// 兜底都用它，避免两处各写一遍过滤条件（写歪一处就会出现「下拉里没有它、
// 但传进来照样算」这种半可选状态）。
bool hasImplementedDescriptor(const QVector<AlignmentDescriptor> &table, Alignment alignment)
{
    for (const AlignmentDescriptor &descriptor : table)
        if (descriptor.alignment == alignment) return descriptor.implemented;
    return false;
}
}

// 规范化链本体。**只此一份**：`keys()` 走它，测试也走它，
// 因此「链里有几步、按什么顺序」这件事不存在第二个说法。
//
// 顺序上先做大小写折叠、再做空白处理。这两步**可交换**（折叠既不会造出空白、
// 也不会吃掉空白），所以这个顺序不是契约的一部分——把它调换不会、也不该让任何用例变红。
// 真正是契约的是「两步都做、两侧都做、做完才判等」，那三条各有用例守着。
QString normalizedLine(const QString &text, const CompareOptions &options)
{
    // 替换规则（TXT-012）排在链的**最前面**，先于大小写折叠与空白模式。
    // 理由见 `CompareOptions::replacements`：规则的正则是对原文写的。
    QString result = text;
    if (!options.replacements.isEmpty()) {
        // 原文中的尖括号不能与规则产生的 <NUM>、<DATE> 等占位符混淆。
        result.replace(QLatin1Char('<'), QStringLiteral("<<"));
        result = options.replacements.apply(result);
    }
    if (options.ignoreCase) result = result.toCaseFolded();
    if (options.whitespace == Whitespace::IgnoreChanges) return result.simplified();
    if (options.whitespace == Whitespace::IgnoreAll) {
        QString compact;
        compact.reserve(result.size());
        for (const QChar ch : result) if (!ch.isSpace()) compact += ch;
        return compact;
    }
    return result;
}

Result compare(const QVector<Line> &left, const QVector<Line> &right, const CompareOptions &options)
{
    const auto a = keys(left, right, options);
    const auto b = keys(right, left, options);
    // `Alignment` 是 enum class，但取值可能来自会话文件 / 命令行 / 设置仓库，
    // 那些地方存的是整数，读回来可能落在枚举之外。落下界的取值必须退到默认算法，
    // **不能**落进「什么都不跑」的分支——那会返回一个零块零行的 `Result`，
    // 在界面上表现为「两份文件完全一样」，是最危险的一种错。
    Alignment selected = options.alignment;
    if (!hasImplementedDescriptor(alignmentTable(), selected)) selected = defaultAlignment();
    AlignmentBuilder builder;
    switch (selected) {
    case Alignment::Myers:
        Myers{a, b, &builder}.run(0, a.size(), 0, b.size());
        break;
    case Alignment::Patience:
        Patience{a, b, &builder}.run(0, a.size(), 0, b.size());
        break;
    }
    if (builder.limited) recoverEqualLines(a, b, builder);
    if (options.alignSimilarLines)
        refineRepeatedLines(a, b, builder, selected, options.similarityThreshold);
    qint64 sparseBudget = similarityPairingBudget();
    Result result;
    result.alignmentLimited = builder.limited;
    auto addBlock = [&](Change change, int ai, int n, int bi, int m) {
        if (!result.blocks.isEmpty() && result.blocks.last().change == change) {
            Block &last = result.blocks.last();
            last.leftCount += n;
            last.rightCount += m;
        } else result.blocks.append({change, ai, n, bi, m, 0, 0});
    };
    for (const Range &range : builder.ranges) {
        if (range.equal) {
            for (int i = 0; i < range.n; ++i)
                addBlock(left[range.a + i] == right[range.b + i] ? Change::Equal : Change::Ignored,
                         range.a + i, 1, range.b + i, 1);
            continue;
        }
        if (!range.n) { addBlock(Change::Insert, range.a, 0, range.b, range.m); continue; }
        if (!range.m) { addBlock(Change::Delete, range.a, range.n, range.b, 0); continue; }
        // 两侧都有行：这一段怎么呈现由「相似行对齐」决定（TXT-005）。
        //
        // 关闭开关时**整段**拆成删除块 + 新增块两条独立块，不做任何逐对判断：
        // 「有些行配上、有些行不配」是开关打开时阈值该说的话，关掉开关还留一半
        // 配对等于开关没关。顺序固定「先删后增」——它同时也是 TXT-006
        // 「手动对齐」要合并的那对相邻块的前置条件。
        if (!options.alignSimilarLines) {
            addBlock(Change::Delete, range.a, range.n, range.b, 0);
            addBlock(Change::Insert, range.a + range.n, 0, range.b, range.m);
            continue;
        }
        SimilarityPlan plan = pairSimilarLines(left, range.a, range.n, right, range.b, range.m,
                                                     options, options.similarityThreshold);
        if (plan.limited) {
            result.similarityPairingLimited = true;
            // 等长也可能两端分别有等量的删除和新增，不能直接把整段算作逐行修改。
            plan.pairs = sparsePairs(a, b, range, options.similarityThreshold, sparseBudget);
            if (range.n == range.m && !plan.pairs.isEmpty()
                && options.similarityThreshold == defaultSimilarityThreshold()
                && std::all_of(plan.pairs.cbegin(), plan.pairs.cend(),
                               [](const SimilarityPair &pair) { return pair.left == pair.right; })) {
                // 没有任何错位证据时保持等长大段原有的按位回退约定。
                addBlock(Change::Replace, range.a, range.n, range.b, range.m);
                continue;
            }
        } else if (range.n != range.m && !plan.pairs.isEmpty()) {
            // 新增的同模板记录可能只改了编号，比真正更新了值的旧记录更像原文。
            // 全部短侧行都有保序的唯一标识符时才覆盖分数最优的普通配对。
            const auto anchors = sparsePairs(a, b, range, qMax(65, options.similarityThreshold), sparseBudget, true);
            if (anchors.size() == qMin(range.n, range.m)) plan.pairs = anchors;
        }
        // 按配对结果铺块。删除永远排在新增之前，且左右两侧的行下标都只增不减——
        // 于是「块首尾相接铺满两侧」这条不变量（`Tests/Text` 的快照用例逐块断言它）
        // 在这里是结构性成立的，不需要额外维护游标。
        const QVector<SimilarityPair> &pairs = plan.pairs;
        int li = 0, ri = 0, pi = 0;
        while (li < range.n || ri < range.m) {
            if (pi < pairs.size() && pairs[pi].left == li && pairs[pi].right == ri) {
                // 相邻的配对被 `addBlock` 合并成一个替换块，因此「连续若干行被改写」
                // 仍然是一块而不是 N 块——与 TXT-002 的块边界口径保持一致。
                addBlock(Change::Replace, range.a + li, 1, range.b + ri, 1);
                ++li; ++ri; ++pi;
                continue;
            }
            if (li < range.n && (pi >= pairs.size() || pairs[pi].left > li)) {
                addBlock(Change::Delete, range.a + li, 1, range.b + ri, 0);
                ++li;
                continue;
            }
            if (ri < range.m) {
                addBlock(Change::Insert, range.a + li, 0, range.b + ri, 1);
                ++ri;
                continue;
            }
            // 走到这里说明 `ri == range.m` 且左侧还有行（`pi` 指向的配对左侧下标
            // 已经落在身后，正常不会出现）。剩下的左侧行一律按删除处理，
            // 保证循环一定前进、且不会有行被丢掉。
            addBlock(Change::Delete, range.a + li, 1, range.b + ri, 0);
            ++li;
        }
    }
    for (int index = 0; index < result.blocks.size(); ++index) {
        Block &block = result.blocks[index];
        block.firstRow = result.rows.size();
        block.rowCount = std::max(block.leftCount, block.rightCount);
        if (block.change == Change::Ignored) ++result.ignoredBlocks;
        else if (block.change != Change::Equal) result.differences.append(index);
        for (int i = 0; i < block.rowCount; ++i)
            result.rows.append({i < block.leftCount ? block.leftStart + i : -1,
                                i < block.rightCount ? block.rightStart + i : -1, index, block.change});
    }
    return result;
}

QVector<DifferenceRun> differenceRuns(const Result &result)
{
    QVector<DifferenceRun> runs;
    for (int index : result.differences) {
        if (!runs.isEmpty() && runs.last().lastBlock + 1 == index) runs.last().lastBlock = index;
        else runs.append({index, index});
    }
    return runs;
}

// -----------------------------------------------------------------------------
// 空白模式表
// -----------------------------------------------------------------------------

const QVector<WhitespaceDescriptor> &whitespaceTable()
{
    // 顺序即 `availableWhitespaces()` 的顺序，也就是界面下拉里的顺序。
    // `Exact` 排第一位不是因为它更好，而是因为它是 `CompareOptions::whitespace`
    // 的出厂值、也是「不比、就看原文」这条最保守的行为——
    // 默认值取「第一条已实现的条目」，把保守的那条排在后面会让默认值随表顺序漂移。
    static const QVector<WhitespaceDescriptor> table{
        {Whitespace::Exact, "exact", true},
        {Whitespace::IgnoreChanges, "changes", true},
        {Whitespace::IgnoreAll, "all", true},
    };
    return table;
}

const char *whitespaceIdentifier(Whitespace whitespace)
{
    for (const WhitespaceDescriptor &descriptor : whitespaceTable())
        if (descriptor.whitespace == whitespace) return descriptor.identifier;
    return nullptr;
}

Whitespace defaultWhitespace(const QVector<WhitespaceDescriptor> &table)
{
    for (const WhitespaceDescriptor &descriptor : table)
        if (descriptor.implemented) return descriptor.whitespace;
    return Whitespace::Exact;
}

QVector<Whitespace> availableWhitespaces(const QVector<WhitespaceDescriptor> &table)
{
    QVector<Whitespace> result;
    result.reserve(table.size());
    for (const WhitespaceDescriptor &descriptor : table)
        if (descriptor.implemented) result.append(descriptor.whitespace);
    return result;
}

QStringList validateWhitespaceTable(const QVector<WhitespaceDescriptor> &table,
                                    const QVector<Whitespace> &expected)
{
    QStringList problems;
    if (table.isEmpty()) problems << QStringLiteral("空白模式表为空：一个可选模式都没有");
    QSet<QString> seenIdentifiers;
    QSet<int> seenModes;
    for (const WhitespaceDescriptor &descriptor : table) {
        // 枚举取值重复：界面会出现两行同义项，而读回时只有一个能生效。
        const int key = static_cast<int>(descriptor.whitespace);
        if (seenModes.contains(key))
            problems << QStringLiteral("空白模式（枚举值 %1）在表里出现了不止一次").arg(key);
        seenModes.insert(key);
        const QString identity = QString::fromLatin1(descriptor.identifier);
        if (identity.isEmpty()) {
            problems << QStringLiteral("空白模式（枚举值 %1）没有标识符，日志里无法区分").arg(key);
        } else if (seenIdentifiers.contains(identity)) {
            problems << QStringLiteral("空白模式的标识符「%1」重复，日志里分不出是哪一个").arg(identity);
        }
        seenIdentifiers.insert(identity);
    }
    // 规格点名的模式一个都不能少，而且**不能是「标了未实现」**——
    // 后者会把「少一个模式」从一次缺失变成一次静默的降级。
    for (Whitespace wanted : expected) {
        bool found = false, implemented = false;
        QString name = QStringLiteral("?");
        for (const WhitespaceDescriptor &descriptor : table) {
            if (descriptor.whitespace != wanted) continue;
            found = true;
            implemented = implemented || descriptor.implemented;
            // 名字从**传进来的这张表**里取，不是从生产表里取：
            // 报告要描述的是手上这张表，查生产表会把测试里故意写坏的那份说成别的样子。
            if (name == QStringLiteral("?")) name = QString::fromLatin1(descriptor.identifier);
        }
        if (!found) problems << QStringLiteral("规格点名的空白模式「%1」没有登记在表里").arg(name);
        else if (!implemented)
            problems << QStringLiteral("规格点名的空白模式「%1」被登记成未实现，规格被静默降级").arg(name);
    }
    return problems;
}

// -----------------------------------------------------------------------------
// 已实现的对齐算法清单
// -----------------------------------------------------------------------------

const QVector<AlignmentDescriptor> &alignmentTable()
{
    // 顺序即 `availableAlignments()` 的顺序。Myers 排第一位不是因为它更好，
    // 而是因为它是历史行为、也是 Patience 的回退底座——默认值取「第一条已实现的
    // 条目」，把底座排在后面会让默认值随表的顺序漂移。
    static const QVector<AlignmentDescriptor> table{
        {Alignment::Myers, "myers", true},
        {Alignment::Patience, "patience", true},
    };
    return table;
}

const char *alignmentIdentifier(Alignment alignment)
{
    for (const AlignmentDescriptor &descriptor : alignmentTable())
        if (descriptor.alignment == alignment) return descriptor.identifier;
    return nullptr;
}

Alignment defaultAlignment(const QVector<AlignmentDescriptor> &table)
{
    for (const AlignmentDescriptor &descriptor : table)
        if (descriptor.implemented) return descriptor.alignment;
    return Alignment::Myers;
}

QVector<Alignment> availableAlignments(const QVector<AlignmentDescriptor> &table)
{
    QVector<Alignment> result;
    result.reserve(table.size());
    for (const AlignmentDescriptor &descriptor : table)
        if (descriptor.implemented) result.append(descriptor.alignment);
    return result;
}

QStringList validateAlignmentTable(const QVector<AlignmentDescriptor> &table,
                                   const QVector<Alignment> &expected)
{
    QStringList problems;
    if (table.isEmpty()) problems << QStringLiteral("对齐算法表为空：一条可选算法都没有");
    QSet<QString> seen;
    for (const AlignmentDescriptor &descriptor : table) {
        const QString identity = QString::fromLatin1(descriptor.identifier);
        if (identity.isEmpty()) {
            problems << QStringLiteral("对齐算法（枚举值 %1）没有标识符，日志里无法区分")
                            .arg(static_cast<int>(descriptor.alignment));
            continue;
        }
        if (seen.contains(identity))
            problems << QStringLiteral("对齐算法标识符重复：%1").arg(identity);
        else seen.insert(identity);
    }
    bool anyImplemented = false;
    for (const AlignmentDescriptor &descriptor : table) anyImplemented |= descriptor.implemented;
    if (!anyImplemented)
        problems << QStringLiteral("没有任何已实现的对齐算法，默认算法将无处可取");
    for (Alignment wanted : expected) {
        const AlignmentDescriptor *found = nullptr;
        for (const AlignmentDescriptor &descriptor : table)
            if (descriptor.alignment == wanted) found = &descriptor;
        if (!found) {
            problems << QStringLiteral("对齐算法（枚举值 %1）没有登记在表里，因此不可选")
                            .arg(static_cast<int>(wanted));
        } else if (!found->implemented) {
            // 登记了却标成未实现，本身不违法（这正是那个标志位的用途：留给还没做的算法）。
            // 但**规格点名要求的**算法标成未实现，就意味着这条规格被悄悄降级——
            // 「清单里少一项」在界面上看不出来任何异常，所以必须被报出来。
            problems << QStringLiteral("规格要求的对齐算法 %1 登记为未实现，不会出现在可选清单里")
                            .arg(QString::fromLatin1(found->identifier));
        }
    }
    return problems;
}

} }
