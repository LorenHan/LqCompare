#ifndef LQCOMPARE_HEXDIFF_H
#define LQCOMPARE_HEXDIFF_H

#include <QByteArray>
#include <QString>
#include <QVector>
#include <memory>

namespace LqCompare { namespace Hex {

struct Difference {
    qint64 offset = -1;
    qint64 length = 0;
    bool isValid() const { return offset >= 0 && length > 0; }
};

// 两侧地址均为快照中的真实偏移，长度为零表示这一侧没有对应字节。
struct AlignedRange {
    qint64 leftOffset, leftLength;
    qint64 rightOffset, rightLength;
};

struct AlignedChanges {
    QVector<AlignedRange> ranges;
    qint64 inserted = 0, deleted = 0, modified = 0;
    int totalRanges = 0;
    bool approximate = false;
};

// Read-only, absolute-offset comparison. Input bytes are streamed to private
// temporary snapshots; paging never rereads a subsequently changed source.
// 512 MiB per side. A loaded pair uses <=64 MiB for its bitmap;
// transactional reload retains the old pair, so peak bitmap memory is 128 MiB
// plus two 1 MiB scan buffers. Snapshots use <=1 GiB disk (2 GiB on reload).
class Comparison {
public:
    static constexpr qint64 MaximumFileBytes = 512LL * 1024 * 1024;
    static constexpr int MaximumReadBytes = 1024 * 1024;
    static constexpr int MaximumAlignedWindow = 8 * MaximumReadBytes;
    static constexpr int MaximumAlignedRanges = 4096;
    Comparison();
    ~Comparison();
    Comparison(Comparison &&) noexcept;
    Comparison &operator=(Comparison &&) noexcept;
    Comparison(const Comparison &) = delete;
    Comparison &operator=(const Comparison &) = delete;

    bool load(const QString &left, const QString &right, QString *error = nullptr);
    bool isLoaded() const;
    QString path(bool left) const;
    qint64 size(bool left) const;
    qint64 extent() const;
    qint64 differentBytes() const;
    qint64 differenceRegions() const;
    qint64 bitmapBytes() const;
    bool differs(qint64 offset) const;
    QByteArray read(bool left, qint64 offset, int length, QString *error = nullptr) const;
    Difference differenceAt(qint64 offset) const;
    Difference firstDifference() const;
    Difference lastDifference() const;
    Difference nextDifference(qint64 offset) const;
    Difference previousDifference(qint64 offset) const;
    AlignedChanges alignedChanges(QString *error = nullptr) const;
    static bool parseOffset(const QString &text, qint64 *offset, QString *error = nullptr);
private:
    struct Data;
    std::unique_ptr<Data> m_data;
    qint64 findBit(qint64 from, bool value, bool forward) const;
};

} }
#endif
