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

#include "settings.h"

#include <algorithm>
#include <cmath>

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QSettings>
#include <QStandardPaths>

#include "utils.h"

namespace unplayer
{
    namespace
    {
        QSettings* createSettings(QObject* parent)
        {
#ifdef UNPLAYER_SAILFISHOS
            const QString configDir(QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation));
            if (!configDir.isEmpty()) {
                if (!QDir().mkpath(configDir)) {
                    qWarning() << "Failed to create config directory:" << configDir;
                }
                QString appName(QCoreApplication::applicationName());
                if (appName.isEmpty()) {
                    appName = QStringLiteral("unplayer");
                }
                return new QSettings(QString::fromLatin1("%1/%2.conf").arg(configDir, appName),
                                     QSettings::NativeFormat,
                                     parent);
            }
#endif
            return new QSettings(parent);
        }
        const QLatin1String libraryDirectoriesKey("libraryDirectories");
        const QLatin1String libraryDirectoryLocationKey("libraryDirectoryLocation");
        const QLatin1String playlistsDirectoryLocationKey("playlistsDirectoryLocation");
        const QLatin1String openLibraryOnStartupKey("openLibraryOnStartup");

        QString libraryDirectoryForLocation(MediaLocation::Location location)
        {
            return (location == MediaLocation::SdCard)
                    ? Utils::sdcardMusicDirectory()
                    : Utils::homeMusicDirectory();
        }

        QString playlistsDirectoryForLocation(MediaLocation::Location location)
        {
            const QString libraryDir(libraryDirectoryForLocation(location));
            if (libraryDir.isEmpty()) {
                return QString();
            }
            return QDir::cleanPath(libraryDir + QStringLiteral("/playlists"));
        }

        MediaLocation::Location locationFromPath(const QString& path)
        {
            const QString sdcard(Utils::sdcardPath(true));
            if ((!sdcard.isEmpty() && path.startsWith(sdcard))
                    || path.startsWith(QLatin1String("/run/media/"))
                    || path.startsWith(QLatin1String("/media/sdcard"))) {
                return MediaLocation::SdCard;
            }
            return MediaLocation::Internal;
        }
        const QLatin1String blacklistedDirectoriesKey("blacklistedDirectories");
        const QLatin1String defaultDirectoryKey("defaultDirectory");
        const QLatin1String useDirectoryMediaArtKey("useDirectoryMediaArt");
        const QLatin1String restorePlayerStateKey("restorePlayerState");
        const QLatin1String showVideoFilesKey("showVideoFiles");
        const QLatin1String useAlbumArtistKey("useAlbumArtist");
        const QLatin1String showNowPlayingCodecInfoKey("showNowPlayingCodecInfo");
        const QLatin1String audioBackendKey("audioBackend");
        const QLatin1String gaplessPlaybackKey("gaplessPlayback");
        const QLatin1String replayGainEnabledKey("replayGainEnabled");
        const QLatin1String replayGainModeKey("replayGainMode");
        const QLatin1String replayGainPreventClippingKey("replayGainPreventClipping");
        const QLatin1String replayGainPreampKey("replayGainPreamp");
        const QLatin1String replayGainFallbackGainKey("replayGainFallbackGain");

        const QLatin1String artistsSortDescendingKey("artistsSortDescending");

        const QLatin1String albumsSortDescendingKey("albumsSortDescending");
        const QLatin1String albumsSortModeKey("albumsSortMode");

        const QLatin1String allAlbumsSortDescendingKey("allAlbumsSortDescending");
        const QLatin1String allAlbumsSortModeKey("allAlbumsSortMode");

        const QLatin1String albumTracksSortDescendingKey("albumTracksSortDescending");
        const QLatin1String albumTracksSortModeKey("albumTracksSortMode");

        const QLatin1String artistTracksSortDescendingKey("artistTracksSortDescending");
        const QLatin1String artistTracksSortModeKey("artistTracksSortMode");
        const QLatin1String artistTracksInsideAlbumSortModeKey("artistTracksInsideSortMode");

        const QLatin1String allTracksSortDescendingKey("allTracksSortDescending");
        const QLatin1String allTracksSortModeKey("allTracksSortMode");
        const QLatin1String allTracksInsideAlbumSortModeKey("allTracksInsideSortMode");

        const QLatin1String genresSortDescendingKey("genresSortDescending");

        const QLatin1String queueTracksKey("state/queueTracks");
        const QLatin1String queuePositionKey("state/queuePosition");
        const QLatin1String shuffleKey("state/shuffle");
        const QLatin1String repeatModeKey("state/repeatMode");
        const QLatin1String playerPositionKey("state/playerPosition");
        const QLatin1String stopAfterEosKey("state/stopAfterEos");
    }

    Settings* Settings::instance()
    {
        static const auto p = new Settings(qApp);
        return p;
    }

    bool Settings::hasLibraryDirectories() const
    {
        return !libraryDirectories().isEmpty();
    }

    MediaLocation::Location Settings::libraryDirectoryLocation() const
    {
        const int location = mSettings->value(libraryDirectoryLocationKey, static_cast<int>(MediaLocation::Internal)).toInt();
        return (location == static_cast<int>(MediaLocation::SdCard)) ? MediaLocation::SdCard : MediaLocation::Internal;
    }

    void Settings::setLibraryDirectoryLocation(MediaLocation::Location location)
    {
        if (location == MediaLocation::SdCard && !Utils::isSdcardMounted()) {
            qWarning() << "Cannot set library directory to SD card: no sdcard is mounted";
            return;
        }
        if (location != libraryDirectoryLocation()) {
            const QString newLibraryDirectory(libraryDirectoryForLocation(location));
            if (newLibraryDirectory.isEmpty()) {
                return;
            }
            mSettings->setValue(libraryDirectoryLocationKey, static_cast<int>(location));
            mSettings->setValue(libraryDirectoriesKey, QStringList{newLibraryDirectory});
            mSettings->setValue(defaultDirectoryKey, newLibraryDirectory);
            mSettings->sync();
            emit libraryDirectoryLocationChanged(location);
            emit libraryDirectoriesChanged();
        }
    }

    QString Settings::libraryDirectory() const
    {
        return libraryDirectoryForLocation(libraryDirectoryLocation());
    }

    MediaLocation::Location Settings::playlistsDirectoryLocation() const
    {
        const int location = mSettings->value(playlistsDirectoryLocationKey, static_cast<int>(MediaLocation::Internal)).toInt();
        return (location == static_cast<int>(MediaLocation::SdCard)) ? MediaLocation::SdCard : MediaLocation::Internal;
    }

    void Settings::setPlaylistsDirectoryLocation(MediaLocation::Location location)
    {
        if (location == MediaLocation::SdCard && !Utils::isSdcardMounted()) {
            qWarning() << "Cannot set playlists directory to SD card: no sdcard is mounted";
            return;
        }
        if (location != playlistsDirectoryLocation()) {
            const QString newPlaylistsDirectory(playlistsDirectoryForLocation(location));
            if (newPlaylistsDirectory.isEmpty()) {
                return;
            }
            mSettings->setValue(playlistsDirectoryLocationKey, static_cast<int>(location));
            mSettings->sync();
            emit playlistsDirectoryLocationChanged(location);
        }
    }

    QString Settings::playlistsDirectory() const
    {
        return playlistsDirectoryForLocation(playlistsDirectoryLocation());
    }

    QStringList Settings::libraryDirectories() const
    {
        const QString dir(libraryDirectory());
        if (dir.isEmpty()) {
            return QStringList();
        }
        return QStringList{dir};
    }

    void Settings::setLibraryDirectories(const QStringList& directories)
    {
        mSettings->setValue(libraryDirectoriesKey, directories);
        if (!directories.isEmpty()) {
            mSettings->setValue(libraryDirectoryLocationKey, static_cast<int>(locationFromPath(directories.first())));
        }
        mSettings->sync();
        emit libraryDirectoryLocationChanged(libraryDirectoryLocation());
        emit libraryDirectoriesChanged();
    }

    bool Settings::openLibraryOnStartup() const
    {
        return mSettings->value(openLibraryOnStartupKey, false).toBool();
    }

    void Settings::setOpenLibraryOnStartup(bool open)
    {
        mSettings->setValue(openLibraryOnStartupKey, open);
        mSettings->sync();
    }

    bool Settings::useAlbumArtist() const
    {
        return mSettings->value(useAlbumArtistKey, false).toBool();
    }

    void Settings::setUseAlbumArtist(bool use)
    {
        mSettings->setValue(useAlbumArtistKey, use);
        mSettings->sync();
    }

    QStringList Settings::blacklistedDirectories() const
    {
        return mSettings->value(blacklistedDirectoriesKey).toStringList();
    }

    void Settings::setBlacklistedDirectories(const QStringList& directories)
    {
        mSettings->setValue(blacklistedDirectoriesKey, directories);
        mSettings->sync();
    }

    QString Settings::defaultDirectory() const
    {
        return mSettings->value(defaultDirectoryKey, libraryDirectory()).toString();
    }

    void Settings::setDefaultDirectory(const QString& directory)
    {
        mSettings->setValue(defaultDirectoryKey, directory);
        mSettings->sync();
    }

    bool Settings::useDirectoryMediaArt() const
    {
        return mSettings->value(useDirectoryMediaArtKey, false).toBool();
    }

    void Settings::setUseDirectoryMediaArt(bool use)
    {
        mSettings->setValue(useDirectoryMediaArtKey, use);
        mSettings->sync();
    }

    bool Settings::restorePlayerState() const
    {
        return mSettings->value(restorePlayerStateKey, true).toBool();
    }

    void Settings::setRestorePlayerState(bool restore)
    {
        mSettings->setValue(restorePlayerStateKey, restore);
        mSettings->sync();
    }

    bool Settings::showVideoFiles() const
    {
        return mSettings->value(showVideoFilesKey, false).toBool();
    }

    void Settings::setShowVideoFiles(bool show)
    {
        mSettings->setValue(showVideoFilesKey, show);
        mSettings->sync();
    }

    bool Settings::showNowPlayingCodecInfo() const
    {
        return mSettings->value(showNowPlayingCodecInfoKey, true).toBool();
    }

    void Settings::setShowNowPlayingCodecInfo(bool show)
    {
        if (show != showNowPlayingCodecInfo()) {
            mSettings->setValue(showNowPlayingCodecInfoKey, show);
            mSettings->sync();
            emit showNowPlayingCodecInfoChanged(show);
        }
    }

    AudioBackend::Backend Settings::audioBackend() const
    {
        const int backend = mSettings->value(audioBackendKey, static_cast<int>(AudioBackend::QMediaPlayer)).toInt();
        return (backend == static_cast<int>(AudioBackend::FFmpeg)) ? AudioBackend::FFmpeg : AudioBackend::QMediaPlayer;
    }

    void Settings::setAudioBackend(AudioBackend::Backend backend)
    {
        if (backend != audioBackend()) {
            mSettings->setValue(audioBackendKey, static_cast<int>(backend));
            mSettings->sync();
            emit audioBackendChanged(backend);
        }
    }

    bool Settings::gaplessPlayback() const
    {
        return mSettings->value(gaplessPlaybackKey, true).toBool();
    }

    void Settings::setGaplessPlayback(bool enabled)
    {
        if (enabled != gaplessPlayback()) {
            mSettings->setValue(gaplessPlaybackKey, enabled);
            mSettings->sync();
            emit gaplessPlaybackChanged(enabled);
        }
    }

    bool Settings::replayGainEnabled() const
    {
        return mSettings->value(replayGainEnabledKey, false).toBool();
    }

    void Settings::setReplayGainEnabled(bool enabled)
    {
        if (enabled != replayGainEnabled()) {
            mSettings->setValue(replayGainEnabledKey, enabled);
            mSettings->sync();
            emit replayGainEnabledChanged(enabled);
        }
    }

    ReplayGainMode::Mode Settings::replayGainMode() const
    {
        const int mode = mSettings->value(replayGainModeKey, static_cast<int>(ReplayGainMode::Track)).toInt();
        return (mode == static_cast<int>(ReplayGainMode::Album)) ? ReplayGainMode::Album : ReplayGainMode::Track;
    }

    void Settings::setReplayGainMode(ReplayGainMode::Mode mode)
    {
        if (mode != replayGainMode()) {
            mSettings->setValue(replayGainModeKey, static_cast<int>(mode));
            mSettings->sync();
            emit replayGainModeChanged(mode);
        }
    }

    bool Settings::replayGainPreventClipping() const
    {
        return mSettings->value(replayGainPreventClippingKey, true).toBool();
    }

    void Settings::setReplayGainPreventClipping(bool preventClipping)
    {
        if (preventClipping != replayGainPreventClipping()) {
            mSettings->setValue(replayGainPreventClippingKey, preventClipping);
            mSettings->sync();
            emit replayGainPreventClippingChanged(preventClipping);
        }
    }

    double Settings::replayGainPreamp() const
    {
        bool ok = false;
        const double preamp = mSettings->value(replayGainPreampKey, 0.0).toDouble(&ok);
        if (!ok || !std::isfinite(preamp)) {
            return 0.0;
        }
        return std::clamp(preamp, -15.0, 6.0);
    }

    void Settings::setReplayGainPreamp(double preamp)
    {
        if (!std::isfinite(preamp)) {
            return;
        }
        preamp = std::clamp(preamp, -15.0, 6.0);
        if (std::abs(preamp - replayGainPreamp()) > 1e-6) {
            mSettings->setValue(replayGainPreampKey, preamp);
            mSettings->sync();
            emit replayGainPreampChanged(preamp);
        }
    }

    double Settings::replayGainFallbackGain() const
    {
        bool ok = false;
        const double fallbackGain = mSettings->value(replayGainFallbackGainKey, 0.0).toDouble(&ok);
        if (!ok || !std::isfinite(fallbackGain)) {
            return 0.0;
        }
        return std::clamp(fallbackGain, -15.0, 0.0);
    }

    void Settings::setReplayGainFallbackGain(double fallbackGain)
    {
        if (!std::isfinite(fallbackGain)) {
            return;
        }
        fallbackGain = std::clamp(fallbackGain, -15.0, 0.0);
        if (std::abs(fallbackGain - replayGainFallbackGain()) > 1e-6) {
            mSettings->setValue(replayGainFallbackGainKey, fallbackGain);
            mSettings->sync();
            emit replayGainFallbackGainChanged(fallbackGain);
        }
    }

    bool Settings::artistsSortDescending() const
    {
        return mSettings->value(artistsSortDescendingKey, false).toBool();
    }

    void Settings::setArtistsSortDescending(bool descending)
    {
        mSettings->setValue(artistsSortDescendingKey, descending);
        mSettings->sync();
    }

    bool Settings::albumsSortDescending() const
    {
        return mSettings->value(albumsSortDescendingKey, false).toBool();
    }

    int Settings::albumsSortMode(int defaultMode) const
    {
        return mSettings->value(albumsSortModeKey, defaultMode).toInt();
    }

    void Settings::setAlbumsSortSettings(bool descending, int sortMode)
    {
        mSettings->setValue(albumsSortDescendingKey, descending);
        mSettings->setValue(albumsSortModeKey, sortMode);
        mSettings->sync();
    }

    bool Settings::allAlbumsSortDescending() const
    {
        return mSettings->value(allAlbumsSortDescendingKey, false).toBool();
    }

    int Settings::allAlbumsSortMode(int defaultMode) const
    {
        return mSettings->value(allAlbumsSortModeKey, defaultMode).toInt();
    }

    void Settings::setAllAlbumsSortSettings(bool descending, int sortMode)
    {
        mSettings->setValue(allAlbumsSortDescendingKey, descending);
        mSettings->setValue(allAlbumsSortModeKey, sortMode);
        mSettings->sync();
    }

    bool Settings::albumTracksSortDescending() const
    {
        return mSettings->value(albumTracksSortDescendingKey, false).toBool();
    }

    int Settings::albumTracksSortMode(int defaultMode) const
    {
        return mSettings->value(albumTracksSortModeKey, defaultMode).toInt();
    }

    void Settings::setAlbumTracksSortSettings(bool descending, int sortMode)
    {
        mSettings->setValue(albumTracksSortDescendingKey, descending);
        mSettings->setValue(albumTracksSortModeKey, sortMode);
        mSettings->sync();
    }

    bool Settings::artistTracksSortDescending() const
    {
        return mSettings->value(artistTracksSortDescendingKey, false).toBool();
    }

    int Settings::artistTracksSortMode(int defaultMode) const
    {
        return mSettings->value(artistTracksSortModeKey, defaultMode).toInt();
    }

    int Settings::artistTracksInsideAlbumSortMode(int defaultMode) const
    {
        return mSettings->value(artistTracksInsideAlbumSortModeKey, defaultMode).toInt();
    }

    void Settings::setArtistTracksSortSettings(bool descending, int sortMode, int insideAlbumSortMode)
    {
        mSettings->setValue(artistTracksSortDescendingKey, descending);
        mSettings->setValue(artistTracksSortModeKey, sortMode);
        mSettings->setValue(artistTracksInsideAlbumSortModeKey, insideAlbumSortMode);
        mSettings->sync();
    }

    bool Settings::allTracksSortDescending() const
    {
        return mSettings->value(allTracksSortDescendingKey, false).toBool();
    }

    int Settings::allTracksSortMode(int defaultMode) const
    {
        return mSettings->value(allTracksSortModeKey, defaultMode).toInt();
    }

    int Settings::allTracksInsideAlbumSortMode(int defaultMode) const
    {
        return mSettings->value(allTracksInsideAlbumSortModeKey, defaultMode).toInt();
    }

    void Settings::setAllTracksSortSettings(bool descending, int sortMode, int insideAlbumSortMode)
    {
        mSettings->setValue(allTracksSortDescendingKey, descending);
        mSettings->setValue(allTracksSortModeKey, sortMode);
        mSettings->setValue(allTracksInsideAlbumSortModeKey, insideAlbumSortMode);
        mSettings->sync();
    }

    bool Settings::genresSortDescending() const
    {
        return mSettings->value(genresSortDescendingKey, false).toBool();
    }

    void Settings::setGenresSortDescending(bool descending)
    {
        mSettings->setValue(genresSortDescendingKey, descending);
        mSettings->sync();
    }

    QStringList Settings::queueTracks() const
    {
        return mSettings->value(queueTracksKey).toStringList();
    }

    int Settings::queuePosition() const
    {
        return mSettings->value(queuePositionKey).toInt();
    }

    bool Settings::shuffle() const
    {
        return mSettings->value(shuffleKey).toBool();
    }

    int Settings::repeatMode() const
    {
        return mSettings->value(repeatModeKey).toInt();
    }

    long long Settings::playerPosition() const
    {
        return mSettings->value(playerPositionKey).toLongLong();
    }

    bool Settings::stopAfterEos() const
    {
        return mSettings->value(stopAfterEosKey).toBool();
    }

    void Settings::savePlayerState(const QStringList& tracks,
                                   int queuePosition,
                                   bool shuffle,
                                   int repeatMode,
                                   long long playerPosition,
                                   bool stopAfterEos)
    {
        mSettings->setValue(queueTracksKey, tracks);
        mSettings->setValue(queuePositionKey, queuePosition);
        mSettings->setValue(shuffleKey, shuffle);
        mSettings->setValue(repeatModeKey, repeatMode);
        mSettings->setValue(playerPositionKey, playerPosition);
        mSettings->setValue(stopAfterEosKey, stopAfterEos);
        mSettings->sync();
    }

    Settings::Settings(QObject* parent)
        : QObject(parent),
          mSettings(createSettings(this))
    {
        if (!mSettings->contains(libraryDirectoryLocationKey)) {
            MediaLocation::Location initialLocation = MediaLocation::Internal;
            const QStringList existing(mSettings->value(libraryDirectoriesKey).toStringList());
            if (!existing.isEmpty()) {
                initialLocation = locationFromPath(existing.first());
            }
            if (initialLocation == MediaLocation::SdCard && !Utils::isSdcardMounted()) {
                initialLocation = MediaLocation::Internal;
            }
            mSettings->setValue(libraryDirectoryLocationKey, static_cast<int>(initialLocation));
            mSettings->setValue(libraryDirectoriesKey, QStringList{libraryDirectoryForLocation(initialLocation)});
            mSettings->sync();
        }
    }
}
