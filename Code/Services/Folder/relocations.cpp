#include "relocations.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QSet>
#include <algorithm>

namespace LqCompare::Folder {
namespace {

constexpr int SampleLimit = 256 * 1024;
constexpr int MaxLines = 256;
constexpr int MaxLineLength = 1024;
constexpr int MaximumCandidates = 250000;
constexpr int MaximumPairsPerLine = 32 * 32;

struct Candidate {
    int entry;
    QString name;
    QByteArray digest;
    QVector<QByteArray> lines;
    bool available = true;
};

struct Positions {
    int left = -1, right = -1;
    void add(bool isLeft, int index)
    {
        int &position = isLeft ? left : right;
        position = position == -1 ? index : -2;
    }
};

bool cancelled(const std::atomic_bool *flag)
{
    return flag && flag->load(std::memory_order_relaxed);
}

bool unchanged(const Files::FileInfo &original, const Files::FileSystem &fs, const QDir &root)
{
    Files::ErrorCode error;
    const auto current = fs.stat(original.path, &error);
    if (!error.ok() || !current.exists || current.isSymLink || current.isDirectory
        || current.size != original.size || current.lastModified != original.lastModified
        || current.created != original.created) return false;
    const QFileInfo file(original.path);
    const auto realPath = file.canonicalFilePath();
    if (realPath.isEmpty() || !file.isFile()) return false;
    const auto relative = root.relativeFilePath(realPath);
    return !QDir::isAbsolutePath(relative) && !relative.startsWith("../") && relative != "..";
}

bool readDigest(const Files::FileInfo &info, const Files::FileSystem &fs, const QDir &root,
                const std::atomic_bool *stop, QByteArray &digest, QByteArray *sample = nullptr)
{
    if (cancelled(stop) || !unchanged(info, fs, root)) return false;
    QFile file(info.path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    quint64 bytes = 0;
    while (!file.atEnd()) {
        if (cancelled(stop)) return false;
        const auto chunk = file.read(kMaximumCompareBlockSize);
        if (chunk.isEmpty()) return false;
        bytes += quint64(chunk.size());
        if (bytes > info.size) return false;
        hash.addData(chunk);
        if (sample && info.size <= SampleLimit) *sample += chunk;
    }
    if (file.error() != QFileDevice::NoError || bytes != info.size || !unchanged(info, fs, root)) return false;
    digest = hash.result();
    return true;
}

bool fingerprint(const Files::FileInfo &info, const Files::FileSystem &fs, const QDir &root,
                 const std::atomic_bool *stop, Candidate &item, qint64 &sampleBudget, bool &limited)
{
    QByteArray sample;
    if (!readDigest(info, fs, root, stop, item.digest, &sample)) return false;
    // 完整摘要不受相似分析预算限制。二进制和大文件只按完整摘要或唯一文件名配对。
    if (info.size > SampleLimit) { limited = true; return true; }
    if (sample.isEmpty() || sample.contains('\0')) return true;
    if (sampleBudget < sample.size()) { limited = true; return true; }
    sampleBudget -= sample.size();
    int start = 0;
    while (start < sample.size()) {
        int end = sample.indexOf('\n', start);
        if (end < 0) end = sample.size();
        if (end - start <= MaxLineLength) {
            const auto line = sample.mid(start, end - start).trimmed();
            if (line.size() >= 4) {
                item.lines.append(line);
                if (item.lines.size() == MaxLines) {
                    if (end + 1 < sample.size()) limited = true;
                    break;
                }
            }
        } else limited = true;
        start = end + 1;
    }
    std::sort(item.lines.begin(), item.lines.end());
    item.lines.erase(std::unique(item.lines.begin(), item.lines.end()), item.lines.end());
    return true;
}

struct Best {
    int index = -1, score = 0;
    void consider(int candidate, int value)
    {
        if (value > score) { index = candidate; score = value; }
        else if (value == score) index = -2;
    }
};

int sharedLineScore(const QVector<QByteArray> &a, const QVector<QByteArray> &b)
{
    int i = 0, j = 0, common = 0;
    while (i < a.size() && j < b.size()) {
        const int order = a.at(i).compare(b.at(j));
        if (order < 0) ++i;
        else if (order > 0) ++j;
        else { ++i; ++j; ++common; }
    }
    if (common < 2) return 0;
    return qMin(99, 200 * common / (a.size() + b.size()));
}

} // namespace

QString originalPath(const Result &scan, int index, bool left)
{
    const auto &entry = scan.entries.at(index);
    return QDir(left ? scan.leftRoot : scan.rightRoot).relativeFilePath(
        QDir::fromNativeSeparators((left ? entry.left : entry.right).info.path));
}

bool sourceStillCurrent(const Files::FileInfo &info, const QString &root)
{
    const auto path = QFileInfo(root).canonicalFilePath();
    std::unique_ptr<Files::FileSystem> fs(Files::createNativeFileSystem());
    return !path.isEmpty() && unchanged(info, *fs, QDir(path));
}

bool pairStillCurrent(const Result &scan, const FilePair &pair, const std::atomic_bool *stop)
{
    const auto &left = scan.entries.at(pair.leftEntry).left.info;
    const auto &right = scan.entries.at(pair.rightEntry).right.info;
    const auto rootsMatch = [&] {
        return QFileInfo(scan.leftRoot).canonicalFilePath() == pair.leftRoot
            && QFileInfo(scan.rightRoot).canonicalFilePath() == pair.rightRoot;
    };
    if (cancelled(stop) || !rootsMatch()) return false;
    std::unique_ptr<Files::FileSystem> fs(Files::createNativeFileSystem());
    const QDir a(pair.leftRoot), b(pair.rightRoot);
    QByteArray digest;
    // 对照配对时各自的摘要，不能只看两侧现在是否相同。复核另一侧后再次检查元数据。
    return readDigest(left, *fs, a, stop, digest) && digest == pair.leftDigest
        && readDigest(right, *fs, b, stop, digest) && digest == pair.rightDigest
        && !cancelled(stop) && rootsMatch() && unchanged(left, *fs, a) && unchanged(right, *fs, b);
}

Relocations findRelocations(const Result &scan, Qt::CaseSensitivity names, const std::atomic_bool *stop)
{
    Relocations review;
    if (scan.cancelled || cancelled(stop)) { review.cancelled = true; return review; }
    QVector<Candidate> left, right;
    for (int i = 0; i < scan.entries.size(); ++i) {
        if (cancelled(stop)) { review.cancelled = true; return review; }
        const auto &entry = scan.entries.at(i);
        if (entry.excludedByMask || (entry.status != Status::LeftOnly && entry.status != Status::RightOnly))
            continue;
        const bool isLeft = entry.status == Status::LeftOnly;
        const auto &side = isLeft ? entry.left : entry.right;
        if (side.kind != Kind::File || !side.error.isEmpty()) continue;
        auto name = side.info.name;
        if (names == Qt::CaseInsensitive) name = name.toCaseFolded();
        (isLeft ? left : right).append({i, name, {}, {}});
    }
    review.leftOnly = left.size();
    review.rightOnly = right.size();
    if (left.isEmpty() || right.isEmpty()) return review;

    std::unique_ptr<Files::FileSystem> fs(Files::createNativeFileSystem());
    const auto leftRoot = QFileInfo(scan.leftRoot).canonicalFilePath();
    const auto rightRoot = QFileInfo(scan.rightRoot).canonicalFilePath();
    const auto collect = [&](QVector<Candidate> &items, bool isLeft) {
        qint64 sampleBudget = 16 * 1024 * 1024;
        const auto &rootPath = isLeft ? leftRoot : rightRoot;
        const QDir root(rootPath);
        for (auto &item : items) {
            if (cancelled(stop)) return;
            const auto &entry = scan.entries.at(item.entry);
            const auto &info = (isLeft ? entry.left : entry.right).info;
            if (rootPath.isEmpty() || !fingerprint(info, *fs, root, stop, item, sampleBudget, review.limited)) {
                item.available = false;
                review.skippedPaths.append(originalPath(scan, item.entry, isLeft));
            }
        }
    };
    collect(left, true);
    collect(right, false);
    if (cancelled(stop)) { review.cancelled = true; return review; }
    const auto pair = [&](int i, int j, PairEvidence evidence, int score) {
        review.pairs.append({left[i].entry, right[j].entry, evidence, score,
                             left[i].digest, right[j].digest, leftRoot, rightRoot,
                             originalPath(scan, left[i].entry, true), originalPath(scan, right[j].entry, false)});
        left[i].available = false;
        right[j].available = false;
    };

    // 完整内容优先。同一内容有多个来源或去向时保留歧义，禁止按扫描顺序猜配。
    QHash<QByteArray, Positions> contents;
    for (int i = 0; i < left.size(); ++i) {
        if (cancelled(stop)) { review.cancelled = true; return review; }
        if (left[i].available) contents[left[i].digest].add(true, i);
    }
    for (int j = 0; j < right.size(); ++j) {
        if (cancelled(stop)) { review.cancelled = true; return review; }
        if (right[j].available) contents[right[j].digest].add(false, j);
    }
    const auto ambiguous = [](const Positions &p) {
        return p.left != -1 && p.right != -1 && (p.left == -2 || p.right == -2);
    };
    for (int i = 0; i < left.size(); ++i) {
        if (cancelled(stop)) { review.cancelled = true; return review; }
        if (!left[i].available) continue;
        const auto p = contents.value(left[i].digest);
        if (ambiguous(p)) { left[i].available = false; ++review.ambiguousFiles; }
        else if (p.right >= 0) pair(i, p.right, PairEvidence::SameContent, 100);
    }
    for (auto &item : right) {
        if (cancelled(stop)) { review.cancelled = true; return review; }
        if (item.available && ambiguous(contents.value(item.digest))) {
            item.available = false;
            ++review.ambiguousFiles;
        }
    }

    // 同名跨目录比较只配唯一名称，兼容大小写规则。
    QHash<QString, Positions> filenames;
    for (int i = 0; i < left.size(); ++i) {
        if (cancelled(stop)) { review.cancelled = true; return review; }
        if (left[i].available) filenames[left[i].name].add(true, i);
    }
    for (int j = 0; j < right.size(); ++j) {
        if (cancelled(stop)) { review.cancelled = true; return review; }
        if (right[j].available) filenames[right[j].name].add(false, j);
    }
    for (int i = 0; i < left.size(); ++i) {
        if (cancelled(stop)) { review.cancelled = true; return review; }
        if (!left[i].available) continue;
        const auto p = filenames.value(left[i].name);
        if (p.left == i && p.right >= 0) pair(i, p.right, PairEvidence::SameName, -1);
    }

    // 按一行在两侧产生的组合数限制候选。交换目录后，33 对 1 仍是相同的 33 对。
    struct Occurrences {
        int leftCount = 0;
        QVector<int> rightIndices;
        bool overLimit() const { return rightIndices.size() > MaximumPairsPerLine / leftCount; }
    };
    QHash<QByteArray, Occurrences> postings;
    for (const auto &item : left) {
        if (cancelled(stop)) { review.cancelled = true; return review; }
        if (!item.available) continue;
        for (const auto &line : item.lines) ++postings[line].leftCount;
    }
    for (int j = 0; j < right.size(); ++j) {
        if (cancelled(stop)) { review.cancelled = true; return review; }
        if (!right[j].available) continue;
        for (const auto &line : right[j].lines) {
            auto hits = postings.find(line);
            if (hits != postings.end() && !hits->overLimit()) hits->rightIndices.append(j);
        }
    }
    QVector<Best> bestLeft(left.size()), bestRight(right.size());
    int budget = MaximumCandidates;
    for (int i = 0; i < left.size() && budget >= 0; ++i) {
        if (cancelled(stop)) { review.cancelled = true; return review; }
        if (!left[i].available) continue;
        QSet<int> visited;
        for (const auto &line : left[i].lines) {
            const auto hits = postings.constFind(line);
            if (hits == postings.constEnd()) continue;
            if (hits->overLimit()) { review.limited = true; continue; }
            for (int j : hits->rightIndices) {
                if (visited.contains(j)) continue;
                visited.insert(j);
                if (--budget < 0) break;
                const int score = sharedLineScore(left[i].lines, right[j].lines);
                if (score < 60) continue;
                bestLeft[i].consider(j, score);
                bestRight[j].consider(i, score);
            }
            if (budget < 0) break;
        }
    }
    // 候选未检查完时不声称已找到双向唯一最佳匹配。
    if (budget < 0) review.limited = true;
    else {
        for (int i = 0; i < left.size(); ++i) {
            if (cancelled(stop)) { review.cancelled = true; return review; }
            const int j = bestLeft[i].index;
            if (j >= 0 && bestRight[j].index == i)
                pair(i, j, PairEvidence::SharedLines, bestLeft[i].score);
        }
    }
    return review;
}

QString pairEvidenceName(PairEvidence evidence)
{
    switch (evidence) {
    case PairEvidence::SameContent: return QStringLiteral("same-content");
    case PairEvidence::SameName: return QStringLiteral("same-name");
    case PairEvidence::SharedLines: return QStringLiteral("shared-lines");
    }
    return {};
}

QJsonObject relocationSummary(const Result &scan, const Relocations &review)
{
    QJsonArray rows;
    int exact = 0, sameName = 0, similar = 0;
    for (const auto &pair : review.pairs) {
        if (pair.evidence == PairEvidence::SameContent) ++exact;
        else if (pair.evidence == PairEvidence::SameName) ++sameName;
        else ++similar;
        if (rows.size() >= 4096) continue;
        const auto &a = scan.entries.at(pair.leftEntry).left.info;
        const auto &b = scan.entries.at(pair.rightEntry).right.info;
        rows.append(QJsonObject{{"leftPath", pair.leftPath},
                                {"rightPath", pair.rightPath},
                                {"evidence", pairEvidenceName(pair.evidence)},
                                {"similarity", pair.similarity >= 0 ? QJsonValue(pair.similarity) : QJsonValue()},
                                {"leftBytes", QString::number(a.size)}, {"rightBytes", QString::number(b.size)}});
    }
    return {{"relocations", rows}, {"sameContentPairs", exact}, {"sameNamePairs", sameName},
            {"similarPairs", similar}, {"ambiguousFiles", review.ambiguousFiles},
            {"unpairedLeft", review.leftOnly - review.pairs.size()},
            {"unpairedRight", review.rightOnly - review.pairs.size()},
            {"relocationsTruncated", review.pairs.size() != rows.size()},
            {"relocationsLimited", review.limited}, {"skippedFileCount", review.skippedPaths.size()},
            {"skippedPaths", QJsonArray::fromStringList(review.skippedPaths.mid(0, 100))}};
}

}
