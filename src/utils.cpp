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

#include "utils.h"

#include <vector>

#include <pwd.h>
#include <unistd.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QItemSelectionModel>
#include <QLocale>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <qqml.h>

#include "albumsmodel.h"
#include "artistsmodel.h"
#include "dbusservice.h"
#include "directorycontentmodel.h"
#include "directorycontentproxymodel.h"
#include "directorytracksmodel.h"
#include "ffmpegmanager.h"
#include "filterproxymodel.h"
#include "genresmodel.h"
#include "librarydirectoriesmodel.h"
#include "libraryutils.h"
#include "mediaartutils.h"
#include "player.h"
#include "playlistmodel.h"
#include "playlistsmodel.h"
#include "playlistutils.h"
#include "queue.h"
#include "queuemodel.h"
#include "settings.h"
#include "tagutils.h"
#include "trackinfo.h"
#include "tracksmodel.h"

Q_DECLARE_METATYPE(unplayer::LibraryTrack)
Q_DECLARE_METATYPE(std::vector<unplayer::LibraryTrack>)

namespace unplayer
{
    void Utils::registerTypes()
    {
        qRegisterMetaType<std::vector<int>>();
        qRegisterMetaType<LibraryTrack>();
        qRegisterMetaType<std::vector<LibraryTrack>>();
        qRegisterMetaType<MediaLocation::Location>();
        qRegisterMetaType<AudioBackend::Backend>();
        qRegisterMetaType<ReplayGainMode::Mode>();

        const char* url = "harbour.unplayer";
        const int major = 0;
        const int minor = 1;

        qmlRegisterType<DBusService>(url, major, minor, "DBusService");

        qmlRegisterSingletonType<Settings>(url, major, minor, "Settings", [](QQmlEngine*, QJSEngine*) -> QObject* { return Settings::instance(); });
        qmlRegisterUncreatableType<MediaLocation>(url, major, minor, "MediaLocation", QString());
        qmlRegisterUncreatableType<AudioBackend>(url, major, minor, "AudioBackend", QString());
        qmlRegisterUncreatableType<ReplayGainMode>(url, major, minor, "ReplayGainMode", QString());
        qmlRegisterSingletonType<FFmpegManager>(url, major, minor, "FFmpegManager", [](QQmlEngine*, QJSEngine*) -> QObject* { return FFmpegManager::instance(); });
        qmlRegisterSingletonType<LibraryUtils>(url, major, minor, "LibraryUtils", [](QQmlEngine*, QJSEngine*) -> QObject* { return LibraryUtils::instance(); });

        qmlRegisterSingletonType<Player>(url, major, minor, "Player", [](QQmlEngine*, QJSEngine*) -> QObject* { return Player::instance(); });

        qmlRegisterUncreatableType<Queue>(url, major, minor, "Queue", QString());
        qmlRegisterType<QueueModel>(url, major, minor, "QueueModel");

        qmlRegisterType<ArtistsModel>(url, major, minor, "ArtistsModel");
        qmlRegisterType<AlbumsModel>(url, major, minor, "AlbumsModel");

        qmlRegisterType<TracksModel>(url, major, minor, "TracksModel");
        qmlRegisterUncreatableType<TracksModelSortMode>(url, major, minor, "TracksModelSortMode", QString());
        qmlRegisterUncreatableType<TracksModelInsideAlbumSortMode>(url, major, minor, "TracksModelInsideAlbumSortMode", QString());

        qmlRegisterType<GenresModel>(url, major, minor, "GenresModel");

        qmlRegisterSingletonType<PlaylistUtils>(url, major, minor, "PlaylistUtils", [](QQmlEngine*, QJSEngine*) -> QObject* { return PlaylistUtils::instance(); });
        qmlRegisterType<PlaylistsModel>(url, major, minor, "PlaylistsModel");
        qmlRegisterType<PlaylistModel>(url, major, minor, "PlaylistModel");

        qmlRegisterType<DirectoryTracksModel>(url, major, minor, "DirectoryTracksModel");
        qmlRegisterType<DirectoryTracksProxyModel>(url, major, minor, "DirectoryTracksProxyModel");

        qmlRegisterType<DirectoryContentModel>(url, major, minor, "DirectoryContentModel");
        qmlRegisterType<DirectoryContentProxyModel>(url, major, minor, "DirectoryContentProxyModel");

        qmlRegisterType<FilterProxyModel>(url, major, minor, "FilterProxyModel");
        qmlRegisterType<QItemSelectionModel>();
        qmlRegisterType<QAbstractItemModel>();

        qmlRegisterSingletonType<Utils>(url, major, minor, "Utils", [](QQmlEngine*, QJSEngine*) -> QObject* { return new Utils(); });
        qmlRegisterType<TrackInfo>(url, major, minor, "TrackInfo");
        qmlRegisterType<TrackAudioCodecInfo>(url, major, minor, "TrackAudioCodecInfo");
        qmlRegisterType<LibraryDirectoriesModel>(url, major, minor, "LibraryDirectoriesModel");

        qmlRegisterSingletonType<Tags>(url, major, minor, "Tags", [](QQmlEngine*, QJSEngine*) -> QObject* { return new Tags(); });

        qmlRegisterSingletonType<MediaArtUtils>(url, major, minor, "MediaArtUtils", [](QQmlEngine*, QJSEngine*) -> QObject* { return MediaArtUtils::instance(); });
        qmlRegisterType<RandomMediaArt>(url, major, minor, "RandomMediaArt");
    }

    QString Utils::formatDuration(int seconds)
    {
        const int hours = seconds / 3600;
        seconds %= 3600;
        const int minutes = seconds / 60;
        seconds %= 60;

        const QLocale locale;

        if (hours > 0) {
            return qApp->translate("unplayer", "%1 h %2 m").arg(locale.toString(hours), locale.toString(minutes));
        }

        if (minutes > 0) {
            return qApp->translate("unplayer", "%1 m %2 s").arg(locale.toString(minutes), locale.toString(seconds));
        }

        return qApp->translate("unplayer", "%1 s").arg(locale.toString(seconds));
    }

    QString Utils::formatByteSize(double size)
    {
        int unit = 0;
        while (size >= 1024.0 && unit < 8) {
            size /= 1024.0;
            unit++;
        }

        QString string;
        if (unit == 0) {
            string = QString::number(size);
        } else {
            string = QLocale().toString(size, 'f', 1);
        }

        switch (unit) {
        case 0:
            return qApp->translate("unplayer", "%1 B").arg(string);
        case 1:
            return qApp->translate("unplayer", "%1 KiB").arg(string);
        case 2:
            return qApp->translate("unplayer", "%1 MiB").arg(string);
        case 3:
            return qApp->translate("unplayer", "%1 GiB").arg(string);
        case 4:
            return qApp->translate("unplayer", "%1 TiB").arg(string);
        case 5:
            return qApp->translate("unplayer", "%1 PiB").arg(string);
        case 6:
            return qApp->translate("unplayer", "%1 EiB").arg(string);
        case 7:
            return qApp->translate("unplayer", "%1 ZiB").arg(string);
        case 8:
            return qApp->translate("unplayer", "%1 YiB").arg(string);
        }

        return QString();
    }

    QString Utils::escapeRegExp(const QString& string)
    {
        return QRegularExpression::escape(string);
    }

    QString Utils::homeDirectory()
    {
        return QStandardPaths::writableLocation(QStandardPaths::HomeLocation);
    }

    QString Utils::homeMusicDirectory()
    {
        const QString musicDir(QStandardPaths::writableLocation(QStandardPaths::MusicLocation));
        if (!musicDir.isEmpty()) {
            return QDir::cleanPath(musicDir);
        }
        return QDir::cleanPath(homeDirectory() + QStringLiteral("/Music"));
    }

    namespace
    {
        QString detectUserName()
        {
            const struct passwd* const pw = getpwuid(getuid());
            if (pw && pw->pw_name && pw->pw_name[0] != '\0') {
                return QString::fromLocal8Bit(pw->pw_name);
            }
            const QByteArray userEnv(qgetenv("USER"));
            if (!userEnv.isEmpty()) {
                return QString::fromLocal8Bit(userEnv);
            }
            const QByteArray lognameEnv(qgetenv("LOGNAME"));
            if (!lognameEnv.isEmpty()) {
                return QString::fromLocal8Bit(lognameEnv);
            }
            const QString homeName(QFileInfo(QStandardPaths::writableLocation(QStandardPaths::HomeLocation)).fileName());
            if (!homeName.isEmpty()) {
                return homeName;
            }
            return QLatin1String("defaultuser");
        }

        QString unescapeMountPath(QString path)
        {
            path.replace(QLatin1String("\\040"), QLatin1String(" "));
            path.replace(QLatin1String("\\011"), QLatin1String("\t"));
            path.replace(QLatin1String("\\012"), QLatin1String("\n"));
            path.replace(QLatin1String("\\134"), QLatin1String("\\"));
            return path;
        }
        bool isVirtualFsType(const QString& fsType)
        {
            return fsType == QLatin1String("autofs")
                    || fsType == QLatin1String("tmpfs")
                    || fsType == QLatin1String("devtmpfs")
                    || fsType == QLatin1String("ramfs")
                    || fsType == QLatin1String("proc")
                    || fsType == QLatin1String("sysfs");
        }

        bool isSdcardMountPoint(const QString& rawMountPoint, const QString& mountPrefix, const QString& fsType)
        {
            if (isVirtualFsType(fsType)) {
                return false;
            }
            const QString mountPoint(QDir::cleanPath(rawMountPoint));
            if (!mountPoint.startsWith(mountPrefix)) {
                return false;
            }
            const QString uuid(mountPoint.mid(mountPrefix.size()));
            return !uuid.isEmpty()
                    && uuid != QLatin1String(".")
                    && uuid != QLatin1String("..")
                    && !uuid.contains(QLatin1Char('/'));
        }

        QString findMountedSdcardPath(const QString& mediaRoot)
        {
            const QString mountPrefix(mediaRoot + QLatin1Char('/'));
            bool openedAnyFile = false;

            const QLatin1String mountFiles[] = {QLatin1String("/proc/mounts"), QLatin1String("/etc/mtab")};
            for (const QLatin1String& mountFilePath : mountFiles) {
                QFile mountFile(mountFilePath);
                if (mountFile.open(QIODevice::ReadOnly)) {
                    openedAnyFile = true;
                    const QStringList lines(QString::fromUtf8(mountFile.readAll()).split(QLatin1Char('\n')));
                    for (const QString& line : lines) {
                        const QStringList fields(line.split(QLatin1Char(' ')));
                        if (fields.size() >= 3) {
                            const QString mountPoint(unescapeMountPath(fields.at(1)));
                            const QString& fsType = fields.at(2);
                            if (isSdcardMountPoint(mountPoint, mountPrefix, fsType)) {
                                return QDir::cleanPath(mountPoint);
                            }
                        }
                    }
                }
            }

            if (!openedAnyFile) {
                QProcess mountProcess;
                mountProcess.start(QStringLiteral("mount"), QStringList());
                if (mountProcess.waitForFinished(1500)
                        && mountProcess.exitStatus() == QProcess::NormalExit
                        && mountProcess.exitCode() == 0) {
                    const QStringList lines(QString::fromLocal8Bit(mountProcess.readAllStandardOutput()).split(QLatin1Char('\n')));
                    for (const QString& line : lines) {
                        const int onIndex = line.indexOf(QLatin1String(" on "));
                        if (onIndex < 0) {
                            continue;
                        }
                        const int typeIndex = line.lastIndexOf(QLatin1String(" type "));
                        if (typeIndex <= onIndex + 4) {
                            continue;
                        }
                        const QString mountPoint(line.mid(onIndex + 4, typeIndex - (onIndex + 4)));
                        const int optionsIndex = line.indexOf(QLatin1Char(' '), typeIndex + 6);
                        const QString fsType((optionsIndex > typeIndex + 6)
                                             ? line.mid(typeIndex + 6, optionsIndex - (typeIndex + 6))
                                             : line.mid(typeIndex + 6).trimmed());
                        if (isSdcardMountPoint(mountPoint, mountPrefix, fsType)) {
                            return QDir::cleanPath(mountPoint);
                        }
                    }
                }
            }

            return QString();
        }
    }

    bool Utils::isSdcardMounted()
    {
        return !sdcardPath(true).isEmpty();
    }

    QString Utils::sdcardPath(bool emptyIfNotMounted)
    {
        const QString mediaRoot(QStringLiteral("/run/media/") + detectUserName());
        const QString mountedPath(findMountedSdcardPath(mediaRoot));
        if (!mountedPath.isEmpty()) {
            return mountedPath;
        }

        if (emptyIfNotMounted) {
            return QString();
        }
        return mediaRoot;
    }

    QString Utils::sdcardMusicDirectory()
    {
        const QString path(sdcardPath(true));
        if (path.isEmpty()) {
            return QString();
        }
        return QDir::cleanPath(path + QStringLiteral("/Music"));
    }

    QStringList Utils::imageNameFilters()
    {
        QStringList nameFilters;
        const QList<QByteArray> formats(QImageReader::supportedImageFormats());
        nameFilters.reserve(formats.size());
        for (const QByteArray& format : formats) {
            nameFilters.append(QString::fromLatin1("*.%1").arg(QString::fromLatin1(format)));
        }
        return nameFilters;
    }

    QString Utils::translators()
    {
        QFile file(QLatin1String(":/translators.html"));
        file.open(QIODevice::ReadOnly);
        return QString(file.readAll());
    }

    QString Utils::license()
    {
        QFile file(QLatin1String(":/license.html"));
        file.open(QIODevice::ReadOnly);
        return QLatin1String(file.readAll());
    }

    void Utils::disableSilicaFlickableBounceEffect(QObject* silicaFlickable)
    {
        if (silicaFlickable) {
            for (QObject* child : silicaFlickable->children()) {
                if (child->inherits("DeclarativeBounceEffect")) {
                    child->setProperty("flickable", QVariant::fromValue<QObject*>(nullptr));
                    break;
                }
            }
        }
    }
}
