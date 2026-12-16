#include "UpdateManager.h"
#include "archive_download.h"
#include "AppBuild.h"
#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QUuid>
#include <QVersionNumber>
#include <algorithm>
#ifdef Q_OS_WIN
#include <Windows.h>
#include <msi.h>
#else
#include <QDesktopServices>
#endif

namespace {
QString SettingsPath() { return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/7ZipContext/desktop.ini"; }
bool Version(const QString& version) {
    static const QRegularExpression pattern("^(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)$");
    if (!pattern.match(version).hasMatch()) return false;
    const auto value = QVersionNumber::fromString(version);
    return value.segmentCount() == 3 && value.toString() == version &&
        value.majorVersion() <= 255 && value.minorVersion() <= 255 && value.microVersion() <= 65535;
}
bool Trusted(const QUrl& url) {
    return url.scheme() == "https" && url.userInfo().isEmpty() && url.port(443) == 443 &&
        QStringList{"github.com", "api.github.com", "objects.githubusercontent.com", "release-assets.githubusercontent.com"}.contains(url.host());
}
const QString legacyRepository = QStringLiteral("Nowaterisenough/7ZipContext");
const QString nestZipRepository = QStringLiteral("Nowaterisenough/NestZip");

bool OfficialRepository(const QString& repository) {
    return repository == legacyRepository || repository == nestZipRepository;
}

QString ApiRoot(const QString& repository) {
    // The GitHub repository ID survives a rename. Forks use their own configured repository.
    if (OfficialRepository(repository)) return QStringLiteral("https://api.github.com/repositories/1112014166");
    return "https://api.github.com/repos/" + repository;
}

bool Asset(const QUrl& url, const QString& repository, const QString& version, const QString& filename) {
    return Trusted(url) && url.host() == "github.com" && url.query().isEmpty() && url.fragment().isEmpty() &&
        url.path() == '/' + repository + "/releases/download/v" + version + '/' + filename;
}
QUrl AssetApi(const QString& repository, const QJsonObject& asset) {
    const auto id = asset.value("id").toInteger();
    if (id <= 0) return {};
    return QUrl(ApiRoot(repository) + "/releases/assets/" + QString::number(id));
}
QUrl FreshAssetUrl(QUrl url) {
    // Get a fresh signed redirect even if an intermediary cached an expired one.
    url.setQuery("download=1&retry=" + QUuid::createUuid().toString(QUuid::WithoutBraces));
    return url;
}
QString TransferError(QNetworkReply* reply) {
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status && status != 200) return QStringLiteral("服务器返回 HTTP %1").arg(status);
    if (reply->error() != QNetworkReply::NoError) return QStringLiteral("网络传输失败：%1").arg(reply->errorString());
    if (status != 200) return QStringLiteral("服务器未返回有效的 HTTP 状态");
    return {};
}
bool ManagedInstallation(const QString& directory) {
#ifdef Q_OS_MACOS
    Q_UNUSED(directory)
    return false;
#else
    const auto application = QFileInfo(QDir(directory).filePath("7ZipContextApp.exe")).canonicalFilePath();
    for (DWORD index = 0;; ++index) {
        wchar_t product[39]{};
        const auto status = MsiEnumRelatedProductsW(L"{A1B2C3D4-0000-4B3A-9E1F-000000000001}", 0, index, product);
        if (status != ERROR_SUCCESS) break;
        std::wstring path(32768, L'\0'); DWORD size = static_cast<DWORD>(path.size());
        if (MsiGetComponentPathW(product, L"{A1B2C3D4-3333-4B3A-9E1F-000000000004}", path.data(), &size) == INSTALLSTATE_LOCAL) {
            if (QFileInfo(QString::fromWCharArray(path.data())).canonicalFilePath().compare(application, Qt::CaseInsensitive) == 0) return true;
        }
    }
    return false;
#endif
}
}

UpdateManager::UpdateManager(QObject* parent, QNetworkAccessManager* network, QString currentVersion, QString repository,
                             QString applicationDirectory, QString cacheDirectory, QString mode, QString settingsPath)
    : QObject(parent), settings_(!settingsPath.isEmpty() ? settingsPath :
          cacheDirectory.isEmpty() ? SettingsPath() : QDir(cacheDirectory).filePath("desktop.ini"), QSettings::IniFormat) {
    currentVersion_ = currentVersion.isEmpty() ? QString::fromLatin1(appbuild::Version) : currentVersion;
    repository_ = repository.isEmpty() ? QString::fromLatin1(appbuild::UpdateRepository) : repository;
    applicationDirectory_ = applicationDirectory.isEmpty() ? QCoreApplication::applicationDirPath() : applicationDirectory;
    cacheDirectory_ = cacheDirectory.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/7ZipContext/updates" : cacheDirectory;
    mode_ = mode.isEmpty() ? (ManagedInstallation(applicationDirectory_) ? "msi" : "portable") : mode;
#ifdef Q_OS_MACOS
    const QDir bin(applicationDirectory_);
    supportsSilentInstall_ = QFileInfo(bin.filePath("../Helpers/NestZipUpdate")).isExecutable() &&
        QFileInfo(bin.filePath("../../..")).isWritable();
#else
    supportsSilentInstall_ = mode_ == "portable" && QFileInfo(applicationDirectory_).isWritable() &&
        QFileInfo(QDir(applicationDirectory_).filePath("Apply-Update.ps1")).isFile();
#endif
    network_ = network ? network : new QNetworkAccessManager(this);
    feed_ = std::make_unique<updates::GitHubFeed>(*network_, repository_, QDir(cacheDirectory_).filePath("changelog.json"),
                                                QStringList{QStringLiteral("安装包说明")});
    connect(&clock_, &QTimer::timeout, this, &UpdateManager::checkAutomatically);
    installMonitor_.setInterval(500);
#ifdef Q_OS_WIN
    connect(&installMonitor_, &QTimer::timeout, this, &UpdateManager::pollInstallation);
#endif
    autoCheck_ = settings_.value("Updates/AutoCheck", true).toBool();
    const auto previous = settings_.value("Updates/ResultFile").toString();
    if (QDir::cleanPath(previous).startsWith(QDir::cleanPath(cacheDirectory_) + '/')) {
        QFile file(previous);
        if (file.open(QIODevice::ReadOnly) && file.size() < 65536) {
            const auto result = QJsonDocument::fromJson(file.readAll()).object();
            if (result.value("success").toBool()) status_ = QStringLiteral("更新完成 · 当前版本 %1").arg(currentVersion_);
            else if (result.contains("error")) { state_ = State::Error; status_ = QStringLiteral("上次更新未完成：%1").arg(result.value("error").toString()); }
        }
    }
}
UpdateManager::~UpdateManager() {
#ifdef Q_OS_WIN
    stopInstallationMonitor();
#endif
    if (reply_) { reply_->disconnect(this); reply_->abort(); }
}
void UpdateManager::start() {
    if (started_) return;
    started_ = true;
    session_ = updates::Session::start(settings_, currentTag(), QDate::currentDate());
    schedule();
    QTimer::singleShot(4000, this, [this] { if (state_ == State::Idle) checkAutomatically(); });
}

void UpdateManager::schedule() {
    if (started_ && autoCheck_) clock_.start(qBound(30, intervalMinutes(), 1440) * 60000);
    else clock_.stop();
}

bool UpdateManager::takeAutomaticNotes() {
    if (!session_.showOnce || notesWhen() == "off") return false;
    session_.showOnce = false;
    return true;
}

updates::History UpdateManager::installedNotes() const {
    auto cached = updates::selectRange(feed_->cached(), {}, currentTag(), 100);
    if (!cached.isEmpty() && cached.first().version == currentTag()) return cached;
    QFile file(QStringLiteral(":/updates/changelog.json"));
    if (file.open(QIODevice::ReadOnly)) {
        auto local = updates::parseFeed(file.readAll());
        if (!local.isEmpty() && local.first().version == currentTag()) return local;
    }
    return cached;
}

void UpdateManager::setQuietToday(bool quiet) {
    if (quiet) settings_.setValue("updates/quietDay", QDate::currentDate());
    else settings_.remove("updates/quietDay");
}

void UpdateManager::setNotesWhen(const QString& value) {
    if (value != "before" && value != "after" && value != "off") return;
    settings_.setValue("updates/when", value);
    emit changed();
}

void UpdateManager::setAutoCheck(bool enabled) {
    settings_.setValue("Updates/AutoCheck", enabled);
    autoCheck_ = enabled;
    schedule();
    emit changed();
}

void UpdateManager::setAutoDownload(bool enabled) {
    settings_.setValue("Updates/AutoDownload", enabled);
    emit changed();
}

bool UpdateManager::silentInstallPending() const {
    return state_ == State::Ready && autoCheck_ && autoDownload() && silentInstall() &&
        settings_.value("Updates/Cancelled").toString() != release_.version &&
        settings_.value("Updates/Deferred").toString() != release_.version;
}

void UpdateManager::setSilentInstall(bool enabled) {
    settings_.setValue("Updates/SilentInstall", enabled);
    if (enabled) settings_.remove("Updates/Deferred");
    emit changed();
}

void UpdateManager::setShowBadge(bool enabled) {
    settings_.setValue("Updates/Badge", enabled);
    emit changed();
}

void UpdateManager::setIntervalMinutes(int minutes) {
    if (minutes != 30 && minutes != 60 && minutes != 360 && minutes != 1440) return;
    settings_.setValue("Updates/Interval", minutes);
    schedule();
    emit changed();
}

void UpdateManager::setChannel(const QString& value) {
    if (busy() || value == channel() || (value != "every" && value != "daily" && value != "stable")) return;
    settings_.setValue("Updates/Channel", value);
    release_ = {};
    packagePath_.clear();
    setState(State::Idle, QStringLiteral("已切换更新渠道"));
    if (started_ && autoCheck_) checkAutomatically();
}
void UpdateManager::setState(State state, const QString& text) { state_ = state; status_ = text; emit changed(); }
bool UpdateManager::newer(const QString& candidate, const QString& current) { return Version(candidate) && Version(current) && QVersionNumber::fromString(candidate) > QVersionNumber::fromString(current); }
bool UpdateManager::parseRelease(const QByteArray& data, const QString& repository, const QString& mode, UpdateRelease& release, QString& error, const QString& toolchain) {
    release = {}; error.clear();
    const auto variant = toolchain.isEmpty() ? QString::fromLatin1(appbuild::Toolchain) : toolchain;
    if (variant != "macos" && variant != "msvc" && variant != "ucrt") { error = QStringLiteral("不支持的更新工具链"); return false; }
    const auto object = QJsonDocument::fromJson(data).object();
    const auto tag = object.value("tag_name").toString();
    if (!tag.startsWith('v') || !Version(tag.mid(1)) || object.value("draft").toBool() || object.value("prerelease").toBool()) { error = QStringLiteral("更新服务未返回有效的正式版本"); return false; }
    release.version = tag.mid(1); release.notes = object.value("body").toString().left(8000);
    QString source = repository;
    if (OfficialRepository(repository)) {
        const auto page = object.value("html_url").toString();
        for (const auto& name : {legacyRepository, nestZipRepository}) {
            if (page == "https://github.com/" + name + "/releases/tag/" + tag) source = name;
        }
    }
    release.page = QUrl("https://github.com/" + source + "/releases/tag/" + tag);
    const QString suffix = variant == "macos" ? QStringLiteral("-macos-arm64.dmg") :
        "-windows-x64-" + variant + (mode == "msi" ? ".msi" : "-portable.zip");
    release.filename = "NestZip-" + release.version + suffix;
    const auto assets = object.value("assets").toArray();
    // Prefer the new name even if its URL is malformed. Never bypass a failed check via an alias.
    if (std::none_of(assets.cbegin(), assets.cend(), [&](const QJsonValue& asset) {
            return asset.toObject().value("name").toString() == release.filename;
        })) release.filename = "7ZipContext-" + release.version + suffix;
    int packages = 0, checksums = 0;
    for (const auto& value : assets) {
        const auto asset = value.toObject();
        const auto name = asset.value("name").toString();
        const QUrl url(asset.value("browser_download_url").toString());
        if (name == release.filename) {
            ++packages;
            if (!Asset(url, source, release.version, name)) continue;
            release.package = url;
            release.size = asset.value("size").toInteger();
            release.packageApi = AssetApi(source, asset);
        } else if (name == "SHA256SUMS.txt") {
            ++checksums;
            if (!Asset(url, source, release.version, name)) continue;
            release.checksums = url;
            release.checksumsApi = AssetApi(source, asset);
        }
    }
    if (packages > 1 || checksums > 1) { error = QStringLiteral("更新附件重复，已停止更新"); return false; }
    return true;
}
bool UpdateManager::parseChecksum(const QByteArray& data, const QString& filename, QByteArray& checksum) {
    checksum.clear(); int matches = 0;
    QString text = QString::fromUtf8(data); if (text.startsWith(QChar::ByteOrderMark)) text.remove(0, 1);
    static const QRegularExpression line("^([a-fA-F0-9]{64})[ \\t]+\\*?(.+)$");
    for (auto value : text.split('\n')) {
        if (value.endsWith('\r')) value.chop(1);
        const auto match = line.match(value);
        if (match.hasMatch() && match.captured(2) == filename) { ++matches; checksum = match.captured(1).toLatin1().toLower(); }
    }
    return matches == 1;
}
void UpdateManager::configureReply(QNetworkReply* reply) {
    connect(reply, &QNetworkReply::redirected, this, [this, reply](const QUrl& redirect) {
        if (!Trusted(redirect)) { fail(QStringLiteral("更新下载跳转到不受支持的地址，已停止")); return; }
        emit reply->redirectAllowed();
    });
}
void UpdateManager::discardTransfer() {
    if (reply_) { auto* reply = reply_.data(); reply_ = nullptr; reply->disconnect(this); reply->abort(); reply->deleteLater(); }
    if (file_) { file_->cancelWriting(); file_.reset(); } hash_.reset();
}
void UpdateManager::fail(const QString& message) {
    discardTransfer();
    setState(state_ == State::Downloading ? State::DownloadFailed : State::Error, message);
}
void UpdateManager::fetch(const QUrl& url, qint64 limit, std::function<void(const QByteArray&)> finished, const QUrl& fallback) {
    if (!Trusted(url)) { fail(QStringLiteral("更新地址无效")); return; }
    QNetworkRequest request(url); request.setRawHeader("User-Agent", "NestZip/" + currentVersion_.toLatin1());
    request.setRawHeader("Accept", state_ == State::Checking ? "application/vnd.github+json" : "application/octet-stream"); request.setTransferTimeout(30000);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    auto* reply = network_->get(request); reply_ = reply; configureReply(reply);
    auto data = std::make_shared<QByteArray>();
    connect(reply, &QIODevice::readyRead, this, [this, reply, data, limit] {
        if (reply_ != reply || reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) return;
        data->append(reply->readAll()); if (data->size() > limit) fail(QStringLiteral("更新服务返回的数据过大"));
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, data, limit, fallback, finished = std::move(finished)] {
        if (reply_ != reply) return;
        const auto error = TransferError(reply);
        if (!error.isEmpty()) {
            if (!fallback.isEmpty()) {
                discardTransfer(); fetch(FreshAssetUrl(fallback), limit, finished); return;
            }
            fail(QStringLiteral("无法读取更新信息：%1").arg(error)); return;
        }
        data->append(reply->readAll());
        if (data->size() > limit) { fail(QStringLiteral("更新服务返回的数据过大")); return; }
        reply_ = nullptr; reply->deleteLater(); finished(*data);
    });
}
void UpdateManager::check() { checkRelease(false); }

void UpdateManager::checkAutomatically() {
    if (!started_ || !autoCheck_ || busy() || state_ == State::Ready || QApplication::activeModalWidget()) return;
    checkRelease(true);
}

bool UpdateManager::canDownload() const {
    return newer(release_.version, currentVersion_) && !release_.package.isEmpty() &&
           !release_.checksums.isEmpty() && release_.size > 0 && release_.size <= 512LL * 1024 * 1024;
}

void UpdateManager::checkRelease(bool automatic) {
    if (busy() || state_ == State::Ready) return;
    settings_.remove("Updates/ResultFile");
    release_ = {};
    packagePath_.clear();
    setState(State::Checking, QStringLiteral("正在检查更新…"));
    const auto cutoff = updates::GitHubFeed::cutoff(channel(), QDateTime::currentDateTimeUtc());
    const QString path = cutoff.isValid() ? "/releases?per_page=100" : "/releases/latest";
    // Keep the app's redirect policy, cancellation and strict three-part MSI version bounds.
    fetch(QUrl(ApiRoot(repository_) + path), cutoff.isValid() ? 16 * 1024 * 1024 : 2 * 1024 * 1024,
          [this, automatic, cutoff](const QByteArray& data) {
        QByteArray selected = data;
        if (cutoff.isValid()) {
            const auto doc = QJsonDocument::fromJson(data);
            if (!doc.isArray()) { fail(QStringLiteral("更新服务未返回版本列表")); return; }
            QJsonObject best;
            QVersionNumber highest;
            for (const auto& entry : doc.array()) {
                const auto obj = entry.toObject();
                const auto tag = obj.value("tag_name").toString();
                const auto date = QDateTime::fromString(obj.value("published_at").toString(), Qt::ISODate);
                if (!date.isValid() || date > cutoff || obj.value("draft").toBool() || obj.value("prerelease").toBool() ||
                    !tag.startsWith('v') || !Version(tag.mid(1))) continue;
                const auto version = updates::numeric(tag);
                if (version > highest) { best = obj; highest = version; }
            }
            if (best.isEmpty()) { setState(State::Idle, QStringLiteral("最近 100 次发布中暂无符合此渠道的版本")); return; }
            selected = QJsonDocument(best).toJson(QJsonDocument::Compact);
        }
        QString error;
        if (!parseRelease(selected, repository_, mode_, release_, error)) { fail(error); return; }
        if (!newer(release_.version, currentVersion_)) {
            setState(State::Idle, QStringLiteral("已是当前渠道最新版本 · %1").arg(currentVersion_));
            return;
        }
#ifdef Q_OS_MACOS
        if (release_.package.isEmpty()) {
            setState(State::Idle, QStringLiteral("当前版本 %1 · 暂无新版 macOS 安装包").arg(currentVersion_));
            return;
        }
        if (!canDownload()) {
            setState(State::Available, QStringLiteral("版本 %1 需从发行页手动下载").arg(release_.version));
            return;
        }
#else
        if (!canDownload()) { fail(QStringLiteral("新版本 %1 缺少可校验的更新包").arg(release_.version)); return; }
#endif
        const bool prefetch = automatic && autoCheck_ && autoDownload() &&
            settings_.value("Updates/Cancelled").toString() != release_.version &&
            updates::Session::downloadDue(settings_.value("Updates/FetchedAt").toDateTime(), QDateTime::currentDateTimeUtc());
        if (prefetch || settings_.value("Updates/CachedName").toString() == release_.filename) {
            fetchPackage(!prefetch);
        } else {
            setState(State::Available, QStringLiteral("发现新版本 %1").arg(release_.version));
        }
    });
}

void UpdateManager::download() {
    if (state_ != State::Available && state_ != State::DownloadFailed) return;
    if (canDownload()) fetchPackage(false);
#ifdef Q_OS_MACOS
    else if (!release_.page.isEmpty()) QDesktopServices::openUrl(release_.page);
#endif
}

bool UpdateManager::restoreCached() {
    const auto folder = settings_.value("Updates/CachedFolder").toString();
    if (!folder.startsWith(release_.version + '-') || QUuid(folder.mid(release_.version.size() + 1)).isNull()) return false;
    const auto directory = QDir(cacheDirectory_).filePath(folder);
    const auto path = QDir(directory).filePath(release_.filename);
    if (QFileInfo(directory).isSymLink() || QFileInfo(path).isSymLink() ||
        !updates::ArchiveDownload::matches(path, release_.size, checksum_)) return false;
    workDirectory_ = directory;
    packagePath_ = path;
    received_ = release_.size;
    setState(State::Ready, QStringLiteral("版本 %1 已缓存并通过校验").arg(release_.version));
    return true;
}

void UpdateManager::fetchPackage(bool cacheOnly) {
    received_ = 0;
    packagePath_.clear();
    workDirectory_.clear();
    setState(State::Downloading, QStringLiteral("正在获取更新校验值…"));
    fetch(release_.checksums, 1024 * 1024, [this, cacheOnly](const QByteArray& data) {
        if (!parseChecksum(data, release_.filename, checksum_)) { fail(QStringLiteral("更新校验清单无效")); return; }
        if (restoreCached()) return;
        if (cacheOnly) {
            settings_.remove("Updates/CachedName");
            setState(State::Available, QStringLiteral("发现新版本 %1").arg(release_.version));
            return;
        }
        startPackageDownload();
    }, release_.checksumsApi);
}

void UpdateManager::startPackageDownload(bool useApi) {
    received_ = 0;
    if (workDirectory_.isEmpty()) workDirectory_ = QDir(cacheDirectory_).filePath(release_.version + '-' + QUuid::createUuid().toString(QUuid::WithoutBraces));
    if (!QDir().mkpath(workDirectory_)) { fail(QStringLiteral("无法创建更新下载目录")); return; }
    file_ = std::make_unique<QSaveFile>(QDir(workDirectory_).filePath(release_.filename));
    if (!file_->open(QIODevice::WriteOnly)) { fail(QStringLiteral("无法保存更新包")); return; }
    hash_ = std::make_unique<QCryptographicHash>(QCryptographicHash::Sha256);
    QNetworkRequest request(useApi ? FreshAssetUrl(release_.packageApi) : release_.package); request.setTransferTimeout(60000);
    request.setRawHeader("User-Agent", "NestZip/" + currentVersion_.toLatin1());
    request.setRawHeader("Accept", "application/octet-stream");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    auto* reply = network_->get(request); reply_ = reply; configureReply(reply);
    const auto retryOrFail = [this, useApi](const QString& error) {
        if (useApi || release_.packageApi.isEmpty()) { fail(error); return; }
        discardTransfer();
        startPackageDownload(true);
        if (state_ == State::Downloading) setState(State::Downloading, error + QStringLiteral("，正在通过 GitHub 备用入口重新下载…"));
    };
    QElapsedTimer elapsed;
    elapsed.start();
    const auto consume = [this, reply, retryOrFail, elapsed] {
        if (reply_ != reply || !file_ || reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) return;
        if (!reply->bytesAvailable()) return;
        const auto bytes = reply->readAll(); received_ += bytes.size();
        if (received_ > release_.size) { retryOrFail(QStringLiteral("更新包超过发布大小（%1 / %2 字节）").arg(received_).arg(release_.size)); return; }
        if (file_->write(bytes) != bytes.size()) { fail(QStringLiteral("无法写入更新包：%1").arg(file_->errorString())); return; }
        hash_->addData(bytes);
        const auto speed = received_ * 1000 / qMax<qint64>(1, elapsed.elapsed());
        status_ = QStringLiteral("正在下载 · %1% · %2/s").arg(received_ * 100 / release_.size).arg(QLocale().formattedDataSize(speed));
        emit changed();
    };
    connect(reply, &QIODevice::readyRead, this, consume);
    connect(reply, &QNetworkReply::finished, this, [this, reply, consume, retryOrFail] {
        consume();
        if (reply_ != reply || !file_) return;
        const auto error = TransferError(reply);
        if (!error.isEmpty()) { retryOrFail(QStringLiteral("更新包下载失败（%1 / %2 字节）：%3").arg(received_).arg(release_.size).arg(error)); return; }
        if (received_ != release_.size) { retryOrFail(QStringLiteral("更新包下载不完整（%1 / %2 字节）").arg(received_).arg(release_.size)); return; }
        if (hash_->result().toHex() != checksum_) { retryOrFail(QStringLiteral("更新包与发布清单的 SHA-256 不一致")); return; }
        if (!file_->commit()) { fail(QStringLiteral("无法保存已校验的更新包")); return; }
        packagePath_ = file_->fileName(); file_.reset(); hash_.reset(); reply_ = nullptr; reply->deleteLater();
        settings_.setValue("Updates/CachedName", release_.filename);
        settings_.setValue("Updates/CachedFolder", QDir(workDirectory_).dirName());
        settings_.setValue("Updates/FetchedAt", QDateTime::currentDateTimeUtc());
        settings_.remove("Updates/Cancelled");
        setState(State::Ready, QStringLiteral("版本 %1 已下载并通过校验，可以安装").arg(release_.version));
    });
}
void UpdateManager::cancel() {
    if (silentInstallPending()) {
        settings_.setValue("Updates/Deferred", release_.version);
        setState(State::Ready, QStringLiteral("已取消此版本的静默更新，仍可手动安装"));
        return;
    }
    if (state_ != State::Checking && state_ != State::Downloading) return;
    const bool checking = state_ == State::Checking;
    if (!checking) {
        settings_.setValue("Updates/Cancelled", release_.version);
        settings_.remove("Updates/CachedName");
    }
    discardTransfer();
    setState(checking ? State::Idle : State::Available, checking ? QStringLiteral("已取消检查") : QStringLiteral("已取消更新下载"));
}
#ifdef Q_OS_WIN
void UpdateManager::stopInstallationMonitor() {
    installMonitor_.stop();
    if (helperProcessHandle_) { CloseHandle(helperProcessHandle_); helperProcessHandle_ = nullptr; }
    helperPid_ = 0;
}
void UpdateManager::pollInstallation() {
    if (state_ != State::Installing) { stopInstallationMonitor(); return; }
    bool exited = false;
    if (!helperProcessHandle_ && helperPid_ > 0) {
        helperProcessHandle_ = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(helperPid_));
        exited = !helperProcessHandle_ && GetLastError() == ERROR_INVALID_PARAMETER;
    }
    if (helperProcessHandle_) exited = WaitForSingleObject(helperProcessHandle_, 0) == WAIT_OBJECT_0;
    QFile file(installResultPath_);
    if (file.open(QIODevice::ReadOnly) && file.size() < 65536) {
        QJsonParseError error;
        const auto document = QJsonDocument::fromJson(file.readAll(), &error);
        const auto result = document.object();
        if (error.error == QJsonParseError::NoError && result.value("success").isBool()) {
            stopInstallationMonitor();
            if (result.value("success").toBool()) setState(State::Idle, QStringLiteral("更新组件已完成，请重新启动程序"));
            else setState(State::Ready, QStringLiteral("更新未完成：%1。可以重试安装").arg(result.value("error").toString(QStringLiteral("更新组件返回错误")).left(2048)));
            return;
        }
    }
    if (exited) {
        stopInstallationMonitor();
        setState(State::Ready, QStringLiteral("更新组件已退出，但未返回有效结果。可以重试安装"));
    }
}
#endif

bool UpdateManager::install(QString& error, bool restart) {
    error.clear();
    if (state_ != State::Ready || packagePath_.isEmpty()) { error = QStringLiteral("请先下载并校验更新"); return false; }
    const auto reject = [&](const QString& message) { error = message; setState(State::Ready, message); return false; };
    if (QFileInfo(packagePath_).isSymLink() || !updates::ArchiveDownload::matches(packagePath_, release_.size, checksum_)) {
        packagePath_.clear();
        error = QStringLiteral("更新包已变更，请重新下载");
        setState(State::DownloadFailed, error);
        return false;
    }
    // An interrupted or failed helper must not start a restart loop on the next launch.
    settings_.setValue("Updates/Deferred", release_.version);
#ifdef Q_OS_MACOS
    if (!supportsSilentInstall_) {
        if (!QDesktopServices::openUrl(QUrl::fromLocalFile(packagePath_)))
            return reject(QStringLiteral("无法打开磁盘映像，请重试"));
        setState(State::Ready, QStringLiteral("请退出应用后，将 NestZip 拖到可写的应用程序目录"));
        return true;
    }
#endif
    installResultPath_ = QDir(workDirectory_).filePath("update-result.json");
    if (QFileInfo::exists(installResultPath_)) {
        const auto previous = QDir(workDirectory_).filePath("update-result.previous-" + QUuid::createUuid().toString(QUuid::WithoutBraces) + ".json");
        if (!QFile::rename(installResultPath_, previous)) return reject(QStringLiteral("无法保存上一次更新结果，请稍后重试"));
    }
#ifdef Q_OS_MACOS
    const auto helper = QDir(applicationDirectory_).absoluteFilePath("../Helpers/NestZipUpdate");
    const QStringList arguments{packagePath_, QString::fromLatin1(checksum_), release_.version,
        QString::number(QCoreApplication::applicationPid()), restart ? "restart" : "exit"};
    if (!QProcess::startDetached(QDir::cleanPath(helper), arguments, workDirectory_))
        return reject(QStringLiteral("无法启动更新组件"));
#else
    if (mode_ == "portable") {
        QTemporaryFile writable(QDir(applicationDirectory_).filePath(".7zipcontext-write-XXXXXX"));
        if (!writable.open()) return reject(QStringLiteral("程序目录不可写，请将便携版放在可写目录后更新"));
    }
    const auto helper = QDir(workDirectory_).filePath("Apply-Update.ps1");
    QFile source(QDir(applicationDirectory_).filePath("Apply-Update.ps1"));
    QSaveFile destination(helper);
    if (!source.open(QIODevice::ReadOnly) || source.size() > 1024 * 1024 || !destination.open(QIODevice::WriteOnly) ||
        destination.write(source.readAll()) != source.size() || !destination.commit()) {
        return reject(QStringLiteral("无法准备更新组件，请使用完整发行包"));
    }
    wchar_t system[MAX_PATH]{}; if (!GetSystemDirectoryW(system, MAX_PATH)) return reject(QStringLiteral("无法定位系统更新工具"));
    const auto powershell = QDir(QString::fromWCharArray(system)).filePath("WindowsPowerShell/v1.0/powershell.exe");
    QStringList arguments{"-NoLogo", "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-WindowStyle", "Hidden", "-File", helper,
        "-Package", packagePath_, "-Sha256", QString::fromLatin1(checksum_), "-Version", release_.version, "-TargetDirectory", applicationDirectory_,
        "-Mode", mode_, "-ParentPid", QString::number(QCoreApplication::applicationPid())};
    if (!restart) arguments.append("-NoRestart");
    QProcess process; process.setProgram(powershell); process.setArguments(arguments); process.setWorkingDirectory(workDirectory_);
    process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* arguments) { arguments->flags |= CREATE_NO_WINDOW; });
    stopInstallationMonitor();
    if (!process.startDetached(&helperPid_)) return reject(QStringLiteral("无法启动更新组件"));
    helperProcessHandle_ = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(helperPid_));
    installMonitor_.start();
#endif
    settings_.setValue("Updates/ResultFile", installResultPath_);
    setState(State::Installing, QStringLiteral("正在安装更新…"));
    settings_.setValue("updates/confirmed", "v" + release_.version);
    settings_.sync();
    return true;
}
