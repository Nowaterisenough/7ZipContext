#include "ui/UpdateManager.h"
#include "AppBuild.h"
#include <QTest>
#include <QNetworkReply>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QTemporaryDir>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTimer>
#include <cstring>

namespace {
const QString Repository = "example/archive";
#ifdef Q_OS_MACOS
const QString Filename = "NestZip-1.2.0-macos-arm64.dmg";
#else
const QString Filename = "NestZip-1.2.0-windows-x64-" + QString::fromLatin1(appbuild::Toolchain) + "-portable.zip";
#endif
QByteArray Release(qint64 size = 7) {
    const QString base = "https://github.com/" + Repository + "/releases/download/v1.2.0/";
    return QJsonDocument(QJsonObject{{"tag_name", "v1.2.0"}, {"body", "Update notes"},
        {"assets", QJsonArray{QJsonObject{{"name", Filename}, {"size", size}, {"browser_download_url", base + Filename}},
            QJsonObject{{"name", "SHA256SUMS.txt"}, {"browser_download_url", base + "SHA256SUMS.txt"}}}}}).toJson();
}
QByteArray ReleaseWithAssetIds() {
    auto release = QJsonDocument::fromJson(Release()).object();
    auto assets = release["assets"].toArray();
    for (int i = 0; i < assets.size(); ++i) {
        auto asset = assets[i].toObject(); asset["id"] = 123 + i;
        asset["url"] = "https://example.invalid/untrusted"; assets[i] = asset;
    }
    release["assets"] = assets; return QJsonDocument(release).toJson();
}
struct Response { QByteArray body; int status = 200; bool finalOnly = false; QUrl redirect; int delay = 0; QNetworkReply::NetworkError error = QNetworkReply::NoError; };
class Reply : public QNetworkReply {
public:
    Reply(const QNetworkRequest& request, Response response, QObject* parent) : QNetworkReply(parent) {
        setRequest(request); setUrl(request.url()); open(ReadOnly | Unbuffered);
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, response.status);
        QTimer::singleShot(response.delay, this, [this, response] {
            if (isFinished()) return;
            if (!response.redirect.isEmpty()) emit redirected(response.redirect);
            if (isFinished()) return;
            data_ = response.body;
            if (response.error != NoError) setError(response.error, "connection interrupted");
            if (!response.finalOnly) emit readyRead();
            if (isFinished()) return;
            setFinished(true); emit finished();
        });
    }
    void abort() override { setError(OperationCanceledError, "cancelled"); setFinished(true); emit finished(); }
    qint64 bytesAvailable() const override { return data_.size() + QNetworkReply::bytesAvailable(); }
protected:
    qint64 readData(char* destination, qint64 size) override {
        const auto count = qMin<qint64>(size, data_.size());
        if (!count) return isFinished() ? -1 : 0;
        std::memcpy(destination, data_.constData(), static_cast<size_t>(count)); data_.remove(0, count); return count;
    }
private:
    QByteArray data_;
};
class Network : public QNetworkAccessManager {
public:
    QList<Response> responses;
    QList<QUrl> requests;
    QList<QByteArray> accepts;
protected:
    QNetworkReply* createRequest(Operation, const QNetworkRequest& request, QIODevice*) override {
        requests.append(request.url()); accepts.append(request.rawHeader("Accept"));
        return new Reply(request, responses.isEmpty() ? Response{{}, 500} : responses.takeFirst(), this);
    }
};
}
class UpdateTests : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { QStandardPaths::setTestModeEnabled(true); }
    void preferencesSurviveRestart() {
        QTemporaryDir temp;
        Network network;
        {
            UpdateManager old(nullptr, &network, "1.1.0", Repository, temp.path(), temp.path(), "portable");
            old.setAutoCheck(false);
            old.setAutoDownload(true);
            old.setShowBadge(false);
            old.setIntervalMinutes(30);
            old.setChannel("daily");
            old.setNotesWhen("after");
            old.start();
            QVERIFY(!old.takeAutomaticNotes());
        }
        {
            UpdateManager next(nullptr, &network, "1.1.7", Repository, temp.path(), temp.path(), "portable");
            next.start();
            QVERIFY(!next.autoCheck() && next.autoDownload() && !next.showBadge());
            QCOMPARE(next.channel(), "daily");
            QCOMPARE(next.notesWhen(), "after");
            QCOMPARE(next.intervalMinutes(), 30);
            QCOMPARE(next.previousTag(), "v1.1.0");
            QVERIFY(next.takeAutomaticNotes());
            QVERIFY(!next.takeAutomaticNotes());
            next.setQuietToday(true);
        }
        UpdateManager last(nullptr, &network, "1.1.8", Repository, temp.path(), temp.path(), "portable");
        last.start();
        QVERIFY(!last.takeAutomaticNotes());
        QVERIFY(network.requests.isEmpty());
    }

    void channelFiltersAndNotesStaySeparate() {
        QTemporaryDir temp;
        Network network;
        UpdateManager manager(nullptr, &network, "1.1.0", Repository, temp.path(), temp.path(), "portable");
        manager.setChannel("stable");
        auto selected = QJsonDocument::fromJson(Release()).object();
        selected["published_at"] = "2024-01-01T00:00:00Z";
        auto preview = selected; preview["tag_name"] = "v1.3.0"; preview["prerelease"] = true;
        auto future = selected; future["tag_name"] = "v2.0.0"; future["published_at"] = "2099-01-01T00:00:00Z";
        auto invalid = selected; invalid["tag_name"] = "v1.3.0.1";
        network.responses = {{QJsonDocument(QJsonArray{future, preview, invalid, selected}).toJson()}};
        manager.check();
        QTRY_COMPARE(manager.state(), UpdateManager::State::Available);
        QCOMPARE(manager.release().version, "1.2.0");
        QCOMPARE(network.requests.first().path(), "/repos/example/archive/releases");
        QVERIFY(manager.pending() && manager.canDownload());
        const auto original = manager.release().package;
        const QJsonObject entry{{"type", "fix"}, {"title", "fixed"}};
        const QJsonObject note{{"version", "v1.2.0"}, {"changes", QJsonArray{entry}}, {"package", "https://example.invalid/other"}};
        network.responses = {{QJsonDocument(QJsonObject{{"schema", 1}, {"releases", QJsonArray{note}}}).toJson()}};
        updates::History history;
        manager.feed().notes("v1.2.0", [&](const updates::History& rows, const QString& error) {
            QVERIFY(error.isEmpty());
            history = rows;
        });
        QTRY_COMPARE(history.size(), 1);
        QCOMPARE(history.first().changes.first().title, "fixed");
        QCOMPARE(manager.release().package, original);
        manager.setChannel("every");
        QVERIFY(!manager.pending());
        QVERIFY(manager.release().package.isEmpty());
    }

    void silentInstallHonorsPreferencesAndDeferral() {
        QTemporaryDir temp;
        Network network;
        QString bin = temp.path();
#ifdef Q_OS_MACOS
        bin += "/NestZip.app/Contents/MacOS";
        QVERIFY(QDir().mkpath(bin));
        QVERIFY(QDir(bin).mkpath("../Helpers"));
        QFile helper(bin + "/../Helpers/NestZipUpdate");
#else
        QFile helper(bin + "/Apply-Update.ps1");
#endif
        QVERIFY(helper.open(QIODevice::WriteOnly));
        helper.close();
#ifdef Q_OS_MACOS
        QVERIFY(helper.setPermissions(QFileDevice::ReadOwner | QFileDevice::ExeOwner));
#endif
        const auto sums = QCryptographicHash::hash("package", QCryptographicHash::Sha256).toHex() + "  " + Filename.toUtf8();
        network.responses = {{Release()}, {sums}, {"package"}, {Release()}, {sums}};
        {
            UpdateManager manager(nullptr, &network, "1.1.0", Repository, bin, temp.path(), "portable");
            QVERIFY(manager.autoDownload() && manager.silentInstall());
            manager.setChannel("daily");
            manager.start();
            manager.setChannel("every");
            QTRY_COMPARE(manager.state(), UpdateManager::State::Ready);
            QVERIFY(manager.silentInstallPending());
            manager.setAutoCheck(false);
            QVERIFY(!manager.silentInstallPending());
            manager.setAutoCheck(true);
            manager.cancel();
            QVERIFY(!manager.silentInstallPending());
            manager.setAutoDownload(false);
        }
        UpdateManager next(nullptr, &network, "1.1.0", Repository, bin, temp.path(), "portable");
        QVERIFY(!next.autoDownload());
        next.check();
        QTRY_COMPARE(next.state(), UpdateManager::State::Ready);
        next.setAutoDownload(true);
        QVERIFY(!next.silentInstallPending());
        next.setSilentInstall(true);
        QVERIFY(next.silentInstallPending());
        next.setSilentInstall(false);
        QVERIFY(!next.silentInstallPending());
    }
    void cacheVerifiedBeforeReuseAndInstall() {
        QTemporaryDir temp;
        Network network;
        const auto sums = QCryptographicHash::hash("package", QCryptographicHash::Sha256).toHex() + "  " + Filename.toUtf8();
        QString path;
        {
            network.responses = {{Release()}, {sums}, {"package"}};
            UpdateManager manager(nullptr, &network, "1.1.0", Repository, temp.path(), temp.path(), "portable");
            manager.check(); QTRY_COMPARE(manager.state(), UpdateManager::State::Available);
            manager.download(); QTRY_COMPARE(manager.state(), UpdateManager::State::Ready);
            path = manager.packagePath();
        }
        network.responses = {{Release()}, {sums}};
        UpdateManager next(nullptr, &network, "1.1.0", Repository, temp.path(), temp.path(), "portable");
        next.check();
        QTRY_COMPARE(next.state(), UpdateManager::State::Ready);
        QCOMPARE(next.packagePath(), path);
        QCOMPARE(network.requests.size(), 5);
        QFile file(path); QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("damaged"), 7); file.close();
        QString error;
        QVERIFY(!next.install(error));
        QVERIFY(!error.isEmpty());
        QCOMPARE(next.state(), UpdateManager::State::DownloadFailed);
        QVERIFY(next.packagePath().isEmpty());
        network.responses = {{sums}, {"package"}};
        next.download();
        QTRY_COMPARE(next.state(), UpdateManager::State::Ready);
        QVERIFY(next.packagePath() != path);
    }
    void validatesVersionNumbers() {
        QVERIFY(UpdateManager::newer("1.10.0", "1.9.99"));
        QVERIFY(!UpdateManager::newer("1.2.0", "1.2.0"));
        for (const auto& bad : {"01.2.0", "1.2", "1.2.0.0", "1.2.0-beta", "256.0.0", "1.0.65536", "1.2.99999999999999999999999"})
            QVERIFY2(!UpdateManager::newer(bad, "1.0.0"), bad);
    }
    void validatesReleaseAssets() {
        UpdateRelease release; QString error;
        QVERIFY(UpdateManager::parseRelease(Release(), Repository, "portable", release, error));
        QCOMPARE(release.filename, Filename); QVERIFY(!release.package.isEmpty());
        auto object = QJsonDocument::fromJson(Release()).object();
        auto assets = object["assets"].toArray(); auto package = assets[0].toObject();
        for (const auto& unsafe : {"http://github.com/example/archive/releases/download/v1.2.0/", "https://github.com/other/archive/releases/download/v1.2.0/", "https://evil.example/"}) {
            package["browser_download_url"] = QString(unsafe) + Filename; assets[0] = package; object["assets"] = assets;
            QVERIFY(UpdateManager::parseRelease(QJsonDocument(object).toJson(), Repository, "portable", release, error));
            QVERIFY(release.package.isEmpty());
        }
        assets.append(assets[0]); object["assets"] = assets;
        QVERIFY(!UpdateManager::parseRelease(QJsonDocument(object).toJson(), Repository, "portable", release, error));
        object = QJsonDocument::fromJson(Release()).object(); object["prerelease"] = true;
        QVERIFY(!UpdateManager::parseRelease(QJsonDocument(object).toJson(), Repository, "portable", release, error));
    }
    void followsRenamedProjectAndPrefersNewPackages() {
        const QString legacy = "Nowaterisenough/7ZipContext";
        const QString current = "Nowaterisenough/NestZip";
        const auto oldName = QString(Filename).replace("NestZip-", "7ZipContext-");
        for (const auto& repo : {legacy, current}) {
            QTemporaryDir temp;
            Network network;
            auto release = QJsonDocument::fromJson(Release().replace(Repository.toUtf8(), repo.toUtf8())).object();
            release["html_url"] = "https://github.com/" + repo + "/releases/tag/v1.2.0";
            auto assets = release["assets"].toArray();
            auto alias = assets.first().toObject();
            alias["name"] = oldName;
            alias["browser_download_url"] = alias["browser_download_url"].toString().replace(Filename, oldName);
            assets.prepend(alias);
            release["assets"] = assets;
            const auto sums = QCryptographicHash::hash("package", QCryptographicHash::Sha256).toHex() + "  " + Filename.toUtf8();
            network.responses = {{QJsonDocument(release).toJson()}, {sums}, {"package"}};
            UpdateManager manager(nullptr, &network, "1.1.0", repo == current ? legacy : current, temp.path(), temp.path(), "portable");
            manager.check();
            QTRY_COMPARE(manager.state(), UpdateManager::State::Available);
            QCOMPARE(network.requests.first().path(), "/repositories/1112014166/releases/latest");
            QCOMPARE(manager.release().filename, Filename);
            manager.download();
            QTRY_COMPARE(manager.state(), UpdateManager::State::Ready);
            assets.removeAt(1);
            release["assets"] = assets;
            QString error;
            UpdateRelease previous;
            QVERIFY(UpdateManager::parseRelease(QJsonDocument(release).toJson(), current, "portable", previous, error));
            QCOMPARE(previous.filename, oldName);
            QVERIFY(!previous.package.isEmpty());
        }
    }
    void validatesChecksumEntries() {
        QByteArray checksum; const QByteArray hash(64, 'a');
        QVERIFY(UpdateManager::parseChecksum(hash + "  " + Filename.toUtf8() + "\r\n", Filename, checksum));
        QCOMPARE(checksum, hash);
        const auto line = hash + " *" + Filename.toUtf8() + "\n";
        QVERIFY(!UpdateManager::parseChecksum(line + line, Filename, checksum));
        QVERIFY(!UpdateManager::parseChecksum(hash + "  other.zip", Filename, checksum));
    }
    void downloadsAndVerifiesFinalBytes_data() { QTest::addColumn<bool>("finalOnly"); QTest::newRow("ready-read") << false; QTest::newRow("finished-buffer") << true; }
    void selectsOnlyMatchingToolchain_data() {
        QTest::addColumn<QString>("toolchain"); QTest::addColumn<QString>("mode");
        for (const auto& toolchain : {"msvc", "ucrt"}) for (const auto& mode : {"msi", "portable"})
            QTest::newRow(qPrintable(QString(toolchain) + '-' + mode)) << QString(toolchain) << QString(mode);
    }
    void selectsOnlyMatchingToolchain() {
        QFETCH(QString, toolchain); QFETCH(QString, mode);
        const QString base = "https://github.com/" + Repository + "/releases/download/v1.2.0/";
        auto object = QJsonDocument::fromJson(Release()).object();
        QJsonArray assets;
        for (const auto& variant : {QString{}, QString("-msvc"), QString("-ucrt")}) {
            for (const auto& suffix : {".msi", "-portable.zip"}) {
                const auto name = "NestZip-1.2.0-windows-x64" + variant + suffix;
                assets.append(QJsonObject{{"name", name}, {"size", 7}, {"browser_download_url", base + name}});
            }
        }
        assets.append(QJsonObject{{"name", "SHA256SUMS.txt"}, {"browser_download_url", base + "SHA256SUMS.txt"}});
        object["assets"] = assets;
        UpdateRelease release; QString error;
        QVERIFY(UpdateManager::parseRelease(QJsonDocument(object).toJson(), Repository, mode, release, error, toolchain));
        const auto expected = "NestZip-1.2.0-windows-x64-" + toolchain + (mode == "msi" ? ".msi" : "-portable.zip");
        QCOMPARE(release.filename, expected); QCOMPARE(release.package, QUrl(base + expected));
        QJsonArray missing;
        for (const auto& asset : assets) if (asset.toObject()["name"].toString() != expected) missing.append(asset);
        object["assets"] = missing;
        QVERIFY(UpdateManager::parseRelease(QJsonDocument(object).toJson(), Repository, mode, release, error, toolchain));
        QVERIFY(release.package.isEmpty()); // Never switch compilers or select a legacy alias automatically.
        QVERIFY(!UpdateManager::parseRelease(QJsonDocument(object).toJson(), Repository, mode, release, error, "other"));
    }
    void downloadsAndVerifiesFinalBytes() {
        QFETCH(bool, finalOnly); QTemporaryDir temp; Network network;
        const QByteArray payload("package"); const auto hash = QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex();
        network.responses = {{Release()}, {hash + "  " + Filename.toUtf8()}, {payload, 200, finalOnly}};
        UpdateManager manager(nullptr, &network, "1.1.0", Repository, temp.path(), temp.path(), "portable");
        manager.check(); QTRY_COMPARE(manager.state(), UpdateManager::State::Available);
        manager.download(); QTRY_COMPARE(manager.state(), UpdateManager::State::Ready);
        QFile file(manager.packagePath()); QVERIFY(file.open(QIODevice::ReadOnly)); QCOMPARE(file.readAll(), payload);
        QCOMPARE(network.requests.size(), 3); QCOMPARE(manager.received(), payload.size());
#ifdef Q_OS_WIN
        QString error; QVERIFY(!manager.install(error)); QVERIFY(!error.isEmpty()); // Incomplete installations cannot launch the helper.
#endif
    }
    void rejectsInvalidDownloads_data() {
        QTest::addColumn<QByteArray>("payload"); QTest::addColumn<int>("status"); QTest::addColumn<QUrl>("redirect"); QTest::addColumn<QString>("reason");
        QTest::newRow("checksum") << QByteArray("damaged") << 200 << QUrl() << QString("SHA-256");
        QTest::newRow("oversize") << QByteArray("packageextra") << 200 << QUrl() << QStringLiteral("超过发布大小");
        QTest::newRow("short") << QByteArray("pack") << 200 << QUrl() << QStringLiteral("4 / 7 字节");
        QTest::newRow("http-error") << QByteArray("package") << 503 << QUrl() << QString("HTTP 503");
        QTest::newRow("untrusted-redirect") << QByteArray("package") << 200 << QUrl("https://evil.example/update.zip") << QStringLiteral("跳转");
        QTest::newRow("downgrade-redirect") << QByteArray("package") << 200 << QUrl("http://github.com/update.zip") << QStringLiteral("跳转");
    }
    void rejectsInvalidDownloads() {
        QFETCH(QByteArray, payload); QFETCH(int, status); QFETCH(QUrl, redirect); QFETCH(QString, reason);
        QTemporaryDir temp; Network network;
        const auto hash = QCryptographicHash::hash("package", QCryptographicHash::Sha256).toHex();
        network.responses = {{Release()}, {hash + "  " + Filename.toUtf8()}, {payload, status, false, redirect}};
        UpdateManager manager(nullptr, &network, "1.1.0", Repository, temp.path(), temp.path(), "portable");
        manager.check(); QTRY_COMPARE(manager.state(), UpdateManager::State::Available);
        manager.download(); QTRY_COMPARE(manager.state(), UpdateManager::State::DownloadFailed); QVERIFY(manager.packagePath().isEmpty());
        QVERIFY2(manager.status().contains(reason), qPrintable(manager.status()));
        QDir directory(temp.path());
        for (const auto& child : directory.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
            QVERIFY(QDir(directory.filePath(child)).entryList(QDir::Files).isEmpty());
    }
    void retriesPackageViaOfficialAsset_data() {
        QTest::addColumn<QByteArray>("body"); QTest::addColumn<int>("status"); QTest::addColumn<bool>("interrupt");
        QTest::newRow("interrupted-stream") << QByteArray("pack") << 200 << true;
        QTest::newRow("short-response") << QByteArray("pac") << 200 << false;
        QTest::newRow("expired-url") << QByteArray("expired") << 403 << false;
        QTest::newRow("wrong-bytes") << QByteArray("damaged") << 200 << false;
        QTest::newRow("oversize") << QByteArray("packagegarbage") << 200 << false;
    }
    void retriesPackageViaOfficialAsset() {
        QFETCH(QByteArray, body); QFETCH(int, status); QFETCH(bool, interrupt);
        QTemporaryDir temp; Network network;
        const auto hash = QCryptographicHash::hash("package", QCryptographicHash::Sha256).toHex();
        network.responses = {{ReleaseWithAssetIds()}, {hash + "  " + Filename.toUtf8()},
            {body, status, false, {}, 0, interrupt ? QNetworkReply::RemoteHostClosedError : QNetworkReply::NoError}, {"package"}};
        UpdateManager manager(nullptr, &network, "1.1.0", Repository, temp.path(), temp.path(), "portable");
        manager.check(); QTRY_COMPARE(manager.state(), UpdateManager::State::Available);
        manager.download(); QTRY_COMPARE(manager.state(), UpdateManager::State::Ready);
        QCOMPARE(network.requests.size(), 4); QCOMPARE(network.requests.last().adjusted(QUrl::RemoveQuery), QUrl("https://api.github.com/repos/example/archive/releases/assets/123"));
        QCOMPARE(network.accepts.last(), QByteArray("application/octet-stream")); QCOMPARE(manager.received(), 7);
        QFile package(manager.packagePath()); QVERIFY(package.open(QIODevice::ReadOnly)); QCOMPARE(package.readAll(), QByteArray("package"));
    }
    void failedFallbackCanRetryWithoutRecheckingRelease() {
        QTemporaryDir temp; Network network;
        const auto sums = QCryptographicHash::hash("package", QCryptographicHash::Sha256).toHex() + "  " + Filename.toUtf8();
        network.responses = {{ReleaseWithAssetIds()}, {{}, 503}, {sums}, {{}, 403}, {"damaged"}, {sums}, {"package"}};
        UpdateManager manager(nullptr, &network, "1.1.0", Repository, temp.path(), temp.path(), "portable");
        manager.check(); QTRY_COMPARE(manager.state(), UpdateManager::State::Available);
        manager.download(); QTRY_COMPARE(manager.state(), UpdateManager::State::DownloadFailed);
        QCOMPARE(network.requests.size(), 5); QCOMPARE(network.requests[2].path(), QString("/repos/example/archive/releases/assets/124"));
        QVERIFY(manager.status().contains("SHA-256")); QVERIFY(manager.packagePath().isEmpty());
        for (const auto& dir : QDir(temp.path()).entryList(QDir::Dirs | QDir::NoDotAndDotDot))
            QVERIFY(QDir(temp.filePath(dir)).entryList(QDir::Files | QDir::Hidden).isEmpty());
        QString error; QVERIFY(!manager.install(error));
        manager.download(); QTRY_COMPARE(manager.state(), UpdateManager::State::Ready); QCOMPARE(network.requests.size(), 7);
    }
    void cancelsAndCanRetry() {
        QTemporaryDir temp; Network network;
        network.responses = {{Release(), 200, false, {}, 100}, {Release()}};
        UpdateManager manager(nullptr, &network, "1.1.0", Repository, temp.path(), temp.path(), "portable");
        manager.check(); manager.cancel(); QCOMPARE(manager.state(), UpdateManager::State::Idle);
        manager.check(); QTRY_COMPARE(manager.state(), UpdateManager::State::Available);
        const auto hash = QCryptographicHash::hash("package", QCryptographicHash::Sha256).toHex();
        network.responses = {{hash + "  " + Filename.toUtf8()}, {"package", 200, false, {}, 200}};
        manager.download(); QTRY_COMPARE(network.requests.size(), 4); manager.cancel();
        QCOMPARE(manager.state(), UpdateManager::State::Available); QVERIFY(manager.packagePath().isEmpty());
        QTest::qWait(220); QCOMPARE(manager.state(), UpdateManager::State::Available);
    }
    void cancellingFallbackDoesNotStartAnotherDownload() {
        QTemporaryDir temp; Network network;
        const auto sums = QCryptographicHash::hash("package", QCryptographicHash::Sha256).toHex() + "  " + Filename.toUtf8();
        network.responses = {{ReleaseWithAssetIds()}, {sums}, {"partial", 502}, {"package", 200, false, {}, 200}};
        UpdateManager manager(nullptr, &network, "1.1.0", Repository, temp.path(), temp.path(), "portable");
        manager.check(); QTRY_COMPARE(manager.state(), UpdateManager::State::Available);
        manager.download(); QTRY_COMPARE(network.requests.size(), 4);
        manager.cancel(); QTest::qWait(220); QCOMPARE(manager.state(), UpdateManager::State::Available);
        QCOMPARE(network.requests.size(), 4); QVERIFY(manager.packagePath().isEmpty());
    }
#ifdef Q_OS_WIN
    void failedInstallRestoresRetryControls_data() {
        QTest::addColumn<QByteArray>("result");
        QTest::newRow("reported-failure") << QByteArray(R"({"success":false,"error":"fixture: parent did not exit"})");
        QTest::newRow("malformed-result") << QByteArray("incomplete json");
        QTest::newRow("silent-exit") << QByteArray();
    }
    void failedInstallRestoresRetryControls() {
        QFETCH(QByteArray, result);
        QTemporaryDir temp; Network network;
        const auto hash = QCryptographicHash::hash("package", QCryptographicHash::Sha256).toHex();
        network.responses = {{Release()}, {hash + "  " + Filename.toUtf8()}, {"package"}};
        QFile helper(temp.filePath("Apply-Update.ps1")); QVERIFY(helper.open(QIODevice::WriteOnly));
        QByteArray script("param($Package,$Sha256,$Version,$TargetDirectory,$Mode,$ParentPid)\n");
        if (!result.isEmpty()) script += "[IO.File]::WriteAllText([IO.Path]::Combine([IO.Path]::GetDirectoryName($Package),'update-result.json'),'" + result + "')\n";
        script += "exit 1\n"; QCOMPARE(helper.write(script), script.size()); helper.close();
        UpdateManager manager(nullptr, &network, "1.1.0", Repository, temp.path(), temp.path(), "portable");
        manager.check(); QTRY_COMPARE(manager.state(), UpdateManager::State::Available);
        manager.download(); QTRY_COMPARE(manager.state(), UpdateManager::State::Ready);
        QString error; QVERIFY2(manager.install(error), qPrintable(error)); QCOMPARE(manager.state(), UpdateManager::State::Installing);
        QTRY_COMPARE_WITH_TIMEOUT(manager.state(), UpdateManager::State::Ready, 20000);
        QVERIFY(!manager.busy()); QVERIFY(QFileInfo::exists(manager.packagePath()));
        if (result.contains("parent did not exit")) QVERIFY(manager.status().contains("parent did not exit"));
        QVERIFY2(manager.install(error), qPrintable(error)); QCOMPARE(manager.state(), UpdateManager::State::Installing);
        QTRY_COMPARE_WITH_TIMEOUT(manager.state(), UpdateManager::State::Ready, 20000);
        const QDir work(QFileInfo(manager.packagePath()).absolutePath());
        QCOMPARE(work.entryList({"update-result.previous-*.json"}, QDir::Files).size(), result.isEmpty() ? 0 : 1);
    }
#endif
    void noDownloadForCurrentVersionOrIncompleteRelease() {
        QTemporaryDir temp; Network network; network.responses = {{Release()}};
        UpdateManager manager(nullptr, &network, "1.2.0", Repository, temp.path(), temp.path(), "portable");
        manager.check(); QTRY_COMPARE(manager.state(), UpdateManager::State::Idle); manager.download(); QCOMPARE(network.requests.size(), 1);
        Network invalid; invalid.responses = {{Release(0)}};
        UpdateManager incomplete(nullptr, &invalid, "1.1.0", Repository, temp.path(), temp.path(), "portable");
        incomplete.check();
#ifdef Q_OS_MACOS
        QTRY_COMPARE(incomplete.state(), UpdateManager::State::Available);
        QVERIFY(!incomplete.canDownload());
#else
        QTRY_COMPARE(incomplete.state(), UpdateManager::State::Error); incomplete.download();
#endif
        QCOMPARE(invalid.requests.size(), 1);
    }
};
QTEST_MAIN(UpdateTests)
#include "UpdateTests.moc"
