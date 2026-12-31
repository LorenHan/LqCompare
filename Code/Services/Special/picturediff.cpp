#include "picturediff.h"

#include <QColorSpace>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QObject>
#include <QtEndian>
#include <QTransform>
#include <algorithm>
#include <cmath>
#include <vector>

namespace LqCompare {
namespace Picture {
namespace {
bool reject(QString *error, const QString &message)
{
    if (error) *error = message;
    return false;
}

bool validateSize(const QSize &size, const Limits &limits, QString *error)
{
    if (size.width() <= 0 || size.height() <= 0)
        return reject(error, QObject::tr("The decoder did not provide valid image dimensions; decoding was refused to keep memory bounded."));
    if (size.width() > limits.maximumDimension || size.height() > limits.maximumDimension
        || qint64(size.width()) * size.height() > limits.maximumPixels)
        return reject(error, QObject::tr("Image dimensions %1 × %2 exceed the limit of %3 pixels and %4 pixels per side. Original-resolution comparison was not performed.")
                      .arg(size.width()).arg(size.height()).arg(limits.maximumPixels).arg(limits.maximumDimension));
    return true;
}

bool animatedPng(QFile &file)
{
    // Qt 5's PNG handler can decode an APNG as a static PNG without advertising
    // animation. Detect its animation-control chunk before handing it off.
    const qint64 previous = file.pos();
    file.seek(0);
    bool animated = false;
    if (file.read(8) == QByteArray::fromHex("89504e470d0a1a0a")) {
        while (file.pos() + 12 <= file.size()) {
            const QByteArray header = file.read(8);
            if (header.size() != 8) break;
            const quint32 length = qFromBigEndian<quint32>(reinterpret_cast<const uchar *>(header.constData()));
            const QByteArray type = header.mid(4, 4);
            if (type == "acTL") { animated = true; break; }
            if (type == "IDAT" || type == "IEND") break;
            if (qint64(length) + 4 > file.size() - file.pos()) break;
            if (!file.seek(file.pos() + qint64(length) + 4)) break;
        }
    }
    file.seek(previous);
    return animated;
}

bool multiPictureJpeg(QFile &file)
{
    // The JPEG plugin exposes an MPO's representative JPEG as a single image.
    // An MPF APP2 index means that first JPEG is not a complete comparison.
    const qint64 previous = file.pos();
    file.seek(0);
    bool multiPicture = false;
    if (file.read(2) == QByteArray::fromHex("ffd8")) {
        while (file.pos() + 4 <= file.size()) {
            char prefix = 0, marker = 0;
            if (!file.getChar(&prefix) || uchar(prefix) != 0xff || !file.getChar(&marker)) break;
            while (uchar(marker) == 0xff && file.getChar(&marker)) {}
            const uchar type = uchar(marker);
            if (type == 0xda || type == 0xd9 || type == 0x00) break;
            if (type == 0x01 || (type >= 0xd0 && type <= 0xd8)) continue;
            const QByteArray lengthBytes = file.read(2);
            if (lengthBytes.size() != 2) break;
            const quint16 length = qFromBigEndian<quint16>(reinterpret_cast<const uchar *>(lengthBytes.constData()));
            if (length < 2 || qint64(length - 2) > file.size() - file.pos()) break;
            const qint64 end = file.pos() + length - 2;
            if (type == 0xe2 && length >= 6 && file.read(4) == QByteArray("MPF\0", 4)) {
                multiPicture = true;
                break;
            }
            if (!file.seek(end)) break;
        }
    }
    file.seek(previous);
    return multiPicture;
}

bool positionLess(const QPoint &a, const QPoint &b)
{
    return a.y() < b.y() || (a.y() == b.y() && a.x() < b.x());
}

bool regionLess(const Region &a, const Region &b)
{
    if (a.bounds.topLeft() != b.bounds.topLeft())
        return positionLess(a.bounds.topLeft(), b.bounds.topLeft());
    return positionLess(a.firstPixel, b.firstPixel);
}

void uniteRegion(Region &target, const Region &source)
{
    target.bounds = target.bounds.united(source.bounds);
    target.pixelCount += source.pixelCount;
    if (source.maximumChannelDifference > target.maximumChannelDifference
        || (source.maximumChannelDifference == target.maximumChannelDifference
            && positionLess(source.peakPixel, target.peakPixel))) {
        target.maximumChannelDifference = source.maximumChannelDifference;
        target.peakPixel = source.peakPixel;
    }
    if (positionLess(source.firstPixel, target.firstPixel)) target.firstPixel = source.firstPixel;
}

// A scanline union/find keeps only components still touching the current row.
// Even a four-million-component checkerboard uses O(width + maximumRegions)
// indexing memory, with no per-pixel labels, flood-fill queue, or giant result.
void findRegions(Result *result, Connectivity connectivity, int maximumRegions)
{
    struct Run { int first; int last; int label; };
    struct Node { Region region; int parent; };
    QVector<Run> previous;
    QVector<Node> nodes;
    std::vector<Region> retained;
    retained.reserve(size_t(maximumRegions));
    const int margin = connectivity == Connectivity::Eight ? 1 : 0;
    auto root = [&nodes](int label) {
        int current = label;
        while (nodes[current].parent != current) current = nodes[current].parent;
        while (nodes[label].parent != label) {
            const int next = nodes[label].parent;
            nodes[label].parent = current;
            label = next;
        }
        return current;
    };
    auto finish = [result, &retained, maximumRegions](const Region &region) {
        ++result->regionCount;
        if (maximumRegions == 0) return;
        // A max-heap keeps the earliest regions, regardless of when a long
        // component finishes. Stopping after N completed components is wrong.
        if (int(retained.size()) < maximumRegions) {
            retained.push_back(region);
            std::push_heap(retained.begin(), retained.end(), regionLess);
        } else if (regionLess(region, retained.front())) {
            std::pop_heap(retained.begin(), retained.end(), regionLess);
            retained.back() = region;
            std::push_heap(retained.begin(), retained.end(), regionLess);
        }
    };
    const QImage &mask = result->differenceImage;
    for (int y = 0; y < mask.height(); ++y) {
        const auto *row = reinterpret_cast<const QRgb *>(mask.constScanLine(y));
        QVector<Run> current;
        int previousStart = 0;
        for (int x = 0; x < mask.width();) {
            if ((row[x] & 0x00ffffffU) == 0) { ++x; continue; }
            const int first = x;
            int maximumDelta = 0;
            int peakX = x;
            while (x < mask.width() && (row[x] & 0x00ffffffU) != 0) {
                const int delta = qMax(qMax(qRed(row[x]), qGreen(row[x])), qBlue(row[x]));
                if (delta > maximumDelta) { maximumDelta = delta; peakX = x; }
                ++x;
            }
            const int last = x - 1;
            Region runRegion{QRect(first, y, x - first, 1), x - first, maximumDelta, QPoint(first, y), QPoint(peakX, y)};
            while (previousStart < previous.size() && previous[previousStart].last + margin < first) ++previousStart;
            int label = -1;
            for (int p = previousStart; p < previous.size() && previous[p].first <= last + margin; ++p) {
                const int other = root(previous[p].label);
                if (label < 0) label = other;
                else if (label != other) {
                    uniteRegion(nodes[label].region, nodes[other].region);
                    nodes[other].parent = label;
                }
            }
            if (label < 0) {
                label = nodes.size();
                nodes.append(Node{runRegion, label});
            } else uniteRegion(nodes[label].region, runRegion);
            current.append(Run{first, last, label});
        }
        QVector<int> active(nodes.size(), -1);
        for (Run &run : current) { run.label = root(run.label); active[run.label] = 0; }
        for (int n = 0; n < nodes.size(); ++n)
            if (nodes[n].parent == n && active[n] < 0) finish(nodes[n].region);
        QVector<Node> compact;
        compact.reserve(current.size());
        for (Run &run : current) {
            if (active[run.label] == 0) {
                compact.append(Node{nodes[run.label].region, compact.size()});
                active[run.label] = compact.size(); // one-based so zero means unassigned
            }
            run.label = active[run.label] - 1;
        }
        nodes = std::move(compact);
        previous = std::move(current);
    }
    for (const Node &node : nodes) finish(node.region);
    std::sort(retained.begin(), retained.end(), regionLess);
    result->regions.reserve(int(retained.size()));
    for (const Region &region : retained) result->regions.append(region);
    result->regionsTruncated = result->regionCount > result->regions.size();
}
}

double Result::differencePercent() const
{
    return totalPixels ? 100.0 * double(differentPixels) / double(totalPixels) : 0.0;
}

bool load(const QString &path, Document *document, QString *error, const Limits &limits)
{
    if (!document) return reject(error, QObject::tr("No image output was supplied."));
    if (path.isEmpty()) return reject(error, QObject::tr("Choose an image file for both sides."));
    const QFileInfo info(path);
    if (!info.exists() || !info.isFile())
        return reject(error, QObject::tr("Image is not a readable regular file: %1").arg(path));
    QFile file(info.absoluteFilePath());
    if (!file.open(QIODevice::ReadOnly))
        return reject(error, QObject::tr("Cannot open %1: %2").arg(path, file.errorString()));
    if (file.size() > limits.maximumFileBytes)
        return reject(error, QObject::tr("Image file %1 is larger than the %2 MiB input limit.")
                      .arg(path).arg(limits.maximumFileBytes / 1024 / 1024));
    if (animatedPng(file))
        return reject(error, QObject::tr("Animated PNG %1 is not supported by this view. No first-frame-only comparison was made.").arg(path));
    if (multiPictureJpeg(file))
        return reject(error, QObject::tr("Multi-picture JPEG/MPO %1 is not supported by this view. No first-picture-only comparison was made.").arg(path));

    QImageReader reader(&file);
    reader.setDecideFormatFromContent(true);
    reader.setAutoTransform(false);
    if (!reader.canRead())
        return reject(error, QObject::tr("Unsupported or damaged image %1: %2").arg(path, reader.errorString()));
    QString reason;
    if (!validateSize(reader.size(), limits, &reason))
        return reject(error, QObject::tr("%1: %2").arg(path, reason));
    const int count = reader.imageCount();
    if (count > 1 || (reader.supportsAnimation() && count != 1))
        return reject(error, QObject::tr("Multi-frame or animated image %1 is not supported by this view. No first-frame-only comparison was made.").arg(path));

    Document next;
    next.path = info.absoluteFilePath();
    next.format = reader.format().toUpper();
    QImage decoded = reader.read();
    if (decoded.isNull())
        return reject(error, QObject::tr("Cannot decode image %1: %2").arg(path, reader.errorString()));
    if (!validateSize(decoded.size(), limits, &reason))
        return reject(error, QObject::tr("%1: %2").arg(path, reason));
    // Some handlers report an unknown count until the first image has been read.
    if (reader.jumpToNextImage())
        return reject(error, QObject::tr("Multi-frame image %1 is not supported by this view. No first-frame-only comparison was made.").arg(path));
    next.originalSize = decoded.size();
    for (const auto &key : decoded.textKeys()) next.text.insert(key, decoded.text(key));
    next.sourceDepth = decoded.depth();
    next.hasAlpha = decoded.hasAlphaChannel();
    next.horizontalDpi = decoded.dotsPerMeterX() * 0.0254;
    next.verticalDpi = decoded.dotsPerMeterY() * 0.0254;
    const QColorSpace space = decoded.colorSpace();
    if (!space.isValid()) next.colorSpace = QObject::tr("Unspecified");
    else if (space == QColorSpace(QColorSpace::SRgb)) next.colorSpace = QStringLiteral("sRGB");
    else if (space == QColorSpace(QColorSpace::SRgbLinear)) next.colorSpace = QStringLiteral("Linear sRGB");
    else if (space == QColorSpace(QColorSpace::AdobeRgb)) next.colorSpace = QStringLiteral("Adobe RGB");
    else if (space == QColorSpace(QColorSpace::DisplayP3)) next.colorSpace = QStringLiteral("Display P3");
    else next.colorSpace = QObject::tr("Embedded profile (not transformed)");
    next.image = decoded.convertToFormat(QImage::Format_ARGB32);
    next.image.setDevicePixelRatio(1.0);
    if (next.image.isNull()) return reject(error, QObject::tr("Insufficient memory to decode %1.").arg(path));
    *document = std::move(next);
    if (error) error->clear();
    return true;
}

namespace {
// 自动平移和精确比较共用计分规则，原始通道误差统计独立于容差。
QRgb pixelDifference(QRgb pa, QRgb pb, const CompareOptions &options, Result *stats = nullptr)
{
    const int delta[] = {std::abs(qRed(pa) - qRed(pb)), std::abs(qGreen(pa) - qGreen(pb)),
                         std::abs(qBlue(pa) - qBlue(pb)), std::abs(qAlpha(pa) - qAlpha(pb))};
    if (stats) {
        for (int c = 0; c < 4; ++c) {
            stats->channelTotals[c] += delta[c];
            stats->channelPeaks[c] = qMax(stats->channelPeaks[c], delta[c]);
        }
    }
    int dr = delta[0], dg = delta[1], db = delta[2];
    if (options.alphaMode == AlphaMode::Only) dr = dg = db = 0;
    else if (options.distance == Distance::Luma) dr = dg = db = std::abs(qGray(pa) - qGray(pb));
    const int da = options.alphaMode == AlphaMode::Ignore ? 0 : delta[3];
    const int distance = options.distance == Distance::Sum ? dr + dg + db + da
        : qMax(qMax(dr, dg), qMax(db, da));
    if (distance <= options.channelTolerance) return qRgb(0, 0, 0);
    if (stats) {
        if (!delta[3]) ++stats->rgbOnlyChanges;
        else if (!delta[0] && !delta[1] && !delta[2]) ++stats->alphaOnlyChanges;
        else ++stats->mixedChanges;
    }
    return qRgb(qMax(dr, da), dg, qMax(db, da));
}
}

bool compare(const QImage &left, const QImage &right, Result *result, QString *error,
             const CompareOptions &options, const Limits &limits)
{
    if (!result) return reject(error, QObject::tr("No comparison output was supplied."));
    if (left.isNull() || right.isNull())
        return reject(error, QObject::tr("Two decoded images are required for comparison."));
    if (options.distance != Distance::Maximum && options.distance != Distance::Sum
        && options.distance != Distance::Luma)
        return reject(error, QObject::tr("Unknown distance calculation."));
    const int maximum = options.distance == Distance::Sum ? 1020 : 255;
    if (options.channelTolerance < 0 || options.channelTolerance > maximum)
        return reject(error, QObject::tr("Tolerance must be between 0 and %1.").arg(maximum));
    if (options.alphaMode != AlphaMode::Include && options.alphaMode != AlphaMode::Ignore
        && options.alphaMode != AlphaMode::Only)
        return reject(error, QObject::tr("Unknown alpha comparison mode."));
    if (options.connectivity != Connectivity::Four && options.connectivity != Connectivity::Eight)
        return reject(error, QObject::tr("Unknown region connectivity mode."));
    if (limits.maximumRegions < 0 || limits.maximumRegions > 65536)
        return reject(error, QObject::tr("The navigation index limit must be between 0 and 65536 regions."));
    if (options.quarterTurns < 0 || options.quarterTurns > 3
        || qAbs(qint64(options.offset.x())) > limits.maximumDimension
        || qAbs(qint64(options.offset.y())) > limits.maximumDimension)
        return reject(error, QObject::tr("Invalid rotation or image offset."));
    if (!validateSize(left.size(), limits, error) || !validateSize(right.size(), limits, error)) return false;
    const QSize oriented = options.quarterTurns % 2 ? right.size().transposed() : right.size();
    const QRect leftRect(QPoint(), left.size());
    const QRect rightRect(options.offset, options.matchSize ? left.size() : oriented);
    const QRect extent = leftRect.united(rightRect);
    const QSize canvas = extent.size();
    if (!validateSize(canvas, limits, error)) return false;
    // Keeping caller-owned images shared is important for view refreshes.
    const QImage a = left.convertToFormat(QImage::Format_ARGB32);
    QImage b = right.convertToFormat(QImage::Format_ARGB32);
    // 始终从原图重新变换，避免反复切换规则时累积缩放损失。
    if (options.quarterTurns) b = b.transformed(QTransform().rotate(options.quarterTurns * 90));
    if (options.mirrorX || options.mirrorY) b = b.mirrored(options.mirrorX, options.mirrorY);
    if (options.matchSize) b = b.scaled(a.size(), Qt::IgnoreAspectRatio, Qt::FastTransformation);
    if (a.isNull() || b.isNull()) return reject(error, QObject::tr("Insufficient memory for the comparison."));
    Result next;
    next.canvasSize = canvas;
    next.alignedRight = b;
    next.leftOrigin = -extent.topLeft();
    next.rightOrigin = next.leftOrigin + options.offset;
    next.differenceImage = QImage(canvas, QImage::Format_ARGB32);
    if (next.differenceImage.isNull()) return reject(error, QObject::tr("Insufficient memory for the difference image."));
    int minX = canvas.width(), minY = canvas.height(), maxX = -1, maxY = -1;
    for (int y = 0; y < canvas.height(); ++y) {
        const int ay = y - next.leftOrigin.y(), by = y - next.rightOrigin.y();
        const QRgb *rowA = ay >= 0 && ay < a.height() ? reinterpret_cast<const QRgb *>(a.constScanLine(ay)) : nullptr;
        const QRgb *rowB = by >= 0 && by < b.height() ? reinterpret_cast<const QRgb *>(b.constScanLine(by)) : nullptr;
        QRgb *out = reinterpret_cast<QRgb *>(next.differenceImage.scanLine(y));
        for (int x = 0; x < canvas.width(); ++x) {
            const int ax = x - next.leftOrigin.x(), bx = x - next.rightOrigin.x();
            const bool hasA = rowA && ax >= 0 && ax < a.width(), hasB = rowB && bx >= 0 && bx < b.width();
            out[x] = 0;
            if (!hasA && !hasB) continue;
            const QRgb pa = hasA ? rowA[ax] : 0, pb = hasB ? rowB[bx] : 0;
            if ((options.overlapOnly && (!hasA || !hasB))
                || (options.area.isValid() && options.area.contains(x, y) != options.insideOnly)
                || (hasA && hasB && options.ignoreTransparent && !qAlpha(pa) && !qAlpha(pb))
                || (hasA && hasB && options.ignoreColor.isValid()
                    && ((pa | 0xff000000U) == options.ignoreColor.rgb() || (pb | 0xff000000U) == options.ignoreColor.rgb()))) {
                ++next.excludedPixels;
                continue;
            }
            ++next.totalPixels;
            bool different = false;
            if (!hasA || !hasB) {
                if (hasA) ++next.leftOnlyPixels;
                else ++next.rightOnlyPixels;
                out[x] = hasA ? qRgb(255, 160, 0) : qRgb(0, 200, 255);
                different = true;
            } else {
                out[x] = pixelDifference(pa, pb, options, &next);
                different = out[x] != qRgb(0, 0, 0);
            }
            if (different) {
                ++next.differentPixels;
                minX = qMin(minX, x); minY = qMin(minY, y);
                maxX = qMax(maxX, x); maxY = qMax(maxY, y);
            }
        }
    }
    if (maxX >= 0) next.differenceBounds = QRect(QPoint(minX, minY), QPoint(maxX, maxY));
    findRegions(&next, options.connectivity, limits.maximumRegions);
    *result = std::move(next);
    if (error) error->clear();
    return true;
}

bool estimateOffset(const QImage &left, const QImage &alignedRight, const CompareOptions &options,
                    QPoint *offset, QString *error)
{
    if (!offset || left.isNull() || alignedRight.isNull())
        return reject(error, QObject::tr("Open two images before automatic alignment."));
    if (options.area.isValid())
        return reject(error, QObject::tr("Clear the canvas area rule before moving the right image."));
    const Limits limits;
    if (!validateSize(left.size(), limits, error) || !validateSize(alignedRight.size(), limits, error))
        return false;
    if (qAbs(qint64(options.offset.x())) > limits.maximumDimension
        || qAbs(qint64(options.offset.y())) > limits.maximumDimension)
        return reject(error, QObject::tr("Invalid starting offset."));
    const QImage a = left.convertToFormat(QImage::Format_ARGB32);
    const QImage b = alignedRight.convertToFormat(QImage::Format_ARGB32);
    if (a.isNull() || b.isNull()) return reject(error, QObject::tr("Insufficient memory for alignment."));

    // 所有候选在相同的左图样本上比较，防止偏移越大、重叠越少反而得分越高。
    const int rx = qMin(12, qMin(a.width(), b.width()) / 4);
    const int ry = qMin(12, qMin(a.height(), b.height()) / 4);
    const QRect initial = b.rect().translated(options.offset);
    const QRect core = a.rect().intersected(initial.adjusted(rx, ry, -rx, -ry));
    if (core.isEmpty() || (!rx && !ry))
        return reject(error, QObject::tr("Too little overlap to estimate a nearby offset."));
    const auto keyed = [&](QRgb p) {
        return options.ignoreColor.isValid() && (p | 0xff000000U) == options.ignoreColor.rgb();
    };
    const auto matches = [&](QRgb p, QRgb q) {
        if (options.ignoreTransparent && !qAlpha(p) && !qAlpha(q)) return true;
        return pixelDifference(p, q, options) == qRgb(0, 0, 0);
    };

    // 均匀采样辅以边缘像素，避免空白背景上的细线或图标落在采样点之间。
    const int step = qMax(1, int(std::ceil(std::sqrt(double(core.width()) * core.height() / 4096.0))));
    QVector<QPoint> samples;
    int edges = 0;
    for (int y = core.top(); y <= core.bottom(); ++y) {
        const auto *row = reinterpret_cast<const QRgb *>(a.constScanLine(y));
        const auto *above = y ? reinterpret_cast<const QRgb *>(a.constScanLine(y - 1)) : nullptr;
        for (int x = core.left(); x <= core.right(); ++x) {
            if (keyed(row[x])) continue;
            if ((x - core.left()) % step == 0 && (y - core.top()) % step == 0)
                samples.append(QPoint(x, y));
            else if (edges < 1024 && ((x && row[x] != row[x - 1]) || (above && row[x] != above[x]))) {
                samples.append(QPoint(x, y));
                ++edges;
            }
        }
    }
    const auto score = [&](QPoint candidate) {
        int hits = 0;
        for (const QPoint point : samples) {
            const QRgb q = b.pixel(point - candidate);
            if (!keyed(q) && matches(a.pixel(point), q)) ++hits;
        }
        return hits;
    };
    const int baseline = score(options.offset);
    int highest = baseline;
    bool tied = false;
    QPoint best = options.offset;
    for (int y = -ry; y <= ry; ++y) {
        for (int x = -rx; x <= rx; ++x) {
            if (!x && !y) continue;
            const QPoint candidate = options.offset + QPoint(x, y);
            const int hits = score(candidate);
            if (hits > highest) { highest = hits; best = candidate; tied = false; }
            else if (hits == highest) tied = true;
        }
    }
    if (tied || highest < baseline + 2 || highest * 2 < samples.size())
        return reject(error, QObject::tr("No clear improvement within the nearby offsets. Alignment unchanged."));

    // 只有在共同可见的全部像素上仍有改善才应用结果，不允许通过排除更多像素来获胜。
    const auto overlap = a.rect().intersected(initial).intersected(b.rect().translated(best));
    int gain = 0;
    for (int y = overlap.top(); y <= overlap.bottom(); ++y) {
        const auto *row = reinterpret_cast<const QRgb *>(a.constScanLine(y));
        const auto *current = reinterpret_cast<const QRgb *>(b.constScanLine(y - options.offset.y()));
        const auto *proposed = reinterpret_cast<const QRgb *>(b.constScanLine(y - best.y()));
        for (int x = overlap.left(); x <= overlap.right(); ++x) {
            const auto p = row[x], before = current[x - options.offset.x()], after = proposed[x - best.x()];
            if (keyed(p) || keyed(before) || keyed(after)) continue;
            gain += int(matches(p, after)) - int(matches(p, before));
        }
    }
    if (gain <= 0)
        return reject(error, QObject::tr("The sampled offset did not improve the full overlap. Alignment unchanged."));
    *offset = best;
    if (error) error->clear();
    return true;
}

} // namespace Picture
} // namespace LqCompare
