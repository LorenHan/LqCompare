#include "cliexecution.h"
#include "patch.h"
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>

namespace LqCompare { namespace Cli {
namespace {
constexpr int MaxSource = 32 * 1024 * 1024;

bool readBytes(const QString &path, int limit, QByteArray *bytes)
{
    QFile file(path);
    if (!QFileInfo(path).isFile() || !file.open(QIODevice::ReadOnly) || file.size() > limit) return false;
    *bytes = file.read(limit + 1);
    return file.error() == QFile::NoError && bytes->size() <= limit;
}

ExecutionResult finish(bool json, QJsonObject summary, const QString &message, int code = Equal)
{
    ExecutionResult result;
    result.exitCode = code;
    summary.insert("exitCode", code);
    result.summary = summary;
    result.standardOutput = (json ? QString::fromUtf8(QJsonDocument(summary).toJson(QJsonDocument::Compact))
                                  : message) + '\n';
    return result;
}
}

ExecutionResult executePatch(const Request &r, const QStringList &protectedPaths)
{
    if (!r.createPatch.isEmpty()) {
        QString error;
        if (!isSafeOutputPath(r.createPatch, protectedPaths + inputPaths(r), &error))
            return errorResult(DataError, error, r.json);
        Patch::FileInput input;
        // 临时文件的名字通常不同，补丁两侧必须指向仓库中的同一相对路径。
        input.oldPath = r.patchPath.isEmpty() ? QFileInfo(r.left).fileName() : r.patchPath;
        input.newPath = input.oldPath;
        if (!readBytes(r.left, MaxSource, &input.oldBytes) || !readBytes(r.right, MaxSource, &input.newBytes))
            return errorResult(DataError, "Cannot read both input files within the 32 MiB limit per file.", r.json);
        Patch::GenerateOptions options;
        options.contextLines = r.contextLines;
        const auto patch = Patch::generate({input}, options);
        if (!patch.ok)
            return errorResult(DataError, "Cannot create unified diff. Check the relative path, text format and line count.", r.json);
        if (!Patch::writeFile(r.createPatch, patch.bytes))
            return errorResult(DataError, "Cannot write patch. Choose a new file in a writable directory.", r.json);
        return finish(r.json, {{"status", "created"}, {"patch", r.createPatch}, {"path", input.oldPath},
            {"hunks", patch.hunkCount}, {"added", patch.addedLines}, {"removed", patch.removedLines},
            {"bytes", patch.bytes.size()}, {"alignmentLimited", patch.alignmentLimited}},
            QStringLiteral("Patch created with %1 hunks, %2 added and %3 removed lines.")
                .arg(patch.hunkCount).arg(patch.addedLines).arg(patch.removedLines));
    }

    QByteArray bytes;
    if (!readBytes(r.checkPatch, MaxSource * 4, &bytes))
        return errorResult(DataError, "Cannot read patch within the 128 MiB limit.", r.json);
    const auto parsed = Patch::parse(bytes, {r.transportCr});
    if (!parsed.ok)
        return errorResult(DataError, QStringLiteral("Invalid or unsupported unified diff near patch line %1.")
                           .arg(parsed.diagnostics.value(0).line), r.json);
    Patch::ApplyOptions options;
    options.reverse = r.reversePatch;
    options.stripComponents = r.strip;
    options.maximumOffset = r.maximumOffset;
    const auto preview = Patch::preview(parsed.document, r.patchRoot, options);
    if (preview.files.isEmpty())
        return errorResult(DataError, "No patch targets could be checked. Verify the root directory and patch.", r.json);
    QJsonArray files;
    int failures = 0;
    int relocated = 0;
    for (const auto &file : preview.files) {
        QJsonArray hunks;
        for (const auto &hunk : file.hunks) {
            hunks.append(QJsonObject{{"line", hunk.patchLine}, {"applicable", hunk.applicable}, {"offset", hunk.offset}});
            if (hunk.applicable && hunk.offset) ++relocated;
        }
        if (!file.applicable) ++failures;
        files.append(QJsonObject{{"path", file.relativePath}, {"applicable", file.applicable},
            {"operation", file.createsFile ? "create" : file.deletesFile ? "delete" : "modify"},
            {"problemLine", file.diagnostics.value(0).line}, {"hunks", hunks}});
    }
    return finish(r.json, {{"status", preview.ok ? "applicable" : "blocked"}, {"reverse", r.reversePatch},
        {"files", files}, {"blocked", failures}, {"relocated", relocated}},
        QStringLiteral("Checked %1 files, %2 blocked, %3 relocated hunks. No files written.")
            .arg(files.size()).arg(failures).arg(relocated), preview.ok ? Equal : Different);
}
} }
