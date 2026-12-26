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

#ifndef UNPLAYER_FFMPEGMANAGER_H
#define UNPLAYER_FFMPEGMANAGER_H

#include <QObject>
#include <QPointer>
#include <QString>

class QFile;
class QNetworkAccessManager;
class QNetworkReply;

namespace unplayer
{
    class FFmpegManager final : public QObject
    {
        Q_OBJECT
        Q_PROPERTY(bool installed READ isInstalled NOTIFY stateChanged)
        Q_PROPERTY(bool customInstalled READ isCustomInstalled NOTIFY stateChanged)
        Q_PROPERTY(QString executablePath READ executablePath NOTIFY stateChanged)
        Q_PROPERTY(QString installDirectory READ installDirectory CONSTANT)
        Q_PROPERTY(QString version READ version NOTIFY stateChanged)
        Q_PROPERTY(QString architecture READ architecture CONSTANT)
        Q_PROPERTY(QString assetName READ assetName CONSTANT)
        Q_PROPERTY(bool downloadSupported READ isDownloadSupported CONSTANT)
        Q_PROPERTY(bool busy READ isBusy NOTIFY busyChanged)
        Q_PROPERTY(double progress READ progress NOTIFY progressChanged)
        Q_PROPERTY(QString statusText READ statusText NOTIFY statusTextChanged)
        Q_PROPERTY(QString errorString READ errorString NOTIFY errorStringChanged)
    public:
        static FFmpegManager* instance();

        bool isInstalled() const;
        bool isCustomInstalled() const;
        QString executablePath() const;
        QString installDirectory() const;
        QString customExecutablePath() const;
        QString version() const;
        QString architecture() const;
        QString assetName() const;
        bool isDownloadSupported() const;
        bool isBusy() const;
        double progress() const;
        QString statusText() const;
        QString errorString() const;

        Q_INVOKABLE void download();
        Q_INVOKABLE void cancelDownload();
        Q_INVOKABLE void remove();
        Q_INVOKABLE void refresh();

    private:
        explicit FFmpegManager(QObject* parent);

        void setBusy(bool busy);
        void setProgress(double progress);
        void setStatusText(const QString& text);
        void setErrorString(const QString& error);

        void startArchiveDownload(const QString& url, const QString& releaseTag);
        void extractDownloadedArchive(const QString& zipPath, const QString& releaseTag);
        void cleanupTempFiles();
        void finishWithError(const QString& message);
        QString detectVersion(const QString& executable) const;

        QNetworkAccessManager* mNetworkManager;
        QPointer<QNetworkReply> mActiveReply;
        QFile* mDownloadFile;
        QString mTempZipPath;
        QString mPendingReleaseTag;

        QString mInstallDirectory;
        QString mArchitecture;
        QString mAssetName;
        QString mExecutablePath;
        QString mVersion;
        bool mCustomInstalled;
        bool mBusy;
        bool mCancelled;
        double mProgress;
        QString mStatusText;
        QString mErrorString;

    signals:
        void stateChanged();
        void busyChanged(bool busy);
        void progressChanged(double progress);
        void statusTextChanged(const QString& text);
        void errorStringChanged(const QString& error);
    };
}

#endif // UNPLAYER_FFMPEGMANAGER_H
