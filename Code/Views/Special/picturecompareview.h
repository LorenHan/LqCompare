#ifndef LQCOMPARE_PICTURECOMPAREVIEW_H
#define LQCOMPARE_PICTURECOMPAREVIEW_H

#include <QWidget>
#include <QPointer>
#include "picturediff.h"

class QComboBox;
class QCheckBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QPointF;
class QPushButton;
class QScrollArea;
class QSlider;
class QSpinBox;
class QStackedWidget;
class QMenu;
class QTimer;
class QToolButton;

namespace LqCompare {
class PictureCompareSession;
class PictureCanvas;

class PictureCompareView : public QWidget {
    Q_OBJECT
public:
    explicit PictureCompareView(PictureCompareSession *session, QWidget *parent = nullptr);
    double zoomFactor() const;
    const QVector<int> &visibleRegions() const { return m_visibleRegions; }
    enum class Report { DifferencePng, RegionPng, Html, Json };
    bool exportReport(const QString &path, Report format, QString *error = nullptr) const;
public slots:
    void setZoomFactor(double zoom);
    void fitToWindow();
    void focusDifference(int index);
private:
    void refresh();
    void openPaths();
    void syncAppliedPaths(bool explicitSubmit = false);
    void updateOptions();
    void updateNavigation(int index);
    void zoomAt(QScrollArea *source, double zoom, const QPointF &canvasPoint);
    void buildTools(QToolButton *button);
    void setOptions(const Picture::CompareOptions &options);
    void rebuildRegions();
    void inspect(QPoint point);
    void setSelection(const QRect &selection);
    void zoomTo(const QRect &area);
    void updateMode();
    void showDetails();
    QPointer<PictureCompareSession> m_session;
    QString m_appliedPaths[2];
    QLineEdit *m_leftPath;
    QLineEdit *m_rightPath;
    QLabel *m_leftInfo;
    QLabel *m_rightInfo;
    QLabel *m_status;
    QLabel *m_legend;
    QComboBox *m_mode;
    QComboBox *m_alpha;
    QComboBox *m_connectivity;
    QComboBox *m_regions;
    QAction *m_exportRegion = nullptr;
    QCheckBox *m_regionBoxes;
    QPushButton *m_firstRegion;
    QPushButton *m_previousRegion;
    QPushButton *m_nextRegion;
    QPushButton *m_lastRegion;
    QSpinBox *m_tolerance;
    QDoubleSpinBox *m_zoom;
    QSlider *m_opacity;
    QStackedWidget *m_stack;
    QScrollArea *m_leftScroll;
    QScrollArea *m_rightScroll;
    QScrollArea *m_compositeScroll;
    PictureCanvas *m_leftCanvas;
    PictureCanvas *m_rightCanvas;
    PictureCanvas *m_compositeCanvas;
    QLabel *m_inspector;
    QToolButton *m_tools;
    QTimer *m_blink;
    QVector<int> m_visibleRegions;
    int m_sort = 0;
    int m_minimumPixels = 1;
    QRect m_selection;
    bool m_linked = true;
    bool m_syncing = false;
};
}
#endif
