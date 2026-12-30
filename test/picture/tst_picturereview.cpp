#include <QtTest>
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
