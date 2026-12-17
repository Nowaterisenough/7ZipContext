#include "NestedArchives.h"
#include "MediaOrganizer.h"
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <utility>

namespace {
QString VolumeGroup(const QString& name, const std::optional<NumericArchivePart>& numeric) {
    if (numeric) return "numeric:" + QString::fromStdWString(numeric->base);
    static const QRegularExpression part("^(.+)\\.part[0-9]{1,6}(\\.[^.]+)?$");
    static const QRegularExpression rar("^(.+)\\.(?:rar|r[0-9]{2,3})$");
    static const QRegularExpression zip("^(.+)\\.(?:zip|z[0-9]{2,3})$");
    for (const auto& entry : {std::pair{&part, "part:"}, {&rar, "rar:"}, {&zip, "zip:"}}) {
        const auto match = entry.first->match(name);
        if (match.hasMatch()) return QString::fromLatin1(entry.second) + match.captured(1);
    }
    return {};
}
bool ArchiveName(const QString& name) {
    static const QRegularExpression archive("\\.(?:7z|zip|rar|tar|gz|bz2|xz|cab|iso|tgz|tbz2)(?:\\.[0-9]{3,6})?$|\\.[rz][0-9]{2,3}$|\\.part[0-9]{1,6}(?:\\.[^.]+)?$");
    return archive.match(name).hasMatch();
}
bool FinishedZipContainer(const QFileInfo& file, const std::wstring& signature) {
    // These formats use ZIP internally but are final documents or installable packages.
    static const QSet<QString> extensions{
        "apk", "aab", "apks", "xapk", "ipa", "appx", "msix", "appxbundle", "msixbundle",
        "jar", "war", "ear", "vsix", "nupkg", "whl", "epub", "cbz",
        "docx", "docm", "dotx", "dotm", "xlsx", "xlsm", "xlsb", "xltx", "xltm",
        "pptx", "pptm", "potx", "potm", "ppsx", "ppsm", "odt", "ods", "odp", "odg"};
    return signature == L"zip" && extensions.contains(file.suffix().toLower());
}
}

QString ArchiveVolumeGroup(const QString& filename) {
    const auto name = filename.toLower();
    return VolumeGroup(name, ParseNumericArchivePart(name.toStdWString()));
}

NestedArchiveScan FindNestedArchives(const QStringList& files, ProgressCallback progress, const QStringList& relatedFiles, bool probeContents,
                                     ScanCache* cache, QHash<QString, MediaType>* detected) {
    NestedArchiveScan result;
    ScanCache previous;
    if (cache) previous = std::exchange(*cache, {});
    QSet<QString> unchanged;
    auto inspect = [&](const std::wstring& path, const std::vector<std::wstring>& context, bool bundle) {
        if (!cache) return InspectArchiveFiles(path, context, probeContents);
        const auto key = QString::fromStdWString(path);
        const auto saved = previous.plans.constFind(key);
        // Native split ZIP aliases depend on other families and must be resolved again.
        bool reusable = saved != previous.plans.cend() && unchanged.contains(key);
        if (reusable && bundle) {
            reusable = saved->volumes.size() == context.size();
            for (const auto& member : context) reusable &= unchanged.contains(QString::fromStdWString(member));
            if (reusable) reusable = std::is_permutation(context.begin(), context.end(), saved->volumes.begin());
        }
        auto plan = reusable ? *saved : InspectArchiveFiles(path, context, probeContents);
        if (plan.error.empty() && !plan.awaitingVolume && plan.volumeName.empty() && (bundle || !plan.split))
            cache->plans.insert(key, plan);
        return plan;
    };
    QMap<QString, QStringList> groups;
    QSet<QString> candidates;
    SevenZipCore engine;
    auto classifyFile = [&](const QString& path) {
        const QFileInfo info(path);
        if (probeContents) {
            ArchivePlan plan;
            plan.input = plan.firstVolume = path.toStdWString();
            plan.volumes.push_back(plan.input);
            plan.format = L"probe";
            plan.size = static_cast<uint64_t>(info.size());
            plan.probePdf = info.suffix().compare("pdf", Qt::CaseInsensitive) == 0;
            // PDFs already have an explicit probe task. Probe other files here so ordinary
            // media never use an archive task slot or become cleanup candidates.
            if (plan.probePdf) {
                result.archives.push_back(std::move(plan));
                return;
            }
            const bool opened = engine.OpenArchive(plan, L"", progress);
            const bool ordinary = engine.UnrecognizedFormat();
            if (!opened && !ordinary && !engine.NeedsPassword()) plan.error = engine.LastError();
            engine.CloseArchive();
            if (progress && !progress(0, 0)) { result.cancelled = true; return; }
            if (!ordinary) {
                result.archives.push_back(std::move(plan));
                return;
            }
        }
        auto* probe = cache ? &cache->files[path] : nullptr;
        const auto media = probe && probe->media ? *probe->media : DetectMediaFile(path);
        if (probe && media.readable) probe->media = media;
        if (detected && media.readable) detected->insert(path, media);
        if (media.kind == MediaKind::Video) result.videos.append(path);
        if (media.kind == MediaKind::Image) result.images.append(path);
        if (media.kind == MediaKind::None) result.ignored.append(path);
    };
    std::vector<std::wstring> context;
    context.reserve(files.size() + relatedFiles.size());
    for (const auto& file : files) context.push_back(file.toStdWString());
    for (const auto& file : relatedFiles) context.push_back(file.toStdWString());
    for (const auto& path : files) {
        if (progress && !progress(0, 0)) { result.cancelled = true; return result; }
        const QFileInfo info(path);
        if (!info.isFile() || info.isSymLink()) {
            if (probeContents) {
                ArchivePlan failed;
                failed.input = failed.firstVolume = path.toStdWString();
                failed.error = L"无法安全读取本层解压文件";
                result.archives.push_back(std::move(failed));
            }
            continue;
        }
        const auto name = info.fileName().toLower();
        std::wstring signature;
        if (cache) {
            const auto old = previous.files.constFind(path);
            const auto modified = info.lastModified();
            if (old != previous.files.cend() && modified.isValid() && old->size == info.size() && old->modified == modified) {
                unchanged.insert(path);
                signature = old->signature;
                cache->files.insert(path, *old);
            } else {
                signature = DetectArchiveSignature(path.toStdWString());
                cache->files.insert(path, {info.size(), modified, signature});
            }
        } else signature = DetectArchiveSignature(path.toStdWString());
        const auto numeric = ParseNumericArchivePart(name.toStdWString());
        const auto group = VolumeGroup(name, numeric);
        if (FinishedZipContainer(info, signature) && !group.startsWith("part:") && (!numeric || numeric->requiresSignature)) {
            if (probeContents) {
                auto plan = inspect(path.toStdWString(), context, false);
                // An appended archive or a volume is not a standalone Office or app package.
                if (plan.dataOffset || plan.split) {
                    result.archives.push_back(std::move(plan));
                    continue;
                }
                engine.OpenArchive(plan, L"", progress);
                const bool encrypted = engine.NeedsPassword();
                engine.CloseArchive();
                if (progress && !progress(0, 0)) { result.cancelled = true; return result; }
                if (encrypted) {
                    result.archives.push_back(std::move(plan));
                    continue;
                }
            }
            result.ignored.append(path);
            continue;
        }
        if (!group.isEmpty()) {
            groups[group].append(path);
            if (!signature.empty() || ArchiveName(name) || (numeric && !numeric->requiresSignature)) candidates.insert(path);
        } else if (!signature.empty() || ArchiveName(name)) {
            result.archives.push_back(inspect(path.toStdWString(), context, false));
        } else {
            classifyFile(path);
        }
    }
    for (auto group = groups.cbegin(); group != groups.cend(); ++group) {
        if (progress && !progress(0, 0)) { result.cancelled = true; return result; }
        const auto inspectBundle = [&](const std::vector<std::wstring>& bundle) {
            if (std::none_of(bundle.begin(), bundle.end(), [&](const auto& path) { return candidates.contains(QString::fromStdWString(path)); })) {
                for (const auto& path : bundle) {
                    classifyFile(QString::fromStdWString(path));
                    if (result.cancelled) return;
                }
                return;
            }
            auto plan = inspect(bundle.front(), bundle, true);
            if (plan.format == L"zip" && plan.split && !plan.concatenated) {
                auto native = InspectArchiveFiles(plan.firstVolume, context);
                if (!native.volumeName.empty()) { native.input = plan.input; plan = std::move(native); }
            }
            result.archives.push_back(std::move(plan));
        };
        if (group.key().startsWith("part:") || group.key().startsWith("numeric:")) {
            std::vector<std::wstring> paths;
            for (const auto& path : group.value()) paths.push_back(path.toStdWString());
            const auto bundles = group.key().startsWith("numeric:") ? GroupNumericArchiveParts(paths) : GroupNamedArchiveParts(paths);
            for (const auto& bundle : bundles) inspectBundle(bundle);
            continue;
        }
        bool duplicate = false; QSet<QString> names;
        for (const auto& path : group.value()) {
            const auto name = QFileInfo(path).fileName().toLower();
            const auto numeric = ParseNumericArchivePart(name.toStdWString());
            const auto key = numeric ? QString::number(numeric->index) : name;
            if (names.contains(key)) duplicate = true;
            names.insert(key);
        }
        // A repeated logical volume in another directory may belong to an independent bundle.
        QMap<QString, std::vector<std::wstring>> bundles;
        for (const auto& path : group.value()) bundles[duplicate ? QFileInfo(path).absolutePath().toCaseFolded() : QString{}].push_back(path.toStdWString());
        for (const auto& bundle : bundles) inspectBundle(bundle);
    }
    QSet<QString> attached;
    auto key = [](const QString& path) { return QFileInfo(path).absoluteFilePath().toCaseFolded(); };
    for (const auto& plan : result.archives) if (plan.error.empty() && plan.format == L"zip" && !plan.volumeAliases.empty()) {
        for (const auto& part : plan.volumes) if (part != plan.firstVolume) attached.insert(key(QString::fromStdWString(part)));
    }
    std::erase_if(result.archives, [&](const auto& plan) { return attached.contains(key(QString::fromStdWString(plan.input))); });
    for (auto* files : {&result.videos, &result.images, &result.ignored}) {
        files->removeIf([&](const auto& path) { return attached.contains(key(path)); });
    }
    return result;
}
