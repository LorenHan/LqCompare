#include <QtTest>
#include <QComboBox>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QSplitter>
#include <QTemporaryDir>
#include <QWheelEvent>
#include <QtEndian>
#include <cmath>

#include "picturediff.h"
#include "picturecomparesession.h"
#include "picturecompareview.h"

using namespace LqCompare;

namespace {
QImage solid(QSize size, QRgb color)
{
    QImage image(size, QImage::Format_ARGB32);
    image.fill(color);
    return image;
}
QByteArray readAll(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}
bool writeAll(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}
QString screenshotPath(const QString &name)
{
    const QString path = QDir::tempPath() + QStringLiteral("/lqcompare-special-picture-") + name + QStringLiteral(".png");
    qInfo().noquote() << "Screenshot:" << path;
    return path;
}
}

class SpecialPictureTests : public QObject {
    Q_OBJECT
private slots:
    void equalAndSinglePixel();
    void toleranceBoundary();
    void transparencyModes();
    void missingPixelsAndUnion();
    void invalidArgumentsAreTransactional();
    void pngRoundTripAndMetadata();
    void formatByContent();
    void unknownAndDamagedFiles();
    void limitsBeforeDecode();
    void animationRejected();
    void apngRejected();
    void readOnlySessionAndAtomicReload();
    void emptySessionAndPathSelection();
    void settingsRecompute();
    void viewModesZoomAndSync();
    void controlWheelZoomUsesVerticalAngle();
    void controlWheelKeepsOriginalPixelUnderCursor_data();
    void controlWheelKeepsOriginalPixelUnderCursor();
    void ordinaryWheelStillScrollsLinkedPanels();
    void viewFitUsesNarrowerPane();
    void viewNextRevealsEdgeInBothPanes_data();
    void viewNextRevealsEdgeInBothPanes();
    void reloadKeepsDraftImagePathUntilOpen();
    void viewOpenError();
};

void SpecialPictureTests::equalAndSinglePixel()
{
    QImage left = solid({4, 3}, qRgba(10, 20, 30, 255)), right = left;
    Picture::Result result;
    QString error;
    QVERIFY2(Picture::compare(left, right, &result, &error), qPrintable(error));
    QCOMPARE(result.totalPixels, qint64(12));
    QCOMPARE(result.differentPixels, qint64(0));
    QVERIFY(result.differenceBounds.isEmpty());
    right.setPixel(2, 1, qRgba(20, 20, 30, 255));
    QVERIFY(Picture::compare(left, right, &result));
    QCOMPARE(result.differentPixels, qint64(1));
    QCOMPARE(result.differenceBounds, QRect(2, 1, 1, 1));
    QCOMPARE(result.differenceImage.pixel(2, 1), qRgb(10, 0, 0));
    QCOMPARE(result.differenceImage.pixel(0, 0), qRgb(0, 0, 0));
}

void SpecialPictureTests::toleranceBoundary()
{
    const QImage left = solid({1, 1}, qRgb(10, 20, 30));
    const QImage right = solid({1, 1}, qRgb(15, 26, 37));
    Picture::Result result;
    Picture::CompareOptions options;
    options.channelTolerance = 6;
    QVERIFY(Picture::compare(left, right, &result, nullptr, options));
    QCOMPARE(result.differentPixels, qint64(1));
    options.channelTolerance = 7;
    QVERIFY(Picture::compare(left, right, &result, nullptr, options));
    QCOMPARE(result.differentPixels, qint64(0));
}

void SpecialPictureTests::transparencyModes()
{
    QImage left = solid({2, 1}, qRgba(10, 20, 30, 0));
    QImage right = left;
    right.setPixel(0, 0, qRgba(10, 20, 30, 100));
    right.setPixel(1, 0, qRgba(100, 20, 30, 0)); // invisible RGB still matters
    Picture::Result result;
    Picture::CompareOptions options;
    QVERIFY(Picture::compare(left, right, &result, nullptr, options));
    QCOMPARE(result.differentPixels, qint64(2));
    QCOMPARE(result.differenceImage.pixel(0, 0), qRgb(100, 0, 100));
    options.alphaMode = Picture::AlphaMode::Ignore;
    QVERIFY(Picture::compare(left, right, &result, nullptr, options));
    QCOMPARE(result.differentPixels, qint64(1));
    QCOMPARE(result.differenceBounds, QRect(1, 0, 1, 1));
    options.alphaMode = Picture::AlphaMode::Only;
    QVERIFY(Picture::compare(left, right, &result, nullptr, options));
    QCOMPARE(result.differentPixels, qint64(1));
    QCOMPARE(result.differenceBounds, QRect(0, 0, 1, 1));
}

void SpecialPictureTests::missingPixelsAndUnion()
{
    const QImage left = solid({3, 1}, qRgba(0, 0, 0, 0));
    const QImage right = solid({1, 3}, qRgba(0, 0, 0, 0));
    Picture::Result result;
    Picture::CompareOptions options;
    options.channelTolerance = 255; // absence is independent of tolerance/alpha
    options.alphaMode = Picture::AlphaMode::Only;
    QVERIFY(Picture::compare(left, right, &result, nullptr, options));
    QCOMPARE(result.canvasSize, QSize(3, 3));
    QCOMPARE(result.totalPixels, qint64(5));
    QCOMPARE(result.differentPixels, qint64(4));
    QCOMPARE(result.leftOnlyPixels, qint64(2));
    QCOMPARE(result.rightOnlyPixels, qint64(2));
    QCOMPARE(result.differencePercent(), 80.0);
    QCOMPARE(result.differenceImage.pixel(2, 2), qRgba(0, 0, 0, 0));
    QCOMPARE(result.differenceImage.pixel(2, 0), qRgb(255, 160, 0));
    QCOMPARE(result.differenceImage.pixel(0, 2), qRgb(0, 200, 255));
}

void SpecialPictureTests::invalidArgumentsAreTransactional()
{
    Picture::Result result;
    result.differentPixels = 42;
    QString error;
    QImage image = solid({4, 4}, qRgb(1, 2, 3));
    QVERIFY(!Picture::compare({}, image, &result, &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(result.differentPixels, qint64(42));
    Picture::CompareOptions options;
    options.channelTolerance = 256;
    QVERIFY(!Picture::compare(image, image, &result, &error, options));
    options.channelTolerance = 0;
    options.alphaMode = static_cast<Picture::AlphaMode>(8);
    QVERIFY(!Picture::compare(image, image, &result, &error, options));
    Picture::Limits limits;
    limits.maximumPixels = 4;
    QVERIFY(!Picture::compare(image, image, &result, &error, {}, limits));
    QCOMPARE(result.differentPixels, qint64(42));
    QCOMPARE(image.pixel(0, 0), qRgb(1, 2, 3));
}

void SpecialPictureTests::pngRoundTripAndMetadata()
{
    QTemporaryDir dir;
    QImage image = solid({12, 10}, qRgba(20, 30, 40, 0));
    image.setDotsPerMeterX(3780); image.setDotsPerMeterY(3780);
    const QString path = dir.filePath(QStringLiteral("image.png"));
    QVERIFY(image.save(path));
    Picture::Document document;
    QString error;
    QVERIFY2(Picture::load(path, &document, &error), qPrintable(error));
    QCOMPARE(document.originalSize, QSize(12, 10));
    QCOMPARE(document.format, QByteArray("PNG"));
    QVERIFY(document.hasAlpha);
    QVERIFY(std::abs(document.horizontalDpi - 96) < 0.1);
    QCOMPARE(document.image.pixel(0, 0), qRgba(20, 30, 40, 0));
    QCOMPARE(document.image.devicePixelRatio(), 1.0);
    QCOMPARE(document.image.format(), QImage::Format_ARGB32);
}

void SpecialPictureTests::formatByContent()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("misleading.dat"));
    QVERIFY(solid({2, 3}, qRgb(5, 6, 7)).save(path, "PNG"));
    Picture::Document document;
    QString error;
    QVERIFY2(Picture::load(path, &document, &error), qPrintable(error));
    QCOMPARE(document.format, QByteArray("PNG"));
    QCOMPARE(document.originalSize, QSize(2, 3));
}

void SpecialPictureTests::unknownAndDamagedFiles()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("broken.png"));
    Picture::Document document;
    document.path = QStringLiteral("sentinel");
    QString error;
    QVERIFY(writeAll(path, QByteArray("not an image")));
    QVERIFY(!Picture::load(path, &document, &error));
    QVERIFY(error.contains(path));
    QCOMPARE(document.path, QStringLiteral("sentinel"));
    QVERIFY(writeAll(path, QByteArray::fromHex("89504e470d0a1a0a0000000d4948445200000001")));
    QVERIFY(!Picture::load(path, &document, &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!Picture::load(dir.path(), &document, &error));
    QVERIFY(!Picture::load(dir.filePath(QStringLiteral("absent.png")), &document, &error));
}

void SpecialPictureTests::limitsBeforeDecode()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("huge.bmp"));
    QByteArray bmp;
    QDataStream data(&bmp, QIODevice::WriteOnly);
    data.setByteOrder(QDataStream::LittleEndian);
    data.writeRawData("BM", 2);
    data << quint32(54) << quint16(0) << quint16(0) << quint32(54)
         << quint32(40) << qint32(8000) << qint32(8000) << quint16(1) << quint16(24)
         << quint32(0) << quint32(0) << qint32(0) << qint32(0) << quint32(0) << quint32(0);
    QVERIFY(writeAll(path, bmp));
    Picture::Document document;
    QString error;
    QVERIFY(!Picture::load(path, &document, &error));
    QVERIFY2(error.contains(QStringLiteral("exceed")), qPrintable(error));
    const QString small = dir.filePath(QStringLiteral("small.png"));
    QVERIFY(solid({3, 3}, qRgb(0, 0, 0)).save(small));
    Picture::Limits limits; limits.maximumFileBytes = 1;
    QVERIFY(!Picture::load(small, &document, &error, limits));
    QVERIFY(error.contains(QStringLiteral("input limit")));
}

void SpecialPictureTests::animationRejected()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("animated.gif"));
    // Two 1×1 GIF89a frames; generated inline so no binary fixture is required.
    const QByteArray header = QByteArray::fromHex("47494638396101000100800000000000ffffff");
    const QByteArray frame = QByteArray::fromHex("21f90400000000002c0000000001000100000202440100");
    QVERIFY(writeAll(path, header + frame + frame + QByteArray(1, char(0x3b))));
    Picture::Document document;
    QString error;
    QVERIFY(!Picture::load(path, &document, &error));
    QVERIFY2(error.contains(QStringLiteral("frame")), qPrintable(error));
    const QString mpo = dir.filePath(QStringLiteral("multi.mpo"));
    QVERIFY(solid({2, 2}, qRgb(10, 20, 30)).save(mpo, "JPEG"));
    QByteArray jpeg = readAll(mpo);
    jpeg.insert(2, QByteArray::fromHex("ffe200064d504600")); // MPF APP2 signature
    QVERIFY(writeAll(mpo, jpeg));
    QVERIFY(!Picture::load(mpo, &document, &error));
    QVERIFY2(error.contains(QStringLiteral("JPEG/MPO")), qPrintable(error));
}

void SpecialPictureTests::apngRejected()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("animated.png"));
    QVERIFY(solid({1, 1}, qRgb(0, 0, 0)).save(path));
    QByteArray png = readAll(path);
    // A valid acTL with 2 frames and 0 loops. No decoder must see first-frame-only
    // success even when Qt's PNG plugin does not advertise APNG support.
    png.insert(33, QByteArray::fromHex("000000086163544c0000000200000000f38d9370"));
    QVERIFY(writeAll(path, png));
    Picture::Document document;
    QString error;
    QVERIFY(!Picture::load(path, &document, &error));
    QVERIFY2(error.contains(QStringLiteral("Animated PNG")), qPrintable(error));
}

void SpecialPictureTests::readOnlySessionAndAtomicReload()
{
    QTemporaryDir dir;
    const QString left = dir.filePath(QStringLiteral("left.png")), right = dir.filePath(QStringLiteral("right.png"));
    QVERIFY(solid({3, 2}, qRgb(10, 20, 30)).save(left));
    QVERIFY(solid({3, 2}, qRgb(10, 20, 30)).save(right));
    const QByteArray beforeLeft = readAll(left), beforeRight = readAll(right);
    PictureCompareSession session(left, right);
    QString error;
    QVERIFY2(session.open(&error), qPrintable(error));
    QCOMPARE(session.typeId(), QStringLiteral("picture"));
    QVERIFY(!session.canSave());
    session.setDirty(true);
    QVERIFY(!session.canSave());
    QVERIFY(!session.save(&error));
    session.setDirty(false);
    QVERIFY(!session.setPaths(left, dir.filePath(QStringLiteral("missing.png")), &error));
    QCOMPARE(session.rightPath(), right);
    QCOMPARE(session.comparison().differentPixels, qint64(0));
    QCOMPARE(readAll(left), beforeLeft); QCOMPARE(readAll(right), beforeRight);
    QVERIFY(writeAll(right, QByteArray("broken")));
    QVERIFY(!session.reload(&error));
    QCOMPARE(session.state(), CompareSession::State::Open);
    QCOMPARE(session.rightDocument().image.pixel(0, 0), qRgb(10, 20, 30));
    QVERIFY(solid({3, 2}, qRgb(40, 20, 30)).save(right));
    QVERIFY(session.reload(&error));
    QCOMPARE(session.comparison().differentPixels, qint64(6));
    session.close();
    QVERIFY(session.leftDocument().image.isNull());
    QVERIFY(!session.setPaths(left, right, &error));
}

void SpecialPictureTests::emptySessionAndPathSelection()
{
    PictureCompareSession session;
    QVERIFY(session.open());
    QCOMPARE(session.state(), CompareSession::State::Open);
    std::unique_ptr<QWidget> view(session.createWidget());
    QVERIFY(view);
    QVERIFY(session.statusText().contains(QStringLiteral("Choose")));
    QVERIFY(!session.setPaths(QStringLiteral("missing"), QString(), nullptr));
    QVERIFY(session.leftPath().isEmpty());
}

void SpecialPictureTests::settingsRecompute()
{
    QTemporaryDir dir;
    const QString left = dir.filePath(QStringLiteral("left.png")), right = dir.filePath(QStringLiteral("right.png"));
    QVERIFY(solid({2, 2}, qRgba(10, 20, 30, 0)).save(left));
    QVERIFY(solid({2, 2}, qRgba(10, 20, 30, 4)).save(right));
    PictureCompareSession session(left, right);
    QVERIFY(session.open());
    QCOMPARE(session.comparison().differentPixels, qint64(4));
    QVERIFY(session.sessionSettings()->setValue(QStringLiteral("picture.channelTolerance"), 4));
    QCOMPARE(session.comparison().differentPixels, qint64(0));
    Picture::CompareOptions options;
    options.alphaMode = Picture::AlphaMode::Ignore;
    QVERIFY(session.setComparisonOptions(options));
    QCOMPARE(session.sessionSettings()->value(QStringLiteral("picture.alphaMode")).toInt(), 1);
    QCOMPARE(session.comparison().differentPixels, qint64(0));
    QVERIFY(!session.isDirty());
}

void SpecialPictureTests::controlWheelZoomUsesVerticalAngle()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString left = dir.filePath(QStringLiteral("left.png"));
    const QString right = dir.filePath(QStringLiteral("right.png"));
    const QImage image = solid({40, 30}, qRgb(30, 110, 180));
    QVERIFY(image.save(left));
    QVERIFY(image.save(right));
    PictureCompareSession session(left, right);
    QVERIFY(session.open());
    std::unique_ptr<PictureCompareView> view(qobject_cast<PictureCompareView *>(session.createWidget()));
    QVERIFY(view);
    auto *area = view->findChild<QScrollArea *>(QStringLiteral("pictureLeftScroll"));
    QVERIFY(area && area->widget());
    QWidget *canvas = area->widget();
    const auto wheel = [canvas](QPoint angle, Qt::ScrollPhase phase, Qt::KeyboardModifiers modifiers) {
        QWheelEvent event(QPointF(5, 5), QPointF(5, 5), QPoint(), angle,
                          Qt::NoButton, modifiers, phase, false);
        QApplication::sendEvent(canvas, &event);
    };
    QCOMPARE(view->zoomFactor(), 1.0);
    wheel(QPoint(120, 0), Qt::ScrollUpdate, Qt::ControlModifier);
    QCOMPARE(view->zoomFactor(), 1.0);
    wheel(QPoint(), Qt::ScrollEnd, Qt::ControlModifier);
    QCOMPARE(view->zoomFactor(), 1.0);
    wheel(QPoint(0, 240), Qt::NoScrollPhase, Qt::NoModifier);
    QCOMPARE(view->zoomFactor(), 1.0);
    wheel(QPoint(0, 240), Qt::NoScrollPhase, Qt::ControlModifier);
    QVERIFY(qAbs(view->zoomFactor() - 1.5625) < 0.001);
    wheel(QPoint(0, -240), Qt::NoScrollPhase, Qt::ControlModifier);
    QCOMPARE(view->zoomFactor(), 1.0);
}

void SpecialPictureTests::controlWheelKeepsOriginalPixelUnderCursor_data()
{
    QTest::addColumn<int>("mode");
    QTest::addColumn<bool>("rightPane");
    QTest::addColumn<double>("startZoom");
    QTest::addColumn<int>("angle");
    QTest::addColumn<int>("edge");
    QTest::newRow("paired-left-in") << 0 << false << 1.0 << 120 << 0;
    QTest::newRow("paired-right-out") << 0 << true << 2.0 << -120 << 0;
    QTest::newRow("overlay-in") << 1 << false << 1.0 << 120 << 0;
    QTest::newRow("difference-out") << 2 << false << 2.0 << -120 << 0;
    QTest::newRow("fractional-rounded-zoom") << 1 << false << 1.3 << 60 << 0;
    QTest::newRow("clamp-top-left") << 0 << false << 1.0 << -120 << 1;
    QTest::newRow("clamp-bottom-right") << 0 << true << 2.0 << -120 << 2;
    QTest::newRow("maximum-zoom") << 0 << true << 16.0 << 120 << 0;
    QTest::newRow("minimum-zoom") << 1 << false << 0.01 << -120 << 3;
}

void SpecialPictureTests::controlWheelKeepsOriginalPixelUnderCursor()
{
    QFETCH(int, mode);
    QFETCH(bool, rightPane);
    QFETCH(double, startZoom);
    QFETCH(int, angle);
    QFETCH(int, edge);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString left = dir.filePath(QStringLiteral("left.png")), right = dir.filePath(QStringLiteral("right.png"));
    QImage a = solid({1600, 1000}, qRgba(28, 80, 160, 255)), b = a;
    b.setPixel(250, 230, qRgba(210, 40, 80, 255));
    QVERIFY(a.save(left));
    QVERIFY(b.save(right));
    const QByteArray originalLeft = readAll(left), originalRight = readAll(right);
    QVERIFY(!originalLeft.isEmpty() && !originalRight.isEmpty());
    PictureCompareSession session(left, right);
    QVERIFY(session.open());
    const auto pixelCount = session.comparison().differentPixels;
    const int selected = session.currentDifference();
    QCOMPARE(pixelCount, qint64(1));
    std::unique_ptr<PictureCompareView> view(qobject_cast<PictureCompareView *>(session.createWidget()));
    QVERIFY(view);
    view->setLayoutDirection(Qt::LeftToRight);
    view->resize(1080, 700);
    view->show();
    auto *leftScroll = view->findChild<QScrollArea *>(QStringLiteral("pictureLeftScroll"));
    auto *rightScroll = view->findChild<QScrollArea *>(QStringLiteral("pictureRightScroll"));
    auto *modeBox = view->findChild<QComboBox *>(QStringLiteral("pictureMode"));
    QVERIFY(leftScroll && rightScroll && modeBox);
    QScrollArea *composite = nullptr;
    for (auto *scroll : view->findChildren<QScrollArea *>())
        if (scroll != leftScroll && scroll != rightScroll) composite = scroll;
    QVERIFY(composite);
    modeBox->setCurrentIndex(mode);
    view->setZoomFactor(startZoom);
    QCoreApplication::processEvents();
    QScrollArea *source = mode == 0 ? (rightPane ? rightScroll : leftScroll) : composite;
    QVERIFY(source->isVisible() && source->widget());
    auto *canvas = source->widget();
    auto *horizontal = source->horizontalScrollBar(), *vertical = source->verticalScrollBar();
    QCOMPARE(view->zoomFactor(), startZoom);
    if (edge == 0) {
        QVERIFY(horizontal->maximum() > 200 && vertical->maximum() > 150);
        horizontal->setValue(200);
        vertical->setValue(150);
    } else if (edge == 1) {
        horizontal->setValue(horizontal->minimum());
        vertical->setValue(vertical->minimum());
    } else if (edge == 2) {
        QVERIFY(horizontal->maximum() > 0 && vertical->maximum() > 0);
        horizontal->setValue(horizontal->maximum());
        vertical->setValue(vertical->maximum());
    }

    // Choose a real point inside the current visible image, including the
    // tiny canvas at minimum zoom. Map it using the actual viewport geometry.
    const QPoint point = edge == 3
        ? canvas->mapTo(source->viewport(), QPoint(4, 3))
        : QPoint(qMin(73, source->viewport()->width() - 2), qMin(61, source->viewport()->height() - 2));
    QVERIFY(source->viewport()->rect().contains(point));
    const QPointF fraction(0.25, 0.5);
    const QPointF canvasPoint = QPointF(canvas->mapFrom(source->viewport(), point)) + fraction;
    QVERIFY(QRectF(canvas->rect()).contains(canvasPoint));
    const QPointF viewportPoint = QPointF(point) + fraction;
    const QPointF imageAnchor = canvasPoint / view->zoomFactor();
    const QPointF globalPoint = QPointF(source->viewport()->mapToGlobal(point)) + fraction;
    QWheelEvent wheel(canvasPoint, globalPoint, QPoint(), QPoint(0, angle),
                      Qt::NoButton, Qt::ControlModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(canvas, &wheel);
    QVERIFY(wheel.isAccepted());
    QCoreApplication::processEvents();

    const double expectedZoom = qRound(qBound(0.01, startZoom * std::pow(1.25, angle / 120.0), 16.0) * 1000.0) / 1000.0;
    QVERIFY(qAbs(view->zoomFactor() - expectedZoom) < 0.0001);
    // The source canvas uses top-left alignment and LTR horizontal scrolling.
    // Compare computed legal offsets and the actual mapped post-zoom point.
    const int wantedX = qRound(imageAnchor.x() * expectedZoom - viewportPoint.x());
    const int wantedY = qRound(imageAnchor.y() * expectedZoom - viewportPoint.y());
    const int clampedX = qBound(horizontal->minimum(), wantedX, horizontal->maximum());
    const int clampedY = qBound(vertical->minimum(), wantedY, vertical->maximum());
    QCOMPARE(horizontal->value(), clampedX);
    QCOMPARE(vertical->value(), clampedY);
    const QPointF actualPoint = QPointF(canvas->mapFrom(source->viewport(), point)) + fraction;
    if (wantedX == clampedX)
        QVERIFY(qAbs(actualPoint.x() - imageAnchor.x() * expectedZoom) <= 1.0);
    if (wantedY == clampedY)
        QVERIFY(qAbs(actualPoint.y() - imageAnchor.y() * expectedZoom) <= 1.0);
    for (auto *peer : {leftScroll, rightScroll, composite}) {
        QCOMPARE(peer->horizontalScrollBar()->value(),
                 qBound(peer->horizontalScrollBar()->minimum(), clampedX, peer->horizontalScrollBar()->maximum()));
        QCOMPARE(peer->verticalScrollBar()->value(),
                 qBound(peer->verticalScrollBar()->minimum(), clampedY, peer->verticalScrollBar()->maximum()));
    }
    QCOMPARE(session.comparison().differentPixels, pixelCount);
    QCOMPARE(session.currentDifference(), selected);
    QVERIFY(!session.isDirty() && !session.canSave());
    QCOMPARE(readAll(left), originalLeft);
    QCOMPARE(readAll(right), originalRight);
}

void SpecialPictureTests::ordinaryWheelStillScrollsLinkedPanels()
{
    QTemporaryDir dir;
    const QString left = dir.filePath(QStringLiteral("left.png")), right = dir.filePath(QStringLiteral("right.png"));
    const QImage image = solid({1200, 900}, qRgb(25, 80, 150));
    QVERIFY(image.save(left) && image.save(right));
    const auto originalLeft = readAll(left), originalRight = readAll(right);
    PictureCompareSession session(left, right);
    QVERIFY(session.open());
    std::unique_ptr<PictureCompareView> view(qobject_cast<PictureCompareView *>(session.createWidget()));
    QVERIFY(view);
    view->resize(1080, 700);
    view->show();
    view->setZoomFactor(2.0);
    QCoreApplication::processEvents();
    auto *source = view->findChild<QScrollArea *>(QStringLiteral("pictureLeftScroll"));
    auto *peer = view->findChild<QScrollArea *>(QStringLiteral("pictureRightScroll"));
    QVERIFY(source && peer && source->widget());
    auto *bar = source->verticalScrollBar();
    QVERIFY(bar->maximum() > 200);
    bar->setValue(100);
    const QPoint point(60, 60);
    QVERIFY(source->viewport()->rect().contains(point));
    // Normal scroll is handled by the actual scroll-area viewport, not zoom.
    QWheelEvent wheel(QPointF(point), QPointF(source->viewport()->mapToGlobal(point)), QPoint(), QPoint(0, -120),
                      Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(source->viewport(), &wheel);
    QTRY_VERIFY(bar->value() > 100);
    QCOMPARE(view->zoomFactor(), 2.0);
    QCOMPARE(peer->verticalScrollBar()->value(), bar->value());
    QCOMPARE(session.comparison().differentPixels, qint64(0));
    QVERIFY(!session.isDirty() && !session.canSave());
    QCOMPARE(readAll(left), originalLeft);
    QCOMPARE(readAll(right), originalRight);
}

void SpecialPictureTests::viewModesZoomAndSync()
{
    QTemporaryDir dir;
    const QString left = dir.filePath(QStringLiteral("left.png")), right = dir.filePath(QStringLiteral("right.png"));
    QImage a = solid({600, 400}, qRgba(30, 110, 180, 255));
    QImage b = a;
    for (int y = 60; y < 150; ++y) for (int x = 100; x < 200; ++x) b.setPixel(x, y, qRgba(230, 80, 60, 140));
    QVERIFY(a.save(left)); QVERIFY(b.save(right));
    PictureCompareSession session(left, right);
    QVERIFY(session.open());
    std::unique_ptr<PictureCompareView> view(qobject_cast<PictureCompareView *>(session.createWidget()));
    QVERIFY(view);
    view->resize(1080, 700); view->show();
    QTest::qWait(20);
    view->setZoomFactor(2.0);
    QCOMPARE(view->zoomFactor(), 2.0);
    auto *leftScroll = view->findChild<QScrollArea *>(QStringLiteral("pictureLeftScroll"));
    auto *rightScroll = view->findChild<QScrollArea *>(QStringLiteral("pictureRightScroll"));
    QVERIFY(leftScroll && rightScroll);
    leftScroll->horizontalScrollBar()->setValue(50);
    leftScroll->verticalScrollBar()->setValue(60);
    QCOMPARE(rightScroll->horizontalScrollBar()->value(), 50);
    QCOMPARE(rightScroll->verticalScrollBar()->value(), 60);
    auto *mode = view->findChild<QComboBox *>(QStringLiteral("pictureMode"));
    QVERIFY(mode); mode->setCurrentIndex(1); QCOMPARE(view->zoomFactor(), 2.0);
    QVERIFY(view->grab().save(screenshotPath(QStringLiteral("overlay"))));
    mode->setCurrentIndex(2); QCOMPARE(view->zoomFactor(), 2.0);
    QVERIFY(view->grab().save(screenshotPath(QStringLiteral("difference"))));
    mode->setCurrentIndex(0); QCOMPARE(view->zoomFactor(), 2.0);
    view->fitToWindow(); QVERIFY(view->zoomFactor() < 1.0);
    auto *alpha = view->findChild<QComboBox *>(QStringLiteral("pictureAlpha"));
    QVERIFY(alpha); alpha->setCurrentIndex(2);
    QCOMPARE(session.comparisonOptions().alphaMode, Picture::AlphaMode::Only);
    auto *tolerance = view->findChild<QSpinBox *>(QStringLiteral("pictureTolerance"));
    QVERIFY(tolerance); tolerance->setValue(255);
    QCOMPARE(session.comparison().differentPixels, qint64(0));
    tolerance->setValue(0); alpha->setCurrentIndex(0);
    const QPixmap screenshot = view->grab();
    QVERIFY(!screenshot.isNull());
    QVERIFY(screenshot.save(screenshotPath(QStringLiteral("ui"))));
}

void SpecialPictureTests::viewFitUsesNarrowerPane()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString left = dir.filePath(QStringLiteral("left.png")), right = dir.filePath(QStringLiteral("right.png"));
    const QImage image = solid({900, 400}, qRgba(30, 110, 180, 255));
    QVERIFY(image.save(left)); QVERIFY(image.save(right));
    PictureCompareSession session(left, right);
    QVERIFY(session.open());
    std::unique_ptr<PictureCompareView> view(qobject_cast<PictureCompareView *>(session.createWidget()));
    QVERIFY(view);
    view->resize(1080, 700); view->show();
    auto *leftScroll = view->findChild<QScrollArea *>(QStringLiteral("pictureLeftScroll"));
    auto *rightScroll = view->findChild<QScrollArea *>(QStringLiteral("pictureRightScroll"));
    auto *splitter = view->findChild<QSplitter *>();
    QVERIFY(leftScroll && rightScroll && splitter);
    splitter->setSizes({750, 220});
    QTRY_VERIFY(leftScroll->maximumViewportSize().width() > rightScroll->maximumViewportSize().width() + 100);
    view->fitToWindow();
    QTRY_COMPARE(rightScroll->horizontalScrollBar()->maximum(), 0);
    QCOMPARE(leftScroll->horizontalScrollBar()->maximum(), 0);
    QVERIFY(view->zoomFactor() > 0.01);
}

void SpecialPictureTests::viewNextRevealsEdgeInBothPanes_data()
{
    QTest::addColumn<int>("narrowSide");
    QTest::newRow("narrow left") << 0;
    QTest::newRow("narrow right") << 1;
    QTest::newRow("equal panes") << -1;
}

void SpecialPictureTests::viewNextRevealsEdgeInBothPanes()
{
    QFETCH(int, narrowSide);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto leftPath = dir.filePath("left.png"), rightPath = dir.filePath("right.png");
    QImage a = solid({900, 400}, qRgb(30, 110, 180));
    QImage b = a;
    for (int y = 50; y < 62; ++y) {
        for (int x = 40; x < 52; ++x) b.setPixel(x, y, qRgb(240, 20, 0));
        for (int x = 880; x < 892; ++x) b.setPixel(x, y, qRgb(240, 20, 0));
    }
    QVERIFY(a.save(leftPath)); QVERIFY(b.save(rightPath));
    PictureCompareSession session(leftPath, rightPath);
    QVERIFY(session.open());
    QCOMPARE(session.comparison().regions.size(), 2);
    std::unique_ptr<PictureCompareView> view(qobject_cast<PictureCompareView *>(session.createWidget()));
    QVERIFY(view);
    view->resize(1080, 700); view->show();
    auto *left = view->findChild<QScrollArea *>("pictureLeftScroll");
    auto *right = view->findChild<QScrollArea *>("pictureRightScroll");
    auto *splitter = view->findChild<QSplitter *>();
    auto *next = view->findChild<QPushButton *>("pictureNextDifference");
    QVERIFY(left && right && splitter && next);
    splitter->setSizes(narrowSide < 0 ? QList<int>{485, 485}
                                     : narrowSide == 0 ? QList<int>{220, 750} : QList<int>{750, 220});
    if (narrowSide >= 0) {
        auto *narrow = narrowSide == 0 ? left : right;
        auto *wide = narrowSide == 0 ? right : left;
        QTRY_VERIFY(wide->viewport()->width() > narrow->viewport()->width() + 100);
    }
    view->setZoomFactor(1.0);
    QCOMPARE(session.currentDifference(), 0);
    QVERIFY(next->isEnabled());
    next->click();
    QCOMPARE(session.currentDifference(), 1);
    QCOMPARE(view->zoomFactor(), 1.0);
    const QRect bounds = session.comparison().regions.at(1).bounds;
    QCOMPARE(bounds.left(), 880);
    for (auto *scroll : {left, right}) {
        const QRect inViewport(scroll->widget()->mapTo(scroll->viewport(), bounds.topLeft()), bounds.size());
        QVERIFY2(scroll->viewport()->rect().contains(inViewport), qPrintable(scroll->objectName()));
    }
    if (narrowSide < 0)
        QCOMPARE(left->horizontalScrollBar()->value(), right->horizontalScrollBar()->value());
}

void SpecialPictureTests::reloadKeepsDraftImagePathUntilOpen()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto left = dir.filePath(QStringLiteral("left.png"));
    const auto right = dir.filePath(QStringLiteral("right.png"));
    const auto draft = dir.filePath(QStringLiteral("draft.png"));
    const QImage original = solid({8, 8}, qRgba(3, 5, 7, 255));
    QVERIFY(original.save(left));
    QVERIFY(original.save(right));
    QVERIFY(solid({8, 8}, qRgba(9, 5, 7, 255)).save(draft));
    PictureCompareSession session(left, right);
    QVERIFY(session.open());
    std::unique_ptr<QWidget> view(session.createWidget());
    auto *edit = view->findChild<QLineEdit *>(QStringLiteral("pictureLeftPath"));
    auto *rightEdit = view->findChild<QLineEdit *>(QStringLiteral("pictureRightPath"));
    auto *open = view->findChild<QPushButton *>(QStringLiteral("pictureOpen"));
    QVERIFY(edit && rightEdit && open);
    edit->setText(draft);
    QVERIFY(session.reload());
    QCOMPARE(session.leftPath(), left);
    QCOMPARE(edit->text(), draft);
    QCOMPARE(session.comparison().differentPixels, qint64(0));

    const auto missing = dir.filePath(QStringLiteral("missing.png"));
    rightEdit->setText(missing);
    open->click();
    QCOMPARE(session.leftPath(), left);
    QCOMPARE(session.rightPath(), right);
    QCOMPARE(edit->text(), draft);
    QCOMPARE(rightEdit->text(), missing);

    rightEdit->setText(dir.filePath(QStringLiteral("./right.png")));
    open->click();
    QCOMPARE(session.leftPath(), draft);
    QCOMPARE(edit->text(), draft);
    QCOMPARE(rightEdit->text(), right);
    QCOMPARE(session.comparison().differentPixels, qint64(64));

    edit->setText(left);
    QVERIFY(session.setPaths(draft, draft));
    QCOMPARE(edit->text(), left);
    QCOMPARE(rightEdit->text(), draft);
}

void SpecialPictureTests::viewOpenError()
{
    PictureCompareSession session;
    QVERIFY(session.open());
    std::unique_ptr<QWidget> view(session.createWidget());
    auto *left = view->findChild<QLineEdit *>(QStringLiteral("pictureLeftPath"));
    auto *button = view->findChild<QPushButton *>(QStringLiteral("pictureOpen"));
    auto *status = view->findChild<QLabel *>(QStringLiteral("pictureStatus"));
    QVERIFY(left && button && status);
    left->setText(QStringLiteral("/missing/image.png"));
    button->click();
    QVERIFY(status->text().startsWith(QStringLiteral("Error:")));
    QVERIFY(session.leftDocument().image.isNull());
}

QTEST_MAIN(SpecialPictureTests)
#include "tst_specialpicture.moc"
