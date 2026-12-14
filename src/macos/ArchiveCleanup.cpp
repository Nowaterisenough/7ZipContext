#include "ui/ArchiveCleanup.h"
#include <QDir>
#include <QFileInfo>
#include <sys/stat.h>
#include <cstdio>
#include <unistd.h>

namespace {
QString Key(const QString& path) {
    return QDir::cleanPath(path).toCaseFolded();
}

bool Inspect(const QString& path, IntermediateFile& item) {
    struct stat st{};
    if (lstat(QFile::encodeName(path), &st) != 0 || !S_ISREG(st.st_mode) || st.st_nlink != 1) return false;
    item.path = path;
    item.resolvedPath = QFileInfo(path).canonicalFilePath();
    item.id = st.st_ino;
    item.volume = st.st_dev;
    item.size = st.st_size;
    item.modified = uint64_t(st.st_mtimespec.tv_sec) * 1000000000ULL + st.st_mtimespec.tv_nsec;
    return !item.resolvedPath.isEmpty();
}
}

QSet<QString> ArchivePathKeys(const QStringList& paths) {
    QSet<QString> keys;
    keys.reserve(paths.size());
    for (const auto& path : paths) keys.insert(Key(path));
    return keys;
}

IntermediateArchive TrackArchiveParts(const ArchivePlan& plan, const QSet<QString>& allowed,
                                      const QString& outputRoot, const QSet<QString>& protectedPaths) {
    const auto root = QFileInfo(outputRoot).canonicalFilePath();
    IntermediateArchive result;
    QSet<QString> seen;
    for (const auto& part : plan.volumes) {
        const auto path = QString::fromStdWString(part);
        if (seen.contains(path)) continue;
        seen.insert(path);
        IntermediateFile item;
        if (root.isEmpty() || !allowed.contains(Key(path)) || protectedPaths.contains(Key(path)) ||
            !Inspect(path, item) || !item.resolvedPath.startsWith(root + '/')) {
            result.error = QStringLiteral("无法确认文件归属，已停止清理");
            return result;
        }
        result.files.append(item);
    }
    if (result.files.isEmpty()) result.error = QStringLiteral("没有可确认的中间包文件");
    return result;
}

IntermediateArchive TrackIntermediateArchive(const ArchivePlan& plan, const QStringList& produced,
                                            const QString& outputRoot, const QStringList& originals) {
    return TrackArchiveParts(plan, ArchivePathKeys(produced), outputRoot, ArchivePathKeys(originals));
}

IntermediateArchive TrackGeneratedFiles(const QStringList& files, const QString& root, const QStringList& originals) {
    if (files.isEmpty()) return {};
    ArchivePlan plan;
    for (const auto& path : files) plan.volumes.push_back(path.toStdWString());
    return TrackIntermediateArchive(plan, files, root, originals);
}

bool VerifyGeneratedFile(const IntermediateFile& file, QString& error) {
    IntermediateFile current;
    if (Inspect(file.path, current) && current.volume == file.volume && current.id == file.id &&
        current.size == file.size && current.modified == file.modified && current.resolvedPath == file.resolvedPath) return true;
    error = QStringLiteral("文件已更改，停止整理：%1").arg(QFileInfo(file.path).fileName());
    return false;
}

bool MoveGeneratedFile(const IntermediateFile& file, const QString& destination, const QString& outputRoot,
                       IntermediateFile& moved, QString& error) {
    const auto root = QFileInfo(outputRoot).canonicalFilePath();
    const auto parent = QFileInfo(destination).dir().canonicalPath();
    if (root.isEmpty() || !file.resolvedPath.startsWith(root + '/') || (parent != root && !parent.startsWith(root + '/'))) {
        error = QStringLiteral("目标目录超出本次输出范围");
        return false;
    }
    if (!VerifyGeneratedFile(file, error)) return false;
    if (renamex_np(QFile::encodeName(file.resolvedPath), QFile::encodeName(destination), RENAME_EXCL) ||
        !Inspect(destination, moved) || moved.id != file.id || moved.volume != file.volume) {
        error = QStringLiteral("无法移动媒体文件：%1").arg(QFileInfo(destination).fileName());
        return false;
    }
    return true;
}

ArchiveCleanupResult DeleteIntermediateArchive(const IntermediateArchive& archive, ProgressCallback progress) {
    ArchiveCleanupResult result;
    if (!archive.error.isEmpty() || archive.files.isEmpty()) {
        result.error = archive.error.isEmpty() ? QStringLiteral("没有可清理的文件") : archive.error;
        return result;
    }
    // Validate every member and cancellation before committing a volume set.
    for (const auto& item : archive.files) {
        if (progress && !progress(0, 0)) { result.error = QStringLiteral("已取消清理"); return result; }
        if (!VerifyGeneratedFile(item, result.error)) return result;
    }
    if (progress && !progress(0, 0)) { result.error = QStringLiteral("已取消清理"); return result; }
    for (const auto& item : archive.files) {
        if (!VerifyGeneratedFile(item, result.error)) return result;
        if (unlink(QFile::encodeName(item.resolvedPath))) {
            result.error = QStringLiteral("无法清理文件：%1").arg(QFileInfo(item.path).fileName());
            return result;
        }
        ++result.files;
        result.bytes += item.size;
    }
    result.success = true;
    return result;
}
