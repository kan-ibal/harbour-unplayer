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

#ifndef UNPLAYER_PLAYER_H
#define UNPLAYER_PLAYER_H

#include <array>
#include <cstddef>
#include <optional>

#include <QMediaPlayer>
#include <QObject>
#include <QTimer>
#include <QUrl>

#include "tagutils.h"

class MprisPlayer;

namespace unplayer
{
    class FFmpegPlayer;
    class Queue;
    struct QueueTrack;

    class Player final : public QObject
    {
        Q_OBJECT
        Q_PROPERTY(bool playing READ isPlaying NOTIFY playingChanged)
        Q_PROPERTY(bool stopAfterEos READ stopAfterEos WRITE setStopAfterEos NOTIFY stopAfterEosChanged)
        Q_PROPERTY(unplayer::Queue* queue READ queue CONSTANT)
        Q_PROPERTY(qint64 duration READ duration NOTIFY durationChanged)
        Q_PROPERTY(qint64 position READ position WRITE setPosition NOTIFY positionChanged)
        Q_PROPERTY(bool seekable READ isSeekable NOTIFY seekableChanged)
    public:
        static Player* instance();

        bool isPlaying() const;

        qint64 duration() const;
        qint64 position() const;
        void setPosition(qint64 position);
        bool isSeekable() const;

        bool stopAfterEos() const;
        void setStopAfterEos(bool stop);

        Queue* queue() const;

        Q_INVOKABLE void play();
        Q_INVOKABLE void pause();
        Q_INVOKABLE void stop();

        Q_INVOKABLE void saveState() const;
        Q_INVOKABLE void restoreState();

    private:
        explicit Player(QObject* parent);

        QMediaPlayer* activePlayer() const;
        QMediaPlayer* standbyPlayer() const;
        bool usingFFmpeg() const;

        void handleStateChanged(size_t playerIndex, QMediaPlayer::State newState);
        void handleMediaStatusChanged(size_t playerIndex, QMediaPlayer::MediaStatus status);
        void handleEndOfMedia();
        void handleFFmpegStateChanged(QMediaPlayer::State newState);
        void handleFFmpegError(const QString& message);
        void switchBackend();

        bool canUsePreloadedTrack(const QUrl& url) const;
        bool isPreloadedTrackReady(const QUrl& url) const;
        void switchToPreloadedPlayer(bool retireAsynchronously);
        void retireOldPlayer();
        void syncActivePlayerState(bool preservePlayingState = false);
        void schedulePreloadNextTrack();
        void preloadNextTrackIfNeeded();
        void clearPreloadedTrack();
        void scheduleGaplessHandoff();
        void onGaplessHandoffTimeout();

        void updateMprisMetadata(const QueueTrack* track);
        void updateReplayGainVolume();
        void updateStandbyReplayGainVolume();

        std::array<QMediaPlayer*, 2> mPlayers;
        size_t mActivePlayerIndex;
        QMediaPlayer* mRetiringPlayer;
        FFmpegPlayer* mFFmpegPlayer;
        Queue* mQueue;
        MprisPlayer* mMpris;
        QTimer mPreloadTimer;
        QTimer mGaplessHandoffTimer;
        QTimer mRetireTimer;

        bool mUseFFmpeg;
        bool mSettingNewTrack;
        bool mHandlingGaplessTransition;
        bool mRestoringTracks;

        bool mStopAfterEos;
        bool mStoppedAfterEos;

        QMediaPlayer::State mReportedState;

        std::optional<tagutils::ReplayGainInfo> mCurrentReplayGain;
        std::optional<tagutils::ReplayGainInfo> mPreloadedReplayGain;
        QUrl mPreloadedUrl;

    signals:
        void playingChanged();
        void stopAfterEosChanged();
        void durationChanged(qint64 duration);
        void positionChanged(qint64 position);
        void seekableChanged(bool seekable);
    };
}

#endif // UNPLAYER_PLAYER_H
