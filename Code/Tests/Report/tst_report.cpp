#include <QtTest>
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <algorithm>
#include "report.h"

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

using namespace LqCompare;
namespace R = LqCompare::Report;

namespace {
QByteArray readBytes(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) qFatal("Unable to read test fixture");
    return file.readAll();
}
void putBytes(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        qFatal("Unable to create temporary fixture");
}
R::Metadata metadata()
{
    R::Metadata value;
    value.title = QStringLiteral("中文差异 😀");
    value.leftSource = QStringLiteral("left/中文源.txt");
    value.rightSource = QStringLiteral("right/中文源.txt");
    value.toolVersion = QStringLiteral("LqCompare test-version-42");
    value.generatedAt = QDateTime::fromString(QStringLiteral("2026-09-20T15:04:05Z"), Qt::ISODate);
    value.settings = QStringList{QStringLiteral("用户设置：保留中文")};
    return value;
}
QString decodedHtmlText(QString html)
{
    // Inspect visible payload independently from the exact choice of HTML entities.
    html.remove(QRegularExpression(QStringLiteral("<[^>]*>")));
    html.replace(QStringLiteral("&lt;"), QStringLiteral("<"));
    html.replace(QStringLiteral("&gt;"), QStringLiteral(">"));
    html.replace(QStringLiteral("&quot;"), QStringLiteral("\""));
    html.replace(QStringLiteral("&#34;"), QStringLiteral("\""));
    html.replace(QStringLiteral("&#39;"), QStringLiteral("'"));
    html.replace(QStringLiteral("&#x27;"), QStringLiteral("'"), Qt::CaseInsensitive);
    html.replace(QStringLiteral("&apos;"), QStringLiteral("'"));
    html.replace(QStringLiteral("&amp;"), QStringLiteral("&"));
    return html;
}
R::Model fixtureModel()
{
    Text::Document left, right;
    const QString leftPath = QFINDTESTDATA("fixtures/text-left.txt");
    const QString rightPath = QFINDTESTDATA("fixtures/text-right.txt");
    if (leftPath.isEmpty() || rightPath.isEmpty()
        || !Text::Document::decode(readBytes(leftPath), &left)
        || !Text::Document::decode(readBytes(rightPath), &right))
        qFatal("Unable to decode real UTF-8 text fixtures");
    Text::CompareOptions options;
    options.ignoreCase = true;
    options.whitespace = Text::Whitespace::IgnoreChanges;
    return R::fromText(left, right, Text::compare(left.lines(), right.lines(), options), options, metadata());
}
R::Model manyRows(int count)
{
    R::Model model;
    model.metadata = metadata();
    model.rows.reserve(count);
    for (int index = 0; index < count; ++index) {
        R::Row row;
        row.state = R::State::Changed;
        row.leftLine = row.rightLine = index + 1;
        row.left = QStringLiteral("旧行 %1 中文😀").arg(index);
        row.right = QStringLiteral("新行 %1 中文😀").arg(index);
        model.rows.append(row);
    }
    return model;
}
Folder::Entry folderEntry(const QString &path, Folder::Status status,
                          Folder::Kind leftKind = Folder::Kind::File,
                          Folder::Kind rightKind = Folder::Kind::File)
{
    Folder::Entry entry;
    entry.relativePath = path;
    entry.status = status;
    entry.left.kind = leftKind;
    entry.right.kind = rightKind;
    entry.left.info.exists = leftKind != Folder::Kind::Missing;
    entry.right.info.exists = rightKind != Folder::Kind::Missing;
    entry.left.info.isDirectory = leftKind == Folder::Kind::Directory;
    entry.right.info.isDirectory = rightKind == Folder::Kind::Directory;
    entry.left.info.size = 123;
    entry.right.info.size = 456;
    return entry;
}

// A real sequential QIODevice: short writes are legal, -1/0 must stop promptly.
class ControlledDevice final : public QIODevice
{
public:
    explicit ControlledDevice(qint64 chunk = 17, qint64 failAfter = -1, bool returnZero = false)
        : m_chunk(chunk), m_failAfter(failAfter), m_returnZero(returnZero)
    { open(QIODevice::WriteOnly); }
    QByteArray bytes;
    int calls = 0;
    qint64 largestRequest = 0;
    bool isSequential() const override { return true; }
protected:
    qint64 readData(char *, qint64) override { return -1; }
    qint64 writeData(const char *data, qint64 size) override
    {
        ++calls;
        largestRequest = qMax(largestRequest, size);
        if (m_failAfter >= 0 && bytes.size() >= m_failAfter) {
            setErrorString(QStringLiteral("Injected write failure"));
            return m_returnZero ? 0 : -1;
        }
        qint64 count = qMin(size, m_chunk);
        if (m_failAfter >= 0) count = qMin(count, m_failAfter - bytes.size());
        bytes.append(data, int(count));
        return count;
    }
private:
    qint64 m_chunk;
    qint64 m_failAfter;
    bool m_returnZero;
};
}

class ReportTests : public QObject
{
    Q_OBJECT
private slots:
    void realTextMappingAndDefaultFilters()
    {
        const R::Model model = fixtureModel();
        QCOMPARE(model.kind, R::Kind::Text);
        // 报表的行是差异块的直接投影，所以 TXT-005 会改变这里的数：`<script>…`
        // 与 `<img …>` 这对行在出厂阈值（50）下**不够像**（相似度远低于阈值），
        // 于是它们不再并成一行「修改」，而是各占一行（左独有 + 右独有）。
        // 行数 10 → 11、`changed` 2 → 1、两侧独有各 1 → 2，都是这一条的直接后果；
        // 报表没有自己的行模型，它只是把 `Text::Result` 摊平（这个用例守的就是这件事）。
        QCOMPARE(model.rows.size(), 11);
        QCOMPARE(model.metadata.leftSource, metadata().leftSource);
        QCOMPARE(model.metadata.rightSource, metadata().rightSource);
        QVERIFY(model.metadata.settings.contains(metadata().settings.first()));
        QVERIFY(model.metadata.settings.size() > metadata().settings.size());
        const R::Statistics defaults = R::statistics(model);
        QCOMPARE(defaults.total, qint64(11));
        QCOMPARE(defaults.equal, qint64(5));
        QCOMPARE(defaults.ignored, qint64(1));
        QCOMPARE(defaults.changed, qint64(1));
        QCOMPARE(defaults.leftOnly, qint64(2));
        QCOMPARE(defaults.rightOnly, qint64(2));
        QCOMPARE(defaults.exported, qint64(5));
        QVERIFY(defaults.hasDifferences());
        QVERIFY(defaults.complete);
        QCOMPARE(model.rows.first().leftLine, 1);
        QCOMPARE(model.rows.first().rightLine, 1);
        QCOMPARE(model.rows.first().left, QStringLiteral("中文标题 😀"));
        QCOMPARE(model.rows[1].state, R::State::Ignored);
        // 下标按新的行序对齐：插入行（3）把后面所有行都推后了一格。
        QCOMPARE(model.rows[6].state, R::State::LeftOnly);
        QCOMPARE(model.rows[6].leftLine, 6);
        QCOMPARE(model.rows[6].rightLine, 0);
        QCOMPARE(model.rows[8].state, R::State::RightOnly);
        QCOMPARE(model.rows[8].leftLine, 0);
        QCOMPARE(model.rows[8].rightLine, 7);
        QCOMPARE(model.rows.last().left, QStringLiteral("末行旧"));
        QCOMPARE(model.rows.last().right, QStringLiteral("末行新"));

        R::Options options;
        options.includeEqual = options.includeIgnored = true;
        QCOMPARE(R::statistics(model, options).exported, qint64(11));
        options.includeOrphans = false;
        QCOMPARE(R::statistics(model, options).exported, qint64(7));
        options.includeEqual = options.includeIgnored = false;
        QCOMPARE(R::statistics(model, options).exported, qint64(1));
        R::Model filtered = model;
        filtered.rows.last().visible = false;
        const R::Statistics visible = R::statistics(filtered, options);
        QCOMPARE(visible.total, defaults.total);
        QCOMPARE(visible.changed, defaults.changed);
        QCOMPARE(visible.exported, qint64(0));
    }

    void exportedContentRespectsFilters()
    {
        const R::Model model = fixtureModel();
        R::Options options;
        options.format = R::Format::PlainText;
        QString output = R::render(model, options);
        QVERIFY(!output.contains(QStringLiteral("共同锚点一")));
        QVERIFY(!output.contains(QStringLiteral("Mixed CASE")));
        QVERIFY(output.contains(QStringLiteral("仅左内容<&>")));
        QVERIFY(output.contains(QStringLiteral("仅右内容<&>")));
        options.includeOrphans = false;
        output = R::render(model, options);
        QVERIFY(!output.contains(QStringLiteral("仅左内容<&>")));
        QVERIFY(!output.contains(QStringLiteral("仅右内容<&>")));
        QVERIFY(output.contains(QStringLiteral("末行旧")));
        options.includeEqual = options.includeIgnored = true;
        output = R::render(model, options);
        QVERIFY(output.contains(QStringLiteral("共同锚点一")));
        QVERIFY(output.contains(QStringLiteral("Mixed CASE")));
        R::Model filtered = model;
        filtered.rows.last().visible = false;
        QVERIFY(!R::render(filtered, options).contains(QStringLiteral("末行旧")));
    }

    void htmlEscapesEveryUntrustedField()
    {
        R::Model model = fixtureModel();
        model.kind = R::Kind::Folder; // Exercise paths as well as both text cells.
        // 挑「两侧都有内容的一行」当载荷时按**内容**找，不写死下标：TXT-005 之后
        // 行数随相似度阈值变（一行改写够像才并成一对），写死下标会让这个用例在夹具
        // 一动就退化成「拿空串当载荷」——而 `html.contains(payload)` 对空串恒真，
        // 于是失败信息是一条看不出原因的 "Raw HTML payload:"。先断言找到了那一行。
        int changed = -1;
        for (int index = 0; index < model.rows.size(); ++index) {
            const R::Row &row = model.rows[index];
            if (row.state == R::State::Changed && !row.left.isEmpty() && !row.right.isEmpty()) {
                changed = index;
                break;
            }
        }
        QVERIFY(changed >= 0);
        // 两侧单元格由本用例**注入**，不依赖夹具原文：这段断言要证的是「所有不可信
        // 字段都被转义」，而判据 `!html.contains(payload)` 对不含 HTML 元字符的载荷
        // （比如普通中文行）恒为假阳性——它本来就该原样出现在转义后的文本里。
        // 夹具一改就可能挑到那种行，所以载荷自己带 `<` `>` `"` `&` 才是有意义的。
        model.rows[changed].left = QStringLiteral("左<script>alert('cell')</script>\"&");
        model.rows[changed].right = QStringLiteral("右<img src='https://bad.invalid/cell'>\"&");
        model.metadata.title = QStringLiteral("标题</title><script>alert('title')</script>\"&");
        model.metadata.leftSource = QStringLiteral("左<iframe src='https://bad.invalid/left'>\"&");
        model.metadata.rightSource = QStringLiteral("右<img src='https://bad.invalid/right'>\"&");
        model.metadata.toolVersion = QStringLiteral("版本<meta http-equiv='refresh' content='0'>\"&");
        model.metadata.settings.append(QStringLiteral("设置<style>@import 'https://bad.invalid/style';</style>\"&"));
        model.warnings.append(QStringLiteral("警告<svg onload='alert(1)'>\"&"));
        model.rows[changed].path = QStringLiteral("目录/<a href='javascript:alert(1)'>路径</a>\"&.txt");
        model.rows[changed].detail = QStringLiteral("详情<object data='https://bad.invalid/object'>\"&");
        R::Options options;
        options.includeEqual = options.includeIgnored = true;
        const QString html = R::render(model, options);
        QVERIFY(!html.isEmpty());
        const QStringList payloads{model.metadata.title, model.metadata.leftSource,
            model.metadata.rightSource, model.metadata.toolVersion,
            model.metadata.settings.last(), model.warnings.first(),
            model.rows[changed].path, model.rows[changed].left, model.rows[changed].right,
            model.rows[changed].detail};
        const QString decoded = decodedHtmlText(html);
        for (const QString &payload : payloads) {
            QVERIFY2(!html.contains(payload), qPrintable(QStringLiteral("Raw HTML payload: ") + payload));
            QVERIFY2(decoded.contains(payload), qPrintable(QStringLiteral("Lost escaped content: ") + payload));
        }
        const QRegularExpression resourceTag(
            QStringLiteral("<(?:img|iframe|object|embed|link|base|svg)\\b|<script\\b[^>]*\\bsrc\\s*="),
            QRegularExpression::CaseInsensitiveOption);
        QVERIFY2(!resourceTag.match(html).hasMatch(), qPrintable(resourceTag.match(html).captured()));
        const QRegularExpression styles(QStringLiteral("<style\\b[^>]*>([\\s\\S]*?)</style>"),
                                        QRegularExpression::CaseInsensitiveOption);
        auto styleMatches = styles.globalMatch(html);
        while (styleMatches.hasNext()) {
            const QString css = styleMatches.next().captured(1);
            QVERIFY(!css.contains(QStringLiteral("@import"), Qt::CaseInsensitive));
            QVERIFY(!css.contains(QStringLiteral("url("), Qt::CaseInsensitive));
        }
        QVERIFY(html.contains(QStringLiteral("https://attack.invalid/像素")));
        QVERIFY(decoded.contains(QStringLiteral("中文标题 😀")));
    }

    void allFormatsAndLayouts_data()
    {
        QTest::addColumn<int>("format");
        QTest::addColumn<int>("layout");
        for (int format = 0; format < 2; ++format)
            for (int layout = 0; layout < 4; ++layout)
                QTest::newRow(qPrintable(QStringLiteral("format-%1-layout-%2").arg(format).arg(layout)))
                    << format << layout;
    }
    void allFormatsAndLayouts()
    {
        QFETCH(int, format);
        QFETCH(int, layout);
        const R::Model model = fixtureModel();
        R::Options options;
        options.format = R::Format(format);
        options.layout = R::Layout(layout);
        QString error = QStringLiteral("stale error");
        const QString output = R::render(model, options, &error);
        QVERIFY2(!output.isEmpty(), qPrintable(error));
        QVERIFY(error.isEmpty());
        const QString visible = format == int(R::Format::Html) ? decodedHtmlText(output) : output;
        QVERIFY(visible.contains(model.metadata.title));
        QVERIFY(visible.contains(model.metadata.leftSource));
        QVERIFY(visible.contains(model.metadata.rightSource));
        QVERIFY(visible.contains(model.metadata.toolVersion));
        QVERIFY(visible.contains(model.metadata.settings.first()));
        QVERIFY(visible.contains(QStringLiteral("2026-09-20")));
        QVERIFY(visible.contains(R::stateLabel(R::State::Changed)));
        QVERIFY(visible.contains(R::stateLabel(R::State::Ignored)));
        if (layout == int(R::Layout::SideBySide) || layout == int(R::Layout::Interleaved)) {
            QVERIFY(visible.contains(QStringLiteral("末行旧")));
            QVERIFY(visible.contains(QStringLiteral("末行新")));
        }
        if (format == int(R::Format::Html)) {
            QVERIFY(output.contains(QStringLiteral("<html"), Qt::CaseInsensitive));
            QVERIFY(output.contains(QStringLiteral("charset=\"utf-8\""), Qt::CaseInsensitive)
                    || output.contains(QStringLiteral("charset=\"UTF-8\"")));
            QVERIFY(output.contains(QStringLiteral("</html>"), Qt::CaseInsensitive));
        }
    }

    void folderReportExclusionsDoNotMakeCompletedScanUnknown()
    {
        Folder::Result result;
        result.scanMaskDeclaration = QStringLiteral("*.txt");
        result.excludedCount = 1;
        auto excluded = folderEntry(QStringLiteral("outside.bin"), Folder::Status::Unknown);
        excluded.excludedByMask = true;
        auto parent = folderEntry(QStringLiteral("sub"), Folder::Status::Same,
                                  Folder::Kind::Directory, Folder::Kind::Directory);
        parent.excludedByMask = true;
        parent.hasIncludedDescendants = true;
        result.entries = {excluded, parent,
                          folderEntry(QStringLiteral("sub/in-scope.txt"), Folder::Status::Same)};
        const auto model = R::fromFolder(result, {});
        QCOMPARE(model.rows.size(), 2);
        QCOMPARE(model.rows.first().path, QStringLiteral("sub"));
        QCOMPARE(model.rows.last().path, QStringLiteral("sub/in-scope.txt"));
        const auto stats = R::statistics(model, {});
        QVERIFY(stats.complete);
        QCOMPARE(stats.unknown, qint64(0));
        const auto html = R::render(model, {});
        QVERIFY(html.contains(QStringLiteral("扫描掩码：*.txt")));
        QVERIFY(html.contains(QStringLiteral("扫描排除项：1")));
        QVERIFY(!html.contains(QStringLiteral("结果不完整")));
        QVERIFY(!html.contains(QStringLiteral("outside.bin")));
    }

    void folderMappingRetainsStatesSourcesAndDirectoryKind()
    {
        Folder::Result result;
        result.leftRoot = QStringLiteral("/左根/中文");
        result.rightRoot = QStringLiteral("/右根/中文");
        result.entries = {
            folderEntry(QStringLiteral("same.txt"), Folder::Status::Same),
            folderEntry(QStringLiteral("changed.txt"), Folder::Status::Different),
            folderEntry(QStringLiteral("left.txt"), Folder::Status::LeftOnly, Folder::Kind::File, Folder::Kind::Missing),
            folderEntry(QStringLiteral("right.txt"), Folder::Status::RightOnly, Folder::Kind::Missing, Folder::Kind::File),
            folderEntry(QStringLiteral("conflict"), Folder::Status::TypeConflict, Folder::Kind::Directory, Folder::Kind::File),
            folderEntry(QStringLiteral("error.txt"), Folder::Status::Error),
            folderEntry(QStringLiteral("unknown.txt"), Folder::Status::Unknown),
            folderEntry(QStringLiteral("目录"), Folder::Status::Same, Folder::Kind::Directory, Folder::Kind::Directory)};
        result.entries[5].left.error = QStringLiteral("左侧无权读取");
        result.entries[5].explanation = QStringLiteral("文件不可访问");
        result.warnings = QStringList{QStringLiteral("扫描告警<&>")};
        Folder::Options compareOptions;
        compareOptions.recursive = false;
        compareOptions.compareContent = false;
        compareOptions.maximumDepth = 7;
        const R::Model model = R::fromFolder(result, compareOptions);
        QCOMPARE(model.kind, R::Kind::Folder);
        QCOMPARE(model.metadata.leftSource, result.leftRoot);
        QCOMPARE(model.metadata.rightSource, result.rightRoot);
        QVERIFY(!model.metadata.settings.isEmpty());
        QCOMPARE(model.rows.size(), 8);
        QCOMPARE(model.rows[0].state, R::State::Equal);
        QCOMPARE(model.rows[1].state, R::State::Changed);
        QCOMPARE(model.rows[2].state, R::State::LeftOnly);
        QCOMPARE(model.rows[3].state, R::State::RightOnly);
        QCOMPARE(model.rows[4].state, R::State::Conflict);
        QCOMPARE(model.rows[5].state, R::State::Error);
        QCOMPARE(model.rows[6].state, R::State::Unknown);
        QVERIFY(model.rows[4].directory);
        QVERIFY(model.rows[7].directory);
        QCOMPARE(model.rows[7].path, QStringLiteral("目录"));
        QVERIFY(model.rows[5].detail.contains(result.entries[5].explanation));
        QVERIFY(model.warnings.contains(result.warnings.first()));
        const R::Statistics stats = R::statistics(model);
        QCOMPARE(stats.total, qint64(8));
        QCOMPARE(stats.equal, qint64(2));
        QCOMPARE(stats.changed, qint64(1));
        QCOMPARE(stats.conflicts, qint64(1));
        QCOMPARE(stats.errors, qint64(1));
        QCOMPARE(stats.unknown, qint64(1));
        QCOMPARE(stats.directories, qint64(2));
        QCOMPARE(stats.exported, qint64(6));
        QVERIFY(!stats.complete);
        QVERIFY(stats.hasDifferences());
    }

    void folderReportPreservesDistinctRawBytePaths()
    {
        const QStringList paths{
            QStringLiteral("dir/a") + QChar(0xdcff) + QStringLiteral(".txt"),
            QStringLiteral("dir/a") + QChar(0xdcfe) + QStringLiteral(".txt"),
            QStringLiteral("dir/a\\xFF.txt"),
            QStringLiteral("dir/\U00020080.txt"),
            QStringLiteral("dir/ a.txt"),
            QStringLiteral("dir/·a.txt"),
        };
        const QStringList expected{
            QStringLiteral("dir/a\\xFF.txt"),
            QStringLiteral("dir/a\\xFE.txt"),
            QStringLiteral("dir/a\\\\xFF.txt"),
            QStringLiteral("dir/\U00020080.txt"),
            QStringLiteral("dir/·a.txt"),
            QStringLiteral("dir/\\u00B7a.txt"),
        };
        Folder::Result result;
        for (const QString &path : paths)
            result.entries.append(folderEntry(path, Folder::Status::Different));
        const R::Model model = R::fromFolder(result);
        QCOMPARE(model.rows.size(), paths.size());
        for (int i = 0; i < paths.size(); ++i)
            QCOMPARE(model.rows[i].path, paths.at(i));

        for (const auto format : {R::Format::PlainText, R::Format::Html}) {
            R::Options options;
            options.format = format;
            const QString output = R::render(model, options);
            QVERIFY(!output.isEmpty());
            for (const QString &path : expected) {
                const QString row = format == R::Format::Html
                    ? QStringLiteral("<td>") + path + QStringLiteral("</td>")
                    : QStringLiteral("] ") + path + QLatin1Char('\n');
                QCOMPARE(output.count(row), 1);
            }
            QVERIFY(!output.contains(QStringLiteral("dir/a?.txt")));
        }
    }

    void folderReportSearchDistinguishesOriginalAndDisplayedPaths()
    {
        const QStringList paths{
            QStringLiteral("dir/ a.txt"),
            QStringLiteral("dir/·a.txt"),
            QStringLiteral("dir/a") + QChar(0xdcff) + QStringLiteral(".txt"),
            QStringLiteral("dir/a\\xFF.txt"),
            QStringLiteral("dir/\U00020080.txt"),
            QStringLiteral("dir/A.txt"),
            QStringLiteral("dir/a.txt"),
            QStringLiteral("dir/\"><&.txt"),
        };
        const QStringList keys{
            QStringLiteral("006400690072002f00200061002e007400780074"),
            QStringLiteral("006400690072002f00b70061002e007400780074"),
            QStringLiteral("006400690072002f0061dcff002e007400780074"),
            QStringLiteral("006400690072002f0061005c007800460046002e007400780074"),
            QStringLiteral("006400690072002fd840dc80002e007400780074"),
            QStringLiteral("006400690072002f0041002e007400780074"),
            QStringLiteral("006400690072002f0061002e007400780074"),
            QStringLiteral("006400690072002f0022003e003c0026002e007400780074"),
        };
        Folder::Result result;
        for (const QString &path : paths)
            result.entries.append(folderEntry(path, Folder::Status::Different));
        const R::Model model = R::fromFolder(result);
        R::Options options;
        options.format = R::Format::Html;
        for (const R::Layout layout : {R::Layout::SideBySide, R::Layout::Interleaved, R::Layout::Summary}) {
            options.layout = layout;
            const QString html = R::render(model, options);
            QVERIFY(html.contains(QStringLiteral("id=\"search-mode\"")));
            QVERIFY(html.contains(QStringLiteral("value=\"original\"")));
            QVERIFY(html.contains(QStringLiteral("显示内容")));
            QVERIFY(html.contains(QStringLiteral("原始相对路径")));
            for (const QString &key : keys)
                QCOMPARE(html.count(QStringLiteral("data-path-key=\"") + key + QStringLiteral("\"")), 1);
            QVERIFY(!html.contains(QStringLiteral("dir/\"><&.txt")));
        }
        options.layout = R::Layout::Statistics;
        QVERIFY(!R::render(model, options).contains(QStringLiteral("id=\"search-mode\"")));
        options.layout = R::Layout::SideBySide;
        QVERIFY(!R::render(fixtureModel(), options).contains(QStringLiteral("id=\"search-mode\"")));
        options.format = R::Format::PlainText;
        QVERIFY(!R::render(model, options).contains(QStringLiteral("data-path-key=")));
    }

    void uncertainFolderDoesNotClaimNoDifferences_data()
    {
        QTest::addColumn<int>("condition");
        QTest::newRow("unknown-entry") << 0;
        QTest::newRow("error-entry") << 1;
        QTest::newRow("incomplete-scan") << 2;
        QTest::newRow("cancelled-scan") << 3;
        QTest::newRow("scan-error") << 4;
    }
    void uncertainFolderDoesNotClaimNoDifferences()
    {
        QFETCH(int, condition);
        Folder::Result result;
        if (condition < 2)
            result.entries.append(folderEntry(QStringLiteral("uncertain.txt"),
                condition == 0 ? Folder::Status::Unknown : Folder::Status::Error));
        if (condition == 2) result.complete = false;
        if (condition == 3) result.cancelled = true;
        if (condition == 4) result.error = QStringLiteral("Root cannot be read");
        const R::Model model = R::fromFolder(result);
        const R::Statistics stats = R::statistics(model);
        QVERIFY(!stats.complete);
        QVERIFY(!stats.hasDifferences()); // uncertainty is separate from a proved difference.
        R::Options options;
        options.format = R::Format::PlainText;
        options.layout = R::Layout::Summary;
        const QString text = R::render(model, options);
        QVERIFY(!text.contains(QStringLiteral("无差异")));
        QVERIFY(!text.contains(QStringLiteral("No differences"), Qt::CaseInsensitive));
        QVERIFY(text.contains(QStringLiteral("不完整"))
                || text.contains(QStringLiteral("incomplete"), Qt::CaseInsensitive)
                || text.contains(QStringLiteral("错误")));
    }

    void renderMatchesUtf8Files_data()
    {
        QTest::addColumn<bool>("bom");
        QTest::addColumn<int>("format");
        QTest::newRow("html-bom") << true << int(R::Format::Html);
        QTest::newRow("html-utf8") << false << int(R::Format::Html);
        QTest::newRow("text-bom") << true << int(R::Format::PlainText);
        QTest::newRow("text-utf8") << false << int(R::Format::PlainText);
    }
    void renderMatchesUtf8Files()
    {
        QFETCH(bool, bom);
        QFETCH(int, format);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const R::Model model = fixtureModel();
        R::Options options;
        options.utf8Bom = bom;
        options.format = R::Format(format);
        QString error;
        const QString rendered = R::render(model, options, &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QVERIFY(!rendered.startsWith(QChar(0xfeff)));
        const QString path = dir.filePath(QStringLiteral("中文😀报告.out"));
        QVERIFY2(R::writeFile(path, model, options, &error), qPrintable(error));
        const QByteArray expected = (bom ? QByteArray::fromHex("efbbbf") : QByteArray()) + rendered.toUtf8();
        QCOMPARE(readBytes(path), expected);
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot), QStringList{QFileInfo(path).fileName()});
    }

    void legalShortWritesAndDeviceFailures()
    {
        const R::Model model = fixtureModel();
        R::Options options;
        options.format = R::Format::PlainText;
        options.utf8Bom = false;
        QString error;
        ControlledDevice shortWriter(3);
        QVERIFY2(R::write(&shortWriter, model, options, &error), qPrintable(error));
        QCOMPARE(shortWriter.bytes, R::render(model, options).toUtf8());
        QVERIFY(shortWriter.calls > 10);
        for (bool zero : {false, true}) {
            ControlledDevice failing(13, 100, zero);
            error.clear();
            QVERIFY(!R::write(&failing, model, options, &error));
            QVERIFY(!error.isEmpty());
            QCOMPARE(failing.bytes.size(), 100);
            QVERIFY(failing.calls < 100);
        }
        QBuffer unopened;
        QVERIFY(!R::write(&unopened, model, options, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!R::write(nullptr, model, options, &error));
        QVERIFY(!error.isEmpty());
    }

    void fileFailurePreservesExistingDestination()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("existing.html"));
        const QByteArray original("original bytes must survive\n");
        putBytes(path, original);
        QString error;
        const R::Model model = fixtureModel();
        QVERIFY(!R::writeFile(path, model, {}, &error));
        QVERIFY(!error.isEmpty());
        QCOMPARE(readBytes(path), original);
        const QString invalid = dir.filePath(QStringLiteral("missing/report.html"));
        QVERIFY(!R::writeFile(invalid, model, {}, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!QFile::exists(invalid));
        QVERIFY(!R::writeFile(dir.path(), model, {}, &error, nullptr, {}, true));
        QVERIFY(!error.isEmpty());
        QCOMPARE(readBytes(path), original);
        QCOMPARE(QDir(dir.path()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
                 QStringList{QStringLiteral("existing.html")});
        QVERIFY2(R::writeFile(path, model, {}, &error, nullptr, {}, true), qPrintable(error));
        QVERIFY(readBytes(path) != original);
    }

    void bomOnlyDifferenceAffectsReportConclusion()
    {
        Text::Document utf8Bom, utf8Plain, utf16Bom;
        QVERIFY(Text::Document::decode(QByteArray::fromHex("efbbbf") + QByteArray("same\n"), &utf8Bom));
        QVERIFY(Text::Document::decode(QByteArray("same\n"), &utf8Plain));
        QVERIFY(Text::Document::decode(QByteArray::fromHex("fffe730061006d0065000a00"), &utf16Bom));
        QVERIFY(utf8Bom.hasBom()); QVERIFY(!utf8Plain.hasBom()); QVERIFY(utf16Bom.hasBom());
        for (const auto *left : {&utf8Bom, &utf16Bom, &utf8Plain}) {
            for (const auto policy : {Text::BomPolicy::TreatAsDifference, Text::BomPolicy::Ignore, Text::BomPolicy::Automatic}) {
                Text::CompareOptions opts; opts.bomPolicy = policy;
                const auto result = Text::compare(left->lines(), utf8Plain.lines(), opts);
                QVERIFY(result.differences.isEmpty());
                const auto model = R::fromText(*left, utf8Plain, result, opts);
                const auto stats = R::statistics(model);
                const bool differs = left != &utf8Plain && (policy == Text::BomPolicy::TreatAsDifference
                    || (left == &utf16Bom && policy == Text::BomPolicy::Automatic));
                QCOMPARE(stats.hasDifferences(), differs);
                QCOMPARE(stats.changed, qint64(0));
                QCOMPARE(stats.total, qint64(result.rows.size()));
                for (const auto fmt : {R::Format::PlainText, R::Format::Html}) {
                    R::Options out; out.format = fmt;
                    const auto rendered = R::render(model, out);
                    QVERIFY(rendered.contains(differs ? QStringLiteral("结论：有差异") : QStringLiteral("结论：无差异")));
                    QCOMPARE(rendered.contains(QStringLiteral("BOM 差异计为不同")), differs);
                    QCOMPARE(rendered.contains(QStringLiteral("BOM 差异已忽略")), left != &utf8Plain && !differs);
                }
            }
        }
    }

    void destinationCreatedDuringGenerationIsNotOverwritten()
    {
        QTemporaryDir dir; QVERIFY(dir.isValid());
        const auto path = dir.filePath(QStringLiteral("new-report.html"));
        const QByteArray competing("created while report streams");
        bool created = false;
        QString error;
        const auto progress = [&](qint64, qint64) {
            if (!created) { putBytes(path, competing); created = true; }
        };
        QVERIFY(!R::writeFile(path, fixtureModel(), {}, &error, nullptr, progress));
        QVERIFY(created); QVERIFY(!error.isEmpty());
        QCOMPARE(readBytes(path), competing);
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot),
                 QStringList{QStringLiteral("new-report.html")});
    }

    void confirmedOverwriteDoesNotDiscardLaterDestinationChanges_data()
    {
        QTest::addColumn<int>("change");
        QTest::newRow("new-file-after-confirmation") << 0;
        QTest::newRow("changed-existing-file") << 1;
        QTest::newRow("same-size-restored-mtime") << 2;
        QTest::newRow("existing-file-deleted") << 3;
        QTest::newRow("existing-file-replaced") << 4;
        QTest::newRow("same-bytes-replacement") << 5;
    }
    void confirmedOverwriteDoesNotDiscardLaterDestinationChanges()
    {
        QFETCH(int, change);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath(QStringLiteral("report.html"));
        const auto backup = dir.filePath(QStringLiteral("moved-original.html"));
        const auto source = dir.filePath(QStringLiteral("original.txt"));
        const QByteArray initial("first report"), competing("other report");
        const QByteArray sourceBytes("never overwrite a comparison source\r\n");
        putBytes(source, sourceBytes);
        auto model = fixtureModel();
        model.metadata.leftSource = source;
        if (change != 0) putBytes(path, initial);
        const auto initialMtime = QFileInfo(path).lastModified();
        bool acted = false;
        bool mutationSucceeded = false;
        const R::Progress progress = [&](qint64, qint64) {
            if (acted) return;
            acted = true;
            if (change == 3) {
                mutationSucceeded = QFile::remove(path);
            } else {
                if (change >= 4 && !QFile::rename(path, backup)) return;
                putBytes(path, change == 5 ? initial : competing);
                mutationSucceeded = true;
                if (change == 2 || change == 5) {
                    QFile file(path);
                    mutationSucceeded = file.open(QIODevice::ReadWrite)
                        && file.setFileTime(initialMtime, QFileDevice::FileModificationTime);
                    file.close();
                }
            }
        };
        QString error;
        const bool written = R::writeFile(path, model, {}, &error, nullptr, progress, true);
        QVERIFY(acted);
        QVERIFY(mutationSucceeded);
        if (change == 3) {
            QVERIFY2(!QFileInfo::exists(path), "Export recreated an externally deleted file.");
        } else {
            QCOMPARE(readBytes(path), change == 5 ? initial : competing);
        }
        QVERIFY(!written);
        QVERIFY(!error.isEmpty());
        QCOMPARE(readBytes(source), sourceBytes);
        if (change >= 4) QCOMPARE(readBytes(backup), initial);
        QStringList expected{QStringLiteral("original.txt")};
        if (change != 3) expected << QStringLiteral("report.html");
        if (change >= 4) expected << QStringLiteral("moved-original.html");
        expected.sort();
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot), expected);
    }

    void destinationBecomesSymlinkDuringGeneration()
    {
#ifdef Q_OS_WIN
        QSKIP("QFile::link creates a shortcut on Windows");
#else
        QTemporaryDir dir; QVERIFY(dir.isValid());
        const auto path = dir.filePath(QStringLiteral("report.html"));
        const auto target = dir.filePath(QStringLiteral("preserve.txt"));
        const QByteArray original("preserve target");
        putBytes(target, original);
        bool attempted = false, linked = false;
        QString error;
        const auto progress = [&](qint64, qint64) {
            if (!attempted) { attempted = true; linked = QFile::link(target, path); }
        };
        const bool written = R::writeFile(path, fixtureModel(), {}, &error, nullptr, progress, true);
        QVERIFY(attempted);
        if (!linked) QSKIP("Filesystem does not support symbolic links");
        QVERIFY(!written); QVERIFY(!error.isEmpty());
        QVERIFY(QFileInfo(path).isSymLink());
        QCOMPARE(readBytes(target), original);
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot),
                 QStringList({QStringLiteral("preserve.txt"), QStringLiteral("report.html")}));
#endif
    }

    void cancelledFileLeavesNoPartialOutput_data()
    {
        QTest::addColumn<bool>("existing");
        QTest::addColumn<bool>("alreadyCancelled");
        QTest::newRow("new-pre-cancelled") << false << true;
        QTest::newRow("existing-pre-cancelled") << true << true;
        QTest::newRow("new-during-write") << false << false;
        QTest::newRow("existing-during-write") << true << false;
    }
    void cancelledFileLeavesNoPartialOutput()
    {
        QFETCH(bool, existing);
        QFETCH(bool, alreadyCancelled);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("report.html"));
        const QByteArray original("keep this report exactly\0unchanged", 33);
        if (existing) putBytes(path, original);
        const R::Model model = manyRows(1200);
        std::atomic_bool cancelled(alreadyCancelled);
        qint64 highestProgress = -1;
        int callbacks = 0;
        const R::Progress progress = [&](qint64 processed, qint64 total) {
            ++callbacks;
            QVERIFY(processed >= highestProgress);
            QVERIFY(processed <= total);
            QCOMPARE(total, qint64(model.rows.size()));
            highestProgress = processed;
            if (processed > 0) cancelled = true;
        };
        QString error;
        QVERIFY(!R::writeFile(path, model, {}, &error, &cancelled, progress, existing));
        QVERIFY(!error.isEmpty());
        if (!alreadyCancelled) {
            QVERIFY(callbacks > 0);
            QVERIFY(highestProgress > 0);
            QVERIFY(highestProgress < model.rows.size());
        }
        if (existing) QCOMPARE(readBytes(path), original);
        else QVERIFY(!QFile::exists(path));
        QCOMPARE(QDir(dir.path()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
                 existing ? QStringList{QStringLiteral("report.html")} : QStringList{});
    }

    void interleavedEqualAndIgnoredAreNotShownAsAdditionsOrDeletions()
    {
        R::Options options;
        options.format = R::Format::PlainText;
        options.layout = R::Layout::Interleaved;
        options.includeEqual = options.includeIgnored = true;
        const QString output = R::render(fixtureModel(), options);
        QVERIFY(output.contains(QStringLiteral("\n  中文标题 😀\n")));
        QVERIFY(!output.contains(QStringLiteral("\n- 中文标题 😀")));
        QVERIFY(!output.contains(QStringLiteral("\n+ 中文标题 😀")));
        QCOMPARE(output.count(QStringLiteral("中文标题 😀")), 1);
        QVERIFY(output.contains(QStringLiteral("\n≈   Mixed CASE  \n")));
        QVERIFY(output.contains(QStringLiteral("\n≈ mixed   case\n")));
        QVERIFY(output.contains(QStringLiteral("\n- 末行旧\n+ 末行新\n")));
        QVERIFY(output.contains(QStringLiteral("\n- 仅左内容<&>\n")));
        QVERIFY(output.contains(QStringLiteral("\n+ 仅右内容<&>\n")));
        QVERIFY(!output.contains(QStringLiteral("\n+ \n")));
        QVERIFY(!output.contains(QStringLiteral("\n- \n")));
    }

    void folderMissingSideWithErrorIsNotReportedAsNonexistent()
    {
        Folder::Result result;
        auto entry = folderEntry(QStringLiteral("private.txt"), Folder::Status::Error,
                                 Folder::Kind::Missing, Folder::Kind::File);
        entry.left.error = QStringLiteral("无权读取 private.txt");
        result.entries.append(entry);
        const R::Model model = R::fromFolder(result);
        QCOMPARE(model.rows.size(), 1);
        QVERIFY(model.rows.first().left.contains(entry.left.error));
        QVERIFY(!model.rows.first().left.contains(QStringLiteral("不存在")));
        QVERIFY(!R::statistics(model).complete);
    }

    // DIR-008 第 4 条：首个差异的偏移量必须能被报表读者看到，而不只活在内存模型里。
    void folderReportShowsFirstDifferenceOffset()
    {
        Folder::Result result;
        result.leftRoot = QStringLiteral("/left");
        result.rightRoot = QStringLiteral("/right");
        auto entry = folderEntry(QStringLiteral("bin.dat"), Folder::Status::Different);
        entry.explanation = QStringLiteral("字节内容不同。");
        entry.firstDifference = 4097;
        result.entries.append(entry);

        const R::Model model = R::fromFolder(result);
        QCOMPARE(model.rows.size(), 1);
        QVERIFY(model.rows.first().detail.contains(QStringLiteral("4097")));
        // 导出后仍然在：只写进内存模型的偏移量对读者没有意义。
        R::Options options;
        options.format = R::Format::PlainText;
        QVERIFY(R::render(model, options).contains(QStringLiteral("4097")));

        // 没有结论的条目不许凭空长出一个偏移量。既不能漏 0，也不能把 -1 印出来。
        entry.firstDifference = -1;
        result.entries = {entry};
        const R::Model withoutOffset = R::fromFolder(result);
        QCOMPARE(withoutOffset.rows.first().detail, entry.explanation);
    }

    void invalidOptionsDoNotReplaceExistingFile()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("existing.txt"));
        const QByteArray original("report from yesterday\n");
        putBytes(path, original);
        R::Options options;
        options.rowsPerGroup = 0;
        QString error;
        QVERIFY(!R::writeFile(path, fixtureModel(), options, &error, nullptr, {}, true));
        QVERIFY(!error.isEmpty());
        QCOMPARE(readBytes(path), original);
        QCOMPARE(QDir(dir.path()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
                 QStringList{QStringLiteral("existing.txt")});
    }

    void cannotExportOverComparisonSource()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("source.txt"));
        const QByteArray sourceBytes = readBytes(QFINDTESTDATA("fixtures/text-left.txt"));
        putBytes(path, sourceBytes);
        Text::Document left, right;
        QString error;
        QVERIFY2(Text::Document::load(path, &left, &error), qPrintable(error));
        QVERIFY(Text::Document::decode(QByteArray("changed\n"), &right));
        const auto model = R::fromText(left, right, Text::compare(left.lines(), right.lines()));
        QCOMPARE(model.metadata.leftSource, path);
        QVERIFY(!R::writeFile(path, model, {}, &error, nullptr, {}, true));
        QVERIFY(!error.isEmpty());
        QCOMPARE(readBytes(path), sourceBytes);
    }

    void cannotExportOverComparisonSourceHardLink_data()
    {
        QTest::addColumn<bool>("leftSource");
        QTest::newRow("left-source-alias") << true;
        QTest::newRow("right-source-alias") << false;
    }

    void cannotExportOverComparisonSourceHardLink()
    {
        QFETCH(bool, leftSource);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString leftPath = dir.filePath(QStringLiteral("left.txt"));
        const QString rightPath = dir.filePath(QStringLiteral("right.txt"));
        const QString target = dir.filePath(QStringLiteral("report.html"));
        const QByteArray leftBytes("left\r\n"), rightBytes("right\n");
        putBytes(leftPath, leftBytes);
        putBytes(rightPath, rightBytes);
        const QString sourcePath = leftSource ? leftPath : rightPath;
#ifdef Q_OS_WIN
        const auto nativeLink = QDir::toNativeSeparators(target);
        const auto nativeSource = QDir::toNativeSeparators(sourcePath);
        if (!CreateHardLinkW(reinterpret_cast<LPCWSTR>(nativeLink.utf16()),
                            reinterpret_cast<LPCWSTR>(nativeSource.utf16()), nullptr))
            QSKIP("Filesystem does not support hard links");
#else
        if (::link(QFile::encodeName(sourcePath).constData(), QFile::encodeName(target).constData()) != 0)
            QSKIP("Filesystem does not support hard links");
#endif
        QString error;
        Text::Document left, right;
        QVERIFY2(Text::Document::load(leftPath, &left, &error), qPrintable(error));
        QVERIFY2(Text::Document::load(rightPath, &right, &error), qPrintable(error));
        const auto model = R::fromText(left, right, Text::compare(left.lines(), right.lines()));
        const bool written = R::writeFile(target, model, {}, &error, nullptr, {}, true);
        QCOMPARE(readBytes(target), leftSource ? leftBytes : rightBytes);
        QVERIFY(!written);
        QVERIFY(!error.isEmpty());
        QCOMPARE(readBytes(leftPath), leftBytes);
        QCOMPARE(readBytes(rightPath), rightBytes);
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot),
                 QStringList({QStringLiteral("left.txt"), QStringLiteral("report.html"), QStringLiteral("right.txt")}));
    }

    void htmlGroupsAndLineNumberOption()
    {
        R::Options options;
        options.rowsPerGroup = 2;
        const R::Model model = fixtureModel();
        const QString html = R::render(model, options);
        // 分组数是 `ceil(导出行数 / rowsPerGroup)`：TXT-005 之后导出行 4 → 5
        // （`<script>`/`<img>` 那对不再并成一行修改，见上一条用例的说明），
        // 于是 2 行为一组时由 2 组变成 3 组。只有**第一组**默认展开。
        QCOMPARE(html.count(QRegularExpression(QStringLiteral("<details(?: open)?>"))), 3);
        QCOMPARE(html.count(QStringLiteral("<details open>")), 1);
        QVERIFY(decodedHtmlText(html).contains(QStringLiteral("左 9 / 右 9")));
        options.showLineNumbers = false;
        QVERIFY(!decodedHtmlText(R::render(model, options)).contains(QStringLiteral("左 9 / 右 9")));
    }

    void createReviewArtifacts()
    {
        const QString directory = QString::fromLocal8Bit(QT_TESTCASE_BUILDDIR) + QStringLiteral("/artifacts");
        QVERIFY(QDir().mkpath(directory));
        const R::Model model = fixtureModel();
        R::Options options;
        options.includeEqual = options.includeIgnored = true;
        options.rowsPerGroup = 4;
        QString error;
        QVERIFY2(R::writeFile(directory + QStringLiteral("/text-report.html"), model, options,
                              &error, nullptr, {}, true), qPrintable(error));
        options.format = R::Format::PlainText;
        options.layout = R::Layout::Interleaved;
        QVERIFY2(R::writeFile(directory + QStringLiteral("/text-report.txt"), model, options,
                              &error, nullptr, {}, true), qPrintable(error));
    }

    void reportStreamsRowsAndCompletesProgress()
    {
        const R::Model model = manyRows(5000);
        R::Options options;
        options.format = R::Format::PlainText;
        options.utf8Bom = false;
        ControlledDevice device(65536);
        qint64 previous = -1;
        int callbacks = 0;
        const R::Progress progress = [&](qint64 processed, qint64 total) {
            ++callbacks;
            QVERIFY(processed >= previous);
            QVERIFY(processed <= total);
            QCOMPARE(total, qint64(model.rows.size()));
            previous = processed;
        };
        QString error;
        QVERIFY2(R::write(&device, model, options, &error, nullptr, progress), qPrintable(error));
        QCOMPARE(previous, qint64(model.rows.size()));
        QVERIFY(callbacks > 1);
        QVERIFY(device.bytes.size() > 100000);
        // A renderer that buffers the entire report before one write breaks this.
        QVERIFY2(device.largestRequest < device.bytes.size() / 4,
                 qPrintable(QStringLiteral("One write requested %1 of %2 bytes")
                            .arg(device.largestRequest).arg(device.bytes.size())));
        QCOMPARE(device.bytes, R::render(model, options).toUtf8());
    }
};

QTEST_GUILESS_MAIN(ReportTests)
#include "tst_report.moc"
