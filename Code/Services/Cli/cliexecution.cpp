#include "cliexecution.h"
#include "compareconclusion.h"
#include "foldercompare.h"
#include "relocations.h"
#include "entrystatus.h"
#include "textdocument.h"
#include "movedlines.h"
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <exception>
#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

namespace LqCompare { namespace Cli {
namespace {
constexpr int MaximumDetailRows = 4096;

QJsonObject changeRange(const Text::Block &first, const Text::Block &last)
{
    const int left = last.leftStart + last.leftCount - first.leftStart;
    const int right = last.rightStart + last.rightCount - first.rightStart;
    return {{"change", !left ? "insert" : !right ? "delete" : "replace"},
            {"leftStart", first.leftStart + 1}, {"leftCount", left},
            {"rightStart", first.rightStart + 1}, {"rightCount", right}};
}

void addTextDetails(QJsonObject &summary, const Text::Result &compared,
                    const QVector<Text::DifferenceRun> &runs)
{
    QJsonArray rows;
    for (const auto &run : runs) {
        if (rows.size() == MaximumDetailRows) break;
        rows.append(changeRange(compared.blocks.at(run.firstBlock), compared.blocks.at(run.lastBlock)));
    }
    summary.insert("changes", rows);
    summary.insert("truncated", rows.size() != runs.size());

    // 保留整处改动的口径，另列连续同类行的范围，明细截断后仍累计全部行数。
    QJsonArray lineChanges;
    int inserted = 0, deleted = 0, modified = 0;
    for (int index : compared.differences) {
        const auto &block = compared.blocks.at(index);
        if (block.change == Text::Change::Insert) inserted += block.rightCount;
        else if (block.change == Text::Change::Delete) deleted += block.leftCount;
        else modified += block.leftCount;
        if (lineChanges.size() < MaximumDetailRows) lineChanges.append(changeRange(block, block));
    }
    summary.insert("lineChanges", lineChanges);
    summary.insert("lineChangesTruncated", lineChanges.size() != compared.differences.size());
    summary.insert("insertedLines", inserted);
    summary.insert("deletedLines", deleted);
    summary.insert("modifiedLines", modified);
}

void addMovedLines(QJsonObject &summary, const Text::Result &compared, const Text::Moves &moves)
{
    QJsonArray sections;
    for (const auto &move : moves.sections) {
        if (sections.size() == MaximumDetailRows) break;
        sections.append(QJsonObject{{"leftStart", compared.rows.at(move.fromRow).leftLine + 1},
                                    {"rightStart", compared.rows.at(move.toRow).rightLine + 1},
                                    {"count", move.count}});
    }
    summary.insert("moves", sections);
    summary.insert("movedLines", moves.lineCount);
    summary.insert("movesTruncated", sections.size() != moves.sections.size());
}

QString detailTable(const QJsonArray &entries, const QString &title = QStringLiteral("Comparison details"))
{
    if (entries.isEmpty()) return {};
    const auto keys = entries.first().toObject().keys();
    QString table = QStringLiteral("<h2>%1</h2><table><thead><tr>").arg(title.toHtmlEscaped());
    for (const auto &key : keys)
        table += QStringLiteral("<th>%1</th>").arg(key.toHtmlEscaped());
    table += QStringLiteral("</tr></thead><tbody>");
    for (const auto &entry : entries) {
        const auto row = entry.toObject();
        table += QStringLiteral("<tr>");
        for (const auto &key : keys)
            table += QStringLiteral("<td>%1</td>").arg(row.value(key).toVariant().toString().toHtmlEscaped());
        table += QStringLiteral("</tr>");
    }
    return table + QStringLiteral("</tbody></table>");
}

QString escapedField(QString value)
{
    return value.replace('\\', QStringLiteral("\\\\")).replace('\t', QStringLiteral("\\t"))
            .replace('\r', QStringLiteral("\\r")).replace('\n', QStringLiteral("\\n"));
}
QString csvField(QString value)
{
    // Prefix formula-looking spreadsheet cells so a summary opened in Excel
    // cannot execute a path supplied by an untrusted data source.
    if (!value.isEmpty() && QStringLiteral("=+-@\t\r").contains(value.at(0))) value.prepend('\'');
    return '"' + value.replace('"', QStringLiteral("\"\"")) + '"';
}
QString resolvedPath(const QString &path, int depth = 0)
{
    if (depth > 64) return {};
    const QFileInfo info(path);
    const QString canonical = info.canonicalFilePath();
    if (!canonical.isEmpty()) return QDir::cleanPath(canonical);
    if (info.isSymLink()) return resolvedPath(info.symLinkTarget(), depth + 1);
    const QString absolute = QDir::cleanPath(info.absoluteFilePath());
    const QString parent = QFileInfo(absolute).absolutePath();
    if (parent == absolute) return absolute;
    const QString resolvedParent = resolvedPath(parent, depth + 1);
    if (resolvedParent.isEmpty()) return {};
    return QDir(resolvedParent).filePath(QFileInfo(absolute).fileName());
}
bool sameFileObject(const QString &a, const QString &b)
{
#ifdef Q_OS_UNIX
    struct stat first, second;
    return ::stat(QFile::encodeName(a).constData(), &first) == 0
            && ::stat(QFile::encodeName(b).constData(), &second) == 0
            && first.st_dev == second.st_dev && first.st_ino == second.st_ino;
#else
    Q_UNUSED(a); Q_UNUSED(b);
    return false;
#endif
}
bool writeBytes(const QString &path, const QByteArray &bytes, QString *error)
{
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly)) { if (error) *error = file.errorString(); return false; }
    if (file.write(bytes) != bytes.size()) { if (error) *error = file.errorString(); file.cancelWriting(); return false; }
    if (!file.commit()) { if (error) *error = file.errorString(); return false; }
    if (error) error->clear();
    return true;
}
QString summaryText(const QJsonObject &summary)
{
    return QStringLiteral("result\t%1\t%2\t%3\t%4\t%5\n")
            .arg(summary.value("status").toString(), summary.value("type").toString(),
                 escapedField(summary.value("left").toString()), escapedField(summary.value("right").toString()),
                 QString::number(summary.value("differences").toInt()));
}
ExecutionResult compareInputs(const Request &r)
{
    if (!r.scriptFile.isEmpty()) return errorResult(UsageError, QStringLiteral("Use Script::executeFile to run a script."), r.json);
    if (r.left.isEmpty() || r.right.isEmpty() || !r.base.isEmpty() || !r.output.isEmpty())
        return errorResult(UsageError, QStringLiteral("Headless comparison requires exactly two input paths; merge output is not supported."), r.json);
    if (!r.sessionType.isEmpty() && r.sessionType != "text" && r.sessionType != "folder")
        return errorResult(UsageError, QStringLiteral("Headless session type '%1' is not implemented; supported types are text and folder.").arg(r.sessionType), r.json);
    const QFileInfo left(r.left), right(r.right);
    if (!left.exists() || !right.exists())
        return errorResult(DataError, QStringLiteral("Input does not exist: %1").arg(!left.exists() ? r.left : r.right), r.json);
    if (left.isDir() != right.isDir())
        return errorResult(UsageError, QStringLiteral("Both inputs must be files or both must be directories."), r.json);
    if (r.sessionType == "folder" && !left.isDir())
        return errorResult(UsageError, QStringLiteral("The folder session type requires directories."), r.json);
    if (r.sessionType == "text" && left.isDir())
        return errorResult(UsageError, QStringLiteral("The text session type requires files."), r.json);
    if (!left.isDir() && (!left.isFile() || !right.isFile()))
        return errorResult(DataError, QStringLiteral("Only regular files and directories can be compared."), r.json);

    ExecutionResult result;
    result.summary = {{"type", left.isDir() ? "folder" : "text"},
                      {"left", left.absoluteFilePath()}, {"right", right.absoluteFilePath()}};
    int differences = 0, ignored = 0;
    const auto &rules = r.textOptions;
    const bool textRules = rules.ignoreCase || rules.whitespace != Text::Whitespace::Exact
        || !rules.ignoreEol || rules.ignoreFinalNewline || !rules.replacements.isEmpty()
        || rules.bomPolicy != Text::BomPolicy::Automatic || rules.alignment != Text::Alignment::Myers
        || !rules.alignSimilarLines || rules.similarityThreshold != Text::CompareOptions().similarityThreshold;
    const bool encoding = !r.encoding.isEmpty() || !r.leftEncoding.isEmpty() || !r.rightEncoding.isEmpty();
    if (!left.isDir() && (!r.recursive || !r.scanMask.isEmpty() || r.ignoreNameCase
                          || r.timeToleranceMs >= 0 || r.differencesOnly || r.findMoves))
        return errorResult(UsageError, QStringLiteral("Folder comparison options require two folders."), r.json);
    const auto leftCodec = r.leftEncoding.isEmpty() ? r.encoding : r.leftEncoding;
    const auto rightCodec = r.rightEncoding.isEmpty() ? r.encoding : r.rightEncoding;
    if (left.isDir()) {
        if (textRules || encoding)
            return errorResult(UsageError, QStringLiteral("Text comparison rules and encodings are not supported by headless folder comparison."), r.json);
        Folder::Options options;
        options.recursive = r.recursive;
        options.scanMaskDeclaration = r.scanMask;
        if (r.ignoreNameCase) options.nameCaseSensitivity = Qt::CaseInsensitive;
        if (r.timeToleranceMs >= 0) options.timeToleranceMs = r.timeToleranceMs;
        const Folder::Result compared = Folder::compare(r.left, r.right, options);
        if (!compared.error.isEmpty()) return errorResult(DataError, compared.error, r.json);
        if (compared.cancelled)
            return errorResult(DataError, QStringLiteral("Folder comparison was cancelled."), r.json);
        QJsonArray entries;
        for (const Folder::Entry &entry : compared.entries) {
            if (!entry.inComparison()) continue;
            const bool excludedSubdirectory = !r.recursive && entry.isDirectory()
                    && entry.status == Folder::Status::Unknown;
            if (entry.status == Folder::Status::Error
                || (entry.status == Folder::Status::Unknown && !excludedSubdirectory))
                return errorResult(DataError, QStringLiteral("Unable to compare '%1': %2").arg(entry.relativePath, entry.explanation), r.json);
            if (entry.status != Folder::Status::Same && !excludedSubdirectory) ++differences;
            else if (r.differencesOnly) continue;
            // Machine status is deliberately independent of translated labels.
            // 标识符取自主状态表（唯一的事实来源）：此前这里是一个自带
            // `default: break;` 的 switch，新增状态会静默输出空串，
            // 而那正是「机器契约里最贵的一种错」——调用方看到的是合法 JSON。
            const QString status = Folder::statusIdentifier(entry.status);
            if (status.isEmpty())
                return errorResult(DataError, QStringLiteral("Unknown folder status for '%1'.").arg(entry.relativePath), r.json);
            QJsonObject row{{"path", entry.relativePath}, {"status", status}, {"directory", entry.isDirectory()}};
            if (r.details) {
                row.insert("evidence", Folder::contentEvidenceIdentifier(entry.contentEvidence));
                row.insert("firstDifference", entry.firstDifference);
                row.insert("leftBytes", entry.left.kind == Folder::Kind::File ? QJsonValue(double(entry.left.info.size)) : QJsonValue());
                row.insert("rightBytes", entry.right.kind == Folder::Kind::File ? QJsonValue(double(entry.right.info.size)) : QJsonValue());
            }
            if (r.details || r.timeToleranceMs >= 0)
                row.insert("time", Folder::timeRelationIdentifier(entry.timeRelation));
            if (r.ignoreNameCase) row.insert("nameCaseDifference", entry.nameCaseDifference);
            entries.append(row);
        }
        if (!compared.complete && r.recursive)
            return errorResult(DataError, QStringLiteral("Folder comparison did not complete: %1").arg(compared.warnings.join(QStringLiteral("; "))), r.json);
        result.summary.insert(QStringLiteral("entries"), entries);
        if (r.findMoves) {
            const auto review = Folder::findRelocations(compared, options.nameCaseSensitivity);
            const auto report = Folder::relocationSummary(compared, review);
            for (auto it = report.begin(); it != report.end(); ++it) result.summary.insert(it.key(), it.value());
        }
        result.summary.insert(QStringLiteral("recursive"), r.recursive);
        if (!r.scanMask.isEmpty()) {
            result.summary.insert("mask", r.scanMask);
            result.summary.insert("excluded", compared.excludedCount);
        }
        if (r.ignoreNameCase) result.summary.insert("ignoreNameCase", true);
        if (r.details || r.timeToleranceMs >= 0) result.summary.insert("timeToleranceMs", options.timeToleranceMs);
        if (r.details || r.differencesOnly) result.summary.insert("showEntries", true);
    } else {
        Text::Document a, b; QString error;
        if (!Text::Document::load(r.left, &a, &error, leftCodec))
            return errorResult(DataError, QStringLiteral("Cannot read '%1': %2").arg(r.left, error), r.json);
        if (!Text::Document::load(r.right, &b, &error, rightCodec))
            return errorResult(DataError, QStringLiteral("Cannot read '%1': %2").arg(r.right, error), r.json);
        if (!a.canEdit() || !b.canEdit())
            return errorResult(DataError, QStringLiteral("Input is binary or could not be decoded losslessly; specify a valid --encoding for text."), r.json);
        const Text::Result compared = Text::compare(a.lines(), b.lines(), r.textOptions);
        // 数「一处改动」而不是「差异块」：TXT-005 起一处改动可能由相邻的若干块拼成，
        // 数块会让摘要里的数字比用户数得出来的多。与界面状态栏同源（Text::differenceRuns）。
        const auto runs = Text::differenceRuns(compared);
        const auto bom = Text::evaluateBom(rules.bomPolicy, Text::observeBom(a, b));
        differences = runs.size() + int(bom.countedAsDifference());
        ignored = compared.ignoredBlocks + int(bom.ignored());
        result.summary.insert("bomDifference", bom.countedAsDifference());
        result.summary.insert("bomIgnored", bom.ignored());
        result.summary.insert("bomPolicy", QString::fromLatin1(Text::bomPolicyIdentifier(rules.bomPolicy)));
        if (!rules.replacements.isEmpty()) {
            QStringList active;
            for (auto rule : rules.replacements.enabledRules())
                active.append(QString::fromLatin1(Text::replacementRuleIdentifier(rule)));
            result.summary.insert("normalization", active.join(", "));
        }
        result.summary.insert("alignment", QString::fromLatin1(Text::alignmentIdentifier(rules.alignment)));
        result.summary.insert("similarityPairingLimited", compared.similarityPairingLimited);
        if (r.details) {
            addTextDetails(result.summary, compared, runs);
            addMovedLines(result.summary, compared, Text::findMoves(compared, a.lines(), b.lines()));
            result.summary.insert("leftEncoding", QString::fromLatin1(a.codecName()));
            result.summary.insert("rightEncoding", QString::fromLatin1(b.codecName()));
            result.summary.insert("leftMixedEol", a.hasMixedEndings());
            result.summary.insert("rightMixedEol", b.hasMixedEndings());
        }
        result.summary.insert(QStringLiteral("alignmentLimited"), compared.alignmentLimited);
        result.summary.insert(QStringLiteral("leftLines"), a.lines().size());
        result.summary.insert(QStringLiteral("rightLines"), b.lines().size());
    }
    result.exitCode = differences > 0 ? Different : Equal;
    result.summary.insert(QStringLiteral("status"), differences > 0 ? "different" : "equal");
    result.summary.insert(QStringLiteral("exitCode"), result.exitCode);
    result.summary.insert(QStringLiteral("differences"), differences);
    result.summary.insert(QStringLiteral("ignored"), ignored);
    result.standardOutput = r.json ? QString::fromUtf8(QJsonDocument(result.summary).toJson(QJsonDocument::Compact)) + '\n'
                                   : summaryText(result.summary);
    return result;
}
}

ExecutionResult errorResult(int code, const QString &message, bool json)
{
    ExecutionResult result;
    result.exitCode = code;
    result.summary = {{"status", "error"}, {"exitCode", code}, {"error", message}};
    result.standardError = QStringLiteral("error\t%1\t%2\n").arg(code).arg(escapedField(message));
    if (json) result.standardOutput = QString::fromUtf8(QJsonDocument(result.summary).toJson(QJsonDocument::Compact)) + '\n';
    return result;
}

bool isSafeOutputPath(const QString &path, const QStringList &protectedPaths, QString *error)
{
    auto fail = [&](const QString &message) { if (error) *error = message; return false; };
    if (path.isEmpty()) return fail(QStringLiteral("Output path is empty."));
    const QString destination = resolvedPath(path);
    if (destination.isEmpty()) return fail(QStringLiteral("Cannot resolve output path '%1'.").arg(path));
#ifdef Q_OS_WIN
    const Qt::CaseSensitivity sensitivity = Qt::CaseInsensitive;
#else
    const Qt::CaseSensitivity sensitivity = Qt::CaseSensitive;
#endif
    for (const QString &input : protectedPaths) {
        if (input.isEmpty()) continue;
        const QString source = resolvedPath(input);
        if (source.isEmpty()) return fail(QStringLiteral("Cannot resolve protected input '%1'.").arg(input));
        const QString prefix = source.endsWith('/') ? source : source + '/';
        if (destination.compare(source, sensitivity) == 0 || sameFileObject(path, input)
            || (QFileInfo(input).isDir() && destination.startsWith(prefix, sensitivity)))
            return fail(QStringLiteral("Refusing to write '%1': it overlaps protected input '%2'.").arg(path, input));
    }
    if (QFileInfo(path).exists() && !QFileInfo(path).isFile())
        return fail(QStringLiteral("Output is not a regular file: %1").arg(path));
    if (error) error->clear();
    return true;
}

bool writeReport(const QString &path, const QString &format, const ExecutionResult &result,
                 const QStringList &protectedPaths, QString *error)
{
    if (!isSafeOutputPath(path, protectedPaths, error)) return false;
    const QJsonObject &summary = result.summary;
    QByteArray bytes;
    if (format == "json") bytes = QJsonDocument(summary).toJson(QJsonDocument::Indented);
    else if (format == "txt") bytes = (result.ok() ? summaryText(summary) : result.standardError).toUtf8();
    else if (format == "csv") {
        QStringList fields;
        for (const QString &key : QStringList{"status", "type", "left", "right", "differences", "exitCode"})
            fields.append(csvField(summary.value(key).toVariant().toString()));
        bytes = (QStringLiteral("status,type,left,right,differences,exitCode\r\n") + fields.join(',') + QStringLiteral("\r\n")).toUtf8();
    } else if (format == "html") {
        QString html = QStringLiteral("<!doctype html><html lang=\"en\"><meta charset=\"utf-8\"><title>LqCompare summary</title>"
                                      "<style>body{font:16px sans-serif;max-width:70em;margin:2em auto}th,td{text-align:left;padding:.5em;border:1px solid #ddd}table{border-collapse:collapse}</style>"
                                      "<h1>LqCompare summary</h1><table>");
        for (const QString &key : QStringList{"status", "type", "left", "right", "differences", "ignored", "exitCode",
                                             "recursive", "mask", "excluded", "ignoreNameCase", "timeToleranceMs",
                                             "alignment", "normalization", "bomPolicy", "leftEncoding", "rightEncoding",
                                             "leftMixedEol", "rightMixedEol", "alignmentLimited", "similarityPairingLimited",
                                             "modifiedLines", "insertedLines", "deletedLines", "movedLines",
                                             "sameContentPairs", "sameNamePairs", "similarPairs", "ambiguousFiles",
                                             "unpairedLeft", "unpairedRight", "skippedFileCount", "relocationsLimited"}) {
            if (!summary.contains(key)) continue;
            html += QStringLiteral("<tr><th>%1</th><td>%2</td></tr>").arg(key.toHtmlEscaped(), summary.value(key).toVariant().toString().toHtmlEscaped());
        }
        html += QStringLiteral("</table>");
        if (summary.value("bomDifference").toBool()) html += QStringLiteral("<p>Byte order marks differ.</p>");
        if (summary.value("bomIgnored").toBool()) html += QStringLiteral("<p>A difference in byte order mark presence was ignored.</p>");
        html += detailTable(summary.value("relocations").toArray(), QStringLiteral("Cross-folder matches"));
        if (summary.value("relocationsTruncated").toBool())
            html += QStringLiteral("<p>Only the first 4096 cross-folder matches are shown.</p>");
        if (summary.value("showEntries").toBool()) html += detailTable(summary.value("entries").toArray());
        html += detailTable(summary.value("changes").toArray());
        html += detailTable(summary.value("lineChanges").toArray(), QStringLiteral("Line changes"));
        html += detailTable(summary.value("moves").toArray(), QStringLiteral("Moved lines"));
        if (summary.value("movedLines").toInt())
            html += QStringLiteral("<p>Moved lines are already included in the insertion and deletion totals.</p>");
        if (summary.value("movesTruncated").toBool() || summary.value("lineChangesTruncated").toBool())
            html += QStringLiteral("<p>Line changes and moves are limited to %1 ranges per list.</p>").arg(MaximumDetailRows);
        if (summary.value("truncated").toBool())
            html += QStringLiteral("<p>Only the first %1 changes are shown. Totals cover all changes.</p>").arg(MaximumDetailRows);
        html += QStringLiteral("</html>\n");
        bytes = html.toUtf8();
    } else {
        if (error) *error = QStringLiteral("Unsupported summary format '%1'.").arg(format);
        return false;
    }
    return writeBytes(path, bytes, error);
}

ExecutionResult execute(const Request &r, const QString &version, const QStringList &protectedPaths)
{
    try {
        if (r.help) {
            ExecutionResult result; result.standardOutput = helpText(r.helpTopic);
            if (result.standardOutput.isEmpty()) return errorResult(UsageError, QStringLiteral("Unknown help topic."), r.json);
            return result;
        }
        if (r.version) { ExecutionResult result; result.standardOutput = QStringLiteral("LqCompare %1\n").arg(version); return result; }
        if (r.listSessionTypes) { ExecutionResult result; result.standardOutput = sessionTypesText(); return result; }
        if (r.printExitCodes) { ExecutionResult result; result.standardOutput = exitCodesText(); return result; }
        if (!r.createPatch.isEmpty() || !r.checkPatch.isEmpty()) return executePatch(r, protectedPaths);
        QStringList protectedInputs = protectedPaths + inputPaths(r);
        if (!r.output.isEmpty()) protectedInputs.append(r.output);
        QString error;
        if (r.reportFormat.isEmpty() != r.reportFile.isEmpty())
            return errorResult(UsageError, QStringLiteral("--report and --report-file must be supplied together."), r.json);
        if (!r.reportFile.isEmpty() && !QStringList{"txt", "csv", "json", "html"}.contains(r.reportFormat))
            return errorResult(UsageError, QStringLiteral("Unsupported report format."), r.json);
        if (!r.reportFile.isEmpty() && !isSafeOutputPath(r.reportFile, protectedInputs, &error))
            return errorResult(DataError, error, r.json);
        if (!r.logFile.isEmpty() && !r.noLogFile) {
            QStringList logProtected = protectedInputs;
            if (!r.reportFile.isEmpty()) logProtected.append(r.reportFile);
            if (!isSafeOutputPath(r.logFile, logProtected, &error)) return errorResult(DataError, error, r.json);
        }
        ExecutionResult result = compareInputs(r);
        if (result.ok() && !r.reportFile.isEmpty() && (!r.reportOnDiffOnly || result.exitCode == Different)) {
            if (!writeReport(r.reportFile, r.reportFormat, result, protectedInputs, &error))
                result = errorResult(DataError, QStringLiteral("Cannot write report '%1': %2").arg(r.reportFile, error), r.json);
        }
        if (!r.logFile.isEmpty() && !r.noLogFile) {
            const QByteArray bytes = (QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs) + '\t'
                                      + QString::number(result.exitCode) + '\n'
                                      + result.standardOutput + result.standardError).toUtf8();
            if (!writeBytes(r.logFile, bytes, &error))
                return errorResult(DataError, QStringLiteral("Cannot write log '%1': %2").arg(r.logFile, error), r.json);
        }
        return result;
    } catch (const std::exception &error) {
        return errorResult(InternalError, QStringLiteral("Internal comparison failure: %1").arg(QString::fromUtf8(error.what())), r.json);
    } catch (...) {
        return errorResult(InternalError, QStringLiteral("Unknown internal comparison failure."), r.json);
    }
}

} }
