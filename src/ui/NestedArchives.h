#pragma once
#include "ArchivePlan.h"
#include "SevenZipCore.h"
#include "MediaOrganizer.h"
#include <QDateTime>
#include <QStringList>

struct FileProbe {
    qint64 size = -1;
    QDateTime modified;
    std::wstring signature;
    std::optional<MediaType> media;
};
struct ScanCache {
    QHash<QString, FileProbe> files;
    QHash<QString, ArchivePlan> plans;
};

struct NestedArchiveScan {
    std::vector<ArchivePlan> archives;
    QStringList videos, images;
    QStringList ignored;
    bool cancelled = false;
};

// Inspect only files written by the current extraction, never unrelated destination files.
NestedArchiveScan FindNestedArchives(const QStringList& files, ProgressCallback progress = {}, const QStringList& relatedFiles = {}, bool probeContents = true,
                                     ScanCache* cache = nullptr, QHash<QString, MediaType>* detected = nullptr);
QString ArchiveVolumeGroup(const QString& filename);
