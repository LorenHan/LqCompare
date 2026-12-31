#ifndef LQCOMPARE_FOLDERRELOCATIONS_H
#define LQCOMPARE_FOLDERRELOCATIONS_H

#include "foldercompare.h"
#include <QJsonObject>

namespace LqCompare::Folder {

enum class PairEvidence { SameContent, SameName, SharedLines };

struct FilePair {
    int leftEntry;
    int rightEntry;
    PairEvidence evidence;
    int similarity;
    QByteArray leftDigest, rightDigest;
    QString leftRoot, rightRoot;
    QString leftPath, rightPath;
};

struct Relocations {
    QVector<FilePair> pairs;
    int leftOnly = 0;
    int rightOnly = 0;
    int ambiguousFiles = 0;
    QStringList skippedPaths;
    bool limited = false;
    bool cancelled = false;
};

// 只读复核两侧落单的普通文件。配对不会改写目录扫描结果，也不参与同步决策。
Relocations findRelocations(const Result &scan, Qt::CaseSensitivity names,
                            const std::atomic_bool *cancelled = nullptr);
QString pairEvidenceName(PairEvidence evidence);
QString originalPath(const Result &scan, int entry, bool left);
bool pairStillCurrent(const Result &scan, const FilePair &pair, const std::atomic_bool *cancelled = nullptr);
bool sourceStillCurrent(const Files::FileInfo &info, const QString &root);
QJsonObject relocationSummary(const Result &scan, const Relocations &review);

}
#endif
