#include "MainWindow.h"
#include "../Support/finddialogdriver.h"
#include "../Support/tablefinddialogdriver.h"
#include "../Support/tablegotorecorddialogdriver.h"
#include "archivecomparesession.h"
#include "clioptions.h"
#include "commandregistry.h"
#include "foldercomparesession.h"
#include "foldermergesession.h"
#include "hexcomparesession.h"
#include "homepage.h"
#include "optionsrepository.h"
#include "optionsruntime.h"
#include "sessionarea.h"
#include "sessiondocument.h"
#include "tablecomparesession.h"
#include "textcomparesession.h"
#include "textcompareview.h"
#include "textmergesession.h"
#include "vcsavailability.h"
#include "vcsbackend.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDir>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QTranslator>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QKeyEvent>
#include <QInputDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QPlainTextEdit>
#include <QProxyStyle>
#include <QProcess>
#include <QProcessEnvironment>
#include <QPushButton>
#include <QSettings>
#include <QScreen>
#include <QScrollBar>
#include <QShortcut>
#include <QStatusBar>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QStyleFactory>
#include <QStyleHints>
#include <QTabBar>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTextOption>
#include <QTextBlock>
#include <QTimer>
#include <QTreeView>
#include <QWindow>

#include <cmath>
#include <cstdio>

using namespace LqCompare;

namespace {
void writeFile(const QString &path, const QByteArray &content)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(content) != content.size())
        qFatal("Could not write the application fixture");
}
QByteArray readFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}
SessionArea *sessions(MainWindow &window) { return window.findChild<SessionArea *>(); }
QAction *qatAction(MainWindow &window, const QString &id)
{
    auto *bar = window.ribbonBar()->quickAccessBar();
    if (!bar) return nullptr;
    for (QAction *action : bar->actions())
        if (action->property("commandId").toString() == id) return action;
    return nullptr;
}
void clickNextPrompt(QMessageBox::StandardButton choice, bool *shown)
{
    QTimer::singleShot(0, [choice, shown] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (!box || !box->button(choice)) qFatal("Expected the application's save/discard/cancel prompt");
        *shown = true;
        box->button(choice)->click();
    });
}
QJsonArray recentSessions()
{
    return QJsonDocument::fromJson(QSettings().value(QStringLiteral("sessions/recent")).toByteArray()).array();
}

// 只在需要遍历所有控件的测试内模拟完整键盘导航，离开作用域即恢复平台偏好。
struct FullKeyboardNavigation {
    Qt::TabFocusBehavior previous = QGuiApplication::styleHints()->tabFocusBehavior();
    FullKeyboardNavigation() { QGuiApplication::styleHints()->setTabFocusBehavior(Qt::TabFocusAllControls); }
    ~FullKeyboardNavigation() { QGuiApplication::styleHints()->setTabFocusBehavior(previous); }
};

enum class SearchConfirmation { Button, Return, RepeatedReturn, KeyboardYes };
struct SearchResult { int dialogs = 0; QString text; Qt::TextFormat format = Qt::AutoText; };

// 只观察既有输入/弹窗路径，不等待、不改焦点，也不延长看门狗。
// 每次阶段变化输出一条；1ms 轮询只累计次数，避免日志本身拖慢原生事件循环。
struct SearchDiagnostics {
    QPointer<QLineEdit> search;
    QPointer<QWidget> owner;
    QElapsedTimer elapsed;
    QString phase = QStringLiteral("created");
    QString query;
    QString tag;
    int sequence = 0;
    qint64 preparationMs = 0;
    int timerTicks = 0;
    int modalObservations = 0;
    int returnSignals = 0;
    int responseAttempts = 0;
    int responseReturns = 0;
    int buttonSignals = 0;
    int finishedSignals = 0;
    int lastButton = int(QMessageBox::NoButton);
    int lastFinishedResult = -1;
    mutable int logEvents = 0;
    mutable int suppressedLogEvents = 0;
    QPointer<QWidget> previousModal;
    QPointer<QMessageBox> observedBox;

    explicit SearchDiagnostics(QLineEdit *edit, const QString &text)
        : search(edit), owner(edit->window()), query(text),
          tag(QString::fromLatin1(QTest::currentDataTag() ? QTest::currentDataTag() : "no-data"))
    {
        static int nextSequence = 0;
        sequence = ++nextSequence;
        elapsed.start();
    }
    static QJsonObject widgetState(QWidget *widget)
    {
        if (!widget) return {{QStringLiteral("null"), true}};
        const QWidget *parent = widget->parentWidget();
        const QWindow *native = widget->window()->windowHandle();
        return {{QStringLiteral("address"), QString::number(reinterpret_cast<quintptr>(widget), 16)},
                {QStringLiteral("class"), QString::fromLatin1(widget->metaObject()->className())},
                {QStringLiteral("objectName"), widget->objectName()},
                {QStringLiteral("title"), widget->windowTitle()},
                {QStringLiteral("visible"), widget->isVisible()},
                {QStringLiteral("enabled"), widget->isEnabled()},
                {QStringLiteral("activeWindow"), widget->isActiveWindow()},
                {QStringLiteral("hasFocus"), widget->hasFocus()},
                {QStringLiteral("windowExposed"), native && native->isExposed()},
                {QStringLiteral("parentAddress"), parent ? QString::number(reinterpret_cast<quintptr>(parent), 16) : QString()},
                {QStringLiteral("parentClass"), parent ? QString::fromLatin1(parent->metaObject()->className()) : QString()},
                {QStringLiteral("parentVisible"), parent && parent->isVisible()},
                {QStringLiteral("windowModality"), int(widget->windowModality())},
                {QStringLiteral("geometry"), QJsonArray{widget->x(), widget->y(), widget->width(), widget->height()}}};
    }
    QJsonObject snapshot(const QString &event) const
    {
        QJsonArray boxes;
        if (owner) {
            for (auto *box : owner->findChildren<QMessageBox *>()) {
                QJsonObject entry = widgetState(box);
                entry.insert(QStringLiteral("text"), box->text());
                entry.insert(QStringLiteral("standardButtons"), int(box->standardButtons()));
                QJsonArray buttons;
                for (auto *button : box->buttons()) {
                    QJsonObject state = widgetState(button);
                    state.insert(QStringLiteral("standardButton"), int(box->standardButton(button)));
                    state.insert(QStringLiteral("text"), button->text());
                    buttons.append(state);
                }
                entry.insert(QStringLiteral("buttons"), buttons);
                boxes.append(entry);
            }
        }
        return {{QStringLiteral("event"), event}, {QStringLiteral("phase"), phase},
                {QStringLiteral("elapsedMs"), double(elapsed.elapsed())},
                {QStringLiteral("preparationMs"), double(preparationMs)},
                {QStringLiteral("timeoutMs"), 2000}, {QStringLiteral("tag"), tag},
                {QStringLiteral("sequence"), sequence}, {QStringLiteral("query"), query},
                {QStringLiteral("timerTicks"), timerTicks},
                {QStringLiteral("modalObservations"), modalObservations},
                {QStringLiteral("returnSignals"), returnSignals},
                {QStringLiteral("responseAttempts"), responseAttempts},
                {QStringLiteral("responseReturns"), responseReturns},
                {QStringLiteral("buttonSignals"), buttonSignals},
                {QStringLiteral("finishedSignals"), finishedSignals},
                {QStringLiteral("lastButton"), lastButton},
                {QStringLiteral("lastFinishedResult"), lastFinishedResult},
                {QStringLiteral("logEvents"), logEvents},
                {QStringLiteral("suppressedLogEvents"), suppressedLogEvents},
                {QStringLiteral("activeModal"), widgetState(QApplication::activeModalWidget())},
                {QStringLiteral("activePopup"), widgetState(QApplication::activePopupWidget())},
                {QStringLiteral("focusWidget"), widgetState(QApplication::focusWidget())},
                {QStringLiteral("search"), widgetState(search)},
                {QStringLiteral("owner"), widgetState(owner)},
                {QStringLiteral("ownedMessageBoxes"), boxes}};
    }
    void log(const QString &event) const
    {
        // 异常重复回调时也限制输出量；最终超时快照始终保留真实累计次数。
        if (logEvents >= 64 && event != QLatin1String("watchdog-expired")) {
            ++suppressedLogEvents;
            return;
        }
        ++logEvents;
        qInfo().noquote() << "Command search diagnostic"
                          << QJsonDocument(snapshot(event)).toJson(QJsonDocument::Compact);
    }
    void enter(const char *next)
    {
        phase = QString::fromLatin1(next);
        log(QStringLiteral("phase"));
    }
    void saveTimeout() const
    {
        // 抓取当前测试拥有的窗口和消息框，不抓 runner 的其它桌面内容。
        QString directory = qEnvironmentVariable("LQCOMPARE_SEARCH_SCREENSHOT_DIR");
        if (directory.isEmpty())
            directory = QDir::tempPath() + QStringLiteral("/lqcompare-search-diagnostics-%1")
                .arg(QCoreApplication::applicationPid());
        if (!QDir().mkpath(directory)) {
            qWarning() << "Could not create command-search diagnostic directory" << directory;
            return;
        }
        QString name = QString::fromLatin1(QTest::currentTestFunction()) + QLatin1Char('-') + tag;
        for (int i = 0; i < name.size(); ++i)
            if (!name[i].isLetterOrNumber() && name[i] != QLatin1Char('-')) name[i] = QLatin1Char('_');
        const QString prefix = directory + QStringLiteral("/timeout-%1-%2").arg(name).arg(sequence);
        const QJsonObject state = snapshot(QStringLiteral("timeout"));
        QFile file(prefix + QStringLiteral(".json"));
        const QByteArray json = QJsonDocument(state).toJson();
        if (!file.open(QIODevice::WriteOnly) || file.write(json) != json.size())
            qWarning() << "Could not save command-search diagnostic state" << file.fileName();
        file.close();
        const auto capture = [&](QWidget *widget, const QString &suffix) {
            if (widget && !widget->grab().save(prefix + suffix + QStringLiteral(".png")))
                qWarning() << "Could not save command-search timeout screenshot" << prefix << suffix;
        };
        capture(owner, QStringLiteral("-owner"));
        if (owner) {
            int index = 0;
            for (auto *box : owner->findChildren<QMessageBox *>())
                capture(box, QStringLiteral("-dialog-%1").arg(++index));
        }
        qInfo() << "Command search timeout evidence" << prefix;
    }
};

void prepareSearchInput(QLineEdit *search)
{
    // 窗口实现与激活属于输入前置条件；确认可接收输入后才计量输入和命令的 2 秒上限。
    QWidget *owner = search->window();
    owner->activateWindow();
    if (!QTest::qWaitForWindowExposed(owner) || !QTest::qWaitForWindowActive(owner))
        qFatal("Command search input host did not become exposed and active");
    search->setFocus();
    if (!QTest::qWaitFor([&] { return search->isVisible() && search->isEnabled() && search->hasFocus(); }))
        qFatal("Command search input did not become ready");
}

SearchResult submitSearch(QLineEdit *search, const QString &query, QMessageBox::StandardButton answer,
                          bool escape = false, bool reenter = false,
                          const std::function<void()> &beforeAnswer = {},
                          SearchConfirmation confirmation = SearchConfirmation::Button,
                          Qt::Key searchKey = Qt::Key_Return, bool mouseSubmit = false)
{
    SearchResult result;
    SearchDiagnostics diagnostics(search, query);
    diagnostics.enter("prepare-input-host");
    prepareSearchInput(search);
    diagnostics.preparationMs = diagnostics.elapsed.elapsed();
    diagnostics.elapsed.restart();
    diagnostics.enter("input-host-ready");
    // 单独观察 Cocoa 的未命中用例；不响应事件，不改变原定时器或键鼠输入。
    class MissingDialogLifecycle final : public QObject {
    public:
        MissingDialogLifecycle(QWidget *owner, const QString &query, const QElapsedTimer &clock)
            : m_owner(owner), m_text(QStringLiteral("No command matches \"%1\".").arg(query.trimmed())),
              m_clock(clock) {}
    protected:
        bool eventFilter(QObject *target, QEvent *event) override
        {
            if (!m_owner)
                return false;
            if (event->type() == QEvent::Show) {
                auto *box = qobject_cast<QMessageBox *>(target);
                if (!m_show && matches(box)) {
                    m_show = true;
                    record("widget-show", box, box->windowHandle());
                }
                return false;
            }
            bool *seen = nullptr;
            const char *phase = nullptr;
            switch (event->type()) {
            case QEvent::Expose: seen = &m_expose; phase = "native-expose"; break;
            case QEvent::WindowActivate: seen = &m_activate; phase = "native-activate"; break;
            case QEvent::FocusIn: seen = &m_focus; phase = "native-focus-in"; break;
            default: return false;
            }
            auto *native = qobject_cast<QWindow *>(target);
            if (!native || *seen)
                return false;
            // 只比较已存在的句柄；不要调用 winId() 强制创建原生窗口。
            for (auto *box : m_owner->findChildren<QMessageBox *>(QString(), Qt::FindDirectChildrenOnly)) {
                if (matches(box) && box->windowHandle() == native) {
                    if (event->type() == QEvent::Expose && !native->isExposed())
                        return false;
                    *seen = true;
                    record(phase, box, native);
                    break;
                }
            }
            return false;
        }
    private:
        bool matches(QMessageBox *box) const
        {
            return box && box->parentWidget() == m_owner.data()
                && box->standardButtons() == QMessageBox::Ok && box->text() == m_text;
        }
        void record(const char *phase, QMessageBox *box, QWindow *native) const
        {
            qInfo().nospace() << "missing-dialog phase=" << phase << " ms=" << m_clock.elapsed()
                              << " modal=" << (QApplication::activeModalWidget() == box)
                              << " exposed=" << (native && native->isExposed())
                              << " nativeFocus=" << (native && QGuiApplication::focusWindow() == native);
        }
        QPointer<QWidget> m_owner;
        QString m_text;
        const QElapsedTimer &m_clock;
        bool m_show = false, m_expose = false, m_activate = false, m_focus = false;
    };
    MissingDialogLifecycle dialogLifecycle(search->window(), query, diagnostics.elapsed);
    if (QGuiApplication::platformName() == QStringLiteral("cocoa") && diagnostics.tag == QStringLiteral("missing"))
        qApp->installEventFilter(&dialogLifecycle);
    QTimer responder;
    QObject::connect(search, &QLineEdit::returnPressed, &responder, [&] {
        ++diagnostics.returnSignals;
        diagnostics.log(QStringLiteral("returnPressed"));
    });
    responder.setInterval(1);
    QObject::connect(&responder, &QTimer::timeout, [&] {
        ++diagnostics.timerTicks;
        QWidget *modal = QApplication::activeModalWidget();
        if (diagnostics.timerTicks == 1 || diagnostics.previousModal != modal) {
            diagnostics.previousModal = modal;
            diagnostics.log(QStringLiteral("modal-poll-change"));
        }
        auto *box = qobject_cast<QMessageBox *>(modal);
        if (!box) return;
        ++diagnostics.modalObservations;
        if (diagnostics.observedBox != box) {
            diagnostics.observedBox = box;
            QObject::connect(box, &QMessageBox::buttonClicked, &responder,
                             [&, observed = QPointer<QMessageBox>(box)](QAbstractButton *button) {
                ++diagnostics.buttonSignals;
                if (observed) diagnostics.lastButton = int(observed->standardButton(button));
                diagnostics.log(QStringLiteral("buttonClicked"));
            });
            QObject::connect(box, &QDialog::finished, &responder, [&](int resultCode) {
                ++diagnostics.finishedSignals;
                diagnostics.lastFinishedResult = resultCode;
                diagnostics.log(QStringLiteral("dialogFinished"));
            });
        }
        diagnostics.enter("modal-observed");
        // macOS 按平台规范忽略 QMessageBox 标题，仍严格校验拥有者、按钮与正文。
        // https://doc.qt.io/archives/qt-5.15/qmessagebox.html#setWindowTitle
        const auto buttons = answer == QMessageBox::Ok ? QMessageBox::StandardButtons(QMessageBox::Ok)
            : QMessageBox::StandardButtons(QMessageBox::Yes | QMessageBox::No);
        const bool expectedBody = buttons == QMessageBox::Ok
            ? (box->text() == QStringLiteral("No command matches \"%1\".").arg(query.trimmed())
               || box->text().startsWith(QStringLiteral("Matching commands:\n\n")))
            : (box->text().startsWith(QStringLiteral("Command: "))
               && box->text().endsWith(QStringLiteral("\n\nRun it now?")));
        if (box->parentWidget() != search->window() || box->standardButtons() != buttons || !expectedBody)
            qFatal("Unexpected command-search dialog: title=%s buttons=%x text=%s",
                   qPrintable(box->windowTitle()), int(box->standardButtons()), qPrintable(box->text()));
#ifndef Q_OS_MACOS
        if (box->windowTitle() != QStringLiteral("Command Search"))
            qFatal("Unexpected command-search title: %s", qPrintable(box->windowTitle()));
#endif
        // 一次请求只回应一次；先停轮询，避免嵌套事件处理重入，或反复重启 Escape 的按钮动画。
        responder.stop();
        ++result.dialogs; result.text = box->text(); result.format = box->textFormat();
        diagnostics.enter("modal-validated");
        if (reenter) {
            // 直接向后方控件发送嵌套输入，验证模态期间也不会重复打开确认框。
            diagnostics.enter("reentry-key");
            QTest::keyClick(search, Qt::Key_Return);
            diagnostics.enter("reentry-returned");
        }
        if (beforeAnswer) {
            diagnostics.enter("before-answer");
            beforeAnswer();
            diagnostics.enter("before-answer-returned");
        }
        ++diagnostics.responseAttempts;
        diagnostics.enter("answer");
        if (confirmation == SearchConfirmation::KeyboardYes) {
            FullKeyboardNavigation navigation;
            auto *no = box->button(QMessageBox::No), *yes = box->button(QMessageBox::Yes);
            box->activateWindow(); QCoreApplication::processEvents(); no->setFocus();
            for (int i = 0; i < 8 && !yes->hasFocus(); ++i)
                QTest::keyClick(QApplication::focusWidget() ? QApplication::focusWidget() : box, Qt::Key_Tab);
            if (!yes->hasFocus()) qFatal("Keyboard focus did not reach Yes");
            QTest::keyClick(yes, Qt::Key_Space);
        } else if (confirmation != SearchConfirmation::Button) {
            QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, QString(),
                            confirmation == SearchConfirmation::RepeatedReturn, 1);
            QApplication::sendEvent(box, &enter);
        }
        else if (escape) QTest::keyClick(box, Qt::Key_Escape);
        else box->button(answer)->click();
        ++diagnostics.responseReturns;
        diagnostics.enter("answer-returned");
    });
    // 从输入前起算 2 秒；PreciseTimer 不会像粗粒度计时器那样提前触发。
    QTimer::singleShot(2000, Qt::PreciseTimer, &responder, [&] {
        diagnostics.log(QStringLiteral("watchdog-expired"));
        diagnostics.saveTimeout();
        qFatal("Command search did not return");
    });
    responder.start();
    diagnostics.enter("focus-clear-type");
    search->setFocus(); search->clear(); QTest::keyClicks(search, query);
    diagnostics.enter("query-typed");
    if (mouseSubmit) {
        const auto buttons = search->findChildren<QAbstractButton *>();
        if (buttons.size() != 1 || !buttons.first()->isVisible()) qFatal("Expected visible search button");
        diagnostics.enter("submit-mouse");
        QTest::mouseClick(buttons.first(), Qt::LeftButton);
    } else {
        diagnostics.enter("submit-key");
        QTest::keyClick(search, searchKey);
    }
    diagnostics.enter("submit-returned");
    diagnostics.enter("process-events");
    QCoreApplication::processEvents();
    diagnostics.enter("events-returned");
    responder.stop();
    diagnostics.enter("complete");
    return result;
}

double contrast(const QColor &a, const QColor &b)
{
    const auto luminance = [](const QColor &color) {
        const auto linear = [](double value) {
            return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
        };
        return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF())
                + 0.0722 * linear(color.blueF());
    };
    const double x = luminance(a), y = luminance(b);
    return (qMax(x, y) + 0.05) / (qMin(x, y) + 0.05);
}

QColor tabBackground(QTabBar *tabs, int index)
{
    const QPixmap image = tabs->window()->grab();
    const QPoint origin = tabs->mapTo(tabs->window(), tabs->tabRect(index).topLeft() + QPoint(4, 4));
    return image.toImage().pixelColor(origin * image.devicePixelRatio());
}

// QStyleSheetStyle 将实际文字及解析后的颜色交给原生样式 drawItemText。
// 只记录并原样转发；继续使用真实栅格引擎，支持 macOS 的原生焦点绘制。
class TabTextPaintStyle : public QProxyStyle
{
public:
    explicit TabTextPaintStyle(QStyle *nativeStyle) : QProxyStyle(nativeStyle) {}
    QString label;
    mutable QList<QColor> colors;
    void drawItemText(QPainter *painter, const QRect &rect, int flags,
                      const QPalette &palette, bool enabled, const QString &text,
                      QPalette::ColorRole role = QPalette::NoRole) const override
    {
        if (text == label)
            colors.append(role == QPalette::NoRole ? painter->pen().color()
                          : palette.color(enabled ? QPalette::Normal : QPalette::Disabled, role));
        QProxyStyle::drawItemText(painter, rect, flags, palette, enabled, text, role);
    }
};

// WCAG 1.4.3 比较指定的前景/背景色，不把抗锯齿造成的混色当作前景色：
// https://www.w3.org/WAI/WCAG22/Understanding/contrast-minimum.html
// 同时保留真实栅格的文字证据，排除边框及选中/焦点标记。
void verifyTabPixels(QTabBar *tabs, int index, const QColor &paletteForeground, const QColor &background)
{
    // 产品样式表使用 QColor::name() 的默认 HexRgb，指定色因此是不透明 RGB；
    // macOS 原生 Text 常含 alpha，不能把输入调色板 alpha 当作 CSS 绘制契约。
    const QColor foreground = QColor::fromRgb(paletteForeground.rgb());
    const QImage before = tabs->grab().toImage();
    const QFont font = tabs->font();
    QList<QRect> rectangles;
    for (int i = 0; i < tabs->count(); ++i) rectangles << tabs->tabRect(i);
    QVERIFY(!tabs->testAttribute(Qt::WA_SetStyle));
    QStyle *native = QStyleFactory::create(QApplication::style()->objectName());
    QVERIFY2(native, "The current native style must be available; no substitute style is allowed");
    TabTextPaintStyle probe(native);
    probe.label = tabs->tabText(index);
    struct RestoreStyle {
        QTabBar *tabs;
        ~RestoreStyle() { if (tabs) tabs->setStyle(nullptr); }
    } restore{tabs};
    tabs->setStyle(&probe);
    const QImage observed = tabs->grab().toImage();
    QCOMPARE(observed, before);
    QCOMPARE(tabs->font(), font);
    for (int i = 0; i < tabs->count(); ++i) QCOMPARE(tabs->tabRect(i), rectangles[i]);
    tabs->setStyle(nullptr);
    restore.tabs = nullptr;
    QCOMPARE(tabs->grab().toImage(), before);
    QVERIFY(!tabs->testAttribute(Qt::WA_SetStyle));
    QVERIFY2(!probe.colors.isEmpty(), qPrintable("No full text paint for " + tabs->tabText(index)));
    for (const QColor &painted : probe.colors) {
        QCOMPARE(painted.rgba(), foreground.rgba());
        QVERIFY2(contrast(painted, background) >= 4.5,
                 qPrintable(QStringLiteral("%1: foreground/background contrast %2:1 is below 4.5:1")
                            .arg(tabs->tabText(index)).arg(contrast(painted, background))));
    }
    // 抓取完整窗口，以用户实际看到的背景测量透明标签，
    // 避免把空的透明位图误当作标签背景。
    const QPixmap pixmap = tabs->window()->grab();
    const QImage image = pixmap.toImage();
    const qreal scale = pixmap.devicePixelRatio();
    const QRect tab = tabs->tabRect(index).translated(tabs->mapTo(tabs->window(), QPoint()));
    QCOMPARE(image.pixelColor((tab.left() + 4) * scale, (tab.top() + 4) * scale).rgba(), background.rgba());
    const QRect text = tab.adjusted(10, 5, -10, -5);
    int glyphPixels = 0;
    double bestContrast = 1;
    for (int y = text.top() * scale; y <= text.bottom() * scale; ++y) {
        for (int x = text.left() * scale; x <= text.right() * scale; ++x) {
            const QColor pixel = image.pixelColor(x, y);
            const double ratio = contrast(pixel, background);
            bestContrast = qMax(bestContrast, ratio);
            if (qAbs(pixel.red() - foreground.red()) < 32
                && qAbs(pixel.green() - foreground.green()) < 32
                && qAbs(pixel.blue() - foreground.blue()) < 32)
                ++glyphPixels;
        }
    }
    QVERIFY2(glyphPixels >= 3,
             qPrintable(QStringLiteral("%1: only %2 foreground glyph pixels, best raster contrast %3:1")
                        .arg(tabs->tabText(index)).arg(glyphPixels).arg(bestContrast)));
}
}

class AppIntegrationTests : public QObject {
    Q_OBJECT
private:
    QTemporaryDir m_settings;
    QString m_oldOrganization;
    QString m_oldApplication;
    Qt::TabFocusBehavior m_tabFocusBehavior;

private slots:
    void initTestCase()
    {
        QVERIFY(m_settings.isValid());
        m_oldOrganization = QCoreApplication::organizationName();
        m_oldApplication = QCoreApplication::applicationName();
        QCoreApplication::setOrganizationName(QStringLiteral("LqCompareIntegrationTests"));
        QCoreApplication::setApplicationName(QStringLiteral("IsolatedApplication"));
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settings.path());
        QStandardPaths::setTestModeEnabled(true);
        QSettings settings;
        QVERIFY(settings.fileName().startsWith(m_settings.path()));
    }
    void init()
    {
        m_tabFocusBehavior = QGuiApplication::styleHints()->tabFocusBehavior();
        CommandRegistry::instance().clear();
        QSettings settings;
        settings.clear();
        settings.sync();
    }
    void cleanup()
    {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
        QVERIFY(!QApplication::activeModalWidget());
        QCOMPARE(QGuiApplication::styleHints()->tabFocusBehavior(), m_tabFocusBehavior);
        CommandRegistry::instance().clear();
    }
    void cleanupTestCase()
    {
        QCoreApplication::setOrganizationName(m_oldOrganization);
        QCoreApplication::setApplicationName(m_oldApplication);
    }

    void waitExitDoesNotDiscardReopenedSession_data()
    {
        QTest::addColumn<int>("mode"); // 0 compare, 1 unsaved merge, 2 saved merge, 3 non-wait
        QTest::addColumn<bool>("reopen");
        QTest::newRow("compare-empty") << 0 << false;
        QTest::newRow("compare-reopened") << 0 << true;
        QTest::newRow("unsaved-merge-empty") << 1 << false;
        QTest::newRow("unsaved-merge-reopened") << 1 << true;
        QTest::newRow("saved-merge-empty") << 2 << false;
        QTest::newRow("saved-merge-reopened") << 2 << true;
        QTest::newRow("ordinary-reopened") << 3 << true;
    }

    void waitExitDoesNotDiscardReopenedSession()
    {
        QFETCH(int, mode);
        QFETCH(bool, reopen);
        // Wait mode intentionally exits QApplication, not merely a dialog's
        // nested loop. Use a fresh test process per case so that an actual
        // application event-loop exit cannot interfere with the other tests.
        const auto childFlag = QByteArrayLiteral("LQCOMPARE_TEST_WAIT_EXIT_CHILD");
        if (!qEnvironmentVariableIsSet(childFlag.constData())) {
            QProcess child;
            QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
            environment.insert(QString::fromLatin1(childFlag), QStringLiteral("1"));
            child.setProcessEnvironment(environment);
            child.setProcessChannelMode(QProcess::MergedChannels);
            child.start(QCoreApplication::applicationFilePath(),
                {QStringLiteral("waitExitDoesNotDiscardReopenedSession:") + QString::fromLatin1(QTest::currentDataTag())});
            QVERIFY2(child.waitForStarted(10000), qPrintable(child.errorString()));
            if (!child.waitForFinished(25000)) {
                child.kill();
                child.waitForFinished(5000);
                QFAIL("Wait-mode child failed to finish its real application event loop");
            }
            QCOMPARE(child.exitStatus(), QProcess::NormalExit);
            QVERIFY2(child.exitCode() == 0, child.readAll().constData());
            return;
        }

        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto left = directory.filePath(QStringLiteral("left.txt"));
        const auto right = directory.filePath(QStringLiteral("right.txt"));
        const auto base = directory.filePath(QStringLiteral("ancestor.txt"));
        const auto output = directory.filePath(QStringLiteral("merged.txt"));
        const auto newLeft = directory.filePath(QStringLiteral("new-left.txt"));
        const auto newRight = directory.filePath(QStringLiteral("new-right.txt"));
        const QByteArray sourceLeft("shared change\n"), sourceRight("shared change\n");
        const QByteArray sourceBase("ancestor\n"), replacementLeft("new left\n"), replacementRight("new right\n");
        writeFile(left, sourceLeft);
        writeFile(right, sourceRight);
        writeFile(base, sourceBase);
        writeFile(newLeft, replacementLeft);
        writeFile(newRight, replacementRight);

        const bool merge = mode == 1 || mode == 2;
        QStringList arguments{QStringLiteral("--left=") + left, QStringLiteral("--right=") + right,
                              merge ? QStringLiteral("--type=text-merge") : QStringLiteral("--type=text")};
        if (mode != 3) arguments.append(QStringLiteral("--wait"));
        if (merge) arguments.append({QStringLiteral("--base=") + base, QStringLiteral("--output=") + output});
        const auto request = Cli::parse(arguments);
        QVERIFY2(request.ok(), qPrintable(request.error));
        QCOMPARE(request.request.wait, mode != 3);
        QVERIFY(!Cli::requiresHeadless(request.request));
        const auto replacementRequest = Cli::parse({QStringLiteral("--type=text"),
            QStringLiteral("--left=") + newLeft, QStringLiteral("--right=") + newRight});
        QVERIFY(replacementRequest.ok());

        // These are the same MainWindow calls made by the production CLI
        // startup, with real sessions and files rather than mocked signals.
        MainWindow window;
        auto *area = sessions(window);
        QVERIFY(area);
        if (request.request.wait)
            window.configureWaitMode(request.request.sessionType == QLatin1String("text-merge")
                || !request.request.base.isEmpty() || !request.request.output.isEmpty());
        window.show();
        QVERIFY(window.openRequest(request.request));
        QCOMPARE(area->sessionCount(), 1);
        if (merge) {
            auto *mergeSession = qobject_cast<TextMergeSession *>(area->currentSession());
            QVERIFY(mergeSession && mergeSession->unresolvedCount() == 0);
            if (mode == 2) {
                QString error;
                QVERIFY2(mergeSession->save(&error), qPrintable(error));
                QVERIFY(mergeSession->hasSavedOutput());
            } else {
                QVERIFY(!mergeSession->hasSavedOutput());
            }
        }

        const QString edited = QStringLiteral("unsaved replacement\n");
        QPointer<TextCompareSession> replacement;
        bool firstClosed = false, newOpened = false, newEdited = false;
        bool checkpointRan = false, replacementPreserved = false, vetoed = false, finalClosed = false;
        int confirmations = 0;
        QTimer watchdog;
        watchdog.setSingleShot(true);
        QObject::connect(&watchdog, &QTimer::timeout, &window, [] { QCoreApplication::exit(99); });
        watchdog.start(10000);
        QTimer::singleShot(0, &window, [&] {
            firstClosed = area->closeSession(area->currentIndex());
            if (!firstClosed || area->sessionCount() != 0) {
                QCoreApplication::exit(98);
                return;
            }
            if (!reopen) return; // legitimate wait completion
            // The wait callback is already queued. Open and edit a different
            // session BEFORE control returns to the application's event loop.
            newOpened = window.openRequest(replacementRequest.request);
            replacement = qobject_cast<TextCompareSession *>(area->currentSession());
            newEdited = replacement && replacement->setText(false, edited) && replacement->isDirty();
            if (!newOpened || !newEdited) {
                QCoreApplication::exit(98);
                return;
            }
            // Give queued zero-time callbacks a full turn to execute. On the
            // old code the application exits before this checkpoint.
            QTimer::singleShot(150, &window, [&] {
                checkpointRan = true;
                replacementPreserved = replacement && area->currentSession() == replacement.data()
                    && area->sessionCount() == 1 && replacement->isDirty()
                    && replacement->rightDocument().normalizedText() == edited;
                area->setClosePrompt([&](CompareSession *session) {
                    if (session == replacement.data()) ++confirmations;
                    return SessionArea::CloseChoice::Cancel;
                });
                vetoed = !window.close() && area->sessionCount() == 1
                    && replacement && replacement->isDirty();
                area->setClosePrompt([&](CompareSession *session) {
                    if (session == replacement.data()) ++confirmations;
                    return SessionArea::CloseChoice::Discard;
                });
                finalClosed = area->closeSession(area->currentIndex());
                // A normal non-wait window stays alive even when all tabs
                // close; end that control explicitly, not through wait mode.
                if (mode == 3) QTimer::singleShot(100, &window, [] { QCoreApplication::exit(23); });
            });
        });
        const int code = QApplication::exec();
        watchdog.stop();
        QVERIFY(firstClosed);
        if (reopen) {
            QVERIFY(newOpened && newEdited);
            QVERIFY2(checkpointRan, "Wait mode exited while a newly opened dirty session was still present");
            QVERIFY(replacementPreserved);
            QVERIFY(vetoed && finalClosed);
            QCOMPARE(confirmations, 2);
        }
        QCOMPARE(area->sessionCount(), 0);
        QCOMPARE(code, mode == 1 ? 1 : mode == 3 ? 23 : 0);
        QCOMPARE(readFile(left), sourceLeft);
        QCOMPARE(readFile(right), sourceRight);
        QCOMPARE(readFile(base), sourceBase);
        QCOMPARE(readFile(newLeft), replacementLeft);
        QCOMPARE(readFile(newRight), replacementRight);
        if (mode == 2) QCOMPARE(readFile(output), sourceLeft);
        else QVERIFY(!QFile::exists(output));
    }

    void closeBatchRequiresCurrentUnsavedApproval_data()
    {
        QTest::addColumn<int>("scenario");
        QTest::newRow("clean-earlier-tab-edited") << 0;
        QTest::newRow("saved-earlier-tab-edited") << 1;
        QTest::newRow("discarded-earlier-tab-edited") << 2;
        QTest::newRow("normal-save-discard") << 3;
        QTest::newRow("save-then-cancel") << 4;
        QTest::newRow("discard-with-benign-rule-and-navigation") << 5;
        QTest::newRow("new-edit-during-own-save-prompt") << 6;
        QTest::newRow("new-edit-during-own-discard-prompt") << 7;
        QTest::newRow("independently-saved-during-later-prompt") << 8;
    }

    void closeBatchRequiresCurrentUnsavedApproval()
    {
        QFETCH(int, scenario);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto aLeft = directory.filePath(QStringLiteral("a-left.txt"));
        const auto aRight = directory.filePath(QStringLiteral("a-right.txt"));
        const auto bLeft = directory.filePath(QStringLiteral("b-left.txt"));
        const auto bRight = directory.filePath(QStringLiteral("b-right.txt"));
        const QByteArray originalALeft("A left\n"), originalARight("A right\n");
        const QByteArray originalBLeft("B left\n"), originalBRight("B right\n");
        const QByteArray approvedA("A originally approved edit\n");
        const QByteArray newA("A new unapproved edit\n");
        writeFile(aLeft, originalALeft);
        writeFile(aRight, originalARight);
        writeFile(bLeft, originalBLeft);
        writeFile(bRight, originalBRight);
        MainWindow window;
        window.show();
        auto *area = sessions(window);
        QVERIFY(area);
        QPointer<TextCompareSession> first = qobject_cast<TextCompareSession *>(
            window.openComparison(QStringLiteral("text"), aLeft, aRight));
        QPointer<TextCompareSession> second = qobject_cast<TextCompareSession *>(
            window.openComparison(QStringLiteral("text"), bLeft, bRight));
        QVERIFY(first && second);
        if (scenario != 0) QVERIFY(first->setText(false, QString::fromUtf8(approvedA)));
        QVERIFY(second->setText(false, QStringLiteral("B unsaved\n")));
        QCOMPARE(first->isDirty(), scenario != 0);
        QVERIFY(second->isDirty());

        const bool mutateBeforeAnswer = scenario == 6 || scenario == 7;
        const bool mutateEarlier = scenario <= 2;
        const bool shouldAbort = mutateBeforeAnswer || mutateEarlier;
        const bool firstSave = scenario == 1 || scenario == 3 || scenario == 4 || scenario == 6;
        const QByteArray expectedADisk = scenario == 1 || scenario == 3 || scenario == 4 || scenario == 8
            ? approvedA : originalARight;
        const QString aTitle = first->title(), bTitle = second->title();
        QSignalSpy errors(area, &SessionArea::errorReported);
        QStringList prompts;
        QPointer<QMessageBox> previous;
        bool edited = false, independentSave = false, timedOut = false, unexpectedPrompt = false;
        QElapsedTimer elapsed;
        elapsed.start();
        QTimer poll;
        poll.setInterval(5);
        QObject::connect(&poll, &QTimer::timeout, &window, [&] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box) box = window.findChild<QMessageBox *>();
            if (!box || !box->isVisible()) return;
            if (elapsed.elapsed() >= 10000) {
                timedOut = true;
                box->done(QMessageBox::Cancel);
                return;
            }
            if (box == previous.data()) return;
            previous = box;
            const QString question = box->text();
            int response = QMessageBox::Cancel;
            if (question.contains(aTitle)) {
                prompts << QStringLiteral("A");
                if (mutateBeforeAnswer)
                    edited = first && first->setText(false, QString::fromUtf8(newA)) && first->isDirty();
                response = firstSave ? QMessageBox::Save : QMessageBox::Discard;
            } else if (question.contains(bTitle)) {
                prompts << QStringLiteral("B");
                if (mutateEarlier)
                    edited = first && first->setText(false, QString::fromUtf8(newA)) && first->isDirty();
                if (scenario == 5) {
                    first->nextDifference();
                    auto options = first->comparisonOptions();
                    options.ignoreCase = !options.ignoreCase;
                    first->setComparisonOptions(options); // purely changes comparison, not unsaved bytes
                    first->setStatusText(QStringLiteral("navigation only"));
                }
                if (scenario == 8) independentSave = first && first->save();
                response = scenario == 4 ? QMessageBox::Cancel : QMessageBox::Discard;
            } else {
                unexpectedPrompt = true;
            }
            if (previous) previous->done(response);
        });
        poll.start();
        const bool closed = window.close(); // actual MainWindow closeEvent and real modal prompts
        poll.stop();
        QVERIFY(!timedOut && !unexpectedPrompt);
        const QStringList expectedPrompts = mutateBeforeAnswer ? QStringList{QStringLiteral("A")}
            : scenario == 0 ? QStringList{QStringLiteral("B")}
            : QStringList{QStringLiteral("A"), QStringLiteral("B")};
        QCOMPARE(prompts, expectedPrompts);
        if (shouldAbort) {
            QVERIFY(edited);
            QVERIFY(!closed && window.isVisible());
            QCOMPARE(area->sessionCount(), 2);
            QVERIFY(first && first->isDirty() && first->state() == CompareSession::State::Open);
            QVERIFY(second && second->isDirty() && second->state() == CompareSession::State::Open);
            QCOMPARE(first->rightDocument().normalizedText(), QString::fromUtf8(newA));
            QCOMPARE(errors.count(), 1);
        } else if (scenario == 4) {
            QVERIFY(!closed && window.isVisible());
            QCOMPARE(area->sessionCount(), 2);
            QVERIFY(first && !first->isDirty() && second && second->isDirty());
            QCOMPARE(errors.count(), 0);
        } else {
            QVERIFY(closed);
            QCOMPARE(area->sessionCount(), 0);
            QCOMPARE(errors.count(), 0);
        }
        if (scenario == 8) QVERIFY(independentSave);
        QCOMPARE(readFile(aLeft), originalALeft);
        QCOMPARE(readFile(aRight), expectedADisk);
        QCOMPARE(readFile(bLeft), originalBLeft);
        QCOMPARE(readFile(bRight), originalBRight);
    }

    void folderMergeCloseApprovalTracksLaterManualDecision()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        Cli::Request request;
        request.sessionType = QStringLiteral("folder-merge");
        request.base = directory.filePath(QStringLiteral("base"));
        request.left = directory.filePath(QStringLiteral("left"));
        request.right = directory.filePath(QStringLiteral("right"));
        request.output = directory.filePath(QStringLiteral("output"));
        const QString file = QStringLiteral("/conflict.txt");
        for (const QString &path : {request.base, request.left, request.right}) QVERIFY(QDir().mkpath(path));
        writeFile(request.base + file, "ancestor\n");
        writeFile(request.left + file, "left\n");
        writeFile(request.right + file, "right\n");
        const QString otherLeft = directory.filePath(QStringLiteral("other-left.txt"));
        const QString otherRight = directory.filePath(QStringLiteral("other-right.txt"));
        writeFile(otherLeft, "other left\n");
        writeFile(otherRight, "other right\n");

        MainWindow window;
        window.show();
        auto *area = sessions(window);
        QVERIFY(window.openRequest(request));
        QPointer<FolderMergeSession> folder = qobject_cast<FolderMergeSession *>(area->currentSession());
        QVERIFY(folder);
        QTRY_VERIFY_WITH_TIMEOUT(!folder->isScanning(), 5000);
        QVERIFY(folder->plan().complete);
        QVERIFY(folder->setDecision(QStringLiteral("conflict.txt"), FolderMerge::Decision::TakeLeft));
        QVERIFY(folder->isDirty() && !folder->canSave());
        QPointer<TextCompareSession> other = qobject_cast<TextCompareSession *>(
            window.openComparison(QStringLiteral("text"), otherLeft, otherRight));
        QVERIFY(other && other->setText(false, QStringLiteral("unsaved other\n")));

        QSignalSpy errors(area, &SessionArea::errorReported);
        bool updated = false;
        int prompts = 0;
        area->setClosePrompt([&](CompareSession *session) {
            ++prompts;
            if (session == other.data()) {
                updated = folder && folder->setDecision(QStringLiteral("conflict.txt"), FolderMerge::Decision::TakeRight);
            }
            return SessionArea::CloseChoice::Discard;
        });
        QVERIFY(!window.close());
        QVERIFY(updated);
        QCOMPARE(prompts, 2);
        QCOMPARE(area->sessionCount(), 2);
        QVERIFY(folder && folder->isDirty() && other && other->isDirty());
        QCOMPARE(folder->plan().find(QStringLiteral("conflict.txt"))->decision, FolderMerge::Decision::TakeRight);
        QCOMPARE(errors.count(), 1);
        QCOMPARE(readFile(request.base + file), QByteArray("ancestor\n"));
        QCOMPARE(readFile(request.left + file), QByteArray("left\n"));
        QCOMPARE(readFile(request.right + file), QByteArray("right\n"));
        QCOMPARE(readFile(otherLeft), QByteArray("other left\n"));
        QCOMPARE(readFile(otherRight), QByteArray("other right\n"));
        QVERIFY(!QFileInfo::exists(request.output));
    }

    void saveOnlyCommitsAuthorizedRevision_data()
    {
        QTest::addColumn<int>("scenario");
        QTest::newRow("normal-left") << 0;
        QTest::newRow("normal-both") << 1;
        QTest::newRow("benign-rule-refresh") << 2;
        QTest::newRow("left-new-edit-after-commit") << 3;
        QTest::newRow("right-new-edit-after-commit") << 4;
        QTest::newRow("both-left-new-edit") << 5;
        QTest::newRow("both-right-new-edit") << 6;
        QTest::newRow("new-right-during-left-save") << 7;
        QTest::newRow("modified-right-during-left-save") << 8;
        QTest::newRow("merge-edit-on-saved-status") << 9;
        QTest::newRow("merge-edit-on-final-clean-signal") << 10;
        QTest::newRow("partial-right-write-failure") << 11;
        QTest::newRow("save-one-side-while-other-dirty") << 12;
    }

    void saveOnlyCommitsAuthorizedRevision()
    {
        QFETCH(int, scenario);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto left = directory.filePath(QStringLiteral("left.txt"));
        const auto right = directory.filePath(QStringLiteral("right.txt"));
        const auto base = directory.filePath(QStringLiteral("base.txt"));
        const auto output = directory.filePath(QStringLiteral("output.txt"));
        const QByteArray originalLeft("old left\n"), originalRight("old right\n"), originalBase("old base\n");
        const QByteArray approvedLeft("approved left\n"), approvedRight("approved right\n");
        const QByteArray approvedMerge("approved merged\n"), latest("new unapproved edit\n");
        writeFile(left, originalLeft);
        writeFile(right, originalRight);
        writeFile(base, originalBase);

        const bool merge = scenario == 9 || scenario == 10;
        const bool rightOnly = scenario == 4;
        const bool both = scenario == 1 || scenario == 2 || scenario == 5 || scenario == 6
                       || scenario == 8 || scenario == 11 || scenario == 12;
        const bool mutation = scenario >= 3 && scenario <= 10;
        const bool targetLeft = scenario == 3 || scenario == 5;
        MainWindow window;
        window.show();
        auto *area = sessions(window);
        Cli::Request request;
        request.sessionType = merge ? QStringLiteral("text-merge") : QStringLiteral("text");
        request.left = left;
        request.right = right;
        if (merge) { request.base = base; request.output = output; }
        QVERIFY(window.openRequest(request));
        QPointer<CompareSession> session = area->currentSession();
        QVERIFY(session);
        auto *text = qobject_cast<TextCompareSession *>(session.data());
        auto *merged = qobject_cast<TextMergeSession *>(session.data());
        if (merge) {
            QVERIFY(merged && merged->unresolvedCount() == 1);
            QVERIFY(merged->resolveCurrent(Merge::Resolution::Left));
            QVERIFY(merged->setOutputText(QString::fromUtf8(approvedMerge)));
        } else {
            QVERIFY(text);
            if (!rightOnly) QVERIFY(text->setText(true, QString::fromUtf8(approvedLeft)));
            if (both || rightOnly) QVERIFY(text->setText(false, QString::fromUtf8(approvedRight)));
        }
        QVERIFY(session->isDirty() && session->canSave());

        bool observerRan = false, editAccepted = false;
        QSignalSpy errors(session.data(), &CompareSession::errorReported);
        if (merge) {
            const auto editAfterCommit = [&] {
                if (observerRan || readFile(output) != approvedMerge) return;
                observerRan = true;
                editAccepted = merged->setOutputText(QString::fromUtf8(latest));
            };
            if (scenario == 9)
                QObject::connect(merged, &CompareSession::statusTextChanged, &window, editAfterCommit);
            else
                QObject::connect(merged, &CompareSession::dirtyChanged, &window, [=](bool dirty) {
                    if (!dirty) editAfterCommit();
                });
        } else if (mutation || scenario == 2) {
            QObject::connect(text, &TextCompareSession::comparisonChanged, &window, [&] {
                if (observerRan) return;
                const bool afterRight = rightOnly || scenario == 6;
                if (afterRight) {
                    if (readFile(right) != approvedRight || text->rightDocument().isModified()) return;
                } else if (readFile(left) != approvedLeft || text->leftDocument().isModified()) return;
                observerRan = true;
                if (scenario == 2) {
                    auto options = text->comparisonOptions();
                    options.ignoreCase = !options.ignoreCase;
                    text->setComparisonOptions(options);
                    editAccepted = true;
                } else {
                    editAccepted = text->setText(targetLeft, QString::fromUtf8(latest));
                }
            });
        }

        // Force a real post-preflight failure when possible: unchanged,
        // readable right source, but atomic replacement is not writable.
        struct PermissionRestore {
            QString path;
            QFileDevice::Permissions original;
            ~PermissionRestore() { if (!path.isEmpty()) QFile::setPermissions(path, original); }
        } permissions;
        if (scenario == 11) {
            permissions.path = right;
            permissions.original = QFile::permissions(right);
            const auto writable = QFileDevice::WriteOwner | QFileDevice::WriteUser
                | QFileDevice::WriteGroup | QFileDevice::WriteOther;
            if (!QFile::setPermissions(right, permissions.original & ~writable)
                || QFileInfo(right).isWritable())
                QSKIP("The test filesystem does not enforce a read-only right source.");
            QString error;
            QVERIFY2(text->rightDocument().checkUnchangedOnDisk(&error), qPrintable(error));
        }

        const quint64 revision = session->dirtyRevision();
        if (scenario == 12) QVERIFY(text->saveSide(true));
        else QVERIFY(CommandRegistry::instance().trigger(QStringLiteral("file.save")));
        if (scenario == 11) {
            QVERIFY(QFile::setPermissions(right, permissions.original));
            permissions.path.clear();
        }

        // The first operation must never write the observer's newer data.
        QCOMPARE(readFile(base), originalBase);
        if (merge) {
            QCOMPARE(readFile(left), originalLeft);
            QCOMPARE(readFile(right), originalRight);
            QCOMPARE(readFile(output), approvedMerge);
        } else {
            QCOMPARE(readFile(left), rightOnly ? originalLeft : approvedLeft);
            // The authorized right edit is committed in a two-sided save
            // before any post-write notification may change its live buffer.
            QCOMPARE(readFile(right), (both && scenario != 11 && scenario != 12) || rightOnly
                ? approvedRight : originalRight);
            QVERIFY(!QFileInfo::exists(output));
        }
        const bool pending = mutation || scenario == 11 || scenario == 12;
        if (mutation) {
            QVERIFY(observerRan && editAccepted);
            QVERIFY(session->isDirty() && session->canSave());
            if (merge) QCOMPARE(merged->outputText(), QString::fromUtf8(latest));
            else {
                const auto &document = targetLeft ? text->leftDocument() : text->rightDocument();
                QVERIFY(document.isModified());
                QCOMPARE(document.normalizedText(), QString::fromUtf8(latest));
            }
            QCOMPARE(errors.count(), 1); // approved data saved; new data still needs explicit Save
        } else if (scenario == 11) {
            QVERIFY(session->isDirty() && text->rightDocument().isModified());
            QVERIFY(!text->leftDocument().isModified());
            QCOMPARE(errors.count(), 1);
        } else if (scenario == 12) {
            QVERIFY(session->isDirty() && text->rightDocument().isModified());
            QVERIFY(!text->leftDocument().isModified());
            QCOMPARE(session->dirtyRevision(), revision);
            QCOMPARE(errors.count(), 0);
        } else {
            QVERIFY(!session->isDirty() && !session->canSave());
            QCOMPARE(errors.count(), 0);
            if (scenario == 2) QVERIFY(observerRan && editAccepted);
        }

        int closePrompts = 0;
        area->setClosePrompt([&](CompareSession *) {
            ++closePrompts;
            return SessionArea::CloseChoice::Cancel;
        });
        QCOMPARE(window.close(), !pending);
        QCOMPARE(closePrompts, pending ? 1 : 0);
        if (pending) {
            QVERIFY(session && session->isDirty() && area->sessionCount() == 1);
            // A second, explicit user Save is allowed to write the new revision.
            const int oldErrors = errors.count();
            QVERIFY(CommandRegistry::instance().trigger(QStringLiteral("file.save")));
            QCOMPARE(errors.count(), oldErrors);
            QVERIFY(!session->isDirty());
            if (merge) QCOMPARE(readFile(output), latest);
            else {
                QCOMPARE(readFile(left), mutation && targetLeft ? latest : (rightOnly ? originalLeft : approvedLeft));
                QCOMPARE(readFile(right), mutation && !targetLeft ? latest
                    : (both || rightOnly ? approvedRight : originalRight));
            }
            QCOMPARE(closePrompts, 1);
            QVERIFY(window.close());
            QCOMPARE(closePrompts, 1);
        }
    }

    void reloadConfirmationRequiresOriginalCurrentApproval_data()
    {
        QTest::addColumn<int>("scenario");
        QTest::newRow("stale-save") << 0;
        QTest::newRow("stale-discard") << 1;
        QTest::newRow("stale-cancel") << 2;
        QTest::newRow("normal-save") << 3;
        QTest::newRow("normal-discard") << 4;
        QTest::newRow("normal-cancel") << 5;
        QTest::newRow("rule-only-discard") << 6;
        QTest::newRow("detached-save-with-replacement") << 7;
        QTest::newRow("detached-discard-with-replacement") << 8;
        QTest::newRow("background-original-save") << 9;
        QTest::newRow("background-original-discard") << 10;
        QTest::newRow("new-edit-during-approved-save") << 11;
        QTest::newRow("new-edit-on-discard-clean-signal") << 12;
        QTest::newRow("closed-original-save") << 13;
        QTest::newRow("closed-original-discard") << 14;
        QTest::newRow("independently-cleaned-save") << 15;
        QTest::newRow("independently-cleaned-discard") << 16;
    }

    void reloadConfirmationRequiresOriginalCurrentApproval()
    {
        QFETCH(int, scenario);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto left = directory.filePath(QStringLiteral("left.txt"));
        const auto right = directory.filePath(QStringLiteral("right.txt"));
        const auto newDir = directory.filePath(QStringLiteral("replacement"));
        QVERIFY(QDir().mkpath(newDir));
        const auto otherLeft = newDir + QStringLiteral("/left.txt");
        const auto otherRight = newDir + QStringLiteral("/right.txt");
        const QByteArray leftBytes("A left\n"), rightBytes("A right\n");
        const QByteArray approved("A originally reviewed edit\n"), newer("A newer unreviewed edit\n");
        const QByteArray otherLeftBytes("B left\n"), otherRightBytes("B right\n");
        const QByteArray otherEdit("B unsaved edit\n");
        const QByteArray externallyUpdated("A independently updated on disk\n");
        writeFile(left, leftBytes);
        writeFile(right, rightBytes);
        writeFile(otherLeft, otherLeftBytes);
        writeFile(otherRight, otherRightBytes);

        // Keep a logically closed test session alive for the stale-closed
        // controls, so even the baseline fails by a wrong action/error, not
        // by dereferencing freed memory.
        class RetainClosedSession : public QObject {
            bool eventFilter(QObject *, QEvent *event) override
            {
                return event->type() == QEvent::DeferredDelete;
            }
        } retain;
        MainWindow window;
        window.show();
        auto *area = sessions(window);
        QPointer<TextCompareSession> original = qobject_cast<TextCompareSession *>(
            window.openComparison(QStringLiteral("text"), left, right));
        QVERIFY(original && original->setText(false, QString::fromUtf8(approved)));
        QVERIFY(original->isDirty());
        const bool staleEdit = scenario <= 2;
        const bool detached = scenario == 7 || scenario == 8;
        const bool background = scenario == 9 || scenario == 10;
        const bool closed = scenario == 13 || scenario == 14;
        const bool saveEdit = scenario == 11;
        const bool discardEdit = scenario == 12;
        const bool independentlyCleaned = scenario == 15 || scenario == 16;
        const bool saveChoice = scenario == 0 || scenario == 3 || scenario == 7
                             || scenario == 9 || saveEdit || scenario == 13 || scenario == 15;
        const bool cancelChoice = scenario == 2 || scenario == 5;
        const auto answer = cancelChoice ? QMessageBox::Cancel : saveChoice ? QMessageBox::Save : QMessageBox::Discard;
        const QString title = original->title();
        if (closed) original->installEventFilter(&retain);
        QSignalSpy originalErrors(original.data(), &CompareSession::errorReported);
        QPointer<TextCompareSession> replacement;
        const auto openOther = [&] {
            replacement = qobject_cast<TextCompareSession *>(
                window.openComparison(QStringLiteral("text"), otherLeft, otherRight));
            return replacement && replacement->title() == title
                && replacement->setText(false, QString::fromUtf8(otherEdit));
        };
        if (background) {
            QVERIFY(openOther());
            area->setCurrentWidget(original->widget());
        }

        bool observerEdited = false;
        if (saveEdit) {
            QObject::connect(original.data(), &TextCompareSession::comparisonChanged, &window, [&] {
                if (observerEdited || readFile(right) != approved || original->rightDocument().isModified()) return;
                observerEdited = original->setText(false, QString::fromUtf8(newer));
            });
        }
        if (discardEdit) {
            QObject::connect(original.data(), &CompareSession::dirtyChanged, &window, [&](bool dirty) {
                if (!dirty && !observerEdited)
                    observerEdited = original->setText(false, QString::fromUtf8(newer));
            });
        }

        bool sawPrompt = false, actionOk = true, timedOut = false;
        int prompts = 0;
        QPointer<QMessageBox> previous;
        QElapsedTimer elapsed;
        elapsed.start();
        QTimer poll;
        poll.setInterval(5);
        QObject::connect(&poll, &QTimer::timeout, &window, [&] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box) box = window.findChild<QMessageBox *>();
            if (!box || !box->isVisible()) return;
            if (elapsed.elapsed() >= 10000) {
                timedOut = true;
                box->done(QMessageBox::Cancel);
                return;
            }
            if (box == previous.data()) return;
            previous = box;
            ++prompts;
            sawPrompt = box->text().contains(QStringLiteral("reload"), Qt::CaseInsensitive);
            if (staleEdit) actionOk = original->setText(false, QString::fromUtf8(newer));
            if (scenario == 6) {
                auto options = original->comparisonOptions();
                options.ignoreCase = !options.ignoreCase;
                original->setComparisonOptions(options);
            }
            if (independentlyCleaned) {
                actionOk = original->save();
                if (actionOk) writeFile(right, externallyUpdated);
            }
            if (detached) {
                area->removeTab(area->indexOf(original->widget()));
                actionOk = area->indexOf(original->widget()) < 0 && openOther();
            } else if (closed) {
                original->setDirty(false); // independent explicit discard of old tab
                actionOk = area->closeSession(area->indexOf(original->widget())) && openOther();
            } else if (background) {
                area->setCurrentWidget(replacement->widget());
                actionOk = area->currentSession() == replacement.data();
            }
            // Static QMessageBox::question returns the clicked standard
            // button, not just the dialog's integer result.
            if (previous) {
                if (auto *button = previous->button(answer)) button->click();
                else { actionOk = false; previous->reject(); }
            }
        });
        poll.start();
        QVERIFY(CommandRegistry::instance().trigger(QStringLiteral("file.reload")));
        poll.stop();
        QVERIFY(sawPrompt && actionOk && !timedOut);
        QCOMPARE(prompts, 1);
        QCOMPARE(readFile(left), leftBytes);
        QCOMPARE(readFile(otherLeft), otherLeftBytes);
        QCOMPARE(readFile(otherRight), otherRightBytes);
        if (detached || closed || background) {
            QVERIFY(replacement && replacement->isDirty() && area->currentSession() == replacement.data());
            QCOMPARE(replacement->rightDocument().normalizedText(), QString::fromUtf8(otherEdit));
        }
        if (closed) {
            QVERIFY(original && original->state() == CompareSession::State::Closed);
            QCOMPARE(readFile(right), rightBytes);
            QCOMPARE(originalErrors.count(), 0);
            return;
        }
        QVERIFY(original && original->state() == CompareSession::State::Open);
        const bool saved = scenario == 3 || scenario == 9 || saveEdit;
        const bool expectDirty = staleEdit || scenario == 5 || detached || saveEdit || discardEdit;
        const QByteArray expectedBuffer = independentlyCleaned ? externallyUpdated
            : staleEdit || saveEdit || discardEdit ? newer
            : scenario == 5 || detached || saved ? approved : rightBytes;
        QCOMPARE(readFile(right), independentlyCleaned ? externallyUpdated : saved ? approved : rightBytes);
        QCOMPARE(original->rightDocument().normalizedText(), QString::fromUtf8(expectedBuffer));
        QCOMPARE(original->rightDocument().isModified(), expectDirty);
        QCOMPARE(original->isDirty(), expectDirty);
        if (saveEdit || discardEdit) QVERIFY(observerEdited);
        if (detached) QCOMPARE(area->indexOf(original->widget()), -1);
        else QVERIFY(area->indexOf(original->widget()) > 0);
    }

    void saveAsOverwriteAuthorizesOnlyObservedDestination_data()
    {
        QTest::addColumn<int>("entry");
        QTest::addColumn<int>("scenario");
        const QStringList entries{QStringLiteral("main-text-as"), QStringLiteral("main-merge-as"),
            QStringLiteral("local-text-as"), QStringLiteral("local-merge-as"),
            QStringLiteral("main-merge-empty-save"), QStringLiteral("local-merge-empty-save")};
        const QStringList states{QStringLiteral("absent"), QStringLiteral("unchanged-overwrite"),
            QStringLiteral("changed-same-size-time"), QStringLiteral("deleted"),
            QStringLiteral("same-bytes-replaced"), QStringLiteral("cancel-overwrite")};
        for (int entry = 0; entry < entries.size(); ++entry)
            for (int scenario = 0; scenario < states.size(); ++scenario)
                QTest::newRow((entries.at(entry) + QLatin1Char('-') + states.at(scenario)).toUtf8().constData())
                    << entry << scenario;
    }

    void saveAsOverwriteAuthorizesOnlyObservedDestination()
    {
        QFETCH(int, entry);
        QFETCH(int, scenario);
        // Drive the real Qt picker and overwrite dialog on every platform.
        struct RestoreDialogs {
            bool old = QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
            ~RestoreDialogs() { QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, old); }
        } restoreDialogs;
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto left = directory.filePath(QStringLiteral("left.txt"));
        const auto right = directory.filePath(QStringLiteral("right.txt"));
        const auto base = directory.filePath(QStringLiteral("base.txt"));
        const auto oldOutput = directory.filePath(QStringLiteral("previous-output.txt"));
        const auto destination = directory.filePath(QStringLiteral("chosen-output.txt"));
        const auto backup = directory.filePath(QStringLiteral("original-destination-backup.txt"));
        const QByteArray originalLeft("left source\n"), originalRight("right source\n"), originalBase("base source\n");
        const QByteArray approved("reviewed output bytes\n");
        const QByteArray previous("target initial\n"), changed("target changed\n");
        QCOMPARE(previous.size(), changed.size());
        writeFile(left, originalLeft);
        writeFile(right, originalRight);
        writeFile(base, originalBase);
        if (scenario != 0) writeFile(destination, previous);

        const bool merge = entry == 1 || entry == 3 || entry == 4 || entry == 5;
        const bool emptyOutput = entry == 4 || entry == 5;
        const bool local = entry == 2 || entry == 3 || entry == 5;
        MainWindow window;
        window.show();
        auto *area = sessions(window);
        Cli::Request request;
        request.sessionType = merge ? QStringLiteral("text-merge") : QStringLiteral("text");
        request.left = left;
        request.right = right;
        if (merge) {
            request.base = base;
            if (!emptyOutput) request.output = oldOutput;
        }
        QVERIFY(window.openRequest(request));
        auto *session = area->currentSession();
        auto *text = qobject_cast<TextCompareSession *>(session);
        auto *merged = qobject_cast<TextMergeSession *>(session);
        if (merge) {
            QVERIFY(merged && merged->unresolvedCount() == 1);
            QVERIFY(merged->resolveCurrent(Merge::Resolution::Left));
            QVERIFY(merged->setOutputText(QString::fromUtf8(approved)));
        } else {
            QVERIFY(text && text->setText(false, QString::fromUtf8(approved)));
        }
        QVERIFY(session->isDirty());

        int sidePrompts = 0, pickers = 0, overwritePrompts = 0;
        bool mutated = false, mutationOk = true, unexpected = false, timedOut = false, declined = false;
        QPointer<QDialog> previousDialog;
        QPointer<QFileDialog> activePicker;
        bool filenameEntered = false, clickQueued = false, pickerClicked = false;
        bool pickerFinished = false, pickerAccepted = false;
        bool filenameReady = false, filenameFocused = false, saveEnabled = false;
        QString pickerFilename, pickerSelection;
        QElapsedTimer elapsed;
        elapsed.start();
        QTimer poll;
        poll.setInterval(10);
        QObject::connect(&poll, &QTimer::timeout, &window, [&] {
            auto *modal = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!modal || !modal->isVisible()) return;
            if (elapsed.elapsed() >= 10000) {
                timedOut = true;
                modal->reject();
                return;
            }
            // A visible file picker can need several event-loop turns to
            // reach a valid filename. Do not deduplicate it as a completed
            // modal until the actual Save button has been clicked once.
            if (auto *picker = qobject_cast<QFileDialog *>(modal)) {
                // Some platform pickers remain open after declining their
                // built-in confirmation. Cancel that picker too.
                if (declined) { picker->reject(); return; }
                if (!pickers) {
                    ++pickers;
                    activePicker = picker;
                    previousDialog = modal;
                    QObject::connect(picker, &QDialog::finished, &poll, [&](int code) {
                        pickerFinished = true;
                        pickerAccepted = code == QDialog::Accepted;
                    });
                    if (picker->acceptMode() != QFileDialog::AcceptSave) {
                        unexpected = true;
                        picker->reject();
                    }
                    return;
                }
                if (activePicker.data() != picker) {
                    unexpected = true;
                    picker->reject();
                    return;
                }
                if (clickQueued) return;
                auto *filename = picker->findChild<QLineEdit *>(QStringLiteral("fileNameEdit"));
                filenameReady = filename && filename->isVisible() && filename->isEnabled()
                    && !filename->isReadOnly();
                filenameFocused = filename && filename->hasFocus();
                pickerFilename = filename ? filename->text() : QString();
                const QStringList selected = picker->selectedFiles();
                pickerSelection = selected.join(QStringLiteral(", "));
                auto *box = picker->findChild<QDialogButtonBox *>();
                auto *save = box ? box->button(QDialogButtonBox::Save) : nullptr;
                saveEnabled = save && save->isVisible() && save->isEnabled();
                if (!filenameEntered) {
                    if (!filenameReady) return;
                    filename->setFocus(Qt::OtherFocusReason);
                    filenameFocused = filename->hasFocus();
                    if (!filenameFocused) return;
                    // QFileDialog::selectFile() on Qt 5.15 intentionally
                    // does not fill the focused edit of a visible dialog.
                    filename->setText(QDir::toNativeSeparators(destination));
                    filenameEntered = true;
                    pickerFilename = filename->text();
                    return;
                }
                if (selected.size() != 1 || QDir::fromNativeSeparators(selected.first()) != destination
                    || !saveEnabled)
                    return;
                clickQueued = true;
                const QPointer<QFileDialog> safe(picker);
                const QPointer<QPushButton> safeSave(save);
                // Click outside this poll callback: a native confirmation
                // may enter another modal event loop before click returns.
                QTimer::singleShot(0, &poll, [&, safe, safeSave] {
                    if (!safe || !safeSave || QApplication::activeModalWidget() != safe.data()) {
                        unexpected = true;
                        if (safe) safe->reject();
                        return;
                    }
                    const QStringList selectedNow = safe->selectedFiles();
                    pickerSelection = selectedNow.join(QStringLiteral(", "));
                    saveEnabled = safeSave->isVisible() && safeSave->isEnabled();
                    if (selectedNow.size() != 1
                        || QDir::fromNativeSeparators(selectedNow.first()) != destination || !saveEnabled) {
                        unexpected = true;
                        safe->reject();
                        return;
                    }
                    pickerClicked = true;
                    safeSave->click();
                });
                return;
            }
            if (modal == previousDialog.data()) return;
            previousDialog = modal;
            if (auto *side = qobject_cast<QInputDialog *>(modal)) {
                ++sidePrompts;
                side->setTextValue(QStringLiteral("Right"));
                side->accept();
                return;
            }
            if (auto *confirmation = qobject_cast<QMessageBox *>(modal)) {
                if (confirmation->standardButtons().testFlag(QMessageBox::Yes)) {
                    ++overwritePrompts;
                    if (!confirmation->text().contains(QFileInfo(destination).fileName())) unexpected = true;
                    if (scenario >= 2 && scenario <= 4 && !mutated) {
                        mutated = true;
                        if (scenario == 2) {
                            QFile file(destination);
                            mutationOk = file.open(QIODevice::ReadWrite);
                            const auto modified = file.fileTime(QFileDevice::FileModificationTime);
                            mutationOk = mutationOk && file.write(changed) == changed.size() && file.flush()
                                && file.setFileTime(modified, QFileDevice::FileModificationTime);
                        } else if (scenario == 3) {
                            mutationOk = QFile::remove(destination);
                        } else {
                            mutationOk = QFile::rename(destination, backup);
                            if (mutationOk) writeFile(destination, previous);
                        }
                    }
                    declined = scenario == 5;
                    if (auto *button = confirmation->button(declined ? QMessageBox::No : QMessageBox::Yes))
                        button->click();
                    else { unexpected = true; confirmation->reject(); }
                    return;
                }
                // Local view failures are reported in a warning dialog.
                if (auto *ok = confirmation->button(QMessageBox::Ok)) ok->click();
                else { unexpected = true; confirmation->reject(); }
                return;
            }
            unexpected = true;
            modal->reject();
        });
        bool triggered = false;
        poll.start();
        if (!local) {
            triggered = CommandRegistry::instance().trigger(emptyOutput ? QStringLiteral("file.save")
                                                                         : QStringLiteral("file.saveas"));
        } else if (merge) {
            if (auto *action = session->widget()->findChild<QAction *>(emptyOutput ? QStringLiteral("mergeSave")
                                                                                 : QStringLiteral("mergeSaveAs"))) {
                triggered = action->isEnabled();
                action->trigger();
            }
        } else if (auto *button = session->widget()->findChild<QPushButton *>(QStringLiteral("saveAsRight"))) {
            triggered = button->isEnabled();
            button->click();
        }
        poll.stop();
        const QString pickerDiagnostic = QStringLiteral("triggered=%1 timedOut=%2 unexpected=%3 mutationOk=%4 "
            "pickers=%5 filenameReady=%6 filenameFocused=%7 entered=%8 queued=%9 clicked=%10 "
            "finished=%11 accepted=%12 saveEnabled=%13 filename=%14 selection=%15 expected=%16")
            .arg(triggered).arg(timedOut).arg(unexpected).arg(mutationOk).arg(pickers)
            .arg(filenameReady).arg(filenameFocused).arg(filenameEntered).arg(clickQueued)
            .arg(pickerClicked).arg(pickerFinished).arg(pickerAccepted).arg(saveEnabled)
            .arg(pickerFilename, pickerSelection, destination);
        QVERIFY2(triggered && !timedOut && !unexpected && mutationOk, qPrintable(pickerDiagnostic));
        QVERIFY2(filenameEntered && pickerClicked && pickerFinished
                 && (scenario == 5 || pickerAccepted), qPrintable(pickerDiagnostic));
        QCOMPARE(sidePrompts, entry == 0 ? 1 : 0);
        QVERIFY(pickers >= 1);
        QCOMPARE(overwritePrompts, scenario == 0 ? 0 : 1);
        QCOMPARE(mutated, scenario >= 2 && scenario <= 4);

        const bool committed = scenario == 0 || scenario == 1;
        if (scenario == 3) QVERIFY(!QFileInfo::exists(destination));
        else QCOMPARE(readFile(destination), committed ? approved : scenario == 2 ? changed : previous);
        if (scenario == 4) QCOMPARE(readFile(backup), previous);
        QCOMPARE(readFile(left), originalLeft);
        QCOMPARE(readFile(right), originalRight);
        QCOMPARE(readFile(base), originalBase);
        QVERIFY(!QFileInfo::exists(oldOutput));
        QCOMPARE(session->isDirty(), !committed);
        if (merge) {
            QCOMPARE(merged->outputPath(), committed ? destination : emptyOutput ? QString() : oldOutput);
            QCOMPARE(merged->outputText(), QString::fromUtf8(approved));
        } else {
            QCOMPARE(text->rightPath(), committed ? destination : right);
            QCOMPARE(text->rightDocument().normalizedText(), QString::fromUtf8(approved));
        }
    }

    void saveAsUsesOriginalApprovedSource_data()
    {
        QTest::addColumn<int>("entry");
        QTest::addColumn<int>("scenario");
        QTest::addColumn<bool>("leftSide");
        const QStringList names{QStringLiteral("main-text"), QStringLiteral("main-merge"),
            QStringLiteral("local-text"), QStringLiteral("local-merge"),
            QStringLiteral("main-empty-merge"), QStringLiteral("local-empty-merge")};
        for (int entry = 0; entry < names.size(); ++entry) {
            QTest::newRow((names.at(entry) + "-normal").toUtf8().constData()) << entry << 0 << false;
            QTest::newRow((names.at(entry) + "-edit-while-selecting").toUtf8().constData()) << entry << 1 << false;
            QTest::newRow((names.at(entry) + "-cancel").toUtf8().constData()) << entry << 2 << false;
        }
        QTest::newRow("main-text-left") << 0 << 0 << true;
        QTest::newRow("local-text-left") << 2 << 0 << true;
        QTest::newRow("main-text-only-left-writable") << 0 << 9 << true;
        QTest::newRow("main-text-retarget-clean") << 0 << 5 << false;
        QTest::newRow("local-text-retarget-clean") << 2 << 5 << false;
        QTest::newRow("main-text-other-side-edit") << 0 << 6 << false;
        QTest::newRow("local-text-other-side-edit") << 2 << 6 << true;
        QTest::newRow("main-text-rule-only") << 0 << 8 << false;
        QTest::newRow("main-text-background-original") << 0 << 3 << false;
        QTest::newRow("main-merge-background-original") << 1 << 3 << false;
        QTest::newRow("main-text-original-closed") << 0 << 4 << false;
        QTest::newRow("main-merge-original-closed") << 1 << 4 << false;
        QTest::newRow("main-text-original-removed") << 0 << 10 << false;
        QTest::newRow("local-merge-original-removed") << 3 << 10 << false;
        for (int entry : {1, 3, 4, 5})
            QTest::newRow((names.at(entry) + "-edit-on-output-path-change").toUtf8().constData()) << entry << 7 << false;
    }

    void saveAsUsesOriginalApprovedSource()
    {
        QFETCH(int, entry);
        QFETCH(int, scenario);
        QFETCH(bool, leftSide);
        struct RestoreDialogs {
            bool old = QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
            ~RestoreDialogs() { QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, old); }
        } restore;
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        const auto base = directory.filePath("base.txt"), oldOutput = directory.filePath("initial-output.txt");
        const auto target = directory.filePath("chosen-new-file.txt"), alternate = directory.filePath("alternate.txt");
        const auto secondDir = directory.filePath("other");
        QVERIFY(QDir().mkpath(secondDir));
        const auto secondLeft = secondDir + "/left.txt", secondRight = secondDir + "/right.txt";
        const QByteArray oldLeft("left source\n"), oldRight("right source\n"), oldBase("base source\n");
        const QByteArray alternateBytes("alternate source\n"), approvedLeft("reviewed left edit\n"), approvedRight("reviewed right edit\n");
        const QByteArray approvedMerge("reviewed merge edit\n"), newer("newer edit while selecting file\n");
        const QByteArray otherEdit("other side pending edit\n"), secondEdit("other tab pending edit\n");
        writeFile(left, oldLeft); writeFile(right, oldRight); writeFile(base, oldBase);
        writeFile(alternate, alternateBytes);
        writeFile(secondLeft, "other left source\n"); writeFile(secondRight, "other right source\n");

        const bool merge = entry == 1 || entry == 3 || entry == 4 || entry == 5;
        const bool emptyOutput = entry == 4 || entry == 5;
        const bool local = entry == 2 || entry == 3 || entry == 5;
        const QByteArray approved = merge ? approvedMerge : leftSide ? approvedLeft : approvedRight;
        const bool success = scenario == 0 || scenario == 3 || scenario == 6 || scenario == 8 || scenario == 9;
        MainWindow window;
        window.show();
        auto *area = sessions(window);
        Cli::Request request;
        request.sessionType = merge ? QStringLiteral("text-merge") : QStringLiteral("text");
        request.left = left; request.right = right;
        if (merge) { request.base = base; if (!emptyOutput) request.output = oldOutput; }
        QVERIFY(window.openRequest(request));
        QPointer<CompareSession> original = area->currentSession();
        QPointer<TextCompareSession> text = qobject_cast<TextCompareSession *>(original.data());
        QPointer<TextMergeSession> merged = qobject_cast<TextMergeSession *>(original.data());
        if (merge) {
            QVERIFY(merged && merged->resolveCurrent(Merge::Resolution::Left));
            QVERIFY(merged->setOutputText(QString::fromUtf8(approved)));
        } else {
            QVERIFY(text);
            if (scenario != 5) QVERIFY(text->setText(leftSide, QString::fromUtf8(approved)));
            if (scenario == 9) text->setReadOnly(!leftSide, leftSide);
        }

        bool updated = false, picked = false, switched = false, timedOut = false, unexpected = false;
        QPointer<TextCompareSession> second;
        if (scenario == 7) {
            QObject::connect(merged.data(), &TextMergeSession::outputPathChanged, &window, [&] {
                if (!updated && merged && merged->outputPath() == target)
                    updated = merged->setOutputText(QString::fromUtf8(newer));
            });
        }
        QPointer<QDialog> previous;
        QElapsedTimer elapsed; elapsed.start();
        QTimer poll; poll.setInterval(10);
        QObject::connect(&poll, &QTimer::timeout, &window, [&] {
            auto *modal = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!modal || !modal->isVisible()) return;
            if (elapsed.elapsed() > 10000) { timedOut = true; modal->reject(); return; }
            if (previous.data() == modal) return;
            previous = modal;
            if (auto *dialog = qobject_cast<QInputDialog *>(modal)) {
                dialog->setTextValue(leftSide ? QStringLiteral("Left") : QStringLiteral("Right"));
                dialog->accept(); return;
            }
            if (auto *picker = qobject_cast<QFileDialog *>(modal)) {
                picked = true;
                if (scenario == 1)
                    updated = merge ? merged->setOutputText(QString::fromUtf8(newer))
                                    : text->setText(leftSide, QString::fromUtf8(newer));
                if (scenario == 5) updated = text->setPaths(left, alternate);
                if (scenario == 6) updated = text->setText(!leftSide, QString::fromUtf8(otherEdit));
                if (scenario == 8) {
                    auto options = text->comparisonOptions();
                    options.ignoreCase = !options.ignoreCase;
                    text->setComparisonOptions(options);
                    updated = true;
                }
                if (scenario == 3 || scenario == 4 || scenario == 10) {
                    const int index = area->indexOf(original->widget());
                    if (scenario == 4) {
                        // A distinct, explicitly approved close while the
                        // Save As picker processes its own event loop.
                        area->setClosePrompt([](CompareSession *) { return SessionArea::CloseChoice::Discard; });
                        updated = area->closeSession(index);
                        area->setClosePrompt({});
                    }
                    if (scenario == 10) { area->removeTab(index); updated = true; }
                    second = qobject_cast<TextCompareSession *>(
                        window.openComparison(QStringLiteral("text"), secondLeft, secondRight));
                    switched = second && second->setText(false, QString::fromUtf8(secondEdit));
                }
                if (scenario == 2) { picker->reject(); return; }
                picker->selectFile(target);
                const QPointer<QFileDialog> safe(picker);
                QTimer::singleShot(0, &window, [safe] {
                    if (safe) QMetaObject::invokeMethod(safe.data(), "accept");
                });
                return;
            }
            if (auto *warning = qobject_cast<QMessageBox *>(modal)) {
                if (auto *ok = warning->button(QMessageBox::Ok)) ok->click();
                else { unexpected = true; warning->reject(); }
                return;
            }
            unexpected = true;
            modal->reject();
        });
        bool invoked = false;
        poll.start();
        if (!local) invoked = CommandRegistry::instance().trigger(emptyOutput ? QStringLiteral("file.save") : QStringLiteral("file.saveas"));
        else if (merge) {
            if (auto *action = original->widget()->findChild<QAction *>(emptyOutput ? QStringLiteral("mergeSave") : QStringLiteral("mergeSaveAs"))) {
                invoked = action->isEnabled(); action->trigger();
            }
        } else if (auto *button = original->widget()->findChild<QPushButton *>(leftSide ? QStringLiteral("saveAsLeft") : QStringLiteral("saveAsRight"))) {
            invoked = button->isEnabled(); button->click();
        }
        poll.stop();
        QVERIFY(invoked && picked && !timedOut && !unexpected);
        if (scenario == 1 || scenario == 4 || scenario == 5 || scenario == 6 || scenario == 7 || scenario == 8 || scenario == 10)
            QVERIFY(updated);
        if (scenario == 3 || scenario == 4 || scenario == 10) {
            QVERIFY(switched && second && second->isDirty());
            QCOMPARE(second->rightDocument().normalizedText(), QString::fromUtf8(secondEdit));
            QCOMPARE(area->currentSession(), second.data());
        }
        QCOMPARE(readFile(left), oldLeft); QCOMPARE(readFile(right), oldRight); QCOMPARE(readFile(base), oldBase);
        QCOMPARE(readFile(alternate), alternateBytes);
        QCOMPARE(readFile(secondLeft), QByteArray("other left source\n"));
        QCOMPARE(readFile(secondRight), QByteArray("other right source\n"));
        QVERIFY(!QFileInfo::exists(oldOutput));
        if (success) QCOMPARE(readFile(target), approved);
        else QVERIFY(!QFileInfo::exists(target));

        if (scenario == 4) { QVERIFY(!original || original->state() == CompareSession::State::Closed); return; }
        QVERIFY(original && original->state() == CompareSession::State::Open);
        if (scenario == 10) QCOMPARE(area->indexOf(original->widget()), -1);
        const bool expectDirty = scenario != 5 && (!success || scenario == 6);
        QCOMPARE(original->isDirty(), expectDirty);
        if (merge) {
            const auto expectedPath = success || scenario == 7 ? target : emptyOutput ? QString() : oldOutput;
            if (scenario == 7) {
                // The destination choice may already have updated the path,
                // but no newer content may be written without another Save.
                QVERIFY(merged->outputPath() == expectedPath || merged->outputPath() == oldOutput
                    || (emptyOutput && merged->outputPath().isEmpty()));
            } else QCOMPARE(merged->outputPath(), expectedPath);
            QCOMPARE(merged->outputText(), QString::fromUtf8(scenario == 1 || scenario == 7 ? newer : approved));
        } else {
            const auto &chosen = leftSide ? text->leftDocument() : text->rightDocument();
            QCOMPARE(chosen.path(), success ? target : scenario == 5 ? alternate : leftSide ? left : right);
            QCOMPARE(chosen.normalizedText(), QString::fromUtf8(scenario == 1 ? newer : scenario == 5 ? alternateBytes : approved));
            if (scenario == 6)
                QCOMPARE((leftSide ? text->rightDocument() : text->leftDocument()).normalizedText(), QString::fromUtf8(otherEdit));
        }
    }

    void homeAvailabilityAndQuickAccessAreReal()
    {
        MainWindow window;
        auto *area = sessions(window);
        QVERIFY(area);
        QCOMPARE(area->sessionCount(), 0);
        QVERIFY(area->isHomeCurrent());
        for (const QString &id : {QStringLiteral("text"), QStringLiteral("folder"), QStringLiteral("hex"),
                                  QStringLiteral("table"), QStringLiteral("archive")}) {
            auto *button = area->homePage()->findChild<QPushButton *>(QStringLiteral("newSession-") + id);
            QVERIFY2(button, qPrintable(id));
            QVERIFY2(button->isEnabled(), qPrintable(id));
        }
        // 注册表和版本资源有真实工厂，但目录契约限定为 Windows 专属。
        for (const QString &id : {QStringLiteral("registry"), QStringLiteral("version")}) {
            auto *button = area->homePage()->findChild<QPushButton *>(QStringLiteral("newSession-") + id);
            QVERIFY2(button, qPrintable(id));
#ifdef Q_OS_WIN
            QVERIFY2(button->isEnabled(), qPrintable(id));
#else
            QVERIFY2(!button->isEnabled(), qPrintable(id));
#endif
        }
        const QStringList ids = {"file.open", "file.save", "edit.undo", "edit.redo", "nav.prevdiff", "nav.nextdiff"};
        for (const auto &id : ids) {
            QAction *action = qatAction(window, id);
            QVERIFY2(action, qPrintable(id));
            QVERIFY(action->shortcuts().isEmpty()); // Keyboard dispatch belongs to the shared binder.
        }
        QVERIFY(qatAction(window, "file.open")->isEnabled());
        QVERIFY(!qatAction(window, "file.save")->isEnabled());
        QVERIFY(!qatAction(window, "edit.undo")->isEnabled());
        QVERIFY(!qatAction(window, "nav.nextdiff")->isEnabled());
    }

    void ribbonTabsFollowPaletteWithoutChangingNavigation()
    {
        struct RestoreApplication {
            QPalette palette = QApplication::palette();
            QFont font = QApplication::font();
            ~RestoreApplication() { QApplication::setPalette(palette); QApplication::setFont(font); }
        } restore;
        QTemporaryDir directory;
        Settings::OptionsRepository options({directory.path(), false});
        Options::OptionsRuntime runtime(&options);
        MainWindow window;
        window.resize(1440, 900);
        window.show();
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto *ribbon = window.ribbonBar();
        auto *tabs = ribbon->findChild<QTabBar *>(QStringLiteral("lqRibbonTabBar"));
        QVERIFY(tabs);
        QCOMPARE(ribbon->currentPage()->objectName(), QStringLiteral("ribbonHomePage"));
        const Qt::WindowFlags flags = window.windowFlags();
        const bool frameTheme = ribbon->isFrameThemeEnabled();
        const QRect contentGeometry = sessions(window)->geometry();
        const QString libraryStyle = ribbon->styleSheet();
        const Qt::FocusPolicy focusPolicy = tabs->focusPolicy();
        const QString accessibleName = tabs->accessibleName();
        QList<QWidget *> pages;
        QList<bool> enabled;
        QStringList labels, tooltips;
        for (int i = 0; i < tabs->count(); ++i) {
            pages << ribbon->widget(i);
            enabled << tabs->isTabEnabled(i);
            labels << tabs->tabText(i);
            tooltips << tabs->tabToolTip(i);
        }
        const QString evidence = qEnvironmentVariable("LQCOMPARE_RIBBON_SCREENSHOT_DIR");
        if (!evidence.isEmpty()) QVERIFY(QDir().mkpath(evidence));
        for (int cycle = 0; cycle < 3; ++cycle) {
            for (const QString &theme : {QStringLiteral("system"), QStringLiteral("light"),
                                         QStringLiteral("dark"), QStringLiteral("system")}) {
                QVERIFY(options.apply({{QStringLiteral("display.theme"), theme}}).ok);
                QCoreApplication::processEvents();
                const QPalette palette = QApplication::palette();
                tabs->setCurrentIndex(0);
                tabs->clearFocus();
                QTest::mouseMove(&window, QPoint(window.width() - 10, window.height() - 10));
                QTRY_VERIFY(!tabs->underMouse());
                QTRY_COMPARE(tabBackground(tabs, 1).rgba(), palette.color(QPalette::Window).rgba());
                const QRect normalFirst = tabs->tabRect(0), normalSecond = tabs->tabRect(1);
                const int tabHeight = tabs->height();
                verifyTabPixels(tabs, 0, palette.color(QPalette::Text), palette.color(QPalette::Base));
                verifyTabPixels(tabs, 1, palette.color(QPalette::WindowText), palette.color(QPalette::Window));
                if (cycle == 0 && !evidence.isEmpty()) {
                    QVERIFY(window.grab().save(evidence + "/" + theme + "-home.png"));
                    QVERIFY(tabs->grab().save(evidence + "/" + theme + "-tabs.png"));
                }
                QTest::mouseMove(tabs, tabs->tabRect(1).center());
                QTRY_VERIFY(tabs->underMouse());
                QTRY_VERIFY(tabBackground(tabs, 1).rgba() != palette.color(QPalette::Window).rgba());
                const QColor hover = tabBackground(tabs, 1);
                QVERIFY(hover.rgba() != palette.color(QPalette::Window).rgba());
                verifyTabPixels(tabs, 1, palette.color(QPalette::WindowText), hover);
                QCOMPARE(tabs->tabRect(0), normalFirst);
                QCOMPARE(tabs->tabRect(1), normalSecond);
                QCOMPARE(tabs->height(), tabHeight);
                if (cycle == 0 && !evidence.isEmpty())
                    QVERIFY(tabs->grab().save(evidence + "/" + theme + "-hover.png"));

                tabs->setFocus(Qt::TabFocusReason);
                QTRY_VERIFY(tabs->hasFocus());
                QTest::keyClick(tabs, Qt::Key_Right);
                QCOMPARE(tabs->currentIndex(), 1);
                QCOMPARE(ribbon->currentPage()->objectName(), QStringLiteral("ribbonComparePage"));
                const QRect focusedFirst = tabs->tabRect(0), focusedSecond = tabs->tabRect(1);
                QCOMPARE(focusedFirst, normalFirst);
                QCOMPARE(focusedSecond, normalSecond);
                QCOMPARE(tabs->height(), tabHeight);
                verifyTabPixels(tabs, 1, palette.color(QPalette::Text), palette.color(QPalette::Base));
                if (cycle == 0 && !evidence.isEmpty())
                    QVERIFY(tabs->grab().save(evidence + "/" + theme + "-focus.png"));
                tabs->clearFocus();
                QCOMPARE(tabs->tabRect(0), focusedFirst);
                QCOMPARE(tabs->tabRect(1), focusedSecond);
                QCOMPARE(tabs->height(), tabHeight);
                if (cycle == 0 && !evidence.isEmpty())
                    qInfo() << "Ribbon tab geometry" << theme << "height" << tabHeight
                            << "Home selected / Compare hovered" << normalFirst << normalSecond
                            << "Compare selected, with and without focus" << focusedFirst << focusedSecond;
                tabs->setFocus(Qt::TabFocusReason);
                QTest::keyClick(tabs, Qt::Key_Left);
                QCOMPARE(tabs->currentIndex(), 0);
                for (int i = 0; i < tabs->count(); ++i) tabs->setCurrentIndex(i);
                tabs->setCurrentIndex(1);
                CommandRegistry::instance().updateEnabled();
                QVERIFY(runtime.applyCurrent());
                QCoreApplication::processEvents();
                QCOMPARE(tabs->currentIndex(), 1);
                QCOMPARE(sessions(window)->geometry(), contentGeometry);
                QCOMPARE(window.windowFlags(), flags);
                QCOMPARE(ribbon->isFrameThemeEnabled(), frameTheme);
                QCOMPARE(ribbon->styleSheet(), libraryStyle);
                QCOMPARE(tabs->focusPolicy(), focusPolicy);
                QCOMPARE(tabs->accessibleName(), accessibleName);
                QCOMPARE(tabs->count(), pages.size());
                for (int i = 0; i < tabs->count(); ++i) {
                    QCOMPARE(ribbon->widget(i), pages[i]);
                    QCOMPARE(tabs->isTabEnabled(i), enabled[i]);
                    QCOMPARE(tabs->tabText(i), labels[i]);
                    QCOMPARE(tabs->tabToolTip(i), tooltips[i]);
                }
            }
        }
        ribbon->setRibbonStyle(RibbonBar::Microsoft365Dark);
        ribbon->setRibbonStyle(RibbonBar::Office2016Blue);
        QCoreApplication::processEvents();
        QCOMPARE(tabs->currentIndex(), 1);
        QCOMPARE(sessions(window)->geometry(), contentGeometry);
        tabs->clearFocus();
        const QPalette palette = QApplication::palette();
        verifyTabPixels(tabs, 0, palette.color(QPalette::WindowText), palette.color(QPalette::Window));
        verifyTabPixels(tabs, 1, palette.color(QPalette::Text), palette.color(QPalette::Base));
        QVERIFY(qatAction(window, "file.open")->isEnabled());
        QVERIFY(!qatAction(window, "file.save")->isEnabled());

        const QString left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        writeFile(left, "a\nleft\nend\n"); writeFile(right, "a\nright\nend\n");
        QVERIFY(window.openPaths({left, right}));
        QCoreApplication::processEvents();
        auto *session = qobject_cast<TextCompareSession *>(sessions(window)->currentSession());
        QVERIFY(session);
        auto *leftPane = session->widget()->findChild<TextPane *>(QStringLiteral("leftTextPane"));
        auto *rightPane = session->widget()->findChild<TextPane *>(QStringLiteral("rightTextPane"));
        QVERIFY(leftPane && rightPane);
        const QRect leftGeometry = leftPane->geometry(), rightGeometry = rightPane->geometry();
        const QString leftText = leftPane->toPlainText(), rightText = rightPane->toPlainText();
        tabs->setCurrentIndex(1);
        for (const QString &theme : {QStringLiteral("dark"), QStringLiteral("light"), QStringLiteral("system")}) {
            QVERIFY(options.apply({{QStringLiteral("display.theme"), theme}}).ok);
            QCoreApplication::processEvents();
            QCOMPARE(sessions(window)->currentSession(), session);
            QCOMPARE(tabs->currentIndex(), 1);
            QCOMPARE(leftPane->geometry(), leftGeometry);
            QCOMPARE(rightPane->geometry(), rightGeometry);
            QCOMPARE(leftPane->toPlainText(), leftText);
            QCOMPARE(rightPane->toPlainText(), rightText);
            if (!evidence.isEmpty())
                QVERIFY(window.grab().save(evidence + "/" + theme + "-comparison.png"));
        }
    }

    void ribbonTabsSerializePaletteRgb_data()
    {
        QTest::addColumn<int>("alpha");
        for (int alpha : {0, 128, 216, 255})
            QTest::newRow(qPrintable(QString::number(alpha))) << alpha;
    }

    void ribbonTabsSerializePaletteRgb()
    {
        QFETCH(int, alpha);
        struct RestorePalette {
            QPalette palette = QApplication::palette();
            ~RestorePalette() { QApplication::setPalette(palette); }
        } restore;
        QPalette palette = restore.palette;
        palette.setColor(QPalette::Window, QColor(240, 240, 240));
        palette.setColor(QPalette::Base, Qt::white);
        palette.setColor(QPalette::WindowText, QColor(0, 0, 0, alpha));
        palette.setColor(QPalette::Text, QColor(0, 0, 0, alpha));
        QApplication::setPalette(palette);
        MainWindow window;
        window.resize(1440, 900); window.show(); window.activateWindow();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto *tabs = window.ribbonBar()->findChild<QTabBar *>(QStringLiteral("lqRibbonTabBar"));
        QVERIFY(tabs);
        QTest::mouseMove(&window, QPoint(1400, 800));
        QTRY_VERIFY(!tabs->underMouse());
        tabs->clearFocus();
        verifyTabPixels(tabs, 0, palette.color(QPalette::Text), palette.color(QPalette::Base));
        verifyTabPixels(tabs, 1, palette.color(QPalette::WindowText), palette.color(QPalette::Window));
        QCOMPARE(QApplication::palette().color(QPalette::Text).alpha(), alpha);
    }

    void ribbonSelectionKeepsCompleteLabels()
    {
        MainWindow window;
        window.resize(1440, 900); window.show(); window.activateWindow();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto *tabs = window.ribbonBar()->findChild<QTabBar *>(QStringLiteral("lqRibbonTabBar"));
        QVERIFY(tabs);
        // macOS 默认会省略超宽文本；在所有平台主动覆盖这条真实布局路径。
        tabs->setElideMode(Qt::ElideRight);
        tabs->setTabText(1, QStringLiteral("Comparison commands"));
        QTest::mouseMove(&window, QPoint(1400, 800));
        QTRY_VERIFY(!tabs->underMouse());
        tabs->clearFocus();
        const QPalette palette = QApplication::palette();
        for (int i = 0; i < tabs->count(); ++i) {
            const QRect before = tabs->tabRect(i);
            tabs->setCurrentIndex(i);
            QCOMPARE(tabs->tabRect(i), before);
            verifyTabPixels(tabs, i, palette.color(QPalette::Text), palette.color(QPalette::Base));
            tabs->setFocus(Qt::TabFocusReason);
            QTRY_VERIFY(tabs->hasFocus());
            QCOMPARE(tabs->tabRect(i), before);
            verifyTabPixels(tabs, i, palette.color(QPalette::Text), palette.color(QPalette::Base));
            tabs->clearFocus();
        }
    }

    void ribbonHoverRemainsReadableWithUnpairedPaletteRoles()
    {
        struct RestorePalette {
            QPalette palette = QApplication::palette();
            ~RestorePalette() { QApplication::setPalette(palette); }
        } restore;
        MainWindow window;
        window.resize(1440, 900);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto *tabs = window.ribbonBar()->findChild<QTabBar *>(QStringLiteral("lqRibbonTabBar"));
        QVERIFY(tabs);
        // 首例检出不安全的 WindowText/Midlight 配对；第二例让完整强调色混色失效：
        // 原本可读的中灰背景必须减弱混色，或改用调色板中的安全颜色。
        for (const QColor &background : {QColor(Qt::black), QColor(118, 118, 118)}) {
            QPalette palette = restore.palette;
            palette.setColor(QPalette::Window, background);
            palette.setColor(QPalette::WindowText, Qt::white);
            palette.setColor(QPalette::Base, Qt::black);
            palette.setColor(QPalette::Text, Qt::white);
            palette.setColor(QPalette::Midlight, QColor(250, 250, 250));
            palette.setColor(QPalette::Highlight, Qt::white);
            QApplication::setPalette(palette);
            const QPalette applied = QApplication::palette();
            QTest::mouseMove(&window, QPoint(1400, 800));
            tabs->setCurrentIndex(0);
            // QWidget 版本的 mouseMove 经由窗口服务器异步返回；单次 processEvents
            // 不保证已收到移动。进入/离开都等待真实状态，不依赖固定睡眠时间。
            // https://wiki.qt.io/Writing_good_tests#Widgets_and_Windows
            QTRY_VERIFY(!tabs->underMouse());
            QTRY_COMPARE(tabBackground(tabs, 1).rgba(), background.rgba());
            const QRect normal = tabs->tabRect(1);
            const int height = tabs->height();
            verifyTabPixels(tabs, 1, palette.color(QPalette::WindowText), background);
            QTest::mouseMove(tabs, tabs->tabRect(1).center());
            QTRY_VERIFY(tabs->underMouse());
            QTRY_VERIFY(tabBackground(tabs, 1).rgba() != background.rgba());
            const QColor hover = tabBackground(tabs, 1);
            QVERIFY(hover.rgba() != background.rgba());
            verifyTabPixels(tabs, 1, palette.color(QPalette::WindowText), hover);
            QCOMPARE(tabs->tabRect(1), normal);
            QCOMPARE(tabs->height(), height);
            QCOMPARE(QApplication::palette(), applied);
            const QString evidence = qEnvironmentVariable("LQCOMPARE_RIBBON_SCREENSHOT_DIR");
            if (!evidence.isEmpty()) {
                QVERIFY(QDir().mkpath(evidence));
                QVERIFY(tabs->grab().save(evidence + "/adversarial-" + background.name().mid(1) + ".png"));
            }
        }
    }

    void commandSearchStaysAboveRibbonAcrossLayouts()
    {
        struct RestoreApplication {
            QPalette palette = QApplication::palette();
            QFont font = QApplication::font();
            ~RestoreApplication() { QApplication::setPalette(palette); QApplication::setFont(font); }
        } restore;
        QTemporaryDir directory;
        Settings::OptionsRepository options({directory.path(), false});
        Options::OptionsRuntime runtime(&options);
        // 宽画布验证布局，不要求 CI 的物理屏幕容纳 1920 像素窗口。
        // 原生鼠标/键盘验证由独立的屏幕内窗口完成，裁切部分不注入输入。
        QWidget host;
        host.resize(480, 600);
        MainWindow window(&host);
        // QMainWindow 构造时强制顶层标志；仅逻辑画布显式嵌入宿主。
        window.setParent(&host, Qt::Widget);
        QVERIFY(!window.isWindow());
        window.show(); host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        auto *search = window.findChild<QLineEdit *>(QStringLiteral("commandSearch"));
        auto *tabs = window.ribbonBar()->findChild<QTabBar *>(QStringLiteral("lqRibbonTabBar"));
        QVERIFY(search && tabs);
        QCOMPARE(window.menuWidget(), search->parentWidget());
        QVERIFY(!search->placeholderText().isEmpty());
        QVERIFY(!search->accessibleName().isEmpty());
        QVERIFY(!search->accessibleDescription().isEmpty());
        auto *submit = search->findChild<QAction *>(QStringLiteral("commandSearchSubmit"));
        QVERIFY(submit); QVERIFY(!submit->icon().isNull());
        QVERIFY(!submit->text().isEmpty()); QVERIFY(!submit->toolTip().isEmpty());
        const QString searchLabel = search->placeholderText();
        search->setPlaceholderText(QStringLiteral("stale")); submit->setText(QStringLiteral("stale"));
        QVERIFY(QMetaObject::invokeMethod(&window, "switchLanguage", Qt::DirectConnection));
        QCOMPARE(search->placeholderText(), searchLabel); QCOMPARE(submit->text(), searchLabel);
        const auto flags = window.windowFlags();
        const bool frameTheme = window.ribbonBar()->isFrameThemeEnabled();
        const QString libraryStyle = window.ribbonBar()->styleSheet();
        const QString evidence = qEnvironmentVariable("LQCOMPARE_SEARCH_SCREENSHOT_DIR");
        if (!evidence.isEmpty()) QVERIFY(QDir().mkpath(evidence));
        for (const QString &theme : {QStringLiteral("light"), QStringLiteral("dark")}) {
            QVERIFY(options.apply({{QStringLiteral("display.theme"), theme}}).ok);
            for (int points : {8, 16}) {
                QFont font = restore.font; font.setPointSize(points);
                QApplication::setFont(font);
                for (int width : {800, 1024, 1440, 1920}) {
                    window.resize(width, 900);
                    for (bool collapsed : {false, true, false}) {
                        window.ribbonBar()->setMinimized(collapsed);
                        QCoreApplication::processEvents();
                        QCOMPARE(window.width(), width);
                        QVERIFY(search->isVisible());
                        QVERIFY(!window.ribbonBar()->searchBar()->isVisible());
                        const QRect searchRect(search->mapTo(&window, QPoint()), search->size());
                        const QRect tabsRect(tabs->mapTo(&window, QPoint()), tabs->size());
                        QVERIFY2(searchRect.bottom() < tabsRect.top(), "搜索框必须完全位于标签上方");
                        QVERIFY(window.rect().contains(searchRect));
                        QVERIFY(search->width() <= search->fontMetrics().horizontalAdvance(QLatin1Char('M')) * 36);
                        QVERIFY(qAbs(searchRect.center().x() - window.rect().center().x()) <= 1);
                        QVERIFY(search->height() >= search->fontMetrics().height() + 4);
                        QCOMPARE(search->font().pointSize(), points);
                        const QPalette palette = QApplication::palette();
                        QVERIFY(contrast(search->palette().color(QPalette::Text),
                                         search->palette().color(QPalette::Base)) >= 4.5);
                        QCOMPARE(search->palette().color(QPalette::Text), palette.color(QPalette::Text));
                        QCOMPARE(search->palette().color(QPalette::Base), palette.color(QPalette::Base));
                        QCOMPARE(window.windowFlags(), flags);
                        QCOMPARE(window.ribbonBar()->isFrameThemeEnabled(), frameTheme);
                        QCOMPARE(window.ribbonBar()->styleSheet(), libraryStyle);
                    }
                    QVERIFY(window.width() > host.width());
                    QVERIFY(window.visibleRegion().boundingRect().width() < window.width());
                    // 这里只检查逻辑命中区域，不能把屏幕外坐标的直投事件当作用户操作。
                    for (int i = 0; i < tabs->count(); ++i) {
                        const QPoint center = tabs->mapTo(&window, tabs->tabRect(i).center());
                        if (window.rect().contains(center)) QVERIFY(window.childAt(center) != search);
                    }
                    qInfo() << "Search logical canvas layout" << theme << "font" << points << "width" << width
                            << "search" << QRect(search->mapTo(&window, QPoint()), search->size())
                            << "tabs" << QRect(tabs->mapTo(&window, QPoint()), tabs->size());
                    if (!evidence.isEmpty()) {
                        QVERIFY(window.grab().save(QStringLiteral("%1/canvas-%2-%3pt-%4.png")
                                                  .arg(evidence, theme).arg(points).arg(width)));
                    }
                }
            }
        }
    }

    void commandSearchAcceptsNativeInputWithinScreen()
    {
        FullKeyboardNavigation navigation;
        struct RestoreApplication {
            QPalette palette = QApplication::palette();
            QFont font = QApplication::font();
            ~RestoreApplication() { QApplication::setPalette(palette); QApplication::setFont(font); }
        } restore;
        QTemporaryDir directory;
        Settings::OptionsRepository options({directory.path(), false});
        Options::OptionsRuntime runtime(&options);
        MainWindow window;
        const QRect available = QGuiApplication::primaryScreen()->availableGeometry();
        window.resize(qMin(800, available.width() - 64), qMin(600, available.height() - 96));
        window.move(available.topLeft() + QPoint(24, 32));
        window.show(); window.activateWindow();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto *search = window.findChild<QLineEdit *>(QStringLiteral("commandSearch"));
        auto *tabs = window.ribbonBar()->findChild<QTabBar *>(QStringLiteral("lqRibbonTabBar"));
        QVERIFY(search && tabs);
        const auto flags = window.windowFlags();
        const bool frameTheme = window.ribbonBar()->isFrameThemeEnabled();
        const QString libraryStyle = window.ribbonBar()->styleSheet();
        for (const QString &theme : {QStringLiteral("light"), QStringLiteral("dark")}) {
            QVERIFY(options.apply({{QStringLiteral("display.theme"), theme}}).ok);
            for (int points : {8, 16}) {
                QFont font = restore.font; font.setPointSize(points); QApplication::setFont(font);
                for (int requested : {800, 1024}) {
                    const int width = qMin(requested, available.width() - 64);
                    window.resize(width, qMin(600, available.height() - 96));
                    for (bool collapsed : {false, true, false}) {
                        window.ribbonBar()->setMinimized(collapsed);
                        QCoreApplication::processEvents();
                        QCOMPARE(window.width(), width);
                        QCOMPARE(window.windowFlags(), flags);
                        QCOMPARE(window.ribbonBar()->isFrameThemeEnabled(), frameTheme);
                        QCOMPARE(window.ribbonBar()->styleSheet(), libraryStyle);
                        QVERIFY(available.contains(window.frameGeometry()));
                        QVERIFY(QRegion(search->rect()).subtracted(search->visibleRegion()).isEmpty());
                        const QRect searchRect(search->mapToGlobal(QPoint()), search->size());
                        QVERIFY(available.contains(searchRect));
                        int visibleTabs = 0;
                        for (int i = 0; i < tabs->count(); ++i) {
                            const QRect rect = tabs->tabRect(i);
                            if (!QRegion(rect).subtracted(tabs->visibleRegion()).isEmpty()) continue;
                            const QRect global(tabs->mapToGlobal(rect.topLeft()), rect.size());
                            QVERIFY(available.contains(global));
                            const QRect inWindow(tabs->mapTo(&window, rect.topLeft()), rect.size());
                            QVERIFY(window.rect().contains(inWindow));
                            for (QWidget *ancestor = tabs->parentWidget(); ancestor; ancestor = ancestor->parentWidget())
                                QVERIFY(ancestor->rect().contains(QRect(tabs->mapTo(ancestor, rect.topLeft()), rect.size())));
                            QVERIFY(window.childAt(inWindow.center()) != search);
                            QTest::mouseClick(tabs, Qt::LeftButton, Qt::NoModifier, rect.center());
                            QCOMPARE(tabs->currentIndex(), i);
                            ++visibleTabs;
                        }
                        QVERIFY(visibleTabs >= 2);
                        tabs->setCurrentIndex(0);
                        search->setFocus(Qt::TabFocusReason);
                        QTRY_VERIFY(search->hasFocus());
                        QTest::keyClick(search, Qt::Key_Tab);
                        QTRY_VERIFY(tabs->hasFocus());
                        QTest::keyClick(tabs, Qt::Key_Backtab);
                        QTRY_VERIFY(search->hasFocus());
                        search->setText(QStringLiteral("draft command"));
                        QTest::keyClick(search, Qt::Key_Escape);
                        QVERIFY(search->text().isEmpty()); QVERIFY(!search->hasFocus());
                        QVERIFY(!QApplication::activeModalWidget());
                    }
                    qInfo() << "Search screen-bounded native input" << theme << "font" << points
                            << "width" << width << "screen" << available;
                    const QString evidence = qEnvironmentVariable("LQCOMPARE_SEARCH_SCREENSHOT_DIR");
                    if (!evidence.isEmpty()) {
                        QVERIFY(QDir().mkpath(evidence));
                        QVERIFY(window.grab().save(QStringLiteral("%1/native-%2-%3pt-%4.png")
                                                  .arg(evidence, theme).arg(points).arg(width)));
                    }
                }
            }
        }
    }

    void commandSearchUsesRegistryConfirmation_data()
    {
        QTest::addColumn<QString>("query");
        QTest::addColumn<int>("answer");
        QTest::addColumn<bool>("escape");
        QTest::addColumn<int>("dialogs");
        QTest::addColumn<int>("calls");
        QTest::newRow("empty") << QString() << int(QMessageBox::Ok) << false << 0 << 0;
        QTest::newRow("whitespace") << QStringLiteral("   ") << int(QMessageBox::Ok) << false << 0 << 0;
        QTest::newRow("missing") << QStringLiteral("no-command-47291") << int(QMessageBox::Ok) << false << 1 << 0;
        QTest::newRow("literal-markup") << QStringLiteral("<b>&command-not-present</b>") << int(QMessageBox::Ok) << false << 1 << 0;
        QTest::newRow("id-confirm") << QStringLiteral("test.search-one") << int(QMessageBox::Yes) << false << 1 << 1;
        QTest::newRow("name-confirm") << QStringLiteral("Unique Search Probe") << int(QMessageBox::Yes) << false << 1 << 1;
        QTest::newRow("case-trim-confirm") << QStringLiteral("  TEST.SEARCH-ONE  ") << int(QMessageBox::Yes) << false << 1 << 1;
        QTest::newRow("cancel") << QStringLiteral("test.search-one") << int(QMessageBox::No) << false << 1 << 0;
        QTest::newRow("escape-dialog") << QStringLiteral("test.search-one") << int(QMessageBox::No) << true << 1 << 0;
        QTest::newRow("return-default-no") << QStringLiteral("test.search-one") << int(QMessageBox::No) << false << 1 << 0;
        QTest::newRow("repeat-return-default-no") << QStringLiteral("test.search-one") << int(QMessageBox::No) << false << 1 << 0;
        QTest::newRow("keyboard-yes") << QStringLiteral("test.search-one") << int(QMessageBox::Yes) << false << 1 << 1;
        QTest::newRow("keypad-enter") << QStringLiteral("test.search-one") << int(QMessageBox::Yes) << false << 1 << 1;
        QTest::newRow("mouse-confirm") << QStringLiteral("test.search-one") << int(QMessageBox::Yes) << false << 1 << 1;
        QTest::newRow("mouse-cancel") << QStringLiteral("test.search-one") << int(QMessageBox::No) << false << 1 << 0;
        QTest::newRow("mouse-disabled") << QStringLiteral("test.search-disabled") << int(QMessageBox::Yes) << false << 1 << 0;
        QTest::newRow("multiple") << QStringLiteral("test.search-many") << int(QMessageBox::Ok) << false << 1 << 0;
        QTest::newRow("disabled") << QStringLiteral("test.search-disabled") << int(QMessageBox::Yes) << false << 1 << 0;
        QTest::newRow("unimplemented") << QStringLiteral("test.search-stub") << int(QMessageBox::Ok) << false << 1 << 0;
    }

    void commandSearchUsesRegistryConfirmation()
    {
        QFETCH(QString, query); QFETCH(int, answer); QFETCH(bool, escape);
        QFETCH(int, dialogs); QFETCH(int, calls);
        MainWindow window; window.resize(1024, 800); window.show(); window.activateWindow();
        auto *search = window.findChild<QLineEdit *>(QStringLiteral("commandSearch"));
        QVERIFY(search);
        int executed = 0;
        for (const QString &suffix : {QStringLiteral("one"), QStringLiteral("many-first"),
                                      QStringLiteral("many-second"), QStringLiteral("disabled"), QStringLiteral("stub")}) {
            Command command;
            command.id = QStringLiteral("test.search-") + suffix;
            command.text = suffix == QLatin1String("one") ? QStringLiteral("Unique Search Probe") : suffix;
            command.actionId = QStringLiteral("UI-004"); command.module = QStringLiteral("界面");
            command.description = QStringLiteral("仅用于测试的无副作用命令");
            if (suffix != QLatin1String("stub")) command.handler = [&] { ++executed; };
            command.enabled = suffix != QLatin1String("disabled");
            QVERIFY(CommandRegistry::instance().add(command));
        }
        const QByteArray tag = QTest::currentDataTag();
        const SearchConfirmation confirmation = tag == "return-default-no" ? SearchConfirmation::Return
            : tag == "repeat-return-default-no" ? SearchConfirmation::RepeatedReturn
            : tag == "keyboard-yes" ? SearchConfirmation::KeyboardYes : SearchConfirmation::Button;
        const SearchResult result = submitSearch(search, query, QMessageBox::StandardButton(answer), escape,
                                                true, [&] { QCOMPARE(executed, 0); }, confirmation,
                                                tag == "keypad-enter" ? Qt::Key_Enter : Qt::Key_Return, tag.startsWith("mouse-"));
        QCOMPARE(result.dialogs, dialogs); QCOMPARE(executed, calls);
        if (dialogs) QCOMPARE(result.format, Qt::PlainText);
        if (query.startsWith(QLatin1Char('<'))) QVERIFY(result.text.contains(query));
        if (query == QLatin1String("no-command-47291")) QVERIFY(result.text.contains(QStringLiteral("No command matches")));
        if (query == QLatin1String("test.search-many")) {
            QVERIFY(result.text.contains(QStringLiteral("many-first")));
            QVERIFY(result.text.contains(QStringLiteral("many-second")));
        }
        QVERIFY(!QApplication::activeModalWidget());
        // 模拟长按产生的自动重复事件，不能再次确认或执行。
        QKeyEvent repeat(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, QString(), true, 1);
        QApplication::sendEvent(search, &repeat);
        QCOMPARE(executed, calls); QVERIFY(!QApplication::activeModalWidget());
    }

    void commandSearchAnswersAnimatedEscapeOnce()
    {
        // 在所有平台复现 Qt 5.15 Cocoa 的 Escape 路径：真实 animateClick 需等待 100ms。
        // 旧的 1ms 回应轮询会不断重启该动画，导致没有 clicked/finished 信号并触发看门狗。
        class AnimatedEscape : public QObject {
        public:
            int presses = 0;
            bool animationPending = false;
            bool eventFilter(QObject *target, QEvent *event) override
            {
                if (event->type() != QEvent::KeyPress
                    || static_cast<QKeyEvent *>(event)->key() != Qt::Key_Escape)
                    return false;
                auto *box = qobject_cast<QMessageBox *>(target);
                auto *button = box ? box->button(QMessageBox::No) : nullptr;
                if (!button) qFatal("Expected animated Escape cancellation");
                ++presses;
                QSignalSpy clicks(box, &QMessageBox::buttonClicked);
                button->animateClick(100);
                animationPending = clicks.isEmpty() && button->isDown() && box->isVisible();
                event->accept();
                return true;
            }
        } animatedEscape;
        MainWindow window; window.resize(1024, 800); window.show(); window.activateWindow();
        auto *search = window.findChild<QLineEdit *>(QStringLiteral("commandSearch"));
        QVERIFY(search);
        int executed = 0, beforeAnswers = 0, buttonSignals = 0, finishedSignals = 0;
        Command command;
        command.id = QStringLiteral("test.animated-escape");
        command.text = QStringLiteral("Animated Escape Probe");
        command.handler = [&] { ++executed; };
        QVERIFY(CommandRegistry::instance().add(command));
        const SearchResult result = submitSearch(search, command.id, QMessageBox::No, true, true, [&] {
            ++beforeAnswers;
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            QVERIFY(box);
            box->installEventFilter(&animatedEscape);
            connect(box, &QMessageBox::buttonClicked, &window, [&](QAbstractButton *) { ++buttonSignals; });
            connect(box, &QDialog::finished, &window, [&](int) { ++finishedSignals; });
            QCOMPARE(executed, 0);
        });
        QCOMPARE(result.dialogs, 1);
        QCOMPARE(result.format, Qt::PlainText);
        QCOMPARE(beforeAnswers, 1);
        QCOMPARE(animatedEscape.presses, 1);
        QVERIFY(animatedEscape.animationPending);
        QCOMPARE(buttonSignals, 1);
        QCOMPARE(finishedSignals, 1);
        QCOMPARE(executed, 0);
        QVERIFY(!QApplication::activeModalWidget());
    }

    void commandSearchCancelsStaleQueuedInput()
    {
        // 原生 GUI 调用可能阻塞事件循环；留下同步的阶段标记，便于定位最后完成的一步。
        const auto phase = [](const char *id) {
            qInfo().nospace() << "queued-search phase=" << id
                              << " app=" << int(QGuiApplication::applicationState())
                              << " active=" << static_cast<const void *>(QApplication::activeWindow())
                              << " focus=" << static_cast<const void *>(QGuiApplication::focusWindow())
                              << " modal=" << static_cast<const void *>(QApplication::activeModalWidget());
            std::fflush(nullptr);
        };
        phase("01.construct.begin");
        QPointer<MainWindow> window = new MainWindow;
        phase("02.show.begin");
        window->show();
        phase("03.activate.begin");
        window->activateWindow();
        phase("04.activate.end");
        auto *search = window->findChild<QLineEdit *>(QStringLiteral("commandSearch"));
        QVERIFY(search);
        phase("05.prepare.begin");
        prepareSearchInput(search);
        phase("06.prepare.end");
        auto *submit = search->findChild<QAction *>(QStringLiteral("commandSearchSubmit"));
        QVERIFY(submit);
        QStringList calls;
        for (const QString &suffix : {QStringLiteral("first"), QStringLiteral("second")}) {
            Command command; command.id = QStringLiteral("test.queued-") + suffix; command.text = suffix;
            command.handler = [&, suffix] { calls << suffix; };
            QVERIFY(CommandRegistry::instance().add(command));
        }
        int prompts = 0;
        QString lastPrompt;
        QTimer responder; responder.setInterval(1);
        connect(&responder, &QTimer::timeout, [&] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box) return;
            ++prompts; lastPrompt = box->text();
            if (!box->button(QMessageBox::Yes)) qFatal("Expected queued command confirmation");
            phase("21.yes.begin");
            box->button(QMessageBox::Yes)->click();
            phase("22.yes.end");
        });
        QTimer::singleShot(2000, Qt::PreciseTimer, &responder, [] { qFatal("Queued search did not return"); });
        responder.start();
        phase("07.watchdog-armed");
        const auto drain = [&](const char *begin, const char *end) {
            phase(begin);
            QCoreApplication::processEvents();
            phase(end);
        };
        const auto enter = [&](const char *begin, const char *end) {
            phase(begin);
            QKeyEvent press(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
            QApplication::sendEvent(search, &press);
            phase(end);
        };
        search->setText(QStringLiteral("test.queued-first")); enter("08.return-escape.begin", "09.return-escape.end");
        QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        phase("10.escape.begin");
        QApplication::sendEvent(search, &escape);
        phase("11.escape.end");
        drain("12.escape-drain.begin", "13.escape-drain.end");
        QCOMPARE(prompts, 0); QVERIFY(calls.isEmpty()); QVERIFY(search->text().isEmpty());
        search->setText(QStringLiteral("test.queued-first")); enter("14.replace-return.begin", "15.replace-return.end");
        search->setText(QStringLiteral("test.queued-second"));
        drain("16.replace-drain.begin", "17.replace-drain.end");
        QCOMPARE(prompts, 0); QVERIFY(calls.isEmpty());
        // 未处理事件前混合回车与鼠标入口，只保留新查询的一次请求。
        search->setText(QStringLiteral("test.queued-first")); enter("18.first-return.begin", "19.first-return.end");
        search->setText(QStringLiteral("test.queued-second"));
        enter("20.second-return.begin", "20.second-return.end");
        enter("20.duplicate-return.begin", "20.duplicate-return.end");
        phase("20.submit.begin");
        submit->trigger();
        phase("20.submit.end");
        drain("20.submit-drain.begin", "23.submit-drain.end");
        QCOMPARE(prompts, 1); QCOMPARE(calls, QStringList{QStringLiteral("second")});
        QVERIFY(lastPrompt.contains(QStringLiteral("second"))); QVERIFY(!lastPrompt.contains(QStringLiteral("first")));
        search->setText(QStringLiteral("test.queued-first")); enter("24.followup-return.begin", "25.followup-return.end");
        drain("26.followup-drain.begin", "27.followup-drain.end");
        QCOMPARE(prompts, 2); QCOMPARE(calls, (QStringList{QStringLiteral("second"), QStringLiteral("first")}));
        // 排队期间销毁窗口，带上下文的回调必须自动取消。
        enter("28.teardown-return.begin", "29.teardown-return.end");
        phase("30.delete.begin");
        delete window.data();
        phase("31.delete.end");
        drain("32.teardown-drain.begin", "33.teardown-drain.end");
        QCOMPARE(prompts, 2); QCOMPARE(calls.size(), 2); QVERIFY(!QApplication::activeModalWidget());
    }

    void commandSearchAllowsOwnerDestruction_data()
    {
        QTest::addColumn<bool>("duringConfirmation");
        QTest::addColumn<QString>("query");
        QTest::newRow("command-deletes-owner") << false << QStringLiteral("test.destroy-owner");
        QTest::newRow("owner-deleted-during-modal") << true << QStringLiteral("test.destroy-owner");
        QTest::newRow("owner-deleted-during-empty-state") << true << QStringLiteral("no-command-47291");
        QTest::newRow("owner-deleted-during-multiple-results") << true << QStringLiteral("test.");
    }

    void commandSearchAllowsOwnerDestruction()
    {
        QFETCH(bool, duringConfirmation); QFETCH(QString, query);
        QPointer<MainWindow> window = new MainWindow;
        window->show(); window->activateWindow();
        auto *search = window->findChild<QLineEdit *>(QStringLiteral("commandSearch"));
        QVERIFY(search);
        prepareSearchInput(search);
        int executed = 0;
        Command command;
        command.id = QStringLiteral("test.destroy-owner");
        command.text = QStringLiteral("Owner Lifetime Probe");
        command.handler = [&] { ++executed; delete window.data(); };
        QVERIFY(CommandRegistry::instance().add(command));
        Command other = command; other.id = QStringLiteral("test.another-owner");
        QVERIFY(CommandRegistry::instance().add(other));
        QTimer responder;
        responder.setInterval(1);
        connect(&responder, &QTimer::timeout, [&] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box) return;
            responder.stop();
            if (duringConfirmation) delete window.data();
            else {
                if (!box->button(QMessageBox::Yes)) qFatal("Expected command confirmation");
                box->button(QMessageBox::Yes)->click();
            }
        });
        responder.start();
        search->setText(query);
        QTest::keyClick(search, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(window.isNull(), 2000);
        QVERIFY(window.isNull()); QCOMPARE(executed, duringConfirmation ? 0 : 1);
        QVERIFY(!QApplication::activeModalWidget());
    }

    void commandSearchProtectsCurrentSessionAndOriginalFiles()
    {
        QTemporaryDir directory; QVERIFY(directory.isValid());
        const QString left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        const QByteArray originalLeft("left original\r\n"), originalRight("right original\r\n");
        writeFile(left, originalLeft); writeFile(right, originalRight);
        MainWindow window; window.resize(1024, 800); window.show(); window.activateWindow();
        // 进入模态编辑器前，先确认主窗口已取得原生激活，保证关闭后有可恢复的窗口。
        QVERIFY2(QTest::qWaitForWindowExposed(&window, 2000), "Main window was not exposed before opening the text editor");
        QVERIFY2(QTest::qWaitForWindowActive(&window, 2000), "Main window was not active before opening the text editor");
        auto *first = qobject_cast<TextCompareSession *>(window.openComparison("text", left, right));
        QVERIFY(first);
        auto *pane = first->widget()->findChild<TextPane *>(QStringLiteral("rightTextPane"));
        QVERIFY(pane);
        QString editorSetupError;
        bool editorApplied = false;
        QTimer::singleShot(0, &window, [&] {
            const auto snapshot = [](const char *phase, QDialog *dialog, QWidget *editor) {
                qInfo() << "Text editor readiness" << phase
                        << "appState" << QGuiApplication::applicationState()
                        << "focusWindow" << QGuiApplication::focusWindow()
                        << "activeWindow" << QApplication::activeWindow()
                        << "focusWidget" << QApplication::focusWidget()
                        << "modalWidget" << QApplication::activeModalWidget()
                        << "dialog" << dialog << "editorFocused" << (editor && editor->hasFocus())
                        << "native" << (dialog ? dialog->windowHandle() : nullptr)
                        << "transientParent" << (dialog && dialog->windowHandle() ? dialog->windowHandle()->transientParent() : nullptr)
                        << "exposed" << (dialog && dialog->windowHandle() && dialog->windowHandle()->isExposed());
            };
            QPointer<QDialog> dialog;
            QPointer<QDialog> ownerModal;
            auto *modal = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            for (QObject *ancestor = modal; ancestor; ancestor = ancestor->parent()) {
                if (ancestor == &window) {
                    ownerModal = modal;
                    break;
                }
            }
            for (auto *candidate : window.findChildren<QDialog *>()) {
                if (candidate->isVisible() && candidate->findChild<QPlainTextEdit *>(QStringLiteral("textBufferEditor"))) {
                    dialog = candidate;
                    break;
                }
            }
            if (!dialog) dialog = ownerModal;
            QPointer<QPlainTextEdit> editor(dialog ? dialog->findChild<QPlainTextEdit *>(QStringLiteral("textBufferEditor")) : nullptr);
            auto *buttons = dialog ? dialog->findChild<QDialogButtonBox *>() : nullptr;
            QPointer<QPushButton> apply(buttons ? buttons->button(QDialogButtonBox::Apply) : nullptr);
            const auto failSetup = [&](const QString &message) {
                editorSetupError = message;
                snapshot("setup-failed", dialog, editor);
                if (dialog)
                    dialog->reject();
            };
            snapshot("discovered", dialog, editor);
            if (!dialog || !editor || !apply) {
                failSetup(QStringLiteral("Expected the modal text editor and its Apply button"));
                return;
            }
            // 等待 Cocoa 的原生键盘窗口，不把加入 Qt 模态栈等同于可输入。
            const bool nativeCocoa = QGuiApplication::platformName() == QStringLiteral("cocoa");
            const auto isReady = [&] {
                return dialog && editor && apply && dialog->isVisible()
                    && QApplication::activeModalWidget() == dialog.data()
                    && (!nativeCocoa || (dialog->windowHandle() && dialog->windowHandle()->isExposed()
                        && QGuiApplication::focusWindow() == dialog->windowHandle()
                        && QGuiApplication::applicationState() == Qt::ApplicationActive));
            };
            if (!QTest::qWaitFor(isReady, 2000)) {
                failSetup(QStringLiteral("Text editor did not become the native input window"));
                return;
            }
            editor->setFocus();
            if (!QTest::qWaitFor([&] { return isReady() && editor->hasFocus(); }, 2000)) {
                failSetup(QStringLiteral("Text editor did not acquire keyboard focus"));
                return;
            }
            QTest::keyClick(editor, Qt::Key_A, Qt::ControlModifier);
            QTest::keyClicks(editor, "edited fixture");
            snapshot("before-apply", dialog, editor);
            if (!isReady() || !editor->hasFocus()) {
                failSetup(QStringLiteral("Text editor lost focus before Apply"));
                return;
            }
            editorApplied = true;
            apply->click();
        });
        auto *edit = first->widget()->findChild<QPushButton *>(QStringLiteral("editRight"));
        QVERIFY(edit && edit->isEnabled());
        edit->click();
        qInfo() << "Text editor readiness after-exec"
                << "appState" << QGuiApplication::applicationState()
                << "focusWindow" << QGuiApplication::focusWindow() << "owner" << window.windowHandle()
                << "activeWindow" << QApplication::activeWindow() << "focusWidget" << QApplication::focusWidget()
                << "modalWidget" << QApplication::activeModalWidget();
        QVERIFY2(editorSetupError.isEmpty(), qPrintable(editorSetupError));
        QVERIFY(editorApplied);
        // Cocoa 关闭模态编辑器后可能尚未交还原生焦点；确认前置条件，不改命令响应时限。
        QVERIFY2(QTest::qWaitFor([] { return !QApplication::activeModalWidget(); }, 2000),
                 "Text editor was still modal after Apply");
        window.activateWindow();
        QVERIFY2(QTest::qWaitForWindowActive(&window, 2000), "Main window was not reactivated after applying the text edit");
        QVERIFY(first->isDirty());
        const QString edited = pane->toPlainText();
        auto *search = window.findChild<QLineEdit *>(QStringLiteral("commandSearch"));
        QVERIFY(search);
        // 为有歧义的 Save/Save As 子串建立测试别名，执行体仍是应用注册的保存处理器。
        const Command *save = CommandRegistry::instance().find(QStringLiteral("file.save"));
        QVERIFY(save); Command alias = *save;
        alias.id = QStringLiteral("test.fixture-save"); alias.text = QStringLiteral("Fixture Save Probe");
        alias.sessionTypes = QStringList{QStringLiteral("text")};
        alias.enabledWhen = [&window] { auto *current = sessions(window)->currentSession(); return current && current->canSave(); };
        QVERIFY(CommandRegistry::instance().add(alias));
        QCOMPARE(submitSearch(search, alias.id, QMessageBox::No).dialogs, 1);
        QCOMPARE(readFile(left), originalLeft); QCOMPARE(readFile(right), originalRight);
        QCOMPARE(pane->toPlainText(), edited); QVERIFY(first->isDirty());
        QCOMPARE(submitSearch(search, alias.id, QMessageBox::No, true).dialogs, 1);
        QCOMPARE(readFile(left), originalLeft); QCOMPARE(readFile(right), originalRight);
        QVERIFY(first->isDirty());
        QCOMPARE(submitSearch(search, alias.id, QMessageBox::No, false, false, {},
                              SearchConfirmation::RepeatedReturn).dialogs, 1);
        QCOMPARE(readFile(left), originalLeft); QCOMPARE(readFile(right), originalRight);
        QCOMPARE(pane->toPlainText(), edited); QVERIFY(first->isDirty());
        auto *second = window.openComparison("text", left, right); QVERIFY(second);
        QCOMPARE(submitSearch(search, alias.id, QMessageBox::Yes).dialogs, 1);
        QCOMPARE(readFile(left), originalLeft); QCOMPARE(readFile(right), originalRight);
        QVERIFY(first->isDirty()); QVERIFY(!second->isDirty());
        sessions(window)->setCurrentWidget(first->widget());
        // 确认框打开后切换到主页，执行时仍必须重新校验当前上下文。
        QCOMPARE(submitSearch(search, alias.id, QMessageBox::Yes, false, false, [&] {
            sessions(window)->setCurrentWidget(sessions(window)->homePage());
        }).dialogs, 1);
        QCOMPARE(readFile(left), originalLeft); QCOMPARE(readFile(right), originalRight);
        QVERIFY(first->isDirty());
        sessions(window)->setCurrentWidget(first->widget());
        QCOMPARE(submitSearch(search, alias.id, QMessageBox::Yes).dialogs, 1);
        QCOMPARE(readFile(left), originalLeft); QCOMPARE(readFile(right), QByteArray("edited fixture"));
        QVERIFY(!first->isDirty()); QVERIFY(!second->isDirty());
        QCOMPARE(submitSearch(search, alias.id, QMessageBox::Yes).dialogs, 1);
        QCOMPARE(readFile(left), originalLeft); QCOMPARE(readFile(right), QByteArray("edited fixture"));
        QVERIFY(sessions(window)->closeAllSessions());
    }

    void openingInvalidPathsReportsFailureButKeepsRepairTab()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString left = directory.filePath("left.csv");
        const QString right = directory.filePath("right.csv");
        writeFile(left, "id,value\n1,left\n");
        writeFile(right, "id,value\n1,\"unterminated");
        MainWindow window;
        QVERIFY(!window.openPaths({left, right}, QStringLiteral("table")));
        auto *failed = qobject_cast<TableCompareSession *>(sessions(window)->currentSession());
        QVERIFY(failed);
        QVERIFY(failed->state() != CompareSession::State::Open);
        QCOMPARE(failed->rightPath(), right);

        writeFile(right, "id,value\n1,right\n");
        QVERIFY(window.openPaths({left, right}, QStringLiteral("table")));
        auto *opened = qobject_cast<TableCompareSession *>(sessions(window)->currentSession());
        QVERIFY(opened);
        QCOMPARE(opened->state(), CompareSession::State::Open);
    }

    void opensTextFolderHexTableAndArchiveInActualTabs()
    {
        QTemporaryDir directory;
        const auto left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        writeFile(left, "a\nleft\nend\n"); writeFile(right, "a\nright\nend\n");
        MainWindow window;
        auto *area = sessions(window);
        QVERIFY(window.openPaths({left, right}));
        auto *text = qobject_cast<TextCompareSession *>(area->currentSession());
        QVERIFY(text); QCOMPARE(text->state(), CompareSession::State::Open);
        // `left` 与 `right` 的相似度只有 22（只有一个公共字符 `t`），低于出厂阈值 50，
        // 于是这一处是「删除 + 新增」两块——但仍然是**一处改动**（块下标连续）。
        // 两个数都断言：差异块数是差异引擎的口径，「一处改动」是导航/状态栏的口径。
        QCOMPARE(text->comparison().differences.size(), 2);
        QCOMPARE(text->differenceCount(), 1);
        QVERIFY(text->widget()->findChild<TextPane *>("leftTextPane"));
        const QString screenshot = qEnvironmentVariable("LQCOMPARE_APP_SCREENSHOT_PATH");
        if (!screenshot.isEmpty()) {
            window.resize(1440, 900); window.show(); QTest::qWait(100);
            QVERIFY(window.grab().save(screenshot));
        }

        const auto leftDir = directory.filePath("folder-left"), rightDir = directory.filePath("folder-right");
        QVERIFY(QDir().mkpath(leftDir)); QVERIFY(QDir().mkpath(rightDir));
        writeFile(leftDir + "/item.txt", "left"); writeFile(rightDir + "/item.txt", "right");
        QVERIFY(window.openPaths({leftDir, rightDir}));
        auto *folder = qobject_cast<FolderCompareSession *>(area->currentSession());
        QVERIFY(folder); QCOMPARE(folder->state(), CompareSession::State::Open);
        QTRY_VERIFY_WITH_TIMEOUT(!folder->isScanning(), 5000);
        QVERIFY(!folder->result().entries.isEmpty());

        const auto leftBin = directory.filePath("left.bin"), rightBin = directory.filePath("right.bin");
        writeFile(leftBin, QByteArray::fromHex("00010203")); writeFile(rightBin, QByteArray::fromHex("00010903"));
        QVERIFY(window.openPaths({leftBin, rightBin}));
        auto *hex = qobject_cast<HexCompareSession *>(area->currentSession());
        QVERIFY(hex); QCOMPARE(hex->state(), CompareSession::State::Open);

        const auto leftCsv = directory.filePath("left.csv"), rightCsv = directory.filePath("right.csv");
        writeFile(leftCsv, "id,value\n1,left\n"); writeFile(rightCsv, "id,value\n1,right\n");
        QVERIFY(window.openPaths({leftCsv, rightCsv}, QStringLiteral("table")));
        auto *table = qobject_cast<TableCompareSession *>(area->currentSession());
        QVERIFY(table); QCOMPARE(table->state(), CompareSession::State::Open);

        const QString archiveFixtures = QFINDTESTDATA("../Archive/fixtures");
        QVERIFY(!archiveFixtures.isEmpty());
        const auto leftZip = directory.filePath("left.zip"), rightZip = directory.filePath("right.zip");
        QVERIFY(QFile::copy(archiveFixtures + "/compare-left.zip", leftZip));
        QVERIFY(QFile::copy(archiveFixtures + "/compare-right.zip", rightZip));
        QVERIFY(window.openPaths({leftZip, rightZip}));
        auto *archive = qobject_cast<ArchiveCompareSession *>(area->currentSession());
        QVERIFY(archive); QCOMPARE(archive->state(), CompareSession::State::Open);
        QVERIFY(archive->hasComparison());
        QCOMPARE(area->sessionCount(), 5);
        QVERIFY(area->closeAllSessions());
        QCOMPARE(area->sessionCount(), 0);
    }

    void folderCompareSelectedFilesOpensRealMappedChild_data()
    {
        QTest::addColumn<bool>("tableMode");
        QTest::newRow("different-text-file-names") << false;
        QTest::newRow("different-csv-file-names") << true;
    }

    void folderCompareSelectedFilesOpensRealMappedChild()
    {
        QFETCH(bool, tableMode);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto left = directory.filePath("left"), right = directory.filePath("right");
        QVERIFY(QDir().mkpath(left + "/run old"));
        QVERIFY(QDir().mkpath(right + "/run new"));
        const QString suffix = tableMode ? QStringLiteral(".csv") : QStringLiteral(".txt");
        const QString leftRelative = QStringLiteral("run old/测量 A") + suffix;
        const QString rightRelative = QStringLiteral("run new/测量 B") + suffix;
        const auto leftFile = left + "/" + leftRelative;
        const auto rightFile = right + "/" + rightRelative;
        const QByteArray leftBytes = tableMode ? QByteArray("id,value\nA,10\n") : QByteArray("old measurement\n");
        const QByteArray rightBytes = tableMode ? QByteArray("id,value\nA,20\n") : QByteArray("new measurement\n");
        writeFile(leftFile, leftBytes);
        writeFile(rightFile, rightBytes);
        writeFile(left + "/anchor.txt", "same anchor\n");
        writeFile(right + "/anchor.txt", "same anchor\n");
        MainWindow window;
        window.resize(1650, 850);
        window.show();
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        auto *area = sessions(window);
        auto *folder = qobject_cast<FolderCompareSession *>(window.openComparison("folder", left, right));
        QVERIFY(folder && area && folder->widget());
        QTRY_VERIFY_WITH_TIMEOUT(!folder->isScanning(), 5000);
        QCOMPARE(folder->state(), CompareSession::State::Open);
        QCOMPARE(area->sessionCount(), 1);
        auto *leftTree = folder->widget()->findChild<QTreeView *>("folderLeftTree");
        auto *rightTree = folder->widget()->findChild<QTreeView *>("folderRightTree");
        QVERIFY(leftTree && rightTree);
        auto *model = leftTree->model();
        QCOMPARE(rightTree->model(), model);
        const auto pathIndex = [&](const QString &path) {
            QModelIndex parent;
            QString accumulated;
            for (const auto &part : path.split(QLatin1Char('/'))) {
                if (!accumulated.isEmpty()) accumulated += QLatin1Char('/');
                accumulated += part;
                QModelIndex next;
                for (int row = 0; row < model->rowCount(parent); ++row) {
                    const auto index = model->index(row, 0, parent);
                    if (index.data(Qt::UserRole + 1).toString() == accumulated) {
                        next = index;
                        break;
                    }
                }
                if (!next.isValid()) return QModelIndex();
                parent = next;
            }
            return parent;
        };
        const auto clickFile = [&](QTreeView *tree, const QString &relative) {
            auto index = pathIndex(relative);
            if (!index.isValid()) return false;
            if (tree == rightTree) index = index.siblingAtColumn(4);
            tree->scrollTo(index, QAbstractItemView::EnsureVisible);
            QApplication::processEvents();
            const QRect hit = tree->visualRect(index).intersected(tree->viewport()->rect());
            if (hit.isEmpty() || tree->indexAt(hit.center()) != index) return false;
            QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, hit.center());
            QApplication::processEvents();
            return tree->currentIndex() == index;
        };
        QVERIFY2(clickFile(leftTree, leftRelative), "Real left tree selection");
        QVERIFY2(clickFile(rightTree, rightRelative), "Real right tree selection");
        QCOMPARE(leftTree->selectionModel()->selectedRows().size(), 1);
        QCOMPARE(rightTree->selectionModel()->selectedRows().size(), 1);
        QCOMPARE(area->sessionCount(), 1);
        const QPersistentModelIndex leftIndex(leftTree->currentIndex()), rightIndex(rightTree->currentIndex());
        const auto leftSelection = leftTree->selectionModel()->selectedRows();
        const auto rightSelection = rightTree->selectionModel()->selectedRows();
        const auto leftParent = pathIndex(QStringLiteral("run old"));
        const auto rightParent = pathIndex(QStringLiteral("run new"));
        QVERIFY(leftParent.isValid() && rightParent.isValid()
                && leftTree->isExpanded(leftParent) && rightTree->isExpanded(rightParent));
        QSignalSpy scanFinished(folder, &FolderCompareSession::scanFinished);
        auto *button = folder->widget()->findChild<QPushButton *>("folderCompareSelectedFiles");
        QVERIFY2(button, "Missing actual Compare Selected Files command in folder session");
        QVERIFY(button->isVisible() && button->isEnabled());
        const QPoint center = button->mapTo(&window, button->rect().center());
        QCOMPARE(window.childAt(center), static_cast<QWidget *>(button));
        QTest::mouseClick(button, Qt::LeftButton, Qt::NoModifier, button->rect().center());
        QTRY_COMPARE(area->sessionCount(), 2);
        auto *child = area->currentSession();
        QVERIFY(child && child != folder && child->state() == CompareSession::State::Open);
        if (tableMode) {
            auto *table = qobject_cast<TableCompareSession *>(child);
            QVERIFY(table);
            QCOMPARE(QDir::fromNativeSeparators(table->leftPath()), leftFile);
            QCOMPARE(QDir::fromNativeSeparators(table->rightPath()), rightFile);
            QCOMPARE(table->leftDocument().rows.at(0).at(1), QStringLiteral("10"));
            QCOMPARE(table->rightDocument().rows.at(0).at(1), QStringLiteral("20"));
        } else {
            auto *text = qobject_cast<TextCompareSession *>(child);
            QVERIFY(text);
            QCOMPARE(QDir::fromNativeSeparators(text->leftPath()), leftFile);
            QCOMPARE(QDir::fromNativeSeparators(text->rightPath()), rightFile);
        }
        QVERIFY(!child->isDirty());
        QCOMPARE(readFile(leftFile), leftBytes);
        QCOMPARE(readFile(rightFile), rightBytes);

        area->setCurrentWidget(folder->widget());
        QTRY_COMPARE(area->currentSession(), static_cast<CompareSession *>(folder));
        QVERIFY(leftIndex.isValid() && rightIndex.isValid());
        QCOMPARE(leftTree->currentIndex(), QModelIndex(leftIndex));
        QCOMPARE(rightTree->currentIndex(), QModelIndex(rightIndex));
        QCOMPARE(leftTree->selectionModel()->selectedRows(), leftSelection);
        QCOMPARE(rightTree->selectionModel()->selectedRows(), rightSelection);
        QVERIFY(leftTree->isExpanded(leftParent) && rightTree->isExpanded(rightParent));
        QCOMPARE(scanFinished.count(), 0);
        QVERIFY(!folder->isDirty() && !folder->canSave());
        QCOMPARE(readFile(leftFile), leftBytes);
        QCOMPARE(readFile(rightFile), rightBytes);
        QCOMPARE(readFile(left + "/anchor.txt"), QByteArray("same anchor\n"));
        QCOMPARE(readFile(right + "/anchor.txt"), QByteArray("same anchor\n"));
    }

    void destroyingWindowBeforeDeferredSessionDeletion_data()
    {
        QTest::addColumn<int>("closedCount");
        QTest::newRow("open-tabs") << 0;
        QTest::newRow("one-closed-tab") << 1;
        QTest::newRow("all-tabs-closed") << 3;
    }

    void destroyingWindowBeforeDeferredSessionDeletion()
    {
        QFETCH(int, closedCount);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("text.txt");
        writeFile(path, "contents\n");
        QScopedPointer<MainWindow> window(new MainWindow);
        auto *area = sessions(*window);
        QVERIFY(area);
        QList<QPointer<CompareSession>> trackedSessions;
        QList<QPointer<QWidget>> trackedViews;
        for (int i = 0; i < 3; ++i) {
            auto *session = window->openComparison("text", path, path);
            QVERIFY(session);
            trackedSessions.append(session);
            trackedViews.append(session->widget());
        }
        for (int i = 0; i < closedCount; ++i) {
            QVERIFY(area->closeSession(area->indexOf(trackedViews.at(i))));
            // DeferredDelete 尚未执行，已关闭会话仍然是窗口的子对象。
            QVERIFY(!trackedSessions.at(i).isNull());
            QCOMPARE(trackedSessions.at(i)->state(), CompareSession::State::Closed);
        }
        QCOMPARE(area->sessionCount(), 3 - closedCount);
        // 故意不处理事件：关闭标签后立即退出，也必须先断开会话回调。
        window.reset();
        for (const auto &session : trackedSessions) QVERIFY(session.isNull());
        for (const auto &view : trackedViews) QVERIFY(view.isNull());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
    }

    void activeTabDirtyStateAndQatSaveTrackCurrentBuffer()
    {
        QTemporaryDir directory;
        const auto left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        writeFile(left, "left\n"); writeFile(right, "right\n");
        MainWindow window;
        auto *first = qobject_cast<TextCompareSession *>(window.openComparison("text", left, right));
        QVERIFY(first);
        QVERIFY(first->setText(false, "edited\n"));
        QVERIFY(qatAction(window, "file.save")->isEnabled());
        QVERIFY(qatAction(window, "edit.undo")->isEnabled());
        auto *second = window.openComparison("text", left, right);
        QVERIFY(second);
        QVERIFY(!qatAction(window, "file.save")->isEnabled());
        QVERIFY(!qatAction(window, "edit.undo")->isEnabled());
        auto *area = sessions(window);
        area->setCurrentWidget(first->widget());
        QCOMPARE(area->currentSession(), static_cast<CompareSession *>(first));
        QVERIFY(qatAction(window, "file.save")->isEnabled());
        qatAction(window, "file.save")->trigger();
        QCOMPARE(readFile(right), QByteArray("edited\n"));
        QVERIFY(!first->isDirty());
        QVERIFY(!qatAction(window, "file.save")->isEnabled());
        area->setCurrentWidget(area->homePage());
        QVERIFY(!qatAction(window, "nav.nextdiff")->isEnabled());
        QVERIFY(!qatAction(window, "edit.undo")->isEnabled());
    }

    void dirtyWindowCloseCancelThenTabSaveClosesSafely()
    {
        QTemporaryDir directory;
        const auto path = directory.filePath("editable.txt");
        writeFile(path, "original\n");
        MainWindow window;
        window.resize(1280, 800); window.show();
        auto *text = qobject_cast<TextCompareSession *>(window.openComparison("text", {}, path));
        QVERIFY(text); QVERIFY(text->setText(false, "saved at close\n"));
        QPointer<CompareSession> tracked(text);
        bool cancelPromptShown = false;
        clickNextPrompt(QMessageBox::Cancel, &cancelPromptShown);
        QVERIFY(!window.close());
        QVERIFY(cancelPromptShown);
        QVERIFY(window.isVisible());
        QCOMPARE(sessions(window)->sessionCount(), 1);
        QCOMPARE(readFile(path), QByteArray("original\n"));
        bool savePromptShown = false;
        clickNextPrompt(QMessageBox::Save, &savePromptShown);
        QVERIFY(CommandRegistry::instance().trigger(QStringLiteral("session.close")));
        QVERIFY(savePromptShown);
        QCOMPARE(readFile(path), QByteArray("saved at close\n"));
        QCOMPARE(sessions(window)->sessionCount(), 0);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(tracked.isNull());
    }

    void sessionDefinitionRestoresEncodingBeforeOpening()
    {
        QTemporaryDir directory;
        const auto left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        writeFile(left, QByteArray::fromHex("636166e90d0a"));
        writeFile(right, QByteArray::fromHex("434146c90a"));
        SessionDocument document;
        document.typeId = "text"; document.leftPath = left; document.rightPath = right;
        document.settings.insert("text.leftEncoding", QStringLiteral("ISO-8859-1"));
        document.settings.insert("text.rightEncoding", QStringLiteral("ISO-8859-1"));
        document.settings.insert("text.ignoreCase", true);
        document.settings.insert("text.ignoreEol", true);
        const auto definition = directory.filePath("comparison.lqc");
        QString error;
        QVERIFY2(document.save(definition, &error), qPrintable(error));
        MainWindow window;
        QVERIFY(window.openSessionFile(definition));
        auto *text = qobject_cast<TextCompareSession *>(sessions(window)->currentSession());
        QVERIFY(text); QCOMPARE(text->state(), CompareSession::State::Open);
        QCOMPARE(text->leftDocument().codecName(), QByteArray("ISO-8859-1"));
        QCOMPARE(text->leftDocument().decodingErrors(), 0);
        QVERIFY(text->leftDocument().canEdit());
        QCOMPARE(text->leftDocument().normalizedText(), QString::fromUtf8(QByteArray::fromHex("636166c3a90a")));
        QCOMPARE(text->comparison().differences.size(), 0);
        QVERIFY(text->comparison().ignoredBlocks > 0);
        QCOMPARE(text->property("definitionFile").toString(), definition);
    }

    void commandLineReadOnlySurvivesUiAndPublicApi()
    {
        QTemporaryDir directory;
        writeFile(directory.filePath("left.txt"), "source\n");
        writeFile(directory.filePath("right.txt"), "destination\n");
        MainWindow window;
        Cli::Request request;
        request.sessionType = "text"; request.left = "left.txt"; request.right = "right.txt";
        request.leftReadOnly = true; request.rightReadOnly = true;
        QVERIFY(window.openRequest(request, directory.path()));
        auto *text = qobject_cast<TextCompareSession *>(sessions(window)->currentSession());
        QVERIFY(text); QVERIFY(text->isSideReadOnly(true)); QVERIFY(text->isSideReadOnly(false));
        QString error;
        QVERIFY(!text->setText(false, "must not write\n", &error));
        QVERIFY(!text->copyDifference(true, &error));
        QVERIFY(!text->saveSideAs(false, directory.filePath("forbidden.txt"), true, &error));
        QVERIFY(!qatAction(window, "file.save")->isEnabled());
        QVERIFY(!CommandRegistry::instance().find("file.editable")->enabled);
        QVERIFY(!CommandRegistry::instance().trigger("file.editable"));
        QVERIFY(!CommandRegistry::instance().find("file.saveas")->enabled);
        QVERIFY(!text->widget()->findChild<QPushButton *>("editRight")->isEnabled());
        QVERIFY(!QFile::exists(directory.filePath("forbidden.txt")));
        QCOMPARE(readFile(directory.filePath("right.txt")), QByteArray("destination\n"));
    }

    void unifiedDifferenceShortcutsHaveOneActiveBinding()
    {
        QTemporaryDir directory;
        const auto left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        writeFile(left, "a\nleft one\nb\nleft two\nc\n");
        writeFile(right, "a\nright one\nb\nright two\nc\n");
        MainWindow window;
        window.resize(1280, 800); window.show(); window.activateWindow();
        auto *text = qobject_cast<TextCompareSession *>(window.openComparison("text", left, right));
        QVERIFY(text); QCOMPARE(text->comparison().differences.size(), 2);
        QVERIFY(!text->usesLocalShortcuts());
        auto *pane = text->widget()->findChild<TextPane *>("rightTextPane");
        QVERIFY(pane); pane->setFocus();
        QTest::qWait(50);
        QShortcut *next = nullptr;
        int activeNext = 0, activePrevious = 0;
        for (QShortcut *shortcut : window.findChildren<QShortcut *>()) {
            if (!shortcut->isEnabled()) continue;
            if (shortcut->key() == QKeySequence(Qt::Key_F8)) { ++activeNext; next = shortcut; }
            if (shortcut->key() == QKeySequence(Qt::Key_F7)) ++activePrevious;
        }
        QCOMPARE(activeNext, 1); QCOMPARE(activePrevious, 1); QVERIFY(next);
        QSignalSpy ambiguous(next, &QShortcut::activatedAmbiguously);
        QSignalSpy activated(next, &QShortcut::activated);
        text->firstDifference();
        QTest::keyClick(pane, Qt::Key_F8);
        QTRY_COMPARE_WITH_TIMEOUT(text->currentDifference(), 1, 1000);
        QCOMPARE(activated.count(), 1); QCOMPARE(ambiguous.count(), 0);
        QTest::keyClick(pane, Qt::Key_F7);
        QTRY_COMPARE_WITH_TIMEOUT(text->currentDifference(), 0, 1000);
    }

    void tableDifferenceShortcutsFollowKeyboardSelection_data()
    {
        QTest::addColumn<bool>("leftSide");
        QTest::newRow("left") << true;
        QTest::newRow("right") << false;
    }

    void tableDifferenceShortcutsFollowKeyboardSelection()
    {
        QFETCH(bool, leftSide);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.csv");
        const auto rightPath = directory.filePath("right.csv");
        const QByteArray leftBytes("id,value\n1,left1\n2,left2\n3,left3\n");
        const QByteArray rightBytes("id,value\n1,right1\n2,right2\n3,right3\n");
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        MainWindow window;
        window.resize(1280, 800);
        window.show();
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QVERIFY(window.openPaths({leftPath, rightPath}, QStringLiteral("table")));
        auto *session = qobject_cast<TableCompareSession *>(sessions(window)->currentSession());
        QVERIFY(session && session->widget());
        auto *active = session->widget()->findChild<QTableView *>(leftSide ? "leftTable" : "rightTable");
        auto *other = session->widget()->findChild<QTableView *>(leftSide ? "rightTable" : "leftTable");
        QVERIFY(active && other);
        active->setFocus();
        QTRY_VERIFY(active->hasFocus());
        QCOMPARE(session->comparison().differences.size(), 3);
        QCOMPARE(session->currentDifference(), 0);
        QTest::keyClick(active, Qt::Key_Down);
        QCOMPARE(active->currentIndex().row(), 1);
        QCOMPARE(session->currentDifference(), 1);
        QCOMPARE(other->currentIndex().row(), 1);
        // F8/F7 must navigate relative to the keyboard-selected difference.
        QTest::keyClick(active, Qt::Key_F8);
        QTRY_COMPARE_WITH_TIMEOUT(session->currentDifference(), 2, 1000);
        QCOMPARE(active->currentIndex().row(), 2);
        QCOMPARE(other->currentIndex().row(), 2);
        QTest::keyClick(active, Qt::Key_F7);
        QTRY_COMPARE_WITH_TIMEOUT(session->currentDifference(), 1, 1000);
        QCOMPARE(active->currentIndex().row(), 1);
        QCOMPARE(other->currentIndex().row(), 1);
        QVERIFY(!session->isDirty() && !session->canSave());
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
    }

    void mergeFindRegistryTracksPaneAndSession_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("left-registry-and-native-repeat") << 0;
        QTest::newRow("output-registry-and-native-repeat") << 1;
        QTest::newRow("existing-text-find-registry-control") << 2;
    }

    void mergeFindRegistryTracksPaneAndSession()
    {
        QFETCH(int, mode);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QByteArray baseBytes("B Needle first\nsame anchor\nB Needle second\n"),
            leftBytes("L Needle first\nsame anchor\nL Needle second\n"),
            rightBytes("R Needle first\nsame anchor\nR Needle second\n"),
            oldOutput("confirmed existing output\n");
        Cli::Request request;
        request.sessionType = QStringLiteral("text-merge");
        request.base = directory.filePath("base.txt");
        request.left = directory.filePath("left.txt");
        request.right = directory.filePath("right.txt");
        request.output = directory.filePath("output.txt");
        writeFile(request.base, baseBytes);
        writeFile(request.left, leftBytes);
        writeFile(request.right, rightBytes);
        writeFile(request.output, oldOutput);
        MainWindow window;
        window.resize(1700, 850);
        window.show();
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        auto *area = sessions(window);
        QVERIFY(area);
        auto &registry = CommandRegistry::instance();
        auto bound = [&](const QString &id) -> QAction * {
            for (auto *candidate : window.findChildren<QAction *>())
                if (candidate->property("commandId").toString() == id
                    && candidate->objectName() == QStringLiteral("cmd_") + id) return candidate;
            return nullptr;
        };
        auto *findAction = bound(QStringLiteral("edit.find"));
        auto *next = bound(QStringLiteral("edit.findnext"));
        auto *previous = bound(QStringLiteral("edit.findprevious"));
        QVERIFY(findAction && next && previous);
        if (mode == 2) {
            auto *text = qobject_cast<TextCompareSession *>(window.openComparison("text", request.left, request.right));
            QVERIFY(text && text->widget());
            auto *pane = text->widget()->findChild<TextPane *>("leftTextPane");
            QVERIFY(pane && text->goToLine(1, true));
            QTRY_VERIFY(pane->hasFocus());
            QVERIFY(registry.find("edit.find") && registry.find("edit.find")->enabled && findAction->isEnabled());
            const auto search = TestSupport::answerFindDialog(QStringLiteral("Needle"), true, [&] {
                QTest::keySequence(pane, QKeySequence::Find);
            }, false, true, true);
            QVERIFY2(search.ok(true), qPrintable(search.diagnostic));
            TestSupport::settleFindDialogOwner(&window);
            QVERIFY(QTest::qWaitForWindowActive(&window));
            QTRY_VERIFY(pane->hasFocus());
            QVERIFY(next->isEnabled() && previous->isEnabled());
            QTest::keyClick(pane, Qt::Key_F3);
            QTRY_COMPARE(pane->lineNumbers().value(pane->textCursor().blockNumber(), -1), 2);
            QVERIFY(!text->isDirty());
            QCOMPARE(readFile(request.left), leftBytes);
            QCOMPARE(readFile(request.right), rightBytes);
            return;
        }
        QVERIFY(window.openRequest(request));
        auto *first = qobject_cast<TextMergeSession *>(area->currentSession());
        QVERIFY(first && first->widget());
        const auto paneName = mode == 0 ? QStringLiteral("mergeLeftPane") : QStringLiteral("mergeOutputPane");
        auto *pane = first->widget()->findChild<QPlainTextEdit *>(paneName);
        QVERIFY(pane && pane->isVisible());
        auto focusAtStart = [](QPlainTextEdit *edit) {
            edit->moveCursor(QTextCursor::Start);
            edit->setFocus();
        };
        focusAtStart(pane);
        QTRY_VERIFY(pane->hasFocus());
        QVERIFY(registry.find("edit.find") && registry.find("edit.find")->enabled);
        QVERIFY(findAction->isEnabled());
        QVERIFY(!next->isEnabled() && !previous->isEnabled());
        const auto baselineOutput = first->outputText();
        const auto baselineRevision = first->dirtyRevision();
        QSignalSpy changed(first, &TextMergeSession::mergeChanged);
        const QString sentinel = QStringLiteral("merge registry Find clipboard sentinel");
        QApplication::clipboard()->setText(sentinel);
        auto hit = [](QPlainTextEdit *active, int line, const QString &needle) {
            return active->textCursor().blockNumber() == line
                && active->textCursor().selectedText() == needle;
        };
        // The actual window-bound QAction, not a direct session helper, opens
        // a native Find dialog targeting the last focused visible merge pane.
        const auto search = TestSupport::answerFindDialog(QStringLiteral("Needle"), true, [&] {
            findAction->trigger();
        }, false, true, true);
        QVERIFY2(search.ok(true), qPrintable(search.diagnostic));
        QVERIFY(search.matchCaseAvailable && search.initialText.isEmpty());
        QVERIFY(search.dialogTitle.contains(mode == 0 ? QStringLiteral("left") : QStringLiteral("output"), Qt::CaseInsensitive));
        TestSupport::settleFindDialogOwner(&window);
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QTRY_VERIFY(pane->hasFocus());
        QVERIFY(hit(pane, 0, QStringLiteral("Needle")));
        QVERIFY(next->isEnabled() && previous->isEnabled());
        QTest::keyClick(pane, Qt::Key_F3);
        QTRY_VERIFY(hit(pane, 2, QStringLiteral("Needle")));
        next->trigger(); QTRY_VERIFY(hit(pane, 0, QStringLiteral("Needle")));
        previous->trigger(); QTRY_VERIFY(hit(pane, 2, QStringLiteral("Needle")));
        QTest::keyClick(pane, Qt::Key_F3, Qt::ShiftModifier);
        QTRY_VERIFY(hit(pane, 0, QStringLiteral("Needle")));

        // A new merge tab has no previous search term or enabled repeat.
        Cli::Request other = request;
        other.output = directory.filePath("second-output.txt");
        other.base = directory.filePath("second-base.txt");
        other.left = directory.filePath("second-left.txt");
        other.right = directory.filePath("second-right.txt");
        const QByteArray secondBase("B Other first\nsame other anchor\nB Other second\n"),
            secondLeft("L Other first\nsame other anchor\nL Other second\n"),
            secondRight("R Other first\nsame other anchor\nR Other second\n");
        writeFile(other.base, secondBase);writeFile(other.left, secondLeft);writeFile(other.right, secondRight);
        QVERIFY(window.openRequest(other));
        auto *second = qobject_cast<TextMergeSession *>(area->currentSession());
        QVERIFY(second && second != first && second->widget());
        auto *secondPane = second->widget()->findChild<QPlainTextEdit *>(paneName);
        QVERIFY(secondPane);
        focusAtStart(secondPane);
        QTRY_VERIFY(secondPane->hasFocus());
        QVERIFY(findAction->isEnabled() && !next->isEnabled() && !previous->isEnabled());
        const auto secondQuery = TestSupport::answerFindDialog(QStringLiteral("Other"), true, [&] {
            QTest::keySequence(secondPane, QKeySequence::Find);
        }, false, true, true);
        QVERIFY2(secondQuery.ok(true), qPrintable(secondQuery.diagnostic));
        QVERIFY(secondQuery.initialText.isEmpty() && !secondQuery.initialMatchCase);
        TestSupport::settleFindDialogOwner(&window);
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QTRY_VERIFY(secondPane->hasFocus());
        QVERIFY(hit(secondPane, 0, QStringLiteral("Other")));
        QTest::keyClick(secondPane, Qt::Key_F3);
        QTRY_VERIFY(hit(secondPane, 2, QStringLiteral("Other"))); // lowercase anchor is not a case-sensitive match

        area->setCurrentWidget(first->widget());
        pane->setFocus();
        QTRY_VERIFY(pane->hasFocus());
        QVERIFY(next->isEnabled() && previous->isEnabled());
        QTest::keyClick(pane, Qt::Key_F3);
        QTRY_VERIFY(hit(pane, 2, QStringLiteral("Needle")));
        QCOMPARE(first->outputText(), baselineOutput);
        QCOMPARE(first->dirtyRevision(), baselineRevision);
        QVERIFY(!first->isDirty() && !first->canUndo() && first->unresolvedCount() == 2 && changed.isEmpty());
        QVERIFY(!second->isDirty() && !second->canUndo() && second->unresolvedCount() == 2 && !QFile::exists(other.output));
        QCOMPARE(readFile(request.base), baseBytes);
        QCOMPARE(readFile(request.left), leftBytes);
        QCOMPARE(readFile(request.right), rightBytes);
        QCOMPARE(readFile(request.output), oldOutput);
        QCOMPARE(readFile(other.base), secondBase);
        QCOMPARE(readFile(other.left), secondLeft);
        QCOMPARE(readFile(other.right), secondRight);
        QCOMPARE(QApplication::clipboard()->text(), sentinel);
    }

    void tableFindCommandsFollowActivePaneAndSession_data()
    {
        QTest::addColumn<bool>("leftSide");
        QTest::newRow("left-window-command") << true;
        QTest::newRow("right-window-command") << false;
    }

    void tableFindCommandsFollowActivePaneAndSession()
    {
        QFETCH(bool, leftSide);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.csv");
        const auto rightPath = directory.filePath("right.csv");
        const auto otherLeft = directory.filePath("other-left.csv");
        const auto otherRight = directory.filePath("other-right.csv");
        const QByteArray leftBytes = "id,value\nA,hit left A\nB,hit left B\nC,hit left C\n";
        const QByteArray rightBytes = "value,id\nhit right A,A\nhit right B,B\nhit right C,C\n";
        const QByteArray otherLeftBytes = "id,value\nX,other left X\nY,other left Y\n";
        const QByteArray otherRightBytes = "value,id\nother right X,X\nother right Y,Y\n";
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        writeFile(otherLeft, otherLeftBytes);
        writeFile(otherRight, otherRightBytes);

        MainWindow window;
        window.resize(1280, 800);
        window.show();
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        auto *area = sessions(window);
        auto *first = qobject_cast<TableCompareSession *>(window.openComparison("table", leftPath, rightPath));
        QVERIFY(first && area);
        const auto choosePositionMapping = [](TableCompareSession *session) {
            auto options = session->comparisonOptions();
            options.alignment = Table::RowAlignment::Position;
            options.columnMode = Table::ColumnMappingMode::AutoName;
            options.columns.clear();
            return session->setComparisonOptions(options);
        };
        QVERIFY(choosePositionMapping(first));
        auto *pane = first->widget()->findChild<QTableView *>(leftSide ? "leftTable" : "rightTable");
        auto *peer = first->widget()->findChild<QTableView *>(leftSide ? "rightTable" : "leftTable");
        QVERIFY(pane && peer);
        pane->setCurrentIndex(pane->model()->index(0, 0));
        pane->setFocus();
        QTRY_VERIFY(pane->hasFocus());

        auto &registry = CommandRegistry::instance();
        const auto action = [&window](const QString &id) {
            for (auto *candidate : window.findChildren<QAction *>()) {
                if (candidate->property("commandId").toString() == id
                    && candidate->objectName() == QStringLiteral("cmd_") + id) return candidate;
            }
            return static_cast<QAction *>(nullptr);
        };
        auto *findAction = action("edit.find");
        auto *next = action("edit.findnext");
        auto *previous = action("edit.findprevious");
        QVERIFY(findAction && next && previous);
        QVERIFY(registry.find("edit.find") && registry.find("edit.find")->enabled);
        QVERIFY(findAction->isEnabled());
        QVERIFY(!next->isEnabled() && !previous->isEnabled());
        const auto search = [&](QTableView *table, const QString &query) {
            auto result = TestSupport::answerTableFindDialog(query, false, true, [&] {
                QTest::keySequence(table, QKeySequence::Find);
            });
            TestSupport::settleFindDialogOwner(&window);
            return result;
        };
        const QString sentinel = QStringLiteral("table Find does not consume clipboard");
        QApplication::clipboard()->setText(sentinel);
        const auto result = search(pane, QStringLiteral("hit"));
        QVERIFY2(result.ok(true), qPrintable(result.diagnostic));
        QCOMPARE(pane->currentIndex().row(), 0);
        QCOMPARE(pane->currentIndex().column(), 1);
        QCOMPARE(pane->currentIndex().data(Qt::EditRole).toString(),
                 leftSide ? QStringLiteral("hit left A") : QStringLiteral("hit right A"));
        QVERIFY(next->isEnabled() && previous->isEnabled());
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QTRY_VERIFY(pane->hasFocus());
        QTest::keyClick(pane, Qt::Key_F3);
        QTRY_COMPARE(pane->currentIndex().row(), 1);
        QCOMPARE(first->currentDifference(), 1);
        QCOMPARE(peer->currentIndex().row(), 1);
        next->trigger();
        QTRY_COMPARE(pane->currentIndex().row(), 2);
        previous->trigger();
        QTRY_COMPARE(pane->currentIndex().row(), 1);
        QTest::keyClick(pane, Qt::Key_F3, Qt::ShiftModifier);
        QTRY_COMPARE(pane->currentIndex().row(), 0);

        auto *second = qobject_cast<TableCompareSession *>(window.openComparison("table", otherLeft, otherRight));
        QVERIFY(second && second != first && choosePositionMapping(second));
        auto *secondPane = second->widget()->findChild<QTableView *>(leftSide ? "leftTable" : "rightTable");
        QVERIFY(secondPane);
        secondPane->setCurrentIndex(secondPane->model()->index(0, 0));
        secondPane->setFocus();
        QTRY_VERIFY(secondPane->hasFocus());
        QVERIFY(!next->isEnabled() && !previous->isEnabled());
        const auto secondResult = search(secondPane, QStringLiteral("other"));
        QVERIFY2(secondResult.ok(true), qPrintable(secondResult.diagnostic));
        QVERIFY(secondResult.initialText.isEmpty());
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QTRY_VERIFY(secondPane->hasFocus());
        QTest::keyClick(secondPane, Qt::Key_F3);
        QTRY_COMPARE(secondPane->currentIndex().row(), 1);
        area->setCurrentWidget(first->widget());
        pane->setFocus();
        QTRY_VERIFY(pane->hasFocus());
        QVERIFY(next->isEnabled() && previous->isEnabled());
        QTest::keyClick(pane, Qt::Key_F3);
        QTRY_COMPARE(pane->currentIndex().row(), 1);
        QCOMPARE(pane->currentIndex().data(Qt::EditRole).toString(),
                 leftSide ? QStringLiteral("hit left B") : QStringLiteral("hit right B"));

        QCOMPARE(QApplication::clipboard()->text(), sentinel);
        QVERIFY(!first->isDirty() && !first->canSave());
        QVERIFY(!second->isDirty() && !second->canSave());
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
        QCOMPARE(readFile(otherLeft), otherLeftBytes);
        QCOMPARE(readFile(otherRight), otherRightBytes);
    }

    void tableGoToRecordUsesReportSourceNumbers_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("right-record-from-report-native-ctrl-g") << 0;
        QTest::newRow("left-record-from-report-command-action") << 1;
        QTest::newRow("existing-text-go-to-line-native-control") << 2;
    }

    void tableGoToRecordUsesReportSourceNumbers()
    {
        QFETCH(int, mode);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MainWindow window;
        window.resize(1320, 820);
        window.show();
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        auto *area = sessions(window);
        QVERIFY(area);
        auto &registry = CommandRegistry::instance();
        const QString id = QStringLiteral("nav.gotoline");
        auto *action = window.findChild<QAction *>(QStringLiteral("cmd_") + id);
        QVERIFY(action && registry.find(id));
        auto *clipboard = QApplication::clipboard();
        struct RestoreClipboard {
            QClipboard *clipboard;
            QString original;
            ~RestoreClipboard() { clipboard->setText(original); }
        } restore{clipboard, clipboard->text()};
        const QString sentinel = QStringLiteral("Go To must not replace clipboard");
        clipboard->setText(sentinel);
        if (mode == 2) {
            const auto leftPath = directory.filePath("left.txt"), rightPath = directory.filePath("right.txt");
            const QByteArray leftBytes("first\nsecond\nthird\n"), rightBytes("first\nchanged\nthird\n");
            writeFile(leftPath, leftBytes);
            writeFile(rightPath, rightBytes);
            auto *text = qobject_cast<TextCompareSession *>(window.openComparison("text", leftPath, rightPath));
            QVERIFY(text && text->widget() && registry.find(id)->enabled && action->isEnabled());
            auto *pane = text->widget()->findChild<TextPane *>(QStringLiteral("leftTextPane"));
            QVERIFY(pane && text->goToLine(1, true));
            pane->setFocus();
            QTRY_VERIFY(pane->hasFocus());
            const auto answer = TestSupport::answerGoToRecordDialog(3, true, false, [&] {
                QTest::keySequence(pane, QKeySequence(Qt::CTRL | Qt::Key_G));
            });
            QVERIFY2(answer.ok(true), qPrintable(answer.diagnostic));
            QCOMPARE(answer.minimum, 1);
            QCOMPARE(answer.chosen, 3);
            QVERIFY(answer.label.contains(QStringLiteral("line"), Qt::CaseInsensitive));
            // An unmatched line in the opposite file inserts an alignment
            // row. Ctrl+G addresses the original line, not the displayed
            // QTextDocument block ordinal.
            QTRY_COMPARE(pane->lineNumbers().value(pane->textCursor().blockNumber(), -1), 2);
            const int block = pane->textCursor().blockNumber();
            QVERIFY(block >= 0 && block < text->comparison().rows.size());
            QCOMPARE(text->comparison().rows.at(block).leftLine, 2);
            QCOMPARE(pane->textCursor().block().text(), QStringLiteral("third"));
            QCOMPARE(pane->textCursor().positionInBlock(), 0);
            QVERIFY(text->statusText().contains(QStringLiteral("line 3"), Qt::CaseInsensitive));
            qInfo() << "actual Text Go To displayed block" << block
                    << "source line" << pane->lineNumbers().value(block) + 1;
            QCOMPARE(clipboard->text(), sentinel);
            QCOMPARE(readFile(leftPath), leftBytes);
            QCOMPARE(readFile(rightPath), rightBytes);
            QVERIFY(!text->isDirty());
            return;
        }
        const auto leftPath = directory.filePath("left.csv"), rightPath = directory.filePath("right.csv");
        const QString leftNote = QStringLiteral("左记录\r\nraw");
        const QString rightNote = QStringLiteral("右记录\r\nraw");
        const QByteArray leftBytes = QByteArray("id,Label,Note\r\nA,same,anchor\r\n"
                                                "B,b-left,b\r\nC,c-left,\"") + leftNote.toUtf8() + "\"\r\n";
        const QByteArray rightBytes = QByteArray("Note,id,Label\r\n\"") + rightNote.toUtf8()
            + "\",C,c-right\r\nx,X,only-right\r\nanchor,A,same\r\nb,B,b-right\r\n";
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        auto *table = qobject_cast<TableCompareSession *>(window.openComparison("table", leftPath, rightPath));
        QVERIFY(table && table->widget());
        Table::CompareOptions options;
        options.columnMode = Table::ColumnMappingMode::Explicit;
        options.alignment = Table::RowAlignment::Key;
        using Role = Table::ColumnRole;
        options.columns = {{0,1,Role::Key},{1,2,Role::Compare},{2,0,Role::Compare}};
        QVERIFY(table->setComparisonOptions(options));
        QVERIFY(table->comparison().ok());
        const auto *clipboardCommand = registry.find(QStringLiteral("report.clipboard"));
        QVERIFY(clipboardCommand && clipboardCommand->enabled);
        QVERIFY(registry.trigger(QStringLiteral("report.clipboard")));
        Table::Document csv;
        Table::ParseOptions parse;
        parse.delimiter = QStringLiteral(",");
        QString error;
        QVERIFY2(Table::Document::parse(clipboard->text().toUtf8(), &csv, &error, parse), qPrintable(error));
        const int leftField = csv.headers.indexOf(QStringLiteral("left_record_1based"));
        const int rightField = csv.headers.indexOf(QStringLiteral("right_record_1based"));
        QVERIFY(leftField >= 0 && rightField >= 0);
        QString recordText;
        for (const auto &row : csv.rows)
            if (row.value(leftField) == QStringLiteral("3") && row.value(rightField) == QStringLiteral("1"))
                recordText = mode == 0 ? row.value(rightField) : row.value(leftField);
        QVERIFY(!recordText.isEmpty()); // exact report source record pair for C
        const int expectedRecord = mode == 0 ? 1 : 3;
        QCOMPARE(recordText.toInt(), expectedRecord);
        clipboard->setText(sentinel);

        auto *pane = table->widget()->findChild<QTableView *>(mode == 0 ? "rightTable" : "leftTable");
        auto *peer = table->widget()->findChild<QTableView *>(mode == 0 ? "leftTable" : "rightTable");
        QVERIFY(pane && peer);
        QCOMPARE(area->currentSession(), static_cast<CompareSession *>(table));
        int target = -1, initial = -1;
        const int initialRecord = mode == 0 ? 4 : 2; // B in the active source
        for (int row = 0; row < pane->model()->rowCount(); ++row) {
            const QString label = pane->model()->headerData(row, Qt::Vertical).toString();
            if (label.startsWith(recordText + QStringLiteral(" · "))) target = row;
            if (label.startsWith(QString::number(initialRecord) + QStringLiteral(" · "))) initial = row;
        }
        QVERIFY(target >= 0 && initial >= 0 && target != initial && target != expectedRecord - 1);
        const auto cell = pane->model()->index(initial, 2);
        pane->scrollTo(cell, QAbstractItemView::EnsureVisible);
        QApplication::processEvents();
        const QRect hit = pane->visualRect(cell).intersected(pane->viewport()->rect());
        QVERIFY(!hit.isEmpty() && pane->indexAt(hit.center()) == cell);
        QTest::mouseClick(pane->viewport(), Qt::LeftButton, Qt::NoModifier, hit.center());
        QCOMPARE(pane->currentIndex(), cell);
        QTRY_VERIFY(pane->hasFocus());
        QSignalSpy reset(pane->model(), &QAbstractItemModel::modelReset);
        QSignalSpy change(table, &TableCompareSession::comparisonChanged);
        const auto answer = TestSupport::answerGoToRecordDialog(recordText.toInt(), true, true, [&] {
            if (mode == 0)
                QTest::keySequence(pane, QKeySequence(Qt::CTRL | Qt::Key_G));
            else
                action->trigger();
        });
        QVERIFY2(answer.ok(true), qPrintable(answer.diagnostic));
        QVERIFY(registry.find(id)->enabled && action->isEnabled());
        QCOMPARE(answer.minimum, 1);
        QCOMPARE(answer.maximum, mode == 0 ? 4 : 3);
        QCOMPARE(answer.initial, initialRecord);
        QCOMPARE(answer.chosen, expectedRecord);
        QVERIFY(answer.label.contains(mode == 0 ? QStringLiteral("right") : QStringLiteral("left"),
                                      Qt::CaseInsensitive));
        TestSupport::settleFindDialogOwner(&window);
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QTRY_COMPARE(pane->currentIndex().row(), target);
        QCOMPARE(pane->currentIndex().column(), 2);
        QCOMPARE(pane->currentIndex().data(Qt::EditRole).toString(), mode == 0 ? rightNote : leftNote);
        QCOMPARE(peer->currentIndex().row(), target);
        QVERIFY(pane->selectionModel()->isRowSelected(target, QModelIndex()));
        QTRY_VERIFY(pane->hasFocus());
        QCOMPARE(area->currentSession(), static_cast<CompareSession *>(table));
        QCOMPARE(reset.count(), 0);
        QCOMPARE(change.count(), 0);
        QCOMPARE(clipboard->text(), sentinel);
        QVERIFY(!table->isDirty() && !table->canSave());
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
    }

    void tableDifferenceClipboardReport_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("mapped-raw-semantic-differences") << 0;
        QTest::newRow("equal-header-only") << 1;
        QTest::newRow("left-row-only") << 2;
        QTest::newRow("right-row-only") << 3;
        QTest::newRow("repair-invalid-column-mapping") << 4;
    }

    void tableDifferenceClipboardReport()
    {
        QFETCH(int, mode);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.csv"), rightPath = directory.filePath("right.csv");
        QByteArray leftBytes, rightBytes;
        Table::CompareOptions options;
        options.columnMode = Table::ColumnMappingMode::Explicit;
        options.alignment = Table::RowAlignment::Position;
        using Role = Table::ColumnRole;
        if (mode == 0) {
            leftBytes = QStringLiteral(
                "id,Label,Measured,Ignore,=memo,Optional\r\n"
                "A,\"left, \"\"quoted\"\"\r\nline\t\u03b2\",10.00,old,=1+2,\r\n"
                "B,steady,20,ignore-left,@literal\r\n"
                "L,left only,30,same,+north,\u2205\r\n"
                "K,dup same,40,same,text:literal,\r\n"
                "K,dup changed,41,same,text:-text,\r\n").toUtf8();
            rightBytes = QByteArray(
                "Measured,id,=memo,Label,Ignore,Optional\r\n"
                "40,K,text:literal,dup same,same,\r\n"
                "10.04,A,-note,\"right, \"\"quoted\"\"\",new\r\n"
                "20,B,@literal,steady,ignore-right,\r\n"
                "41,K,-other,dup changed right,same,\r\n"
                "35,R,+east,right only,same,\r\n");
            options.alignment = Table::RowAlignment::Key;
            options.columns = {{0,1,Role::Key}, {1,3,Role::Compare},
                               {2,0,Role::Compare,true,0.1}, {3,4,Role::Ignore},
                               {4,2,Role::Compare}, {5,5,Role::Compare}};
        } else if (mode == 1) {
            leftBytes = rightBytes = QByteArray("id,value\r\nA,same\r\n");
            options.columns = {{0,0,Role::Compare}, {1,1,Role::Compare}};
        } else if (mode == 2 || mode == 3) {
            leftBytes = QByteArray("id,display\r\n");
            rightBytes = leftBytes;
            (mode == 2 ? leftBytes : rightBytes) += "only,visible data\r\n";
            // A one-sided table is legal even without participating columns.
            // Its orphan row must not disappear simply because no cell has
            // a semantic comparison status.
            options.columns = {{0,0,Role::Ignore}, {1,1,Role::Display}};
        } else {
            leftBytes = "left_label\r\nleft\r\n";
            rightBytes = "right_label\r\nright\r\n";
            options.columns = {{0,0,Role::Compare}};
        }
        writeFile(leftPath,leftBytes);
        writeFile(rightPath,rightBytes);
        MainWindow window;
        window.resize(1320, 820);
        window.show(); window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QVERIFY(window.openPaths({leftPath,rightPath}, QStringLiteral("table")));
        auto *session = qobject_cast<TableCompareSession *>(sessions(window)->currentSession());
        QVERIFY(session && session->widget());
        QCOMPARE(session->state(),CompareSession::State::Open);
        auto &commands = CommandRegistry::instance();
        const QString clipboardId = QStringLiteral("report.clipboard");
        const QString fileId = QStringLiteral("report.file");
        QVERIFY(commands.find(clipboardId) && commands.find(fileId));
        if (mode == 4) {
            QVERIFY(!session->comparison().ok());
            QVERIFY(!commands.find(clipboardId)->enabled);
            QVERIFY(!commands.trigger(clipboardId));
        }
        QString error;
        QVERIFY2(session->setComparisonOptions(options,&error),qPrintable(error));
        QVERIFY(session->comparison().ok());
        // Both report destinations consume the same valid applied result.
        QTRY_VERIFY(commands.find(clipboardId)->enabled);
        QVERIFY(commands.find(fileId)->enabled);
        auto *left = session->widget()->findChild<QTableView *>("leftTable");
        auto *right = session->widget()->findChild<QTableView *>("rightTable");
        auto *rowsOnly = session->widget()->findChild<QCheckBox *>("differenceOnly");
        auto *colsOnly = session->widget()->findChild<QCheckBox *>("differenceColumnsOnly");
        QVERIFY(left && right && rowsOnly && colsOnly);
        if (mode == 0) {
            QCOMPARE(session->comparison().statistics.equalRows,1);
            QCOMPARE(session->comparison().statistics.differentRows,3);
            QCOMPARE(session->comparison().statistics.leftOnlyRows,1);
            QCOMPARE(session->comparison().statistics.rightOnlyRows,1);
            QTest::mouseClick(rowsOnly,Qt::LeftButton,Qt::NoModifier,QPoint(6,rowsOnly->height()/2));
            QTest::mouseClick(colsOnly,Qt::LeftButton,Qt::NoModifier,QPoint(6,colsOnly->height()/2));
            QTRY_VERIFY(rowsOnly->isChecked() && colsOnly->isChecked());
            QCOMPARE(left->model()->rowCount(),5);
            QVERIFY(left->isColumnHidden(3)); // Ignore is not a difference column.
            session->firstDifference();
            left->setFocus();
            QTRY_VERIFY(left->hasFocus());
            QTest::keyClick(left,Qt::Key_Down);
            QCOMPARE(left->selectionModel()->selectedRows().size(),1);
            QVERIFY(session->currentDifference()==1);
        }
        const QModelIndex lCurrent=left->currentIndex(), rCurrent=right->currentIndex();
        const auto lSelection=left->selectionModel()->selectedIndexes();
        const auto rSelection=right->selectionModel()->selectedIndexes();
        const QVector<int> scrolls={left->horizontalScrollBar()->value(),left->verticalScrollBar()->value(),
                                    right->horizontalScrollBar()->value(),right->verticalScrollBar()->value()};
        const int difference=session->currentDifference();
        const quint64 revision=session->dirtyRevision();
        const bool rowsFiltered=rowsOnly->isChecked(), colsFiltered=colsOnly->isChecked();
        const auto originalLeft=session->leftDocument().rows;
        const auto originalRight=session->rightDocument().rows;
        QSignalSpy navigation(session,&TableCompareSession::currentDifferenceChanged);
        QSignalSpy comparisons(session,&TableCompareSession::comparisonChanged);
        QSignalSpy dirty(session,&CompareSession::dirtyChanged);

        auto *cb=QApplication::clipboard();
        struct ClipboardRestore { QClipboard *cb; QString original; ~ClipboardRestore(){ cb->setText(original); } };
        const ClipboardRestore restore{cb,cb->text()};
        cb->setText(QStringLiteral("table-report-before-copy"));
        QVERIFY(commands.trigger(clipboardId));
        const QString csv=cb->text();
        QVERIFY(csv!=QStringLiteral("table-report-before-copy"));
        QVERIFY(csv.endsWith(QStringLiteral("\r\n")));
        QVERIFY(window.statusBar()->currentMessage().contains(QStringLiteral("CSV")));
        QVERIFY(window.statusBar()->currentMessage().contains(QStringLiteral("text:")));
        Table::Document parsed;
        Table::ParseOptions parse; parse.delimiter=QStringLiteral(",");
        QVERIFY2(Table::Document::parse(csv.toUtf8(),&parsed,&error,parse),qPrintable(error));
        const QStringList header=QStringLiteral(
            "record_kind,row_status,cell_status,left_record_1based,right_record_1based,"
            "left_column_1based,right_column_1based,left_header_text_json,right_header_text_json,"
            "left_cell_present,right_cell_present,left_value_text_json,right_value_text_json,duplicate_key"
        ).split(QLatin1Char(','));
        QCOMPARE(parsed.headers,header);
        QCOMPARE(csv.count(QLatin1Char('\n')),parsed.rows.size()+1);

        // Decode the documented transport representation, not the comparison
        // implementation. Always require text: plus a valid JSON string for
        // present arbitrary text, including an intentionally empty source.
        QVector<QStringList> actual;
        for (auto record : parsed.rows) {
            QCOMPARE(record.size(),header.size());
            for (const int c : {7,8,11,12}) {
                const bool present = c == 7 ? !record.at(5).isEmpty()
                    : c == 8 ? !record.at(6).isEmpty()
                    : c == 11 ? record.at(9)==QStringLiteral("1")
                              : record.at(10)==QStringLiteral("1");
                if (!present) {
                    QVERIFY(record.at(c).isEmpty());
                    continue;
                }
                QVERIFY(record.at(c).startsWith(QStringLiteral("text:")));
                QJsonParseError jsonError;
                const QByteArray json = "[" + record.at(c).mid(5).toUtf8() + "]";
                const auto decoded=QJsonDocument::fromJson(json,&jsonError);
                QCOMPARE(jsonError.error,QJsonParseError::NoError);
                QVERIFY(decoded.isArray() && decoded.array().size()==1 && decoded.array().first().isString());
                record[c]=decoded.array().first().toString();
            }
            actual.append(record);
        }
        const auto number=[](int n){return n>0?QString::number(n):QString();};
        const auto cell=[&](const QString &rowStatus,const QString &cellStatus,
                           int lr,int rr,int lc,int rc,const QString &lh,const QString &rh,
                           bool lp,bool rp,const QString &lv,const QString &rv,bool duplicate=false){
            return QStringList{QStringLiteral("cell"),rowStatus,cellStatus,
                number(lr),number(rr),number(lc),number(rc),lh,rh,
                lp?QStringLiteral("1"):QStringLiteral("0"),rp?QStringLiteral("1"):QStringLiteral("0"),
                lv,rv,duplicate?QStringLiteral("true"):QStringLiteral("false")};
        };
        QVector<QStringList> expected;
        const QString changed=QStringLiteral("changed"), diff=QStringLiteral("different");
        const QString leftOnly=QStringLiteral("left_only"), rightOnly=QStringLiteral("right_only");
        if (mode == 0) {
            expected << cell(changed,diff,1,2,2,4,"Label","Label",true,true,
                             QStringLiteral("left, \"quoted\"\r\nline\t\u03b2"),"right, \"quoted\"")
                     << cell(changed,diff,1,2,5,3,"=memo","=memo",true,true,"=1+2","-note")
                     << cell(changed,leftOnly,1,2,6,6,"Optional","Optional",true,false,"","")
                     << cell(changed,rightOnly,2,3,6,6,"Optional","Optional",false,true,"","")
                     << cell(leftOnly,leftOnly,3,0,1,2,"id","id",true,false,"L","")
                     << cell(leftOnly,leftOnly,3,0,2,4,"Label","Label",true,false,"left only","")
                     << cell(leftOnly,leftOnly,3,0,3,1,"Measured","Measured",true,false,"30","")
                     << cell(leftOnly,leftOnly,3,0,5,3,"=memo","=memo",true,false,"+north","")
                     << cell(leftOnly,leftOnly,3,0,6,6,"Optional","Optional",true,false,QStringLiteral("\u2205"),"")
                     << cell(changed,diff,5,4,2,4,"Label","Label",true,true,"dup changed","dup changed right",true)
                     << cell(changed,diff,5,4,5,3,"=memo","=memo",true,true,"text:-text","-other",true)
                     << cell(rightOnly,rightOnly,0,5,1,2,"id","id",false,true,"","R")
                     << cell(rightOnly,rightOnly,0,5,2,4,"Label","Label",false,true,"","right only")
                     << cell(rightOnly,rightOnly,0,5,3,1,"Measured","Measured",false,true,"","35")
                     << cell(rightOnly,rightOnly,0,5,5,3,"=memo","=memo",false,true,"","+east")
                     << cell(rightOnly,rightOnly,0,5,6,6,"Optional","Optional",false,true,"","");
        } else if (mode == 2 || mode == 3) {
            expected << QStringList{QStringLiteral("row"),mode==2?leftOnly:rightOnly,QString(),
                number(mode==2?1:0),number(mode==3?1:0),QString(),QString(),QString(),QString(),
                QStringLiteral("0"),QStringLiteral("0"),QString(),QString(),QStringLiteral("false")};
        } else if (mode == 4) {
            expected << cell(changed,diff,1,1,1,1,"left_label","right_label",true,true,"left","right");
        }
        QCOMPARE(actual,expected);
        QCOMPARE(left->currentIndex(),lCurrent); QCOMPARE(right->currentIndex(),rCurrent);
        QCOMPARE(left->selectionModel()->selectedIndexes(),lSelection);
        QCOMPARE(right->selectionModel()->selectedIndexes(),rSelection);
        QCOMPARE((QVector<int>{left->horizontalScrollBar()->value(),left->verticalScrollBar()->value(),
                               right->horizontalScrollBar()->value(),right->verticalScrollBar()->value()}),scrolls);
        QCOMPARE(rowsOnly->isChecked(),rowsFiltered); QCOMPARE(colsOnly->isChecked(),colsFiltered);
        QCOMPARE(session->currentDifference(),difference); QCOMPARE(session->dirtyRevision(),revision);
        QCOMPARE(session->leftDocument().rows,originalLeft); QCOMPARE(session->rightDocument().rows,originalRight);
        QCOMPARE(navigation.count(),0); QCOMPARE(comparisons.count(),0); QCOMPARE(dirty.count(),0);
        QVERIFY(!session->isDirty() && !session->canSave());
        QCOMPARE(readFile(leftPath),leftBytes); QCOMPARE(readFile(rightPath),rightBytes);
    }

    void tableClipboardReportCommunicatesAppliedScope_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("all-differences-not-selection") << 0;
        QTest::newRow("zero-under-tolerance-not-identical") << 1;
        QTest::newRow("pending-parse-format-then-applied") << 2;
        QTest::newRow("pending-source-path-then-applied") << 3;
    }

    void tableClipboardReportCommunicatesAppliedScope()
    {
        QFETCH(int,mode);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto lp=directory.filePath("left.csv"),rp=directory.filePath("right.csv");
        const auto replacement=directory.filePath("other-left.csv");
        const QByteArray lb("id,reading\r\nA,10.00\r\nB,20.00\r\nC,30.00\r\n");
        const QByteArray rb=mode==0
            ? QByteArray("id,reading\r\nA,11.00\r\nB,22.00\r\nC,30.00\r\n")
            : QByteArray("id,reading\r\nA,10.04\r\nB,20.00\r\nC,30.00\r\n");
        const QByteArray replacementBytes("id,reading\r\nA,50.00\r\nB,20.00\r\nC,30.00\r\n");
        QVERIFY(lb!=rb); // Even a zero semantic result has different raw bytes.
        writeFile(lp,lb); writeFile(rp,rb); writeFile(replacement,replacementBytes);
        MainWindow window;
        window.resize(1320,820); window.show(); window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QVERIFY(window.openPaths({lp,rp},QStringLiteral("table")));
        auto *table=qobject_cast<TableCompareSession *>(sessions(window)->currentSession());
        QVERIFY(table && table->widget());
        Table::CompareOptions options;
        options.columnMode=Table::ColumnMappingMode::Explicit;
        options.alignment=Table::RowAlignment::Position;
        options.columns={{0,0,Table::ColumnRole::Compare},{1,1,Table::ColumnRole::Compare,true,0.1}};
        QString error;
        QVERIFY2(table->setComparisonOptions(options,&error),qPrintable(error));
        QVERIFY(table->comparison().ok());
        QCOMPARE(table->comparison().differences.size(),mode==0?2:0);
        const QString id=QStringLiteral("report.clipboard");
        auto &commands=CommandRegistry::instance();
        QVERIFY(commands.find(id)&&commands.find(id)->enabled);
        QAction *action=nullptr;
        for(auto *candidate:window.findChildren<QAction *>())
            if(candidate->property("commandId").toString()==id
               && candidate->objectName()==QStringLiteral("cmd_")+id) { action=candidate; break; }
        QVERIFY(action && action->isEnabled());
        const QString tooltip=action->toolTip();
        const QString registryDescription=commands.find(id)->description;
        auto *left=table->widget()->findChild<QTableView *>("leftTable");
        auto *rows=table->widget()->findChild<QCheckBox *>("differenceOnly");
        auto *cols=table->widget()->findChild<QCheckBox *>("differenceColumnsOnly");
        auto *pathEdit=table->widget()->findChild<QLineEdit *>("leftTablePath");
        QVERIFY(left && rows && cols && pathEdit);
        if(mode==0) {
            QTest::mouseClick(rows,Qt::LeftButton,Qt::NoModifier,QPoint(6,rows->height()/2));
            QTest::mouseClick(cols,Qt::LeftButton,Qt::NoModifier,QPoint(6,cols->height()/2));
            QTRY_VERIFY(rows->isChecked()&&cols->isChecked());
            QCOMPARE(left->model()->rowCount(),2);
            table->firstDifference(); left->setFocus(); QTRY_VERIFY(left->hasFocus());
            QTest::keyClick(left,Qt::Key_Down);
            QCOMPARE(left->selectionModel()->selectedRows().size(),1);
            QCOMPARE(table->currentDifference(),1);
        }
        auto *clipboard=QApplication::clipboard();
        struct RestoreClipboard { QClipboard *cb; QString old; ~RestoreClipboard(){ cb->setText(old); } };
        const RestoreClipboard restore{clipboard,clipboard->text()};
        struct Observation { QString csv; QString status; bool exact=false; int differences=0; };
        const auto copy=[&]() {
            QString expected,reason;
            if(!Table::differenceReportCsv(table->leftDocument(),table->rightDocument(),
                                           table->comparison(),&expected,&reason)) {
                qWarning()<<"report fixture render failed"<<reason;
                return Observation{};
            }
            clipboard->setText(QStringLiteral("scope-report-sentinel"));
            action->trigger();
            Observation result{clipboard->text(),window.statusBar()->currentMessage(),
                               clipboard->text()==expected,table->comparison().differences.size()};
            qInfo()<<"actual report scope status"<<result.status
                   <<"semantic differences"<<result.differences<<"exact CSV"<<result.exact;
            return result;
        };
        const auto selection=left->selectionModel()->selectedIndexes();
        const int difference=table->currentDifference();
        QVector<Observation> observations;
        const auto initial=copy();
        QVERIFY(initial.exact && initial.csv!=QStringLiteral("scope-report-sentinel"));
        observations.append(initial);
        QCOMPARE(left->selectionModel()->selectedIndexes(),selection);
        QCOMPARE(table->currentDifference(),difference);
        Table::Document parsed;
        Table::ParseOptions parse; parse.delimiter=QStringLiteral(",");
        QVERIFY2(Table::Document::parse(initial.csv.toUtf8(),&parsed,&error,parse),qPrintable(error));
        QCOMPARE(parsed.headers.size(),14);
        if(mode==0) {
            // Both semantic changes are present although the active grid
            // selects only the second displayed row.
            QCOMPARE(parsed.rows.size(),2);
            QCOMPARE(parsed.rows.at(0).at(3),QStringLiteral("1"));
            QCOMPARE(parsed.rows.at(1).at(3),QStringLiteral("2"));
        } else {
            QVERIFY(parsed.rows.isEmpty());
            QCOMPARE(initial.differences,0);
        }

        if(mode==2) {
            // Find the actual top/left-source header checkbox by the layout
            // position of the two native format fields, not private members.
            QCheckBox *header=nullptr;
            for(auto *candidate:table->widget()->findChildren<QCheckBox *>()) {
                if(candidate->text()!=QStringLiteral("First row is header")) continue;
                if(!header||candidate->mapTo(table->widget(),QPoint()).y()
                           <header->mapTo(table->widget(),QPoint()).y()) header=candidate;
            }
            QPushButton *apply=nullptr;
            for(auto *candidate:table->widget()->findChildren<QPushButton *>())
                if(candidate->text()==QStringLiteral("Apply formats")) { apply=candidate; break; }
            QVERIFY(header && apply && header->isChecked());
            QTest::mouseClick(header,Qt::LeftButton,Qt::NoModifier,QPoint(6,header->height()/2));
            QTRY_VERIFY(!header->isChecked());
            QVERIFY(table->parseOptions(true).firstRowHeader);
            const auto pending=copy();
            QVERIFY(pending.exact);
            QCOMPARE(pending.csv,initial.csv);
            QCOMPARE(pending.differences,0);
            QVERIFY(!header->isChecked() && table->parseOptions(true).firstRowHeader);
            observations.append(pending);
            QTest::mouseClick(apply,Qt::LeftButton);
            QTRY_VERIFY(!table->parseOptions(true).firstRowHeader);
            QVERIFY(table->comparison().ok()&&table->comparison().differences.size()>0);
            const auto applied=copy();
            QVERIFY(applied.exact && applied.csv!=initial.csv && applied.differences>0);
            observations.append(applied);
        } else if(mode==3) {
            // A real draft path edit is not the applied table source until
            // the user submits Compare paths.
            pathEdit->setFocus(); QTRY_VERIFY(pathEdit->hasFocus());
            clipboard->setText(replacement);
            QTest::keySequence(pathEdit,QKeySequence::SelectAll);
            QTest::keySequence(pathEdit,QKeySequence::Paste);
            QCOMPARE(pathEdit->text(),replacement);
            QCOMPARE(table->leftPath(),lp);
            const auto pending=copy();
            QVERIFY(pending.exact);
            QCOMPARE(pending.csv,initial.csv);
            QCOMPARE(pending.differences,0);
            QCOMPARE(pathEdit->text(),replacement);
            QCOMPARE(table->leftPath(),lp);
            observations.append(pending);
            QPushButton *compare=nullptr;
            for(auto *candidate:table->widget()->findChildren<QPushButton *>())
                if(candidate->text()==QStringLiteral("Compare paths")) { compare=candidate; break; }
            QVERIFY(compare);
            QTest::mouseClick(compare,Qt::LeftButton);
            QTRY_COMPARE(table->leftPath(),replacement);
            QVERIFY(table->comparison().ok()&&table->comparison().differences.size()>0);
            const auto applied=copy();
            QVERIFY(applied.exact && applied.csv!=initial.csv && applied.differences>0);
            observations.append(applied);
        }

        QVERIFY(!table->isDirty()&&!table->canSave());
        QCOMPARE(readFile(lp),lb); QCOMPARE(readFile(rp),rb); QCOMPARE(readFile(replacement),replacementBytes);

        // Check the user-visible explanation only after proving the actual
        // clipboard payload and pending/applied behavior. The old report
        // already generates the right CSV; its misleading/sparse feedback
        // must fail these scope assertions, not a fabricated report error.
        const auto describesScope=[](const QString &message) {
            return message.contains(QStringLiteral("all semantic differences"),Qt::CaseInsensitive)
                && message.contains(QStringLiteral("applied rules"),Qt::CaseInsensitive)
                && message.contains(QStringLiteral("selection"),Qt::CaseInsensitive)
                && message.contains(QStringLiteral("filter"),Qt::CaseInsensitive);
        };
        for(const auto &observation:observations) {
            QVERIFY(observation.status.contains(QStringLiteral("CSV"),Qt::CaseInsensitive));
            QVERIFY(observation.status.contains(QStringLiteral("text:")));
            if(observation.differences==0) {
                QVERIFY2(observation.status.contains(QStringLiteral("no differences under applied rules"),
                                                      Qt::CaseInsensitive),qPrintable(observation.status));
                QVERIFY(!observation.status.contains(QStringLiteral("identical"),Qt::CaseInsensitive));
            } else {
                QVERIFY2(describesScope(observation.status),qPrintable(observation.status));
                QVERIFY(observation.status.contains(QString::number(observation.differences)));
            }
        }
        QVERIFY2(describesScope(registryDescription),qPrintable(registryDescription));
        QVERIFY2(describesScope(tooltip),qPrintable(tooltip));
    }

    void clipboardReportTextAndFolderMessagesStayGeneric()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto lp=directory.filePath("left.txt"),rp=directory.filePath("right.txt");
        writeFile(lp,"old value\n"); writeFile(rp,"new value\n");
        const auto ld=directory.filePath("left-folder"),rd=directory.filePath("right-folder");
        QVERIFY(QDir().mkpath(ld)&&QDir().mkpath(rd));
        writeFile(ld+"/item.txt","old file\n"); writeFile(rd+"/item.txt","new file longer\n");
        MainWindow window;
        auto &commands=CommandRegistry::instance();
        const QString id=QStringLiteral("report.clipboard");
        auto *clipboard=QApplication::clipboard();
        struct RestoreClipboard { QClipboard *cb; QString old; ~RestoreClipboard(){cb->setText(old);} };
        const RestoreClipboard restore{clipboard,clipboard->text()};
        QVERIFY(window.openComparison(QStringLiteral("text"),lp,rp));
        QTRY_VERIFY(commands.find(id)->enabled);
        QVERIFY(commands.trigger(id));
        QCOMPARE(window.statusBar()->currentMessage(),QStringLiteral("Report copied."));
        QVERIFY(clipboard->text().contains(QStringLiteral("old value")));
        auto *folder=qobject_cast<FolderCompareSession *>(window.openComparison(QStringLiteral("folder"),ld,rd));
        QVERIFY(folder);
        QTRY_VERIFY_WITH_TIMEOUT(!folder->isScanning(),5000);
        QTRY_VERIFY(folder->canExportReport()&&commands.find(id)->enabled);
        QVERIFY(commands.trigger(id));
        QCOMPARE(window.statusBar()->currentMessage(),QStringLiteral("Report copied."));
        QVERIFY(clipboard->text().contains(QStringLiteral("item.txt")));
        QCOMPARE(readFile(lp),QByteArray("old value\n"));
        QCOMPARE(readFile(rp),QByteArray("new value\n"));
        QCOMPARE(readFile(ld+"/item.txt"),QByteArray("old file\n"));
        QCOMPARE(readFile(rd+"/item.txt"),QByteArray("new file longer\n"));
    }

    void tableClipboardReportBudgetPreservesPreviousClipboard()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath=directory.filePath("left.csv"),rightPath=directory.filePath("right.csv");
        // Modest source inputs: one very descriptive source column name is
        // repeated in the report for each of many normal differing records.
        // Position alignment is linear; no huge comparison/file allocation.
        const QByteArray label(2048,'H');
        QByteArray lb=label+"\r\n", rb=lb;
        for (int i=0;i<4200;++i) {
            lb+="left "+QByteArray::number(i)+"\r\n";
            rb+="right "+QByteArray::number(i)+"\r\n";
        }
        writeFile(leftPath,lb); writeFile(rightPath,rb);
        SessionDocument definition;
        definition.typeId=QStringLiteral("table");
        definition.leftPath=leftPath; definition.rightPath=rightPath;
        definition.settings.insert(QStringLiteral("table.alignment"),int(Table::RowAlignment::Position));
        const QString path=directory.filePath("bounded.lqsession");
        QString error;
        QVERIFY2(definition.save(path,&error),qPrintable(error));
        MainWindow window;
        QVERIFY(window.openSessionFile(path));
        auto *table=qobject_cast<TableCompareSession *>(sessions(window)->currentSession());
        QVERIFY(table && table->comparison().ok());
        QCOMPARE(table->comparison().statistics.differentRows,4200);
        auto &commands=CommandRegistry::instance();
        const QString id=QStringLiteral("report.clipboard");
        QVERIFY(commands.find(id));
        QTRY_VERIFY(commands.find(id)->enabled);
        auto *cb=QApplication::clipboard();
        struct ClipboardRestore { QClipboard *cb; QString original; ~ClipboardRestore(){ cb->setText(original); } };
        const ClipboardRestore restore{cb,cb->text()};
        const QString sentinel=QStringLiteral("keep entire previous clipboard");
        cb->setText(sentinel);
        QVERIFY(commands.trigger(id));
        QCOMPARE(cb->text(),sentinel);
        const QString status=window.statusBar()->currentMessage();
        QVERIFY2(status.contains(QStringLiteral("clipboard"),Qt::CaseInsensitive)
                 && status.contains(QStringLiteral("limit"),Qt::CaseInsensitive),qPrintable(status));
        QVERIFY(!table->isDirty());
        QCOMPARE(readFile(leftPath),lb); QCOMPARE(readFile(rightPath),rb);
    }

    void tableDifferenceCsvReportFileUsesConfirmedOutput_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("mapped-filtered-new-file") << 0;
        QTest::newRow("existing-report-confirmed") << 1;
        QTest::newRow("existing-report-declined") << 2;
        QTest::newRow("cancel-file-picker") << 3;
        QTest::newRow("direct-left-source-refused") << 4;
        QTest::newRow("direct-right-source-refused") << 5;
        QTest::newRow("equal-under-applied-rules-header-only") << 6;
        QTest::newRow("invalid-mapping-disabled") << 7;
        QTest::newRow("applied-comparison-changed-during-picker") << 8;
        QTest::newRow("active-session-changed-during-picker") << 9;
    }

    void tableDifferenceCsvReportFileUsesConfirmedOutput()
    {
        QFETCH(int, mode);
        struct RestoreDialogs {
            bool old = QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
            ~RestoreDialogs() { QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, old); }
        } restoreDialogs;
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.csv");
        const auto rightPath = directory.filePath("right.csv");
        const auto otherLeft = directory.filePath("other-left.csv");
        const auto otherRight = directory.filePath("other-right.csv");
        const auto reportPath = directory.filePath(QStringLiteral("差异 report.csv"));
        QByteArray leftBytes = "id,Label,Value,Memo\r\n"
            "A,\"=source, \"\"quoted\"\"\",10.00,ignore-left\r\n"
            "B,stable,20.00,left note\r\n"
            "C,same,30.00,same\r\n";
        QByteArray rightBytes = "Memo,Value,id,Label\r\n"
            "ignore-right,10.04,A,-destination\r\n"
            "right note,21.00,B,stable\r\n"
            "same,30.00,C,same\r\n";
        if (mode == 6) {
            rightBytes = "Memo,Value,id,Label\r\n"
                "ignore-right,10.04,A,\"=source, \"\"quoted\"\"\"\r\n"
                "right note,20.00,B,stable\r\n"
                "same,30.00,C,same\r\n";
        } else if (mode == 7) {
            leftBytes = "left_label\r\nleft\r\n";
            rightBytes = "right_label\r\nright\r\n";
        }
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        const QByteArray oldReport("previous user-selected report\r\n");
        if (mode == 1 || mode == 2) writeFile(reportPath, oldReport);
        const QString target = mode == 4 ? leftPath : mode == 5 ? rightPath : reportPath;
        const QByteArray otherLeftBytes("id,value\n1,other left\n");
        const QByteArray otherRightBytes("id,value\n1,other right\n");
        if (mode == 9) {
            writeFile(otherLeft, otherLeftBytes);
            writeFile(otherRight, otherRightBytes);
        }
        MainWindow window;
        window.resize(1320, 820);
        window.show();
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        auto *area = sessions(window);
        auto *table = qobject_cast<TableCompareSession *>(window.openComparison("table", leftPath, rightPath));
        QVERIFY(area && table && table->widget());
        auto &registry = CommandRegistry::instance();
        const QString fileId = QStringLiteral("report.file");
        const QString clipboardId = QStringLiteral("report.clipboard");
        QVERIFY(registry.find(fileId) && registry.find(clipboardId));
        auto *clipboard = QApplication::clipboard();
        struct ClipboardRestore {
            QClipboard *clipboard;
            QString text;
            ~ClipboardRestore() { clipboard->setText(text); }
        } restoreClipboard{clipboard, clipboard->text()};
        const QString sentinel = QStringLiteral("preserve my existing clipboard");
        if (mode == 7) {
            QVERIFY(!table->comparison().ok());
            clipboard->setText(sentinel);
            QVERIFY(!registry.find(fileId)->enabled);
            QVERIFY(!registry.trigger(fileId));
            QVERIFY(!QApplication::activeModalWidget() && !QFileInfo::exists(reportPath));
            QCOMPARE(clipboard->text(), sentinel);
            QCOMPARE(readFile(leftPath), leftBytes);
            QCOMPARE(readFile(rightPath), rightBytes);
            return;
        }

        Table::CompareOptions options;
        options.columnMode = Table::ColumnMappingMode::Explicit;
        options.alignment = Table::RowAlignment::Key;
        using Role = Table::ColumnRole;
        options.columns = {{0,2,Role::Key}, {1,3,Role::Compare},
                           {2,1,Role::Compare,true,0.1}, {3,0,Role::Ignore}};
        QString error;
        QVERIFY2(table->setComparisonOptions(options, &error), qPrintable(error));
        QVERIFY(table->comparison().ok());
        QCOMPARE(table->comparison().statistics.differentRows, mode == 6 ? 0 : 2);
        auto *leftGrid = table->widget()->findChild<QTableView *>("leftTable");
        auto *rightGrid = table->widget()->findChild<QTableView *>("rightTable");
        auto *rowsOnly = table->widget()->findChild<QCheckBox *>("differenceOnly");
        auto *columnsOnly = table->widget()->findChild<QCheckBox *>("differenceColumnsOnly");
        QVERIFY(leftGrid && rightGrid && rowsOnly && columnsOnly);
        if (mode != 6) {
            rowsOnly->click();
            columnsOnly->click();
            QCOMPARE(leftGrid->model()->rowCount(), 2);
            QVERIFY(leftGrid->isColumnHidden(0) && leftGrid->isColumnHidden(3));
            const auto cell = leftGrid->model()->index(0, 1);
            leftGrid->scrollTo(cell, QAbstractItemView::EnsureVisible);
            QApplication::processEvents();
            const QRect hit = leftGrid->visualRect(cell).intersected(leftGrid->viewport()->rect());
            QVERIFY(!hit.isEmpty() && leftGrid->indexAt(hit.center()) == cell);
            QTest::mouseClick(leftGrid->viewport(), Qt::LeftButton, Qt::NoModifier, hit.center());
            QCOMPARE(leftGrid->currentIndex(), cell);
        }

        // Compare against the actual existing canonical clipboard report,
        // including its raw text:JSON representation and header-only case.
        QVERIFY(registry.find(clipboardId)->enabled);
        QVERIFY(registry.trigger(clipboardId));
        const QString csv = clipboard->text();
        QVERIFY(csv.startsWith(QStringLiteral("record_kind,")) && csv.endsWith(QStringLiteral("\r\n")));
        Table::Document parsed;
        Table::ParseOptions parse;
        parse.delimiter = QStringLiteral(",");
        QVERIFY2(Table::Document::parse(csv.toUtf8(), &parsed, &error, parse), qPrintable(error));
        QCOMPARE(parsed.headers.size(), 14);
        QCOMPARE(parsed.rows.size(), mode == 6 ? 0 : 2);
        if (mode != 6) {
            QVERIFY(csv.contains(QStringLiteral("text:")) && csv.contains(QStringLiteral("=source")));
        }
        clipboard->setText(sentinel);
        auto *other = mode == 9
            ? qobject_cast<TableCompareSession *>(window.openComparison("table", otherLeft, otherRight))
            : nullptr;
        if (mode == 9) {
            QVERIFY(other && other != table);
            area->setCurrentWidget(table->widget());
            QCOMPARE(area->currentSession(), static_cast<CompareSession *>(table));
        }
        auto *bound = window.findChild<QAction *>(QStringLiteral("cmd_report.file"));
        QVERIFY(bound);
        QTRY_VERIFY(registry.find(fileId)->enabled);
        QVERIFY(bound->isEnabled());

        QPersistentModelIndex leftCurrent, rightCurrent;
        QModelIndexList leftSelection, rightSelection;
        int leftH = 0, leftV = 0, rightH = 0, rightV = 0, difference = -1;
        bool filteredRows = false, filteredColumns = false;
        const auto rememberView = [&] {
            leftCurrent = leftGrid->currentIndex();
            rightCurrent = rightGrid->currentIndex();
            leftSelection = leftGrid->selectionModel()->selectedIndexes();
            rightSelection = rightGrid->selectionModel()->selectedIndexes();
            leftH = leftGrid->horizontalScrollBar()->value();
            leftV = leftGrid->verticalScrollBar()->value();
            rightH = rightGrid->horizontalScrollBar()->value();
            rightV = rightGrid->verticalScrollBar()->value();
            difference = table->currentDifference();
            filteredRows = rowsOnly->isChecked();
            filteredColumns = columnsOnly->isChecked();
        };
        rememberView();
        const auto viewUnchanged = [&] {
            return leftGrid->currentIndex() == QModelIndex(leftCurrent)
                && rightGrid->currentIndex() == QModelIndex(rightCurrent)
                && leftGrid->selectionModel()->selectedIndexes() == leftSelection
                && rightGrid->selectionModel()->selectedIndexes() == rightSelection
                && leftGrid->horizontalScrollBar()->value() == leftH
                && leftGrid->verticalScrollBar()->value() == leftV
                && rightGrid->horizontalScrollBar()->value() == rightH
                && rightGrid->verticalScrollBar()->value() == rightV
                && table->currentDifference() == difference
                && rowsOnly->isChecked() == filteredRows && columnsOnly->isChecked() == filteredColumns;
        };

        QPointer<QFileDialog> picker;
        QPointer<QMessageBox> confirmation;
        bool observed = false, entered = false, clickQueued = false, clicked = false;
        bool finished = false, accepted = false, timedOut = false, contextOk = true;
        bool overwriteClicked = false;
        int overwritePrompts = 0;
        QString lastSelection, diagnostic;
        QTimer poll;
        poll.setInterval(10);
        QTimer watchdog;
        watchdog.setSingleShot(true);
        QObject::connect(&poll, &QTimer::timeout, &poll, [&] {
            auto *modal = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!modal || !modal->isVisible()) return;
            if (auto *dialog = qobject_cast<QFileDialog *>(modal)) {
                if (!observed) {
                    observed = true;
                    picker = dialog;
                    QObject::connect(dialog, &QDialog::finished, &poll, [&](int result) {
                        finished = true;
                        accepted = result == QDialog::Accepted;
                    });
                    if (dialog->acceptMode() != QFileDialog::AcceptSave
                        || !dialog->nameFilters().join(' ').contains(QStringLiteral("*.csv"))) {
                        diagnostic = QStringLiteral("Expected a CSV Save picker");
                        dialog->reject();
                        return;
                    }
                    // Ordinary in-app context updates: a previously accepted
                    // comparison or session must not authorize a different
                    // table's report while the same Save dialog is open.
                    if (mode == 8) {
                        auto changed = options;
                        changed.columns[2].absoluteTolerance = 2.0;
                        contextOk = table->setComparisonOptions(changed) && table->comparison().ok()
                            && table->comparison().statistics.differentRows == 1;
                        rememberView();
                    } else if (mode == 9) {
                        area->setCurrentWidget(other->widget());
                        contextOk = area->currentSession() == other;
                        rememberView();
                    }
                    return;
                }
                if (picker.data() != dialog) {
                    diagnostic = QStringLiteral("Unexpected second file picker");
                    dialog->reject();
                    return;
                }
                if (clickQueued) return;
                auto *buttons = dialog->findChild<QDialogButtonBox *>();
                auto *save = buttons ? buttons->button(mode == 3 ? QDialogButtonBox::Cancel
                                                                  : QDialogButtonBox::Save) : nullptr;
                if (!save || !save->isVisible()) return;
                if (mode != 3 && !entered) {
                    auto *input = dialog->findChild<QLineEdit *>(QStringLiteral("fileNameEdit"));
                    if (!input || !input->isVisible() || !input->isEnabled() || input->isReadOnly())
                        return;
                    input->setFocus(Qt::OtherFocusReason);
                    if (!input->hasFocus()) return;
                    input->setText(QDir::toNativeSeparators(target));
                    entered = true;
                    return;
                }
                if (!save->isEnabled()) return;
                const auto selection = dialog->selectedFiles();
                lastSelection = selection.join(QStringLiteral(", "));
                if (mode != 3 && (selection.size() != 1
                    || QDir::fromNativeSeparators(selection.first()) != target))
                    return;
                clickQueued = true;
                const QPointer<QFileDialog> safe(dialog);
                const QPointer<QPushButton> safeButton(save);
                QTimer::singleShot(0, &poll, [&, safe, safeButton] {
                    if (!safe || !safeButton || QApplication::activeModalWidget() != safe.data()
                        || !safeButton->isVisible() || !safeButton->isEnabled()) {
                        diagnostic = QStringLiteral("Save picker changed before click");
                        if (safe) safe->reject();
                        return;
                    }
                    const auto selectionNow = safe->selectedFiles();
                    if (mode != 3 && (selectionNow.size() != 1
                        || QDir::fromNativeSeparators(selectionNow.first()) != target)) {
                        diagnostic = QStringLiteral("Save picker selection changed before click");
                        safe->reject();
                        return;
                    }
                    clicked = true;
                    safeButton->click();
                });
                return;
            }
            if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                if (!box->standardButtons().testFlag(QMessageBox::Yes)
                    || !box->standardButtons().testFlag(QMessageBox::No)
                    || (mode != 1 && mode != 2)
                    || !box->text().contains(QFileInfo(target).fileName())) {
                    diagnostic = QStringLiteral("Unexpected overwrite dialog");
                    box->reject();
                    return;
                }
                if (overwriteClicked || (confirmation && confirmation != box)) return;
                confirmation = box;
                ++overwritePrompts;
                auto *answer = box->button(mode == 1 ? QMessageBox::Yes : QMessageBox::No);
                if (!answer || !answer->isVisible() || !answer->isEnabled()) {
                    diagnostic = QStringLiteral("Overwrite answer unavailable");
                    box->reject();
                    return;
                }
                overwriteClicked = true;
                answer->click();
                return;
            }
            diagnostic = QStringLiteral("Unexpected modal while exporting table CSV");
            modal->reject();
        });
        QObject::connect(&watchdog, &QTimer::timeout, &poll, [&] {
            timedOut = true;
            diagnostic = QStringLiteral("CSV picker watchdog: observed=%1 entered=%2 clicked=%3 "
                                        "finished=%4 accepted=%5 overwrite=%6 selection=%7")
                .arg(observed).arg(entered).arg(clicked).arg(finished).arg(accepted)
                .arg(overwritePrompts).arg(lastSelection);
            if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) dialog->reject();
        });
        poll.start();
        watchdog.start(10000);
        QVERIFY(registry.trigger(fileId));
        poll.stop();
        watchdog.stop();
        QVERIFY2(!timedOut && diagnostic.isEmpty(), qPrintable(diagnostic));
        QVERIFY(observed && clicked && finished && contextOk);
        QCOMPARE(accepted, mode != 3);
        QCOMPARE(entered, mode != 3);
        QCOMPARE(overwritePrompts, mode == 1 || mode == 2 ? 1 : 0);
        QCOMPARE(overwriteClicked, mode == 1 || mode == 2);

        if (mode == 0 || mode == 1 || mode == 6) {
            QCOMPARE(readFile(reportPath), csv.toUtf8()); // exact canonical UTF-8, no extra BOM
            const auto status = window.statusBar()->currentMessage();
            QVERIFY(status.contains(QStringLiteral("CSV"), Qt::CaseInsensitive));
            QVERIFY(status.contains(QStringLiteral("saved"), Qt::CaseInsensitive));
            QVERIFY(status.contains(QStringLiteral("applied rules"), Qt::CaseInsensitive));
            if (mode == 6)
                QVERIFY(status.contains(QStringLiteral("no differences"), Qt::CaseInsensitive));
            else
                QVERIFY(status.contains(QStringLiteral("2 different rows"), Qt::CaseInsensitive));
        } else if (mode == 2) {
            QCOMPARE(readFile(reportPath), oldReport);
        } else {
            QVERIFY(!QFileInfo::exists(reportPath));
            if (mode == 4 || mode == 5) {
                const auto status = window.statusBar()->currentMessage();
                QVERIFY(status.contains(QStringLiteral("input"), Qt::CaseInsensitive)
                        || status.contains(QStringLiteral("source"), Qt::CaseInsensitive));
            } else if (mode == 8 || mode == 9) {
                const auto status = window.statusBar()->currentMessage();
                QVERIFY(status.contains(QStringLiteral("changed"), Qt::CaseInsensitive)
                        || status.contains(QStringLiteral("current"), Qt::CaseInsensitive));
            }
        }
        QCOMPARE(clipboard->text(), sentinel);
        QVERIFY(!table->isDirty() && !table->canSave());
        if (mode != 9) QCOMPARE(area->currentSession(), static_cast<CompareSession *>(table));
        else {
            QCOMPARE(area->currentSession(), static_cast<CompareSession *>(other));
            QCOMPARE(readFile(otherLeft), otherLeftBytes);
            QCOMPARE(readFile(otherRight), otherRightBytes);
        }
        QVERIFY(viewUnchanged());
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
    }

    void tableDifferenceCsvReportFileBudgetRejectsBeforePicker()
    {
        struct RestoreDialogs {
            bool old = QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
            ~RestoreDialogs() { QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, old); }
        } restoreDialogs;
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.csv");
        const auto rightPath = directory.filePath("right.csv");
        const auto reportPath = directory.filePath("oversized-report.csv");
        // Same existing bounded renderer workload as the clipboard control:
        // modest input files, but repeated long header text exceeds the limit.
        const QByteArray label(2048, 'H');
        QByteArray leftBytes = label + "\r\n", rightBytes = leftBytes;
        for (int i = 0; i < 4200; ++i) {
            leftBytes += "left " + QByteArray::number(i) + "\r\n";
            rightBytes += "right " + QByteArray::number(i) + "\r\n";
        }
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        SessionDocument definition;
        definition.typeId = QStringLiteral("table");
        definition.leftPath = leftPath;
        definition.rightPath = rightPath;
        definition.settings.insert(QStringLiteral("table.alignment"), int(Table::RowAlignment::Position));
        const auto path = directory.filePath("bounded-file.lqsession");
        QString error;
        QVERIFY2(definition.save(path, &error), qPrintable(error));
        MainWindow window;
        QVERIFY(window.openSessionFile(path));
        auto *table = qobject_cast<TableCompareSession *>(sessions(window)->currentSession());
        QVERIFY(table && table->comparison().ok());
        QCOMPARE(table->comparison().statistics.differentRows, 4200);
        auto &registry = CommandRegistry::instance();
        QVERIFY(registry.find("report.file"));
        QTRY_VERIFY(registry.find("report.file")->enabled);
        auto *clipboard = QApplication::clipboard();
        struct RestoreClipboard {
            QClipboard *clipboard;
            QString text;
            ~RestoreClipboard() { clipboard->setText(text); }
        } restore{clipboard, clipboard->text()};
        const QString sentinel = QStringLiteral("previous clipboard stays intact");
        clipboard->setText(sentinel);
        bool pickerShown = false;
        QTimer detect;
        detect.setInterval(10);
        QObject::connect(&detect, &QTimer::timeout, &detect, [&] {
            if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) {
                pickerShown = true;
                dialog->reject();
            }
        });
        detect.start();
        QVERIFY(registry.trigger("report.file"));
        detect.stop();
        QVERIFY(!pickerShown);
        QVERIFY(!QFileInfo::exists(reportPath));
        QVERIFY(window.statusBar()->currentMessage().contains(QStringLiteral("limit"), Qt::CaseInsensitive));
        QCOMPARE(clipboard->text(), sentinel);
        QVERIFY(!table->isDirty() && !table->canSave());
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
    }

    void clipboardReportOtherContextsRemainUnchanged()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto lp=directory.filePath("left.txt"),rp=directory.filePath("right.txt");
        writeFile(lp,"old value\n"); writeFile(rp,"new value\n");
        MainWindow window;
        auto &commands=CommandRegistry::instance();
        const QString id=QStringLiteral("report.clipboard");
        QVERIFY(commands.find(id) && !commands.find(id)->enabled);
        auto *cb=QApplication::clipboard();
        struct ClipboardRestore { QClipboard *cb; QString original; ~ClipboardRestore(){ cb->setText(original); } };
        const ClipboardRestore restore{cb,cb->text()};
        QVERIFY(window.openComparison(QStringLiteral("text"),lp,rp));
        QTRY_VERIFY(commands.find(id)->enabled);
        QVERIFY(commands.trigger(id));
        const QString text=cb->text();
        QVERIFY(text.contains(QStringLiteral("old value"))&&text.contains(QStringLiteral("new value")));
        QVERIFY(!text.startsWith(QStringLiteral("record_kind,")));
        QVERIFY(window.openComparison(QStringLiteral("hex"),lp,rp));
        QTRY_VERIFY(!commands.find(id)->enabled);
        QVERIFY(!commands.trigger(id));
        QCOMPARE(cb->text(),text);
        QCOMPARE(readFile(lp),QByteArray("old value\n")); QCOMPARE(readFile(rp),QByteArray("new value\n"));
    }

    void findCommandPrefillsSelection_data()
    {
        QTest::addColumn<bool>("leftSide");
        QTest::newRow("left") << true;
        QTest::newRow("right") << false;
    }

    void findCommandPrefillsSelection()
    {
        QFETCH(bool, leftSide);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.txt"), rightPath = directory.filePath("right.txt");
        const QByteArray leftBytes("top\nleft needle\nanchor\nleft needle\nend\n");
        const QByteArray rightBytes("top\nright needle\nanchor\nright needle\nend\n");
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        MainWindow window;
        window.resize(1280, 800);
        window.show();
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        auto *session = qobject_cast<TextCompareSession *>(window.openComparison("text", leftPath, rightPath));
        QVERIFY(session && session->widget());
        auto *pane = session->widget()->findChild<TextPane *>(leftSide ? "leftTextPane" : "rightTextPane");
        QVERIFY(pane && session->goToLine(2, leftSide));
        QTRY_VERIFY(pane->hasFocus());
        const auto line = [pane] { return pane->lineNumbers().value(pane->textCursor().blockNumber(), -1); };
        QCOMPARE(line(), 1);
        auto cursor = pane->textCursor();
        cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        pane->setTextCursor(cursor);
        const auto result = TestSupport::answerFindDialog(QString(), true, [&] {
            QTest::keySequence(pane, QKeySequence::Find);
        }, true);
        QVERIFY2(result.ok(true), qPrintable(result.diagnostic));
        QCOMPARE(result.initialText, leftSide ? QStringLiteral("left needle") : QStringLiteral("right needle"));
        QCOMPARE(line(), 3);
        TestSupport::settleFindDialogOwner(&window);
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QTRY_VERIFY(pane->hasFocus());
        QTest::keyClick(pane, Qt::Key_F3);
        QTRY_COMPARE(line(), 1);
        QVERIFY(!session->isDirty());
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
    }

    void textWhitespaceVisibilityIsPerView()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.txt"), rightPath = directory.filePath("right.txt");
        const auto otherLeft = directory.filePath("other-left.txt"), otherRight = directory.filePath("other-right.txt");
        const QByteArray leftBytes("\tleft value\nanchor\n"), rightBytes("    right value\nanchor\n");
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        writeFile(otherLeft, leftBytes);
        writeFile(otherRight, rightBytes);
        MainWindow window;
        window.resize(1280, 800);
        window.show();
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        auto *area = sessions(window);
        auto *first = qobject_cast<TextCompareSession *>(window.openComparison("text", leftPath, rightPath));
        QVERIFY(first && area && first->widget());
        first->setReadOnly(true, true);
        const auto control = [](TextCompareSession *session) {
            return session->widget()->findChild<QCheckBox *>(QStringLiteral("showWhitespace"));
        };
        const auto showMarks = [](TextCompareSession *session) {
            const auto *left = session->widget()->findChild<TextPane *>("leftTextPane");
            const auto *right = session->widget()->findChild<TextPane *>("rightTextPane");
            return left && right
                && left->document()->defaultTextOption().flags().testFlag(QTextOption::ShowTabsAndSpaces)
                && right->document()->defaultTextOption().flags().testFlag(QTextOption::ShowTabsAndSpaces);
        };
        auto *firstToggle = control(first);
        QVERIFY(firstToggle && firstToggle->isEnabled() && !firstToggle->isChecked());
        QVERIFY(!showMarks(first));
        const int differenceCount = first->differenceCount();
        const auto revision = first->dirtyRevision();
        QTest::mouseClick(firstToggle, Qt::LeftButton);
        QTRY_VERIFY(firstToggle->isChecked());
        QVERIFY(showMarks(first));

        auto *second = qobject_cast<TextCompareSession *>(window.openComparison("text", otherLeft, otherRight));
        QVERIFY(second && second != first);
        auto *secondToggle = control(second);
        QVERIFY(secondToggle && !secondToggle->isChecked());
        QVERIFY(!showMarks(second));
        area->setCurrentWidget(first->widget());
        QTRY_VERIFY(firstToggle->isVisible());
        QVERIFY(firstToggle->isChecked());
        QVERIFY(showMarks(first));
        QCOMPARE(first->differenceCount(), differenceCount);
        QCOMPARE(first->dirtyRevision(), revision);
        QVERIFY(CommandRegistry::instance().trigger(QStringLiteral("file.reload")));
        QVERIFY(firstToggle->isChecked());
        QVERIFY(showMarks(first));
        QVERIFY(!secondToggle->isChecked() && !showMarks(second));
        QVERIFY(!first->isDirty() && !second->isDirty());
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
        QCOMPARE(readFile(otherLeft), leftBytes);
        QCOMPARE(readFile(otherRight), rightBytes);
    }

    void findCommandMatchCaseIsPerTextSession()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.txt"), rightPath = directory.filePath("right.txt");
        const auto otherLeft = directory.filePath("other-left.txt"), otherRight = directory.filePath("other-right.txt");
        const QByteArray leftBytes("Needle first\nneedle second\nNeedle third\n");
        const QByteArray rightBytes("Needle right first\nneedle right second\nNeedle right third\n");
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        writeFile(otherLeft, leftBytes);
        writeFile(otherRight, rightBytes);
        MainWindow window;
        window.resize(1280, 800);
        window.show();
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        auto *area = sessions(window);
        auto *first = qobject_cast<TextCompareSession *>(window.openComparison("text", leftPath, rightPath));
        QVERIFY(first && area && first->widget());
        auto *pane = first->widget()->findChild<TextPane *>("rightTextPane");
        QVERIFY(pane && first->goToLine(1, false));
        QTRY_VERIFY(pane->hasFocus());
        const auto find = [&](TextPane *active, bool caseSensitive) {
            return TestSupport::answerFindDialog(QStringLiteral("Needle"), true, [&] {
                QTest::keySequence(active, QKeySequence::Find);
            }, false, caseSensitive);
        };
        const auto line = [](TextPane *active) {
            return active->lineNumbers().value(active->textCursor().blockNumber(), -1);
        };
        auto sensitive = find(pane, true);
        QVERIFY2(sensitive.ok(true), qPrintable(sensitive.diagnostic));
        QVERIFY(sensitive.matchCaseAvailable && !sensitive.initialMatchCase);
        QCOMPARE(line(pane), 0);
        TestSupport::settleFindDialogOwner(&window);
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QTRY_VERIFY(pane->hasFocus());
        QTest::keyClick(pane, Qt::Key_F3);
        QTRY_COMPARE(line(pane), 2);

        auto *second = qobject_cast<TextCompareSession *>(window.openComparison("text", otherLeft, otherRight));
        QVERIFY(second && second != first);
        auto *other = second->widget()->findChild<TextPane *>("leftTextPane");
        QVERIFY(other && second->goToLine(1, true));
        QTRY_VERIFY(other->hasFocus());
        const auto insensitive = find(other, false);
        QVERIFY2(insensitive.ok(true), qPrintable(insensitive.diagnostic));
        QVERIFY(insensitive.matchCaseAvailable && !insensitive.initialMatchCase);
        QCOMPARE(line(other), 0);
        TestSupport::settleFindDialogOwner(&window);
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QTRY_VERIFY(other->hasFocus());
        QTest::keyClick(other, Qt::Key_F3);
        QTRY_COMPARE(line(other), 1);
        area->setCurrentWidget(first->widget());
        pane->setFocus();
        QTRY_VERIFY(pane->hasFocus());
        QTest::keyClick(pane, Qt::Key_F3, Qt::ShiftModifier);
        QTRY_COMPARE(line(pane), 0);
        const auto remembered = TestSupport::answerFindDialog(QString(), false, [&] {
            QTest::keySequence(pane, QKeySequence::Find);
        }, true);
        QVERIFY2(remembered.ok(false), qPrintable(remembered.diagnostic));
        QVERIFY(remembered.initialMatchCase && remembered.matchCaseAvailable);
        QVERIFY(!first->isDirty() && !second->isDirty());
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
        QCOMPARE(readFile(otherLeft), leftBytes);
        QCOMPARE(readFile(otherRight), rightBytes);
    }

    void wholeWordsFindCommandStateIsPerTextView()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto lp=dir.filePath("left.txt"),rp=dir.filePath("right.txt");
        const auto lp2=dir.filePath("other-left.txt"),rp2=dir.filePath("other-right.txt");
        const QByteArray lb("left insertion\nfoobar\nfoo\nfoo_bar\nFOO\n");
        const QByteArray rb("foobar\nfoo\nfoo_bar\nFOO\n");
        writeFile(lp,lb); writeFile(rp,rb); writeFile(lp2,lb); writeFile(rp2,rb);
        MainWindow window;
        window.resize(1300,800); window.show(); window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        auto *area=sessions(window);
        auto *first=qobject_cast<TextCompareSession *>(window.openComparison("text",lp,rp));
        QVERIFY(first && area && first->widget());
        auto *pane=first->widget()->findChild<TextPane *>("rightTextPane");
        QVERIFY(pane && pane->lineNumbers().contains(-1));
        QVERIFY(first->goToLine(1,false)); QTRY_VERIFY(pane->hasFocus());
        const auto row=[](TextPane *p){return p->lineNumbers().value(p->textCursor().blockNumber(),-1);};
        const auto find=[&](TextPane *p,std::optional<bool> whole,bool accept=true,bool keep=false){
            return TestSupport::answerFindDialog(QStringLiteral("foo"),accept,[&]{
                QTest::keySequence(p,QKeySequence::Find);
            },keep,false,true,whole);
        };
        const auto initial=find(pane,true);
        QVERIFY2(initial.ok(true),qPrintable(initial.diagnostic));
        // Real global Find on the old app chooses the substring in foobar.
        QCOMPARE(row(pane),1);
        QVERIFY(initial.wholeWordsAvailable && !initial.initialWholeWords);
        TestSupport::settleFindDialogOwner(&window);
        QVERIFY(QTest::qWaitForWindowActive(&window)); QTRY_VERIFY(pane->hasFocus());
        auto &commands=CommandRegistry::instance();
        QVERIFY(commands.find(QStringLiteral("edit.findnext"))->enabled);
        QTest::keyClick(pane,Qt::Key_F3);
        QTRY_COMPARE(row(pane),3);
        QCOMPARE(pane->textCursor().selectedText(),QStringLiteral("FOO"));

        auto *second=qobject_cast<TextCompareSession *>(window.openComparison("text",lp2,rp2));
        QVERIFY(second && second!=first && second->widget());
        auto *other=second->widget()->findChild<TextPane *>("rightTextPane");
        QVERIFY(other && second->goToLine(1,false)); QTRY_VERIFY(other->hasFocus());
        const auto defaultMode=find(other,std::nullopt);
        QVERIFY2(defaultMode.ok(true),qPrintable(defaultMode.diagnostic));
        QVERIFY(defaultMode.wholeWordsAvailable && !defaultMode.initialWholeWords);
        QCOMPARE(row(other),0); // Independent tab default is still substring.
        TestSupport::settleFindDialogOwner(&window);
        QVERIFY(QTest::qWaitForWindowActive(&window)); QTRY_VERIFY(other->hasFocus());
        QTest::keyClick(other,Qt::Key_F3);
        QTRY_COMPARE(row(other),1);

        area->setCurrentWidget(first->widget()); pane->setFocus();
        QTRY_VERIFY(pane->hasFocus());
        QTest::keyClick(pane,Qt::Key_F3,Qt::ShiftModifier);
        QTRY_COMPARE(row(pane),1);
        const auto remembered=find(pane,false,false,true);
        QVERIFY2(remembered.ok(false),qPrintable(remembered.diagnostic));
        QVERIFY(remembered.wholeWordsAvailable && remembered.initialWholeWords);
        TestSupport::settleFindDialogOwner(&window);
        QVERIFY(QTest::qWaitForWindowActive(&window)); QTRY_VERIFY(pane->hasFocus());
        QVERIFY(commands.trigger(QStringLiteral("edit.findnext")));
        QCOMPARE(row(pane),3); // Cancelled edit of mode must not change F3.

        area->setCurrentWidget(second->widget()); other->setFocus();
        QTRY_VERIFY(other->hasFocus());
        const auto secondRemembered=find(other,std::nullopt,false,true);
        QVERIFY2(secondRemembered.ok(false),qPrintable(secondRemembered.diagnostic));
        QVERIFY(secondRemembered.wholeWordsAvailable && !secondRemembered.initialWholeWords);
        TestSupport::settleFindDialogOwner(&window);
        QVERIFY(QTest::qWaitForWindowActive(&window)); QTRY_VERIFY(other->hasFocus());
        QTest::keyClick(other,Qt::Key_F3);
        QTRY_COMPARE(row(other),2); // Substring can still select foo_bar.
        QVERIFY(!first->isDirty() && !second->isDirty());
        QCOMPARE(readFile(lp),lb); QCOMPARE(readFile(rp),rb);
        QCOMPARE(readFile(lp2),lb); QCOMPARE(readFile(rp2),rb);
    }

    void mergeRibbonSourceChoicesFollowCurrentBlock_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("equal-source") << 0;
        QTest::newRow("phantom-source") << 1;
        QTest::newRow("auto-merged-difference") << 2;
        QTest::newRow("manual-joined-block") << 3;
        QTest::newRow("resolved-conflict-still-selectable") << 4;
        QTest::newRow("tab-switch-restores-disabled-choice") << 5;
        QTest::newRow("source-second-conflict") << 6;
    }

    void mergeRibbonSourceChoicesFollowCurrentBlock()
    {
        QFETCH(int, mode);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto base = directory.filePath("base.txt"), left = directory.filePath("left.txt"),
            right = directory.filePath("right.txt"), target = directory.filePath("merged.txt");
        const QByteArray baseBytes("a\nmid\nb\ntail\n"),
            leftBytes(mode == 2 ? "first left\nmid\nb\ntail\n" : "first left\nmid\nsecond left\ntail\n"),
            rightBytes(mode == 2 ? baseBytes : QByteArray("first right\nmid\nsecond right\ntail\n")),
            oldOutput("existing output\n");
        writeFile(base, baseBytes); writeFile(left, leftBytes);
        writeFile(right, rightBytes); writeFile(target, oldOutput);

        MainWindow window;
        window.resize(1600, 800);
        window.show();
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        Cli::Request request;
        request.sessionType = QStringLiteral("text-merge");
        request.base = base; request.left = left; request.right = right; request.output = target;
        QVERIFY(window.openRequest(request));
        auto *area = sessions(window);
        QVERIFY(area);
        auto *merge = qobject_cast<TextMergeSession *>(area->currentSession());
        QVERIFY(merge && merge->widget());
        auto *source = merge->widget()->findChild<QPlainTextEdit *>(QStringLiteral("mergeLeftPane"));
        auto *output = merge->widget()->findChild<QPlainTextEdit *>(QStringLiteral("mergeOutputPane"));
        QVERIFY(source && output && source->isReadOnly());

        const QStringList ids{QStringLiteral("merge.useleft"), QStringLiteral("merge.useright"),
            QStringLiteral("merge.leftthenright"), QStringLiteral("merge.rightthenleft")};
        const QStringList localNames{QStringLiteral("mergeAcceptLeft"), QStringLiteral("mergeAcceptRight"),
            QStringLiteral("mergeAcceptLeftRight"), QStringLiteral("mergeAcceptRightLeft")};
        QList<QAction *> global, local;
        auto &registry = CommandRegistry::instance();
        for (int i = 0; i < ids.size(); ++i) {
            QAction *action = nullptr;
            for (auto *candidate : window.findChildren<QAction *>()) {
                if (candidate->property("commandId").toString() == ids[i]
                    && candidate->objectName() == QStringLiteral("cmd_") + ids[i]) {
                    action = candidate;
                    break;
                }
            }
            QVERIFY(action && registry.find(ids[i]));
            global.append(action);
            local.append(merge->widget()->findChild<QAction *>(localNames[i]));
            QVERIFY(local.last());
        }
        const auto choicesMatch = [&](bool simple, bool both) {
            bool result = true;
            for (int i = 0; i < ids.size(); ++i) {
                const bool expected = i < 2 ? simple : both;
                const auto *command = registry.find(ids[i]);
                if (!command || command->enabled != expected
                    || global[i]->isEnabled() != expected || local[i]->isEnabled() != expected) {
                    qWarning() << ids[i] << "expected" << expected
                               << "registry" << (command && command->enabled)
                               << "ribbon" << global[i]->isEnabled()
                               << "local" << local[i]->isEnabled();
                    result = false;
                }
            }
            return result;
        };
        const auto clickSourceLine = [&](int row, int column = 1) {
            const auto block = source->document()->findBlockByNumber(row);
            if (!block.isValid()) return false;
            QTextCursor cursor(block);
            cursor.setPosition(block.position() + qMin(column, block.length() - 1));
            const QPoint point = source->cursorRect(cursor).center();
            if (!source->viewport()->rect().contains(point)
                || source->cursorForPosition(point).position() != cursor.position()) return false;
            QTest::mouseClick(source->viewport(), Qt::LeftButton, Qt::NoModifier, point);
            return source->textCursor().position() == cursor.position();
        };

        if (mode != 2) {
            QCOMPARE(merge->unresolvedCount(), 2);
            QVERIFY(choicesMatch(true, true));
        }
        if (mode == 0 || mode == 5) {
            QVERIFY(clickSourceLine(1));
            QCOMPARE(merge->mergeResult().blocks[merge->currentBlock()].kind, Merge::Kind::Unchanged);
            if (mode == 5) {
                // A real second comparison must not leave this merge's global
                // controls enabled when switching back to its equal source row.
                auto *text = window.openComparison("text", left, right);
                QVERIFY(text && area->currentSession() == text);
                for (auto *action : global) QVERIFY(!action->isEnabled());
                area->setCurrentWidget(merge->widget());
                QCOMPARE(area->currentSession(), static_cast<CompareSession *>(merge));
            }
        } else if (mode == 1) {
            QVERIFY(clickSourceLine(source->document()->lastBlock().blockNumber(), 0));
            QCOMPARE(merge->currentBlock(), -1);
        } else if (mode == 2) {
            QVERIFY(clickSourceLine(0));
            QVERIFY(merge->currentBlock() >= 0);
            QCOMPARE(merge->mergeResult().blocks[merge->currentBlock()].kind, Merge::Kind::LeftOnly);
        } else if (mode == 3) {
            output->setFocus();
            QTRY_VERIFY(output->hasFocus());
            auto cursor = output->textCursor();
            cursor.setPosition(0);
            cursor.setPosition(QStringLiteral("a\nmid\nb\n").size(), QTextCursor::KeepAnchor);
            output->setTextCursor(cursor);
            QApplication::clipboard()->setText(QStringLiteral("replacement\n"));
            QTest::keySequence(output, QKeySequence::Paste);
            QCOMPARE(merge->outputText(), QStringLiteral("replacement\ntail\n"));
            QVERIFY(clickSourceLine(0));
            QVERIFY(merge->currentBlock() >= 0);
            QVERIFY(merge->outputRanges()[merge->currentBlock()].manualGroup);
        } else if (mode == 6) {
            QVERIFY(clickSourceLine(2));
            QVERIFY(merge->currentBlock() >= 0);
            QCOMPARE(merge->mergeResult().blocks[merge->currentBlock()].kind, Merge::Kind::Conflict);
        }

        const bool simple = mode == 2 || mode == 4 || mode == 6;
        const bool both = mode == 4 || mode == 6;
        QVERIFY(choicesMatch(simple, both));
        const auto before = merge->outputText();
        const int unresolved = merge->unresolvedCount();
        QSignalSpy errors(merge, &CompareSession::errorReported);
        // Exercise unavailable command dispatch only after verifying it is
        // really disabled; the old code would otherwise show an error dialog.
        for (int i = 0; i < ids.size(); ++i)
            if (!(i < 2 ? simple : both))
                QVERIFY(!registry.trigger(ids[i]));
        QCOMPARE(errors.count(), 0);
        QCOMPARE(merge->outputText(), before);
        QCOMPARE(merge->unresolvedCount(), unresolved);
        if (mode == 4 || mode == 6) {
            global[0]->trigger();
            QCOMPARE(merge->outputText(), mode == 4 ? QStringLiteral("first left\nmid\nb\ntail\n")
                                                   : QStringLiteral("a\nmid\nsecond left\ntail\n"));
            QCOMPARE(merge->unresolvedCount(), 1);
            // A resolved conflict is still a valid place to choose another side.
            QVERIFY(choicesMatch(true, true));
            if (mode == 4) {
                global[1]->trigger();
                QCOMPARE(merge->outputText(), QStringLiteral("first right\nmid\nb\ntail\n"));
                QCOMPARE(merge->unresolvedCount(), 1);
            }
        } else if (mode == 2) {
            global[0]->trigger();
            QCOMPARE(merge->outputText(), QString::fromUtf8(leftBytes));
            QCOMPARE(merge->unresolvedCount(), 0);
            QVERIFY(choicesMatch(true, false));
        } else if (mode == 5) {
            QVERIFY(clickSourceLine(2));
            QVERIFY(choicesMatch(true, true));
            global[0]->trigger();
            QCOMPARE(merge->outputText(), QStringLiteral("a\nmid\nsecond left\ntail\n"));
        }
        QCOMPARE(errors.count(), 0);
        QCOMPARE(readFile(base), baseBytes);
        QCOMPARE(readFile(left), leftBytes);
        QCOMPARE(readFile(right), rightBytes);
        QCOMPARE(readFile(target), oldOutput);
    }

    void repeatFindCommandsFollowCurrentTextSession()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto leftPath = directory.filePath("left.txt"), rightPath = directory.filePath("right.txt");
        const auto otherLeft = directory.filePath("other-left.txt"), otherRight = directory.filePath("other-right.txt");
        const auto binLeft = directory.filePath("left.bin"), binRight = directory.filePath("right.bin");
        const QByteArray leftBytes("top\nneedle first\nneedle second\nneedle third\nend\n");
        const QByteArray rightBytes("top\nother\nneedle second\nelse\nend\n");
        const QByteArray otherLeftBytes("top\nother first\nother second\nend\n");
        const QByteArray otherRightBytes("top\nother right\nelse\nend\n");
        const QByteArray binLeftBytes("abcabcabc"), binRightBytes("abcabcabd");
        writeFile(leftPath, leftBytes);
        writeFile(rightPath, rightBytes);
        writeFile(otherLeft, otherLeftBytes);
        writeFile(otherRight, otherRightBytes);
        writeFile(binLeft, binLeftBytes);
        writeFile(binRight, binRightBytes);

        MainWindow window;
        window.resize(1280, 800);
        window.show();
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        auto *area = sessions(window);
        auto *first = qobject_cast<TextCompareSession *>(window.openComparison("text", leftPath, rightPath));
        QVERIFY(first && area);
        QVERIFY(!first->usesLocalShortcuts());
        auto *pane = first->widget()->findChild<TextPane *>("leftTextPane");
        QVERIFY(pane && first->goToLine(1, true));
        QTRY_VERIFY(pane->hasFocus());
        auto &registry = CommandRegistry::instance();
        const auto *initialNext = registry.find("edit.findnext");
        QVERIFY(!initialNext || !initialNext->enabled);
        const auto line = [](TextPane *editor) {
            return editor->lineNumbers().value(editor->textCursor().blockNumber(), -1);
        };
        const auto search = [&](TextPane *editor, const QString &query) {
            return TestSupport::answerFindDialog(query, true, [&] {
                QTest::keySequence(editor, QKeySequence::Find);
            });
        };

        const auto found = search(pane, QStringLiteral("needle"));
        QVERIFY2(found.ok(true), qPrintable(found.diagnostic));
        QCOMPARE(line(pane), 1);
        TestSupport::settleFindDialogOwner(&window);
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QTRY_VERIFY(pane->hasFocus());
        QTest::keyClick(pane, Qt::Key_F3);
        QTRY_COMPARE(line(pane), 2);
        // MainWindow's command binder is authoritative: Ribbon actions and
        // keyboard shortcuts must share one search state and execute once.
        const auto action = [&window](const QString &id) {
            for (auto *candidate : window.findChildren<QAction *>()) {
                if (candidate->property("commandId").toString() == id
                    && candidate->objectName() == QStringLiteral("cmd_") + id) return candidate;
            }
            return static_cast<QAction *>(nullptr);
        };
        auto *next = action(QStringLiteral("edit.findnext"));
        auto *previous = action(QStringLiteral("edit.findprevious"));
        QVERIFY(next && previous && next->isEnabled() && previous->isEnabled());
        next->trigger();
        QTRY_COMPARE(line(pane), 3);
        previous->trigger();
        QTRY_COMPARE(line(pane), 2);
        pane->setFocus();
        QTest::keyClick(pane, Qt::Key_F3, Qt::ShiftModifier);
        QTRY_COMPARE(line(pane), 1);

        auto *second = qobject_cast<TextCompareSession *>(window.openComparison("text", otherLeft, otherRight));
        QVERIFY(second && second != first);
        auto *otherPane = second->widget()->findChild<TextPane *>("leftTextPane");
        QVERIFY(otherPane && second->goToLine(1, true));
        QTRY_VERIFY(otherPane->hasFocus());
        QVERIFY(!next->isEnabled() && !previous->isEnabled());
        QTest::keyClick(otherPane, Qt::Key_F3);
        QCOMPARE(line(otherPane), 0);
        const auto otherFound = search(otherPane, QStringLiteral("other"));
        QVERIFY2(otherFound.ok(true), qPrintable(otherFound.diagnostic));
        TestSupport::settleFindDialogOwner(&window);
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QTRY_VERIFY(otherPane->hasFocus());
        QTest::keyClick(otherPane, Qt::Key_F3);
        QTRY_COMPARE(line(otherPane), 2);
        QCOMPARE(otherPane->textCursor().selectedText(), QStringLiteral("other"));
        area->setCurrentWidget(first->widget());
        pane->setFocus();
        QTRY_VERIFY(pane->hasFocus());
        QVERIFY(next->isEnabled() && previous->isEnabled());
        QTest::keyClick(pane, Qt::Key_F3);
        QTRY_COMPARE(line(pane), 2);
        QCOMPARE(pane->textCursor().selectedText(), QStringLiteral("needle"));

        auto *hex = qobject_cast<HexCompareSession *>(window.openComparison("hex", binLeft, binRight));
        QVERIFY(hex);
        auto *hexPane = hex->widget()->findChild<QWidget *>(QStringLiteral("hexLeftPane"));
        QVERIFY(hexPane);
        hexPane->setFocus();
        QTRY_VERIFY(hexPane->hasFocus());
        QVERIFY(!next->isEnabled() && !previous->isEnabled());
        hex->setSearchLeftSide(true);
        QVERIFY(hex->findText(QStringLiteral("abc")));
        QTRY_COMPARE_WITH_TIMEOUT(hex->searchResult().state, Hex::SearchState::Found, 1000);
        QCOMPARE(hex->currentOffset(), qint64(0));
        QTest::keyClick(hexPane, Qt::Key_F3);
        QTRY_COMPARE_WITH_TIMEOUT(hex->currentOffset(), qint64(3), 1000);
        QTest::keyClick(hexPane, Qt::Key_F3, Qt::ShiftModifier);
        QTRY_COMPARE_WITH_TIMEOUT(hex->currentOffset(), qint64(0), 1000);
        area->setCurrentWidget(first->widget());
        pane->setFocus();
        QTRY_VERIFY(pane->hasFocus());
        QTest::keyClick(pane, Qt::Key_F3);
        QTRY_COMPARE(line(pane), 3);
        QCOMPARE(pane->textCursor().selectedText(), QStringLiteral("needle"));
        QCOMPARE(readFile(leftPath), leftBytes);
        QCOMPARE(readFile(rightPath), rightBytes);
        QCOMPARE(readFile(otherLeft), otherLeftBytes);
        QCOMPARE(readFile(otherRight), otherRightBytes);
        QCOMPARE(readFile(binLeft), binLeftBytes);
        QCOMPARE(readFile(binRight), binRightBytes);
        QVERIFY(!first->isDirty() && !second->isDirty());
    }

    void hexDifferenceShortcutsAreUnambiguous()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto left = directory.filePath("left.bin"), right = directory.filePath("right.bin");
        writeFile(left, "abcdef");
        writeFile(right, "aBcdEf");
        MainWindow window;
        window.resize(1280, 800); window.show(); window.activateWindow();
        auto *hex = qobject_cast<HexCompareSession *>(window.openComparison("hex", left, right));
        QVERIFY(hex);
        auto *pane = hex->widget()->findChild<QWidget *>(QStringLiteral("hexLeftPane"));
        QVERIFY(pane);
        pane->setFocus();
        QTest::qWait(50);
        int previousBindings = 0;
        for (auto *shortcut : window.findChildren<QShortcut *>())
            if (shortcut->isEnabled() && shortcut->key() == QKeySequence(Qt::Key_F7))
                ++previousBindings;
        QCOMPARE(previousBindings, 1);
        hex->lastDifference();
        QCOMPARE(hex->currentOffset(), qint64(4));
        QTest::keyClick(pane, Qt::Key_F7);
        QTRY_COMPARE_WITH_TIMEOUT(hex->currentOffset(), qint64(1), 1000);
        QTest::keyClick(pane, Qt::Key_F8);
        QTRY_COMPARE_WITH_TIMEOUT(hex->currentOffset(), qint64(4), 1000);
        QTest::keyClick(pane, Qt::Key_F7, Qt::ShiftModifier);
        QTRY_COMPARE_WITH_TIMEOUT(hex->currentOffset(), qint64(1), 1000);
        QTest::keyClick(pane, Qt::Key_F8);
        QTRY_COMPARE_WITH_TIMEOUT(hex->currentOffset(), qint64(4), 1000);

        const auto other = directory.filePath("other.bin");
        writeFile(other, "aBcdEf");
        auto *second = qobject_cast<HexCompareSession *>(window.openComparison("hex", left, other));
        QVERIFY(second && second != hex);
        auto *secondPane = second->widget()->findChild<QWidget *>(QStringLiteral("hexLeftPane"));
        QVERIFY(secondPane);
        secondPane->setFocus();
        second->lastDifference();
        QCOMPARE(second->currentOffset(), qint64(4));
        QTest::keyClick(secondPane, Qt::Key_F7, Qt::ShiftModifier);
        QTRY_COMPARE_WITH_TIMEOUT(second->currentOffset(), qint64(1), 1000);
        QCOMPARE(hex->currentOffset(), qint64(4));
    }

    void transientComparisonsNeverEnterRecentHistory()
    {
        QTemporaryDir directory;
        const auto left = directory.filePath("snapshot-left.txt"), right = directory.filePath("snapshot-right.txt");
        writeFile(left, "old\n"); writeFile(right, "new\n");
        MainWindow window;
        QVERIFY(recentSessions().isEmpty());
        auto *snapshot = window.openComparison("text", left, right, true);
        QVERIFY(snapshot); QVERIFY(snapshot->property("transientSource").toBool());
        QVERIFY(recentSessions().isEmpty());
        QVERIFY(sessions(window)->closeAllSessions());
        QVERIFY(window.openComparison("text", left, right));
        QCOMPARE(recentSessions().size(), 1);
    }

    void recentHistoryKeepsDistinctUnsavedMergeSourcesAndOutputs()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        Cli::Request request;
        request.sessionType = QStringLiteral("text-merge");
        request.left = directory.filePath(QStringLiteral("left.txt"));
        request.right = directory.filePath(QStringLiteral("right.txt"));
        const auto firstBase = directory.filePath(QStringLiteral("base-a.txt"));
        const auto secondBase = directory.filePath(QStringLiteral("base-b.txt"));
        const auto firstOutput = directory.filePath(QStringLiteral("out-a.txt"));
        const auto secondOutput = directory.filePath(QStringLiteral("out-b.txt"));
        writeFile(request.left, "same\n");
        writeFile(request.right, "same\n");
        writeFile(firstBase, "old-a\n");
        writeFile(secondBase, "old-b\n");
        MainWindow window;
        QVERIFY(recentSessions().isEmpty());
        request.base = firstBase;
        request.output = firstOutput;
        QVERIFY(window.openRequest(request));
        request.output = secondOutput;
        QVERIFY(window.openRequest(request));
        request.base = secondBase;
        QVERIFY(window.openRequest(request));
        QCOMPARE(recentSessions().size(), 3);

        request.base = firstBase;
        request.output = firstOutput;
        QVERIFY(window.openRequest(request));
        const auto recent = recentSessions();
        QCOMPARE(recent.size(), 3);
        const auto latestSources = recent.first().toObject().value(QStringLiteral("sources")).toObject();
        QCOMPARE(latestSources.value(QStringLiteral("base")).toString(), firstBase);
        QCOMPARE(latestSources.value(QStringLiteral("output")).toString(), firstOutput);

        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        auto *area = sessions(window);
        area->setCurrentWidget(area->homePage());
        auto *second = area->homePage()->findChild<QPushButton *>(QStringLiteral("recentSession-1"));
        QVERIFY(second);
        QVERIFY(second->text().contains(secondBase));
        QVERIFY(second->text().contains(secondOutput));
        second->click();
        const auto *reopened = qobject_cast<TextMergeSession *>(area->currentSession());
        QVERIFY(reopened);
        QCOMPARE(reopened->basePath(), secondBase);
        QCOMPARE(reopened->outputPath(), secondOutput);
    }

    void localizedTextReportFilterWritesPlainText()
    {
        class ReportTranslator final : public QTranslator {
        public:
            bool isEmpty() const override { return false; }
            QString translate(const char *, const char *source, const char *, int) const override
            {
                if (qstrcmp(source, "HTML report (*.html);;Text report (*.txt)") == 0)
                    return QStringLiteral("网页报表 (*.html);;纯文本报表 (*.txt)");
                return {};
            }
        } translator;
        struct Restore {
            bool nativeDialogsDisabled;
            QTranslator *translator;
            ~Restore() {
                QCoreApplication::removeTranslator(translator);
                QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, nativeDialogsDisabled);
            }
        } restore{QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs), &translator};
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        QVERIFY(QCoreApplication::installTranslator(&translator));
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        const auto report = directory.filePath("report.txt");
        writeFile(left, "before\n"); writeFile(right, "after\n");
        MainWindow window;
        QVERIFY(window.openComparison("text", left, right));

        bool selected = false;
        QTimer responder;
        connect(&responder, &QTimer::timeout, &window, [&] {
            auto *picker = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
            if (!picker) return;
            responder.stop();
            const auto filter = QStringLiteral("纯文本报表 (*.txt)");
            if (!picker->nameFilters().contains(filter)) { picker->reject(); return; }
            picker->selectNameFilter(filter);
            picker->selectFile(report);
            selected = true;
            QMetaObject::invokeMethod(picker, "accept");
        });
        QTimer watchdog;
        bool timedOut = false;
        watchdog.setSingleShot(true);
        connect(&watchdog, &QTimer::timeout, &window, [&] {
            timedOut = true;
            if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget()))
                dialog->reject();
        });
        responder.start(10);
        watchdog.start(10000);
        QVERIFY(CommandRegistry::instance().trigger(QStringLiteral("report.file")));
        QVERIFY(!timedOut);
        QVERIFY(selected);
        QVERIFY(QFileInfo::exists(report));
        const auto output = readFile(report);
        QVERIFY(output.contains("before"));
        QVERIFY(!output.contains("<!doctype html>"));
    }

    void folderReportUsesOptionsFromPublishedScan()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto left = directory.filePath("left");
        const auto right = directory.filePath("right");
        QVERIFY(QDir().mkpath(left + "/nested"));
        QVERIFY(QDir().mkpath(right + "/nested"));
        writeFile(left + "/nested/one.txt", "left");
        writeFile(right + "/nested/one.txt", "right");
        MainWindow window;
        auto *folder = qobject_cast<FolderCompareSession *>(window.openComparison("folder", left, right));
        QVERIFY(folder);
        auto &commands = CommandRegistry::instance();
        const QString reportId = QStringLiteral("report.clipboard");
        QVERIFY(!commands.find(reportId)->enabled);
        auto options = folder->comparisonOptions();
        options.recursive = true;
        QVERIFY(folder->setComparisonOptions(options));
        QVERIFY(folder->reload());
        QVERIFY(!commands.find(reportId)->enabled);
        QTRY_VERIFY_WITH_TIMEOUT(!folder->isScanning(), 5000);
        QVERIFY(commands.find(reportId)->enabled);

        options.recursive = false;
        QVERIFY(folder->setComparisonOptions(options));
        QApplication::clipboard()->clear();
        QVERIFY(commands.trigger(reportId));
        const auto beforeReload = QApplication::clipboard()->text();
        QVERIFY(beforeReload.contains(QStringLiteral("递归：是")));
        QVERIFY(beforeReload.contains(QStringLiteral("nested/one.txt")));

        QVERIFY(folder->reload());
        QVERIFY(!commands.find(reportId)->enabled);
        QTRY_VERIFY_WITH_TIMEOUT(!folder->isScanning(), 5000);
        QVERIFY(commands.find(reportId)->enabled);
        QVERIFY(commands.trigger(reportId));
        const auto afterReload = QApplication::clipboard()->text();
        QVERIFY(afterReload.contains(QStringLiteral("递归：否")));
        QVERIFY(!afterReload.contains(QStringLiteral("nested/one.txt")));
    }

    void implementedCommandIconsRenderFromPackagedResources()
    {
        MainWindow window;
        for (const auto &command : CommandRegistry::instance().all()) {
            if (!command.handler) continue;
            const QString detail = command.id + QStringLiteral(": ") + command.icon;
            QVERIFY2(QFile::exists(command.icon), qPrintable(detail));
            QVERIFY2(!QIcon(command.icon).pixmap(20, 20).isNull(), qPrintable(detail));
        }
    }

    void destroyingWindowWithFolderWorkDoesNotLeaveSessionsAlive()
    {
        QTemporaryDir directory;
        const auto left = directory.filePath("left"), right = directory.filePath("right");
        QVERIFY(QDir().mkpath(left)); QVERIFY(QDir().mkpath(right));
        for (int i = 0; i < 200; ++i) {
            const QString name = QStringLiteral("/entry-%1.txt").arg(i);
            writeFile(left + name, "left contents\n");
            writeFile(right + name, "right contents\n");
        }
        QScopedPointer<MainWindow> window(new MainWindow);
        auto *folder = qobject_cast<FolderCompareSession *>(window->openComparison("folder", left, right));
        QVERIFY(folder);
        QPointer<FolderCompareSession> tracked(folder);
        // Do not wait for the scan: window destruction owns worker cancellation.
        window.reset();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
        QVERIFY(tracked.isNull());
    }

    // TXT-010 第 4 条的后半句：「（行尾）混合时给出警告图标」。
    // 图标住在状态栏里、由 `CompareSession::StatusSeverity` 驱动，所以这一条
    // 必须从**真窗口**上验：会话那一层的严重度在 `Tests/TextView` 已经钉住，
    // 但「严重度变了，图标到底亮没亮」只在这条链上（会话 -> SessionArea -> MainWindow）。
    void statusBarWarningIconFollowsMixedLineEndings()
    {
        QTemporaryDir directory;
        const auto left = directory.filePath("left.txt"), right = directory.filePath("right.txt");
        const auto mixed = directory.filePath("mixed.txt");
        writeFile(left, "one\ntwo\n");
        writeFile(right, "one\ntwo\n");
        writeFile(mixed, "one\r\ntwo\n"); // LF + CRLF → 混合

        MainWindow window;
        window.resize(1280, 800);
        window.show();
        auto *icon = window.findChild<QLabel *>(QStringLiteral("statusWarningIcon"));
        QVERIFY(icon);
        // 图标在装配时就设好了，之后切换的只是可见性。若改成「亮的时候才设 pixmap」，
        // 这里会红——而那个写法的代价是状态栏右侧每次刷新都重建一遍 pixmap。
        const QPixmap *pixmap = icon->pixmap();
        QVERIFY(pixmap && !pixmap->isNull());

        auto *text = qobject_cast<TextCompareSession *>(window.openComparison("text", left, right));
        QVERIFY(text);
        QCoreApplication::processEvents();
        // 两侧都是纯 LF → 不警告、图标不出现。
        QCOMPARE(text->statusSeverity(), CompareSession::StatusSeverity::Normal);
        QVERIFY(!icon->isVisible());

        // 把左侧换成混合行尾的文件 → 图标出现。
        QVERIFY(text->setPaths(mixed, right));
        QCOMPARE(text->statusSeverity(), CompareSession::StatusSeverity::Warning);
        QVERIFY(icon->isVisible());

        // 换回去 → 图标灭。只验「亮」不验「灭」，一个「一旦警告就回不去」的
        // 实现照样全绿，而用户看到的是一个永远亮着的警告。
        QVERIFY(text->setPaths(left, right));
        QCOMPARE(text->statusSeverity(), CompareSession::StatusSeverity::Normal);
        QVERIFY(!icon->isVisible());

        // **切标签**这条链单独走一遍：严重度是**当前**会话的属性，两个会话
        // 一混合一干净，来回切必须跟着变。`MainWindow::refreshStatusBar()` 与
        // `SessionArea` 的 `currentChanged` 转发各自都只负责一半，
        // 少任何一半，现象都是「切过去图标还留着上一个会话的状态」。
        auto *clean = qobject_cast<TextCompareSession *>(window.openComparison("text", left, right));
        QVERIFY(clean); // 新标签自动成为当前会话（两侧都干净 → 图标不该亮）
        QCoreApplication::processEvents();
        QVERIFY(!icon->isVisible());

        auto *mixedSession = qobject_cast<TextCompareSession *>(window.openComparison("text", mixed, right));
        QVERIFY(mixedSession);
        QCoreApplication::processEvents();
        QVERIFY(icon->isVisible());

        auto *area = sessions(window);
        area->setCurrentIndex(area->indexOf(clean->widget()));
        QCoreApplication::processEvents();
        QVERIFY2(!icon->isVisible(), "切到干净会话后图标必须灭");

        area->setCurrentIndex(area->indexOf(mixedSession->widget()));
        QCoreApplication::processEvents();
        QVERIFY2(icon->isVisible(), "切回混合会话后图标必须回来");

        // 关掉所有会话（回到 Home 页）时也不该留着上一个会话的图标。
        QVERIFY(area->closeAllSessions());
        QCoreApplication::processEvents();
        QVERIFY(!icon->isVisible());
    }

    // VCS-001 第 3 条：主窗口把「这台机器上能不能做 VCS 查询」落到版本控制命令上。
    void vcsCommandsFollowTheInjectedBackendAvailability()
    {
        MainWindow window;
        auto &registry = CommandRegistry::instance();
        // 哪些命令属于版本控制，判据取自**服务层那一个**（不是在这里另写一遍前缀比较）：
        // 界面上「哪些命令要跟着置灰」与这里「哪些命令该被检查」必须是同一句话，
        // 否则两边各写一份，改了一处另一处会静默地不再覆盖新加的命令。
        const auto vcsIds = [&registry] {
            QStringList ids;
            for (const Command &command : registry.all())
                if (Vcs::isVcsActionId(command.actionId)) ids << command.id;
            return ids;
        };
        const QStringList ids = vcsIds();
        // 空清单会让下面每一条断言都平凡成立——而「一条都没覆盖到」正是降级没接上
        // 的样子（护栏自己也会变成绿灯）。所以先把清单本身钉住。
        QCOMPARE(ids.size(), 3);
        QVERIFY(ids.contains(QStringLiteral("vcs.diffhead")));
        QVERIFY(ids.contains(QStringLiteral("vcs.tworevisions")));
        QVERIFY(ids.contains(QStringLiteral("vcs.log")));

        // ① 没有 git：全部置灰，且原因里说得出「未检测到 git」。
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        Vcs::Options missingOptions;
        missingOptions.gitExecutable = temporary.filePath(QStringLiteral("no-such-git/git"));
        Vcs::GitBackend missing(missingOptions);
        window.setVcsBackend(&missing);
        for (const QString &id : vcsIds()) {
            const Command *command = registry.find(id);
            QVERIFY2(command, qPrintable(id));
            QVERIFY2(!command->enabled, qPrintable(id));
            QVERIFY2(command->disabledReason.contains(QStringLiteral("未检测到 git")),
                     qPrintable(command->disabledReason));
        }

        // ② 传 nullptr 回到构造时自建的那个后端。期望值由**同一个后端重新算一遍**
        //    得到，因此这条断言在有没有 git 的机器上都是真的，而不是「本机恰好有」。
        window.setVcsBackend(nullptr);
        Vcs::GitBackend sameAsBuiltIn;
        const auto expected = Vcs::probeAvailability(&sameAsBuiltIn);
        for (const QString &id : vcsIds()) {
            const Command *command = registry.find(id);
            QVERIFY2(command, qPrintable(id));
            QCOMPARE(command->enabled, expected.available);
            QCOMPARE(command->disabledReason, expected.reason);
        }
        // 本机有 git 时必须真的是「可用」，否则「可用」这一支就只在假后端上成立。
        QCOMPARE(registry.find(QStringLiteral("vcs.diffhead"))->enabled,
                 !QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty());
    }
};

QTEST_MAIN(AppIntegrationTests)
#include "tst_appintegration.moc"
