#include "picturecompareview.h"
#include "picturecomparesession.h"

#include <QActionGroup>
#include <QApplication>
#include <QBuffer>
#include <QClipboard>
#include <QFile>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QInputDialog>
#include <QMenu>
#include <QTableWidget>
#include <QTimer>
#include <QToolButton>
#include <algorithm>
#include <QComboBox>
#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <cmath>
#include <functional>

namespace LqCompare {
namespace {
enum Mode { Paired, Overlay, Difference, Highlight, HeatMap, Xor, Wipe, Blink };

QImage visualization(const QImage &left, const Picture::Result &result, int mode)
{
    if (mode != Highlight && mode != HeatMap && mode != Xor) return {};
    QImage output(result.canvasSize, QImage::Format_ARGB32);
    if (output.isNull()) return {};
    const auto &right = result.alignedRight;
    for (int y = 0; y < output.height(); ++y) {
        auto *out = reinterpret_cast<QRgb *>(output.scanLine(y));
        const auto *delta = reinterpret_cast<const QRgb *>(result.differenceImage.constScanLine(y));
        for (int x = 0; x < output.width(); ++x) {
            const auto d = delta[x];
            const int v = qMax(qMax(qRed(d), qGreen(d)), qBlue(d));
            if (mode == Highlight) out[x] = v ? qRgba(255, 0, 80, 190) : 0;
            else if (mode == HeatMap) {
                // 小色差也需要可见，不改变判定和原始差值图。
                const int heat = qRound(255 * std::sqrt(v / 255.0));
                out[x] = !v ? d : qRgb(heat, heat / 2, 255 - heat);
            } else {
                const QPoint a = QPoint(x, y) - result.leftOrigin, b = QPoint(x, y) - result.rightOrigin;
                out[x] = left.valid(a) && right.valid(b)
                    ? (left.pixel(a) ^ right.pixel(b)) | 0xff000000U : d;
            }
        }
    }
    return output;
}
}

// Paint directly from shared original images. Zooming never creates an enormous
// scaled QImage/QPixmap, and checkerboard painting is limited to the dirty area.
class PictureCanvas : public QWidget {
public:
    PictureCanvas(PictureCompareSession *session, int side, QWidget *parent = nullptr)
        : QWidget(parent), m_session(session), m_side(side)
    {
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
    }
    void setZoom(double zoom)
    {
        m_zoom = zoom;
        const QSize size = m_session ? m_session->comparison().canvasSize : QSize();
        resize(qMax(1, int(std::ceil(size.width() * zoom))), qMax(1, int(std::ceil(size.height() * zoom))));
        update();
    }
    bool setMode(int mode)
    {
        m_mode = mode;
        m_visual = visualization(m_session->leftDocument().image, m_session->comparison(), mode);
        update();
        return !m_visual.isNull() || mode == Paired || mode == Overlay || mode == Difference
            || mode == Blink || mode == Wipe || m_session->comparison().canvasSize.isEmpty();
    }
    void setGrid(bool enabled) { m_grid = enabled; update(); }
    void setBackground(QColor color) { m_background = color; update(); }
    void toggleFrame() { m_rightFrame = !m_rightFrame; update(); }
    void setSelection(const QRect &area) { m_selection = area; update(); }
    void setOpacity(double opacity) { m_opacity = opacity; update(); }
    void setShowRegions(bool show) { m_showRegions = show; update(); }
    std::function<void(double, QPointF)> zoomRequested;
    std::function<void(QPoint)> panRequested;
    std::function<void(QPoint)> inspected;
    std::function<void(QRect)> selected;
protected:
    void paintEvent(QPaintEvent *event) override
    {
        QPainter painter(this);
        const QRect visible = event->rect();
        constexpr int tile = 12;
        if (m_background.isValid()) painter.fillRect(visible, m_background);
        else for (int y = visible.top() / tile * tile; y <= visible.bottom(); y += tile)
            for (int x = visible.left() / tile * tile; x <= visible.right(); x += tile)
                painter.fillRect(QRect(x, y, tile, tile), ((x / tile + y / tile) & 1) ? QColor(207, 211, 215) : QColor(245, 245, 245));
        if (!m_session) return;
        const QImage &left = m_session->leftDocument().image;
        const auto &result = m_session->comparison();
        const QImage &right = result.alignedRight;
        if (left.isNull() || right.isNull()) return;
        painter.scale(m_zoom, m_zoom);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, m_zoom < 1.0);
        auto drawLeft = [&] { painter.drawImage(result.leftOrigin, left); };
        auto drawRight = [&] { painter.drawImage(result.rightOrigin, right); };
        if (m_side == 0) drawLeft();
        else if (m_side == 1) drawRight();
        else if (m_mode == Difference) painter.drawImage(QPoint(), result.differenceImage);
        else if (m_mode == Blink) { if (m_rightFrame) drawRight(); else drawLeft(); }
        else if (m_mode == Wipe) {
            const qreal x = result.canvasSize.width() * m_opacity;
            painter.save();
            painter.setClipRect(QRectF(0, 0, x, result.canvasSize.height()));
            drawLeft();
            painter.setClipRect(QRectF(x, 0, result.canvasSize.width() - x, result.canvasSize.height()));
            drawRight();
            painter.restore();
            painter.setPen(QPen(QColor(255, 88, 24), 0));
            painter.drawLine(QPointF(x, 0), QPointF(x, result.canvasSize.height()));
        } else if (!m_visual.isNull()) {
            if (m_mode == Highlight) drawLeft();
            painter.drawImage(QPoint(), m_visual);
        }
        else {
            drawLeft();
            painter.setOpacity(m_opacity);
            drawRight();
            painter.setOpacity(1.0);
        }
        if (m_grid && m_zoom >= 6.0) {
            painter.setPen(QPen(QColor(128, 128, 128, 140), 0));
            const auto &pixels = visible;
            for (int x = int(pixels.left() / m_zoom); x <= pixels.right() / m_zoom; ++x)
                painter.drawLine(x, 0, x, result.canvasSize.height());
            for (int y = int(pixels.top() / m_zoom); y <= pixels.bottom() / m_zoom; ++y)
                painter.drawLine(0, y, result.canvasSize.width(), y);
        }
        // The solid edge distinguishes an actually transparent pixel inside the
        // image from a missing pixel outside its extent on the same checkerboard.
        QPen leftPen(QColor(225, 135, 0)); leftPen.setCosmetic(true);
        QPen rightPen(QColor(0, 130, 195)); rightPen.setCosmetic(true);
        rightPen.setStyle(Qt::DashLine);
        painter.setBrush(Qt::NoBrush);
        if (m_side != 1) { painter.setPen(leftPen); painter.drawRect(QRectF(result.leftOrigin, left.size())); }
        if (m_side != 0) { painter.setPen(rightPen); painter.drawRect(QRectF(result.rightOrigin, right.size())); }
        const auto area = m_session->comparisonOptions().area;
        if (area.isValid()) {
            painter.setPen(QPen(QColor(230, 90, 210), 0, Qt::DashLine));
            painter.drawRect(QRectF(area));
        }
        if (m_showRegions) {
            const auto &regions = m_session->comparison().regions;
            const int selected = m_session->currentDifference();
            const QRectF visiblePixels(visible.x() / m_zoom, visible.y() / m_zoom,
                                       visible.width() / m_zoom, visible.height() / m_zoom);
            QPen pen(QColor(80, 235, 130)); pen.setCosmetic(true); pen.setStyle(Qt::DashLine);
            painter.setPen(pen);
            for (int i = 0; i < regions.size(); ++i)
                if (i != selected && visiblePixels.intersects(regions[i].bounds))
                    painter.drawRect(QRectF(regions[i].bounds));
            if (selected >= 0 && selected < regions.size()) {
                // A black under-stroke keeps the selected box legible on white.
                pen.setColor(Qt::black); pen.setWidth(4); pen.setStyle(Qt::SolidLine);
                painter.setPen(pen); painter.drawRect(QRectF(regions[selected].bounds));
                pen.setColor(QColor(255, 240, 60)); pen.setWidth(2);
                painter.setPen(pen); painter.drawRect(QRectF(regions[selected].bounds));
            }
        }
        if (m_selection.isValid()) {
            painter.setPen(QPen(Qt::black, 0));
            painter.drawRect(QRectF(m_selection));
            painter.setPen(QPen(Qt::white, 0, Qt::DashLine));
            painter.drawRect(QRectF(m_selection));
        }
    }
    void wheelEvent(QWheelEvent *event) override
    {
        const int vertical = event->angleDelta().y();
        if ((event->modifiers() & Qt::ControlModifier) && vertical != 0) {
            // 横向滚动和触控板滚动结束事件没有垂直角度，不能触发缩小。
            if (zoomRequested) zoomRequested(m_zoom * std::pow(1.25, vertical / 120.0), event->position());
            event->accept();
        } else event->ignore();
    }
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::MiddleButton) {
            m_dragging = true;
            m_lastGlobal = event->globalPos();
            setCursor(Qt::ClosedHandCursor);
            event->accept();
        } else if (event->button() == Qt::LeftButton && m_session && !m_session->comparison().canvasSize.isEmpty()) {
            m_start = canvasPixel(event->pos());
            m_selecting = true;
            inspected(m_start);
            selected(QRect(m_start, m_start));
            event->accept();
        } else QWidget::mousePressEvent(event);
    }
    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (!m_dragging) {
            if (m_session && !m_session->comparison().canvasSize.isEmpty()) {
                const QPoint point = canvasPixel(event->pos());
                if (m_selecting) selected(selectionTo(point));
                inspected(point);
            }
            return;
        }
        const QPoint delta = event->globalPos() - m_lastGlobal;
        m_lastGlobal = event->globalPos();
        if (panRequested) panRequested(delta);
        event->accept();
    }
    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::MiddleButton) {
            m_dragging = false;
            unsetCursor();
            event->accept();
        } else if (event->button() == Qt::LeftButton && m_selecting) {
            m_selecting = false;
            if (m_session && !m_session->comparison().canvasSize.isEmpty())
                selected(selectionTo(canvasPixel(event->pos())));
            event->accept();
        } else QWidget::mouseReleaseEvent(event);
    }
private:
    QRect selectionTo(QPoint point) const
    {
        return QRect(QPoint(qMin(point.x(), m_start.x()), qMin(point.y(), m_start.y())),
                     QPoint(qMax(point.x(), m_start.x()), qMax(point.y(), m_start.y())));
    }
    QPoint canvasPixel(QPoint pos) const
    {
        const auto size = m_session->comparison().canvasSize;
        return QPoint(qBound(0, int(pos.x() / m_zoom), size.width() - 1),
                      qBound(0, int(pos.y() / m_zoom), size.height() - 1));
    }
    QImage m_visual;
    QColor m_background;
    bool m_grid = false;
    bool m_rightFrame = false;
    bool m_selecting = false;
    QPoint m_start;
    QRect m_selection;
    QPointer<PictureCompareSession> m_session;
    int m_side;
    int m_mode = 1;
    double m_zoom = 1.0;
    double m_opacity = 0.5;
    bool m_dragging = false;
    bool m_showRegions = true;
    QPoint m_lastGlobal;
};

namespace {
QString metadata(const Picture::Document &document)
{
    if (document.image.isNull()) return QObject::tr("No image loaded");
    return QObject::tr("%1 × %2 px • %3 • %4-bit decoded source • Alpha: %5 • DPI: %6 × %7 • %8")
        .arg(document.originalSize.width()).arg(document.originalSize.height())
        .arg(QString::fromLatin1(document.format)).arg(document.sourceDepth)
        .arg(document.hasAlpha ? QObject::tr("yes") : QObject::tr("no"))
        .arg(document.horizontalDpi, 0, 'f', 1).arg(document.verticalDpi, 0, 'f', 1)
        .arg(document.colorSpace);
}

QScrollArea *makeScroll(PictureCanvas *canvas, QWidget *parent)
{
    auto *scroll = new QScrollArea(parent);
    scroll->setWidget(canvas);
    scroll->setWidgetResizable(false);
    scroll->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    scroll->setBackgroundRole(QPalette::Dark);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    return scroll;
}
}

PictureCompareView::PictureCompareView(PictureCompareSession *session, QWidget *parent)
    : QWidget(parent), m_session(session)
{
    setObjectName(QStringLiteral("pictureCompareView"));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    auto *paths = new QHBoxLayout;
    m_leftPath = new QLineEdit(this); m_leftPath->setObjectName(QStringLiteral("pictureLeftPath"));
    m_rightPath = new QLineEdit(this); m_rightPath->setObjectName(QStringLiteral("pictureRightPath"));
    m_leftPath->setPlaceholderText(tr("Choose left image"));
    m_rightPath->setPlaceholderText(tr("Choose right image"));
    auto *leftBrowse = new QPushButton(tr("Left…"), this);
    auto *rightBrowse = new QPushButton(tr("Right…"), this);
    auto *open = new QPushButton(tr("Compare"), this); open->setObjectName(QStringLiteral("pictureOpen"));
    paths->addWidget(leftBrowse); paths->addWidget(m_leftPath, 1);
    paths->addWidget(rightBrowse); paths->addWidget(m_rightPath, 1); paths->addWidget(open);
    m_tools = new QToolButton(this);
    m_tools->setText(tr("Picture tools"));
    m_tools->setPopupMode(QToolButton::InstantPopup);
    paths->addWidget(m_tools);
    layout->addLayout(paths);
    auto browse = [this](QLineEdit *field) {
        const QString path = QFileDialog::getOpenFileName(this, tr("Choose image"), field->text(), tr("Images (*);;All files (*)"));
        if (!path.isEmpty()) field->setText(path);
    };
    connect(leftBrowse, &QPushButton::clicked, this, [=] { browse(m_leftPath); });
    connect(rightBrowse, &QPushButton::clicked, this, [=] { browse(m_rightPath); });
    connect(open, &QPushButton::clicked, this, &PictureCompareView::openPaths);
    connect(m_leftPath, &QLineEdit::returnPressed, this, &PictureCompareView::openPaths);
    connect(m_rightPath, &QLineEdit::returnPressed, this, &PictureCompareView::openPaths);

    auto *controls = new QHBoxLayout;
    m_mode = new QComboBox(this); m_mode->setObjectName(QStringLiteral("pictureMode"));
    m_mode->addItems({tr("Side by side"), tr("Overlay"), tr("Difference image")});
    m_mode->addItems({tr("Highlight"), tr("Heat map"), tr("RGB XOR"), tr("Wipe"), tr("Blink")});
    controls->addWidget(m_mode);
    m_zoom = new QDoubleSpinBox(this); m_zoom->setObjectName(QStringLiteral("pictureZoom"));
    m_zoom->setRange(1, 1600); m_zoom->setDecimals(1); m_zoom->setSuffix(QStringLiteral("%")); m_zoom->setValue(100);
    controls->addWidget(m_zoom);
    auto *actual = new QPushButton(tr("1:1"), this);
    auto *fit = new QPushButton(tr("Fit"), this);
    controls->addWidget(actual); controls->addWidget(fit);
    controls->addWidget(new QLabel(tr("Blend / divider"), this));
    m_opacity = new QSlider(Qt::Horizontal, this); m_opacity->setObjectName(QStringLiteral("pictureOpacity"));
    m_opacity->setRange(0, 100); m_opacity->setValue(50); m_opacity->setMaximumWidth(110); m_opacity->setEnabled(false);
    controls->addWidget(m_opacity);
    controls->addWidget(new QLabel(tr("Tolerance"), this));
    m_tolerance = new QSpinBox(this); m_tolerance->setObjectName(QStringLiteral("pictureTolerance"));
    m_tolerance->setRange(0, 255);
    m_tolerance->setToolTip(tr("A pixel differs when any selected 8-bit channel difference exceeds this value. Missing pixels always differ."));
    controls->addWidget(m_tolerance);
    m_alpha = new QComboBox(this); m_alpha->setObjectName(QStringLiteral("pictureAlpha"));
    m_alpha->addItems({tr("Include alpha"), tr("Ignore alpha"), tr("Alpha only")});
    controls->addWidget(m_alpha); controls->addStretch();
    layout->addLayout(controls);

    auto *navigation = new QHBoxLayout;
    m_firstRegion = new QPushButton(tr("First"), this);
    m_previousRegion = new QPushButton(tr("Previous"), this);
    m_nextRegion = new QPushButton(tr("Next"), this);
    m_lastRegion = new QPushButton(tr("Last"), this);
    m_firstRegion->setObjectName(QStringLiteral("pictureFirstDifference"));
    m_previousRegion->setObjectName(QStringLiteral("picturePreviousDifference"));
    m_nextRegion->setObjectName(QStringLiteral("pictureNextDifference"));
    m_lastRegion->setObjectName(QStringLiteral("pictureLastDifference"));
    for (auto *button : {m_firstRegion, m_previousRegion, m_nextRegion, m_lastRegion}) navigation->addWidget(button);
    m_regions = new QComboBox(this); m_regions->setObjectName(QStringLiteral("pictureRegions"));
    m_regions->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_regions->setMinimumContentsLength(25); m_regions->setMaxVisibleItems(15);
    m_regions->setToolTip(tr("Original region IDs and zero-based canvas coordinates. Change order and minimum size in Picture tools."));
    navigation->addWidget(m_regions, 1);
    m_connectivity = new QComboBox(this); m_connectivity->setObjectName(QStringLiteral("pictureConnectivity"));
    m_connectivity->addItems({tr("4-neighbor"), tr("8-neighbor")});
    m_connectivity->setToolTip(tr("4-neighbor joins shared edges. 8-neighbor also joins pixels touching at a corner."));
    navigation->addWidget(m_connectivity);
    m_regionBoxes = new QCheckBox(tr("Region boxes"), this);
    m_regionBoxes->setObjectName(QStringLiteral("pictureRegionBoxes")); m_regionBoxes->setChecked(true);
    navigation->addWidget(m_regionBoxes);
    layout->addLayout(navigation);

    auto *info = new QHBoxLayout;
    m_leftInfo = new QLabel(this); m_leftInfo->setObjectName(QStringLiteral("pictureLeftInfo"));
    m_rightInfo = new QLabel(this); m_rightInfo->setObjectName(QStringLiteral("pictureRightInfo"));
    for (QLabel *label : {m_leftInfo, m_rightInfo}) { label->setWordWrap(true); label->setTextInteractionFlags(Qt::TextSelectableByMouse); }
    info->addWidget(m_leftInfo, 1); info->addWidget(m_rightInfo, 1); layout->addLayout(info);
    m_stack = new QStackedWidget(this);
    auto *splitter = new QSplitter(Qt::Horizontal, m_stack);
    m_leftCanvas = new PictureCanvas(session, 0);
    m_rightCanvas = new PictureCanvas(session, 1);
    m_compositeCanvas = new PictureCanvas(session, 2);
    m_leftScroll = makeScroll(m_leftCanvas, splitter);
    m_rightScroll = makeScroll(m_rightCanvas, splitter);
    m_compositeScroll = makeScroll(m_compositeCanvas, m_stack);
    m_leftScroll->setObjectName(QStringLiteral("pictureLeftScroll"));
    m_rightScroll->setObjectName(QStringLiteral("pictureRightScroll"));
    m_compositeScroll->setObjectName(QStringLiteral("pictureCompositeScroll"));
    splitter->addWidget(m_leftScroll); splitter->addWidget(m_rightScroll);
    splitter->setChildrenCollapsible(false);
    m_stack->addWidget(splitter); m_stack->addWidget(m_compositeScroll);
    layout->addWidget(m_stack, 1);
    m_legend = new QLabel(this); m_legend->setWordWrap(true); layout->addWidget(m_legend);
    m_inspector = new QLabel(this);
    m_inspector->setObjectName("pictureInspector");
    m_inspector->setWordWrap(true);
    m_inspector->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(m_inspector);
    m_status = new QLabel(this); m_status->setObjectName(QStringLiteral("pictureStatus"));
    for (auto *label : {m_status, m_inspector, m_leftInfo, m_rightInfo}) label->setTextFormat(Qt::PlainText);
    m_status->setWordWrap(true); m_status->setTextInteractionFlags(Qt::TextSelectableByMouse); layout->addWidget(m_status);

    for (auto *scroll : {m_leftScroll, m_rightScroll, m_compositeScroll}) {
        connect(scroll->horizontalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
            if (m_syncing || !m_linked) return;
            m_syncing = true;
            for (auto *s : {m_leftScroll, m_rightScroll, m_compositeScroll}) s->horizontalScrollBar()->setValue(value);
            m_syncing = false;
        });
        connect(scroll->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
            if (m_syncing || !m_linked) return;
            m_syncing = true;
            for (auto *s : {m_leftScroll, m_rightScroll, m_compositeScroll}) s->verticalScrollBar()->setValue(value);
            m_syncing = false;
        });
    }
    const QList<PictureCanvas *> canvases{m_leftCanvas, m_rightCanvas, m_compositeCanvas};
    const QList<QScrollArea *> scrolls{m_leftScroll, m_rightScroll, m_compositeScroll};
    for (int i = 0; i < canvases.size(); ++i) {
        canvases[i]->inspected = [this](QPoint point) { inspect(point); };
        canvases[i]->selected = [this](QRect rect) { setSelection(rect); };
        canvases[i]->zoomRequested = [this, scroll = scrolls[i]](double zoom, QPointF point) {
            zoomAt(scroll, zoom, point);
        };
        canvases[i]->panRequested = [scroll = scrolls[i]](QPoint delta) {
            scroll->horizontalScrollBar()->setValue(scroll->horizontalScrollBar()->value() - delta.x());
            scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->value() - delta.y());
        };
    }
    m_blink = new QTimer(this);
    m_blink->setObjectName("pictureBlinkTimer");
    m_blink->setInterval(650);
    connect(m_blink, &QTimer::timeout, this, [this] {
        if (m_compositeCanvas->isVisible()) m_compositeCanvas->toggleFrame();
    });
    buildTools(m_tools);
    connect(m_mode, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int mode) {
        QScrollArea *before = m_stack->currentIndex() == 0 ? m_leftScroll : m_compositeScroll;
        const QPoint position(before->horizontalScrollBar()->value(), before->verticalScrollBar()->value());
        m_syncing = true;
        m_stack->setCurrentIndex(mode == 0 ? 0 : 1);
        updateMode();
        for (auto *s : {m_leftScroll, m_rightScroll, m_compositeScroll}) {
            if (!m_linked) break;
            s->horizontalScrollBar()->setValue(position.x());
            s->verticalScrollBar()->setValue(position.y());
        }
        m_syncing = false;
    });
    connect(m_zoom, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double percent) { setZoomFactor(percent / 100.0); });
    connect(actual, &QPushButton::clicked, this, [this] { setZoomFactor(1.0); });
    connect(fit, &QPushButton::clicked, this, &PictureCompareView::fitToWindow);
    connect(m_opacity, &QSlider::valueChanged, this, [this](int value) { m_compositeCanvas->setOpacity(value / 100.0); });
    connect(m_tolerance, QOverload<int>::of(&QSpinBox::valueChanged), this, &PictureCompareView::updateOptions);
    connect(m_alpha, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &PictureCompareView::updateOptions);
    connect(m_connectivity, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &PictureCompareView::updateOptions);
    auto select = [this](int row) {
        if (m_session) m_session->selectDifference(m_visibleRegions.value(row, -1));
    };
    connect(m_regions, QOverload<int>::of(&QComboBox::activated), this, select);
    connect(m_firstRegion, &QPushButton::clicked, this, [select] { select(0); });
    connect(m_previousRegion, &QPushButton::clicked, this, [this, select] { select(m_regions->currentIndex() - 1); });
    connect(m_nextRegion, &QPushButton::clicked, this, [this, select] { select(m_regions->currentIndex() + 1); });
    connect(m_lastRegion, &QPushButton::clicked, this, [this, select] { select(m_visibleRegions.size() - 1); });
    connect(m_regionBoxes, &QCheckBox::toggled, this, [this](bool show) {
        for (auto *canvas : {m_leftCanvas, m_rightCanvas, m_compositeCanvas}) canvas->setShowRegions(show);
    });
    connect(session, &PictureCompareSession::comparisonChanged, this, &PictureCompareView::refresh);
    connect(session, &PictureCompareSession::currentDifferenceChanged, this, &PictureCompareView::focusDifference);
    connect(session, &PictureCompareSession::pathsChanged, this, [this] { syncAppliedPaths(); });
    connect(session, &CompareSession::statusTextChanged, m_status, &QLabel::setText);
    connect(session, &CompareSession::errorReported, this, [this](const SessionError &error) { m_status->setText(tr("Error: %1").arg(error.message)); });
    connect(session, &QObject::destroyed, this, [this] { m_blink->stop(); setEnabled(false); });
    syncAppliedPaths(true);
    refresh();
}

double PictureCompareView::zoomFactor() const { return m_zoom->value() / 100.0; }

void PictureCompareView::setZoomFactor(double zoom)
{
    const QSignalBlocker blocker(m_zoom);
    m_zoom->setValue(qBound(0.01, zoom, 16.0) * 100.0);
    m_syncing = true;
    for (auto *canvas : {m_leftCanvas, m_rightCanvas, m_compositeCanvas}) canvas->setZoom(zoomFactor());
    m_syncing = false;
    if (!m_linked) return;
    const auto *source = m_stack->currentIndex() == 0 ? m_leftScroll : m_compositeScroll;
    const int x = source->horizontalScrollBar()->value(), y = source->verticalScrollBar()->value();
    for (auto *scroll : {m_leftScroll, m_rightScroll, m_compositeScroll}) {
        scroll->horizontalScrollBar()->setValue(x); scroll->verticalScrollBar()->setValue(y);
    }
}

void PictureCompareView::zoomAt(QScrollArea *source, double zoom, const QPointF &canvasPoint)
{
    const double previousZoom = zoomFactor();
    // The wheel event is relative to the scrolled canvas, not the viewport.
    // Capture both the original image position and its viewport position before
    // resizing any canvas or changing the scrollbar ranges.
    const QPointF imageAnchor = canvasPoint / previousZoom;
    const QPointF viewportAnchor = canvasPoint + QPointF(source->widget()->mapTo(source->viewport(), QPoint()));

    const QSignalBlocker blocker(m_zoom);
    m_zoom->setValue(qBound(0.01, zoom, 16.0) * 100.0);
    const double appliedZoom = zoomFactor();
    if (appliedZoom == previousZoom) return; // rounded or clamped to the existing zoom

    const QScopedValueRollback<bool> syncing(m_syncing, true);
    for (auto *canvas : {m_leftCanvas, m_rightCanvas, m_compositeCanvas}) canvas->setZoom(appliedZoom);

    // Use the actual new canvas origin, including any clamping performed by
    // QScrollArea on resize. Adjust the source first, then link the other views
    // to its legal offsets without letting their smaller ranges move the source.
    const QPointF newAnchor = imageAnchor * appliedZoom
        + QPointF(source->widget()->mapTo(source->viewport(), QPoint()));
    const QPointF movement = newAnchor - viewportAnchor;
    auto *horizontal = source->horizontalScrollBar();
    auto *vertical = source->verticalScrollBar();
    const double horizontalMovement = source->layoutDirection() == Qt::RightToLeft
        ? -movement.x() : movement.x();
    horizontal->setValue(horizontal->value() + qRound(horizontalMovement));
    vertical->setValue(vertical->value() + qRound(movement.y()));
    if (!m_linked) return;
    const int x = horizontal->value(), y = vertical->value();
    for (auto *scroll : {m_leftScroll, m_rightScroll, m_compositeScroll}) {
        if (scroll == source) continue;
        scroll->horizontalScrollBar()->setValue(x);
        scroll->verticalScrollBar()->setValue(y);
    }
}

void PictureCompareView::fitToWindow()
{
    if (!m_session || m_session->comparison().canvasSize.isEmpty()) return;
    const QSize size = m_session->comparison().canvasSize;
    const bool paired = m_stack->currentIndex() == 0;
    // 分隔条可让左右窗格宽度不同；缩放必须放得下两侧，且无需给将隐藏的滚动条预留空间。
    const QSize available = paired
        ? m_leftScroll->maximumViewportSize().boundedTo(m_rightScroll->maximumViewportSize())
        : m_compositeScroll->maximumViewportSize();
    const double fit = qMin(double(available.width()) / size.width(), double(available.height()) / size.height());
    setZoomFactor(std::floor(fit * 1000.0) / 1000.0);
}

void PictureCompareView::refresh()
{
    if (!m_session) return;
    m_leftInfo->setText(tr("Left: %1").arg(metadata(m_session->leftDocument())));
    m_rightInfo->setText(tr("Right: %1").arg(metadata(m_session->rightDocument())));
    const QSignalBlocker toleranceBlocker(m_tolerance), alphaBlocker(m_alpha), connectivityBlocker(m_connectivity);
    const bool sum = m_session->comparisonOptions().distance == Picture::Distance::Sum;
    m_tolerance->setMaximum(sum ? 1020 : 255);
    m_tolerance->setToolTip(tr("A paired pixel differs when its selected distance exceeds this value."));
    m_tolerance->setValue(m_session->comparisonOptions().channelTolerance);
    m_alpha->setCurrentIndex(static_cast<int>(m_session->comparisonOptions().alphaMode));
    m_connectivity->setCurrentIndex(m_session->comparisonOptions().connectivity == Picture::Connectivity::Eight ? 1 : 0);
    rebuildRegions();
    m_tools->setEnabled(!m_session->comparison().canvasSize.isEmpty());
    m_status->setText(m_session->statusText());
    setSelection({});
    updateMode();
    setZoomFactor(zoomFactor());
}

void PictureCompareView::rebuildRegions()
{
    const QSignalBlocker regionBlocker(m_regions);
    m_regions->clear();
    m_visibleRegions.clear();
    const auto &regions = m_session->comparison().regions;
    for (int i = 0; i < regions.size(); ++i)
        if (regions[i].pixelCount >= m_minimumPixels) m_visibleRegions.append(i);
    if (m_sort) std::stable_sort(m_visibleRegions.begin(), m_visibleRegions.end(), [&](int a, int b) {
        if (m_sort == 1) return regions[a].pixelCount > regions[b].pixelCount;
        return regions[a].maximumChannelDifference > regions[b].maximumChannelDifference;
    });
    m_regions->setPlaceholderText(m_minimumPixels > 1
        ? tr("%1 regions with at least %2 pixels").arg(m_visibleRegions.size()).arg(m_minimumPixels)
        : tr("No regions"));
    for (int i : m_visibleRegions) {
        const auto &region = regions[i];
        m_regions->addItem(tr("%1: (%2, %3), %4 × %5 — %6 pixels, max Δ %7")
            .arg(i + 1).arg(region.bounds.x()).arg(region.bounds.y())
            .arg(region.bounds.width()).arg(region.bounds.height()).arg(region.pixelCount).arg(region.maximumChannelDifference), i);
    }
    if (!m_visibleRegions.isEmpty() && !m_visibleRegions.contains(m_session->currentDifference()))
        m_session->selectDifference(m_visibleRegions.first());
    updateNavigation(m_session->currentDifference());
}

void PictureCompareView::openPaths()
{
    if (!m_session) return;
    QString error;
    if (!m_session->setPaths(m_leftPath->text(), m_rightPath->text(), &error)
        || !m_session->open(&error)) m_status->setText(tr("Error: %1").arg(error));
    else {
        syncAppliedPaths(true);
        fitToWindow();
    }
}

void PictureCompareView::syncAppliedPaths(bool explicitSubmit)
{
    if (!m_session) return;
    const QString applied[] = {m_session->leftPath(), m_session->rightPath()};
    QLineEdit *const fields[] = {m_leftPath, m_rightPath};
    for (int side = 0; side < 2; ++side) {
        // 重载或更新另一侧不覆盖草稿；主动比较成功后显示实际加载的路径。
        if ((explicitSubmit || applied[side] != m_appliedPaths[side])
            && fields[side]->text() != applied[side])
            fields[side]->setText(applied[side]);
        m_appliedPaths[side] = applied[side];
    }
}

void PictureCompareView::updateOptions()
{
    if (!m_session) return;
    auto options = m_session->comparisonOptions();
    options.channelTolerance = m_tolerance->value();
    options.alphaMode = static_cast<Picture::AlphaMode>(m_alpha->currentIndex());
    options.connectivity = m_connectivity->currentIndex() == 1 ? Picture::Connectivity::Eight : Picture::Connectivity::Four;
    setOptions(options);
}

void PictureCompareView::setOptions(const Picture::CompareOptions &options)
{
    QString error;
    if (!m_session->setComparisonOptions(options, &error)) {
        refresh();
        m_status->setText(tr("Error: %1").arg(error));
    }
}

void PictureCompareView::updateNavigation(int index)
{
    const int count = m_visibleRegions.size();
    index = m_visibleRegions.indexOf(index);
    const QSignalBlocker blocker(m_regions);
    m_regions->setCurrentIndex(index);
    m_regions->setEnabled(count > 0);
    m_exportRegion->setEnabled(index >= 0);
    m_firstRegion->setEnabled(count && index != 0);
    m_previousRegion->setEnabled(index > 0);
    m_nextRegion->setEnabled(index + 1 < count);
    m_lastRegion->setEnabled(index + 1 < count);
    for (auto *canvas : {m_leftCanvas, m_rightCanvas, m_compositeCanvas}) canvas->update();
}

void PictureCompareView::focusDifference(int index)
{
    updateNavigation(index);
    if (!m_session || index < 0 || index >= m_session->comparison().regions.size()) return;
    const auto &region = m_session->comparison().regions.at(index);
    const QRect bounds = region.bounds;
    inspect(region.firstPixel);
    const bool paired = m_stack->currentIndex() == 0;
    QScrollArea *source = paired ? m_leftScroll : m_compositeScroll;
    QSize available = source->viewport()->size();
    if (paired) available = available.boundedTo(m_rightScroll->viewport()->size());
    if (available.width() <= 20 || available.height() <= 20) return;
    const double fit = qMin(double(available.width() - 16) / bounds.width(),
                            double(available.height() - 16) / bounds.height());
    // Preserve zoom when the region already fits; otherwise show its full bounds.
    if (zoomFactor() > fit) setZoomFactor(std::floor(fit * 1000.0) / 1000.0);
    const double zoom = zoomFactor();
    int x = qMax(0, int((bounds.x() + bounds.width() / 2.0) * zoom - available.width() / 2.0));
    int y = qMax(0, int((bounds.y() + bounds.height() / 2.0) * zoom - available.height() / 2.0));
    int maxX = source->horizontalScrollBar()->maximum(), maxY = source->verticalScrollBar()->maximum();
    if (paired) {
        maxX = qMin(maxX, m_rightScroll->horizontalScrollBar()->maximum());
        maxY = qMin(maxY, m_rightScroll->verticalScrollBar()->maximum());
    }
    x = qMin(x, maxX); y = qMin(y, maxY);
    // 能共用偏移时仍然同步；窄窗格若看不到边缘差异，仅调整它自己的偏移。
    const auto reveal = [](QScrollBar *bar, int viewport, int start, int end, int shared) {
        const int minimum = qMax(bar->minimum(), end - viewport);
        const int maximum = qMin(bar->maximum(), start);
        bar->setValue(minimum <= maximum ? qBound(minimum, shared, maximum) : shared);
    };
    const int left = int(std::floor(bounds.x() * zoom));
    const int top = int(std::floor(bounds.y() * zoom));
    const int right = int(std::ceil((bounds.x() + bounds.width()) * zoom));
    const int bottom = int(std::ceil((bounds.y() + bounds.height()) * zoom));
    m_syncing = true;
    for (auto *scroll : {m_leftScroll, m_rightScroll, m_compositeScroll}) {
        if (paired && scroll != m_compositeScroll) {
            reveal(scroll->horizontalScrollBar(), scroll->viewport()->width(), left, right, x);
            reveal(scroll->verticalScrollBar(), scroll->viewport()->height(), top, bottom, y);
        } else {
            scroll->horizontalScrollBar()->setValue(x);
            scroll->verticalScrollBar()->setValue(y);
        }
    }
    m_syncing = false;
}

void PictureCompareView::updateMode()
{
    if (!m_session) return;
    const int mode = m_mode->currentIndex();
    m_blink->stop();
    if (!m_compositeCanvas->setMode(mode)) {
        m_mode->setCurrentIndex(Difference);
        m_status->setText(tr("Insufficient memory for the selected visualization."));
        return;
    }
    m_opacity->setEnabled(mode == Overlay || mode == Wipe);
    if (mode == Blink && m_tools->isEnabled()) m_blink->start();
    const QStringList captions{
        tr("Orange = left extent. Cyan = right extent. Missing pixels count unless excluded."),
        tr("Right image over left. Blend controls the right opacity."),
        tr("Black = within tolerance. RGB = difference. Magenta includes alpha changes. Orange / cyan = left / right only."),
        tr("Red highlights pixels outside tolerance on the left image."),
        tr("Blue to orange shows increasing peak differences after tolerance. Missing pixels are at the maximum."),
        tr("Bitwise RGB XOR of aligned pairs, independent of tolerance, alpha and masks."),
        tr("Move the divider to reveal left and right on opposite sides."),
        tr("Alternating aligned images. Change the interval under Picture tools.")
    };
    m_legend->setText(captions.value(mode));
}

void PictureCompareView::inspect(QPoint point)
{
    const auto &r = m_session->comparison();
    auto sample = [](const QImage &image, QPoint pos) {
        if (!image.valid(pos)) return tr("missing");
        const QRgb rgba = image.pixel(pos);
        return QStringLiteral("%1, %2, %3, %4").arg(qRed(rgba)).arg(qGreen(rgba)).arg(qBlue(rgba)).arg(qAlpha(rgba));
    };
    QString text = tr("Canvas (%1, %2) • Left RGBA (%3) • Right RGBA (%4)")
        .arg(point.x()).arg(point.y()).arg(sample(m_session->leftDocument().image, point - r.leftOrigin),
                                          sample(r.alignedRight, point - r.rightOrigin));
    const auto &left = m_session->leftDocument().image;
    const auto p = point - r.leftOrigin, q = point - r.rightOrigin;
    if (left.valid(p) && r.alignedRight.valid(q)) {
        const QRgb a = left.pixel(p), b = r.alignedRight.pixel(q);
        text += tr(" • |ΔRGBA| (%1, %2, %3, %4)").arg(qAbs(qRed(a) - qRed(b)))
            .arg(qAbs(qGreen(a) - qGreen(b))).arg(qAbs(qBlue(a) - qBlue(b))).arg(qAbs(qAlpha(a) - qAlpha(b)));
        if (!r.leftOrigin.isNull() || !r.rightOrigin.isNull())
            text += tr(" • Left (%1, %2) / aligned right (%3, %4)").arg(p.x()).arg(p.y()).arg(q.x()).arg(q.y());
    }
    if (r.differenceImage.valid(point)) {
        const auto mark = r.differenceImage.pixel(point);
        if (!left.valid(p) && !r.alignedRight.valid(q)) text += tr(" • Outside both images");
        else if (!qAlpha(mark)) text += tr(" • Excluded");
        else if (!left.valid(p) || !r.alignedRight.valid(q)) text += tr(" • Unpaired");
        else text += mark == qRgb(0, 0, 0) ? tr(" • Within tolerance") : tr(" • Changed");
    }
    if (m_selection.isValid())
        text += tr(" • Selection (%1, %2) %3 × %4").arg(m_selection.x()).arg(m_selection.y())
            .arg(m_selection.width()).arg(m_selection.height());
    m_inspector->setText(text);
}

void PictureCompareView::setSelection(const QRect &selection)
{
    m_selection = selection;
    for (auto *canvas : {m_leftCanvas, m_rightCanvas, m_compositeCanvas}) canvas->setSelection(selection);
    if (selection.isValid()) inspect(selection.topLeft());
    else m_inspector->setText(tr("Drag to select • Hover to inspect • Ctrl+wheel to zoom • Middle-drag to pan • Picture tools for rules and reports"));
}

void PictureCompareView::zoomTo(const QRect &area)
{
    if (!area.isValid()) return;
    const QSize available = m_stack->currentIndex() == 0
        ? m_leftScroll->viewport()->size().boundedTo(m_rightScroll->viewport()->size())
        : m_compositeScroll->viewport()->size();
    setZoomFactor(qMin((available.width() - 8.0) / area.width(), (available.height() - 8.0) / area.height()));
    const QScopedValueRollback<bool> syncing(m_syncing, true);
    const QPointF center = QRectF(area).center() * zoomFactor();
    for (auto *scroll : {m_leftScroll, m_rightScroll, m_compositeScroll}) {
        scroll->horizontalScrollBar()->setValue(qRound(center.x()) - scroll->viewport()->width() / 2);
        scroll->verticalScrollBar()->setValue(qRound(center.y()) - scroll->viewport()->height() / 2);
    }
}

void PictureCompareView::buildTools(QToolButton *button)
{
    auto *menu = new QMenu(button);
    button->setMenu(menu);
    auto action = [this](QMenu *parent, const char *id, const QString &title, auto run) {
        QAction *item = parent->addAction(title);
        item->setObjectName(id);
        connect(item, &QAction::triggered, this, run);
        return item;
    };
    auto modify = [this, action](QMenu *parent, const char *id, const QString &title, auto change) {
        return action(parent, id, title, [this, change] {
            auto options = m_session->comparisonOptions();
            change(options);
            setOptions(options);
        });
    };
    auto toggle = [this, modify](QMenu *parent, const char *id, const QString &title, bool Picture::CompareOptions::*field) {
        auto *item = modify(parent, id, title, [field](auto &o) { o.*field = !(o.*field); });
        item->setCheckable(true);
        connect(parent, &QMenu::aboutToShow, this, [this, item, field] {
            item->setChecked(m_session->comparisonOptions().*field);
        });
    };
    auto *align = menu->addMenu(tr("Alignment"));
    action(align, "pictureSwap", tr("Swap sides"), [this] {
        if (m_leftPath->text() != m_appliedPaths[0] || m_rightPath->text() != m_appliedPaths[1]) {
            m_status->setText(tr("Compare or discard the edited paths before swapping."));
            return;
        }
        QString error;
        if (!m_session->swapSides(&error)) m_status->setText(error);
    });
    modify(align, "pictureRotate", tr("Rotate right image 90° clockwise"), [](auto &o) {
        o.quarterTurns = (o.quarterTurns + 1) % 4;
        std::swap(o.mirrorX, o.mirrorY);
    });
    toggle(align, "pictureFlipX", tr("Flip right horizontally"), &Picture::CompareOptions::mirrorX);
    toggle(align, "pictureFlipY", tr("Flip right vertically"), &Picture::CompareOptions::mirrorY);
    toggle(align, "pictureScale", tr("Scale right to left size (nearest pixel)"), &Picture::CompareOptions::matchSize);
    modify(align, "pictureCenter", tr("Center images"), [this](auto &o) {
        const QSize delta = m_session->leftDocument().image.size() - m_session->comparison().alignedRight.size();
        o.offset = QPoint(delta.width() / 2, delta.height() / 2);
    });
    auto coordinates = [this](bool offset) {
        const auto &r = m_session->comparison();
        const qint64 key = r.differenceImage.cacheKey();
        const QPoint start = offset ? m_session->comparisonOptions().offset : m_selection.topLeft();
        auto *dialog = new QDialog(this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setWindowTitle(offset ? tr("Right offset from left") : tr("Go to canvas pixel"));
        auto *layout = new QFormLayout(dialog);
        auto *x = new QSpinBox(dialog);
        auto *y = new QSpinBox(dialog);
        x->setRange(offset ? -32767 : 0, offset ? 32767 : r.canvasSize.width() - 1);
        y->setRange(offset ? -32767 : 0, offset ? 32767 : r.canvasSize.height() - 1);
        x->setValue(start.x()); y->setValue(start.y());
        layout->addRow(tr("X"), x); layout->addRow(tr("Y"), y);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog);
        layout->addRow(buttons);
        connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
        connect(dialog, &QDialog::accepted, this, [this, x, y, key, offset] {
            if (!m_session || key != m_session->comparison().differenceImage.cacheKey()) return;
            const QPoint point(x->value(), y->value());
            if (offset) {
                auto o = m_session->comparisonOptions();
                o.offset = point;
                setOptions(o);
            } else {
                setSelection(QRect(point, point));
                zoomTo(m_selection);
            }
        });
        dialog->open();
    };
    action(align, "pictureOffset", tr("Set signed offset…"), [coordinates] { coordinates(true); });
    action(align, "pictureAlignNearby", tr("Auto-align nearby pixels (up to 12 px)"), [this] {
        auto options = m_session->comparisonOptions();
        QPoint offset;
        QString reason;
        if (!Picture::estimateOffset(m_session->leftDocument().image, m_session->comparison().alignedRight,
                                     options, &offset, &reason)) {
            m_status->setText(reason);
            return;
        }
        options.offset = offset;
        setOptions(options);
    });
    modify(align, "pictureReset", tr("Reset alignment"), [](auto &o) {
        o.offset = {}; o.quarterTurns = 0;
        o.mirrorX = o.mirrorY = o.matchSize = false;
    });

    auto *rules = menu->addMenu(tr("Comparison rules"));
    auto *metrics = new QActionGroup(rules);
    const QStringList names{tr("Maximum channel difference"), tr("Sum of channel differences"), tr("Grayscale difference (Qt gray)")};
    for (int i = 0; i < names.size(); ++i) {
        auto *metric = modify(rules, "pictureMetric", names[i], [i](auto &o) {
            o.distance = static_cast<Picture::Distance>(i);
            if (o.distance != Picture::Distance::Sum) o.channelTolerance = qMin(o.channelTolerance, 255);
        });
        metric->setData(i);
        metric->setCheckable(true);
        metrics->addAction(metric);
    }
    connect(rules, &QMenu::aboutToShow, this, [this, metrics] {
        metrics->actions().at(int(m_session->comparisonOptions().distance))->setChecked(true);
    });
    rules->addSeparator();
    toggle(rules, "pictureOverlap", tr("Compare only overlapping pixels"), &Picture::CompareOptions::overlapOnly);
    toggle(rules, "pictureTransparent", tr("Ignore pairs with both alpha values zero"), &Picture::CompareOptions::ignoreTransparent);
    auto *sample = action(rules, "pictureKey", tr("Ignore pairs matching selected left RGB"), [this] {
        auto o = m_session->comparisonOptions();
        const auto p = m_selection.topLeft() - m_session->comparison().leftOrigin;
        if (!m_selection.isValid() || !m_session->leftDocument().image.valid(p)) {
            m_status->setText(tr("Select a pixel inside the left image first."));
            return;
        }
        o.ignoreColor = QColor::fromRgb(m_session->leftDocument().image.pixel(p));
        setOptions(o);
    });
    modify(rules, "pictureClearKey", tr("Clear RGB exclusion"), [](auto &o) { o.ignoreColor = {}; });
    rules->addSeparator();
    auto *inside = modify(rules, "pictureInside", tr("Compare selection only"), [this](auto &o) {
        o.area = m_selection; o.insideOnly = true;
    });
    auto *outside = modify(rules, "pictureExclude", tr("Exclude selection"), [this](auto &o) {
        o.area = m_selection; o.insideOnly = false;
    });
    modify(rules, "pictureClearScope", tr("Clear rectangle rule"), [](auto &o) { o.area = {}; });

    auto *display = menu->addMenu(tr("Display"));
    auto *grid = action(display, "pictureGrid", tr("Pixel grid at 600% or above"), [this](bool enabled) {
        for (auto *canvas : {m_leftCanvas, m_rightCanvas, m_compositeCanvas}) canvas->setGrid(enabled);
    });
    grid->setCheckable(true);
    auto *linked = action(display, "pictureLinked", tr("Link scrolling"), [this](bool enabled) {
        m_linked = enabled;
        if (enabled) setZoomFactor(zoomFactor());
    });
    linked->setCheckable(true);
    linked->setChecked(true);
    action(display, "pictureFitWidth", tr("Fit width"), [this] {
        const int w = m_stack->currentIndex() == 0
            ? qMin(m_leftScroll->viewport()->width(), m_rightScroll->viewport()->width())
            : m_compositeScroll->viewport()->width();
        setZoomFactor(std::floor(w * 1000.0 / m_session->comparison().canvasSize.width()) / 1000.0);
    });
    auto *background = display->addMenu(tr("Transparency background"));
    auto *backgrounds = new QActionGroup(background);
    auto color = [this, action, background, backgrounds](const QString &name, QColor value) {
        auto *item = action(background, "pictureBackground", name, [this, value] {
            for (auto *canvas : {m_leftCanvas, m_rightCanvas, m_compositeCanvas}) canvas->setBackground(value);
        });
        backgrounds->addAction(item);
        item->setCheckable(true);
        item->setChecked(!value.isValid());
    };
    color(tr("Checkerboard"), {}); color(tr("Black"), Qt::black); color(tr("White"), Qt::white);
    action(display, "pictureInterval", tr("Blink interval…"), [this] {
        const QPointer<PictureCompareView> guard(this);
        bool ok;
        const int ms = QInputDialog::getInt(this, tr("Blink interval"), tr("Milliseconds per image"),
                                            m_blink->interval(), 250, 10000, 50, &ok);
        if (guard && ok) m_blink->setInterval(ms);
    });

    auto *selection = menu->addMenu(tr("Selection"));
    action(selection, "pictureGoto", tr("Go to pixel…"), [coordinates] { coordinates(false); });
    auto *zoom = action(selection, "pictureZoomArea", tr("Zoom to selection"), [this] { zoomTo(m_selection); });
    auto copy = [this](bool right) {
        const auto &r = m_session->comparison();
        const auto &source = right ? r.alignedRight : m_session->leftDocument().image;
        const auto rect = m_selection.translated(-(right ? r.rightOrigin : r.leftOrigin)).intersected(source.rect());
        if (rect.isEmpty()) { m_status->setText(tr("Selection misses this image.")); return; }
        const QImage crop = source.copy(rect);
        if (crop.isNull()) { m_status->setText(tr("Insufficient memory to copy selection.")); return; }
        QApplication::clipboard()->setImage(crop);
    };
    auto *left = action(selection, "pictureCopyLeft", tr("Copy left crop"), [copy] { copy(false); });
    auto *right = action(selection, "pictureCopyRight", tr("Copy aligned right crop"), [copy] { copy(true); });
    auto *clear = action(selection, "pictureClearSelection", tr("Clear selection"), [this] { setSelection({}); });
    connect(menu, &QMenu::aboutToShow, this, [=] {
        for (auto *item : {sample, inside, outside, zoom, left, right, clear}) item->setEnabled(m_selection.isValid());
    });

    auto *regions = menu->addMenu(tr("Region list"));
    auto inspectRegion = [this](bool peak) {
        const int i = m_session->currentDifference();
        if (!m_visibleRegions.contains(i)) return;
        const auto &r = m_session->comparison().regions.at(i);
        const auto point = peak ? r.peakPixel : r.firstPixel;
        setSelection(QRect(point, point));
        zoomTo(m_selection);
    };
    auto *first = action(regions, "pictureFirstPixel", tr("Inspect first changed pixel"), [inspectRegion] { inspectRegion(false); });
    auto *peak = action(regions, "picturePeakPixel", tr("Inspect strongest pixel"), [inspectRegion] { inspectRegion(true); });
    connect(regions, &QMenu::aboutToShow, this, [this, first, peak] {
        const bool available = m_visibleRegions.contains(m_session->currentDifference());
        first->setEnabled(available);
        peak->setEnabled(available);
    });
    regions->addSeparator();
    auto *orders = new QActionGroup(regions);
    const QStringList sorts{tr("Top to bottom"), tr("Largest first"), tr("Strongest first")};
    for (int i = 0; i < sorts.size(); ++i) {
        auto *item = action(regions, "pictureOrder", sorts[i], [this, i] { m_sort = i; rebuildRegions(); });
        item->setData(i);
        item->setCheckable(true);
        orders->addAction(item);
        item->setChecked(i == 0);
    }
    action(regions, "pictureMinimum", tr("Minimum pixels in list…"), [this] {
        const QPointer<PictureCompareView> guard(this);
        bool ok;
        const int n = QInputDialog::getInt(this, tr("Region list filter"), tr("Minimum pixels (1 shows all)"),
                                           m_minimumPixels, 1, 8388608, 1, &ok);
        if (!guard || !ok || !m_session) return;
        m_minimumPixels = n;
        rebuildRegions();
        m_status->setText(tr("Showing %1 indexed regions of at least %2 pixels. Statistics are unchanged.")
                          .arg(m_visibleRegions.size()).arg(n));
    });
    action(menu, "pictureDetails", tr("Metadata and channel statistics…"), [this] { showDetails(); });
    auto *output = menu->addMenu(tr("Export to a new file"));
    auto save = [this, action, output](const QString &title, Report format, const QString &suffix) {
        auto *item = action(output, "pictureExport", title, [this, format, suffix] {
            const qint64 key = m_session->comparison().differenceImage.cacheKey();
            const int region = m_session->currentDifference();
            const QPointer<PictureCompareView> guard(this);
            const QString path = QFileDialog::getSaveFileName(this, tr("Choose a new file"), "comparison." + suffix,
                                                               tr("Report (*.%1)").arg(suffix));
            if (!guard || path.isEmpty() || !m_session) return;
            if (key != m_session->comparison().differenceImage.cacheKey() || region != m_session->currentDifference()) {
                m_status->setText(tr("Comparison changed. Please export again."));
                return;
            }
            QString error;
            if (exportReport(path, format, &error)) m_status->setText(tr("Exported %1").arg(path));
            else m_status->setText(error);
        });
        item->setData(int(format));
        if (format == Report::RegionPng) m_exportRegion = item;
    };
    save(tr("Difference PNG"), Report::DifferencePng, "png");
    save(tr("Current region PNG"), Report::RegionPng, "png");
    save(tr("HTML with previews"), Report::Html, "html");
    save(tr("JSON region data"), Report::Json, "json");
}

void PictureCompareView::showDetails()
{
    const auto &a = m_session->leftDocument();
    const auto &b = m_session->rightDocument();
    auto *dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("Image details • Snapshot"));
    auto *layout = new QVBoxLayout(dialog);
    auto *changed = new QCheckBox(tr("Show differing properties only"), dialog);
    layout->addWidget(changed);
    auto *table = new QTableWidget(0, 3, dialog);
    table->setObjectName("pictureMetadata");
    table->setHorizontalHeaderLabels({tr("Property"), tr("Left"), tr("Right")});
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->verticalHeader()->hide();
    auto row = [table](const QString &name, const QString &left, const QString &right) {
        int index = table->rowCount();
        table->insertRow(index);
        auto *field = new QTableWidgetItem(name);
        field->setData(Qt::UserRole, left != right || left.isNull() != right.isNull());
        table->setItem(index, 0, field);
        table->setItem(index, 1, new QTableWidgetItem(left.isNull() ? tr("(missing)") : left));
        table->setItem(index, 2, new QTableWidgetItem(right.isNull() ? tr("(missing)") : right));
    };
    row(tr("File"), a.path, b.path);
    row(tr("Format"), QString::fromLatin1(a.format), QString::fromLatin1(b.format));
    row(tr("Width"), QString::number(a.image.width()), QString::number(b.image.width()));
    row(tr("Height"), QString::number(a.image.height()), QString::number(b.image.height()));
    row(tr("Decoded bit depth"), QString::number(a.sourceDepth), QString::number(b.sourceDepth));
    row(tr("Alpha"), a.hasAlpha ? tr("Yes") : tr("No"), b.hasAlpha ? tr("Yes") : tr("No"));
    row(tr("Horizontal DPI"), QString::number(a.horizontalDpi), QString::number(b.horizontalDpi));
    row(tr("Vertical DPI"), QString::number(a.verticalDpi), QString::number(b.verticalDpi));
    row(tr("Color space"), a.colorSpace, b.colorSpace);
    auto keys = a.text;
    for (auto it = b.text.cbegin(); it != b.text.cend(); ++it) keys.insert(it.key(), it.value());
    for (auto it = keys.cbegin(); it != keys.cend(); ++it)
        row(tr("Text • %1").arg(it.key()), a.text.value(it.key()), b.text.value(it.key()));
    connect(changed, &QCheckBox::toggled, table, [table](bool checked) {
        for (int i = 0; i < table->rowCount(); ++i)
            table->setRowHidden(i, checked && !table->item(i, 0)->data(Qt::UserRole).toBool());
    });
    layout->addWidget(table);
    const auto &r = m_session->comparison();
    QString summary = tr("Raw absolute error over %1 in-scope pairs before tolerance and alpha rules (mean / peak)").arg(r.pairedPixels());
    if (r.pairedPixels()) {
        QStringList channels;
        for (int c = 0; c < 4; ++c)
            channels << tr("%1 %2 / %3").arg(QStringLiteral("RGBA").at(c))
                .arg(double(r.channelTotals[c]) / r.pairedPixels(), 0, 'f', 3).arg(r.channelPeaks[c]);
        summary += "\n" + channels.join("     ");
    }
    summary += tr("\nChanged pairs by raw channels • %1 RGB only • %2 alpha only • %3 RGB and alpha")
        .arg(r.rgbOnlyChanges).arg(r.alphaOnlyChanges).arg(r.mixedChanges);
    auto *stats = new QLabel(summary, dialog);
    stats->setObjectName("pictureChannelStats");
    stats->setTextInteractionFlags(Qt::TextSelectableByMouse);
    stats->setWordWrap(true);
    layout->addWidget(stats);
    layout->addWidget(new QLabel(tr("Decoded 8-bit RGBA. EXIF orientation and color profiles are not applied."), dialog));
    dialog->resize(750, 460);
    dialog->show();
}

bool PictureCompareView::exportReport(const QString &path, Report format, QString *error) const
{
    auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    if (!m_session || m_session->comparison().differenceImage.isNull()) return fail(tr("Open images before exporting."));
    const auto target = QFileInfo(path).absoluteFilePath();
    for (const auto &source : {m_session->leftPath(), m_session->rightPath()})
        if (!target.compare(QFileInfo(source).absoluteFilePath(), Qt::CaseInsensitive))
            return fail(tr("The report cannot replace a source image."));
    const auto &r = m_session->comparison();
    const auto &a = m_session->leftDocument();
    const auto &b = m_session->rightDocument();
    auto png = [](const QImage &image) {
        QBuffer buffer;
        buffer.open(QIODevice::WriteOnly);
        if (!image.save(&buffer, "PNG")) return QByteArray();
        return buffer.data();
    };
    QByteArray payload;
    if (format == Report::DifferencePng) payload = png(r.differenceImage);
    else if (format == Report::RegionPng) {
        const int id = m_session->currentDifference();
        if (!m_visibleRegions.contains(id)) return fail(tr("There is no visible current region."));
        payload = png(r.differenceImage.copy(r.regions.at(id).bounds));
    } else if (format == Report::Json) {
        QJsonArray regions;
        for (int i = 0; i < r.regions.size(); ++i) {
            const auto &region = r.regions.at(i);
            const QRect rect = region.bounds;
            regions.append(QJsonObject{{"id", i + 1}, {"x", rect.x()}, {"y", rect.y()},
                {"width", rect.width()}, {"height", rect.height()},
                {"firstX", region.firstPixel.x()}, {"firstY", region.firstPixel.y()},
                {"peakX", region.peakPixel.x()}, {"peakY", region.peakPixel.y()},
                {"pixels", region.pixelCount}, {"peak", region.maximumChannelDifference}});
        }
        const auto options = m_session->comparisonOptions();
        const QJsonObject root{{"left", a.path}, {"right", b.path}, {"rules", m_session->rulesSummary()},
            {"canvasWidth", r.canvasSize.width()}, {"canvasHeight", r.canvasSize.height()},
            {"connectivity", options.connectivity == Picture::Connectivity::Four ? 4 : 8},
            {"totalPixels", r.totalPixels}, {"differentPixels", r.differentPixels}, {"excludedPixels", r.excludedPixels},
            {"leftOnlyPixels", r.leftOnlyPixels}, {"rightOnlyPixels", r.rightOnlyPixels},
            {"leftOriginX", r.leftOrigin.x()}, {"leftOriginY", r.leftOrigin.y()},
            {"rightOriginX", r.rightOrigin.x()}, {"rightOriginY", r.rightOrigin.y()},
            {"rgbOnlyChanges", r.rgbOnlyChanges}, {"alphaOnlyChanges", r.alphaOnlyChanges}, {"mixedChanges", r.mixedChanges},
            {"regionCount", r.regionCount}, {"regionsTruncated", r.regionsTruncated}, {"regions", regions}};
        payload = QJsonDocument(root).toJson();
    } else if (format == Report::Html) {
        QString html = QStringLiteral("<!doctype html><meta charset=utf-8><title>Picture comparison</title>"
            "<style>body{font:16px sans-serif;max-width:900px;margin:auto}img{max-width:100%}"
            "p{overflow-wrap:anywhere}</style><h1>Picture comparison</h1><p>");
        html += m_session->statusText().toHtmlEscaped() + "</p>";
        auto preview = [&](const QString &title, const QImage &image) {
            // 预览只写像素，避免在 HTML 中附带图片的原始文本块。
            const QSize bounds(720, 480);
            QImage small = image.width() > bounds.width() || image.height() > bounds.height()
                ? image.scaled(bounds, Qt::KeepAspectRatio, Qt::SmoothTransformation) : image;
            if (small.isNull()) return false;
            const QImage pixels(small.constBits(), small.width(), small.height(), small.bytesPerLine(), small.format());
            const QByteArray bytes = png(pixels);
            if (bytes.isEmpty()) return false;
            html += "<h2>" + title.toHtmlEscaped() + "</h2><img alt='Preview' src='data:image/png;base64,"
                + QString::fromLatin1(bytes.toBase64()) + "'>";
            return true;
        };
        if (!preview(tr("Left original"), a.image) || !preview(tr("Right original"), b.image)
            || !preview(tr("Aligned difference"), r.differenceImage)) return fail(tr("Cannot encode report previews."));
        html += "<p>" + a.path.toHtmlEscaped() + " &mdash; " + metadata(a).toHtmlEscaped() + "</p>";
        html += "<p>" + b.path.toHtmlEscaped() + " &mdash; " + metadata(b).toHtmlEscaped() + "</p>";
        payload = html.toUtf8();
    }
    if (payload.isEmpty()) return fail(tr("Failed to encode the image report."));
    // 独占创建，避免覆盖原图、硬链接、旧报告或在选择路径后新出现的文件。
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return fail(tr("Choose a new file. %1").arg(file.errorString()));
    if (file.write(payload) != payload.size() || !file.flush()) {
        const auto reason = file.errorString();
        file.remove();
        return fail(reason);
    }
    if (error) error->clear();
    return true;
}

} // namespace LqCompare
