#pragma once
#include "ArchivePlan.h"
#include "SevenZipCore.h"
#include <QTemporaryDir>
#include <QString>
#include <atomic>
#include <memory>

struct ExtractionProgress {
    std::atomic<uint64_t> done{0}, total{0};
    double speed = 0;
    uint64_t sampled = 0;
};

struct PreparedExtraction {
    std::shared_ptr<QTemporaryDir> directory;
    std::vector<ArchiveItem> items;
};

// Work in the nearest existing parent, so publishing a verified directory is a rename.
std::shared_ptr<QTemporaryDir> CreateExtractionStage(const QString& parent);
unsigned ExtractionLimit(const std::vector<ArchivePlan>& plans, const QString& destination);
PreparedExtraction PrepareExtraction(const ArchivePlan& plan, const QString& destination,
                                     const ProgressCallback& progress);
