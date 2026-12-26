/*
 * Unplayer
 * Copyright (C) 2015-2019 Alexey Rochev <equeim@gmail.com>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "ffmpegmanager.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

#include <zlib.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QStandardPaths>
#include <QStringList>
#include <QSysInfo>
#include <QUrl>
#include <QtConcurrentRun>

#include "fileutils.h"
#include "settings.h"
#include "utilsfunctions.h"

namespace unplayer
{
    namespace
    {
        constexpr const char* defaultArm64DownloadUrl = "https://github.com/eugeneware/ffmpeg-static/releases/download/b6.1.1/ffmpeg-linux-arm64.gz";
        constexpr const char* defaultArm32DownloadUrl = "https://github.com/eugeneware/ffmpeg-static/releases/download/b6.1.1/ffmpeg-linux-arm.gz";
        constexpr const char* defaultReleaseTag = "b6.1.1";
        constexpr qint64 ioBufferSize = 64 * 1024;

        QString assetNameForArchitecture(const QString& arch)
        {
            const QString lower(arch.toLower());
            if (lower == QLatin1String("arm64") || lower == QLatin1String("aarch64")) {
                return QStringLiteral("ffmpeg-linux-arm64.gz");
            }
            if (lower == QLatin1String("arm32") || lower == QLatin1String("armv7hl")) {
                return QStringLiteral("ffmpeg-linux-arm.gz");
            }
            return QString();
        }

        QString directDownloadUrlForArchitecture(const QString& arch)
        {
            const QString lower(arch.toLower());
            if (lower == QLatin1String("arm64") || lower == QLatin1String("aarch64")) {
                return QString::fromLatin1(defaultArm64DownloadUrl);
            }
            if (lower == QLatin1String("arm32") || lower == QLatin1String("armv7hl")) {
                return QString::fromLatin1(defaultArm32DownloadUrl);
            }
            return QString();
        }

        QString formatBytesMiB(qint64 bytes)
        {
            return QString::number(static_cast<double>(bytes) / (1024.0 * 1024.0), 'f', 1);
        }

        bool isElfBinary(const QString& filePath)
        {
            QFile file(filePath);
            if (!file.open(QIODevice::ReadOnly)) {
                return false;
            }
            const QByteArray magic(file.read(4));
            return (magic.size() == 4 &&
                    magic[0] == '\x7f' &&
                    magic[1] == 'E' &&
                    magic[2] == 'L' &&
                    magic[3] == 'F');
        }

        struct ExtractResult
        {
            bool ok = false;
            QString error;
        };

        ExtractResult extractFFmpegFromGzip(const QString& gzPath, const QString& destPath)
        {
            QFile gzFile(gzPath);
            if (!gzFile.open(QIODevice::ReadOnly)) {
                return {false, QStringLiteral("Failed to open downloaded archive: %1").arg(gzFile.errorString())};
            }

            if (gzFile.size() < 18) {
                return {false, QStringLiteral("Downloaded archive is too small or corrupted")};
            }

            const QString tempOutPath(destPath + QStringLiteral(".tmp"));
            QFile::remove(tempOutPath);
            QFile outFile(tempOutPath);
            if (!outFile.open(QIODevice::WriteOnly)) {
                return {false, QStringLiteral("Failed to create output file: %1").arg(outFile.errorString())};
            }

            auto cleanupFail = [&](const QString& msg) -> ExtractResult {
                outFile.close();
                QFile::remove(tempOutPath);
                return {false, msg};
            };

            std::array<unsigned char, ioBufferSize> inBuf{};
            std::array<unsigned char, ioBufferSize> outBuf{};
            z_stream strm{};
            if (inflateInit2(&strm, 16 + MAX_WBITS) != Z_OK) {
                return cleanupFail(QStringLiteral("Failed to initialize zlib gzip decompressor"));
            }

            int zret = Z_OK;
            while (zret != Z_STREAM_END) {
                if (strm.avail_in == 0) {
                    const qint64 got = gzFile.read(reinterpret_cast<char*>(inBuf.data()), ioBufferSize);
                    if (got < 0) {
                        inflateEnd(&strm);
                        return cleanupFail(QStringLiteral("Failed to read downloaded archive: %1").arg(gzFile.errorString()));
                    }
                    if (got == 0) {
                        inflateEnd(&strm);
                        return cleanupFail(QStringLiteral("Unexpected end of gzip archive"));
                    }
                    strm.next_in = inBuf.data();
                    strm.avail_in = static_cast<uInt>(got);
                }

                strm.next_out = outBuf.data();
                strm.avail_out = static_cast<uInt>(outBuf.size());
                zret = inflate(&strm, Z_NO_FLUSH);
                if (zret != Z_OK && zret != Z_STREAM_END) {
                    inflateEnd(&strm);
                    return cleanupFail(QStringLiteral("Gzip decompression failed (zlib error %1)").arg(zret));
                }

                const qint64 produced = static_cast<qint64>(outBuf.size() - strm.avail_out);
                if (produced > 0 && outFile.write(reinterpret_cast<const char*>(outBuf.data()), produced) != produced) {
                    inflateEnd(&strm);
                    return cleanupFail(QStringLiteral("Failed to write ffmpeg binary: %1").arg(outFile.errorString()));
                }
            }
            inflateEnd(&strm);

            if (!outFile.flush()) {
                return cleanupFail(QStringLiteral("Failed to flush ffmpeg binary: %1").arg(outFile.errorString()));
            }
            outFile.close();

            if (!isElfBinary(tempOutPath)) {
                QFile::remove(tempOutPath);
                return {false, QStringLiteral("Extracted ffmpeg file is not a valid Linux ELF binary")};
            }

            const QFile::Permissions execPerms =
                QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner |
                QFile::ReadGroup | QFile::ExeGroup |
                QFile::ReadOther | QFile::ExeOther;
            if (!QFile::setPermissions(tempOutPath, execPerms)) {
                QFile::remove(tempOutPath);
                return {false, QStringLiteral("Failed to mark ffmpeg binary as executable")};
            }

            if (QFile::exists(destPath) && !QFile::remove(destPath)) {
                QFile::remove(tempOutPath);
                return {false, QStringLiteral("Failed to replace existing ffmpeg binary")};
            }

            if (!QFile::rename(tempOutPath, destPath)) {
                QFile::remove(tempOutPath);
                return {false, QStringLiteral("Failed to move ffmpeg binary into %1").arg(QFileInfo(destPath).path())};
            }

            return {true, QString()};
        }
    }

    FFmpegManager* FFmpegManager::instance()
    {
        static const auto m = new FFmpegManager(qApp);
        return m;
    }

    FFmpegManager::FFmpegManager(QObject* parent)
        : QObject(parent),
          mNetworkManager(new QNetworkAccessManager(this)),
          mDownloadFile(nullptr),
          mInstallDirectory(QDir::cleanPath(QStandardPaths::writableLocation(QStandardPaths::HomeLocation) +
                                            QStringLiteral("/.local/share/harbour-unplayer/bin"))),
          mArchitecture(QSysInfo::currentCpuArchitecture()),
          mAssetName(assetNameForArchitecture(mArchitecture)),
          mCustomInstalled(false),
          mBusy(false),
          mCancelled(false),
          mProgress(0.0)
    {
        refresh();
    }

    bool FFmpegManager::isInstalled() const
    {
        return !mExecutablePath.isEmpty();
    }

    bool FFmpegManager::isCustomInstalled() const
    {
        return mCustomInstalled;
    }

    QString FFmpegManager::executablePath() const
    {
        return mExecutablePath;
    }

    QString FFmpegManager::installDirectory() const
    {
        return mInstallDirectory;
    }

    QString FFmpegManager::customExecutablePath() const
    {
        return QDir::cleanPath(mInstallDirectory + QStringLiteral("/ffmpeg"));
    }

    QString FFmpegManager::version() const
    {
        return mVersion;
    }

    QString FFmpegManager::architecture() const
    {
        return mArchitecture;
    }

    QString FFmpegManager::assetName() const
    {
        return mAssetName;
    }

    bool FFmpegManager::isDownloadSupported() const
    {
        return !mAssetName.isEmpty();
    }

    bool FFmpegManager::isBusy() const
    {
        return mBusy;
    }

    double FFmpegManager::progress() const
    {
        return mProgress;
    }

    QString FFmpegManager::statusText() const
    {
        return mStatusText;
    }

    QString FFmpegManager::errorString() const
    {
        return mErrorString;
    }

    void FFmpegManager::refresh()
    {
        const QString customPath(customExecutablePath());
        const QFileInfo customInfo(customPath);
        QString newExecutable;
        bool newCustom = false;

        if (customInfo.exists() && customInfo.isFile() && customInfo.isExecutable()) {
            newExecutable = customPath;
            newCustom = true;
        } else {
            const QString localBinPath(QDir::cleanPath(QStandardPaths::writableLocation(QStandardPaths::HomeLocation) +
                                                       QStringLiteral("/.local/bin/ffmpeg")));
            const QFileInfo localBinInfo(localBinPath);
            if (localBinInfo.exists() && localBinInfo.isFile() && localBinInfo.isExecutable()) {
                newExecutable = localBinPath;
            } else {
                const QString systemPath(QStandardPaths::findExecutable(QStringLiteral("ffmpeg")));
                if (!systemPath.isEmpty()) {
                    newExecutable = systemPath;
                }
            }
        }

        const QString newVersion = newExecutable.isEmpty() ? QString() : detectVersion(newExecutable);
        const bool changed = (newExecutable != mExecutablePath || newCustom != mCustomInstalled || newVersion != mVersion);
        if (changed) {
            mExecutablePath = newExecutable;
            mCustomInstalled = newCustom;
            mVersion = newVersion;
        }
        fileutils::setFFmpegSupport(Settings::instance()->audioBackend() == AudioBackend::FFmpeg, mExecutablePath);
        if (changed) {
            emit stateChanged();
        }
    }

    void FFmpegManager::download()
    {
        if (mBusy) {
            return;
        }

        if (!isDownloadSupported()) {
            finishWithError(qApp->translate("unplayer", "No package available for %1").arg(mArchitecture));
            return;
        }

        if (!QDir().mkpath(mInstallDirectory)) {
            finishWithError(qApp->translate("unplayer", "Failed to create directory: %1").arg(mInstallDirectory));
            return;
        }

        mCancelled = false;
        setErrorString(QString());
        setProgress(0.0);
        setBusy(true);

        const QString directUrl(directDownloadUrlForArchitecture(mArchitecture));
        if (directUrl.isEmpty()) {
            finishWithError(qApp->translate("unplayer", "No package available for %1").arg(mArchitecture));
            return;
        }

        startArchiveDownload(directUrl, QString::fromLatin1(defaultReleaseTag));
    }

    void FFmpegManager::startArchiveDownload(const QString& url, const QString& releaseTag)
    {
        cleanupTempFiles();
        mPendingReleaseTag = releaseTag;
        mTempZipPath = QDir::cleanPath(mInstallDirectory + QStringLiteral("/.ffmpeg-download.gz.part"));

        mDownloadFile = new QFile(mTempZipPath, this);
        if (!mDownloadFile->open(QIODevice::WriteOnly)) {
            const QString err(mDownloadFile->errorString());
            cleanupTempFiles();
            finishWithError(qApp->translate("unplayer", "Failed to create temporary file: %1").arg(err));
            return;
        }

        const QString displayVersion(releaseTag.isEmpty() ? mAssetName : releaseTag);
        setStatusText(qApp->translate("unplayer", "Downloading FFmpeg %1...").arg(displayVersion));

        QNetworkRequest request{QUrl(url)};
        request.setAttribute(QNetworkRequest::FollowRedirectsAttribute, true);
        request.setRawHeader("User-Agent", "harbour-unplayer");

        QNetworkReply* reply = mNetworkManager->get(request);
        mActiveReply = reply;

        QObject::connect(reply, &QNetworkReply::readyRead, this, [this, reply]() {
            if (mDownloadFile && !mCancelled) {
                const QByteArray chunk(reply->readAll());
                if (!chunk.isEmpty()) {
                    mDownloadFile->write(chunk);
                }
            }
        });

        QObject::connect(reply, &QNetworkReply::downloadProgress, this, [this, displayVersion](qint64 received, qint64 total) {
            if (mCancelled) {
                return;
            }
            if (total > 0) {
                setProgress(static_cast<double>(received) / static_cast<double>(total));
                setStatusText(qApp->translate("unplayer", "Downloading FFmpeg %1 (%2 / %3 MiB)")
                                  .arg(displayVersion, formatBytesMiB(received), formatBytesMiB(total)));
            } else if (received > 0) {
                setStatusText(qApp->translate("unplayer", "Downloading FFmpeg %1 (%2 MiB)")
                                  .arg(displayVersion, formatBytesMiB(received)));
            }
        });

        QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, releaseTag]() {
            reply->deleteLater();
            if (mActiveReply == reply) {
                mActiveReply.clear();
            }

            if (mDownloadFile) {
                if (!mCancelled) {
                    const QByteArray tail(reply->readAll());
                    if (!tail.isEmpty()) {
                        mDownloadFile->write(tail);
                    }
                    mDownloadFile->flush();
                }
                const QFile::FileError writeError = mDownloadFile->error();
                const QString writeErrorString = mDownloadFile->errorString();
                mDownloadFile->close();
                delete mDownloadFile;
                mDownloadFile = nullptr;

                if (writeError != QFile::NoError && !mCancelled) {
                    cleanupTempFiles();
                    finishWithError(qApp->translate("unplayer", "Failed to save FFmpeg archive: %1").arg(writeErrorString));
                    return;
                }
            }

            if (mCancelled) {
                cleanupTempFiles();
                setBusy(false);
                setProgress(0.0);
                setStatusText(qApp->translate("unplayer", "Download cancelled"));
                return;
            }

            if (reply->error() != QNetworkReply::NoError) {
                cleanupTempFiles();
                finishWithError(qApp->translate("unplayer", "Download failed: %1").arg(reply->errorString()));
                return;
            }

            extractDownloadedArchive(mTempZipPath, releaseTag);
        });
    }

    void FFmpegManager::extractDownloadedArchive(const QString& zipPath, const QString& releaseTag)
    {
        setProgress(1.0);
        setStatusText(qApp->translate("unplayer", "Extracting FFmpeg..."));

        const QString destPath(customExecutablePath());
        auto future = QtConcurrent::run([zipPath, destPath]() {
            return extractFFmpegFromGzip(zipPath, destPath);
        });

        onFutureFinished(future, this, [this, releaseTag](const ExtractResult& result) {
            cleanupTempFiles();
            if (!result.ok) {
                finishWithError(result.error);
                return;
            }

            const QString customPath(customExecutablePath());
            QProcess checkProc;
            checkProc.start(customPath, QStringList{QStringLiteral("-version")});
            if (!checkProc.waitForStarted(2000) || !checkProc.waitForFinished(3000)
                    || checkProc.exitStatus() != QProcess::NormalExit || checkProc.exitCode() != 0) {
                const QString stderrText(QString::fromUtf8(checkProc.readAllStandardError()).trimmed());
                checkProc.kill();
                checkProc.waitForFinished(500);
                QFile::remove(customPath);
                refresh();
                finishWithError(stderrText.isEmpty()
                                    ? qApp->translate("unplayer", "FFmpeg was extracted but is not executable")
                                    : stderrText.left(300));
                return;
            }

            refresh();
            setBusy(false);
            setProgress(0.0);
            if (!isCustomInstalled()) {
                finishWithError(qApp->translate("unplayer", "FFmpeg was extracted but is not executable"));
                return;
            }
            const QString label = !mVersion.isEmpty() ? mVersion : releaseTag;
            setStatusText(qApp->translate("unplayer", "FFmpeg installed (%1)").arg(label));
        });
    }

    void FFmpegManager::cancelDownload()
    {
        if (!mBusy) {
            return;
        }
        mCancelled = true;
        if (mActiveReply) {
            mActiveReply->abort();
        }
    }

    void FFmpegManager::remove()
    {
        if (mBusy) {
            return;
        }
        const QString customPath(customExecutablePath());
        if (QFile::exists(customPath)) {
            if (!QFile::remove(customPath)) {
                finishWithError(qApp->translate("unplayer", "Failed to remove %1").arg(customPath));
                return;
            }
        }
        setErrorString(QString());
        setStatusText(qApp->translate("unplayer", "Removed downloaded FFmpeg"));
        refresh();
    }

    void FFmpegManager::cleanupTempFiles()
    {
        if (mDownloadFile) {
            mDownloadFile->close();
            delete mDownloadFile;
            mDownloadFile = nullptr;
        }
        if (!mTempZipPath.isEmpty()) {
            QFile::remove(mTempZipPath);
            mTempZipPath.clear();
        }
        QFile::remove(customExecutablePath() + QStringLiteral(".tmp"));
    }

    void FFmpegManager::finishWithError(const QString& message)
    {
        qWarning() << "FFmpegManager:" << message;
        setBusy(false);
        setProgress(0.0);
        setStatusText(QString());
        setErrorString(message);
    }

    void FFmpegManager::setBusy(bool busy)
    {
        if (busy != mBusy) {
            mBusy = busy;
            emit busyChanged(mBusy);
        }
    }

    void FFmpegManager::setProgress(double progress)
    {
        const double clamped = std::clamp(progress, 0.0, 1.0);
        if (std::abs(clamped - mProgress) > 1e-4) {
            mProgress = clamped;
            emit progressChanged(mProgress);
        }
    }

    void FFmpegManager::setStatusText(const QString& text)
    {
        if (text != mStatusText) {
            mStatusText = text;
            emit statusTextChanged(mStatusText);
        }
    }

    void FFmpegManager::setErrorString(const QString& error)
    {
        if (error != mErrorString) {
            mErrorString = error;
            emit errorStringChanged(mErrorString);
        }
    }

    QString FFmpegManager::detectVersion(const QString& executable) const
    {
        QProcess proc;
        proc.start(executable, QStringList{QStringLiteral("-version")});
        if (!proc.waitForStarted(2000) || !proc.waitForFinished(3000)) {
            proc.kill();
            proc.waitForFinished(500);
            return QString();
        }
        const QString firstLine(QString::fromUtf8(proc.readAllStandardOutput()).section(QLatin1Char('\n'), 0, 0).trimmed());
        if (firstLine.startsWith(QLatin1String("ffmpeg version "))) {
            return firstLine.mid(15).section(QLatin1Char(' '), 0, 0);
        }
        return firstLine;
    }
}
