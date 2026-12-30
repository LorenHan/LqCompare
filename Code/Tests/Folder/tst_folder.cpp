#include "../Support/patchtestsymlink.h"

#include <QtTest>

#include "entrystatus.h"
#include "foldercompare.h"
#include "foldercomparesession.h"
#include "foldercompareview.h"
#include "sessiondocument.h"

#include <QAction>
#include <QAbstractItemModel>
#include <QBrush>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QHeaderView>
#include <QIcon>
#include <QImage>
#include <QItemSelectionModel>
#include <QLineEdit>
#include <QLabel>
#include <QMap>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSet>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalSpy>
#include <QSpinBox>
#include <QStyleOptionButton>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QTreeView>

#include <algorithm>
#include <limits>

using namespace LqCompare;

namespace {

bool writeFile(const QString &path, const QByteArray &bytes)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return false;
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

const Folder::Entry *findEntry(const Folder::Result &result, const QString &path)
{
    for (const auto &entry : result.entries) {
        if (entry.relativePath == path)
            return &entry;
    }
    return nullptr;
}

// 一张图标里不透明像素的平均明度（DIR-012）。
//
// 用它而不是「某个坐标的像素值」：描边图标的边缘全是抗锯齿的半透明像素，
// 钉单个坐标会在图标稍微改动时莫名其妙地红，而它想验证的其实是
// 「整张图被染成了什么颜色」。着色走 `CompositionMode_SourceIn`，
// 因此每个非透明像素的 RGB 都恰好等于该状态在本方案里的颜色，
// 平均值也就等于那个颜色的明度——两边都算不出东西（全透明，也就是
// 「图标根本没加载出来」）时返回 -1，由调用方断言掉。
double meanOpaqueLightness(const QIcon &icon)
{
    const QImage image = icon.pixmap(16, 16).toImage().convertToFormat(QImage::Format_ARGB32);
    qint64 sum = 0;
    int count = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const QColor pixel = image.pixelColor(x, y);
            if (pixel.alpha() < 8)
                continue;
            sum += pixel.lightness();
            ++count;
        }
    }
    return count == 0 ? -1.0 : double(sum) / count;
}

struct Pair
{
    QTemporaryDir temp;
    QString left = temp.path() + QStringLiteral("/left");
    QString right = temp.path() + QStringLiteral("/right");
    Pair() { QDir().mkpath(left); QDir().mkpath(right); }
};

// 注入条件和原生枚举结果必须使用同一套路径键：Qt 夹具使用正斜杠，Windows
// 枚举器返回反斜杠。只在 Windows 语义下转换，POSIX 的反斜杠仍是合法文件名。
// separator 可显式传入，让非 Windows 主机也能验证注入器的双向键转换。
QString fixturePathKey(QString path, QChar separator = QDir::separator())
{
    if (separator == QLatin1Char('\\'))
        path.replace(QLatin1Char('\\'), QLatin1Char('/'));
    return path;
}

template<typename Value>
class FixturePathMap
{
public:
    explicit FixturePathMap(QChar separator = QDir::separator()) : m_separator(separator) {}

    void insert(const QString &path, const Value &value)
    { m_values.insert(fixturePathKey(path, m_separator), value); }
    bool contains(const QString &path) const
    { return m_values.contains(fixturePathKey(path, m_separator)); }
    Value value(const QString &path, const Value &fallback = Value()) const
    { return m_values.value(fixturePathKey(path, m_separator), fallback); }

private:
    const QChar m_separator;
    QHash<QString, Value> m_values;
};

// 内容仍读真实文件，只注入元数据和枚举错误。
class FaultFileSystem : public Files::FileSystem
{
public:
    std::unique_ptr<Files::FileSystem> native{Files::createNativeFileSystem()};
    QString unreadableDirectory;
    QString unreadableFile;
    QString changingFile;
    FixturePathMap<QString> aliases;
    // DIR-008 第 1 条要造一个「申报尺寸相同、实际读起来更短」的右侧：
    // physicalPaths 把逻辑路径指向另一个**真的**文件，frozenInfo 让申报的元数据
    // 在整场比较里保持第一次读到的样子（否则「大小相等」这条前置当场就不成立，
    // 循环压根进不去，那个 break 也就无从观察）。
    FixturePathMap<QString> physicalPaths;
    FixturePathMap<Files::FileInfo> frozenInfo;
    mutable int fileStats = 0;
    Qt::CaseSensitivity caseSensitivity() const override { return native->caseSensitivity(); }
    QChar separator() const override { return native->separator(); }
    QString pathNormalize(const QString &p, Files::ErrorCode *e) const override { return native->pathNormalize(p, e); }
    bool isAbsolutePath(const QString &p) const override { return native->isAbsolutePath(p); }
    QString toNativePath(const QString &p) const override
    {
        return native->toNativePath(physicalPaths.value(p, p));
    }
    Files::FileInfo stat(const QString &p, Files::ErrorCode *e) const override
    {
        if (frozenInfo.contains(p))
            return frozenInfo.value(p);
        if (fixturePathKey(p) == fixturePathKey(unreadableFile)) {
            if (e) *e = Files::FileSystemError::PermissionDenied;
            return {};
        }
        if (fixturePathKey(p) == fixturePathKey(changingFile) && ++fileStats == 2)
            writeFile(p, QByteArray("changed while comparing"));
        auto info = native->stat(p, e);
        if (aliases.contains(p)) info.name = aliases.value(p);
        return info;
    }
    QString linkTarget(const QString &p, Files::ErrorCode *e) const override { return native->linkTarget(p, e); }
    bool exists(const QString &p, Files::ErrorCode *e) const override { return native->exists(p, e); }
    QVector<Files::FileInfo> enumerateDirectory(const QString &p, Files::ErrorCode *e) const override
    {
        if (fixturePathKey(p) == fixturePathKey(unreadableDirectory)) {
            if (e) *e = Files::FileSystemError::PermissionDenied;
            return {};
        }
        auto entries = native->enumerateDirectory(p, e);
        for (auto &entry : entries) {
            if (aliases.contains(entry.path)) entry.name = aliases.value(entry.path);
        }
        return entries;
    }
    bool setTimes(const QString &p, const Files::FileTime &m, const Files::FileTime &a,
                  Files::ErrorCode *e) const override { return native->setTimes(p, m, a, e); }
    bool setAttributes(const QString &p, Files::FileAttributes a, Files::ErrorCode *e) const override
    { return native->setAttributes(p, a, e); }
    QString platformName() const override { return native->platformName(); }
};

QString statusReasonBody(const QString &displayPath, const QString &reason)
{
    return QStringLiteral("相对路径：%1\n\n%2").arg(displayPath, reason);
}

QModelIndex indexNamed(QAbstractItemModel *model, const QString &name, const QModelIndex &parent = {})
{
    for (int row = 0; row < model->rowCount(parent); ++row) {
        const QModelIndex index = model->index(row, 0, parent);
        if (index.data().toString() == name)
            return index;
        const auto child = indexNamed(model, name, index);
        if (child.isValid())
            return child;
    }
    return {};
}

QVariantMap savedSettings(SessionSettings *settings)
{
    QVariantMap result;
    for (const QString &key : settings->keys())
        result.insert(key, settings->value(key));
    return result;
}

bool sameOptions(const Folder::Options &a, const Folder::Options &b)
{
    return a.recursive == b.recursive && a.compareContent == b.compareContent
        && a.maximumDepth == b.maximumDepth && a.scanMaskDeclaration == b.scanMaskDeclaration
        && a.nameCaseSensitivity == b.nameCaseSensitivity
        && a.compareFirstBytes == b.compareFirstBytes
        && a.compareTimestamps == b.compareTimestamps && a.timeToleranceMs == b.timeToleranceMs;
}

} // namespace

class FolderTests : public QObject
{
    Q_OBJECT
private slots:
    void faultFixturePathKeysFollowTargetSeparators_data()
    {
        QTest::addColumn<QString>("configured");
        QTest::addColumn<QString>("queried");
        QTest::addColumn<QChar>("separator");
        QTest::addColumn<bool>("matches");
        const QString qtPath = QStringLiteral("C:/scan/文件.txt");
        const QString winPath = QStringLiteral("C:\\scan\\文件.txt");
        QTest::newRow("windows-qt-to-native") << qtPath << winPath << QChar('\\') << true;
        QTest::newRow("windows-native-to-qt") << winPath << qtPath << QChar('\\') << true;
        QTest::newRow("windows-different-file")
            << qtPath << QStringLiteral("C:/scan/另一文件.txt") << QChar('\\') << false;
        QTest::newRow("posix-literal-backslash")
            << QStringLiteral("/scan/a\\b") << QStringLiteral("/scan/a\\b") << QChar('/') << true;
        QTest::newRow("posix-backslash-is-not-directory")
            << QStringLiteral("/scan/a\\b") << QStringLiteral("/scan/a/b") << QChar('/') << false;
        QTest::newRow("posix-directory-is-not-backslash")
            << QStringLiteral("/scan/a/b") << QStringLiteral("/scan/a\\b") << QChar('/') << false;
    }

    void faultFixturePathKeysFollowTargetSeparators()
    {
        QFETCH(QString, configured);
        QFETCH(QString, queried);
        QFETCH(QChar, separator);
        QFETCH(bool, matches);
        // 标量条件和三个映射共用规则，插入端与查询端都要规范化。
        QCOMPARE(fixturePathKey(configured, separator) == fixturePathKey(queried, separator), matches);
        FixturePathMap<QString> paths(separator);
        paths.insert(configured, QStringLiteral("injected"));
        QCOMPARE(paths.contains(queried), matches);
        QCOMPARE(paths.value(queried, QStringLiteral("untouched")),
                 matches ? QStringLiteral("injected") : QStringLiteral("untouched"));
        if (separator == QDir::separator()) {
            QCOMPARE(fixturePathKey(configured) == fixturePathKey(queried), matches);
            FixturePathMap<QString> nativePaths;
            nativePaths.insert(configured, QStringLiteral("injected"));
            QCOMPARE(nativePaths.contains(queried), matches);
        }
    }

    void recursivePairsAndStates()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/sub/same.txt", "same\n"));
        QVERIFY(writeFile(pair.right + "/sub/same.txt", "same\n"));
        QVERIFY(writeFile(pair.left + "/sub/different.txt", "ABC"));
        QVERIFY(writeFile(pair.right + "/sub/different.txt", "ABD"));
        QVERIFY(writeFile(pair.left + "/left.txt", "left"));
        QVERIFY(writeFile(pair.right + "/right.txt", "right"));
        QVERIFY(writeFile(pair.left + "/conflict", "file"));
        QVERIFY(QDir().mkpath(pair.right + "/conflict"));
        const auto result = Folder::compare(pair.left, pair.right);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QVERIFY(result.complete);
        QCOMPARE(result.entries.size(), 6);
        QCOMPARE(findEntry(result, "sub/same.txt")->status, Folder::Status::Same);
        QCOMPARE(findEntry(result, "sub/different.txt")->status, Folder::Status::Different);
        QCOMPARE(findEntry(result, "sub/different.txt")->firstDifference, qint64(2));
        QCOMPARE(findEntry(result, "sub")->status, Folder::Status::Different);
        QCOMPARE(findEntry(result, "left.txt")->status, Folder::Status::LeftOnly);
        QCOMPARE(findEntry(result, "right.txt")->status, Folder::Status::RightOnly);
        QCOMPARE(findEntry(result, "conflict")->status, Folder::Status::TypeConflict);
        QVERIFY(!findEntry(result, "conflict")->canCompareAsText());
        QVERIFY(findEntry(result, "left.txt")->canCompareAsText());
    }

    void exactBytesAcrossChunkBoundary()
    {
        Pair pair;
        QByteArray a(600000, 'a');
        QByteArray b = a;
        b[500000] = 'b';
        QVERIFY(writeFile(pair.left + "/large.bin", a));
        QVERIFY(writeFile(pair.right + "/large.bin", b));
        auto result = Folder::compare(pair.left, pair.right);
        QCOMPARE(result.entries.first().firstDifference, qint64(500000));
        QVERIFY(writeFile(pair.right + "/large.bin", a));
        result = Folder::compare(pair.left, pair.right);
        QCOMPARE(result.entries.first().status, Folder::Status::Same);
    }

    // DIR-008 第 2 条：开关本身。默认必须关闭（否则既有行为被悄悄改掉），
    // 打开后差异落在限外时既不能说「不同」（没读到）也不能说「相同」（没读完）。
    void partialByteLimitMarksIncompleteWithoutClaimingEquality()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/tail.bin", "ABCD-one"));
        QVERIFY(writeFile(pair.right + "/tail.bin", "ABCD-two"));

        // 默认关闭：差异必须被发现，结论完整。
        const auto full = Folder::compare(pair.left, pair.right);
        QCOMPARE(full.entries.first().status, Folder::Status::Different);
        QCOMPARE(full.entries.first().firstDifference, qint64(5));
        QVERIFY(!full.entries.first().partialComparison());
        QVERIFY(full.complete);

        // 限 = 4：差异（偏移 5）落在限外。
        Folder::Options options;
        options.compareFirstBytes = 4;
        const auto limited = Folder::compare(pair.left, pair.right, options);
        const auto &entry = limited.entries.first();
        QCOMPARE(entry.status, Folder::Status::Unknown);
        QVERIFY(entry.partialComparison());
        QCOMPARE(entry.firstDifference, qint64(-1)); // 没有结论，就不该有「首个差异」。
        // 文案「部分比较」出自 DIR-008 的验收用语，不是实现细节，因此可以断言它；
        // 但真正的判据是上面那个 partialComparison 标志——文字可以改，含义不能。
        QVERIFY(entry.explanation.contains(QStringLiteral("部分比较")));
        // 「不完整比对」必须体现在结果完整性上，而不只是某一行的说明文字里；
        // 否则报表会说「无差异（完整）」。
        QVERIFY(!limited.complete);
    }

    // DIR-008 第 1、2 条：限内发现差异时，结论**已经**被证明，不该再降级成不确定。
    // 这条同时钉住边界：差异在偏移 2 时，限 3 算「已证明」，限 2 算「没读到」。
    void partialByteLimitStillProvesDifferencesWithinTheLimit()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/edge.bin", "abX"));
        QVERIFY(writeFile(pair.right + "/edge.bin", "abY"));

        Folder::Options inside;
        inside.compareFirstBytes = 3;
        auto result = Folder::compare(pair.left, pair.right, inside);
        QCOMPARE(result.entries.first().status, Folder::Status::Different);
        QCOMPARE(result.entries.first().firstDifference, qint64(2));
        QVERIFY(!result.entries.first().partialComparison());
        QVERIFY(result.complete); // 差异已证明，结果并不「不完整」。

        // 差异正好落在限外一个字节：一个字节都不许多读。
        Folder::Options outside;
        outside.compareFirstBytes = 2;
        result = Folder::compare(pair.left, pair.right, outside);
        QCOMPARE(result.entries.first().status, Folder::Status::Unknown);
        QVERIFY(result.entries.first().partialComparison());
        QVERIFY(!result.complete);
    }

    // DIR-008 第 2、3 条：预算与分块必须夹逼，且分块大小有上界。
    void partialByteLimitIsExactAcrossBlockBoundaries()
    {
        const qint64 block = Folder::kMaximumCompareBlockSize;
        QVERIFY(block > 0);
        // 上界存在的意义：块大小一旦被放大到「一次读完」，大文件比较就会重新吃掉内存。
        // 1 MiB 是给调整留的余量，不是要卡死当前取值。
        QVERIFY(block <= 1024 * 1024);

        Pair pair;
        // 横跨两个块，差异正好落在「第一个块之后 1 字节」。
        const QByteArray a(static_cast<int>(2 * block), 'a');
        QByteArray b = a;
        b[static_cast<int>(block + 1)] = 'b';
        QVERIFY(writeFile(pair.left + "/span.bin", a));
        QVERIFY(writeFile(pair.right + "/span.bin", b));

        auto result = Folder::compare(pair.left, pair.right);
        QCOMPARE(result.entries.first().firstDifference, block + 1);

        // 限 = 块 + 1：第二块只允许读 1 字节，偏移 block+1 处的差异读不到。
        Folder::Options options;
        options.compareFirstBytes = block + 1;
        result = Folder::compare(pair.left, pair.right, options);
        QCOMPARE(result.entries.first().status, Folder::Status::Unknown);
        QVERIFY(result.entries.first().partialComparison());
        QCOMPARE(result.entries.first().firstDifference, qint64(-1));

        // 限 = 块 + 2：差异进入射程，必须被发现。
        // 这条是上一句的对照：它证明「没发现差异」是预算算对了，而不是第二块压根没比较——
        // 少了它，一个「第二块永不比较」的实现也能让上下两条一起通过。
        options.compareFirstBytes = block + 2;
        result = Folder::compare(pair.left, pair.right, options);
        QCOMPARE(result.entries.first().status, Folder::Status::Different);
        QCOMPARE(result.entries.first().firstDifference, block + 1);
    }

    // DIR-008 第 2 × 第 5 条的交叉：文件在**部分比较**期间被改动时，
    // 「只比较了前 N 字节」这个说法本身也不再成立，必须跟着一起收回。
    void fileChangeDuringComparisonDropsThePartialClaim()
    {
        // 一、限内全同、随后文件变了：不能再声称「比较了前 2 字节」。
        {
            Pair pair;
            QVERIFY(writeFile(pair.left + "/file", "abXY"));
            QVERIFY(writeFile(pair.right + "/file", "abXY"));
            FaultFileSystem fs;
            fs.changingFile = pair.left + "/file";
            Folder::Options options;
            options.compareFirstBytes = 2;
            const auto result = Folder::compare(pair.left, pair.right, options, nullptr, {}, &fs);
            const auto &entry = result.entries.first();
            QCOMPARE(entry.status, Folder::Status::Error);
            QVERIFY(entry.explanation.contains(QStringLiteral("变化")));
            QVERIFY2(!entry.partialComparison(), "读失败时连「比较了前 N 字节」都不成立");
            QCOMPARE(entry.firstDifference, qint64(-1));
            QVERIFY(!result.complete);
        }
        // 二、差异**已经**被找到、随后文件又变了：报表不能既说「读取失败」
        //     又给出一个首个差异偏移量——那个偏移量是对旧内容的结论。
        {
            Pair pair;
            QVERIFY(writeFile(pair.left + "/file", "abXY"));
            QVERIFY(writeFile(pair.right + "/file", "abZZ"));
            FaultFileSystem fs;
            fs.changingFile = pair.left + "/file";
            const auto result = Folder::compare(pair.left, pair.right, {}, nullptr, {}, &fs);
            const auto &entry = result.entries.first();
            QCOMPARE(entry.status, Folder::Status::Error);
            QCOMPARE(entry.firstDifference, qint64(-1));
            QVERIFY(!entry.partialComparison());
        }
    }

    // DIR-008 第 2 条「默认关闭」+ 选项落库：值必须被校验而不是被静默改写。
    void partialByteLimitSettingsAreValidatedNotTruncated()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/same.bin", "abcd"));
        QVERIFY(writeFile(pair.right + "/same.bin", "abcd"));
        FolderCompareSession session(pair.left, pair.right);
        std::unique_ptr<QWidget> widget(session.createWidget());
        Folder::Options accepted;
        accepted.compareFirstBytes = 4096;
        QVERIFY(session.setComparisonOptions(accepted));
        QCOMPARE(session.sessionSettings()->value(QStringLiteral("folder.compareFirstBytes")).toLongLong(),
                 qint64(4096));
        // 视图没有这个控件，但必须原样带回：否则任何一次「读视图选项 → 写回会话」
        // 都会把用户设好的预算静默重置成 0（关闭）。
        QCOMPARE(session.view()->options().compareFirstBytes, qint64(4096));

        QSignalSpy finished(&session, &FolderCompareSession::scanFinished);
        QString error;
        // 0.5 截断后恰好等于 0，而 0 就是「关闭」——静默接受等于悄悄改掉用户的设置。
        QVERIFY(session.sessionSettings()->setValue(QStringLiteral("folder.compareFirstBytes"), 0.5));
        QVERIFY(!session.open(&error));
        QVERIFY(error.contains(QStringLiteral("folder.compareFirstBytes")));
        QCOMPARE(finished.count(), 0);
        QVERIFY(sameOptions(session.comparisonOptions(), accepted));

        // 字符串形式的数字同样非法：设置文件里的 "4096" 不是 4096。
        QVERIFY(session.sessionSettings()->setValue(QStringLiteral("folder.compareFirstBytes"),
                                                    QStringLiteral("4096")));
        QVERIFY(!session.open(&error));
        QVERIFY(error.contains(QStringLiteral("folder.compareFirstBytes")));
        QCOMPARE(finished.count(), 0);

        // 修好之后必须真的生效：限 2 字节、文件 4 字节且前 2 字节相同 → 未完整比较。
        QVERIFY(session.sessionSettings()->setValue(QStringLiteral("folder.compareFirstBytes"), qint64(2)));
        QVERIFY2(session.open(&error), qPrintable(error));
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        QCOMPARE(session.result().entries.first().status, Folder::Status::Unknown);
        QVERIFY(session.result().entries.first().partialComparison());
        QVERIFY(!session.result().complete);

        // 负数走的是另一条路（optionsError，不是设置反序列化）：也必须被拒绝，
        // 且不能把已经生效的 2 换成别的东西。
        Folder::Options negative;
        negative.compareFirstBytes = -1;
        QString reason;
        QVERIFY(!session.setComparisonOptions(negative, &reason));
        QVERIFY(reason.contains(QStringLiteral("只比较前")));
        QCOMPARE(session.comparisonOptions().compareFirstBytes, qint64(2));
    }

    // DIR-008 第 1 条的核心词是「**提前**」：遇首个不同字节就判定不同，
    // 而不是「读完之后再去找第一个差异」。这一条此前**没有任何用例守着**：
    // 把 compareFile() 里的 break 删掉，全部用例（3687 条）一条都不会红——
    // 因为既有的夹具都是「大小相同、只有一处差异」，命中那一处之后剩下的块两侧全同，
    // 循环就算不停也改写不了 firstDifference。
    //
    // 造法：申报尺寸取自注入层**冻结**的快照（两侧都报 600000），而右侧真正被打开的
    // 那个文件只有 100 字节。于是「大小相等」这条前置成立、循环进得去，第一个块就不同；
    // 而**如果循环不在命中处停下**，它会接着读第二个块，那一块（左 262144 / 右 0）
    // 同样「不同」，firstDifference 会被改写成 262144、再改成 524288。
    // 所以「断言 100」就是「有没有真的提前停下」的判据。
    void comparisonStopsAtTheFirstDifferingByte()
    {
        Pair pair;
        const QByteArray declared(600000, 'a');
        QVERIFY(writeFile(pair.left + "/trunc.bin", declared));
        QVERIFY(writeFile(pair.right + "/trunc.bin", declared));
        // 真正被读的那一份只有 100 字节，且刻意放在两个根之外（不会被枚举到）。
        const QString physicallyShort = pair.temp.path() + QStringLiteral("/outside.bin");
        QVERIFY(writeFile(physicallyShort, QByteArray(100, 'a')));

        FaultFileSystem fs;
        Files::ErrorCode error;
        fs.frozenInfo.insert(pair.left + "/trunc.bin", fs.native->stat(pair.left + "/trunc.bin", &error));
        fs.frozenInfo.insert(pair.right + "/trunc.bin", fs.native->stat(pair.right + "/trunc.bin", &error));
        fs.physicalPaths.insert(pair.right + "/trunc.bin", physicallyShort);

        const auto result = Folder::compare(pair.left, pair.right, {}, nullptr, {}, &fs);
        QCOMPARE(result.entries.size(), 1);
        const auto &entry = result.entries.first();
        QCOMPARE(entry.status, Folder::Status::Different);
        QCOMPARE(entry.firstDifference, qint64(100));
        QVERIFY2(entry.explanation.contains(QStringLiteral("100")), qPrintable(entry.explanation));
        QVERIFY(!entry.partialComparison());
    }

    void emptyDirectoriesAndEmptyFiles()
    {
        Pair pair;
        QVERIFY(QDir().mkpath(pair.left + "/empty"));
        QVERIFY(QDir().mkpath(pair.right + "/empty"));
        QVERIFY(writeFile(pair.left + "/zero", {}));
        QVERIFY(writeFile(pair.right + "/zero", {}));
        const auto result = Folder::compare(pair.left, pair.right);
        QCOMPARE(result.entries.size(), 2);
        QCOMPARE(findEntry(result, "empty")->status, Folder::Status::Same);
        QCOMPARE(findEntry(result, "zero")->status, Folder::Status::Same);
    }

    void quickModeCannotProveEquality()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/equal-size", "aaa"));
        QVERIFY(writeFile(pair.right + "/equal-size", "bbb"));
        QVERIFY(writeFile(pair.left + "/different-size", "aaa"));
        QVERIFY(writeFile(pair.right + "/different-size", "longer"));
        Folder::Options options;
        options.compareContent = false;
        const auto result = Folder::compare(pair.left, pair.right, options);
        QCOMPARE(findEntry(result, "equal-size")->status, Folder::Status::Unknown);
        QCOMPARE(findEntry(result, "different-size")->status, Folder::Status::Different);
        QVERIFY(!result.complete);
    }

    void timestampsDoNotOverrideContent()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/same", "same"));
        QVERIFY(writeFile(pair.right + "/same", "same"));
        std::unique_ptr<Files::FileSystem> fs(Files::createNativeFileSystem());
        Files::ErrorCode error;
        QVERIFY(fs->setTimes(pair.left + "/same", Files::FileTime::fromUnixTime(1234567890, 0), {}, &error));
        const auto result = Folder::compare(pair.left, pair.right);
        QCOMPARE(result.entries.first().status, Folder::Status::Same);
        QVERIFY(result.entries.first().left.info.lastModified != result.entries.first().right.info.lastModified);
    }

    void recursionLimitIsExplicitUnknown()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/a/b/deep", "a"));
        QVERIFY(writeFile(pair.right + "/a/b/deep", "b"));
        Folder::Options options;
        options.recursive = false;
        auto result = Folder::compare(pair.left, pair.right, options);
        QCOMPARE(result.entries.size(), 1);
        QCOMPARE(result.entries.first().status, Folder::Status::Unknown);
        options.recursive = true;
        options.maximumDepth = 1;
        result = Folder::compare(pair.left, pair.right, options);
        QCOMPARE(result.entries.size(), 2);
        QCOMPARE(findEntry(result, "a/b")->status, Folder::Status::Unknown);
        QCOMPARE(findEntry(result, "a")->status, Folder::Status::Unknown);
        QVERIFY(!result.complete);
    }

    void linksAreComparedWithoutFollowing()
    {
        Pair pair;
        LQCOMPARE_REQUIRE_PATCH_SYMLINK(pair.left, pair.left + "/cycle", true);
        LQCOMPARE_REQUIRE_PATCH_SYMLINK(pair.right, pair.right + "/cycle", true);
        LQCOMPARE_REQUIRE_PATCH_SYMLINK(pair.temp.path() + "/missing", pair.left + "/dangling", false);
        LQCOMPARE_REQUIRE_PATCH_SYMLINK(pair.temp.path() + "/missing", pair.right + "/dangling", false);
        // 指向自己所在子树内部的链接：不是循环，两侧目标串相同，照常判相同。
        LQCOMPARE_REQUIRE_PATCH_SYMLINK(QStringLiteral("sub/nested"), pair.left + "/inward", true);
        LQCOMPARE_REQUIRE_PATCH_SYMLINK(QStringLiteral("sub/nested"), pair.right + "/inward", true);
        const auto result = Folder::compare(pair.left, pair.right);
        QCOMPARE(result.entries.size(), 3);
        // 「不跟随」是终止递归的**手段**，DIR-003 第 5 条要的是「检测到并记下来」：
        // 指向扫描根（也就是自己的上级）的链接必须是一条错误条目，而不是一条
        // 看起来只是「目标字符串不同」的普通条目。少了这一档，用户得到的信息是
        // 「这两个链接不一样」，而真正的事实是「这棵树没被走下去」。
        QCOMPARE(findEntry(result, "cycle")->left.kind, Folder::Kind::SymbolicLink);
        QCOMPARE(findEntry(result, "cycle")->status, Folder::Status::Error);
        QVERIFY2(findEntry(result, "cycle")->explanation.contains(QStringLiteral("循环符号链接")),
                 qPrintable(findEntry(result, "cycle")->explanation));
        QVERIFY(!findEntry(result, "cycle")->canCompareAsText());
        QCOMPARE(findEntry(result, "dangling")->status, Folder::Status::Same);
        QCOMPARE(findEntry(result, "inward")->status, Folder::Status::Same);
        // 结构性错误必须自报：整次比较不能声称自己完整。
        QVERIFY(!result.complete);
    }

    void recursionTierTableAndMappingStayConsistent()
    {
        // 表自检在真表上必须是空的；而自检本身不是恒真的——下面拿五份**故意
        // 写坏**的表跑同一个判定，逐份断言它报出了对应的那一条。
        const QStringList problems =
            Folder::validateRecursionTierTable(Folder::recursionTierTable());
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join(QStringLiteral(" / "))));
        QCOMPARE(Folder::recursionTierTable().size(), 3);
        // 「完全递归」档的缺省上限与 `Options::maximumDepth` 的初值必须是同一个数。
        // 漂开之后「缺省选项」反查出来的档位就不是完全递归，下拉一打开就显示错档，
        // 而运行期没有任何别的现象。两个头文件互相 include，`static_assert` 写不出来。
        QCOMPARE(Folder::kDefaultFullDepth, Folder::Options().maximumDepth);
        QCOMPARE(Folder::recursionTierIdentifier(Folder::recursionTierOf(Folder::Options())),
                 Folder::recursionTierIdentifier(Folder::RecursionTier::Full));

        // 规格点名的三档各写回什么字段。
        Folder::Options options;
        Folder::applyRecursionTier(options, Folder::RecursionTier::DirectChildren);
        QVERIFY(!options.recursive);
        QCOMPARE(options.maximumDepth, 0);
        Folder::applyRecursionTier(options, Folder::RecursionTier::OneLevel);
        QVERIFY(options.recursive);
        QCOMPARE(options.maximumDepth, 1);
        Folder::applyRecursionTier(options, Folder::RecursionTier::Full);
        QVERIFY(options.recursive);
        QCOMPARE(options.maximumDepth, Folder::kDefaultFullDepth);

        // 档位 → 字段 → 档位：三档各自往返，标识符与文案都不是空的。
        for (const auto &row : Folder::recursionTierTable()) {
            Folder::Options roundTrip;
            Folder::applyRecursionTier(roundTrip, row.tier);
            QCOMPARE(Folder::recursionTierIdentifier(Folder::recursionTierOf(roundTrip)),
                     Folder::recursionTierIdentifier(row.tier));
            QCOMPARE(Folder::recursionTierRecurses(row.tier), row.recursive);
            QVERIFY(!Folder::recursionTierIdentifier(row.tier).isEmpty());
            QVERIFY(!Folder::recursionTierLabel(row.tier).isEmpty());
            QVERIFY(!Folder::recursionTierDescription(row.tier).isEmpty());
        }

        const auto describe = [](const QVector<Folder::RecursionTierDescriptor> &table) {
            return Folder::validateRecursionTierTable(table).join(QStringLiteral(" / "));
        };
        // ① 只写一边：「不递归」却给了非零上限，档位与行为就成了两份说法。
        auto contradictory = Folder::recursionTierTable();
        contradictory[0].recursive = true;
        QVERIFY2(describe(contradictory).contains(QStringLiteral("互相矛盾")),
                 qPrintable(describe(contradictory)));
        // ② 标识符不是机器可读的（它要进设置文件、日志与命令行）。
        auto humanReadable = Folder::recursionTierTable();
        humanReadable[1].identifier = "One Level";
        QVERIFY2(describe(humanReadable).contains(QStringLiteral("机器可读")),
                 qPrintable(describe(humanReadable)));
        // ③ 标识符重复：两档在设置里写成同一个词，读回来只能落到一个上。
        auto duplicated = Folder::recursionTierTable();
        duplicated[1].identifier = duplicated[0].identifier;
        QVERIFY2(describe(duplicated).contains(QStringLiteral("重复")),
                 qPrintable(describe(duplicated)));
        // ④ 顺序不是规格顺序（界面下拉直接按表铺，顺序就是契约）。
        auto reversed = Folder::recursionTierTable();
        std::swap(reversed[0], reversed[2]);
        QVERIFY2(describe(reversed).contains(QStringLiteral("应为档位")),
                 qPrintable(describe(reversed)));
        // ⑤ 表改了、反查没跟上：这一档在下拉里永远选不中，报的是反查那一条。
        auto unreachable = Folder::recursionTierTable();
        unreachable[1].depthLimit = 4;
        QVERIFY2(describe(unreachable).contains(QStringLiteral("反查回档位")),
                 qPrintable(describe(unreachable)));
        // ⑥ 少了「完全递归」的缺省值被改小：缺省选项再也反查不回这一档。
        auto drifted = Folder::recursionTierTable();
        drifted[2].depthLimit = 2;
        QVERIFY2(describe(drifted).contains(QStringLiteral("缺省深度上限")),
                 qPrintable(describe(drifted)));
        // ⑦ 少一行本身就是问题（三档是规格的完整集合）。
        auto shortened = Folder::recursionTierTable();
        shortened.removeLast();
        QVERIFY2(describe(shortened).contains(QStringLiteral("应有")),
                 qPrintable(describe(shortened)));
    }

    void recursionTierKeepsAUserSetDepthLimit()
    {
        // 反查按**行为**归类，不按字段原值：`recursive == false` 配 `maximumDepth == 7`
        // 在引擎里与「不递归」完全同行为，因此报第一档。这一点必须写实——
        // 照原值报成「完全递归」时，下拉一打开就显示错档。
        Folder::Options stored;
        stored.recursive = false;
        stored.maximumDepth = 7;
        QCOMPARE(Folder::recursionTierIdentifier(Folder::recursionTierOf(stored)),
                 Folder::recursionTierIdentifier(Folder::RecursionTier::DirectChildren));
        // 而档位写回时**只碰 recursive**：那个 7 是用户另设的，必须留着，
        // 否则 `.lqc` 存档里的「不递归 + 深度 7」会在一次档位往返里静默变成 0。
        Folder::applyRecursionTier(stored, Folder::RecursionTier::Full);
        QVERIFY(stored.recursive);
        QCOMPARE(stored.maximumDepth, 7);
        QCOMPARE(Folder::recursionTierIdentifier(Folder::recursionTierOf(stored)),
                 Folder::recursionTierIdentifier(Folder::RecursionTier::Full));

        // `recursive == true` 配 `maximumDepth == 0` 与「不递归」同行为，也是第一档。
        Folder::Options zeroDepth;
        zeroDepth.recursive = true;
        zeroDepth.maximumDepth = 0;
        QCOMPARE(Folder::recursionTierIdentifier(Folder::recursionTierOf(zeroDepth)),
                 Folder::recursionTierIdentifier(Folder::RecursionTier::DirectChildren));
        // 与档位自相矛盾的值（<= 1）才被提到缺省：少了这一提，一次
        // 「设定为完全递归」的操作会得到「不递归」，而两处都在说自己是完全递归。
        Folder::applyRecursionTier(zeroDepth, Folder::RecursionTier::Full);
        QCOMPARE(zeroDepth.maximumDepth, Folder::kDefaultFullDepth);
        QCOMPARE(Folder::recursionTierIdentifier(Folder::recursionTierOf(zeroDepth)),
                 Folder::recursionTierIdentifier(Folder::RecursionTier::Full));
    }

    void eachRecursionTierScansExactlyItsOwnDepth()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/top.txt", "top"));
        QVERIFY(writeFile(pair.right + "/top.txt", "top"));
        QVERIFY(writeFile(pair.left + "/a/inner.txt", "inner"));
        QVERIFY(writeFile(pair.right + "/a/inner.txt", "inner"));
        QVERIFY(writeFile(pair.left + "/a/b/c/leaf.txt", "leaf"));
        QVERIFY(writeFile(pair.right + "/a/b/c/leaf.txt", "leaf"));

        const auto paths = [](const Folder::Result &result) {
            QStringList names;
            for (const auto &entry : result.entries)
                names << entry.relativePath;
            return names;
        };
        const auto optionsFor = [](Folder::RecursionTier tier) {
            Folder::Options options;
            Folder::applyRecursionTier(options, tier);
            return options;
        };

        // 三档**真的**扫了不同的东西——不是只在显示上不同。逐条列出条目集合，
        // 因为「最外层少了三个」这种差异在只断言个数时是看不出来的。
        const auto direct = Folder::compare(pair.left, pair.right,
                                            optionsFor(Folder::RecursionTier::DirectChildren));
        QCOMPARE(paths(direct), QStringList({QStringLiteral("a"), QStringLiteral("top.txt")}));
        const auto oneLevel = Folder::compare(pair.left, pair.right,
                                              optionsFor(Folder::RecursionTier::OneLevel));
        QCOMPARE(paths(oneLevel),
                 QStringList({QStringLiteral("a"), QStringLiteral("a/b"),
                              QStringLiteral("a/inner.txt"), QStringLiteral("top.txt")}));
        const auto full = Folder::compare(pair.left, pair.right,
                                          optionsFor(Folder::RecursionTier::Full));
        QCOMPARE(paths(full),
                 QStringList({QStringLiteral("a"), QStringLiteral("a/b"), QStringLiteral("a/b/c"),
                              QStringLiteral("a/b/c/leaf.txt"), QStringLiteral("a/inner.txt"),
                              QStringLiteral("top.txt")}));
        QVERIFY(full.complete);

        // 深度边界上的子目录节点仍然**在结果里**，状态既不可能是「相同」，
        // 也不可能是两个「只有一侧存在」——它两侧都在，只是没被枚举。
        const Folder::Entry *boundary = findEntry(direct, QStringLiteral("a"));
        QVERIFY(boundary);
        QCOMPARE(boundary->status, Folder::Status::Unknown);
        QVERIFY(boundary->left.exists());
        QVERIFY(boundary->right.exists());
        QVERIFY(boundary->isDirectory());
        QVERIFY(boundary->status != Folder::Status::Same);
        QVERIFY(boundary->status != Folder::Status::LeftOnly);
        QVERIFY(boundary->status != Folder::Status::RightOnly);
        // 第 1 条那条「不得仅改变显示」的另一半：没被枚举的层次不许出现在结果里。
        QVERIFY(!findEntry(direct, QStringLiteral("a/inner.txt")));
        QVERIFY(!findEntry(oneLevel, QStringLiteral("a/b/c/leaf.txt")));
        QVERIFY(!oneLevel.complete);
        QVERIFY(!direct.complete);

        // 第 2、4 条的「明确提示」：档位不递归时点出是**档位**决定的；
        // 达到上限时印出**实际生效的上限数值**。文案只有一份实现，
        // 引擎写的必须逐字等于共用函数给的那一句。
        QVERIFY2(boundary->explanation
                     == Folder::recursionBoundaryExplanation(optionsFor(Folder::RecursionTier::DirectChildren)),
                 qPrintable(boundary->explanation));
        QVERIFY2(boundary->explanation.contains(
                     Folder::recursionTierLabel(Folder::RecursionTier::DirectChildren)),
                 qPrintable(boundary->explanation));
        Folder::Options shallow;
        shallow.recursive = true;
        shallow.maximumDepth = 2;
        const auto limited = Folder::compare(pair.left, pair.right, shallow);
        const Folder::Entry *depthBoundary = findEntry(limited, QStringLiteral("a/b/c"));
        QVERIFY(depthBoundary);
        QCOMPARE(depthBoundary->status, Folder::Status::Unknown);
        QCOMPARE(depthBoundary->explanation, Folder::recursionBoundaryExplanation(shallow));
        QVERIFY2(depthBoundary->explanation.contains(QStringLiteral("2")),
                 qPrintable(depthBoundary->explanation));
        QVERIFY(!limited.complete);

        // 提示里印的必须是**实际生效**的上限：调用方传一个超界值（300）时引擎夹到
        // 256，照着原值印会让提示里的数字与真正拦住扫描的那个数不是一回事。
        Folder::Options over;
        over.recursive = true;
        over.maximumDepth = 300;
        const QString overText = Folder::recursionBoundaryExplanation(over);
        QVERIFY2(overText.contains(QString::number(Folder::kMaximumRecursionDepth)),
                 qPrintable(overText));
        QVERIFY2(!overText.contains(QStringLiteral("300")), qPrintable(overText));

        // 完全递归下同一个节点真的被读过了：状态变成「相同」而不是「未知」。
        QCOMPARE(findEntry(full, QStringLiteral("a/b/c"))->status, Folder::Status::Same);
    }

    void cyclicLinkTargetsAreDetected()
    {
        // 纯函数先按形状铺一张表：判据是「解析出来的目标等于链接自身、
        // 或是链接自身的严格上级」——它同时覆盖三种表面不同、实质相同的情形。
        // Windows 的 /scan/root 是当前盘根相对路径，QFileInfo::absolutePath 会补盘符。
        // 夹具必须从真正的文件系统根构造，保证链接和目标都在同一种绝对路径空间。
        const QString filesystemRoot = QDir::rootPath();
        const QString root = filesystemRoot + QStringLiteral("scan/root");
        struct Row
        {
            const char *relative;
            const char *target;
            bool cycle;
            const char *why;
        };
        const QVector<Row> rows = {
            {"a/cycle", ".", true, "指向自己所在目录"},
            {"cycle", ".", true, "根目录下的链接指向自己所在目录"},
            {"a/cycle", "..", true, "指向上级（扫描根）"},
            {"a/b/cycle", "../..", true, "指向上两级"},
            {"a/cycle", "../..", true, "越过扫描根：根的上级仍然含这个链接"},
            {"a/cycle", "self/../cycle", true, "绕一圈回到自己"},
            {"cycle", "/scan/root", true, "绝对目标恰好是扫描根"},
            {"cycle", "/scan", true, "绝对目标是扫描根的上级"},
            {"cycle", "/", true, "绝对目标恰好是文件系统根"},
            {"a/cycle", "sibling", false, "指向自己的下级子树，不构成环"},
            {"a/cycle", "../sibling", false, "指向兄弟子树，不构成环"},
            {"a/cycle", "/elsewhere", false, "指向扫描范围之外且互不相干的位置"},
            {"a/cycle", "missing", false, "悬空目标"},
            {"a/cycle", "", false, "空目标（读不到就是读不到，不是循环）"},
        };
        QStringList failures;
        for (const auto &row : rows) {
            QString target = QString::fromUtf8(row.target);
            if (target.startsWith(QLatin1Char('/')))
                target = filesystemRoot + target.mid(1);
            const bool detected = Folder::linkTargetReentersAncestor(
                root, QString::fromUtf8(row.relative), target);
            if (detected != row.cycle) {
                failures << QStringLiteral("%1 → 「%2」（%3）：期望 %4，实际 %5")
                                .arg(QString::fromUtf8(row.relative),
                                     QString::fromUtf8(row.target),
                                     QString::fromUtf8(row.why),
                                     row.cycle ? QStringLiteral("循环") : QStringLiteral("不循环"),
                                     detected ? QStringLiteral("循环") : QStringLiteral("不循环"));
            }
        }
        QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QStringLiteral("\n"))));

        // 引擎侧：真的造出循环链接，它必须是一条**错误条目**，而且整次比较
        // 自报不完整；而指向自己下级子树的链接必须照常比较、不被误伤。
        Pair pair;
        // 先把目录建出来，再建原生符号链接；Windows 的 QFile::link 是快捷方式。
        QVERIFY(writeFile(pair.left + "/a/keep.txt", "keep"));
        QVERIFY(writeFile(pair.right + "/a/keep.txt", "keep"));
        QVERIFY(writeFile(pair.left + "/sub/file.txt", "x"));
        QVERIFY(writeFile(pair.right + "/sub/file.txt", "x"));
        LQCOMPARE_REQUIRE_PATCH_SYMLINK(QStringLiteral("."), pair.left + "/self", true);
        LQCOMPARE_REQUIRE_PATCH_SYMLINK(QStringLiteral("."), pair.right + "/self", true);
        LQCOMPARE_REQUIRE_PATCH_SYMLINK(QStringLiteral(".."), pair.left + "/a/up", true);
        LQCOMPARE_REQUIRE_PATCH_SYMLINK(QStringLiteral(".."), pair.right + "/a/up", true);
        LQCOMPARE_REQUIRE_PATCH_SYMLINK(QStringLiteral("sub"), pair.left + "/down", true);
        LQCOMPARE_REQUIRE_PATCH_SYMLINK(QStringLiteral("sub"), pair.right + "/down", true);
        const auto result = Folder::compare(pair.left, pair.right);
        QCOMPARE(findEntry(result, "self")->status, Folder::Status::Error);
        QCOMPARE(findEntry(result, "a/up")->status, Folder::Status::Error);
        QVERIFY2(findEntry(result, "a/up")->explanation
                     == Folder::linkCycleExplanation(QStringLiteral("a/up"), QStringLiteral("..")),
                 qPrintable(findEntry(result, "a/up")->explanation));
        QCOMPARE(findEntry(result, "down")->status, Folder::Status::Same);
        QCOMPARE(findEntry(result, "a/keep.txt")->status, Folder::Status::Same);
        QVERIFY(!result.complete);
    }

    void recursionControlsDriveOptionsAndRescan()
    {
        FolderCompareView view;
        auto *tier = view.findChild<QComboBox *>(QStringLiteral("folderRecursionTier"));
        auto *depth = view.findChild<QSpinBox *>(QStringLiteral("folderMaximumDepth"));
        QVERIFY(tier);
        QVERIFY(depth);

        // 第一条链（用户看到的）：下拉的铺法**逐行**来自档位表，顺序也一样。
        // 只钉「选中项 → options() 的值」时，「把下拉铺法改成倒序」这种变异全绿
        // （handoff §6 里记过这条），所以显示这一侧必须单独断言。
        QCOMPARE(tier->count(), Folder::recursionTierTable().size());
        for (int i = 0; i < tier->count(); ++i) {
            const auto &row = Folder::recursionTierTable().at(i);
            QCOMPARE(tier->itemText(i), Folder::recursionTierLabel(row.tier));
            QCOMPARE(tier->itemData(i).toInt(), int(row.tier));
            QCOMPARE(tier->itemData(i, Qt::ToolTipRole).toString(),
                     Folder::recursionTierDescription(row.tier));
        }
        // 出厂状态就是缺省选项，不是另写一份初值。
        QCOMPARE(Folder::recursionTierIdentifier(view.recursionTier()),
                 Folder::recursionTierIdentifier(Folder::recursionTierOf(Folder::Options())));
        QCOMPARE(depth->value(), Folder::Options().maximumDepth);
        QVERIFY(depth->isEnabled());

        // 第二条链（实际生效的）：档位选「递归深度 1」时那两个字段就是它。
        tier->setCurrentIndex(tier->findData(int(Folder::RecursionTier::OneLevel)));
        QVERIFY(view.options().recursive);
        QCOMPARE(view.options().maximumDepth, 1);
        QCOMPARE(depth->value(), 1);
        QVERIFY(!depth->isEnabled()); // 这一档的深度由档位决定，不该可改
        tier->setCurrentIndex(tier->findData(int(Folder::RecursionTier::DirectChildren)));
        QVERIFY(!view.options().recursive);
        QCOMPARE(view.options().maximumDepth, 0);

        // 第三条链（第 3 条）：换档必须**请求重扫**，而不是只改显示。
        QSignalSpy rescan(&view, &FolderCompareView::rescanRequested);
        tier->setCurrentIndex(tier->findData(int(Folder::RecursionTier::Full)));
        QCOMPARE(rescan.count(), 1);
        QCOMPARE(depth->value(), Folder::kDefaultFullDepth);
        QVERIFY(depth->isEnabled());
        // 第 4 条：完全递归档下深度上限可另设，改它也请求重扫。
        depth->setValue(4);
        QCOMPARE(rescan.count(), 2);
        QVERIFY(view.options().recursive);
        QCOMPARE(view.options().maximumDepth, 4);
        // 把上限改成 1：档位自己落到「递归深度 1」——在引擎里那正是它的含义。
        // 于是控件与档位永远不会同时给出两个互相矛盾的档。
        depth->setValue(1);
        QCOMPARE(rescan.count(), 3);
        QCOMPARE(Folder::recursionTierIdentifier(view.recursionTier()),
                 Folder::recursionTierIdentifier(Folder::RecursionTier::OneLevel));
        QVERIFY(view.options().recursive);
        QCOMPARE(view.options().maximumDepth, 1);

        // 程序性回填**不得**触发重扫：恢复存档或会话里改设置时用户什么都没做。
        Folder::Options restored;
        restored.recursive = false;
        restored.maximumDepth = 7;
        view.setOptions(restored);
        QCOMPARE(rescan.count(), 3);
        // 而「不递归 + 深度 7」必须原样留在 options() 里：归一化成 0 会让
        // `.lqc` 存档的往返静默丢值（`savedFolderOptionsRoundTripThroughLqcAndActuallyScan`
        // 断言的就是这件事，这里把它单独钉一次，好让失败点直接指到档位重写）。
        QVERIFY(!view.options().recursive);
        QCOMPARE(view.options().maximumDepth, 7);
        QCOMPARE(Folder::recursionTierIdentifier(view.recursionTier()),
                 Folder::recursionTierIdentifier(Folder::RecursionTier::DirectChildren));
    }

    void switchingTheRecursionTierRescansWithTheNewScope()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/a/b/deep.txt", "same"));
        QVERIFY(writeFile(pair.right + "/a/b/deep.txt", "same"));
        FolderCompareSession session(pair.left, pair.right);
        std::unique_ptr<QWidget> widget(session.createWidget());
        auto *tier = session.view()->findChild<QComboBox *>(QStringLiteral("folderRecursionTier"));
        QVERIFY(tier);
        // 出厂档位是「完全递归」，先降到「仅根目录直属条目」再开始比较——
        // 该信号在 `Closed` 的会话上只是把档位记下来，不会开始扫描。
        tier->setCurrentIndex(tier->findData(int(Folder::RecursionTier::DirectChildren)));
        QSignalSpy finished(&session, &FolderCompareSession::scanFinished);
        QVERIFY(session.open());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        QVERIFY(!findEntry(session.result(), QStringLiteral("a/b/deep.txt")));
        QCOMPARE(findEntry(session.result(), QStringLiteral("a"))->status, Folder::Status::Unknown);
        QVERIFY(!session.result().complete);

        // 换档改的是**扫描范围**，因此会话必须用新范围重扫一次——不能只改显示。
        tier->setCurrentIndex(tier->findData(int(Folder::RecursionTier::Full)));
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 2, 5000);
        QVERIFY(findEntry(session.result(), QStringLiteral("a/b/deep.txt")));
        QCOMPARE(findEntry(session.result(), QStringLiteral("a/b/deep.txt"))->status,
                 Folder::Status::Same);
        QCOMPARE(findEntry(session.result(), QStringLiteral("a"))->status, Folder::Status::Same);
        QVERIFY(session.result().complete);
        // 重扫用的是新档位，且新档位已被写进会话设置（下一次打开也是它）。
        QVERIFY(session.comparisonOptions().recursive);
        QCOMPARE(session.comparisonOptions().maximumDepth, Folder::kDefaultFullDepth);

        // 档位在**没有开始过比较**的会话里只是被记下来：不该弹一句「请选择文件夹」。
        FolderCompareSession pending;
        std::unique_ptr<QWidget> pendingWidget(pending.createWidget());
        auto *pendingTier = pending.view()->findChild<QComboBox *>(QStringLiteral("folderRecursionTier"));
        QVERIFY(pendingTier);
        QSignalSpy pendingFinished(&pending, &FolderCompareSession::scanFinished);
        pendingTier->setCurrentIndex(pendingTier->findData(int(Folder::RecursionTier::OneLevel)));
        QCoreApplication::processEvents();
        QCOMPARE(pendingFinished.count(), 0);
        // 档位被记下来了，但既没开始扫描，也没弹一句「请选择文件夹」。
        QCOMPARE(Folder::recursionTierIdentifier(pending.view()->recursionTier()),
                 Folder::recursionTierIdentifier(Folder::RecursionTier::OneLevel));
        QVERIFY(!pending.statusText().contains(QStringLiteral("请选择")));
    }

    void cancellationRetainsCompletedEntries()
    {
        Pair pair;
        for (int i = 0; i < 20; ++i) {
            QVERIFY(writeFile(pair.left + QString("/%1.txt").arg(i), "same"));
            QVERIFY(writeFile(pair.right + QString("/%1.txt").arg(i), "same"));
        }
        std::atomic_bool cancelled{false};
        const auto result = Folder::compare(pair.left, pair.right, {}, &cancelled,
            [&cancelled](int count, const QString &) { if (count == 3) cancelled = true; });
        QVERIFY(result.cancelled);
        QVERIFY(!result.complete);
        QCOMPARE(result.entries.size(), 3);
        QCOMPARE(result.entries.first().status, Folder::Status::Same);
    }

    void inaccessibleDirectoryDoesNotCreateFalseOrphans()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/sub/file", "same"));
        QVERIFY(writeFile(pair.right + "/sub/file", "same"));
        FaultFileSystem fs;
        fs.unreadableDirectory = pair.right + "/sub";
        const auto result = Folder::compare(pair.left, pair.right, {}, nullptr, {}, &fs);
        QCOMPARE(findEntry(result, "sub")->status, Folder::Status::Error);
        QCOMPARE(findEntry(result, "sub/file")->status, Folder::Status::Unknown);
        QVERIFY(!findEntry(result, "sub/file")->canCompareAsText());
        QVERIFY(!result.complete);
    }

    void inaccessibleMetadataIsError()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/file", "same"));
        QVERIFY(writeFile(pair.right + "/file", "same"));
        FaultFileSystem fs;
        fs.unreadableFile = pair.left + "/file";
        const auto result = Folder::compare(pair.left, pair.right, {}, nullptr, {}, &fs);
        QCOMPARE(result.entries.first().status, Folder::Status::Error);
        QVERIFY(!result.entries.first().explanation.isEmpty());
    }

    void fileChangingDuringComparisonIsError()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/file", "same"));
        QVERIFY(writeFile(pair.right + "/file", "same"));
        FaultFileSystem fs;
        fs.changingFile = pair.left + "/file";
        const auto result = Folder::compare(pair.left, pair.right, {}, nullptr, {}, &fs);
        QCOMPARE(result.entries.first().status, Folder::Status::Error);
        QVERIFY(result.entries.first().explanation.contains(QStringLiteral("变化")));
    }

    void deterministicOrderingAndHiddenFiles()
    {
        Pair pair;
        for (const QString &name : {QStringLiteral("z.txt"), QStringLiteral(".hidden"), QStringLiteral("中文.txt")}) {
            QVERIFY(writeFile(pair.left + "/" + name, "same"));
            QVERIFY(writeFile(pair.right + "/" + name, "same"));
        }
        const auto a = Folder::compare(pair.left, pair.right);
        const auto b = Folder::compare(pair.left, pair.right);
        QCOMPARE(a.entries.size(), 3);
        for (int i = 0; i < a.entries.size(); ++i)
            QCOMPARE(a.entries.at(i).relativePath, b.entries.at(i).relativePath);
        QCOMPARE(a.entries.first().relativePath, QStringLiteral(".hidden"));
    }

    void invalidAndOverlappingRoots()
    {
        Pair pair;
        auto result = Folder::compare(pair.left, pair.temp.path() + "/missing");
        QVERIFY(!result.error.isEmpty());
        QVERIFY(!result.complete);
        result = Folder::compare(pair.left, pair.left);
        QCOMPARE(result.warnings.size(), 1);
        QVERIFY(QDir().mkpath(pair.left + "/child"));
        result = Folder::compare(pair.left, pair.left + "/child");
        QCOMPARE(result.warnings.size(), 1);
        QVERIFY(result.entries.size() < 5);
    }

    void changingFolderRootsDoesNotCarrySelectionToOtherFiles()
    {
        Pair first, second;
        for (const auto *pair : {&first, &second}) {
            QVERIFY(writeFile(pair->left + "/common.txt", "left"));
            QVERIFY(writeFile(pair->right + "/common.txt", "right"));
        }
        FolderCompareView view;
        view.setResult(Folder::compare(first.left, first.right));
        auto *tree = view.leftTree();
        const auto selected = indexNamed(tree->model(), "common.txt");
        QVERIFY(selected.isValid());
        tree->setCurrentIndex(selected);
        QVERIFY(tree->selectionModel()->hasSelection());

        view.setResult(Folder::compare(first.left, first.right));
        QVERIFY(tree->selectionModel()->hasSelection());
        QCOMPARE(tree->currentIndex().data().toString(), QStringLiteral("common.txt"));

        view.setResult(Folder::compare(second.left, second.right));
        QVERIFY(indexNamed(tree->model(), "common.txt").isValid());
        QVERIFY(!tree->selectionModel()->hasSelection());
        QVERIFY(!tree->currentIndex().isValid());
    }

    void refreshingFolderResultRestoresMultipleRowsInOneBatch()
    {
        Pair pair;
        for (const auto &name : {QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")}) {
            QVERIFY(writeFile(pair.left + QLatin1Char('/') + name, "left"));
            QVERIFY(writeFile(pair.right + QLatin1Char('/') + name, "right"));
        }
        FolderCompareView view;
        const auto result = Folder::compare(pair.left, pair.right);
        view.setResult(result);
        auto *left = view.leftTree()->selectionModel();
        auto *right = view.rightTree()->selectionModel();
        for (const auto &name : {QStringLiteral("a"), QStringLiteral("c")}) {
            const auto index = indexNamed(view.leftTree()->model(), name);
            QVERIFY(index.isValid());
            left->select(index, QItemSelectionModel::Select | QItemSelectionModel::Rows);
            right->select(index, QItemSelectionModel::Select | QItemSelectionModel::Rows);
        }
        QSignalSpy leftChanges(left, &QItemSelectionModel::selectionChanged);
        QSignalSpy rightChanges(right, &QItemSelectionModel::selectionChanged);
        view.setResult(result);
        QCOMPARE(left->selectedRows().size(), 2);
        QCOMPARE(right->selectedRows().size(), 2);
        QCOMPARE(leftChanges.count(), 1);
        QCOMPARE(rightChanges.count(), 1);
    }

    void sessionViewFilteringRefreshAndActivation()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/sub/same", "same"));
        QVERIFY(writeFile(pair.right + "/sub/same", "same"));
        QVERIFY(writeFile(pair.left + "/different", "aaa"));
        QVERIFY(writeFile(pair.right + "/different", "bbb"));
        FolderCompareSession session(pair.left, pair.right);
        std::unique_ptr<QWidget> widget(session.createWidget());
        QSignalSpy finished(&session, &FolderCompareSession::scanFinished);
        QSignalSpy activated(&session, &FolderCompareSession::compareFilesRequested);
        QVERIFY(session.open());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        QCOMPARE(session.state(), CompareSession::State::Open);
        QVERIFY(!session.canSave());
        auto *view = session.view();
        QVERIFY(view);
        widget->resize(1380, 650);
        widget->show();
        QTest::qWait(20);
        const QString capture = qEnvironmentVariable("LQCOMPARE_FOLDER_CAPTURE");
        if (!capture.isEmpty())
            QVERIFY(widget->grab().save(capture));
        auto *tree = view->leftTree();
        auto *model = tree->model();
        QModelIndex sub = indexNamed(model, "sub");
        QVERIFY(sub.isValid());
        tree->expand(sub);
        QVERIFY(view->rightTree()->isExpanded(sub));
        QModelIndex same = indexNamed(model, "same");
        QVERIFY(same.isValid());
        QVERIFY(QMetaObject::invokeMethod(tree, "activated", Q_ARG(QModelIndex, same)));
        QCOMPARE(activated.count(), 1);
        QCOMPARE(QDir::fromNativeSeparators(activated.first().first().toString()), pair.left + "/sub/same");
        auto *filter = view->findChild<QComboBox *>(QStringLiteral("folderStatusFilter"));
        QVERIFY(filter);
        filter->setCurrentIndex(filter->findData(int(Folder::Status::Different)));
        QCOMPARE(model->rowCount(), 1);
        QCOMPARE(model->index(0, 0).data().toString(), QStringLiteral("different"));
        filter->setCurrentIndex(0);
        tree->expand(indexNamed(model, "sub"));
        QVERIFY(writeFile(pair.right + "/different", "aaa"));
        QVERIFY(session.reload());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 2, 5000);
        QCOMPARE(findEntry(session.result(), "different")->status, Folder::Status::Same);
        QVERIFY(tree->isExpanded(indexNamed(model, "sub")));
        session.close();
        QVERIFY(!view->isEnabled());
    }

    void invalidFolderReplacementKeepsPreviouslyComparedResults()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/stay.txt", "left"));
        QVERIFY(writeFile(pair.right + "/stay.txt", "right"));
        FolderCompareSession session(pair.left, pair.right);
        std::unique_ptr<QWidget> widget(session.createWidget());
        QSignalSpy finished(&session, &FolderCompareSession::scanFinished);
        QVERIFY(session.open());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        auto *view = session.view();
        QVERIFY(view);
        auto *left = view->findChild<QLineEdit *>(QStringLiteral("folderLeftPath"));
        QVERIFY(left);
        const auto missing = pair.temp.filePath(QStringLiteral("missing"));
        for (const QString &invalid : {missing, pair.left + QStringLiteral("/stay.txt")}) {
            left->setText(invalid);
            QTest::keyClick(left, Qt::Key_Return);
            QCOMPARE(session.leftPath(), pair.left);
            QCOMPARE(left->text(), invalid);
            QVERIFY(findEntry(session.result(), "stay.txt"));
            QVERIFY(indexNamed(view->leftTree()->model(), "stay.txt").isValid());
            QVERIFY(session.statusText().contains(invalid));
            QCOMPARE(finished.count(), 1);
        }

        const auto replacement = pair.temp.filePath(QStringLiteral("replacement"));
        QVERIFY(QDir().mkpath(replacement));
        QVERIFY(writeFile(replacement + "/new.txt", "new"));
        left->setText(replacement);
        QTest::keyClick(left, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 2, 5000);
        QCOMPARE(session.leftPath(), replacement);
        QVERIFY(findEntry(session.result(), "new.txt"));
    }

    void unsubmittedPathEditsDoNotChangeSessionSource()
    {
        Pair pair;
        FolderCompareSession session(pair.left, pair.right);
        std::unique_ptr<QWidget> widget(session.createWidget());
        auto *edit = widget->findChild<QLineEdit *>(QStringLiteral("folderLeftPath"));
        edit->setText(pair.temp.path());
        QCOMPARE(session.leftPath(), pair.left);
        QSignalSpy paths(&session, &FolderCompareSession::pathsChanged);
        session.setPaths(pair.temp.path(), pair.right);
        QCOMPARE(paths.count(), 1);
        QCOMPARE(session.leftPath(), pair.temp.path());
    }

    void scannerRejectsConcurrentStartsAndClosesCleanly()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/file", "same"));
        QVERIFY(writeFile(pair.right + "/file", "same"));
        Folder::Scanner scanner;
        QSignalSpy finished(&scanner, &Folder::Scanner::finished);
        QVERIFY(scanner.start(pair.left, pair.right));
        QVERIFY(!scanner.start(pair.left, pair.right));
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        QVERIFY(!scanner.isRunning());
        FolderCompareSession session(pair.left, pair.right);
        QSignalSpy sessionFinished(&session, &FolderCompareSession::scanFinished);
        QVERIFY(session.open());
        session.close();
        QTRY_VERIFY_WITH_TIMEOUT(!session.isScanning(), 5000);
        QCOMPARE(sessionFinished.count(), 0);
    }

    void scanMasksNeverPruneIncludedDescendants()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/src/nested/keep.txt", "same"));
        QVERIFY(writeFile(pair.right + "/src/nested/keep.txt", "same"));
        QVERIFY(writeFile(pair.left + "/src/nested/ignored.bin", "aaa"));
        QVERIFY(writeFile(pair.right + "/src/nested/ignored.bin", "bbb"));
        Folder::Options options;
        options.scanMaskDeclaration = QStringLiteral("src/nested/keep.txt\n-src\n-src/nested");
        const auto result = Folder::compare(pair.left, pair.right, options);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QVERIFY(result.complete);
        QCOMPARE(result.entries.size(), 4);
        QCOMPARE(result.excludedCount, 1);
        const auto *src = findEntry(result, "src");
        QVERIFY(src->excludedByMask);
        QVERIFY(src->hasIncludedDescendants);
        QVERIFY(src->inComparison());
        QCOMPARE(src->status, Folder::Status::Same);
        QCOMPARE(findEntry(result, "src/nested/keep.txt")->status, Folder::Status::Same);
        const auto *ignored = findEntry(result, "src/nested/ignored.bin");
        QVERIFY(!ignored->inComparison());
        QCOMPARE(ignored->status, Folder::Status::Unknown);
        QCOMPARE(ignored->firstDifference, qint64(-1));
        QVERIFY(!ignored->canCompareAsText());
        QVERIFY(!ignored->filterReason.isEmpty());
        options.maximumDepth = 0;
        const auto limited = Folder::compare(pair.left, pair.right, options);
        QCOMPARE(limited.entries.size(), 1);
        QVERIFY(findEntry(limited, "src")->inComparison());
        QCOMPARE(findEntry(limited, "src")->status, Folder::Status::Unknown);
        QVERIFY(!limited.complete);
    }

    void maskExclusionPriorityAndInvalidInput()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/keep.txt", "same"));
        QVERIFY(writeFile(pair.right + "/keep.txt", "same"));
        QVERIFY(writeFile(pair.left + "/ignored.txt", "aaa"));
        QVERIFY(writeFile(pair.right + "/ignored.txt", "bbb"));
        Folder::Options options;
        options.scanMaskDeclaration = QStringLiteral("*.txt\n-ignored.txt");
        auto result = Folder::compare(pair.left, pair.right, options);
        QVERIFY(findEntry(result, "ignored.txt")->excludedByMask);
        QCOMPARE(findEntry(result, "keep.txt")->status, Folder::Status::Same);
        options.scanMaskDeclaration = QStringLiteral("[");
        result = Folder::compare(pair.left, pair.right, options);
        QVERIFY(!result.error.isEmpty());
        QVERIFY(!result.complete);
        QVERIFY(result.entries.isEmpty());
    }

    void maskedUnreadableDirectoryStaysVisibleAsError()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/src/keep.txt", "same"));
        QVERIFY(writeFile(pair.right + "/src/keep.txt", "same"));
        FaultFileSystem fs;
        fs.unreadableDirectory = pair.right + "/src";
        Folder::Options options;
        options.scanMaskDeclaration = QStringLiteral("*.txt\n-src");
        const auto result = Folder::compare(pair.left, pair.right, options, nullptr, {}, &fs);
        QCOMPARE(findEntry(result, "src")->status, Folder::Status::Error);
        QVERIFY(findEntry(result, "src")->inComparison());
        QVERIFY(!result.complete);
        FolderCompareView view;
        view.setResult(result);
        QVERIFY(indexNamed(view.leftTree()->model(), "src").isValid());
        fs.unreadableDirectory.clear();
        fs.unreadableFile = pair.right + "/src";
        const auto metadataFailure = Folder::compare(pair.left, pair.right, options, nullptr, {}, &fs);
        QCOMPARE(findEntry(metadataFailure, "src")->status, Folder::Status::Error);
        QVERIFY(findEntry(metadataFailure, "src")->inComparison());
        QVERIFY(!metadataFailure.complete);
    }

    void caseInsensitivePairsPreserveActualPaths()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/SRC/ReadMe.txt", "same"));
        QVERIFY(writeFile(pair.right + "/src/readme.txt", "same"));
        auto result = Folder::compare(pair.left, pair.right);
        QCOMPARE(findEntry(result, "SRC")->status, Folder::Status::LeftOnly);
        QCOMPARE(findEntry(result, "src")->status, Folder::Status::RightOnly);
        Folder::Options options;
        options.nameCaseSensitivity = Qt::CaseInsensitive;
        options.scanMaskDeclaration = QStringLiteral("SRC/README.TXT");
        result = Folder::compare(pair.left, pair.right, options);
        QCOMPARE(result.entries.size(), 2);
        const auto *file = findEntry(result, "SRC/ReadMe.txt");
        QVERIFY(file);
        QCOMPARE(file->status, Folder::Status::Same);
        QVERIFY(file->nameCaseDifference);
        QCOMPARE(QDir::fromNativeSeparators(file->left.info.path), pair.left + "/SRC/ReadMe.txt");
        QCOMPARE(QDir::fromNativeSeparators(file->right.info.path), pair.right + "/src/readme.txt");
        QVERIFY(findEntry(result, "SRC")->hasIncludedDescendants);
    }

    void ambiguousCaseFoldNamesNeverGuessOrLoseRows()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/lower-fixture", "same"));
        QVERIFY(writeFile(pair.left + "/upper-fixture", "other"));
        QVERIFY(writeFile(pair.right + "/other-fixture", "same"));
        // Simulate names from a case-sensitive volume even when the machine's
        // temporary directory is on a case-insensitive filesystem.
        FaultFileSystem fs;
        fs.aliases.insert(pair.left + "/lower-fixture", "name.txt");
        fs.aliases.insert(pair.left + "/upper-fixture", "NAME.txt");
        fs.aliases.insert(pair.right + "/other-fixture", "name.txt");
        Folder::Options options;
        options.nameCaseSensitivity = Qt::CaseInsensitive;
        auto result = Folder::compare(pair.left, pair.right, options, nullptr, {}, &fs);
        QCOMPARE(result.entries.size(), 2);
        for (const auto &entry : result.entries) {
            QCOMPARE(entry.status, Folder::Status::Error);
            QVERIFY(entry.explanation.contains(QStringLiteral("歧义")));
            QVERIFY(!entry.canCompareAsText());
        }
        QVERIFY(!result.complete);
        options.nameCaseSensitivity = Qt::CaseSensitive;
        result = Folder::compare(pair.left, pair.right, options, nullptr, {}, &fs);
        QCOMPARE(findEntry(result, "NAME.txt")->status, Folder::Status::LeftOnly);
        QCOMPARE(findEntry(result, "name.txt")->status, Folder::Status::Same);
    }

    void literalRelativePathDisplayFilterPreservesScanAndExactSelection_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("duplicate-basenames-case-and-relative-unicode-path") << 0;
        QTest::newRow("literal-brackets-star-and-meaningful-spaces") << 1;
        QTest::newRow("path-and-current-status-filter") << 2;
        QTest::newRow("scan-excluded-context-and-reset") << 3;
        QTest::newRow("matching-differences-navigation-expand-and-select") << 4;
        QTest::newRow("prior-hidden-selection-cannot-compare-another-file") << 5;
        QTest::newRow("path-and-hide-empty-directory") << 6;
        QTest::newRow("existing-status-and-reset-control") << 7;
    }

    void literalRelativePathDisplayFilterPreservesScanAndExactSelection()
    {
        QFETCH(int, mode);
        Pair pair;
        QVERIFY(pair.temp.isValid());
        const QString lab = QStringLiteral("lab/深层");
        const QString other = QStringLiteral("other/深层");
        const QString leftDuplicate = lab + QStringLiteral("/duplicate.txt");
        const QString rightDuplicate = other + QStringLiteral("/duplicate.txt");
        const QString spaced = lab + QStringLiteral("/needle  two spaces.txt");
        const QString noSpaces = lab + QStringLiteral("/needle-two-spaces.txt");
        const QString bracket = lab + QStringLiteral("/literal[x].txt");
        const QString noBracket = lab + QStringLiteral("/literalX.txt");
        const QString star = lab + QStringLiteral("/literal[x]*.txt");
        const QString masked = lab + QStringLiteral("/masked.bin");
        const QString leftOnly = lab + QStringLiteral("/left only.txt");
        const QString rightOnly = other + QStringLiteral("/right only.txt");
        const QString empty = QStringLiteral("empty-branch");
        const auto both = [&](const QString &path, const QByteArray &a, const QByteArray &b) {
            return writeFile(pair.left + QLatin1Char('/') + path, a)
                && writeFile(pair.right + QLatin1Char('/') + path, b);
        };
        QVERIFY(both(leftDuplicate, "left duplicate", "changed left duplicate"));
        QVERIFY(both(rightDuplicate, "same duplicate", "same duplicate"));
        QVERIFY(both(spaced, "old", "new with spaces"));
        QVERIFY(both(noSpaces, "old", "changed no spaces"));
        QVERIFY(both(bracket, "old", "changed bracket"));
        QVERIFY(both(noBracket, "old", "changed ordinary"));
#ifndef Q_OS_WIN
        // A literal star is an ordinary POSIX filename character, but a
        // Windows native file cannot contain it. On Windows the same raw
        // path query must still NOT act as a wildcard.
        QVERIFY(both(star, "old star", "changed star"));
#endif
        QVERIFY(both(masked, "excluded old", "excluded new"));
        QVERIFY(writeFile(pair.left + QLatin1Char('/') + leftOnly, "left only bytes"));
        QVERIFY(writeFile(pair.right + QLatin1Char('/') + rightOnly, "right only bytes"));
        QVERIFY(both(QStringLiteral("root-diff.txt"), "old root", "changed root"));
        QVERIFY(both(QStringLiteral("quiet/unchanged.txt"), "same", "same"));
        QVERIFY(QDir().mkpath(pair.left + QLatin1Char('/') + empty));
        QVERIFY(QDir().mkpath(pair.right + QLatin1Char('/') + empty));

        const auto snapshot = [](const QString &root, QMap<QString, QByteArray> &bytes) {
            bytes.clear();
            QDirIterator it(root, QDir::NoDotAndDotDot | QDir::Dirs | QDir::Files,
                            QDirIterator::Subdirectories);
            while (it.hasNext()) {
                it.next();
                const QString relative = QDir(root).relativeFilePath(it.filePath());
                if (it.fileInfo().isDir()) {
                    bytes.insert(QStringLiteral("D:") + relative, QByteArray());
                } else {
                    QFile file(it.filePath());
                    if (!file.open(QIODevice::ReadOnly)) return false;
                    bytes.insert(QStringLiteral("F:") + relative, file.readAll());
                }
            }
            return true;
        };
        QMap<QString, QByteArray> originalLeft, originalRight;
        QVERIFY(snapshot(pair.left, originalLeft) && snapshot(pair.right, originalRight));

        Folder::Options options;
        options.compareTimestamps = false;
        options.compareContent = true;
        options.scanMaskDeclaration = mode == 6 ? QString() : QStringLiteral("*.txt");
        FolderCompareSession session(pair.left, pair.right);
        QVERIFY(session.setComparisonOptions(options));
        std::unique_ptr<QWidget> widget(session.createWidget());
        widget->resize(qMax(1650, widget->minimumSizeHint().width() + 80), 780);
        widget->show();
        widget->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(widget.get()));
        QSignalSpy finished(&session, &FolderCompareSession::scanFinished);
        QVERIFY(session.open());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!session.isScanning(), 5000);
        QVERIFY(session.result().complete && !session.result().cancelled);
        QVERIFY(!session.isDirty() && !session.canSave());
        auto *view = session.view();
        auto *left = view->leftTree();
        auto *right = view->rightTree();
        auto *model = left->model();
        QVERIFY(right->model() == model);
        const auto *changed = findEntry(session.result(), leftDuplicate);
        const auto *same = findEntry(session.result(), rightDuplicate);
        const auto *excluded = findEntry(session.result(), masked);
        QVERIFY(changed && same && excluded);
        QCOMPARE(changed->status, Folder::Status::Different);
        QCOMPARE(same->status, Folder::Status::Same);
        QCOMPARE(excluded->inComparison(), mode == 6);
        const auto *orphanLeft = findEntry(session.result(), leftOnly);
        const auto *orphanRight = findEntry(session.result(), rightOnly);
        QVERIFY(orphanLeft && orphanRight);
        QCOMPARE(orphanLeft->status, Folder::Status::LeftOnly);
        QCOMPARE(orphanRight->status, Folder::Status::RightOnly);
        auto *status = view->findChild<QComboBox *>(QStringLiteral("folderStatusFilter"));
        auto *hideExcluded = view->findChild<QCheckBox *>(QStringLiteral("folderHideExcluded"));
        auto *hideEmpty = view->findChild<QCheckBox *>(QStringLiteral("folderHideEmpty"));
        auto *reset = view->findChild<QPushButton *>(QStringLiteral("folderResetDisplay"));
        auto *expandDifferences = view->findChild<QPushButton *>(QStringLiteral("folderExpandDifferences"));
        auto *next = view->findChild<QPushButton *>(QStringLiteral("folderNextDifference"));
        auto *selectDifferences = view->findChild<QPushButton *>(QStringLiteral("folderSelectDifferences"));
        auto *compareSelected = view->findChild<QPushButton *>(QStringLiteral("folderCompareSelectedFiles"));
        QVERIFY(status && hideExcluded && hideEmpty && reset && expandDifferences && next && selectDifferences && compareSelected);

        const auto pathIndex = [&](const QString &path) {
            QModelIndex parent;
            QString accumulated;
            for (const auto &part : path.split(QLatin1Char('/'))) {
                if (!accumulated.isEmpty()) accumulated += QLatin1Char('/');
                accumulated += part;
                QModelIndex found;
                for (int row = 0; row < model->rowCount(parent); ++row) {
                    const auto candidate = model->index(row, 0, parent);
                    if (candidate.data(Qt::UserRole + 1).toString() == accumulated) {
                        found = candidate; break;
                    }
                }
                if (!found.isValid()) return QModelIndex();
                parent = found;
            }
            return parent;
        };
        const auto paths = [&] {
            QSet<QString> result;
            std::function<void(const QModelIndex &)> visit = [&](const QModelIndex &parent) {
                for (int row = 0; row < model->rowCount(parent); ++row) {
                    const auto index = model->index(row, 0, parent);
                    result.insert(index.data(Qt::UserRole + 1).toString());
                    visit(index);
                }
            };
            visit({}); return result;
        };
        const auto withAncestors = [](const QStringList &matches) {
            QSet<QString> result;
            for (QString path : matches) {
                while (!path.isEmpty()) {
                    result.insert(path);
                    const int slash = path.lastIndexOf(QLatin1Char('/'));
                    if (slash < 0) break;
                    path = path.left(slash);
                }
            }
            return result;
        };
        const auto selectedPaths = [](QTreeView *tree) {
            QSet<QString> result;
            for (const auto &index : tree->selectionModel()->selectedRows())
                result.insert(index.data(Qt::UserRole + 1).toString());
            return result;
        };
        const auto nativeHit = [&](QWidget *control, const QPoint &pos) {
            if (!control || !control->isVisible() || !control->isEnabled()
                || !control->rect().contains(pos)) return false;
            const QPoint globalInOwner = control->mapTo(widget.get(), pos);
            QWidget *hit = widget->childAt(globalInOwner);
            return widget->rect().contains(globalInOwner) && hit
                && (hit == control || control->isAncestorOf(hit))
                && control->visibleRegion().contains(pos);
        };
        const auto nativeButton = [&](QPushButton *button) {
            if (!button || !nativeHit(button, button->rect().center())) return false;
            QTest::mouseClick(button, Qt::LeftButton, Qt::NoModifier, button->rect().center());
            QApplication::processEvents(); return true;
        };
        const auto nativeCheck = [&](QCheckBox *check, bool desired) {
            if (check->isChecked() == desired) return true;
            QStyleOptionButton style;
            style.initFrom(check);
            const QRect indicator = check->style()->subElementRect(QStyle::SE_CheckBoxIndicator, &style, check);
            if (indicator.isEmpty() || !nativeHit(check, indicator.center())) return false;
            QTest::mouseClick(check, Qt::LeftButton, Qt::NoModifier, indicator.center());
            QApplication::processEvents(); return check->isChecked() == desired;
        };
        const auto nativeStatus = [&](int desired) {
            const int target = status->findData(desired);
            if (target < 0 || !status->isVisible() || !status->isEnabled()) return false;
            status->setFocus(Qt::TabFocusReason);
            QApplication::processEvents();
            if (!status->hasFocus()) return false;
            // Closed native keyboard selection, no popup click-suppression
            // race and no direct setter for the actual filter.
            QTest::keyClick(status, Qt::Key_Home);
            for (int row = 0; row < target; ++row) QTest::keyClick(status, Qt::Key_Down);
            QApplication::processEvents();
            return status->currentData().toInt() == desired;
        };
        const auto buttonNamed = [&](const QString &label) -> QPushButton * {
            for (auto *button : view->findChildren<QPushButton *>())
                if (button->text() == label) return button;
            return nullptr;
        };
        const auto clickRow = [&](QTreeView *tree, const QString &path) {
            auto index = pathIndex(path);
            if (!index.isValid()) return false;
            if (tree == right) index = index.siblingAtColumn(4);
            tree->scrollTo(index, QAbstractItemView::EnsureVisible);
            QApplication::processEvents();
            const QRect hit = tree->visualRect(index).intersected(tree->viewport()->rect());
            if (hit.isEmpty() || tree->indexAt(hit.center()) != index) return false;
            QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, hit.center());
            QApplication::processEvents();
            return tree->currentIndex() == index;
        };
        auto *collapse = buttonNamed(QStringLiteral("折叠全部"));
        auto *expand = buttonNamed(QStringLiteral("展开全部"));
        QVERIFY(collapse && expand);
        const auto beforeViewOptions = view->options();
        const auto beforeSessionOptions = session.comparisonOptions();
        const auto beforeResultOptions = session.resultOptions();
        const int beforeRows = session.result().entries.size();
        QSignalSpy scans(view, &FolderCompareView::rescanRequested);
        QSignalSpy compare(view, &FolderCompareView::compareRequested);
        QSignalSpy opened(view, &FolderCompareView::compareFilesRequested);
        QSignalSpy resets(model, &QAbstractItemModel::modelReset);
        int explicitOpens = 0;
        const auto countIsCurrent = [&] {
            const QString expected = QStringLiteral("显示 %1 / 共 %2").arg(paths().size()).arg(beforeRows);
            for (auto *label : view->findChildren<QLabel *>())
                if (label->text().contains(expected)) return true;
            return false;
        };

        QVERIFY(pathIndex(leftDuplicate).isValid() && pathIndex(rightDuplicate).isValid());
        QVERIFY(nativeButton(collapse));
        QVERIFY(!left->isExpanded(pathIndex(QStringLiteral("lab"))) && !right->isExpanded(pathIndex(QStringLiteral("other"))));
        if (mode == 7) {
            // Genuine old positive control: the native status filter and
            // Reset Display remain functional without any new search.
            QVERIFY(nativeStatus(int(Folder::Status::Different)));
            QVERIFY(pathIndex(leftDuplicate).isValid() && !pathIndex(rightDuplicate).isValid());
            QVERIFY(view->visibleDifferenceCount() > 0 && countIsCurrent());
            QVERIFY(nativeButton(reset));
            QVERIFY(pathIndex(leftDuplicate).isValid() && pathIndex(rightDuplicate).isValid());
            QCOMPARE(status->currentData().toInt(), -1);
        } else {
            auto *pathFilter = view->findChild<QLineEdit *>(QStringLiteral("folderPathFilter"));
            QVERIFY2(pathFilter, "Missing native relative-path display search control");
            QVERIFY(pathFilter->isClearButtonEnabled() && pathFilter->text().isEmpty());
            const auto query = [&](const QString &text) {
                if (!nativeHit(pathFilter, pathFilter->rect().center())) return false;
                QTest::mouseClick(pathFilter, Qt::LeftButton, Qt::NoModifier, pathFilter->rect().center());
                QApplication::processEvents();
                if (!pathFilter->hasFocus()) return false;
                QTest::keySequence(pathFilter, QKeySequence::SelectAll);
                if (text.isEmpty()) {
                    QTest::keyClick(pathFilter, Qt::Key_Backspace);
                } else {
                    // The actual native line edit paste path permits raw
                    // Unicode and spaces; Qt5 keyClicks is ASCII-only.
                    QApplication::clipboard()->setText(text);
                    QTest::keySequence(pathFilter, QKeySequence::Paste);
                }
                QApplication::processEvents();
                return pathFilter->text() == text;
            };
            if (mode == 0) {
                QVERIFY(query(QStringLiteral("DuPLiCaTe.TxT")));
                QVERIFY(paths() == withAncestors({leftDuplicate, rightDuplicate}));
                QCOMPARE(view->visibleDifferenceCount(), 1);
                QVERIFY(countIsCurrent());
                // Context ancestors survive but search alone does not expand.
                QVERIFY(!left->isExpanded(pathIndex(QStringLiteral("lab")))
                        && !right->isExpanded(pathIndex(QStringLiteral("other"))));
                QVERIFY(query(QStringLiteral("LAB/深层/DUPLICATE")));
                QVERIFY(paths() == withAncestors({leftDuplicate}));
                QCOMPARE(view->visibleDifferenceCount(), 1);
                QVERIFY(query(pair.left)); // absolute source root is not a relative path
                QVERIFY(paths().isEmpty() && view->visibleDifferenceCount() == 0 && countIsCurrent());
                QVERIFY(query(QString()));
                QVERIFY(pathIndex(leftDuplicate).isValid() && pathIndex(rightDuplicate).isValid());
            } else if (mode == 1) {
                QStringList brackets{bracket};
#ifndef Q_OS_WIN
                brackets.append(star);
#endif
                QVERIFY(query(QStringLiteral("[x]")));
                QVERIFY(paths() == withAncestors(brackets));
                QVERIFY(!pathIndex(noBracket).isValid());
                QVERIFY(query(QStringLiteral("[x]*")));
#ifdef Q_OS_WIN
                QVERIFY(paths().isEmpty());
#else
                QVERIFY(paths() == withAncestors({star}));
#endif
                QVERIFY(query(QStringLiteral("  ")));
                QVERIFY(paths() == withAncestors({spaced}));
                QVERIFY(!pathIndex(noSpaces).isValid());
                QVERIFY(query(QStringLiteral("needle  two")));
                QVERIFY(paths() == withAncestors({spaced}));
                QVERIFY(query(QStringLiteral("needle  two ")));
                QVERIFY(paths() == withAncestors({spaced}));
                QVERIFY(query(QStringLiteral("two spaces ")));
                QVERIFY(paths().isEmpty()); // meaningful trailing query space, not trim()
            } else if (mode == 2) {
                QVERIFY(query(QStringLiteral("duplicate")));
                QVERIFY(nativeStatus(int(Folder::Status::Different)));
                QVERIFY(paths() == withAncestors({leftDuplicate}));
                QCOMPARE(view->visibleDifferenceCount(), 1);
                QVERIFY(nativeStatus(int(Folder::Status::Same)));
                QVERIFY(paths() == withAncestors({rightDuplicate}));
                QCOMPARE(view->visibleDifferenceCount(), 0);
                const QPersistentModelIndex previousLeft(left->currentIndex()), previousRight(right->currentIndex());
                const auto priorLeft = selectedPaths(left), priorRight = selectedPaths(right);
                QVERIFY(nativeButton(next));
                QVERIFY(session.statusText().contains(QStringLiteral("没有差异")));
                QVERIFY(left->currentIndex() == QModelIndex(previousLeft) && right->currentIndex() == QModelIndex(previousRight));
                QVERIFY(selectedPaths(left) == priorLeft && selectedPaths(right) == priorRight);
                QVERIFY(countIsCurrent());
            } else if (mode == 3) {
                QVERIFY(hideExcluded->isChecked());
                QVERIFY(query(QStringLiteral("masked.bin")));
                QVERIFY(paths().isEmpty());
                QVERIFY(nativeCheck(hideExcluded, false));
                QVERIFY(paths() == withAncestors({masked}));
                QCOMPARE(view->visibleDifferenceCount(), 0);
                QVERIFY(nativeButton(expand));
                QVERIFY(clickRow(left, masked) && clickRow(right, masked));
                QVERIFY(!compareSelected->isEnabled() && opened.isEmpty());
                QVERIFY(nativeButton(reset));
                QVERIFY(pathFilter->text().isEmpty());
                QCOMPARE(status->currentData().toInt(), -1);
                QVERIFY(!hideExcluded->isChecked() && !hideEmpty->isChecked());
                QVERIFY(pathIndex(masked).isValid() && pathIndex(rightDuplicate).isValid());
                QCOMPARE(paths().size(), beforeRows);
            } else if (mode == 4) {
                QVERIFY(query(QStringLiteral("duplicate")));
                QVERIFY(paths() == withAncestors({leftDuplicate, rightDuplicate}));
                const auto labRoot = pathIndex(QStringLiteral("lab"));
                const auto otherRoot = pathIndex(QStringLiteral("other"));
                QVERIFY(labRoot.isValid() && otherRoot.isValid());
                QVERIFY(!left->isExpanded(labRoot) && !right->isExpanded(otherRoot));
                const auto beforeLeft = selectedPaths(left), beforeRight = selectedPaths(right);
                QVERIFY(nativeButton(expandDifferences));
                QVERIFY(left->isExpanded(labRoot) && right->isExpanded(labRoot));
                QVERIFY(left->isExpanded(pathIndex(lab)) && right->isExpanded(pathIndex(lab)));
                QVERIFY(!left->isExpanded(otherRoot) && !right->isExpanded(otherRoot));
                QVERIFY(selectedPaths(left) == beforeLeft && selectedPaths(right) == beforeRight);
                QVERIFY(clickRow(left, QStringLiteral("lab")));
                QVERIFY(nativeButton(next));
                QCOMPARE(left->currentIndex().data(Qt::UserRole + 1).toString(), leftDuplicate);
                QVERIFY(selectedPaths(left) == QSet<QString>{leftDuplicate});
                QVERIFY(clickRow(right, QStringLiteral("other")));
                QVERIFY(nativeButton(selectDifferences));
                QVERIFY(selectedPaths(right) == QSet<QString>{leftDuplicate});
                QVERIFY(selectedPaths(left) == QSet<QString>{leftDuplicate});
                QCOMPARE(view->visibleDifferenceCount(), 1);
            } else if (mode == 5) {
                right->sortByColumn(4, Qt::DescendingOrder);
                QApplication::processEvents();
                QVERIFY(nativeButton(expand));
                QVERIFY(clickRow(left, leftDuplicate) && clickRow(right, rightDuplicate));
                QVERIFY(compareSelected->isEnabled());
                QVERIFY(selectedPaths(left) == QSet<QString>{leftDuplicate});
                QVERIFY(selectedPaths(right) == QSet<QString>{rightDuplicate});
                QVERIFY(query(QStringLiteral("duplicate")));
                QVERIFY(selectedPaths(left) == QSet<QString>{leftDuplicate});
                QVERIFY(selectedPaths(right) == QSet<QString>{rightDuplicate});
                QVERIFY(compareSelected->isEnabled());
                QVERIFY(query(QStringLiteral("LAB/深层/DUPLICATE")));
                QVERIFY(paths() == withAncestors({leftDuplicate}));
                QVERIFY(selectedPaths(left) == QSet<QString>{leftDuplicate});
                QVERIFY(selectedPaths(right).isEmpty());
                QVERIFY(!compareSelected->isEnabled() && opened.isEmpty());
                QVERIFY(query(QString()));
                QVERIFY(pathIndex(rightDuplicate).isValid());
                QVERIFY(selectedPaths(right).isEmpty() && !compareSelected->isEnabled());
                QVERIFY(clickRow(right, rightDuplicate)); // deliberate new selection
                QVERIFY(compareSelected->isEnabled());
                QVERIFY(nativeButton(compareSelected));
                QCOMPARE(opened.count(), 1);
                QCOMPARE(QDir::fromNativeSeparators(opened.at(0).at(0).toString()), pair.left + QLatin1Char('/') + leftDuplicate);
                QCOMPARE(QDir::fromNativeSeparators(opened.at(0).at(1).toString()), pair.right + QLatin1Char('/') + rightDuplicate);
                explicitOpens = 1;
            } else if (mode == 6) {
                QVERIFY(query(empty));
                QVERIFY(paths() == withAncestors({empty}));
                QVERIFY(nativeCheck(hideEmpty, true));
                QVERIFY(paths().isEmpty());
                QVERIFY(nativeCheck(hideEmpty, false));
                QVERIFY(paths() == withAncestors({empty}));
                QCOMPARE(view->visibleDifferenceCount(), 0);
                QVERIFY(nativeButton(reset));
                QVERIFY(pathFilter->text().isEmpty() && pathIndex(empty).isValid());
            }
            QVERIFY(countIsCurrent());
        }
        QMap<QString, QByteArray> afterLeft, afterRight;
        QVERIFY(snapshot(pair.left, afterLeft) && snapshot(pair.right, afterRight));
        QVERIFY(afterLeft == originalLeft && afterRight == originalRight);
        QCOMPARE(finished.count(), 1);
        QVERIFY(!session.isScanning() && !session.isDirty() && !session.canSave());
        QCOMPARE(session.result().entries.size(), beforeRows);
        QVERIFY(sameOptions(view->options(), beforeViewOptions));
        QVERIFY(sameOptions(session.comparisonOptions(), beforeSessionOptions));
        QVERIFY(sameOptions(session.resultOptions(), beforeResultOptions));
        QCOMPARE(view->findChild<QPlainTextEdit *>(QStringLiteral("folderScanMask"))->toPlainText(), options.scanMaskDeclaration);
        QVERIFY(scans.isEmpty() && compare.isEmpty() && resets.isEmpty());
        QCOMPARE(opened.count(), explicitOpens);
    }

    void displayFiltersDoNotChangeComparisonScope()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/src/keep.txt", "same"));
        QVERIFY(writeFile(pair.right + "/src/keep.txt", "same"));
        QVERIFY(writeFile(pair.left + "/src/ignored.bin", "aaa"));
        QVERIFY(writeFile(pair.right + "/src/ignored.bin", "bbb"));
        Folder::Options options;
        options.scanMaskDeclaration = QStringLiteral("*.txt");
        FolderCompareSession session(pair.left, pair.right);
        QVERIFY(session.setComparisonOptions(options));
        std::unique_ptr<QWidget> widget(session.createWidget());
        QSignalSpy finished(&session, &FolderCompareSession::scanFinished);
        QVERIFY(session.open());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        auto *view = session.view();
        auto *model = view->leftTree()->model();
        QVERIFY(indexNamed(model, "src").isValid());
        QVERIFY(indexNamed(model, "keep.txt").isValid());
        QVERIFY(!indexNamed(model, "ignored.bin").isValid());
        QCOMPARE(session.result().entries.size(), 3);
        view->resetDisplayFilters();
        QVERIFY(indexNamed(model, "ignored.bin").isValid());
        QCOMPARE(session.result().entries.size(), 3);
        QCOMPARE(finished.count(), 1);
        QCOMPARE(view->options().scanMaskDeclaration, options.scanMaskDeclaration);
        QCOMPARE(view->visibleDifferenceCount(), 0); // Excluded content isn't a difference.
        QVERIFY(widget->findChild<QPushButton *>(QStringLiteral("folderRefresh"))->shortcut().isEmpty());
        view->findChild<QPlainTextEdit *>(QStringLiteral("folderScanMask"))->setPlainText(QStringLiteral("["));
        QString error;
        QVERIFY(!session.reload(&error));
        QVERIFY(!error.isEmpty());
        QCOMPARE(finished.count(), 1);
        QCOMPARE(session.result().entries.size(), 3);
    }

    void differenceNavigationAndSelectionRespectDisplayFilters()
    {
        Pair pair;
        for (const QString &name : {QStringLiteral("a.txt"), QStringLiteral("b.txt"),
                                   QStringLiteral("sub/c.txt"), QStringLiteral("sub/d.txt")}) {
            QVERIFY(writeFile(pair.left + "/" + name, "same"));
            QVERIFY(writeFile(pair.right + "/" + name,
                              name == "b.txt" || name == "sub/c.txt" ? "DIFF" : "same"));
        }
        QVERIFY(writeFile(pair.left + "/z.txt", "left only"));
        FolderCompareSession session(pair.left, pair.right);
        std::unique_ptr<QWidget> widget(session.createWidget());
        widget->resize(1380, 650);
        widget->show();
        QSignalSpy finished(&session, &FolderCompareSession::scanFinished);
        QVERIFY(session.open());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        auto *view = session.view();
        auto *tree = view->leftTree();
        tree->setFocus();
        QTest::qWait(10);
        QCOMPARE(view->visibleDifferenceCount(), 3);
        session.firstDifference();
        QCOMPARE(tree->currentIndex().data().toString(), QStringLiteral("b.txt"));
        session.nextDifference();
        QCOMPARE(tree->currentIndex().data().toString(), QStringLiteral("c.txt"));
        QVERIFY(tree->isExpanded(tree->currentIndex().parent()));
        session.nextDifference();
        QCOMPARE(tree->currentIndex().data().toString(), QStringLiteral("z.txt"));
        session.nextDifference();
        QCOMPARE(tree->currentIndex().data().toString(), QStringLiteral("z.txt"));
        session.previousDifference();
        QCOMPARE(tree->currentIndex().data().toString(), QStringLiteral("c.txt"));
        auto *filter = view->findChild<QComboBox *>(QStringLiteral("folderStatusFilter"));
        filter->setCurrentIndex(filter->findData(int(Folder::Status::Different)));
        QCOMPARE(view->visibleDifferenceCount(), 2);
        view->rightTree()->setFocus();
        QTest::qWait(10);
        session.selectAllDifferences();
        QCOMPARE(view->rightTree()->selectionModel()->selectedRows().size(), 2);
        QCOMPARE(tree->selectionModel()->selectedRows().size(), 1); // Independent side selections.
        session.lastDifference();
        QCOMPARE(view->rightTree()->currentIndex().data().toString(), QStringLiteral("c.txt"));
        filter->setCurrentIndex(filter->findData(int(Folder::Status::Same)));
        QCOMPARE(view->visibleDifferenceCount(), 0);
        session.nextDifference();
        QVERIFY(session.statusText().contains(QStringLiteral("没有差异")));
        QCOMPARE(finished.count(), 1);
    }

    void expandDifferencesOnlyRevealsFilteredAncestors_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("all-difference-ancestors") << 0;
        QTest::newRow("different-filter") << 1;
        QTest::newRow("left-only-filter") << 2;
        QTest::newRow("preserve-user-expanded-branch") << 3;
        QTest::newRow("same-filter-no-differences") << 4;
        QTest::newRow("existing-expand-collapse-selection-control") << 5;
        QTest::newRow("nonrecursive-root-stops-only") << 6;
    }

    void expandDifferencesOnlyRevealsFilteredAncestors()
    {
        QFETCH(int, mode);
        Pair pair;
        const QMap<QString, QByteArray> common = {
            {QStringLiteral("anchor-a.txt"), "same anchor a"},
            {QStringLiteral("anchor-b.txt"), "same anchor b"},
            {QStringLiteral("chg/inner/deep/same-in-changes.txt"), "same"},
            {QStringLiteral("same/quiet/identical.txt"), "same branch"},
            {QStringLiteral("manual/keep-open/retained.txt"), "independent selection"}
        };
        for (auto it = common.cbegin(); it != common.cend(); ++it) {
            QVERIFY(writeFile(pair.left + "/" + it.key(), it.value()));
            QVERIFY(writeFile(pair.right + "/" + it.key(), it.value()));
        }
        const QStringList changed = {
            QStringLiteral("chg/inner/deep/one.txt"),
            QStringLiteral("chg/inner/deep/two.txt"),
            QStringLiteral("root-change.txt")
        };
        for (const auto &name : changed) {
            QVERIFY(writeFile(pair.left + "/" + name, "old"));
            QVERIFY(writeFile(pair.right + "/" + name, "different content"));
        }
        QVERIFY(writeFile(pair.left + "/left-only/deep-left/orphan-left.txt", "left"));
        QVERIFY(writeFile(pair.left + "/loose-left.txt", "another left"));
        QVERIFY(writeFile(pair.right + "/right-only/deep-right/orphan-right.txt", "right"));
        QVERIFY(writeFile(pair.left + "/excluded/not-compared.bin", "old bin"));
        QVERIFY(writeFile(pair.right + "/excluded/not-compared.bin", "new bin larger"));
        QVERIFY(QDir().mkpath(pair.left + "/empty-left"));

        // Record the complete ordinary fixture tree, including folders and
        // absence on the opposite side, not just one representative file.
        const auto snapshot = [](const QString &root, QMap<QString, QByteArray> &bytes) {
            bytes.clear();
            QDirIterator it(root, QDir::NoDotAndDotDot | QDir::Dirs | QDir::Files,
                            QDirIterator::Subdirectories);
            while (it.hasNext()) {
                it.next();
                const QString relative = QDir(root).relativeFilePath(it.filePath());
                if (it.fileInfo().isDir()) {
                    bytes.insert(QStringLiteral("D:") + relative, QByteArray());
                } else {
                    QFile file(it.filePath());
                    if (!file.open(QIODevice::ReadOnly)) return false;
                    bytes.insert(QStringLiteral("F:") + relative, file.readAll());
                }
            }
            return true;
        };
        QMap<QString, QByteArray> originalLeft, originalRight;
        QVERIFY(snapshot(pair.left, originalLeft) && snapshot(pair.right, originalRight));

        Folder::Options options;
        options.compareTimestamps = false;
        options.compareContent = true;
        options.scanMaskDeclaration = mode == 6 ? QString() : QStringLiteral("*.txt");
        options.recursive = mode != 6;
        FolderCompareSession session(pair.left, pair.right);
        QVERIFY(session.setComparisonOptions(options));
        std::unique_ptr<QWidget> widget(session.createWidget());
        widget->resize(qMax(1650, widget->minimumSizeHint().width() + 80), 780);
        widget->show();
        QSignalSpy finished(&session, &FolderCompareSession::scanFinished);
        QVERIFY(session.open());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!session.isScanning(), 5000);
        QVERIFY(!session.isDirty() && !session.canSave());
        QVERIFY(!session.result().cancelled);
        // Not visiting child directories is an intentional incomplete scan,
        // not an error or permission issue. This mode must not change scope.
        QCOMPARE(session.result().complete, mode != 6);
        auto *view = session.view();
        auto *left = view->leftTree();
        auto *right = view->rightTree();
        auto *model = left->model();
        QCOMPARE(right->model(), model);
        auto *filter = view->findChild<QComboBox *>(QStringLiteral("folderStatusFilter"));
        auto *hideExcluded = view->findChild<QCheckBox *>(QStringLiteral("folderHideExcluded"));
        QVERIFY(filter && hideExcluded);
        hideExcluded->setChecked(false);
        QVERIFY(!hideExcluded->isChecked());
        if (mode == 1) filter->setCurrentIndex(filter->findData(int(Folder::Status::Different)));
        if (mode == 2) filter->setCurrentIndex(filter->findData(int(Folder::Status::LeftOnly)));
        if (mode == 4) filter->setCurrentIndex(filter->findData(int(Folder::Status::Same)));
        const int appliedFilter = filter->currentData().toInt();
        const int expectedFilter = mode == 1 ? int(Folder::Status::Different)
            : mode == 2 ? int(Folder::Status::LeftOnly)
            : mode == 4 ? int(Folder::Status::Same) : -1;
        QCOMPARE(appliedFilter, expectedFilter);
        left->sortByColumn(0, Qt::DescendingOrder);
        QApplication::processEvents();

        // Exactly one published scan, with real comparison evidence, even
        // if the display filter hides some entries. No synthetic result rows.
        const auto *rootDiff = findEntry(session.result(), QStringLiteral("root-change.txt"));
        const auto *loose = findEntry(session.result(), QStringLiteral("loose-left.txt"));
        QVERIFY(rootDiff && loose);
        QCOMPARE(rootDiff->status, Folder::Status::Different);
        QCOMPARE(loose->status, Folder::Status::LeftOnly);
        if (mode != 6) {
            const auto *deep = findEntry(session.result(), QStringLiteral("chg/inner/deep/one.txt"));
            const auto *orphan = findEntry(session.result(), QStringLiteral("right-only/deep-right/orphan-right.txt"));
            const auto *excluded = findEntry(session.result(), QStringLiteral("excluded/not-compared.bin"));
            QVERIFY(deep && orphan && excluded);
            QCOMPARE(deep->status, Folder::Status::Different);
            QCOMPARE(orphan->status, Folder::Status::RightOnly);
            QVERIFY(!excluded->inComparison());
        } else {
            QVERIFY(!findEntry(session.result(), QStringLiteral("chg/inner/deep/one.txt")));
            QVERIFY(!findEntry(session.result(), QStringLiteral("right-only/deep-right/orphan-right.txt")));
        }

        // Use stable raw relative paths, not the displayed left/right name
        // (a missing-side name is rendered as an em dash).
        const auto pathIndex = [&](const QString &path) {
            const QStringList parts = path.split(QLatin1Char('/'));
            QModelIndex parent;
            QString accumulated;
            for (const auto &part : parts) {
                if (!accumulated.isEmpty()) accumulated += QLatin1Char('/');
                accumulated += part;
                QModelIndex next;
                for (int row = 0; row < model->rowCount(parent); ++row) {
                    const auto candidate = model->index(row, 0, parent);
                    if (candidate.data(Qt::UserRole + 1).toString() == accumulated) {
                        next = candidate;
                        break;
                    }
                }
                if (!next.isValid()) return QModelIndex();
                parent = next;
            }
            return parent;
        };
        const auto expandedPaths = [&](QTreeView *tree) {
            QSet<QString> paths;
            std::function<void(const QModelIndex &)> visit = [&](const QModelIndex &parent) {
                for (int row = 0; row < model->rowCount(parent); ++row) {
                    const auto index = model->index(row, 0, parent);
                    if (tree->isExpanded(index))
                        paths.insert(index.data(Qt::UserRole + 1).toString());
                    visit(index);
                }
            };
            visit({});
            return paths;
        };
        const auto selectedPaths = [](QTreeView *tree) {
            QSet<QString> paths;
            for (const auto &index : tree->selectionModel()->selectedRows())
                paths.insert(index.data(Qt::UserRole + 1).toString());
            return paths;
        };
        const auto nativeButton = [&](QPushButton *button) {
            if (!button || !button->isVisible() || !button->isEnabled() || button->rect().isEmpty())
                return false;
            const QPoint point = button->mapTo(widget.get(), button->rect().center());
            if (widget->childAt(point) != button) return false;
            QTest::mouseClick(button, Qt::LeftButton, Qt::NoModifier, button->rect().center());
            QApplication::processEvents();
            return true;
        };
        const auto buttonNamedText = [&](const QString &text) -> QPushButton * {
            for (auto *button : view->findChildren<QPushButton *>()) {
                if (button->text() == text) return button;
            }
            return nullptr;
        };
        auto *collapse = buttonNamedText(QStringLiteral("折叠全部"));
        auto *expandAll = buttonNamedText(QStringLiteral("展开全部"));
        QVERIFY2(nativeButton(collapse), "Existing Collapse All must be a genuine visible toolbar hit");
        QVERIFY(expandedPaths(left).isEmpty() && expandedPaths(right).isEmpty());

        // Leave a separately expanded, identical branch alone. It deliberately
        // isn't a target of expand-differences, but is part of user's view.
        if (mode == 3) {
            const auto parent = pathIndex(QStringLiteral("manual"));
            const auto child = pathIndex(QStringLiteral("manual/keep-open"));
            QVERIFY(parent.isValid() && child.isValid());
            left->expand(parent);
            left->expand(child);
            QApplication::processEvents();
            QVERIFY(right->isExpanded(parent) && right->isExpanded(child));
        }
        const auto clickRow = [&](QTreeView *tree, const QString &path, Qt::KeyboardModifiers modifiers) {
            auto index = pathIndex(path);
            if (!index.isValid()) return false;
            if (tree == right) index = index.siblingAtColumn(4);
            if (!index.isValid() || tree->isColumnHidden(index.column())) return false;
            tree->scrollTo(index, QAbstractItemView::EnsureVisible);
            QApplication::processEvents();
            const QRect rect = tree->visualRect(index).intersected(tree->viewport()->rect());
            if (rect.isEmpty() || tree->indexAt(rect.center()) != index) return false;
            QTest::mouseClick(tree->viewport(), Qt::LeftButton, modifiers, rect.center());
            QApplication::processEvents();
            return tree->currentIndex() == index;
        };
        QString first = QStringLiteral("anchor-a.txt");
        QString second = QStringLiteral("anchor-b.txt");
        QString peer = QStringLiteral("anchor-b.txt");
        if (mode == 1) {
            first = QStringLiteral("chg");
            second = QStringLiteral("root-change.txt");
            peer = first;
        } else if (mode == 2) {
            first = QStringLiteral("left-only");
            second = QStringLiteral("loose-left.txt");
            peer = first;
        } else if (mode == 3) {
            second = QStringLiteral("manual/keep-open/retained.txt");
        }
        QVERIFY2(clickRow(left, first, Qt::NoModifier), "Real left source row click");
        QVERIFY2(clickRow(left, second, Qt::ControlModifier), "Real independent Ctrl multiselection");
        QVERIFY2(clickRow(right, peer, Qt::NoModifier), "Real right row click");
        const QSet<QString> leftSelected = {first, second};
        const QSet<QString> rightSelected = {peer};
        QVERIFY(selectedPaths(left) == leftSelected && selectedPaths(right) == rightSelected);
        const QPersistentModelIndex leftCurrent(left->currentIndex());
        const QPersistentModelIndex rightCurrent(right->currentIndex());
        const auto priorExpanded = expandedPaths(left);
        QVERIFY(expandedPaths(right) == priorExpanded);
        const int beforeCount = view->visibleDifferenceCount();
        if (mode == 6) QVERIFY(beforeCount > 0);
        else QCOMPARE(beforeCount, mode == 1 ? 3 : mode == 2 ? 2 : mode == 4 ? 0 : 6);
        const auto beforeViewOptions = view->options();
        const auto beforeSessionOptions = session.comparisonOptions();
        const auto beforeResultOptions = session.resultOptions();
        const int beforeRows = session.result().entries.size();
        const int sortColumn = left->header()->sortIndicatorSection();
        const auto sortOrder = left->header()->sortIndicatorOrder();
        const int peerSortColumn = right->header()->sortIndicatorSection();
        const auto peerSortOrder = right->header()->sortIndicatorOrder();
        QSignalSpy scans(view, &FolderCompareView::rescanRequested);
        QSignalSpy compare(view, &FolderCompareView::compareRequested);
        QSignalSpy openFiles(view, &FolderCompareView::compareFilesRequested);
        QSignalSpy resets(model, &QAbstractItemModel::modelReset);
        const auto unchangedSelection = [&] {
            return leftCurrent.isValid() && rightCurrent.isValid()
                && left->currentIndex() == QModelIndex(leftCurrent)
                && right->currentIndex() == QModelIndex(rightCurrent)
                && selectedPaths(left) == leftSelected && selectedPaths(right) == rightSelected;
        };
        const auto unchangedScope = [&] {
            QMap<QString, QByteArray> afterLeft, afterRight;
            return finished.count() == 1 && !session.isScanning() && !session.isDirty()
                && !session.canSave() && scans.isEmpty() && compare.isEmpty() && openFiles.isEmpty()
                && resets.isEmpty() && session.result().entries.size() == beforeRows
                && sameOptions(view->options(), beforeViewOptions)
                && sameOptions(session.comparisonOptions(), beforeSessionOptions)
                && sameOptions(session.resultOptions(), beforeResultOptions)
                && filter->currentData().toInt() == appliedFilter && !hideExcluded->isChecked()
                && view->visibleDifferenceCount() == beforeCount
                && left->header()->sortIndicatorSection() == sortColumn
                && left->header()->sortIndicatorOrder() == sortOrder
                && right->header()->sortIndicatorSection() == peerSortColumn
                && right->header()->sortIndicatorOrder() == peerSortOrder
                && snapshot(pair.left, afterLeft) && snapshot(pair.right, afterRight)
                && afterLeft == originalLeft && afterRight == originalRight;
        };
        QVERIFY(unchangedSelection() && unchangedScope());

        if (mode == 5) {
            // Real old UI control: prove that ordinary expand/collapse keeps
            // these independent native top-level selections and current rows.
            QVERIFY2(nativeButton(expandAll), "Existing Expand All must be a genuine visible toolbar hit");
            QVERIFY(expandedPaths(left).contains(QStringLiteral("chg/inner/deep")));
            QVERIFY(expandedPaths(left).contains(QStringLiteral("same/quiet")));
            QVERIFY(expandedPaths(left) == expandedPaths(right));
            QVERIFY(unchangedSelection() && unchangedScope());
            QVERIFY(nativeButton(collapse));
            QVERIFY(expandedPaths(left).isEmpty() && expandedPaths(right).isEmpty());
            QVERIFY(unchangedSelection() && unchangedScope());
            return;
        }

        auto *expandDifferences = view->findChild<QPushButton *>(QStringLiteral("folderExpandDifferences"));
        QVERIFY2(expandDifferences, "Missing visible Expand Differences folder toolbar command");
        QVERIFY2(nativeButton(expandDifferences), "Expand Differences must be an actual enabled visible toolbar hit");
        QSet<QString> expected = priorExpanded;
        if (mode == 0 || mode == 1 || mode == 3) {
            expected.insert(QStringLiteral("chg"));
            expected.insert(QStringLiteral("chg/inner"));
            expected.insert(QStringLiteral("chg/inner/deep"));
        }
        if (mode == 0 || mode == 2 || mode == 3) {
            expected.insert(QStringLiteral("left-only"));
            expected.insert(QStringLiteral("left-only/deep-left"));
        }
        if (mode == 0 || mode == 3) {
            expected.insert(QStringLiteral("right-only"));
            expected.insert(QStringLiteral("right-only/deep-right"));
        }
        const auto actualLeft = expandedPaths(left);
        const auto actualRight = expandedPaths(right);
        qInfo() << "expand differences before/expected/actual L/R"
                << priorExpanded << expected << actualLeft << actualRight;
        QVERIFY(actualLeft == expected && actualRight == expected);
        QVERIFY(unchangedSelection() && unchangedScope());
        if (mode == 4)
            QVERIFY(session.statusText().contains(QStringLiteral("没有差异")));
        if (mode == 6) {
            const auto empty = pathIndex(QStringLiteral("empty-left"));
            QVERIFY(empty.isValid() && model->rowCount(empty) == 0);
            QVERIFY(!pathIndex(QStringLiteral("chg/inner/deep/one.txt")).isValid());
            QVERIFY(actualLeft.isEmpty() && actualRight.isEmpty());
        }
        // A second invocation must be idempotent and must not collapse the
        // user's independent expansion, navigate, select or touch files.
        QVERIFY(nativeButton(expandDifferences));
        QVERIFY(expandedPaths(left) == expected && expandedPaths(right) == expected);
        QVERIFY(unchangedSelection() && unchangedScope());
    }

    void compareSelectedFilesUsesExactlyOneRealFilePerPane_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("different-root-names-sorted-filtered") << 0;
        QTest::newRow("different-subdirectories-raw-unicode-paths") << 1;
        QTest::newRow("same-aligned-file-pair") << 2;
        QTest::newRow("missing-selected-side-disabled") << 3;
        QTest::newRow("multiple-selected-rows-disabled") << 4;
        QTest::newRow("directory-selection-disabled") << 5;
        QTest::newRow("displayed-excluded-file-disabled") << 6;
        QTest::newRow("collapsed-selected-child-disabled") << 7;
        QTest::newRow("one-pane-only-disabled") << 8;
        QTest::newRow("ordinary-symbolic-link-disabled") << 9;
        QTest::newRow("filter-removes-selected-files-disabled") << 10;
        QTest::newRow("ordinary-aligned-double-click-control") << 11;
        QTest::newRow("toolbar-collapse-retained-child-and-expand-restoration") << 12;
    }

    void compareSelectedFilesUsesExactlyOneRealFilePerPane()
    {
        QFETCH(int, mode);
        Pair pair;
        const QString oldRoot = QStringLiteral("run old.txt");
        const QString newRoot = QStringLiteral("run new.txt");
        const QString oldNested = QStringLiteral("left nested/测量 old.txt");
        const QString newNested = QStringLiteral("right nested/测量 new.txt");
        const QString common = QStringLiteral("shared.txt");
        QMap<QString, QByteArray> leftFiles = {
            {oldRoot, "old measurement"}, {oldNested, "old nested"},
            {common, "left aligned"}, {QStringLiteral("extra-left.txt"), "extra"},
            {QStringLiteral("excluded.bin"), "excluded left"},
            {QStringLiteral("same-dir/identical.txt"), "same"}
        };
        QMap<QString, QByteArray> rightFiles = {
            {newRoot, "new measurement"}, {newNested, "new nested"},
            {common, "right aligned"}, {QStringLiteral("extra-right.txt"), "extra"},
            {QStringLiteral("excluded.bin"), "excluded right"},
            {QStringLiteral("same-dir/identical.txt"), "same"}
        };
        for (auto it = leftFiles.cbegin(); it != leftFiles.cend(); ++it)
            QVERIFY(writeFile(pair.left + "/" + it.key(), it.value()));
        for (auto it = rightFiles.cbegin(); it != rightFiles.cend(); ++it)
            QVERIFY(writeFile(pair.right + "/" + it.key(), it.value()));
        const QString link = pair.left + QStringLiteral("/ordinary-link.txt");
        if (mode == 9) {
            // Use the established cross-platform fixture helper for a normal
            // local link to another ordinary test file, not external data.
            LQCOMPARE_REQUIRE_PATCH_SYMLINK(pair.left + "/" + oldRoot, link, false);
        }
        const auto originalFilesIntact = [&] {
            for (const auto &side : {qMakePair(pair.left, leftFiles), qMakePair(pair.right, rightFiles)}) {
                for (auto it = side.second.cbegin(); it != side.second.cend(); ++it) {
                    QFile file(side.first + "/" + it.key());
                    if (!file.open(QIODevice::ReadOnly) || file.readAll() != it.value()) return false;
                }
            }
            return mode != 9 || QFileInfo(link).isSymbolicLink();
        };
        Folder::Options options;
        options.compareTimestamps = false;
        options.compareContent = true;
        options.scanMaskDeclaration = QStringLiteral("*.txt");
        FolderCompareSession session(pair.left, pair.right);
        QVERIFY(session.setComparisonOptions(options));
        std::unique_ptr<QWidget> widget(session.createWidget());
        widget->resize(qMax(1650, widget->minimumSizeHint().width() + 80), 780);
        widget->show();
        QSignalSpy finished(&session, &FolderCompareSession::scanFinished);
        QVERIFY(session.open());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!session.isScanning(), 5000);
        QVERIFY(!session.isDirty() && !session.canSave() && session.result().complete);
        auto *view = session.view();
        auto *left = view->leftTree(), *right = view->rightTree();
        auto *model = left->model();
        QCOMPARE(right->model(), model);
        const auto *leftOrphan = findEntry(session.result(), oldRoot);
        const auto *rightOrphan = findEntry(session.result(), newRoot);
        const auto *excluded = findEntry(session.result(), QStringLiteral("excluded.bin"));
        QVERIFY(leftOrphan && rightOrphan && excluded);
        QCOMPARE(leftOrphan->left.kind, Folder::Kind::File);
        QCOMPARE(leftOrphan->right.kind, Folder::Kind::Missing);
        QCOMPARE(rightOrphan->right.kind, Folder::Kind::File);
        QCOMPARE(rightOrphan->left.kind, Folder::Kind::Missing);
        QVERIFY(!excluded->inComparison());
        if (mode == 9) {
            const auto *entry = findEntry(session.result(), QStringLiteral("ordinary-link.txt"));
            QVERIFY(entry);
            QCOMPARE(entry->left.kind, Folder::Kind::SymbolicLink);
        }
        auto *filter = view->findChild<QComboBox *>(QStringLiteral("folderStatusFilter"));
        auto *hideExcluded = view->findChild<QCheckBox *>(QStringLiteral("folderHideExcluded"));
        QVERIFY(filter && hideExcluded);
        if (mode == 0) filter->setCurrentIndex(filter->findData(-2));
        if (mode == 6) hideExcluded->setChecked(false);
        left->sortByColumn(0, Qt::DescendingOrder);
        QApplication::processEvents();

        const auto pathIndex = [&](const QString &path) {
            QModelIndex parent;
            QString accumulated;
            for (const auto &part : path.split(QLatin1Char('/'))) {
                if (!accumulated.isEmpty()) accumulated += QLatin1Char('/');
                accumulated += part;
                QModelIndex next;
                for (int row = 0; row < model->rowCount(parent); ++row) {
                    const auto candidate = model->index(row, 0, parent);
                    if (candidate.data(Qt::UserRole + 1).toString() == accumulated) {
                        next = candidate;
                        break;
                    }
                }
                if (!next.isValid()) return QModelIndex();
                parent = next;
            }
            return parent;
        };
        const auto clickRow = [&](QTreeView *tree, const QString &path,
                                  Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
            auto index = pathIndex(path);
            if (!index.isValid()) return false;
            if (tree == right) index = index.siblingAtColumn(4);
            tree->scrollTo(index, QAbstractItemView::EnsureVisible);
            QApplication::processEvents();
            const QRect hit = tree->visualRect(index).intersected(tree->viewport()->rect());
            if (hit.isEmpty() || tree->indexAt(hit.center()) != index) return false;
            QTest::mouseClick(tree->viewport(), Qt::LeftButton, modifiers, hit.center());
            QApplication::processEvents();
            return tree->currentIndex() == index;
        };
        const auto selectedPaths = [](QTreeView *tree) {
            QSet<QString> paths;
            for (const auto &index : tree->selectionModel()->selectedRows())
                paths.insert(index.data(Qt::UserRole + 1).toString());
            return paths;
        };
        const auto expandedPaths = [&](QTreeView *tree) {
            QSet<QString> paths;
            std::function<void(const QModelIndex &)> visit = [&](const QModelIndex &parent) {
                for (int row = 0; row < model->rowCount(parent); ++row) {
                    const auto child = model->index(row, 0, parent);
                    if (tree->isExpanded(child)) paths.insert(child.data(Qt::UserRole + 1).toString());
                    visit(child);
                }
            };
            visit({});
            return paths;
        };

        // The additive toolbar row uses the other pane's real sort order,
        // matching the independent native Collapse All workflow.
        if (mode == 12) {
            right->sortByColumn(4, Qt::DescendingOrder);
            QApplication::processEvents();
        }
        QString selectedLeft = mode == 1 || mode == 7 || mode == 12 ? oldNested : oldRoot;
        QString selectedRight = mode == 1 ? newNested : newRoot;
        if (mode == 2 || mode == 11) selectedLeft = selectedRight = common;
        if (mode == 3) selectedLeft = newRoot; // row exists, but LEFT side does not
        if (mode == 5) selectedLeft = QStringLiteral("left nested");
        if (mode == 6) selectedLeft = QStringLiteral("excluded.bin");
        if (mode == 9) selectedLeft = QStringLiteral("ordinary-link.txt");
        QVERIFY2(clickRow(left, selectedLeft), "Actual left-pane row selection");
        if (mode == 4)
            QVERIFY2(clickRow(left, QStringLiteral("extra-left.txt"), Qt::ControlModifier),
                     "Actual left-pane Ctrl multi-selection");
        if (mode != 8 && mode != 11)
            QVERIFY2(clickRow(right, selectedRight), "Actual independent right-pane selection");
        const QSet<QString> expectedLeft = mode == 4
            ? QSet<QString>({selectedLeft, QStringLiteral("extra-left.txt")}) : QSet<QString>({selectedLeft});
        QVERIFY(selectedPaths(left) == expectedLeft);
        QVERIFY(selectedPaths(right) == (mode == 8 || mode == 11
            ? QSet<QString>() : QSet<QString>({selectedRight})));
        if (mode == 7) {
            const auto parent = pathIndex(QStringLiteral("left nested"));
            QVERIFY(parent.isValid() && left->isExpanded(parent));
            left->collapse(parent);
            QApplication::processEvents();
            QVERIFY(!left->isExpanded(parent) && !right->isExpanded(parent));
        }
        if (mode == 12) {
            const auto parent = pathIndex(QStringLiteral("left nested"));
            const auto selectedChild = pathIndex(oldNested);
            QVERIFY(parent.isValid() && selectedChild.isValid()
                    && left->isExpanded(parent) && right->isExpanded(parent));
            QCOMPARE(left->currentIndex(), selectedChild);
            const QPersistentModelIndex previousLeft(left->currentIndex());
            const QPersistentModelIndex previousRight(right->currentIndex());
            if (auto *compareButton = view->findChild<QPushButton *>(QStringLiteral("folderCompareSelectedFiles")))
                QVERIFY(compareButton->isEnabled());
            QPushButton *collapse = nullptr;
            for (auto *candidate : view->findChildren<QPushButton *>()) {
                if (candidate->text() == QStringLiteral("折叠全部")) {
                    collapse = candidate;
                    break;
                }
            }
            QVERIFY(collapse && collapse->isVisible() && collapse->isEnabled());
            QCOMPARE(widget->childAt(collapse->mapTo(widget.get(), collapse->rect().center())),
                     static_cast<QWidget *>(collapse));
            QSignalSpy click(collapse, &QPushButton::clicked);
            QSignalSpy requests(&session, &FolderCompareSession::compareFilesRequested);
            // Real existing toolbar gesture: do not replace this with
            // tree->collapse(), which has different native Qt handling.
            QTest::mouseClick(collapse, Qt::LeftButton, Qt::NoModifier, collapse->rect().center());
            QApplication::processEvents();
            QTest::qWait(35);
            QApplication::processEvents();
            QCOMPARE(click.count(), 1);
            qInfo() << "actual Collapse All left/right parent flags"
                    << left->isExpanded(parent) << right->isExpanded(parent)
                    << "left retained child" << selectedPaths(left).contains(oldNested);
            QVERIFY(!left->isExpanded(parent) && !right->isExpanded(parent));
            QVERIFY(left->visualRect(selectedChild).isEmpty());
            QVERIFY(previousLeft.isValid() && previousRight.isValid());
            QCOMPARE(left->currentIndex(), QModelIndex(previousLeft));
            QCOMPARE(right->currentIndex(), QModelIndex(previousRight));
            QVERIFY(selectedPaths(left) == QSet<QString>({oldNested}));
            QVERIFY(selectedPaths(right) == QSet<QString>({newRoot}));
            QCOMPARE(requests.count(), 0);
            QCOMPARE(finished.count(), 1);
        }
        if (mode == 10) {
            filter->setCurrentIndex(filter->findData(int(Folder::Status::Same)));
            QApplication::processEvents();
            QVERIFY(!pathIndex(oldRoot).isValid() && !pathIndex(newRoot).isValid());
        }
        const auto leftSelection = selectedPaths(left), rightSelection = selectedPaths(right);
        const QPersistentModelIndex leftCurrent(left->currentIndex()), rightCurrent(right->currentIndex());
        const auto leftExpansion = expandedPaths(left), rightExpansion = expandedPaths(right);
        const auto viewOptions = view->options(), sessionOptions = session.comparisonOptions();
        const auto resultOptions = session.resultOptions();
        const int resultRows = session.result().entries.size();
        const int filterBefore = filter->currentData().toInt();
        QSignalSpy opened(&session, &FolderCompareSession::compareFilesRequested);
        QSignalSpy scans(view, &FolderCompareView::rescanRequested);
        QSignalSpy compares(view, &FolderCompareView::compareRequested);
        QSignalSpy resets(model, &QAbstractItemModel::modelReset);
        const auto scopeUnchanged = [&] {
            return finished.count() == 1 && !session.isScanning() && !session.isDirty()
                && !session.canSave() && scans.isEmpty() && compares.isEmpty() && resets.isEmpty()
                && session.result().entries.size() == resultRows
                && sameOptions(view->options(), viewOptions)
                && sameOptions(session.comparisonOptions(), sessionOptions)
                && sameOptions(session.resultOptions(), resultOptions)
                && filter->currentData().toInt() == filterBefore
                && expandedPaths(left) == leftExpansion && expandedPaths(right) == rightExpansion
                && selectedPaths(left) == leftSelection && selectedPaths(right) == rightSelection
                && left->currentIndex() == QModelIndex(leftCurrent)
                && right->currentIndex() == QModelIndex(rightCurrent)
                && originalFilesIntact();
        };
        QVERIFY(scopeUnchanged());

        if (mode == 11) {
            const auto index = pathIndex(common);
            QVERIFY(index.isValid());
            const QRect hit = left->visualRect(index).intersected(left->viewport()->rect());
            QVERIFY(!hit.isEmpty() && left->indexAt(hit.center()) == index);
            QTest::mouseDClick(left->viewport(), Qt::LeftButton, Qt::NoModifier, hit.center());
            QTRY_COMPARE(opened.count(), 1);
        } else {
            auto *button = view->findChild<QPushButton *>(QStringLiteral("folderCompareSelectedFiles"));
            QVERIFY2(button, "Missing visible Compare Selected Files folder toolbar action");
            QVERIFY(button->isVisible());
            const QPoint hit = button->mapTo(widget.get(), button->rect().center());
            QCOMPARE(widget->childAt(hit), static_cast<QWidget *>(button));
            const bool eligible = mode <= 2;
            QCOMPARE(button->isEnabled(), eligible);
            QVERIFY(!button->toolTip().isEmpty());
            QTest::mouseClick(button, Qt::LeftButton, Qt::NoModifier, button->rect().center());
            QApplication::processEvents();
            QCOMPARE(opened.count(), eligible ? 1 : 0);
        }
        if (mode <= 2 || mode == 11) {
            const auto arguments = opened.first();
            QCOMPARE(arguments.size(), 2);
            QCOMPARE(QDir::fromNativeSeparators(arguments.at(0).toString()), pair.left + "/" + selectedLeft);
            QCOMPARE(QDir::fromNativeSeparators(arguments.at(1).toString()), pair.right + "/" + selectedRight);
        }
        QVERIFY(scopeUnchanged());
        if (mode == 12) {
            // Disabled click above preserved the hidden child selection and
            // emitted no request. Restore via the actual existing toolbar,
            // not by reselecting the child or setting the compare button.
            QCOMPARE(opened.count(), 0);
            QPushButton *expandAll = nullptr;
            for (auto *candidate : view->findChildren<QPushButton *>()) {
                if (candidate->text() == QStringLiteral("展开全部")) {
                    expandAll = candidate;
                    break;
                }
            }
            QVERIFY(expandAll && expandAll->isVisible() && expandAll->isEnabled());
            QCOMPARE(widget->childAt(expandAll->mapTo(widget.get(), expandAll->rect().center())),
                     static_cast<QWidget *>(expandAll));
            QSignalSpy click(expandAll, &QPushButton::clicked);
            QTest::mouseClick(expandAll, Qt::LeftButton, Qt::NoModifier, expandAll->rect().center());
            QApplication::processEvents();
            QTest::qWait(35);
            QApplication::processEvents();
            QCOMPARE(click.count(), 1);
            const auto parent = pathIndex(QStringLiteral("left nested"));
            const auto child = pathIndex(oldNested);
            QVERIFY(parent.isValid() && child.isValid());
            QVERIFY(left->isExpanded(parent) && right->isExpanded(parent));
            QVERIFY(!left->visualRect(child).isEmpty());
            QCOMPARE(opened.count(), 0);
            QVERIFY(selectedPaths(left) == leftSelection && selectedPaths(right) == rightSelection);
            QVERIFY(leftCurrent.isValid() && rightCurrent.isValid());
            QCOMPARE(left->currentIndex(), QModelIndex(leftCurrent));
            QCOMPARE(right->currentIndex(), QModelIndex(rightCurrent));
            const auto expandedBeforeOpenL = expandedPaths(left), expandedBeforeOpenR = expandedPaths(right);
            auto *button = view->findChild<QPushButton *>(QStringLiteral("folderCompareSelectedFiles"));
            QVERIFY(button && button->isVisible() && button->isEnabled());
            QCOMPARE(widget->childAt(button->mapTo(widget.get(), button->rect().center())),
                     static_cast<QWidget *>(button));
            QTest::mouseClick(button, Qt::LeftButton, Qt::NoModifier, button->rect().center());
            QApplication::processEvents();
            QCOMPARE(opened.count(), 1);
            const auto arguments = opened.first();
            QCOMPARE(arguments.size(), 2);
            QCOMPARE(QDir::fromNativeSeparators(arguments.at(0).toString()), pair.left + "/" + oldNested);
            QCOMPARE(QDir::fromNativeSeparators(arguments.at(1).toString()), pair.right + "/" + newRoot);
            QVERIFY(expandedPaths(left) == expandedBeforeOpenL && expandedPaths(right) == expandedBeforeOpenR);
            QVERIFY(selectedPaths(left) == leftSelection && selectedPaths(right) == rightSelection);
            QCOMPARE(left->currentIndex(), QModelIndex(leftCurrent));
            QCOMPARE(right->currentIndex(), QModelIndex(rightCurrent));
            QCOMPARE(finished.count(), 1);
            QVERIFY(!session.isScanning() && !session.isDirty() && !session.canSave()
                    && scans.isEmpty() && compares.isEmpty() && resets.isEmpty());
            QCOMPARE(session.result().entries.size(), resultRows);
            QCOMPARE(filter->currentData().toInt(), filterBefore);
            QVERIFY(sameOptions(view->options(), viewOptions)
                    && sameOptions(session.comparisonOptions(), sessionOptions)
                    && sameOptions(session.resultOptions(), resultOptions)
                    && originalFilesIntact());
        }
    }

    void collapseAllStaysCollapsedAfterRecentChildClick_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("left-child-last-then-toolbar-collapse") << 0;
        QTest::newRow("right-child-last-then-toolbar-collapse") << 1;
        QTest::newRow("both-children-left-last-then-toolbar-collapse") << 2;
        QTest::newRow("ordinary-single-directory-collapse-control") << 3;
    }

    void collapseAllStaysCollapsedAfterRecentChildClick()
    {
        QFETCH(int, mode);
        Pair pair;
        const QString leftNested = QStringLiteral("left/deeper/measurement.txt");
        const QString rightNested = QStringLiteral("right/deeper/measurement.txt");
        const QString leftRoot = QStringLiteral("left-root.txt");
        const QString rightRoot = QStringLiteral("right-root.txt");
        const QString extra = QStringLiteral("other/deeper/same.txt");
        const QMap<QString, QByteArray> leftFiles{
            {leftNested, "left measurement"}, {leftRoot, "left root"}, {extra, "same"}};
        const QMap<QString, QByteArray> rightFiles{
            {rightNested, "right measurement"}, {rightRoot, "right root"}, {extra, "same"}};
        for (auto it = leftFiles.cbegin(); it != leftFiles.cend(); ++it)
            QVERIFY(writeFile(pair.left + "/" + it.key(), it.value()));
        for (auto it = rightFiles.cbegin(); it != rightFiles.cend(); ++it)
            QVERIFY(writeFile(pair.right + "/" + it.key(), it.value()));
        Folder::Options options;
        options.compareTimestamps = false;
        options.compareContent = true;
        FolderCompareSession session(pair.left, pair.right);
        QVERIFY(session.setComparisonOptions(options));
        std::unique_ptr<QWidget> widget(session.createWidget());
        widget->resize(qMax(2100, widget->minimumSizeHint().width() + 80), 850);
        widget->show();
        QSignalSpy finished(&session, &FolderCompareSession::scanFinished);
        QVERIFY(session.open());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!session.isScanning(), 5000);
        QVERIFY(session.result().complete && !session.isDirty() && !session.canSave());
        auto *view = session.view();
        auto *left = view->leftTree(), *right = view->rightTree();
        auto *model = left->model();
        QCOMPARE(right->model(), model);
        const auto pathIndex = [&](const QString &path) {
            QModelIndex found;
            std::function<void(const QModelIndex &)> visit = [&](const QModelIndex &parent) {
                for (int row = 0; row < model->rowCount(parent) && !found.isValid(); ++row) {
                    const auto index = model->index(row, 0, parent);
                    if (index.data(Qt::UserRole + 1).toString() == path)
                        found = index;
                    else
                        visit(index);
                }
            };
            visit({});
            return found;
        };
        const auto selectedPaths = [](QTreeView *tree) {
            QSet<QString> paths;
            for (const auto &index : tree->selectionModel()->selectedRows())
                paths.insert(index.data(Qt::UserRole + 1).toString());
            return paths;
        };
        const auto expandedPaths = [&](QTreeView *tree) {
            QSet<QString> paths;
            std::function<void(const QModelIndex &)> visit = [&](const QModelIndex &parent) {
                for (int row = 0; row < model->rowCount(parent); ++row) {
                    const auto index = model->index(row, 0, parent);
                    if (tree->isExpanded(index))
                        paths.insert(index.data(Qt::UserRole + 1).toString());
                    visit(index);
                }
            };
            visit({});
            return paths;
        };
        const auto toolbarButton = [&](const QString &text) -> QPushButton * {
            for (auto *button : view->findChildren<QPushButton *>())
                if (button->text() == text) return button;
            return nullptr;
        };
        auto *expand = toolbarButton(QStringLiteral("展开全部"));
        auto *collapse = toolbarButton(QStringLiteral("折叠全部"));
        auto *compare = view->findChild<QPushButton *>(QStringLiteral("folderCompareSelectedFiles"));
        QVERIFY(expand && collapse && compare);
        const auto actualButton = [&](QPushButton *button) {
            return button->isVisible() && button->isEnabled()
                && widget->childAt(button->mapTo(widget.get(), button->rect().center())) == button;
        };
        QVERIFY(actualButton(expand) && actualButton(collapse));
        QTest::mouseClick(expand, Qt::LeftButton, Qt::NoModifier, expand->rect().center());
        QApplication::processEvents();
        const auto leftChild = pathIndex(leftNested);
        const auto rightChild = pathIndex(rightNested);
        const auto extraDir = pathIndex(QStringLiteral("other/deeper"));
        QVERIFY(leftChild.isValid() && rightChild.isValid() && extraDir.isValid());
        QVERIFY(left->isExpanded(leftChild.parent()) && left->isExpanded(rightChild.parent())
                && left->isExpanded(extraDir) && right->isExpanded(leftChild.parent())
                && right->isExpanded(rightChild.parent()) && right->isExpanded(extraDir));
        // Use a short, fully visible tree and an isolated, known double-click
        // interval so a real recent selection's native deferred scroll is
        // outstanding when Collapse All runs. Never alter a product setting.
        struct RestoreClickInterval {
            int old = QApplication::doubleClickInterval();
            ~RestoreClickInterval() { QApplication::setDoubleClickInterval(old); }
        } restoreInterval;
        QApplication::setDoubleClickInterval(1500);
        const int clickInterval = QApplication::doubleClickInterval();
        QCOMPARE(clickInterval, 1500);
        const auto rowHit = [&](QTreeView *tree, const QModelIndex &index) {
            tree->scrollTo(index, QAbstractItemView::EnsureVisible);
            QApplication::processEvents();
            const QRect rect = tree->visualRect(index).intersected(tree->viewport()->rect());
            return !rect.isEmpty() && tree->indexAt(rect.center()) == index ? rect.center() : QPoint(-1,-1);
        };
        const QString expectedLeft = mode == 1 ? leftRoot : leftNested;
        const QString expectedRight = mode == 1 || mode == 2 ? rightNested : rightRoot;
        const QModelIndex selectedLeft = pathIndex(expectedLeft);
        const QModelIndex selectedRight = pathIndex(expectedRight).siblingAtColumn(4);
        QVERIFY(selectedLeft.isValid() && selectedRight.isValid());
        QTreeView *recent = mode == 1 ? right : left;
        QTreeView *other = recent == left ? right : left;
        const QModelIndex recentIndex = recent == left ? selectedLeft : selectedRight;
        const QModelIndex otherIndex = other == left ? selectedLeft : selectedRight;
        const QPoint first = rowHit(other, otherIndex);
        QVERIFY(first.x() >= 0);
        QTest::mouseClick(other->viewport(), Qt::LeftButton, Qt::NoModifier, first);
        QApplication::processEvents();
        QCOMPARE(other->currentIndex(), otherIndex);
        const QPoint last = rowHit(recent, recentIndex);
        QVERIFY(last.x() >= 0);
        // No scroll was necessary to expose the selected child, and collapsing
        // this small tree cannot clamp a vertical scrollbar.
        QCOMPARE(recent->verticalScrollBar()->maximum(), 0);
        QCOMPARE(recent->verticalScrollBar()->value(), 0);
        QCOMPARE(recent->horizontalScrollBar()->value(), 0);
        QSignalSpy recentVertical(recent->verticalScrollBar(), &QScrollBar::valueChanged);
        QSignalSpy recentHorizontal(recent->horizontalScrollBar(), &QScrollBar::valueChanged);
        QElapsedTimer elapsed;
        elapsed.start();
        QTest::mouseClick(recent->viewport(), Qt::LeftButton, Qt::NoModifier, last);
        QCOMPARE(recent->currentIndex(), recentIndex);
        QVERIFY(selectedPaths(left) == QSet<QString>({expectedLeft}));
        QVERIFY(selectedPaths(right) == QSet<QString>({expectedRight}));
        QVERIFY(compare->isEnabled());
        const QPersistentModelIndex leftCurrent(left->currentIndex());
        const QPersistentModelIndex rightCurrent(right->currentIndex());
        const auto parent = recentIndex.parent();
        QVERIFY(parent.isValid() && left->isExpanded(parent) && right->isExpanded(parent));
        const auto oldOptions = session.comparisonOptions();
        const int resultRows = session.result().entries.size();
        QSignalSpy clicked(collapse, &QPushButton::clicked);
        QSignalSpy opened(&session, &FolderCompareSession::compareFilesRequested);
        QSignalSpy scans(view, &FolderCompareView::rescanRequested);
        QSignalSpy resets(model, &QAbstractItemModel::modelReset);
        QSignalSpy reopenLeft(left, &QTreeView::expanded);
        QSignalSpy reopenRight(right, &QTreeView::expanded);
        const auto selectionIntact = [&] {
            return selectedPaths(left) == QSet<QString>({expectedLeft})
                && selectedPaths(right) == QSet<QString>({expectedRight})
                && left->currentIndex() == QModelIndex(leftCurrent)
                && right->currentIndex() == QModelIndex(rightCurrent);
        };
        if (mode == 3) {
            // Native single-directory collapse is the positive control: it
            // cancels a pending selection scroll, and leaves other branches open.
            recent->collapse(parent);
        } else {
            QVERIFY(actualButton(collapse));
            QTest::mouseClick(collapse, Qt::LeftButton, Qt::NoModifier, collapse->rect().center());
            QCOMPARE(clicked.count(), 1);
        }
        const qint64 clickToCollapse = elapsed.elapsed();
        qInfo() << "recent child click to collapse ms" << clickToCollapse
                << "double-click interval" << clickInterval
                << "immediate parent flags" << left->isExpanded(parent) << right->isExpanded(parent);
        QVERIFY2(clickToCollapse < clickInterval, "Collapse must complete before deferred selection scroll");
        QVERIFY(!left->isExpanded(parent) && !right->isExpanded(parent));
        QVERIFY(selectionIntact() && !compare->isEnabled());
        QCOMPARE(recentVertical.count(), 0);
        QCOMPARE(recentHorizontal.count(), 0);
        if (mode != 3)
            QVERIFY(expandedPaths(left).isEmpty() && expandedPaths(right).isEmpty());
        else
            QVERIFY(left->isExpanded(extraDir) && right->isExpanded(extraDir));
        // Deliberately observe beyond Qt's delayed selection-scroll window
        // (doubleClickInterval + 100ms). This is NOT a retry or a QTRY that
        // could pass while the tree later reopens.
        QTest::qWait(clickInterval + 250);
        QApplication::processEvents();
        qInfo() << "deferred-window parent flags" << left->isExpanded(parent)
                << right->isExpanded(parent) << "expanded signals"
                << reopenLeft.count() << reopenRight.count()
                << "selected retained" << selectionIntact();
        QVERIFY(!left->isExpanded(parent) && !right->isExpanded(parent));
        QVERIFY(recent->visualRect(recentIndex).isEmpty());
        QCOMPARE(reopenLeft.count(), 0);
        QCOMPARE(reopenRight.count(), 0);
        QVERIFY(!compare->isEnabled() && selectionIntact());
        if (mode != 3)
            QVERIFY(expandedPaths(left).isEmpty() && expandedPaths(right).isEmpty());
        else
            QVERIFY(left->isExpanded(extraDir) && right->isExpanded(extraDir));
        QCOMPARE(opened.count(), 0);
        QCOMPARE(scans.count(), 0);
        QCOMPARE(resets.count(), 0);
        QCOMPARE(finished.count(), 1);
        QVERIFY(!session.isScanning() && !session.isDirty() && !session.canSave());
        QCOMPARE(session.result().entries.size(), resultRows);
        QVERIFY(sameOptions(session.comparisonOptions(), oldOptions));

        QVERIFY(actualButton(expand));
        QTest::mouseClick(expand, Qt::LeftButton, Qt::NoModifier, expand->rect().center());
        QApplication::processEvents();
        QVERIFY(left->isExpanded(parent) && right->isExpanded(parent));
        QVERIFY(selectionIntact() && compare->isEnabled() && actualButton(compare));
        QTest::mouseClick(compare, Qt::LeftButton, Qt::NoModifier, compare->rect().center());
        QCOMPARE(opened.count(), 1);
        const auto args = opened.first();
        QCOMPARE(QDir::fromNativeSeparators(args.at(0).toString()), pair.left + "/" + expectedLeft);
        QCOMPARE(QDir::fromNativeSeparators(args.at(1).toString()), pair.right + "/" + expectedRight);
        QVERIFY(selectionIntact());
        for (const auto &side : {qMakePair(pair.left, leftFiles), qMakePair(pair.right, rightFiles)}) {
            for (auto it = side.second.cbegin(); it != side.second.cend(); ++it) {
                QFile file(side.first + "/" + it.key());
                QVERIFY(file.open(QIODevice::ReadOnly));
                QCOMPARE(file.readAll(), it.value());
            }
        }
    }

    void hideEmptyFoldersKeepsReadErrorsVisible()
    {
        Pair pair;
        for (const auto &root : {pair.left, pair.right}) {
            QVERIFY(QDir().mkpath(root + "/empty"));
            QVERIFY(QDir().mkpath(root + "/denied"));
        }
        FaultFileSystem fs;
        fs.unreadableDirectory = pair.right + "/denied";
        const auto result = Folder::compare(pair.left, pair.right, {}, nullptr, {}, &fs);
        FolderCompareView view;
        view.setResult(result);
        view.findChild<QCheckBox *>(QStringLiteral("folderHideEmpty"))->setChecked(true);
        auto *model = view.leftTree()->model();
        QVERIFY(!indexNamed(model, "empty").isValid());
        QVERIFY(indexNamed(model, "denied").isValid());
    }

    void contextualErrorParentsAreNotNavigationStopsForSameFilter()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/sub/error.txt", "same"));
        QVERIFY(writeFile(pair.right + "/sub/error.txt", "same"));
        QVERIFY(writeFile(pair.left + "/sub/same.txt", "same"));
        QVERIFY(writeFile(pair.right + "/sub/same.txt", "same"));
        FaultFileSystem fs;
        fs.unreadableFile = pair.right + "/sub/error.txt";
        const auto result = Folder::compare(pair.left, pair.right, {}, nullptr, {}, &fs);
        QCOMPARE(findEntry(result, "sub")->status, Folder::Status::Error);
        FolderCompareView view;
        view.setResult(result);
        auto *filter = view.findChild<QComboBox *>(QStringLiteral("folderStatusFilter"));
        filter->setCurrentIndex(filter->findData(int(Folder::Status::Same)));
        QVERIFY(indexNamed(view.leftTree()->model(), "sub").isValid());
        QVERIFY(indexNamed(view.leftTree()->model(), "same.txt").isValid());
        QCOMPARE(view.visibleDifferenceCount(), 0);
    }

    void savedFolderOptionsRoundTripThroughLqcAndActuallyScan()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/Report.TXT", "aaa"));
        QVERIFY(writeFile(pair.right + "/report.txt", "bbb"));
        QVERIFY(writeFile(pair.left + "/ignored.txt", "aaa"));
        QVERIFY(writeFile(pair.right + "/ignored.txt", "bbb"));
        QVERIFY(writeFile(pair.left + "/sub/deep.txt", "same"));
        QVERIFY(writeFile(pair.right + "/sub/deep.txt", "same"));
        Folder::Options chosen;
        chosen.scanMaskDeclaration = QStringLiteral("*.txt\n-ignored.txt");
        chosen.nameCaseSensitivity = Qt::CaseInsensitive;
        chosen.recursive = false;
        chosen.compareContent = false;
        chosen.maximumDepth = 7;
        chosen.compareFirstBytes = 4096;
        chosen.compareTimestamps = false;
        chosen.timeToleranceMs = 1750;

        FolderCompareSession original(pair.left, pair.right);
        std::unique_ptr<QWidget> originalWidget(original.createWidget());
        // Simulate the form being edited and applied through Compare/open.
        original.view()->setOptions(chosen);
        QSignalSpy originalFinished(&original, &FolderCompareSession::scanFinished);
        QVERIFY(original.open());
        QTRY_COMPARE_WITH_TIMEOUT(originalFinished.count(), 1, 5000);
        QVERIFY(sameOptions(original.comparisonOptions(), chosen));
        const QVariantMap values = savedSettings(original.sessionSettings());
        QCOMPARE(values.size(), 8);
        QCOMPARE(values.value(QStringLiteral("folder.scanMaskDeclaration")).toString(), chosen.scanMaskDeclaration);
        QCOMPARE(values.value(QStringLiteral("folder.nameCaseSensitivity")).toInt(), int(Qt::CaseInsensitive));
        QCOMPARE(values.value(QStringLiteral("folder.compareFirstBytes")).toLongLong(), qint64(4096));
        QCOMPARE(values.value(QStringLiteral("folder.compareTimestamps")).toBool(), false);
        QCOMPARE(values.value(QStringLiteral("folder.timeToleranceMs")).toInt(), 1750);

        original.view()->findChild<QCheckBox *>(QStringLiteral("folderHideEmpty"))->setChecked(true);
        original.view()->findChild<QCheckBox *>(QStringLiteral("folderHideExcluded"))->setChecked(false);
        auto *filter = original.view()->findChild<QComboBox *>(QStringLiteral("folderStatusFilter"));
        filter->setCurrentIndex(filter->findData(int(Folder::Status::Different)));
        QCOMPARE(savedSettings(original.sessionSettings()), values); // Display state is temporary.

        SessionDocument document;
        document.typeId = QStringLiteral("folder");
        document.leftPath = original.leftPath();
        document.rightPath = original.rightPath();
        document.settings = values;
        const QString filename = pair.temp.path() + QStringLiteral("/saved-folder.lqc");
        QString error;
        QVERIFY2(document.save(filename, &error), qPrintable(error));
        SessionDocument loaded;
        QVERIFY2(SessionDocument::load(filename, &loaded, &error), qPrintable(error));
        FolderCompareSession restored(loaded.leftPath, loaded.rightPath);
        std::unique_ptr<QWidget> restoredWidget(restored.createWidget());
        for (auto it = loaded.settings.cbegin(); it != loaded.settings.cend(); ++it)
            QVERIFY(restored.sessionSettings()->setValue(it.key(), it.value()));
        QVERIFY(!restored.isScanning());
        QVERIFY(sameOptions(restored.comparisonOptions(), chosen));
        QVERIFY(sameOptions(restored.view()->options(), chosen));
        QVERIFY(!restored.view()->findChild<QCheckBox *>(QStringLiteral("folderHideEmpty"))->isChecked());
        QVERIFY(restored.view()->findChild<QCheckBox *>(QStringLiteral("folderHideExcluded"))->isChecked());
        QCOMPARE(restored.view()->findChild<QComboBox *>(QStringLiteral("folderStatusFilter"))->currentData().toInt(), -1);

        QSignalSpy finished(&restored, &FolderCompareSession::scanFinished);
        QVERIFY2(restored.open(&error), qPrintable(error));
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        const auto *report = findEntry(restored.result(), QStringLiteral("Report.TXT"));
        QVERIFY(report);
        QCOMPARE(QDir::fromNativeSeparators(report->right.info.path), pair.right + "/report.txt"); // Restored ignore-case pairing.
        QCOMPARE(report->status, Folder::Status::Unknown); // Restored content comparison disabled.
        QCOMPARE(report->timeRelation, Folder::TimeRelation::Unknown);
        QVERIFY(!restored.result().timestampsCompared);
        QVERIFY(!findEntry(restored.result(), "ignored.txt")->inComparison()); // Restored mask.
        QVERIFY(!findEntry(restored.result(), "sub/deep.txt")); // Restored nonrecursive scope.

        // The opposite direction remains live after restore: settings changes
        // update the existing form and become effective at the next reload.
        QVERIFY(restored.sessionSettings()->setValue(QStringLiteral("folder.compareContent"), true));
        QVERIFY(restored.view()->options().compareContent);
        QVERIFY(restored.reload(&error));
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 2, 5000);
        QCOMPARE(findEntry(restored.result(), "Report.TXT")->status, Folder::Status::Different);
    }

    void rejectedOptionsAtomicallyPreserveSettingsOptionsAndView()
    {
        FolderCompareSession session;
        Folder::Options accepted;
        accepted.scanMaskDeclaration = QStringLiteral("*.txt");
        accepted.nameCaseSensitivity = Qt::CaseInsensitive;
        accepted.maximumDepth = 9;
        QVERIFY(session.setComparisonOptions(accepted));
        std::unique_ptr<QWidget> widget(session.createWidget());
        const QVariantMap before = savedSettings(session.sessionSettings());
        QSignalSpy changed(session.sessionSettings(), &SessionSettings::changed);
        QVector<Folder::Options> invalid;
        Folder::Options next = accepted;
        next.recursive = false;
        next.compareContent = false;
        next.nameCaseSensitivity = Qt::CaseSensitive;
        next.scanMaskDeclaration = QStringLiteral("[");
        invalid.append(next);
        next = accepted;
        next.nameCaseSensitivity = static_cast<Qt::CaseSensitivity>(99);
        invalid.append(next);
        next = accepted;
        next.maximumDepth = -1;
        invalid.append(next);
        next.maximumDepth = 257;
        invalid.append(next);
        next = accepted;
        next.timeToleranceMs = -1;
        invalid.append(next);
        for (const auto &options : invalid) {
            QString error;
            QVERIFY(!session.setComparisonOptions(options, &error));
            QVERIFY(!error.isEmpty());
            QCOMPARE(savedSettings(session.sessionSettings()), before);
            QVERIFY(sameOptions(session.comparisonOptions(), accepted));
            QVERIFY(sameOptions(session.view()->options(), accepted));
        }
        QCOMPARE(changed.count(), 0);
    }

    void invalidRestoredSettingsBlockScanUntilExplicitlyRepaired()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/same", "same"));
        QVERIFY(writeFile(pair.right + "/same", "same"));
        FolderCompareSession session(pair.left, pair.right);
        std::unique_ptr<QWidget> widget(session.createWidget());
        const auto previous = session.comparisonOptions();
        QVERIFY(session.sessionSettings()->setValue(QStringLiteral("folder.nameCaseSensitivity"), 0.5));
        QVERIFY(sameOptions(session.comparisonOptions(), previous));
        QVERIFY(sameOptions(session.view()->options(), previous));
        QString error;
        QSignalSpy finished(&session, &FolderCompareSession::scanFinished);
        QVERIFY(!session.open(&error));
        QVERIFY(error.contains(QStringLiteral("folder.nameCaseSensitivity")));
        QVERIFY(!session.isScanning());
        QCOMPARE(finished.count(), 0);
        QVERIFY(session.sessionSettings()->setValue(QStringLiteral("folder.nameCaseSensitivity"), int(Qt::CaseSensitive)));
        QVERIFY2(session.open(&error), qPrintable(error));
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        QCOMPARE(session.result().entries.first().status, Folder::Status::Same);

        QVERIFY(session.sessionSettings()->setValue(QStringLiteral("folder.recursive"), QStringLiteral("false")));
        QVERIFY(!session.reload(&error));
        QVERIFY(error.contains(QStringLiteral("folder.recursive")));
        QVERIFY(sameOptions(session.comparisonOptions(), previous));
        QVERIFY(session.setComparisonOptions(previous, &error));
        QVERIFY(error.isEmpty());
        QCOMPARE(session.sessionSettings()->value(QStringLiteral("folder.recursive")).type(), QVariant::Bool);
        session.sessionSettings()->clear();
        QVERIFY(sameOptions(session.comparisonOptions(), Folder::Options()));
        QVERIFY(sameOptions(session.view()->options(), Folder::Options()));
    }

    // DIR-005：同一批真实内容配固定元数据，时间开关不改变内容证据。
    void timestampOptionsControlEngineWithoutChangingContent()
    {
        Pair pair;
        FaultFileSystem fs;
        const qint64 base = 1700000000000000000LL;
        for (const QString &name : {QStringLiteral("boundary"), QStringLiteral("outside"),
                                   QStringLiteral("different")}) {
            for (const auto &root : {pair.left, pair.right}) {
                const QString path = root + "/" + name;
                QVERIFY(writeFile(path, root == pair.right && name == "different" ? "DIFF" : "same"));
                auto info = fs.native->stat(path);
                const qint64 delta = root == pair.left
                    ? name == "outside" ? 2000000001LL : 2000000000LL : 0;
                info.lastModified = Files::FileTime::fromNanosecondsSinceEpoch(base + delta);
                fs.frozenInfo.insert(path, info);
            }
        }
        Folder::Options options;
        QVERIFY(options.compareTimestamps);
        QCOMPARE(options.timeToleranceMs, 2000);
        const auto initial = Folder::compare(pair.left, pair.right, options, nullptr, {}, &fs);
        QCOMPARE(findEntry(initial, "boundary")->timeRelation, Folder::TimeRelation::Same);
        QCOMPARE(findEntry(initial, "outside")->timeRelation, Folder::TimeRelation::LeftNewer);
        QCOMPARE(findEntry(initial, "different")->timeRelation, Folder::TimeRelation::Same);
        QCOMPARE(findEntry(initial, "different")->status, Folder::Status::Different);
        QVERIFY(initial.timestampsCompared);
        options.timeToleranceMs = 0;
        const auto strict = Folder::compare(pair.left, pair.right, options, nullptr, {}, &fs);
        QCOMPARE(findEntry(strict, "boundary")->timeRelation, Folder::TimeRelation::LeftNewer);
        options.timeToleranceMs = -1;
        const auto normalized = Folder::compare(pair.left, pair.right, options, nullptr, {}, &fs);
        QCOMPARE(normalized.timeToleranceMs, 0);
        QCOMPARE(findEntry(normalized, "boundary")->timeRelation, Folder::TimeRelation::LeftNewer);
        FolderCompareView normalizedView;
        normalizedView.setResult(normalized);
        QVERIFY(normalizedView.statusExplanation(indexNamed(normalizedView.leftTree()->model(), "boundary"))
                .contains(QStringLiteral("容差 0 ms")));
        options.compareTimestamps = false;
        const auto ignored = Folder::compare(pair.left, pair.right, options, nullptr, {}, &fs);
        QVERIFY(!ignored.timestampsCompared);
        for (int i = 0; i < ignored.entries.size(); ++i) {
            QCOMPARE(ignored.entries.at(i).timeRelation, Folder::TimeRelation::Unknown);
            QCOMPARE(ignored.entries.at(i).status, initial.entries.at(i).status);
            QCOMPARE(ignored.entries.at(i).contentEvidence, initial.entries.at(i).contentEvidence);
        }
        options.compareContent = false;
        const auto metadata = Folder::compare(pair.left, pair.right, options, nullptr, {}, &fs);
        QCOMPARE(findEntry(metadata, "boundary")->status, Folder::Status::Unknown);
    }

    void crossTimezoneMountAndDaylightSavingUseUtcInstants()
    {
        Pair pair;
        FaultFileSystem fs;
        struct Sample { const char *name; const char *left; const char *right; Folder::TimeRelation expected; };
        const Sample samples[] = {
            {"network-share", "2026-01-15T08:00:00+08:00", "2026-01-14T16:00:00-08:00", Folder::TimeRelation::Same},
            {"spring-forward", "2026-03-08T01:30:00-05:00", "2026-03-08T08:30:00+02:00", Folder::TimeRelation::Same},
            {"autumn-same-instant", "2026-11-01T01:30:00-04:00", "2026-11-01T06:30:00+01:00", Folder::TimeRelation::Same},
            {"autumn-repeated-clock", "2026-11-01T01:30:00-04:00", "2026-11-01T01:30:00-05:00", Folder::TimeRelation::RightNewer}
        };
        for (const auto &sample : samples) {
            for (int side = 0; side < 2; ++side) {
                const QString path = (side ? pair.right : pair.left) + "/" + sample.name;
                QVERIFY(writeFile(path, "same"));
                auto info = fs.native->stat(path);
                const auto date = QDateTime::fromString(QString::fromLatin1(side ? sample.right : sample.left), Qt::ISODate);
                QVERIFY(date.isValid());
                info.lastModified = Files::FileTime::fromDateTime(date);
                fs.frozenInfo.insert(path, info);
            }
        }
        const auto result = Folder::compare(pair.left, pair.right, {}, nullptr, {}, &fs);
        QVERIFY(result.complete);
        for (const auto &sample : samples) {
            const auto *entry = findEntry(result, QString::fromLatin1(sample.name));
            QVERIFY(entry);
            QCOMPARE(entry->timeRelation, sample.expected);
            QCOMPARE(entry->status, Folder::Status::Same);
        }
    }

    void timestampControlsPreserveOptionsAndApplyPresetAtomically()
    {
        FolderCompareView view;
        auto *enabled = view.findChild<QCheckBox *>(QStringLiteral("folderCompareTimestamps"));
        auto *tolerance = view.findChild<QDoubleSpinBox *>(QStringLiteral("folderTimeTolerance"));
        auto *preset = view.findChild<QPushButton *>(QStringLiteral("folderIgnoreTimePreset"));
        QVERIFY(enabled && tolerance && preset);
        QVERIFY(enabled->isChecked());
        QCOMPARE(tolerance->value(), 2.0);
        QVERIFY(!tolerance->accessibleName().isEmpty());
        QSignalSpy rescan(&view, &FolderCompareView::rescanRequested);
        Folder::Options chosen;
        chosen.compareContent = false;
        chosen.compareFirstBytes = 17;
        chosen.maximumDepth = 9;
        chosen.scanMaskDeclaration = QStringLiteral("*.txt");
        chosen.timeToleranceMs = 1751;
        view.setOptions(chosen);
        QCOMPARE(rescan.count(), 0);
        QVERIFY(sameOptions(view.options(), chosen));
        QVector<Folder::Options> observed;
        connect(&view, &FolderCompareView::rescanRequested, &view, [&] { observed.append(view.options()); });
        preset->click();
        QCOMPARE(rescan.count(), 1);
        QCOMPARE(observed.size(), 1);
        chosen.compareTimestamps = false;
        chosen.compareContent = true;
        chosen.compareFirstBytes = 0;
        QVERIFY(sameOptions(observed.first(), chosen));
        QVERIFY(sameOptions(view.options(), chosen));
        QVERIFY(!tolerance->isEnabled());
        preset->click();
        QCOMPARE(rescan.count(), 1);
        enabled->setChecked(true);
        QCOMPARE(rescan.count(), 2);
        QCOMPARE(tolerance->value(), 1.751);
        QVERIFY(tolerance->isEnabled());
        chosen.compareTimestamps = true;
        chosen.timeToleranceMs = std::numeric_limits<int>::max();
        view.setOptions(chosen);
        QCOMPARE(rescan.count(), 2);
        QVERIFY(sameOptions(view.options(), chosen));
    }

    void liveTimeChangesUseCurrentSessionPathsAndLatestOptions()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/tail.txt", "same-A"));
        QVERIFY(writeFile(pair.right + "/tail.txt", "same-B"));
        std::unique_ptr<Files::FileSystem> fs(Files::createNativeFileSystem());
        QVERIFY(fs->setTimes(pair.left + "/tail.txt", Files::FileTime::fromSecondsSinceEpoch(1700000003), {}));
        QVERIFY(fs->setTimes(pair.right + "/tail.txt", Files::FileTime::fromSecondsSinceEpoch(1700000000), {}));
        FolderCompareSession session(pair.left, pair.right);
        Folder::Options chosen;
        chosen.compareFirstBytes = 4;
        QVERIFY(session.setComparisonOptions(chosen));
        std::unique_ptr<QWidget> widget(session.createWidget());
        auto *view = session.view();
        auto *enabled = view->findChild<QCheckBox *>(QStringLiteral("folderCompareTimestamps"));
        auto *tolerance = view->findChild<QDoubleSpinBox *>(QStringLiteral("folderTimeTolerance"));
        auto *preset = view->findChild<QPushButton *>(QStringLiteral("folderIgnoreTimePreset"));
        QSignalSpy finished(&session, &FolderCompareSession::scanFinished);
        QSignalSpy paths(&session, &FolderCompareSession::pathsChanged);
        QVERIFY(session.open());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        QCOMPARE(session.result().entries.first().timeRelation, Folder::TimeRelation::LeftNewer);
        QCOMPARE(session.result().entries.first().status, Folder::Status::Unknown);
        view->findChild<QLineEdit *>(QStringLiteral("folderLeftPath"))->setText(pair.temp.path() + "/unsubmitted");
        tolerance->setValue(4.0);
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 2, 5000);
        QCOMPARE(session.result().entries.first().timeRelation, Folder::TimeRelation::Same);
        QCOMPARE(session.comparisonOptions().timeToleranceMs, 4000);
        QVERIFY(session.reload());
        QVERIFY(session.isScanning());
        enabled->setChecked(false);
        enabled->setChecked(true);
        tolerance->setValue(0.0);
        preset->click();
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 3, 5000);
        QVERIFY(!session.isScanning());
        QCOMPARE(paths.count(), 0);
        QCOMPARE(session.leftPath(), pair.left);
        QCOMPARE(session.result().leftRoot, pair.left);
        QVERIFY(!session.result().timestampsCompared);
        QCOMPARE(session.result().entries.first().timeRelation, Folder::TimeRelation::Unknown);
        QCOMPARE(session.result().entries.first().status, Folder::Status::Different);
        QCOMPARE(session.result().entries.first().contentEvidence, Folder::ContentEvidence::ByteDifferent);
        QCOMPARE(session.comparisonOptions().compareFirstBytes, qint64(0));
        QVERIFY(!session.sessionSettings()->value(QStringLiteral("folder.compareTimestamps")).toBool());
        const auto values = savedSettings(session.sessionSettings());
        QVERIFY(session.setComparisonOptions(session.comparisonOptions()));
        view->resetDisplayFilters();
        view->leftTree()->sortByColumn(7, Qt::DescendingOrder);
        QCoreApplication::processEvents();
        QCOMPARE(finished.count(), 3);
        QCOMPARE(savedSettings(session.sessionSettings()), values);
    }

    void savedTimestampToleranceChangesTheRestoredScan()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/same.txt", "same"));
        QVERIFY(writeFile(pair.right + "/same.txt", "same"));
        std::unique_ptr<Files::FileSystem> fs(Files::createNativeFileSystem());
        QVERIFY(fs->setTimes(pair.left + "/same.txt", Files::FileTime::fromSecondsSinceEpoch(1700000001), {}));
        QVERIFY(fs->setTimes(pair.right + "/same.txt", Files::FileTime::fromSecondsSinceEpoch(1700000000), {}));
        QCOMPARE(Folder::compare(pair.left, pair.right).entries.first().timeRelation, Folder::TimeRelation::Same);
        FolderCompareSession original(pair.left, pair.right);
        Folder::Options chosen;
        chosen.timeToleranceMs = 750;
        QVERIFY(original.setComparisonOptions(chosen));
        SessionDocument document;
        document.typeId = QStringLiteral("folder");
        document.leftPath = pair.left;
        document.rightPath = pair.right;
        document.settings = savedSettings(original.sessionSettings());
        const QString path = pair.temp.path() + QStringLiteral("/time.lqc");
        QString error;
        QVERIFY2(document.save(path, &error), qPrintable(error));
        SessionDocument loaded;
        QVERIFY2(SessionDocument::load(path, &loaded, &error), qPrintable(error));
        FolderCompareSession restored(loaded.leftPath, loaded.rightPath);
        std::unique_ptr<QWidget> widget(restored.createWidget());
        for (auto it = loaded.settings.cbegin(); it != loaded.settings.cend(); ++it)
            QVERIFY(restored.sessionSettings()->setValue(it.key(), it.value()));
        QVERIFY(!restored.isScanning());
        QSignalSpy finished(&restored, &FolderCompareSession::scanFinished);
        QVERIFY(restored.open());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        QCOMPARE(restored.result().entries.first().timeRelation, Folder::TimeRelation::LeftNewer);
        QCOMPARE(restored.result().timeToleranceMs, 750);
        QCOMPARE(restored.view()->findChild<QDoubleSpinBox *>(QStringLiteral("folderTimeTolerance"))->value(), 0.75);
    }

    void invalidTimestampSettingsBlockScanWithoutChangingAcceptedOptions()
    {
        const QVector<QPair<QString, QVariant>> invalid = {
            {QStringLiteral("folder.compareTimestamps"), QStringLiteral("false")},
            {QStringLiteral("folder.compareTimestamps"), 1},
            {QStringLiteral("folder.timeToleranceMs"), -1},
            {QStringLiteral("folder.timeToleranceMs"), 0.5},
            {QStringLiteral("folder.timeToleranceMs"), QStringLiteral("2000")},
            {QStringLiteral("folder.timeToleranceMs"), double(std::numeric_limits<int>::max()) + 1.0}
        };
        for (const auto &bad : invalid) {
            FolderCompareSession session;
            std::unique_ptr<QWidget> widget(session.createWidget());
            // 模拟载入原始存档，避免 QVariant 的跨类型相等判断吞掉坏值。
            session.sessionSettings()->clear();
            const auto accepted = session.comparisonOptions();
            QVERIFY(session.sessionSettings()->setValue(bad.first, bad.second));
            QString error;
            QVERIFY(!session.open(&error));
            QVERIFY(error.contains(bad.first));
            QVERIFY(!session.isScanning());
            QVERIFY(sameOptions(session.comparisonOptions(), accepted));
            QVERIFY(sameOptions(session.view()->options(), accepted));
            QCOMPARE(session.sessionSettings()->value(bad.first), bad.second);
            QVERIFY(session.setComparisonOptions(accepted));
            QVERIFY(session.open());
        }
    }

    void signedTimeDeltaColumnSortsNumericallyAndShowsUnknown()
    {
        Folder::Result result;
        const qint64 base = 1700000000000000000LL;
        const QVector<qint64> deltas = {10000000000LL, -2000000000LL, 2000000000LL,
                                       -10000000000LL, 0, 2000000001LL};
        for (int i = 0; i < deltas.size(); ++i) {
            Folder::Entry entry;
            entry.relativePath = QStringLiteral("sample-%1.txt").arg(i);
            entry.left.kind = entry.right.kind = Folder::Kind::File;
            entry.left.info.exists = entry.right.info.exists = true;
            entry.left.info.name = entry.right.info.name = entry.relativePath;
            entry.left.info.size = entry.right.info.size = 512;
            entry.left.info.lastModified = Files::FileTime::fromNanosecondsSinceEpoch(base + deltas.at(i));
            entry.right.info.lastModified = Files::FileTime::fromNanosecondsSinceEpoch(base);
            entry.timeRelation = Folder::timeRelationFor(entry, 2000);
            entry.status = Folder::Status::Same;
            entry.contentEvidence = Folder::ContentEvidence::ByteIdentical;
            result.entries.append(entry);
        }
        auto orphan = result.entries.first();
        orphan.relativePath = orphan.left.info.name = QStringLiteral("left-only.txt");
        orphan.right = {};
        orphan.timeRelation = Folder::TimeRelation::Unknown;
        orphan.status = Folder::Status::LeftOnly;
        result.entries.append(orphan);
        // 固定画布作为子控件，避免原生桌面把 1380 像素的顶层窗口夹到屏幕宽度。
        // 宿主按可用屏幕显示并允许滚动，时间列仍在同一指定宽度下严格验收。
        QScrollArea host;
        FolderCompareView view;
        host.setWidget(&view);
        host.setWidgetResizable(false);
        view.setPaths(QStringLiteral("/comparison/left"), QStringLiteral("/comparison/right"));
        view.setResult(result);
        auto *model = view.leftTree()->model();
        int column = -1;
        for (int c = 0; c < model->columnCount(); ++c) {
            if (model->headerData(c, Qt::Horizontal).toString() == QStringLiteral("时间差（左−右）"))
                column = c;
        }
        QVERIFY(column >= 0);
        QVERIFY(!view.leftTree()->isColumnHidden(column));
        QVERIFY(!view.rightTree()->isColumnHidden(column));
        const auto textFor = [&](const QString &name) { return indexNamed(model, name).siblingAtColumn(column).data().toString(); };
        QCOMPARE(textFor("sample-0.txt"), QStringLiteral("左新 · +10 s"));
        QCOMPARE(textFor("sample-1.txt"), QStringLiteral("同 · −2 s"));
        QCOMPARE(textFor("sample-5.txt"), QStringLiteral("左新 · +2")
                 + QLocale().decimalPoint() + QStringLiteral("000000001 s"));
        QCOMPARE(textFor("left-only.txt"), QStringLiteral("未知"));
        const QVector<int> ordered = {3, 1, 4, 2, 5, 0};
        QSignalSpy rescan(&view, &FolderCompareView::rescanRequested);
        view.leftTree()->sortByColumn(1, Qt::AscendingOrder);
        QCOMPARE(view.rightTree()->header()->sortIndicatorSection(), -1);
        view.rightTree()->sortByColumn(6, Qt::DescendingOrder);
        QCOMPARE(view.leftTree()->header()->sortIndicatorSection(), -1);
        view.leftTree()->sortByColumn(column, Qt::AscendingOrder);
        for (int i = 0; i < ordered.size(); ++i)
            QCOMPARE(model->index(i, 0).data().toString(), QStringLiteral("sample-%1.txt").arg(ordered.at(i)));
        QCOMPARE(model->index(6, 0).data().toString(), QStringLiteral("left-only.txt"));
        view.rightTree()->sortByColumn(column, Qt::DescendingOrder);
        QCOMPARE(view.leftTree()->header()->sortIndicatorSection(), column);
        QCOMPARE(view.leftTree()->header()->sortIndicatorOrder(), Qt::DescendingOrder);
        QCOMPARE(model->index(0, 0).data().toString(), QStringLiteral("left-only.txt"));
        for (int i = 0; i < ordered.size(); ++i)
            QCOMPARE(model->index(i + 1, 0).data().toString(), QStringLiteral("sample-%1.txt").arg(ordered.at(5 - i)));
        QCOMPARE(rescan.count(), 0);
        auto staged = view.options();
        staged.compareTimestamps = false;
        staged.timeToleranceMs = 100;
        view.setOptions(staged);
        QVERIFY(view.statusExplanation(indexNamed(model, "sample-0.txt")).contains(QStringLiteral("2000 ms")));
        QCOMPARE(textFor("sample-0.txt"), QStringLiteral("左新 · +10 s"));
        view.setOptions(Folder::Options());
        view.findChild<QToolButton *>(QStringLiteral("folderOptionsToggle"))->setChecked(true);
        view.resize(1380, 640);
        host.resize(view.size().boundedTo(QGuiApplication::primaryScreen()->availableGeometry().size()));
        host.show();
        view.show();
        QTest::qWait(20);
        QVERIFY(view.isVisible());
        QVERIFY(!view.isWindow());
        QCOMPARE(view.width(), 1380);
        for (auto *tree : {view.leftTree(), view.rightTree()})
            QVERIFY(tree->columnViewportPosition(column) + tree->columnWidth(column)
                    <= tree->viewport()->width());
        const QString capture = qEnvironmentVariable("LQCOMPARE_FOLDER_TIME_CAPTURE");
        if (!capture.isEmpty())
            QVERIFY(view.grab().save(capture));
        // 大差值相差 1 ns 仍须分开，不能先转 double 再排序。
        Folder::Result precise;
        for (qint64 nanoseconds : {6000000000000000001LL, 6000000000000000000LL}) {
            auto entry = result.entries.first();
            entry.relativePath = entry.left.info.name = QString::number(nanoseconds);
            entry.left.info.lastModified = Files::FileTime::fromNanosecondsSinceEpoch(nanoseconds);
            entry.right.info.lastModified = Files::FileTime::fromNanosecondsSinceEpoch(0);
            precise.entries.append(entry);
        }
        view.setResult(precise);
        view.leftTree()->sortByColumn(column, Qt::AscendingOrder);
        QCOMPARE(model->index(0, 0).data().toString(), QStringLiteral("6000000000000000000"));
        QCOMPARE(model->index(1, 0).data().toString(), QStringLiteral("6000000000000000001"));
        result.timestampsCompared = false;
        view.setResult(result);
        QCOMPARE(textFor("sample-0.txt"), QStringLiteral("已忽略"));
        QCOMPARE(rescan.count(), 0);
    }

    // -------------------------------------------------------------------------
    // DIR-011 条目状态判定与语义
    //
    // 这一族用例刻意**不**复述 `Tests/EntryStatus` 里那张纯函数真值表，
    // 而是回答另一个问题：表里的每一条，在**真的目录树**、真的引擎、
    // 真的视图上是不是也成立。两边的用例数不重要，重要的是同一条判据
    // 既有脱离文件系统的部分，也有穿过文件系统的部分。
    // -------------------------------------------------------------------------

    // DIR-011 第 1 条：内容证据与主状态是两维。
    // 判据不是「字段存不存在」，而是**主状态相同的两个条目可以带着不同的证据**：
    // 同为「不同」的两对文件，一对是逐字节读出来的，另一对只要大小不等就定案，
    // 后者一个字节都没读过。压成一维（哪怕只是压成一个布尔）迟早会让某个
    // 消费点把「没读」当成「读过」。
    void contentEvidenceSeparatesProofFromNeverReading()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/size.bin", "abc"));
        QVERIFY(writeFile(pair.right + "/size.bin", "abcdef"));
        QVERIFY(writeFile(pair.left + "/bytes.bin", "abc"));
        QVERIFY(writeFile(pair.right + "/bytes.bin", "abd"));
        QVERIFY(writeFile(pair.left + "/same.bin", "abc"));
        QVERIFY(writeFile(pair.right + "/same.bin", "abc"));

        const auto result = Folder::compare(pair.left, pair.right);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        const auto *size = findEntry(result, "size.bin");
        const auto *bytes = findEntry(result, "bytes.bin");
        const auto *same = findEntry(result, "same.bin");
        QVERIFY(size && bytes && same);

        // 大小不同就足以定案：内容这一维因此停在「未比较」。
        // 如果这里被写成「字节不同」，报表就会声称读过内容——而它没有。
        QCOMPARE(size->status, Folder::Status::Different);
        QCOMPARE(size->contentEvidence, Folder::ContentEvidence::NotCompared);
        QCOMPARE(bytes->status, Folder::Status::Different);
        QCOMPARE(bytes->contentEvidence, Folder::ContentEvidence::ByteDifferent);
        QCOMPARE(same->status, Folder::Status::Same);
        QCOMPARE(same->contentEvidence, Folder::ContentEvidence::ByteIdentical);

        // 「这份证据能不能证明内容相同」必须由证据自己回答。主状态为「不同」的
        // 条目也带着一份证据——靠主状态去反推就把两维重新粘回一维了。
        QVERIFY(Folder::contentEvidenceProvesIdentity(Folder::ContentEvidence::ByteIdentical));
        QVERIFY(!Folder::contentEvidenceProvesIdentity(Folder::ContentEvidence::ByteDifferent));
        QVERIFY(!Folder::contentEvidenceProvesIdentity(Folder::ContentEvidence::NotCompared));
    }

    // DIR-011 第 1 条：部分比较是**第三种**证据，既不是「相同」也不是「未比较」。
    // 「一个字节都没读」和「读了前 N 个字节、后面不知道」在同步场景里
    // 触发的动作完全不同，所以证据这一维必须能把它们分开。
    void partialComparisonIsItsOwnEvidence()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/tail.bin", "ABCD-one"));
        QVERIFY(writeFile(pair.right + "/tail.bin", "ABCD-two"));

        Folder::Options options;
        options.compareFirstBytes = 4;
        const auto result = Folder::compare(pair.left, pair.right, options);
        const auto *entry = findEntry(result, "tail.bin");
        QVERIFY(entry);
        QCOMPARE(entry->contentEvidence, Folder::ContentEvidence::Partial);
        QVERIFY(entry->partialComparison());
        QVERIFY(entry->contentEvidence != Folder::ContentEvidence::NotCompared);
        QVERIFY(!Folder::contentEvidenceProvesIdentity(entry->contentEvidence));
        QVERIFY(!Folder::contentEvidenceCoversWholeContent(entry->contentEvidence));
        QVERIFY(!result.complete);
    }

    // DIR-011 第 1 条：内容比对被关掉时，证据是「未比较」而不是「相同」。
    // 这是第 3 条那句「内容未读完不得归为相同」在开关上的样子。
    void disabledContentComparisonReportsNotCompared()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/same.txt", "same"));
        QVERIFY(writeFile(pair.right + "/same.txt", "same"));
        Folder::Options options;
        options.compareContent = false;
        const auto result = Folder::compare(pair.left, pair.right, options);
        const auto *entry = findEntry(result, "same.txt");
        QVERIFY(entry);
        QVERIFY(entry->status != Folder::Status::Same);
        QCOMPARE(entry->contentEvidence, Folder::ContentEvidence::NotCompared);
        QVERIFY(!result.complete);
    }

    // DIR-011 第 2 条：时间关系是**独立**的一维，不参与主状态。
    // 两侧内容完全相同的两个文件只因为修改时间不同，主状态必须仍是「相同」；
    // 同时「哪一侧较新」也要说得出来。做成第四种主状态就得在两者之间二选一，
    // 而它们其实同时成立。
    void timeRelationIsSeparateFromMainStatus()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/left-newer.txt", "same"));
        QVERIFY(writeFile(pair.right + "/left-newer.txt", "same"));
        QVERIFY(writeFile(pair.left + "/right-newer.txt", "same"));
        QVERIFY(writeFile(pair.right + "/right-newer.txt", "same"));
        QVERIFY(writeFile(pair.left + "/orphan.txt", "same"));

        std::unique_ptr<Files::FileSystem> fs(Files::createNativeFileSystem());
        Files::ErrorCode error;
        const qint64 base = 1600000000; // 固定时刻：结论不随运行时间漂移。
        const auto stamp = [&](const QString &path, qint64 seconds) {
            return fs->setTimes(path, Files::FileTime::fromUnixTime(seconds, 0), {}, &error);
        };
        QVERIFY(stamp(pair.left + "/left-newer.txt", base + 600));
        QVERIFY(stamp(pair.right + "/left-newer.txt", base));
        QVERIFY(stamp(pair.left + "/right-newer.txt", base));
        QVERIFY(stamp(pair.right + "/right-newer.txt", base + 600));
        QVERIFY(stamp(pair.left + "/orphan.txt", base));

        const auto result = Folder::compare(pair.left, pair.right);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        const auto *leftNewer = findEntry(result, "left-newer.txt");
        const auto *rightNewer = findEntry(result, "right-newer.txt");
        const auto *orphan = findEntry(result, "orphan.txt");
        QVERIFY(leftNewer && rightNewer && orphan);

        QCOMPARE(leftNewer->status, Folder::Status::Same);
        QCOMPARE(leftNewer->timeRelation, Folder::TimeRelation::LeftNewer);
        QCOMPARE(rightNewer->status, Folder::Status::Same);
        QCOMPARE(rightNewer->timeRelation, Folder::TimeRelation::RightNewer);
        // 孤儿项没有对侧时间可比：这里必须是「未知」。塌成「两侧相同」是错的，
        // 把缺失读成「零纳秒」再和真实时间比出「右侧较新」更是错的——
        // 后者会凭空给出一个方向，而方向是同步动作的依据。
        QCOMPARE(orphan->status, Folder::Status::LeftOnly);
        QCOMPARE(orphan->timeRelation, Folder::TimeRelation::Unknown);
    }

    // DIR-011 第 3 条：内容未读完不得归为相同。
    // 「没展开」和「展开后确实是空的」在结果上长得一模一样（都是「没有子条目」），
    // 而结论相反：前者什么都不能说，后者是货真价实的「相同」。
    void unreadDirectoryIsNeverSummarisedAsSame()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/sub/same.txt", "same"));
        QVERIFY(writeFile(pair.right + "/sub/same.txt", "same"));
        QVERIFY(QDir().mkpath(pair.left + "/blank"));
        QVERIFY(QDir().mkpath(pair.right + "/blank"));

        // 先证明这两个目录真的读过之后是「相同」——否则下面那条
        //「未读 ≠ 相同」可能只是因为它们本来就是不同的东西。
        const auto deep = Folder::compare(pair.left, pair.right);
        QVERIFY2(deep.error.isEmpty(), qPrintable(deep.error));
        QCOMPARE(findEntry(deep, "sub")->status, Folder::Status::Same);
        QCOMPARE(findEntry(deep, "blank")->status, Folder::Status::Same);
        QVERIFY(deep.complete);

        Folder::Options shallow;
        shallow.recursive = false;
        const auto notRead = Folder::compare(pair.left, pair.right, shallow);
        for (const char *name : {"sub", "blank"}) {
            const auto *entry = findEntry(notRead, QString::fromLatin1(name));
            QVERIFY2(entry, name);
            QCOMPARE(entry->status, Folder::Status::Unknown);
            // 未知不等于被排除：它仍在比较范围内，只是没读完。
            QVERIFY(entry->inComparison());
        }
        QVERIFY(findEntry(notRead, "blank")->explanation.contains(QStringLiteral("未展开")));
        QVERIFY(!notRead.complete);
    }

    // DIR-011 第 3 条：两侧均改 / 冲突只能由**有效基线**推导。
    // 两份当前文件永远推不出「谁先动的手」，所以没有基线时这两档一个都不许出现；
    // 传进来一份坏基线也不能凑合着用——那会让「无效」和「没有」得出不同结论。
    void baselineDerivedStatesNeedAValidBaseline()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/retyped.txt", "SAME-V2"));
        QVERIFY(writeFile(pair.right + "/retyped.txt", "SAME-V2"));
        QVERIFY(writeFile(pair.left + "/clash.txt", "LEFT"));
        QVERIFY(writeFile(pair.right + "/clash.txt", "RIGHT"));

        const auto withoutBaseline = Folder::compare(pair.left, pair.right);
        QVERIFY(!withoutBaseline.baselineApplied);
        for (const auto &entry : withoutBaseline.entries) {
            QVERIFY(entry.status != Folder::Status::BothChanged);
            QVERIFY(entry.status != Folder::Status::Conflict);
        }

        const auto ancestor = [] {
            Folder::AncestorRecord record;
            // 尺寸与时间都和两侧当前值不同 →「这一侧相对祖先动过」成立。
            record.size = 1;
            record.modified = Files::FileTime::fromUnixTime(1000, 0);
            return record;
        };
        Folder::BaselineView baseline;
        baseline.valid = true;
        baseline.leftRoot = pair.left;
        baseline.rightRoot = pair.right;
        baseline.ancestors.insert(QStringLiteral("retyped.txt"), ancestor());
        baseline.ancestors.insert(QStringLiteral("clash.txt"), ancestor());
        QVERIFY(Folder::validateBaselineView(baseline).isEmpty());

        const auto withBaseline = Folder::compare(pair.left, pair.right, Folder::Options(),
                                                  nullptr, Folder::Progress(), nullptr, &baseline);
        QVERIFY(withBaseline.baselineApplied);
        // 两侧都动过、且改法一致（当前内容仍然相同）→ 同步无害。
        QCOMPARE(findEntry(withBaseline, "retyped.txt")->status, Folder::Status::BothChanged);
        // 两侧都动过、但改出了不同内容 → 必须由人决定。
        QCOMPARE(findEntry(withBaseline, "clash.txt")->status, Folder::Status::Conflict);

        Folder::BaselineView broken = baseline;
        broken.rightRoot.clear();
        QVERIFY(!Folder::validateBaselineView(broken).isEmpty());
        const auto rejected = Folder::compare(pair.left, pair.right, Folder::Options(),
                                             nullptr, Folder::Progress(), nullptr, &broken);
        QVERIFY(!rejected.baselineApplied);
        for (const auto &entry : rejected.entries) {
            QVERIFY(entry.status != Folder::Status::BothChanged);
            QVERIFY(entry.status != Folder::Status::Conflict);
        }
        // 基线只**细化**结论，不推翻结论：同一对文件在坏基线下仍是「不同」，
        // 不该退化成一团「未知」。
        QCOMPARE(findEntry(rejected, "clash.txt")->status, Folder::Status::Different);
    }

    // DIR-011 第 5 条：父子一致。父目录的结论**就是**子条目汇总结论本身，
    // 不是「两套口径今天碰巧相同」。所以这里把引擎产出的子条目喂回同一个
    // 汇总函数，再和引擎写在父目录上的那一格逐字比对。
    void parentConclusionIsTheSharedAggregateOfItsChildren()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/mixed/same.txt", "same"));
        QVERIFY(writeFile(pair.right + "/mixed/same.txt", "same"));
        QVERIFY(writeFile(pair.left + "/mixed/only-left.txt", "x"));
        QVERIFY(writeFile(pair.left + "/mixed/nested/inner.txt", "same"));
        QVERIFY(writeFile(pair.right + "/mixed/nested/inner.txt", "same"));
        QVERIFY(writeFile(pair.left + "/identical/a.txt", "same"));
        QVERIFY(writeFile(pair.right + "/identical/a.txt", "same"));
        QVERIFY(QDir().mkpath(pair.left + "/void"));
        QVERIFY(QDir().mkpath(pair.right + "/void"));

        const auto result = Folder::compare(pair.left, pair.right);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QVERIFY(result.complete);
        QCOMPARE(findEntry(result, "mixed")->status, Folder::Status::Different);
        QCOMPARE(findEntry(result, "mixed/nested")->status, Folder::Status::Same);
        QCOMPARE(findEntry(result, "identical")->status, Folder::Status::Same);
        QCOMPARE(findEntry(result, "void")->status, Folder::Status::Same);

        for (const char *name : {"mixed", "mixed/nested", "identical", "void"}) {
            const QString parentPath = QString::fromLatin1(name);
            const auto *parentEntry = findEntry(result, parentPath);
            QVERIFY2(parentEntry, name);
            QVector<Folder::ChildStatus> children;
            for (const auto &entry : result.entries) {
                if (entry.relativePath.startsWith(parentPath + QLatin1Char('/')))
                    children.append({entry.status, entry.inComparison()});
            }
            const auto aggregate = Folder::aggregateChildren(children);
            QCOMPARE(aggregate.status, parentEntry->status);
            QCOMPARE(aggregate.hasIncludedDescendants, parentEntry->hasIncludedDescendants);
            // 汇总不许依赖遍历顺序：把子条目反过来喂一遍必须还是同一个结论。
            // （真值表里「错误压过不同」「未知不压过不同」这两条最容易写成
            //   依赖顺序的短路，而目录的枚举顺序来自文件系统，不归我们决定。）
            std::reverse(children.begin(), children.end());
            QCOMPARE(Folder::aggregateChildren(children).status, parentEntry->status);
        }
    }

    // DIR-011 第 4 条：颜色之外还要有图标与文字，且「为什么是这个状态」够得着。
    // 灰度打印与色觉障碍下颜色是第一个失效的信息，所以三者缺一不可。
    void everyStatusRowCarriesAnIconAndExplainsItself()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/same.txt", "same"));
        QVERIFY(writeFile(pair.right + "/same.txt", "same"));
        QVERIFY(writeFile(pair.left + "/diff.txt", "aaa"));
        QVERIFY(writeFile(pair.right + "/diff.txt", "bbb"));
        QVERIFY(writeFile(pair.left + "/only-left.txt", "x"));

        FolderCompareSession session(pair.left, pair.right);
        std::unique_ptr<QWidget> widget(session.createWidget());
        QSignalSpy finished(&session, &FolderCompareSession::scanFinished);
        QVERIFY(session.open());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        auto *view = session.view();
        QVERIFY(view);
        auto *model = view->leftTree()->model();
        QVERIFY(model);

        const int stateColumn = 3; // FolderTreeModel::State
        for (const char *name : {"same.txt", "diff.txt", "only-left.txt"}) {
            const QString fileName = QString::fromLatin1(name);
            const QModelIndex name0 = indexNamed(model, fileName);
            QVERIFY2(name0.isValid(), name);
            const QModelIndex state = name0.sibling(name0.row(), stateColumn);
            QVERIFY(state.isValid());
            QVERIFY(!state.data(Qt::DisplayRole).toString().isEmpty());
            const QVariant decoration = state.data(Qt::DecorationRole);
            QVERIFY(decoration.isValid());
            QVERIFY(!decoration.value<QIcon>().isNull());

            std::unique_ptr<QMenu> menu(view->createStatusMenu(name0));
            QVERIFY(menu);
            auto *why = menu->findChild<QAction *>(QStringLiteral("folderWhyStatusAction"));
            QVERIFY(why);
            QVERIFY(why->isEnabled());
            const QStringList sections = {QStringLiteral("准则"), QStringLiteral("覆盖策略"),
                                         QStringLiteral("最终结论")};
            const QString reason = view->statusExplanation(name0);
            for (const QString &section : sections)
                QVERIFY2(reason.contains(section), qPrintable(reason));
            const auto *entry = findEntry(session.result(), fileName);
            QVERIFY(entry);
            QVERIFY2(reason.contains(Folder::statusLabel(entry->status)), qPrintable(reason));

            // 点开之后不许卡住：弹窗必须是**非模态**的，否则它会在 exec() 里
            // 开一个嵌套事件循环，离屏测试与自动化会一起僵在这一行。
            why->trigger();
            auto *box = view->findChild<QMessageBox *>(QStringLiteral("folderStatusReasonBox"));
            QVERIFY(box);
            QVERIFY(!box->isModal());
            QCOMPARE(box->text(), statusReasonBody(fileName, reason));
            QCOMPARE(box->textFormat(), Qt::PlainText);
            box->close();
            box->deleteLater();
            // 逐个删干净再进下一轮：`findChild` 返回第一个同名对象，
            // 留着上一轮的弹窗会让下一轮的断言读到上一轮的文本。
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        }

        // 图标键必须九档各不相同：全部指向同一个文件等于没有图标。
        QSet<QString> keys;
        for (const auto &row : Folder::mainStatusTable())
            keys.insert(Folder::statusIconKey(row.value));
        QCOMPARE(keys.size(), Folder::mainStatusTable().size());
        session.close();
    }

    void statusMenuTracksTheRequestedFileAcrossProxyChanges_data()
    {
        QTest::addColumn<int>("change");
        QTest::newRow("left-sort") << 0;
        QTest::newRow("right-sort") << 1;
        QTest::newRow("filter-keeps-file") << 2;
    }

    void statusMenuTracksTheRequestedFileAcrossProxyChanges()
    {
        QFETCH(int, change);
        Pair pair;
        for (const auto &name : {"a-same.txt", "b-requested.txt", "c-other.txt", "d-other.txt"}) {
            QVERIFY(writeFile(pair.left + "/" + name, "left"));
            QVERIFY(writeFile(pair.right + "/" + name,
                              QByteArray(name) == "a-same.txt" ? "left" : "rght"));
        }
        FolderCompareSession session(pair.left, pair.right);
        std::unique_ptr<QWidget> widget(session.createWidget());
        QSignalSpy finished(&session, &FolderCompareSession::scanFinished);
        QVERIFY(session.open());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        auto *view = session.view();
        auto *tree = change == 1 ? view->rightTree() : view->leftTree();
        auto *model = tree->model();
        const QString name = QStringLiteral("b-requested.txt");
        const QModelIndex initial = indexNamed(model, name);
        QVERIFY(initial.isValid());
        QCOMPARE(initial.row(), 1);
        const QModelIndex initialSide = initial.siblingAtColumn(change == 1 ? 4 : 0);
        std::unique_ptr<QMenu> menu(view->createStatusMenu(initialSide));
        auto *why = menu->findChild<QAction *>(QStringLiteral("folderWhyStatusAction"));
        QVERIFY(why && why->isEnabled());
        bool changed = false, enabled = false;
        QTimer::singleShot(0, menu.get(), [&] {
            if (change == 2)
                view->setStatusFilter(int(Folder::Status::Different));
            else
                tree->sortByColumn(change == 1 ? 4 : 0, Qt::DescendingOrder);
            const QModelIndex current = indexNamed(model, name);
            changed = current.isValid() && current.row() != 1;
            enabled = why->isEnabled();
            if (enabled) why->trigger();
            menu->close();
        });
        QTimer::singleShot(5000, menu.get(), [&] { menu->close(); });
        menu->exec(QPoint(20, 20));
        QVERIFY(changed);
        QVERIFY(enabled);
        auto *box = view->findChild<QMessageBox *>(QStringLiteral("folderStatusReasonBox"));
        QVERIFY(box);
        QCOMPARE(box->text(), statusReasonBody(name, view->statusExplanation(indexNamed(model, name))));
        QCOMPARE(box->textFormat(), Qt::PlainText);
        box->close();
        QCOMPARE(finished.count(), 1);
    }

    void statusMenuInvalidatesRemovedOrRescannedRows_data()
    {
        QTest::addColumn<int>("change");
        QTest::newRow("filtered-out-file") << 0;
        QTest::newRow("rescanned-removed-file") << 1;
        QTest::newRow("rescanned-same-path") << 2;
    }

    void statusMenuInvalidatesRemovedOrRescannedRows()
    {
        QFETCH(int, change);
        Pair pair;
        const QString selected = QStringLiteral("a-requested.txt");
        QVERIFY(writeFile(pair.left + "/" + selected, "same"));
        QVERIFY(writeFile(pair.right + "/" + selected, "same"));
        QVERIFY(writeFile(pair.left + "/other.txt", "left"));
        QVERIFY(writeFile(pair.right + "/other.txt", "rght"));
        FolderCompareSession session(pair.left, pair.right);
        std::unique_ptr<QWidget> widget(session.createWidget());
        QSignalSpy finished(&session, &FolderCompareSession::scanFinished);
        QVERIFY(session.open());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        auto *view = session.view();
        auto *model = view->leftTree()->model();
        const QModelIndex row = indexNamed(model, selected);
        QVERIFY(row.isValid());
        std::unique_ptr<QMenu> menu(view->createStatusMenu(row));
        auto *why = menu->findChild<QAction *>(QStringLiteral("folderWhyStatusAction"));
        QVERIFY(why && why->isEnabled());

        bool changed = false, completed = false, enabledAfter = true;
        const auto finish = [&] {
            completed = true;
            enabledAfter = why->isEnabled();
            // Only trigger on the safe disabled path. The baseline fails by
            // leaving the action enabled, without dereferencing stale memory.
            if (!enabledAfter) why->trigger();
            menu->close();
        };
        if (change != 0) {
            connect(&session, &FolderCompareSession::scanFinished, menu.get(),
                    [&](const Folder::Result &) { finish(); });
        }
        QTimer::singleShot(0, menu.get(), [&] {
            if (change == 0) {
                view->setStatusFilter(int(Folder::Status::Different));
                changed = !indexNamed(model, selected).isValid();
                finish();
            } else {
                const bool externalEdit = change == 1
                    ? QFile::remove(pair.left + "/" + selected)
                        && QFile::remove(pair.right + "/" + selected)
                    : writeFile(pair.right + "/" + selected, "different");
                changed = externalEdit && session.reload();
                if (!changed) menu->close();
            }
        });
        QTimer::singleShot(5000, menu.get(), [&] { menu->close(); });
        menu->exec(QPoint(20, 20));
        QVERIFY(changed);
        QVERIFY(completed);
        QCOMPARE(finished.count(), change == 0 ? 1 : 2);
        QCOMPARE(indexNamed(model, selected).isValid(), change == 2);
        QVERIFY(!enabledAfter);
        QVERIFY(!view->findChild<QMessageBox *>(QStringLiteral("folderStatusReasonBox")));

        const QModelIndex stillVisible = indexNamed(model, QStringLiteral("other.txt"));
        QVERIFY(stillVisible.isValid());
        std::unique_ptr<QMenu> fresh(view->createStatusMenu(stillVisible));
        auto *freshAction = fresh->findChild<QAction *>(QStringLiteral("folderWhyStatusAction"));
        QVERIFY(freshAction && freshAction->isEnabled());
        freshAction->trigger();
        auto *box = view->findChild<QMessageBox *>(QStringLiteral("folderStatusReasonBox"));
        QVERIFY(box);
        QCOMPARE(box->text(), statusReasonBody(QStringLiteral("other.txt"), view->statusExplanation(stillVisible)));
        QCOMPARE(box->textFormat(), Qt::PlainText);
        box->close();
    }

    void statusReasonDisplaysExactRelativePathInPlainBody_data()
    {
        QTest::addColumn<QString>("relative");
        QTest::addColumn<QString>("display");
        QTest::newRow("portable-unicode-literal-entity-and-arg")
            << QStringLiteral("资料/%1 &amp; \U0001f680 %2.txt")
            << QStringLiteral("资料/%1 &amp; \U0001f680 %2.txt");
        QTest::newRow("portable-literal-middle-dot")
            << QStringLiteral("资料/·file.txt")
            << QStringLiteral("资料/\\u00B7file.txt");
#ifndef Q_OS_WIN
        // These are genuine POSIX names, not valid Windows filenames.
        QTest::newRow("markup-and-component-edge-spaces")
            << QStringLiteral(" dir / <img src=x>.txt ")
            << QStringLiteral("·dir·/·<img src=x>.txt·");
        QTest::newRow("line-and-tab-in-name")
            << QStringLiteral("dir/line\n\tfile.txt")
            << QStringLiteral("dir/line\\n\\tfile.txt");
        QTest::newRow("literal-escape-spelling")
            << QStringLiteral("dir/line\\n\\tfile.txt")
            << QStringLiteral("dir/line\\\\n\\\\tfile.txt");
#endif
    }

    void statusReasonDisplaysExactRelativePathInPlainBody()
    {
        QFETCH(QString, relative);
        QFETCH(QString, display);
        Pair pair;
        const QString leftPath = pair.left + QLatin1Char('/') + relative;
        const QString rightPath = pair.right + QLatin1Char('/') + relative;
        QVERIFY(writeFile(leftPath, "left"));
        QVERIFY(writeFile(rightPath, "rght"));
        FolderCompareSession session(pair.left, pair.right);
        std::unique_ptr<QWidget> widget(session.createWidget());
        QSignalSpy finished(&session, &FolderCompareSession::scanFinished);
        QVERIFY(session.open());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        const auto *entry = findEntry(session.result(), relative);
        QVERIFY(entry);
        auto *view = session.view();
        const QString leaf = relative.mid(relative.lastIndexOf(QLatin1Char('/')) + 1);
        const QModelIndex index = indexNamed(view->leftTree()->model(), leaf);
        QVERIFY(index.isValid());
        std::unique_ptr<QMenu> menu(view->createStatusMenu(index));
        auto *action = menu->findChild<QAction *>(QStringLiteral("folderWhyStatusAction"));
        QVERIFY(action && action->isEnabled());
        action->trigger();
        auto *box = view->findChild<QMessageBox *>(QStringLiteral("folderStatusReasonBox"));
        QVERIFY(box && !box->isModal());
        // Native macOS message boxes do not reliably display a window title.
        // The actual visible message must identify the exact relative path.
        QCOMPARE(box->text(), statusReasonBody(display, view->statusExplanation(index)));
        QCOMPARE(box->textFormat(), Qt::PlainText);
        QFile left(leftPath), right(rightPath);
        QVERIFY(left.open(QIODevice::ReadOnly));
        QVERIFY(right.open(QIODevice::ReadOnly));
        QCOMPARE(left.readAll(), QByteArray("left"));
        QCOMPARE(right.readAll(), QByteArray("rght"));
        box->close();
    }

    void statusReasonDistinguishesRawBytesFromLiteralEscapes()
    {
        // Raw byte names are normally produced by POSIX enumeration. Use the
        // lossless surrogate representation here so the display contract is
        // also tested on filesystems which cannot create such a filename.
        const QStringList names{
            QStringLiteral("raw") + QChar(0xdcff) + QStringLiteral(".txt"),
            QStringLiteral("raw") + QChar(0xdcfe) + QStringLiteral(".txt"),
            QStringLiteral("raw\\xFF.txt"),
            QStringLiteral(" file.txt"),
            QStringLiteral("·file.txt"),
        };
        const QStringList displayed{
            QStringLiteral("raw\\xFF.txt"),
            QStringLiteral("raw\\xFE.txt"),
            QStringLiteral("raw\\\\xFF.txt"),
            QStringLiteral("·file.txt"),
            QStringLiteral("\\u00B7file.txt"),
        };
        Folder::Result result;
        for (const auto &name : names) {
            Folder::Entry entry;
            entry.relativePath = entry.left.info.name = entry.right.info.name = name;
            entry.left.kind = entry.right.kind = Folder::Kind::File;
            entry.left.info.exists = entry.right.info.exists = true;
            entry.status = Folder::Status::Different;
            entry.contentEvidence = Folder::ContentEvidence::ByteDifferent;
            result.entries.append(entry);
        }
        FolderCompareView view;
        view.setResult(result);
        QSet<QString> seen;
        for (int i = 0; i < names.size(); ++i) {
            const QModelIndex index = indexNamed(view.leftTree()->model(), names[i]);
            QVERIFY(index.isValid());
            std::unique_ptr<QMenu> menu(view.createStatusMenu(index));
            auto *action = menu->findChild<QAction *>(QStringLiteral("folderWhyStatusAction"));
            QVERIFY(action && action->isEnabled());
            action->trigger();
            auto *box = view.findChild<QMessageBox *>(QStringLiteral("folderStatusReasonBox"));
            QVERIFY(box);
            const QString body = box->text();
            QCOMPARE(body, statusReasonBody(displayed[i], view.statusExplanation(index)));
            QCOMPARE(box->textFormat(), Qt::PlainText);
            QVERIFY(!seen.contains(body.section(QLatin1Char('\n'), 0, 0)));
            seen.insert(body.section(QLatin1Char('\n'), 0, 0));
            box->close();
            box->deleteLater();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        }
        QCOMPARE(seen.size(), names.size());
    }

    // DIR-011 第 1 条的消费点守卫。状态整数要经「模型角色 → 下拉数据 → 筛选」三跳，
    // 任一跳拿到越界值都不许把列表清空——「一整屏空白」是最难归因的一种失败，
    // 用户会以为自己选中的是某个状态。
    void statusFilterRejectsIntegersOutsideTheMainStatusTable()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/same.txt", "same"));
        QVERIFY(writeFile(pair.right + "/same.txt", "same"));
        QVERIFY(writeFile(pair.left + "/diff.txt", "aaa"));
        QVERIFY(writeFile(pair.right + "/diff.txt", "bbb"));

        FolderCompareSession session(pair.left, pair.right);
        std::unique_ptr<QWidget> widget(session.createWidget());
        QSignalSpy finished(&session, &FolderCompareSession::scanFinished);
        QVERIFY(session.open());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        auto *view = session.view();
        QVERIFY(view);
        auto *model = view->leftTree()->model();
        auto *filter = view->findChild<QComboBox *>(QStringLiteral("folderStatusFilter"));
        QVERIFY(filter);
        const int all = model->rowCount();
        QCOMPARE(all, 2);

        // 下拉里的每一档都来自主状态表：界面不另写一份清单，
        // 否则新增一档状态时界面会静默落后一格。
        for (const auto &row : Folder::mainStatusTable())
            QVERIFY2(filter->findData(int(row.value)) >= 0, row.identifier);
        QVERIFY(filter->findData(-1) >= 0);
        QVERIFY(filter->findData(-2) >= 0);

        view->setStatusFilter(9999);
        QCOMPARE(model->rowCount(), all);
        QCOMPARE(filter->currentData().toInt(), -1);
        view->setStatusFilter(-7);
        QCOMPARE(model->rowCount(), all);
        QCOMPARE(filter->currentData().toInt(), -1);

        view->setStatusFilter(int(Folder::Status::Different));
        QCOMPARE(model->rowCount(), 1);
        QCOMPARE(model->index(0, 0).data().toString(), QStringLiteral("diff.txt"));
        // 两个哨兵值是本类自己的语义，不能被「越界就回落到全部」这条规则顺手吃掉。
        view->setStatusFilter(-2);
        QCOMPARE(model->rowCount(), 1);
        view->setStatusFilter(-1);
        QCOMPARE(model->rowCount(), all);
        session.close();
    }

    // -----------------------------------------------------------------------
    // J 组：DIR-012 状态着色与图标
    //
    // 五条标准里第 1 条的后半句、第 3 条、第 4 条与第 5 条的界面那一半
    // **必须**链接 QtWidgets，因此它们在这里；配色表自身合不合规、
    // 对比度与色觉判据、配色文件往返在 `Tests/StatusPalette`（纯 QtCore）。
    // -----------------------------------------------------------------------

    // DIR-012 第 1 条后半句：图标随主题切换自动适配深浅。
    // 九张资源图是中性灰描边（DIR-011 刻意的取舍：不同形状而不是不同颜色），
    // 深色主题上原样用几乎看不见，因此配色方案必须连图标一起换。
    void statusIconsAreTintedByTheSchemeAndFollowTheTheme()
    {
        const auto &standard = Folder::colorSchemeByIdentifier(Folder::defaultColorSchemeIdentifier());
        for (const auto &descriptor : Folder::mainStatusTable()) {
            const QIcon lightIcon = themedStatusIcon(descriptor.value, standard, false);
            const QIcon darkIcon = themedStatusIcon(descriptor.value, standard, true);
            QVERIFY2(!lightIcon.isNull(), qPrintable(Folder::statusIdentifier(descriptor.value)));
            QVERIFY2(!darkIcon.isNull(), qPrintable(Folder::statusIdentifier(descriptor.value)));
            const double light = meanOpaqueLightness(lightIcon);
            const double dark = meanOpaqueLightness(darkIcon);
            // 两边都算得出来 —— 全透明（也就是「图标没加载出来」）会让下面两条
            // 断言一起通过，而那正是最需要被抓住的一种失败。
            QVERIFY2(light >= 0.0, qPrintable(Folder::statusIdentifier(descriptor.value)));
            QVERIFY2(dark >= 0.0, qPrintable(Folder::statusIdentifier(descriptor.value)));
            // 深色主题那一档必须明显更亮。一个「只管前景色、不管图标」的实现
            // 会给出两张一模一样的图，这里当场红。
            QVERIFY2(dark > light + 40.0,
                     qPrintable(QStringLiteral("%1: 深 %2 / 浅 %3")
                                    .arg(Folder::statusIdentifier(descriptor.value))
                                    .arg(dark)
                                    .arg(light)));
        }
        // 换方案必须换出不同的图标：不然「配色方案可切换」在图标这一半是假的。
        const auto &contrast = Folder::colorSchemeByIdentifier(QStringLiteral("high-contrast"));
        const double standardDark =
            meanOpaqueLightness(themedStatusIcon(Folder::Status::Different, standard, true));
        const double contrastDark =
            meanOpaqueLightness(themedStatusIcon(Folder::Status::Different, contrast, true));
        QVERIFY(qAbs(standardDark - contrastDark) > 5.0);
    }

    // DIR-012 第 3 条：颜色仅作为辅助，状态图标与文字提示必须同时存在。
    //
    // 这条在界面上是「三样同时在」：状态列的**文字**、**图标**，以及配色给的
    // **颜色**。颜色在任何一套方案下都必须能给出来（否则那一档退化成默认前景色，
    // 与「这一档不重要」看起来一样）。逐套方案都要查——只查默认方案的话，
    // 「导入的自定义配色缺了一档」这条最可能的坏法完全测不到。
    void everySchemeStillCarriesTextAndIconInTheRow()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/same.txt", "same"));
        QVERIFY(writeFile(pair.right + "/same.txt", "same"));
        QVERIFY(writeFile(pair.left + "/diff.txt", "aaa"));
        QVERIFY(writeFile(pair.right + "/diff.txt", "bbb"));
        QVERIFY(writeFile(pair.left + "/only-left.txt", "x"));

        FolderCompareSession session(pair.left, pair.right);
        std::unique_ptr<QWidget> widget(session.createWidget());
        QSignalSpy finished(&session, &FolderCompareSession::scanFinished);
        QVERIFY(session.open());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        auto *view = session.view();
        QVERIFY(view);
        auto *model = view->leftTree()->model();
        QVERIFY(model);
        const int stateColumn = 3;

        for (const auto &scheme : Folder::colorSchemeTable()) {
            view->setColorScheme(scheme.identifier);
            QCOMPARE(view->colorSchemeId(), scheme.identifier);
            for (const char *name : {"same.txt", "diff.txt", "only-left.txt"}) {
                const QModelIndex name0 = indexNamed(model, QString::fromLatin1(name));
                QVERIFY2(name0.isValid(), name);
                const QModelIndex state = name0.sibling(name0.row(), stateColumn);
                const QString where = QStringLiteral("%1/%2").arg(scheme.identifier, QString::fromLatin1(name));
                // 文字
                QVERIFY2(!state.data(Qt::DisplayRole).toString().isEmpty(), qPrintable(where));
                // 图标
                const QVariant decoration = state.data(Qt::DecorationRole);
                QVERIFY2(decoration.isValid(), qPrintable(where));
                QVERIFY2(!decoration.value<QIcon>().isNull(), qPrintable(where));
                // 颜色
                const QVariant foreground = state.data(Qt::ForegroundRole);
                QVERIFY2(foreground.isValid(), qPrintable(where));
                QVERIFY2(foreground.value<QBrush>().color().isValid(), qPrintable(where));
            }
        }
        session.close();
    }

    // DIR-012 第 4 条：着色方案切换立即重绘列表，不需要重新扫描。
    void switchingColourSchemeRepaintsWithoutRescanning()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/sub/diff.txt", "aaa"));
        QVERIFY(writeFile(pair.right + "/sub/diff.txt", "bbb"));
        QVERIFY(writeFile(pair.left + "/same.txt", "same"));
        QVERIFY(writeFile(pair.right + "/same.txt", "same"));

        FolderCompareSession session(pair.left, pair.right);
        std::unique_ptr<QWidget> widget(session.createWidget());
        QSignalSpy finished(&session, &FolderCompareSession::scanFinished);
        QVERIFY(session.open());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        auto *view = session.view();
        QVERIFY(view);
        auto *model = view->leftTree()->model();
        QVERIFY(model);
        const int entryCount = model->rowCount();

        // 「不需要重新扫描」这一条必须被正面钉住：`rescanRequested` 上的
        // spy 计数为 0 才是证据。只断言「颜色变了」的话，一个既重绘又重扫的
        // 实现照样绿——而它在大目录上要等好几秒，用户只是换了个颜色。
        QSignalSpy rescan(view, &FolderCompareView::rescanRequested);
        QSignalSpy changed(view, &FolderCompareView::colorSchemeChanged);

        const QModelIndex before = indexNamed(model, QStringLiteral("same.txt"));
        QVERIFY(before.isValid());
        const QColor beforeColor =
            before.sibling(before.row(), 3).data(Qt::ForegroundRole).value<QBrush>().color();

        QSignalSpy repaint(model, &QAbstractItemModel::dataChanged);
        view->setColorScheme(QStringLiteral("high-contrast"));

        QCOMPARE(view->colorSchemeId(), QStringLiteral("high-contrast"));
        QCOMPARE(changed.count(), 1);
        QCOMPARE(rescan.count(), 0);
        // 逐行重画：每一行都要收到通知，只发一个「整体变了」是不够的——
        // 树形模型里没有哪一次单个 dataChanged 能覆盖全部子行。
        QVERIFY2(repaint.count() > 0, "切换配色没有发出任何 dataChanged");
        QVERIFY2(repaint.count() >= entryCount, qPrintable(QStringLiteral("重绘 %1 次 / %2 行")
                                                              .arg(repaint.count())
                                                              .arg(entryCount)));
        // 结果集没动过：重扫会让条目数或颜色之外的字段变化。
        QCOMPARE(model->rowCount(), entryCount);

        const QModelIndex after = indexNamed(model, QStringLiteral("same.txt"));
        QVERIFY(after.isValid());
        const QColor afterColor =
            after.sibling(after.row(), 3).data(Qt::ForegroundRole).value<QBrush>().color();
        QVERIFY(beforeColor.isValid());
        QVERIFY(afterColor.isValid());
        QVERIFY2(beforeColor != afterColor, "换了方案但颜色没变");
        // 下拉选中项与「实际生效的」必须一致（两条链）。
        auto *combo = view->findChild<QComboBox *>(QStringLiteral("folderColorScheme"));
        QVERIFY(combo);
        QCOMPARE(combo->currentData().toString(), view->colorSchemeId());
        // 换回同一个方案不该再发一次「用户改了配色」。
        const int changedBefore = changed.count();
        view->setColorScheme(QStringLiteral("high-contrast"));
        QCOMPARE(changed.count(), changedBefore);
        session.close();
    }

    // DIR-012 第 5 条：自定义颜色可导出为配色文件并分享。
    // 菜单项本身会开原生文件对话框（离屏环境下会一直等），因此这里只断言
    // 两个入口在、并且**不带对话框**的那两个方法真的能把色值写出去读回来。
    void colourSchemeCanBeExportedImportedAndShared()
    {
        Pair pair;
        QVERIFY(writeFile(pair.left + "/diff.txt", "aaa"));
        QVERIFY(writeFile(pair.right + "/diff.txt", "bbb"));

        FolderCompareSession session(pair.left, pair.right);
        std::unique_ptr<QWidget> widget(session.createWidget());
        QSignalSpy finished(&session, &FolderCompareSession::scanFinished);
        QVERIFY(session.open());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        auto *view = session.view();
        QVERIFY(view);
        auto *model = view->leftTree()->model();
        QVERIFY(model);
        auto *combo = view->findChild<QComboBox *>(QStringLiteral("folderColorScheme"));
        QVERIFY(combo);

        std::unique_ptr<QMenu> menu(view->createColorSchemeMenu());
        QVERIFY(menu);
        auto *exportAction = menu->findChild<QAction *>(QStringLiteral("folderColorSchemeExport"));
        auto *importAction = menu->findChild<QAction *>(QStringLiteral("folderColorSchemeImport"));
        QVERIFY(exportAction);
        QVERIFY(importAction);
        QVERIFY(exportAction->isEnabled());
        QVERIFY(importAction->isEnabled());

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("shared.")
                                          + Folder::colorSchemeFileExtension());

        // 先把当前方案换成非默认那一套，导出的内容才带得出「导出的是哪一套」：
        // 停在出厂默认时，下面那句「文件里应当写着 high-contrast」会落空，
        // 而那正是「导出的是**当前**配色」这条语义的证据。
        view->setColorScheme(QStringLiteral("high-contrast"));
        QCOMPARE(view->colorSchemeId(), QStringLiteral("high-contrast"));

        QStringList problems;
        QVERIFY2(view->exportColorScheme(path, &problems), qPrintable(problems.join(QStringLiteral(" | "))));
        QVERIFY(QFile::exists(path));

        // 手改文件模拟「同事发来的自定义配色」：只改标识符与色值，不改覆盖结构。
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QByteArray bytes = file.readAll();
        file.close();
        QVERIFY2(bytes.contains("\"identifier\": \"high-contrast\""), bytes.constData());
        // 顺手把「不同」这一档改成别的颜色：自定义配色的意义就在这里，
        // 只换一个标识符的话，一个「导入时其实读的是出厂表」的实现照样能过。
        QVERIFY2(bytes.contains("\"#7a3b00\""), bytes.constData());
        bytes.replace("\"identifier\": \"high-contrast\"", "\"identifier\": \"colleague-mix\"");
        bytes.replace("#7a3b00", "#005f73");
        QVERIFY(bytes.contains("\"colleague-mix\""));
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QVERIFY(file.write(bytes) == bytes.size());
        file.close();

        // 从同一个文件读回那份「同事的配色」，用作逐像素比对的真值。
        Folder::ColorScheme colleague;
        QStringList colleagueProblems;
        QVERIFY2(Folder::loadColorSchemeFile(path, colleague, &colleagueProblems),
                 qPrintable(colleagueProblems.join(QStringLiteral(" | "))));
        QCOMPARE(colleague.identifier, QStringLiteral("colleague-mix"));

        const QSignalSpy rescan(view, &FolderCompareView::rescanRequested);
        const int itemsBefore = combo->count();
        QSignalSpy changed(view, &FolderCompareView::colorSchemeChanged);
        QVERIFY2(view->importColorScheme(path, &problems), qPrintable(problems.join(QStringLiteral(" | "))));
        // 导入的配色当场生效，但**不进出厂表**：下拉里多出且只多出一项。
        QCOMPARE(view->colorSchemeId(), QStringLiteral("colleague-mix"));
        QCOMPARE(combo->count(), itemsBefore + 1);
        QCOMPARE(combo->currentData().toString(), QStringLiteral("colleague-mix"));
        QCOMPARE(changed.count(), 1);
        // 换配色不重扫：导入也是换配色。
        QCOMPARE(rescan.count(), 0);
        // 出厂表里没有它（回落成默认），而视图用的是导入的那一份。
        QCOMPARE(Folder::colorSchemeByIdentifier(QStringLiteral("colleague-mix")).identifier,
                 Folder::defaultColorSchemeIdentifier());

        // 界面真的在用文件里那套色值：拿「不同」那一行去比对。
        // 主题（深/浅）决定取哪一档，而用例不该把主题判定再抄一遍，
        // 因此接受两档里**恰好命中一档**，同时要求两档都与出厂默认不同颜色——
        // 「命中了但颜色没换」与「根本没换」是两件事，前者才是这里要抓的。
        auto *model2 = view->leftTree()->model();
        const QModelIndex diffRow = indexNamed(model2, QStringLiteral("diff.txt"));
        QVERIFY(diffRow.isValid());
        const QModelIndex diffState = diffRow.sibling(diffRow.row(), 3);
        const QColor rendered = diffState.data(Qt::ForegroundRole).value<QBrush>().color();
        QVERIFY(rendered.isValid());
        const QColor colleagueLight(colleague.colorFor(Folder::Status::Different, false));
        const QColor colleagueDark(colleague.colorFor(Folder::Status::Different, true));
        const auto &factoryDefault =
            Folder::colorSchemeByIdentifier(Folder::defaultColorSchemeIdentifier());
        QVERIFY(colleagueLight != QColor(factoryDefault.colorFor(Folder::Status::Different, false)));
        QVERIFY(colleagueDark != QColor(factoryDefault.colorFor(Folder::Status::Different, true)));
        QVERIFY2(rendered == colleagueLight || rendered == colleagueDark,
                 qPrintable(QStringLiteral("渲染出 %1，文件里是 %2 / %3")
                                .arg(rendered.name(), colleagueLight.name(), colleagueDark.name())));

        // 第二次导入是**替换**而不是追加：一个会话里反复试几份配色之后，
        // 下拉会长出一串谁也认不出是哪个的条目。
        QVERIFY(view->importColorScheme(path, &problems));
        QCOMPARE(combo->count(), itemsBefore + 1);

        // 导入失败必须**什么都不改**：界面留在半套配色上比直接说「没读进来」糟得多。
        const QString broken = dir.filePath(QStringLiteral("broken.lqcolors"));
        QFile bad(broken);
        QVERIFY(bad.open(QIODevice::WriteOnly));
        QVERIFY(bad.write("{\"format\":\"lqcompare-color-scheme\",\"version\":1}") > 0);
        bad.close();
        QStringList failures;
        QVERIFY(!view->importColorScheme(broken, &failures));
        QVERIFY(!failures.isEmpty());
        QCOMPARE(view->colorSchemeId(), QStringLiteral("colleague-mix"));
        QCOMPARE(combo->count(), itemsBefore + 1);
        QCOMPARE(diffState.data(Qt::ForegroundRole).value<QBrush>().color(), rendered);
        session.close();
    }
};

QTEST_MAIN(FolderTests)
#include "tst_folder.moc"
