#pragma once
#include <QObject>
#include <QUrl>
#include <QByteArray>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QSaveFile>
#include <QTimer>
#include <QCryptographicHash>
#include <QSettings>
#include "github_feed.h"
#include "update_session.h"
#include <functional>
#include <memory>

struct UpdateRelease {
    QString version, filename, notes;
    QUrl page, package, checksums, packageApi, checksumsApi;
    qint64 size = 0;
};

class UpdateManager final : public QObject {
    Q_OBJECT
public:
    enum class State { Idle, Checking, Available, Downloading, Ready, Installing, Error, DownloadFailed };
    explicit UpdateManager(QObject* parent = nullptr, QNetworkAccessManager* network = nullptr,
                           QString currentVersion = {}, QString repository = {}, QString applicationDirectory = {},
                           QString cacheDirectory = {}, QString mode = {}, QString settingsPath = {});
    ~UpdateManager() override;
    State state() const { return state_; }
    QString status() const { return status_; }
    QString currentVersion() const { return currentVersion_; }
    const UpdateRelease& release() const { return release_; }
    QString packagePath() const { return packagePath_; }
    bool autoCheck() const { return autoCheck_; }
    bool autoDownload() const { return settings_.value("Updates/AutoDownload", supportsSilentInstall_).toBool(); }
    bool supportsSilentInstall() const { return supportsSilentInstall_; }
    bool silentInstall() const { return supportsSilentInstall_ && settings_.value("Updates/SilentInstall", true).toBool(); }
    bool silentInstallPending() const;
    bool showBadge() const { return settings_.value("Updates/Badge", true).toBool(); }
    QString channel() const { return settings_.value("Updates/Channel", "every").toString(); }
    QString notesWhen() const { return settings_.value("updates/when", "before").toString(); }
    int intervalMinutes() const { return settings_.value("Updates/Interval", 360).toInt(); }
    bool pending() const { return state_ == State::Available || state_ == State::Downloading ||
                                  state_ == State::DownloadFailed || state_ == State::Ready; }
    bool canDownload() const;
    QString currentTag() const { return 'v' + currentVersion_; }
    QString previousTag() const { return session_.after; }
    updates::GitHubFeed& feed() { return *feed_; }
    updates::History installedNotes() const;
    void start();
    bool takeAutomaticNotes();
    void setQuietToday(bool quiet);
    void setNotesWhen(const QString& value);
    void setIntervalMinutes(int minutes);
    void setChannel(const QString& value);
    void setAutoDownload(bool enabled);
    void setSilentInstall(bool enabled);
    void setShowBadge(bool enabled);
    bool busy() const { return state_ == State::Checking || state_ == State::Downloading || state_ == State::Installing; }
    qint64 received() const { return received_; }
    void setAutoCheck(bool enabled);
    void check();
    void download();
    void cancel();
    bool install(QString& error, bool restart = true);
    static bool parseRelease(const QByteArray& data, const QString& repository, const QString& mode, UpdateRelease& release, QString& error, const QString& toolchain = {});
    static bool parseChecksum(const QByteArray& data, const QString& filename, QByteArray& checksum);
    static bool newer(const QString& candidate, const QString& current);
signals:
    void changed();
private:
    void schedule();
    void checkAutomatically();
    void checkRelease(bool automatic);
    void fetchPackage(bool cacheOnly);
    bool restoreCached();
    void setState(State state, const QString& status);
    void fail(const QString& message);
    void fetch(const QUrl& url, qint64 limit, std::function<void(const QByteArray&)> finished, const QUrl& fallback = {});
    void startPackageDownload(bool useApi = false);
    void discardTransfer();
    void configureReply(class QNetworkReply* reply);
    void pollInstallation();
    void stopInstallationMonitor();
    QString currentVersion_, repository_, applicationDirectory_, cacheDirectory_, mode_;
    QString status_ = QStringLiteral("尚未检查更新"), packagePath_, workDirectory_;
    bool autoCheck_ = true;
    bool supportsSilentInstall_ = false;
    bool started_ = false;
    QSettings settings_;
    QTimer clock_;
    updates::Session session_;
    std::unique_ptr<updates::GitHubFeed> feed_;
    State state_ = State::Idle;
    UpdateRelease release_;
    QNetworkAccessManager* network_ = nullptr;
    QPointer<class QNetworkReply> reply_;
    std::unique_ptr<QSaveFile> file_;
    std::unique_ptr<QCryptographicHash> hash_;
    QByteArray checksum_;
    qint64 received_ = 0;
    QTimer installMonitor_;
    QString installResultPath_;
    qint64 helperPid_ = 0;
    void* helperProcessHandle_ = nullptr;
};
