#ifndef LQCOMPARE_PICTUREDIFF_H
#define LQCOMPARE_PICTUREDIFF_H

#include <QColor>
#include <QImage>
#include <QMap>
#include <QRect>
#include <QString>
#include <QVector>

namespace LqCompare {
namespace Picture {

// Conservative defaults also apply on the 32-bit target. No thumbnail is ever
// substituted for the original pixels when deciding equality.
struct Limits {
    qint64 maximumFileBytes = 64 * 1024 * 1024;
    qint64 maximumPixels = 8 * 1024 * 1024;
    int maximumDimension = 32768;
    // Retain only the first N regions in stable position order for navigation.
    // Pixel statistics and regionCount remain exact even when this is zero.
    // Values above 65536 are refused to keep the index allocation bounded.
    int maximumRegions = 4096;
};

enum class AlphaMode { Include, Ignore, Only };
enum class Connectivity { Four, Eight };
enum class Distance { Maximum, Sum, Luma };

struct CompareOptions {
    // 默认按各通道最大差值判断，包含透明像素隐藏的 RGB。阈值只对有对应像素的区域生效。
    int channelTolerance = 0;
    AlphaMode alphaMode = AlphaMode::Include;
    Connectivity connectivity = Connectivity::Four;
    Distance distance = Distance::Maximum;
    bool ignoreTransparent = false;
    QColor ignoreColor;
    bool overlapOnly = false;
    // 区域规则使用对齐后画布的坐标，空矩形表示不限制。
    QRect area;
    bool insideOnly = false;
    int quarterTurns = 0;
    bool mirrorX = false;
    bool mirrorY = false;
    bool matchSize = false;
    QPoint offset;
};

struct Document {
    QString path;
    QByteArray format;
    QImage image; // straight ARGB32; devicePixelRatio is always 1
    QSize originalSize;
    int sourceDepth = 0;
    bool hasAlpha = false;
    double horizontalDpi = 0;
    double verticalDpi = 0;
    QString colorSpace;
    QMap<QString, QString> text;
};

struct Region {
    QRect bounds;
    qint64 pixelCount = 0;
    // Maximum selected channel delta; missing pixels have delta 255.
    int maximumChannelDifference = 0;
    QPoint firstPixel; // first actual difference in row-major order; stable tie-break
    QPoint peakPixel;
};

struct Result {
    QSize canvasSize;
    QPoint leftOrigin;
    QPoint rightOrigin;
    QImage alignedRight;
    qint64 excludedPixels = 0;
    qint64 channelTotals[4] = {};
    int channelPeaks[4] = {};
    qint64 totalPixels = 0; // 排除掩码后的并集，双方都缺失的位置不参与统计。
    qint64 differentPixels = 0;
    qint64 leftOnlyPixels = 0;
    qint64 rightOnlyPixels = 0;
    // 仅统计超过容差的成对像素，按原始通道是否改变分组。
    qint64 rgbOnlyChanges = 0;
    qint64 alphaOnlyChanges = 0;
    qint64 mixedChanges = 0;
    QRect differenceBounds;
    // Opaque RGB channel differences; alpha differences contribute to magenta.
    // Missing left pixels are cyan, missing right pixels orange. Outside both
    // image extents is transparent. Equal pixels are black.
    QImage differenceImage;
    // Sorted by bounding-box top, left, then firstPixel for an unambiguous tie.
    QVector<Region> regions;
    qint64 regionCount = 0;
    bool regionsTruncated = false;
    double differencePercent() const;
    qint64 pairedPixels() const { return totalPixels - leftOnlyPixels - rightOnlyPixels; }
};

bool load(const QString &path, Document *document, QString *error = nullptr,
          const Limits &limits = Limits());
bool compare(const QImage &left, const QImage &right, Result *result,
             QString *error = nullptr, const CompareOptions &options = CompareOptions(),
             const Limits &limits = Limits());

// 右图已经按当前规则旋转、镜像或缩放。只估计平移量，不重采样图像。
bool estimateOffset(const QImage &left, const QImage &alignedRight, const CompareOptions &options,
                    QPoint *offset, QString *error = nullptr);

} // namespace Picture
} // namespace LqCompare

#endif
