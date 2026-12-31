#include <QtTest>
#include "../reviewcapture.h"
#include <QDoubleSpinBox>
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QInputDialog>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSlider>
#include <QSpinBox>
#include <QTableWidget>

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

QByteArray bytes(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

void invoke(QWidget *view, const QString &name, int data = -1)
{
    for (auto *a : view->findChildren<QAction *>(name)) {
        if (data < 0 || a->data().toInt() == data) {
            a->trigger();
            return;
        }
    }
    QFAIL(qPrintable(name));
}
}

class PictureReview : public QObject {
    Q_OBJECT
    QTemporaryDir dir;
    QString a, b;
private slots:
    void initTestCase()
    {
        QVERIFY(dir.isValid());
        a = dir.filePath("left & original.png");
        b = dir.filePath("right.png");
        auto left = solid({80, 64}, qRgb(10, 20, 30)), right = left;
        left.setText("Author", "Alpha");
        right.setText("Author", "Beta");
        right.setPixel(2, 1, qRgb(90, 20, 30));
        right.setPixel(6, 4, qRgb(15, 20, 30));
        right.setPixel(7, 4, qRgb(20, 20, 30));
        QVERIFY(left.save(a));
        QVERIFY(right.save(b));
    }

    void offsetsAndBounds()
    {
        const auto left = solid({3, 2}, qRgb(50, 50, 50));
        Picture::Result result;
        Picture::CompareOptions o;
        o.offset = {-1, 1};
        QVERIFY(Picture::compare(left, left, &result, nullptr, o));
        QCOMPARE(result.canvasSize, QSize(4, 3));
        QCOMPARE(result.leftOrigin, QPoint(1, 0));
        QCOMPARE(result.rightOrigin, QPoint(0, 1));
        QCOMPARE(result.leftOnlyPixels, qint64(4));
        QCOMPARE(result.rightOnlyPixels, qint64(4));
        QCOMPARE(result.totalPixels, qint64(10));
        QCOMPARE(result.differenceImage.pixel(0, 0), QRgb(0));
        o.overlapOnly = true;
        QVERIFY(Picture::compare(left, left, &result, nullptr, o));
        QCOMPARE(result.totalPixels, qint64(2));
        QCOMPARE(result.differentPixels, qint64(0));
        QCOMPARE(result.excludedPixels, qint64(8));
        const auto previous = result.differenceImage.cacheKey();
        o.offset = {32768, 0};
        QVERIFY(!Picture::compare(left, left, &result, nullptr, o));
        QCOMPARE(result.differenceImage.cacheKey(), previous);
    }

    void rotationMirrorAndScale()
    {
        auto right = solid({2, 1}, qRgb(255, 0, 0));
        right.setPixel(1, 0, qRgb(0, 0, 255));
        auto left = solid({4, 4}, qRgb(0, 0, 255));
        for (int y : {2, 3}) for (int x = 0; x < 4; ++x) left.setPixel(x, y, qRgb(255, 0, 0));
        Picture::Result r;
        Picture::CompareOptions o;
        o.quarterTurns = 1;
        o.mirrorY = true;
        o.matchSize = true;
        QVERIFY(Picture::compare(left, right, &r, nullptr, o));
        QCOMPARE(r.alignedRight.size(), left.size());
        QCOMPARE(r.differentPixels, qint64(0));
        QCOMPARE(right.size(), QSize(2, 1));
        QCOMPARE(right.pixel(0, 0), qRgb(255, 0, 0));
    }

    void scopeAndMask()
    {
        auto left = solid({4, 1}, qRgb(1, 10, 8)), right = solid({4, 1}, qRgb(3, 2, 1));
        left.setPixel(0, 0, qRgba(1, 1, 1, 0));
        right.setPixel(0, 0, qRgba(2, 2, 2, 0));
        right.setPixel(1, 0, qRgba(10, 5, 1, 34));
        Picture::Result r;
        Picture::CompareOptions o;
        o.ignoreTransparent = true;
        o.ignoreColor = QColor(10, 5, 1);
        o.area = QRect(2, 0, 1, 1);
        QVERIFY(Picture::compare(left, right, &r, nullptr, o));
        QCOMPARE(r.excludedPixels, qint64(3));
        QCOMPARE(r.differenceBounds, QRect(3, 0, 1, 1));
        o.insideOnly = true;
        QVERIFY(Picture::compare(left, right, &r, nullptr, o));
        QCOMPARE(r.differenceBounds, o.area);
        QCOMPARE(r.differencePercent(), 100.0);
        o.area = QRect(0, 0, 2, 1);
        QVERIFY(Picture::compare(left, right, &r, nullptr, o));
        QCOMPARE(r.totalPixels, qint64(0));
        QCOMPARE(r.differencePercent(), 0.0);
    }

    void metricsAndStatistics()
    {
        const auto left = solid({2, 2}, qRgb(16, 0, 0)), right = solid({2, 2}, qRgb(0, 11, 0));
        Picture::Result r;
        Picture::CompareOptions o;
        o.channelTolerance = 16;
        QVERIFY(Picture::compare(left, right, &r, nullptr, o));
        QCOMPARE(r.differentPixels, qint64(0));
        QCOMPARE(r.channelPeaks[1], 11);
        QCOMPARE(r.channelTotals[0], qint64(64));
        o.distance = Picture::Distance::Sum;
        QVERIFY(Picture::compare(left, right, &r, nullptr, o));
        QCOMPARE(r.differentPixels, qint64(4));
        o.channelTolerance = 27;
        QVERIFY(Picture::compare(left, right, &r, nullptr, o));
        QCOMPARE(r.differentPixels, qint64(0));
        o.distance = Picture::Distance::Luma;
        o.channelTolerance = 0;
        QVERIFY(Picture::compare(left, right, &r, nullptr, o));
        QCOMPARE(r.differentPixels, qint64(0));
    }

    void estimateNearbyOffsets_data()
    {
        QTest::addColumn<QPoint>("shift");
        QTest::newRow("move-right-and-up") << QPoint(6, -3);
        QTest::newRow("move-left-and-down") << QPoint(-3, 7);
        QTest::newRow("search-boundary") << QPoint(12, 12);
    }
    void estimateNearbyOffsets()
    {
        QFETCH(QPoint, shift);
        QRandomGenerator random(432);
        auto left = solid({96, 80}, qRgb(3, 4, 5));
        auto right = left;
        for (int y = 0; y < left.height(); ++y) {
            for (int x = 0; x < left.width(); ++x) {
                const QPoint p(x, y);
                const auto pixel = qRgba(x, y, random.bounded(256), random.bounded(1, 240));
                left.setPixel(p, pixel);
                if (right.valid(p + shift)) right.setPixel(p + shift, pixel);
            }
        }
        const QPoint changed(46, 40);
        right.setPixel(changed + shift, qRgb(0, 0, 0));
        for (const auto mode : {Picture::AlphaMode::Include, Picture::AlphaMode::Only, Picture::AlphaMode::Ignore}) {
            Picture::CompareOptions options;
            options.alphaMode = mode;
            options.overlapOnly = true;
            QPoint offset;
            QString reason;
            QVERIFY2(Picture::estimateOffset(left, right, options, &offset, &reason), qPrintable(reason));
            QCOMPARE(offset, -shift);
            options.offset = offset;
            Picture::Result result;
            QVERIFY(Picture::compare(left, right, &result, &reason, options));
            QCOMPARE(result.differentPixels, qint64(1));
            QCOMPARE(result.mixedChanges, qint64(1));
            QCOMPARE(result.regions.first().firstPixel, result.leftOrigin + changed);
            QCOMPARE(result.regions.first().peakPixel, result.leftOrigin + changed);
            QVERIFY(!Picture::estimateOffset(left, right, options, &offset, &reason));
            QCOMPARE(offset, -shift);
        }
    }

    void uncertainAlignmentLeavesInputUntouched()
    {
        Picture::CompareOptions options;
        auto image = solid({64, 48}, qRgb(1, 2, 3));
        QString reason;
        QPoint offset(2, 4);
        QVERIFY(!Picture::estimateOffset(image, image, options, &offset, &reason));
        QVERIFY(reason.contains("unchanged"));
        auto stripes = image, inverse = image;
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                const auto p = (x % 2 == 0 ? &stripes : &inverse);
                p->setPixel(x, y, qRgb(255, 0, 0));
            }
        }
        QVERIFY(!Picture::estimateOffset(stripes, inverse, options, &offset, &reason));
        options.area = QRect(0, 1, 3, 4);
        QVERIFY(!Picture::estimateOffset(image, inverse, options, &offset, &reason));
        QVERIFY(reason.contains("area"));
        QCOMPARE(offset, QPoint(2, 4));
    }

    void autoAlignmentUsesSnapshotsAndReportsCoordinates()
    {
        auto left = solid({95, 80}, qRgba(0, 0, 0, 0)), right = left;
        for (int y = 20; y < 55; ++y) {
            for (int x = 20; x < 65; ++x) {
                left.setPixel(x, y, qRgb(x, y, 0));
                right.setPixel(x + 3, y + 2, qRgb(x, y, 0));
            }
        }
        right.setPixel(39, 36, qRgba(36, 34, 0, 196));
        const auto original = dir.filePath("offset-a.png"), revised = dir.filePath("offset-b.png");
        QVERIFY(left.save(original));
        QVERIFY(right.save(revised));
        PictureCompareSession session(original, revised);
        QVERIFY(session.open());
        PictureCompareView view(&session);
        invoke(&view, "pictureOverlap");
        invoke(&view, "pictureTransparent");
        QVERIFY(left.save(revised));
        invoke(&view, "pictureAlignNearby");
        QCOMPARE(session.comparisonOptions().offset, QPoint(-3, -2));
        QCOMPARE(session.comparison().differentPixels, qint64(1));
        QCOMPARE(session.comparison().alphaOnlyChanges, qint64(1));
        invoke(&view, "picturePeakPixel");
        const auto probe = view.findChild<QLabel *>("pictureInspector")->text();
        QVERIFY2(probe.contains("Left (36, 34) / aligned right (39, 36)"), qPrintable(probe));
        QVERIFY(probe.contains("|ΔRGBA| (0, 0, 0, 59)"));
        if (!qEnvironmentVariableIsEmpty("LQCOMPARE_GALLERY")) {
            view.resize(1460, 835);
            view.show();
            view.findChild<QComboBox *>("pictureMode")->setCurrentIndex(3);
            view.findChild<QDoubleSpinBox *>("pictureZoom")->setValue(640);
            invoke(&view, "picturePeakPixel");
            QVERIFY(captureReview(&view, "14-picture.png"));
        }
        invoke(&view, "pictureDetails");
        QVERIFY(view.findChild<QLabel *>("pictureChannelStats")->text().contains("1 alpha only"));
        const auto path = dir.filePath("offset.json");
        QVERIFY(view.exportReport(path, PictureCompareView::Report::Json));
        const auto json = QJsonDocument::fromJson(bytes(path)).object();
        QCOMPARE(json.value("alphaOnlyChanges").toInt(), 1);
        QCOMPARE(json.value("leftOriginX").toInt(), 3);
        QCOMPARE(json.value("leftOriginY").toInt(), 2);
        const auto region = json.value("regions").toArray().first().toObject();
        QCOMPARE(region.value("peakX").toInt(), 39);
        QCOMPARE(region.value("firstY").toInt(), 36);
        QCOMPARE(bytes(original), bytes(revised));
    }

    void strongestPixelBelongsToConnectedRegion()
    {
        auto left = solid({9, 9}, qRgb(0, 0, 0)), right = left;
        for (int y = 1; y <= 7; ++y) {
            right.setPixel(1, y, qRgb(5, 0, 0));
            right.setPixel(7, y, qRgb(5, 0, 0));
        }
        for (int x = 1; x <= 7; ++x) right.setPixel(x, 7, qRgb(10, 0, 0));
        right.setPixel(7, 4, qRgb(20, 0, 0));
        right.setPixel(1, 6, qRgb(20, 0, 0));
        right.setPixel(4, 4, qRgb(255, 0, 0));
        Picture::Result r;
        QVERIFY(Picture::compare(left, right, &r));
        QCOMPARE(r.regionCount, qint64(2));
        QCOMPARE(r.regions.first().peakPixel, QPoint(7, 4));
        QCOMPARE(r.regions.first().maximumChannelDifference, 20);
        QCOMPARE(r.regions.last().peakPixel, QPoint(4, 4));
        QCOMPARE(r.rgbOnlyChanges, r.differentPixels);
    }

    void shortcutsFollowRegionOrderAndFilter()
    {
        PictureCompareSession session(a, b);
        QVERIFY(session.open());
        QScopedPointer<QWidget> view(session.createWidget());
        invoke(view.data(), "pictureOrder", 1);
        session.firstDifference();
        QCOMPARE(session.currentDifference(), 1);
        session.nextDifference();
        QCOMPARE(session.currentDifference(), 0);
        session.previousDifference();
        QCOMPARE(session.currentDifference(), 1);
        invoke(view.data(), "pictureFirstPixel");
        auto *info = view->findChild<QLabel *>("pictureInspector");
        QVERIFY(info->text().contains("Canvas (6, 4)"));
        invoke(view.data(), "picturePeakPixel");
        QVERIFY(info->text().contains("Canvas (7, 4)"));
        QTimer::singleShot(0, view.data(), [&view] {
            auto *dialog = view->findChild<QInputDialog *>();
            dialog->setIntValue(2);
            dialog->accept();
        });
        invoke(view.data(), "pictureMinimum");
        session.nextDifference();
        session.previousDifference();
        QCOMPARE(session.currentDifference(), 1);
        session.firstDifference();
        QCOMPARE(session.currentDifference(), 1);
    }

    void sessionGeometryAndSwap()
    {
        PictureCompareSession session(a, b);
        QVERIFY(session.open());
        PictureCompareView view(&session);
        invoke(&view, "pictureRotate");
        QCOMPARE(session.comparison().alignedRight.size(), QSize(64, 80));
        invoke(&view, "pictureCenter");
        QCOMPARE(session.comparisonOptions().offset, QPoint(8, -8));
        invoke(&view, "pictureFlipX");
        QVERIFY(!session.swapSides());
        invoke(&view, "pictureReset");
        auto o = session.comparisonOptions();
        o.offset = QPoint(-4, 7);
        QVERIFY(session.setComparisonOptions(o));
        const auto imageKey = session.leftDocument().image.cacheKey();
        invoke(&view, "pictureSwap");
        QCOMPARE(session.rightDocument().image.cacheKey(), imageKey);
        QCOMPARE(session.comparisonOptions().offset, QPoint(4, -7));
        QVERIFY(session.reload());
        QCOMPARE(session.comparisonOptions().offset, QPoint(4, -7));
        QVERIFY(session.setPaths(a, a));
        QCOMPARE(session.comparisonOptions().offset, QPoint());
    }

    void rulesSurviveUiChanges()
    {
        PictureCompareSession session(a, b);
        QVERIFY(session.open());
        PictureCompareView view(&session);
        invoke(&view, "pictureMetric", 1);
        invoke(&view, "pictureTransparent");
        auto *spin = view.findChild<QSpinBox *>("pictureTolerance");
        QCOMPARE(spin->maximum(), 1020);
        spin->setValue(400);
        QVERIFY(session.comparisonOptions().ignoreTransparent);
        QVERIFY(session.sessionSettings()->setValue("picture.connectivity", 8));
        QCOMPARE(session.comparisonOptions().channelTolerance, 400);
        invoke(&view, "pictureMetric", 2);
        QCOMPARE(spin->value(), 255);
        QVERIFY(session.comparisonOptions().ignoreTransparent);
    }

    void selectionAndInspection()
    {
        PictureCompareSession session(a, b);
        QVERIFY(session.open());
        PictureCompareView view(&session);
        view.resize(1100, 680);
        view.show();
        auto *canvas = view.findChild<QScrollArea *>("pictureLeftScroll")->widget();
        QTest::mousePress(canvas, Qt::LeftButton, {}, QPoint(7, 4));
        QTest::mouseRelease(canvas, Qt::LeftButton, {}, QPoint(6, 4));
        const auto *label = view.findChild<QLabel *>("pictureInspector");
        QVERIFY(label->text().contains("2 × 1"));
        QVERIFY(label->text().contains("15, 20, 30, 255"));
        invoke(&view, "pictureZoomArea");
        QCOMPARE(view.zoomFactor(), 16.0);
        invoke(&view, "pictureInside");
        QCOMPARE(session.comparison().totalPixels, qint64(2));
        QCOMPARE(session.comparison().differentPixels, qint64(2));
        invoke(&view, "pictureClearScope");
        QTest::mouseClick(canvas, Qt::LeftButton, {}, QPoint(33, 17));
        invoke(&view, "pictureKey");
        QCOMPARE(session.comparison().totalPixels, qint64(0));
        QVERIFY(session.statusText().contains("undetermined"));
        invoke(&view, "pictureClearKey");
        QCOMPARE(session.comparison().differentPixels, qint64(3));
    }

    void regionOrderingAndFilter()
    {
        PictureCompareSession session(a, b);
        QVERIFY(session.open());
        PictureCompareView view(&session);
        auto *combo = view.findChild<QComboBox *>("pictureRegions");
        QCOMPARE(combo->count(), 2);
        invoke(&view, "pictureOrder", 1);
        QCOMPARE(combo->itemData(0).toInt(), 1);
        view.findChild<QPushButton *>("pictureFirstDifference")->click();
        QCOMPARE(session.currentDifference(), 1);
        invoke(&view, "pictureOrder", 2);
        QCOMPARE(combo->itemData(0).toInt(), 0);
        QTimer::singleShot(0, &view, [&view] {
            auto *dlg = view.findChild<QInputDialog *>();
            QVERIFY(dlg);
            dlg->setIntValue(2);
            dlg->accept();
        });
        invoke(&view, "pictureMinimum");
        QCOMPARE(combo->count(), 1);
        QCOMPARE(combo->itemData(0).toInt(), 1);
        QCOMPARE(session.comparison().regionCount, qint64(2));
        QVERIFY(session.reload());
        QCOMPARE(session.currentDifference(), 1);
        QCOMPARE(combo->currentIndex(), 0);
        QTimer::singleShot(0, &view, [&view] {
            auto *dlg = view.findChild<QInputDialog *>();
            QVERIFY(dlg);
            dlg->setIntValue(3);
            dlg->accept();
        });
        invoke(&view, "pictureMinimum");
        QCOMPARE(combo->count(), 0);
        using Format = PictureCompareView::Report;
        for (auto *item : view.findChildren<QAction *>("pictureExport"))
            if (item->data().toInt() == int(Format::RegionPng)) QVERIFY(!item->isEnabled());
        QVERIFY(!view.exportReport(dir.filePath("hidden.png"), Format::RegionPng));
        QVERIFY(!QFileInfo::exists(dir.filePath("hidden.png")));
    }

    void displayAndPanning()
    {
        PictureCompareSession session(a, b);
        QVERIFY(session.open());
        PictureCompareView view(&session);
        view.resize(1060, 650);
        view.show();
        QCoreApplication::processEvents();
        auto *mode = view.findChild<QComboBox *>("pictureMode");
        auto *blend = view.findChild<QSlider *>("pictureOpacity");
        auto *left = view.findChild<QScrollArea *>("pictureLeftScroll");
        auto *right = view.findChild<QScrollArea *>("pictureRightScroll");
        QCOMPARE(mode->count(), 8);
        invoke(&view, "pictureFitWidth");
        QVERIFY(view.zoomFactor() > 1.0);
        view.setZoomFactor(16);
        invoke(&view, "pictureLinked");
        left->horizontalScrollBar()->setValue(100);
        QCOMPARE(right->horizontalScrollBar()->value(), 0);
        invoke(&view, "pictureLinked");
        QCOMPARE(right->horizontalScrollBar()->value(), 100);
        invoke(&view, "pictureGrid");
        for (int i = 1; i < mode->count(); ++i) {
            mode->setCurrentIndex(i);
            QCOMPARE(blend->isEnabled(), i == 1 || i == 6);
            QVERIFY(!view.grab().isNull());
            QCOMPARE(session.comparison().differentPixels, qint64(3));
        }
        QVERIFY(view.findChild<QTimer *>("pictureBlinkTimer")->isActive());
        mode->setCurrentIndex(0);
        QVERIFY(!view.findChild<QTimer *>("pictureBlinkTimer")->isActive());
    }

    void pixelRendering()
    {
        PictureCompareSession session(a, b);
        QVERIFY(session.open());
        PictureCompareView view(&session);
        view.resize(1060, 650);
        view.show();
        view.setZoomFactor(10);
        auto *canvas = view.findChild<QScrollArea *>("pictureCompositeScroll")->widget();
        auto *mode = view.findChild<QComboBox *>("pictureMode");
        auto *blend = view.findChild<QSlider *>("pictureOpacity");
        auto sample = [canvas] {
            const auto image = canvas->grab(QRect(25, 15, 1, 1)).toImage();
            return image.pixel(0, 0);
        };
        mode->setCurrentIndex(3);
        QVERIFY(qRed(sample()) > 160);
        mode->setCurrentIndex(4);
        QCOMPARE(qRed(sample()), qRound(std::sqrt(80.0 * 255)));
        mode->setCurrentIndex(5);
        QCOMPARE(sample(), qRgb(10 ^ 90, 0, 0));
        mode->setCurrentIndex(6);
        blend->setValue(0);
        QCOMPARE(sample(), qRgb(90, 20, 30));
        blend->setValue(100);
        QCOMPARE(sample(), qRgb(10, 20, 30));
        mode->setCurrentIndex(7);
        const auto first = sample();
        QMetaObject::invokeMethod(view.findChild<QTimer *>("pictureBlinkTimer"), "timeout");
        QVERIFY(sample() != first);
    }

    void coordinateDialogs()
    {
        PictureCompareSession session(a, b);
        QVERIFY(session.open());
        PictureCompareView view(&session);
        view.show();
        auto submit = [&view](const char *name, int x, int y) {
            invoke(&view, name);
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            const auto fields = dialog->findChildren<QSpinBox *>();
            QCOMPARE(fields.size(), 2);
            fields[0]->setValue(x);
            fields[1]->setValue(y);
            dialog->accept();
        };
        submit("pictureOffset", -2, 4);
        QCOMPARE(session.comparisonOptions().offset, QPoint(-2, 4));
        submit("pictureGoto", 0, 4);
        auto *probe = view.findChild<QLabel *>("pictureInspector");
        QVERIFY(probe->text().contains("Left RGBA (missing)"));
        QVERIFY(probe->text().contains("Right RGBA (10, 20, 30, 255)"));
        invoke(&view, "pictureExclude");
        QCOMPARE(session.comparison().excludedPixels, qint64(1));
    }

    void metadataRows()
    {
        PictureCompareSession session(a, b);
        QVERIFY(session.open());
        PictureCompareView view(&session);
        invoke(&view, "pictureDetails");
        auto *table = view.findChild<QTableWidget *>("pictureMetadata");
        QVERIFY(table);
        const auto matches = table->findItems("Alpha", Qt::MatchExactly);
        QVERIFY(matches.size() >= 2);
        auto *box = table->parentWidget()->findChild<QCheckBox *>();
        box->setChecked(true);
        QVERIFY(table->isRowHidden(1));
        const auto fields = table->findItems("Author", Qt::MatchContains);
        QCOMPARE(fields.size(), 1);
        QVERIFY(!table->isRowHidden(fields.first()->row()));
        QCOMPARE(table->item(fields.first()->row(), 2)->text(), QString("Beta"));
    }

    void filesAndExportSafety()
    {
        using Format = PictureCompareView::Report;
        PictureCompareSession session(a, b);
        PictureCompareView view(&session);
        QVERIFY(!view.exportReport(dir.filePath("empty.json"), Format::Json));
        QVERIFY(session.open());
        const auto before = bytes(a);
        QVERIFY(!view.exportReport(a, Format::DifferencePng));
        QCOMPARE(bytes(a), before);
        const auto html = dir.filePath("report.html");
        QVERIFY(view.exportReport(html, Format::Html));
        QVERIFY(bytes(html).contains("left &amp; original.png"));
        QCOMPARE(bytes(html).count("data:image/png;base64,"), 3);
        QVERIFY(!view.exportReport(html, Format::Json));
        const auto json = dir.filePath("report.json");
        QVERIFY(view.exportReport(json, Format::Json));
        const auto root = QJsonDocument::fromJson(bytes(json)).object();
        QCOMPARE(root["differentPixels"].toInt(), 3);
        QCOMPARE(root["regions"].toArray().size(), 2);
        QCOMPARE(root["regions"].toArray().at(1).toObject()["pixels"].toInt(), 2);
        const auto png = dir.filePath("diff.png");
        QVERIFY(view.exportReport(png, Format::DifferencePng));
        QCOMPARE(QImage(png).pixel(2, 1), qRgb(80, 0, 0));
        const auto crop = dir.filePath("region.png");
        session.selectDifference(1);
        QVERIFY(view.exportReport(crop, Format::RegionPng));
        QCOMPARE(QImage(crop).size(), QSize(2, 1));
        QVERIFY(session.setPaths(a, a));
        QVERIFY(!view.exportReport(dir.filePath("missing.png"), Format::RegionPng));
        QVERIFY(!QFileInfo::exists(dir.filePath("missing.png")));
    }
};

QTEST_MAIN(PictureReview)
#include "tst_picturereview.moc"
