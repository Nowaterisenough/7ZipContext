#include "ExtractionWork.h"
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QStorageInfo>
#include <QThread>
#include <QSet>
#include <QScopeGuard>
#include <algorithm>
#ifdef Q_OS_MACOS
#include <mach/mach.h>
#else
#include <winioctl.h>
#endif

namespace {
QString ExistingParent(QString path) {
    while (!QFileInfo(path).isDir()) {
        const auto parent = QFileInfo(path).absolutePath();
        if (parent == path) return {};
        path = parent;
    }
    return path;
}

unsigned VolumeLimit(const QString& root) {
#ifdef Q_OS_MACOS
    return root == "/" || root == "/System/Volumes/Data" ? 2 : 1;
#else
    if (root.isEmpty() || root.startsWith("//")) return 1;
    const auto path = QDir::toNativeSeparators(root).toStdWString();
    if (GetDriveTypeW(path.c_str()) != DRIVE_FIXED) return 1;
    wchar_t volume[MAX_PATH]{};
    if (!GetVolumeNameForVolumeMountPointW(path.c_str(), volume, MAX_PATH)) return 1;
    std::wstring name(volume);
    if (name.empty()) return 1;
    if (name.back() == L'\\') name.pop_back();
    HANDLE device = CreateFileW(name.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (device == INVALID_HANDLE_VALUE) return 1;
    STORAGE_PROPERTY_QUERY query{};
    DWORD bytes = 0;
    DEVICE_SEEK_PENALTY_DESCRIPTOR seek{};
    query.PropertyId = StorageDeviceSeekPenaltyProperty;
    const bool solid = DeviceIoControl(device, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query),
        &seek, sizeof(seek), &bytes, nullptr) && bytes >= sizeof(seek) && !seek.IncursSeekPenalty;
    STORAGE_DEVICE_DESCRIPTOR descriptor{};
    query.PropertyId = StorageDeviceProperty;
    const bool nvme = DeviceIoControl(device, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query),
        &descriptor, sizeof(descriptor), &bytes, nullptr) && bytes >= sizeof(descriptor) && descriptor.BusType == BusTypeNvme;
    CloseHandle(device);
    return nvme ? 4 : solid ? 2 : 1;
#endif
}
}

std::shared_ptr<QTemporaryDir> CreateExtractionStage(const QString& parent) {
    const auto existing = ExistingParent(parent);
    if (existing.isEmpty()) return {};
    auto directory = std::make_shared<QTemporaryDir>(QDir(existing).filePath(".7zipcontext-XXXXXX"));
    return directory->isValid() ? directory : nullptr;
}

unsigned ExtractionLimit(const std::vector<ArchivePlan>& plans, const QString& destination) {
#ifdef Q_OS_MACOS
    if (plans.size() < 2) return 1;
    vm_statistics64_data_t stats{};
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    const auto host = mach_host_self();
    const auto rc = host_statistics64(host, HOST_VM_INFO64, reinterpret_cast<host_info64_t>(&stats), &count);
    mach_port_deallocate(mach_task_self(), host);
    if (rc != KERN_SUCCESS) return 1;
    const auto available = (quint64(stats.free_count) + stats.inactive_count) * vm_page_size >> 30;
#else
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    if (plans.size() < 2 || !GlobalMemoryStatusEx(&memory)) return 1;
    // Reserve a GiB for the desktop and allow one GiB per decoder.
    const auto available = memory.ullAvailPhys >> 30;
#endif
    if (available < 3) return 1;
    unsigned limit = std::min<unsigned>(std::max(1, QThread::idealThreadCount()), std::min<quint64>(4, available - 1));
    QHash<QString, unsigned> limits;
    auto include = [&](const QString& path) {
        const auto root = QStorageInfo(path).rootPath();
        if (!limits.contains(root)) limits.insert(root, VolumeLimit(root));
        limit = std::min(limit, limits.value(root));
    };
    if (!destination.isEmpty()) include(ExistingParent(destination));
    QSet<QString> directories;
    for (const auto& plan : plans) {
        if (limit < 2) break;
        const auto parent = QFileInfo(QString::fromStdWString(plan.firstVolume)).absolutePath();
        if (!directories.contains(parent)) include(parent);
        directories.insert(parent);
    }
    return limit;
}

PreparedExtraction PrepareExtraction(const ArchivePlan& plan, const QString& destination,
                                     const ProgressCallback& progress) {
#ifdef Q_OS_WIN
    const auto initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const auto release = qScopeGuard([initialized] { if (SUCCEEDED(initialized)) CoUninitialize(); });
#endif
    SevenZipCore core;
    if (!progress(0, 0) || !core.OpenArchive(plan, {}, progress) || core.NeedsPassword()) return {};
    const auto folder = destination.isEmpty() ? QFileInfo(QString::fromStdWString(plan.firstVolume)).absolutePath() : destination;
    auto stage = CreateExtractionStage(folder);
    if (!stage || !core.Extract(stage->path().toStdWString(), {}, progress)) return {};
    return {std::move(stage), core.GetItems()};
}
