#include "picturecomparesession.h"
#include "picturecompareview.h"

#include <QFileInfo>
#include <QSignalBlocker>

namespace LqCompare {
namespace {
bool reject(QString *error, const QString &reason)
{
    if (error) *error = reason;
    return false;
}
}

PictureCompareSession::PictureCompareSession(QObject *parent)
    : PictureCompareSession({}, {}, parent) {}

PictureCompareSession::PictureCompareSession(const QString &left, const QString &right, QObject *parent)
    : CompareSession(QStringLiteral("picture"), parent), m_leftPath(left), m_rightPath(right)
{
    updateTitle();
    connect(sessionSettings(), &SessionSettings::changed, this, [this](const QString &) {
        Picture::CompareOptions options;
        const auto advanced = sessionSettings()->value("picture.advanced").toMap();
        options.distance = static_cast<Picture::Distance>(qBound(0, advanced.value("metric").toInt(), 2));
        options.ignoreTransparent = advanced.value("transparent").toBool();
        options.overlapOnly = advanced.value("overlap").toBool();
        options.ignoreColor = QColor(advanced.value("color").toString());
        options.quarterTurns = qBound(0, advanced.value("rotation").toInt(), 3);
        options.mirrorX = advanced.value("mirrorX").toBool();
        options.mirrorY = advanced.value("mirrorY").toBool();
        options.matchSize = advanced.value("matchSize").toBool();
        options.offset = QPoint(advanced.value("offsetX").toInt(), advanced.value("offsetY").toInt());
        const auto coord = [&advanced](const QString &key) { return qBound(0, advanced.value(key).toInt(), 32768); };
        options.area = QRect(coord("x"), coord("y"), coord("width"), coord("height"));
        options.insideOnly = advanced.value("inside").toBool();
        options.channelTolerance = qBound(0, sessionSettings()->value(QStringLiteral("picture.channelTolerance"), 0).toInt(),
            options.distance == Picture::Distance::Sum ? 1020 : 255);
        options.alphaMode = static_cast<Picture::AlphaMode>(qBound(0,
            sessionSettings()->value(QStringLiteral("picture.alphaMode"), 0).toInt(), 2));
        options.connectivity = sessionSettings()->value(QStringLiteral("picture.connectivity"), 4).toInt() == 8
            ? Picture::Connectivity::Eight : Picture::Connectivity::Four;
        QString error;
        if (!setComparisonOptions(options, &error)) reportError(error);
    });
}

bool PictureCompareSession::setPaths(const QString &left, const QString &right, QString *error)
{
    if (state() == State::Closed) return reject(error, tr("This session has been closed."));
    if (state() == State::Opening) return reject(error, tr("The image pair is already being opened."));
    if (state() == State::Open) return loadPair(left, right, error);
    m_leftPath = left;
    m_rightPath = right;
    updateTitle();
    emit pathsChanged();
    if (error) error->clear();
    return true;
}

bool PictureCompareSession::loadPair(const QString &left, const QString &right, QString *error)
{
    Picture::Document nextLeft, nextRight;
    Picture::Result nextResult;
    QString reason;
    reportProgress(0, 3, tr("Reading images"));
    if (!Picture::load(left, &nextLeft, &reason)) {
        reportProgress(0, 0);
        return reject(error, tr("Left image: %1").arg(reason));
    }
    reportProgress(1, 3, tr("Reading images"));
    if (!Picture::load(right, &nextRight, &reason)) {
        reportProgress(0, 0);
        return reject(error, tr("Right image: %1").arg(reason));
    }
    reportProgress(2, 3, tr("Comparing original pixels"));
    auto options = m_options;
    if (!m_left.image.isNull() && (m_left.path != nextLeft.path || m_right.path != nextRight.path)) {
        // 新文件对不沿用上一对图片特有的裁剪和对齐。
        options.area = {};
        options.ignoreColor = {};
        options.offset = {};
        options.quarterTurns = 0;
        options.mirrorX = options.mirrorY = options.matchSize = false;
    }
    if (!Picture::compare(nextLeft.image, nextRight.image, &nextResult, &reason, options)) {
        reportProgress(0, 0);
        return reject(error, reason);
    }
    m_left = std::move(nextLeft);
    m_right = std::move(nextRight);
    m_options = options;
    storeOptions();
    m_result = std::move(nextResult);
    m_currentDifference = m_result.regions.isEmpty() ? -1 : 0;
    m_leftPath = m_left.path;
    m_rightPath = m_right.path;
    setDirty(false);
    updateTitle();
    updateStatus();
    reportProgress(0, 0);
    emit pathsChanged();
    emit comparisonChanged();
    emit currentDifferenceChanged(m_currentDifference);
    if (error) error->clear();
    return true;
}

bool PictureCompareSession::setComparisonOptions(const Picture::CompareOptions &options, QString *error)
{
    if (state() == State::Closed) return reject(error, tr("This session has been closed."));
    if (options.channelTolerance < 0 || options.channelTolerance > (options.distance == Picture::Distance::Sum ? 1020 : 255)
        || static_cast<int>(options.distance) < 0 || static_cast<int>(options.distance) > 2
        || options.quarterTurns < 0 || options.quarterTurns > 3
        || qAbs(qint64(options.offset.x())) > 32768 || qAbs(qint64(options.offset.y())) > 32768
        || static_cast<int>(options.alphaMode) < 0 || static_cast<int>(options.alphaMode) > 2
        || (options.connectivity != Picture::Connectivity::Four && options.connectivity != Picture::Connectivity::Eight))
        return reject(error, tr("Invalid image comparison options."));
    Picture::Result next;
    if (!m_left.image.isNull() && !m_right.image.isNull()
        && !Picture::compare(m_left.image, m_right.image, &next, error, options)) return false;
    m_options = options;
    if (!next.differenceImage.isNull()) m_result = std::move(next);
    m_currentDifference = m_result.regions.isEmpty() ? -1 : 0;
    storeOptions();
    updateStatus();
    emit comparisonChanged();
    emit currentDifferenceChanged(m_currentDifference);
    if (error) error->clear();
    return true;
}

void PictureCompareSession::storeOptions()
{
    const auto &o = m_options;
    const QSignalBlocker blocker(sessionSettings());
    sessionSettings()->setValue("picture.channelTolerance", o.channelTolerance);
    sessionSettings()->setValue("picture.alphaMode", static_cast<int>(o.alphaMode));
    sessionSettings()->setValue("picture.connectivity", o.connectivity == Picture::Connectivity::Eight ? 8 : 4);
    sessionSettings()->setValue("picture.advanced", QVariantMap{
        {"metric", int(o.distance)}, {"transparent", o.ignoreTransparent}, {"overlap", o.overlapOnly},
        {"color", o.ignoreColor.isValid() ? o.ignoreColor.name() : QString()}, {"rotation", o.quarterTurns},
        {"mirrorX", o.mirrorX}, {"mirrorY", o.mirrorY}, {"matchSize", o.matchSize},
        {"offsetX", o.offset.x()}, {"offsetY", o.offset.y()}, {"inside", o.insideOnly},
        {"x", o.area.x()}, {"y", o.area.y()}, {"width", o.area.width()}, {"height", o.area.height()}});
}

bool PictureCompareSession::swapSides(QString *error)
{
    if (state() != State::Open || m_left.image.isNull()) return reject(error, tr("Open two images first."));
    auto options = m_options;
    if (options.quarterTurns || options.mirrorX || options.mirrorY || options.matchSize)
        return reject(error, tr("Reset the right image transform before swapping sides."));
    options.offset = -options.offset;
    Picture::Result next;
    if (!Picture::compare(m_right.image, m_left.image, &next, error, options)) return false;
    std::swap(m_left, m_right);
    m_leftPath.swap(m_rightPath);
    m_result = std::move(next);
    m_options = options;
    storeOptions();
    updateTitle();
    updateStatus();
    emit pathsChanged();
    emit comparisonChanged();
    emit currentDifferenceChanged(m_currentDifference);
    return true;
}

QString PictureCompareSession::rulesSummary() const
{
    const auto &o = m_options;
    const QString metric = o.distance == Picture::Distance::Sum ? tr("Sum")
        : o.distance == Picture::Distance::Luma ? tr("Luma") : tr("Max channel");
    const QString alpha = o.alphaMode == Picture::AlphaMode::Include ? tr("RGBA")
        : o.alphaMode == Picture::AlphaMode::Ignore ? tr("RGB") : tr("Alpha only");
    QStringList parts{tr("%1 tolerance %2 (%3)").arg(metric).arg(o.channelTolerance).arg(alpha)};
    if (o.quarterTurns) parts << tr("Right +%1°").arg(90 * o.quarterTurns);
    if (o.mirrorX) parts << tr("Flipped horizontally");
    if (o.mirrorY) parts << tr("Flipped vertically");
    if (o.matchSize) parts << tr("Scaled to left");
    if (!o.offset.isNull()) parts << tr("Offset (%1, %2)").arg(o.offset.x()).arg(o.offset.y());
    if (o.overlapOnly) parts << tr("Overlap only");
    if (o.ignoreTransparent) parts << tr("Skip transparent pairs");
    if (o.ignoreColor.isValid()) parts << tr("Skip %1").arg(o.ignoreColor.name());
    if (o.area.isValid()) parts << tr("%1 (%2, %3) %4 × %5").arg(o.insideOnly ? tr("Only") : tr("Exclude"))
        .arg(o.area.x()).arg(o.area.y()).arg(o.area.width()).arg(o.area.height());
    return parts.join(QStringLiteral(" • "));
}

QWidget *PictureCompareSession::createView(QWidget *parent) { return new PictureCompareView(this, parent); }
bool PictureCompareSession::doOpen(QString *error)
{
    if (m_leftPath.isEmpty() && m_rightPath.isEmpty()) {
        updateStatus();
        if (error) error->clear();
        return true;
    }
    return loadPair(m_leftPath, m_rightPath, error);
}
bool PictureCompareSession::doReload(QString *error) { return doOpen(error); }
bool PictureCompareSession::doSave(QString *error) { return reject(error, tr("Image comparison is read-only.")); }
void PictureCompareSession::doClose()
{
    m_left = {};
    m_right = {};
    m_result = {};
    m_currentDifference = -1;
    updateStatus();
    emit comparisonChanged();
    emit currentDifferenceChanged(-1);
}

void PictureCompareSession::selectDifference(int index)
{
    if (state() == State::Closed || index < 0 || index >= m_result.regions.size()) return;
    m_currentDifference = index;
    updateStatus();
    // Re-selecting a region also relocates it after the user has panned away.
    emit currentDifferenceChanged(index);
}
QVector<int> PictureCompareSession::navigationOrder() const
{
    // 窗口快捷键遵守视图筛选和排序，尚未创建视图时使用原始区域顺序。
    if (const auto *view = qobject_cast<PictureCompareView *>(widget())) return view->visibleRegions();
    QVector<int> order(m_result.regions.size());
    for (int i = 0; i < order.size(); ++i) order[i] = i;
    return order;
}

void PictureCompareSession::previousDifference()
{
    const auto order = navigationOrder();
    selectDifference(order.value(qMax(0, order.indexOf(m_currentDifference) - 1), -1));
}
void PictureCompareSession::nextDifference()
{
    const auto order = navigationOrder();
    selectDifference(order.value(qMin(order.size() - 1, order.indexOf(m_currentDifference) + 1), -1));
}
void PictureCompareSession::firstDifference() { selectDifference(navigationOrder().value(0, -1)); }
void PictureCompareSession::lastDifference()
{
    const auto order = navigationOrder();
    if (!order.isEmpty()) selectDifference(order.last());
}

void PictureCompareSession::updateTitle()
{
    setTitle(tr("%1 ↔ %2").arg(m_leftPath.isEmpty() ? tr("Choose image") : QFileInfo(m_leftPath).fileName(),
                               m_rightPath.isEmpty() ? tr("Choose image") : QFileInfo(m_rightPath).fileName()));
}

void PictureCompareSession::updateStatus()
{
    if (m_left.image.isNull()) { setStatusText(tr("Read-only image comparison • Choose two images")); return; }
    QString status = tr("Read-only • %1 / %2 pixels differ (%3%) • Only left: %4, only right: %5 • %6")
                  .arg(m_result.differentPixels).arg(m_result.totalPixels)
                  .arg(m_result.differencePercent(), 0, 'f', 2)
                  .arg(m_result.leftOnlyPixels).arg(m_result.rightOnlyPixels)
                  .arg(rulesSummary());
    if (m_result.excludedPixels) status += tr(" • %1 excluded").arg(m_result.excludedPixels);
    if (!m_result.totalPixels) status += tr(" • No pixels in scope. Equality is undetermined.");
    status += tr(" • %1 regions (%2-neighbor); selected %3 / %4")
        .arg(m_result.regionCount).arg(m_options.connectivity == Picture::Connectivity::Four ? 4 : 8)
        .arg(m_currentDifference + 1).arg(m_result.regions.size());
    if (m_result.regionsTruncated)
        status += tr(" • Navigation limited to the first %1 regions; total region/pixel counts are exact.").arg(m_result.regions.size());
    setStatusText(status);
}

}
