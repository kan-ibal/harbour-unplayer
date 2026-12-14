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

#include "player.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include <QCoreApplication>
#include <QDebug>
#include <QFileInfo>
#include <QMediaContent>

#include <MprisPlayer>

#ifdef UNPLAYER_SAILFISHOS
#include <notification.h>
#endif

#include "fileutils.h"
#include "queue.h"
#include "settings.h"

namespace unplayer
{
    namespace
    {
        constexpr qint64 gaplessLookaheadMs = 1000;

        Mpris::LoopStatus loopStatus(Queue::RepeatMode mode) {
            switch (mode) {
            case Queue::NoRepeat:
                return Mpris::None;
            case Queue::RepeatAll:
                return Mpris::Playlist;
            case Queue::RepeatOne:
                return Mpris::Track;
            default:
                return Mpris::None;
            }
        }

        Queue::RepeatMode repeatMode(Mpris::LoopStatus status) {
            switch (status) {
            case Mpris::None:
                return Queue::NoRepeat;
            case Mpris::Playlist:
                return Queue::RepeatAll;
            case Mpris::Track:
                return Queue::RepeatOne;
            default:
                return Queue::NoRepeat;
            }
        }

        int computeReplayGainVolume(const std::optional<tagutils::ReplayGainInfo>& replayGain, bool logDetails)
        {
            const auto settings = Settings::instance();
            if (!settings->replayGainEnabled()) {
                return 100;
            }

            std::optional<double> gainDb;
            std::optional<double> peak;
            if (replayGain) {
                if (settings->replayGainMode() == ReplayGainMode::Album) {
                    if (replayGain->albumGain) {
                        gainDb = replayGain->albumGain;
                        peak = replayGain->albumPeak ? replayGain->albumPeak : replayGain->trackPeak;
                    } else if (replayGain->trackGain) {
                        gainDb = replayGain->trackGain;
                        peak = replayGain->trackPeak ? replayGain->trackPeak : replayGain->albumPeak;
                    }
                } else {
                    if (replayGain->trackGain) {
                        gainDb = replayGain->trackGain;
                        peak = replayGain->trackPeak ? replayGain->trackPeak : replayGain->albumPeak;
                    } else if (replayGain->albumGain) {
                        gainDb = replayGain->albumGain;
                        peak = replayGain->albumPeak ? replayGain->albumPeak : replayGain->trackPeak;
                    }
                }
            }

            const double totalGainDb = gainDb
                    ? (*gainDb + settings->replayGainPreamp())
                    : settings->replayGainFallbackGain();

            double linearGain = std::pow(10.0, totalGainDb / 20.0);
            if (settings->replayGainPreventClipping() && peak && *peak > 0.0) {
                const double maxLinearGain = 1.0 / (*peak);
                if (linearGain > maxLinearGain) {
                    linearGain = maxLinearGain;
                }
            }

            const int targetVolume = std::clamp(static_cast<int>(std::lround(linearGain * 100.0)), 0, 100);
            if (logDetails) {
                qInfo("ReplayGain: gain = %s dB, peak = %s, total = %.2f dB, volume = %d%%",
                      gainDb ? QByteArray::number(*gainDb, 'f', 2).constData() : "none",
                      peak ? QByteArray::number(*peak, 'f', 6).constData() : "none",
                      totalGainDb,
                      targetVolume);
            }
            return targetVolume;
        }

#ifdef UNPLAYER_SAILFISHOS
        void showErrorNotification(QMediaPlayer::Error error, const QString& errorString)
        {
            QString summary;
            if (error == QMediaPlayer::FormatError) {
                summary = qApp->translate("unplayer", "File format is not supported");
            } else {
                summary = qApp->translate("unplayer", "Error playing file");
            }
            Notification notification;
            notification.setIsTransient(true);
            notification.setPreviewSummary(summary);
            notification.setPreviewBody(errorString);
            notification.publish();
        }
#endif
    }

    Player* Player::instance()
    {
        static const auto p = new Player(qApp);
        return p;
    }

    bool Player::isPlaying() const
    {
        return (activePlayer()->state() == QMediaPlayer::PlayingState);
    }

    qint64 Player::duration() const
    {
        return activePlayer()->duration();
    }

    qint64 Player::position() const
    {
        return activePlayer()->position();
    }

    void Player::setPosition(qint64 position)
    {
        mGaplessHandoffTimer.stop();
        activePlayer()->setPosition(position);
        scheduleGaplessHandoff();
    }

    bool Player::isSeekable() const
    {
        return activePlayer()->isSeekable();
    }

    bool Player::stopAfterEos() const
    {
        return mStopAfterEos;
    }

    void Player::setStopAfterEos(bool stop)
    {
        if (stop != mStopAfterEos) {
            mStopAfterEos = stop;
            emit stopAfterEosChanged();
            if (mStopAfterEos) {
                mGaplessHandoffTimer.stop();
                clearPreloadedTrack();
            } else {
                schedulePreloadNextTrack();
                scheduleGaplessHandoff();
            }
        }
    }

    Queue* Player::queue() const
    {
        return mQueue;
    }

    void Player::play()
    {
        activePlayer()->play();
    }

    void Player::pause()
    {
        mGaplessHandoffTimer.stop();
        activePlayer()->pause();
    }

    void Player::stop()
    {
        mGaplessHandoffTimer.stop();
        retireOldPlayer();
        clearPreloadedTrack();
        activePlayer()->stop();
    }

    void Player::saveState() const
    {
        QStringList tracks;
        tracks.reserve(static_cast<int>(mQueue->tracks().size()));
        for (const auto& track : mQueue->tracks()) {
            tracks.push_back(track->url.toString());
        }
        Settings::instance()->savePlayerState(tracks,
                                              mQueue->currentIndex(),
                                              mQueue->isShuffle(),
                                              mQueue->repeatMode(),
                                              position(),
                                              mStopAfterEos);
    }

    void Player::restoreState()
    {
        mQueue->setShuffle(Settings::instance()->shuffle());
        mQueue->setRepeatMode(Settings::instance()->repeatMode());
        mStopAfterEos = Settings::instance()->stopAfterEos();
        const auto tracks(Settings::instance()->queueTracks());
        if (!tracks.isEmpty()) {
            mRestoringTracks = true;
            mQueue->addTracksFromUrls(tracks, true, Settings::instance()->queuePosition());
        }
    }

    Player::Player(QObject* parent)
        : QObject(parent),
          mPlayers{new QMediaPlayer(this), new QMediaPlayer(this)},
          mActivePlayerIndex(0),
          mRetiringPlayer(nullptr),
          mQueue(new Queue(this)),
          mMpris(new MprisPlayer(this)),
          mSettingNewTrack(false),
          mHandlingGaplessTransition(false),
          mRestoringTracks(false),
          mStopAfterEos(false),
          mStoppedAfterEos(false),
          mReportedState(QMediaPlayer::StoppedState)
    {
        mPreloadTimer.setSingleShot(true);
        mPreloadTimer.setInterval(100);
        QObject::connect(&mPreloadTimer, &QTimer::timeout, this, &Player::preloadNextTrackIfNeeded);

        mGaplessHandoffTimer.setSingleShot(true);
        mGaplessHandoffTimer.setTimerType(Qt::PreciseTimer);
        QObject::connect(&mGaplessHandoffTimer, &QTimer::timeout, this, &Player::onGaplessHandoffTimeout);

        mRetireTimer.setSingleShot(true);
        mRetireTimer.setInterval(250);
        QObject::connect(&mRetireTimer, &QTimer::timeout, this, &Player::retireOldPlayer);

        mMpris->setServiceName(QLatin1String("unplayer"));
        mMpris->setCanControl(true);

        mMpris->setLoopStatus(loopStatus(mQueue->repeatMode()));
        QObject::connect(mQueue, &Queue::repeatModeChanged, this, [=]() {
            mMpris->setLoopStatus(loopStatus(mQueue->repeatMode()));
        });

        mMpris->setShuffle(mQueue->isShuffle());
        QObject::connect(mQueue, &Queue::shuffleChanged, this, [=]() {
            mMpris->setShuffle(mQueue->isShuffle());
        });

        for (size_t i = 0; i < mPlayers.size(); ++i) {
            QMediaPlayer* player = mPlayers[i];
            player->setNotifyInterval(100);
            QObject::connect(player, &QMediaPlayer::stateChanged, this, [=](QMediaPlayer::State newState) {
                handleStateChanged(i, newState);
            });
            QObject::connect(player, &QMediaPlayer::mediaStatusChanged, this, [=](QMediaPlayer::MediaStatus status) {
                handleMediaStatusChanged(i, status);
            });
            QObject::connect(player, static_cast<void(QMediaPlayer::*)(QMediaPlayer::Error)>(&QMediaPlayer::error), this, [=](QMediaPlayer::Error error) {
                if (player == mRetiringPlayer) {
                    QTimer::singleShot(0, this, &Player::retireOldPlayer);
                } else if (i == mActivePlayerIndex) {
                    qWarning() << "error" << error << player->errorString();
#ifdef UNPLAYER_SAILFISHOS
                    showErrorNotification(error, player->errorString());
#endif
                } else {
                    qWarning() << "Gapless preload error" << error << player->errorString();
                    mPreloadedUrl.clear();
                    mPreloadedReplayGain.reset();
                }
            });
            QObject::connect(player, &QMediaPlayer::positionChanged, this, [=](qint64 pos) {
                if (i == mActivePlayerIndex && !mSettingNewTrack) {
                    mMpris->setPosition(pos * 1000);
                    emit positionChanged(pos);
                    if (!mGaplessHandoffTimer.isActive()) {
                        scheduleGaplessHandoff();
                    }
                }
            });
            QObject::connect(player, &QMediaPlayer::durationChanged, this, [=](qint64 dur) {
                if (i == mActivePlayerIndex && !mSettingNewTrack) {
                    emit durationChanged(dur);
                    scheduleGaplessHandoff();
                }
            });
            QObject::connect(player, &QMediaPlayer::seekableChanged, this, [=](bool seek) {
                if (i == mActivePlayerIndex && !mSettingNewTrack) {
                    emit seekableChanged(seek);
                    scheduleGaplessHandoff();
                }
            });
        }

        const auto settings = Settings::instance();
        QObject::connect(settings, &Settings::gaplessPlaybackChanged, this, [this](bool enabled) {
            if (enabled) {
                schedulePreloadNextTrack();
                scheduleGaplessHandoff();
            } else {
                mGaplessHandoffTimer.stop();
                clearPreloadedTrack();
            }
        });
        QObject::connect(settings, &Settings::replayGainEnabledChanged, this, [this](bool) {
            updateReplayGainVolume();
            updateStandbyReplayGainVolume();
        });
        QObject::connect(settings, &Settings::replayGainModeChanged, this, [this](ReplayGainMode::Mode) {
            updateReplayGainVolume();
            updateStandbyReplayGainVolume();
        });
        QObject::connect(settings, &Settings::replayGainPreventClippingChanged, this, [this](bool) {
            updateReplayGainVolume();
            updateStandbyReplayGainVolume();
        });
        QObject::connect(settings, &Settings::replayGainPreampChanged, this, [this](double) {
            updateReplayGainVolume();
            updateStandbyReplayGainVolume();
        });
        QObject::connect(settings, &Settings::replayGainFallbackGainChanged, this, [this](double) {
            updateReplayGainVolume();
            updateStandbyReplayGainVolume();
        });

        QObject::connect(mQueue, &Queue::nextTrackChanged, this, [this]() {
            schedulePreloadNextTrack();
            scheduleGaplessHandoff();
        });

        QObject::connect(mQueue, &Queue::currentTrackChanged, this, [=](bool setAsCurrentWasSet) {
            qInfo() << "currentTrackChanged, setAsCurrentWasSet =" << setAsCurrentWasSet;
            qInfo("currentIndex = %d", mQueue->currentIndex());

            if (mHandlingGaplessTransition) {
                if (mQueue->currentIndex() != -1) {
                    const QueueTrack* track = mQueue->tracks()[static_cast<size_t>(mQueue->currentIndex())].get();
                    qInfo() << "Gapless transition to track =" << track->url;
                    updateMprisMetadata(track);
                }
                return;
            }

            mGaplessHandoffTimer.stop();
            mStoppedAfterEos = false;

            if (mQueue->currentIndex() == -1) {
                retireOldPlayer();
                clearPreloadedTrack();
                mCurrentReplayGain.reset();

                mSettingNewTrack = true;
                activePlayer()->stop();
                activePlayer()->setMedia(QMediaContent());
                updateReplayGainVolume();
                mSettingNewTrack = false;

                syncActivePlayerState();
                updateMprisMetadata(nullptr);
            } else {
                const QueueTrack* track = mQueue->tracks()[static_cast<size_t>(mQueue->currentIndex())].get();
                qInfo() << "track =" << track->url;

                if (!mRestoringTracks && Settings::instance()->gaplessPlayback() && canUsePreloadedTrack(track->url)) {
                    switchToPreloadedPlayer(false);
                    updateMprisMetadata(track);
                    schedulePreloadNextTrack();
                    scheduleGaplessHandoff();
                    return;
                }

                retireOldPlayer();
                clearPreloadedTrack();

                if (track->url.isLocalFile()) {
                    const QString filePath(track->url.path());
                    mCurrentReplayGain = tagutils::getTrackReplayGainInfo(filePath, fileutils::extensionFromSuffix(QFileInfo(filePath).suffix()));
                } else {
                    mCurrentReplayGain.reset();
                }

                mSettingNewTrack = true;
                activePlayer()->setMedia(track->url);
                updateReplayGainVolume();
                mSettingNewTrack = false;

                if (mRestoringTracks) {
                    if (setAsCurrentWasSet) {
                        // Restore position only if we set correct track as current
                        activePlayer()->setPosition(Settings::instance()->playerPosition());
                    }
                    mRestoringTracks = false;
                } else {
                    activePlayer()->play();
                }

                syncActivePlayerState();
                updateMprisMetadata(track);
                schedulePreloadNextTrack();
                scheduleGaplessHandoff();
            }
        });

        QObject::connect(mQueue, &Queue::addingTracksChanged, this, [=]() {
            if (!mQueue->isAddingTracks()) {
                // If we are restoring state but no tracks are actually added to queue (e.g. because they all have been removed)
                // currentTrackChanged() won't be emitted so we need to reset mRestoringTracks here too.
                mRestoringTracks = false;
            }
        });

        QObject::connect(mMpris, &MprisPlayer::playRequested, this, &Player::play);
        QObject::connect(mMpris, &MprisPlayer::pauseRequested, this, &Player::pause);
        QObject::connect(mMpris, &MprisPlayer::nextRequested, mQueue, &Queue::next);
        QObject::connect(mMpris, &MprisPlayer::previousRequested, mQueue, &Queue::previous);
        QObject::connect(mMpris, &MprisPlayer::setPositionRequested, this, [=](const QDBusObjectPath& trackId, qint64 position) {
            if (activePlayer()->state() != QMediaPlayer::StoppedState &&
                    mQueue->currentIndex() != -1 &&
                    trackId.path() == mQueue->tracks()[static_cast<size_t>(mQueue->currentIndex())]->getTrackId()) {
                setPosition(position / 1000);
            }
        });
        QObject::connect(mMpris, &MprisPlayer::seekRequested, this, [=](qint64 offset) {
            if (activePlayer()->state() != QMediaPlayer::StoppedState) {
                setPosition(position() - (offset / 1000));
            }
        });
        QObject::connect(mMpris, &MprisPlayer::loopStatusRequested, this, [=](Mpris::LoopStatus status) {
            if (mMpris->canControl()) {
                mQueue->setRepeatMode(repeatMode(status));
            }
        });
        QObject::connect(mMpris, &MprisPlayer::shuffleRequested, this, [=](bool shuffle) {
            if (mMpris->canControl()) {
                mQueue->setShuffle(shuffle);
            }
        });
    }

    QMediaPlayer* Player::activePlayer() const
    {
        return mPlayers[mActivePlayerIndex];
    }

    QMediaPlayer* Player::standbyPlayer() const
    {
        return mPlayers[1 - mActivePlayerIndex];
    }

    void Player::handleStateChanged(size_t playerIndex, QMediaPlayer::State newState)
    {
        if (mPlayers[playerIndex] == mRetiringPlayer) {
            if (newState == QMediaPlayer::StoppedState || newState == QMediaPlayer::PausedState) {
                QTimer::singleShot(0, this, &Player::retireOldPlayer);
            }
            return;
        }

        if (playerIndex != mActivePlayerIndex) {
            return;
        }

        qInfo() << "stateChanged" << newState;
        if (mSettingNewTrack) {
            return;
        }

        if (newState != mReportedState) {
            const bool wasPlaying = (mReportedState == QMediaPlayer::PlayingState);
            const bool nowPlaying = (newState == QMediaPlayer::PlayingState);
            mReportedState = newState;

            if (nowPlaying != wasPlaying) {
                emit playingChanged();
            }

            switch (newState) {
            case QMediaPlayer::StoppedState:
                mGaplessHandoffTimer.stop();
                mMpris->setPlaybackStatus(Mpris::Stopped);
                break;
            case QMediaPlayer::PlayingState:
                mMpris->setPlaybackStatus(Mpris::Playing);
                if (mStoppedAfterEos) {
                    mStoppedAfterEos = false;
                    mQueue->nextOnEos();
                } else {
                    schedulePreloadNextTrack();
                    scheduleGaplessHandoff();
                }
                break;
            case QMediaPlayer::PausedState:
                mGaplessHandoffTimer.stop();
                mMpris->setPlaybackStatus(Mpris::Paused);
                break;
            }
        }
    }

    void Player::handleMediaStatusChanged(size_t playerIndex, QMediaPlayer::MediaStatus status)
    {
        if (mPlayers[playerIndex] == mRetiringPlayer) {
            if (status == QMediaPlayer::EndOfMedia || status == QMediaPlayer::InvalidMedia) {
                QTimer::singleShot(0, this, &Player::retireOldPlayer);
            }
            return;
        }

        if (playerIndex != mActivePlayerIndex) {
            if (status == QMediaPlayer::LoadedMedia || status == QMediaPlayer::BufferedMedia) {
                scheduleGaplessHandoff();
            } else if (status == QMediaPlayer::InvalidMedia) {
                qWarning() << "Gapless preload: invalid media" << mPreloadedUrl;
                mPreloadedUrl.clear();
                mPreloadedReplayGain.reset();
            }
            return;
        }

        qInfo() << "mediaStatusChanged" << status;
        if (status == QMediaPlayer::LoadedMedia || status == QMediaPlayer::BufferedMedia) {
            updateReplayGainVolume();
            schedulePreloadNextTrack();
            scheduleGaplessHandoff();
        } else if (status == QMediaPlayer::EndOfMedia) {
            mGaplessHandoffTimer.stop();
            handleEndOfMedia();
        } else if (status == QMediaPlayer::InvalidMedia) {
            mGaplessHandoffTimer.stop();
            qWarning("Invalid media");
        }
    }

    void Player::handleEndOfMedia()
    {
        if (mStopAfterEos) {
            mStoppedAfterEos = true;
            return;
        }

        if (Settings::instance()->gaplessPlayback()) {
            const int nextIndex = mQueue->nextTrackIndexForEos();
            if (nextIndex >= 0 && nextIndex < static_cast<int>(mQueue->tracks().size())) {
                const QueueTrack* nextTrack = mQueue->tracks()[static_cast<size_t>(nextIndex)].get();
                if (canUsePreloadedTrack(nextTrack->url)) {
                    switchToPreloadedPlayer(false);
                    mHandlingGaplessTransition = true;
                    mQueue->nextOnEos();
                    mHandlingGaplessTransition = false;
                    schedulePreloadNextTrack();
                    scheduleGaplessHandoff();
                    return;
                }
            }
        }

        mQueue->nextOnEos();
    }

    bool Player::canUsePreloadedTrack(const QUrl& url) const
    {
        if (mRetiringPlayer != nullptr || mPreloadedUrl.isEmpty() || mPreloadedUrl != url) {
            return false;
        }
        const QMediaPlayer::MediaStatus status = standbyPlayer()->mediaStatus();
        return (status != QMediaPlayer::NoMedia && status != QMediaPlayer::InvalidMedia);
    }

    bool Player::isPreloadedTrackReady(const QUrl& url) const
    {
        if (mRetiringPlayer != nullptr || mPreloadedUrl.isEmpty() || mPreloadedUrl != url) {
            return false;
        }
        const QMediaPlayer::MediaStatus status = standbyPlayer()->mediaStatus();
        return (status == QMediaPlayer::LoadedMedia || status == QMediaPlayer::BufferedMedia);
    }

    void Player::switchToPreloadedPlayer(bool retireAsynchronously)
    {
        retireOldPlayer();

        QMediaPlayer* oldPlayer = activePlayer();
        QMediaPlayer* newPlayer = standbyPlayer();

        mSettingNewTrack = true;
        mActivePlayerIndex = 1 - mActivePlayerIndex;
        mCurrentReplayGain = std::move(mPreloadedReplayGain);
        mPreloadedUrl.clear();
        mPreloadedReplayGain.reset();

        updateReplayGainVolume();
        newPlayer->play();
        mSettingNewTrack = false;

        if (retireAsynchronously) {
            mRetiringPlayer = oldPlayer;
            mRetireTimer.start();
        } else {
            oldPlayer->stop();
            oldPlayer->setMedia(QMediaContent());
        }

        syncActivePlayerState();
    }

    void Player::retireOldPlayer()
    {
        mRetireTimer.stop();
        if (!mRetiringPlayer) {
            return;
        }
        QMediaPlayer* retiring = mRetiringPlayer;
        mRetiringPlayer = nullptr;
        retiring->stop();
        retiring->setMedia(QMediaContent());
        schedulePreloadNextTrack();
    }

    void Player::syncActivePlayerState()
    {
        QMediaPlayer* active = activePlayer();
        const QMediaPlayer::State newState = active->state();
        if (newState != mReportedState) {
            const bool wasPlaying = (mReportedState == QMediaPlayer::PlayingState);
            const bool nowPlaying = (newState == QMediaPlayer::PlayingState);
            mReportedState = newState;
            if (nowPlaying != wasPlaying) {
                emit playingChanged();
            }
            switch (newState) {
            case QMediaPlayer::StoppedState:
                mMpris->setPlaybackStatus(Mpris::Stopped);
                break;
            case QMediaPlayer::PlayingState:
                mMpris->setPlaybackStatus(Mpris::Playing);
                break;
            case QMediaPlayer::PausedState:
                mMpris->setPlaybackStatus(Mpris::Paused);
                break;
            }
        }

        const qint64 pos = active->position();
        mMpris->setPosition(pos * 1000);
        emit durationChanged(active->duration());
        emit positionChanged(pos);
        emit seekableChanged(active->isSeekable());
    }

    void Player::schedulePreloadNextTrack()
    {
        if (!Settings::instance()->gaplessPlayback() || mStopAfterEos || mRestoringTracks || mQueue->currentIndex() == -1) {
            clearPreloadedTrack();
            return;
        }
        if (mRetiringPlayer != nullptr) {
            return;
        }
        mPreloadTimer.start();
    }

    void Player::preloadNextTrackIfNeeded()
    {
        if (!Settings::instance()->gaplessPlayback() || mStopAfterEos || mRestoringTracks || mQueue->currentIndex() == -1) {
            clearPreloadedTrack();
            return;
        }

        if (mRetiringPlayer != nullptr) {
            return;
        }

        const int nextIndex = mQueue->nextTrackIndexForEos();
        if (nextIndex < 0 || nextIndex >= static_cast<int>(mQueue->tracks().size())) {
            clearPreloadedTrack();
            return;
        }

        const QueueTrack* nextTrack = mQueue->tracks()[static_cast<size_t>(nextIndex)].get();
        if (mPreloadedUrl == nextTrack->url && standbyPlayer()->mediaStatus() != QMediaPlayer::InvalidMedia) {
            updateStandbyReplayGainVolume();
            scheduleGaplessHandoff();
            return;
        }

        mPreloadedUrl = nextTrack->url;
        if (nextTrack->url.isLocalFile()) {
            const QString filePath(nextTrack->url.path());
            mPreloadedReplayGain = tagutils::getTrackReplayGainInfo(filePath, fileutils::extensionFromSuffix(QFileInfo(filePath).suffix()));
        } else {
            mPreloadedReplayGain.reset();
        }

        QMediaPlayer* standby = standbyPlayer();
        standby->stop();
        updateStandbyReplayGainVolume();
        standby->setMedia(nextTrack->url);
        standby->pause();
        qInfo() << "Gapless: pre-rolled next track" << nextTrack->url;
    }

    void Player::clearPreloadedTrack()
    {
        mPreloadTimer.stop();
        mGaplessHandoffTimer.stop();
        if (mRetiringPlayer == standbyPlayer()) {
            retireOldPlayer();
        }
        if (!mPreloadedUrl.isEmpty() || standbyPlayer()->mediaStatus() != QMediaPlayer::NoMedia) {
            mPreloadedUrl.clear();
            mPreloadedReplayGain.reset();
            standbyPlayer()->stop();
            standbyPlayer()->setMedia(QMediaContent());
        }
    }

    void Player::scheduleGaplessHandoff()
    {
        if (!Settings::instance()->gaplessPlayback()
                || mStopAfterEos
                || mRestoringTracks
                || mRetiringPlayer != nullptr
                || activePlayer()->state() != QMediaPlayer::PlayingState
                || !activePlayer()->isSeekable()) {
            mGaplessHandoffTimer.stop();
            return;
        }

        const qint64 dur = activePlayer()->duration();
        if (dur <= 2000) {
            mGaplessHandoffTimer.stop();
            return;
        }

        const int nextIndex = mQueue->nextTrackIndexForEos();
        if (nextIndex < 0 || nextIndex >= static_cast<int>(mQueue->tracks().size())) {
            mGaplessHandoffTimer.stop();
            return;
        }

        const QueueTrack* nextTrack = mQueue->tracks()[static_cast<size_t>(nextIndex)].get();
        if (!isPreloadedTrackReady(nextTrack->url)) {
            mGaplessHandoffTimer.stop();
            return;
        }

        const qint64 pos = activePlayer()->position();
        if (pos < 0) {
            mGaplessHandoffTimer.stop();
            return;
        }

        const qint64 remainingMs = dur - pos;
        if (remainingMs <= gaplessLookaheadMs) {
            mGaplessHandoffTimer.start(0);
            return;
        }

        int delayMs = 0;
        if (remainingMs > 2000) {
            delayMs = static_cast<int>(std::min<qint64>(remainingMs - 1000, 60000));
        } else {
            delayMs = static_cast<int>(std::max<qint64>(10, (remainingMs - gaplessLookaheadMs) / 2));
        }
        mGaplessHandoffTimer.start(delayMs);
    }

    void Player::onGaplessHandoffTimeout()
    {
        if (!Settings::instance()->gaplessPlayback()
                || mStopAfterEos
                || mRestoringTracks
                || mRetiringPlayer != nullptr
                || activePlayer()->state() != QMediaPlayer::PlayingState
                || !activePlayer()->isSeekable()) {
            return;
        }

        const qint64 dur = activePlayer()->duration();
        const qint64 pos = activePlayer()->position();
        if (dur <= 2000 || pos < 0) {
            return;
        }

        const qint64 remainingMs = dur - pos;
        if (remainingMs > gaplessLookaheadMs) {
            scheduleGaplessHandoff();
            return;
        }

        const int nextIndex = mQueue->nextTrackIndexForEos();
        if (nextIndex < 0 || nextIndex >= static_cast<int>(mQueue->tracks().size())) {
            return;
        }

        const QueueTrack* nextTrack = mQueue->tracks()[static_cast<size_t>(nextIndex)].get();
        if (!isPreloadedTrackReady(nextTrack->url)) {
            return;
        }

        qInfo("Gapless: lookahead handoff at remaining = %lld ms", static_cast<long long>(remainingMs));
        switchToPreloadedPlayer(true);
        mHandlingGaplessTransition = true;
        mQueue->nextOnEos();
        mHandlingGaplessTransition = false;
    }

    void Player::updateMprisMetadata(const QueueTrack* track)
    {
        if (!track) {
            mMpris->setCanPlay(false);
            mMpris->setCanPause(false);
            mMpris->setCanGoNext(false);
            mMpris->setCanGoPrevious(false);
            mMpris->setCanSeek(false);
            mMpris->setMetadata(QVariantMap());
        } else {
            mMpris->setCanPlay(true);
            mMpris->setCanPause(true);
            mMpris->setCanGoNext(true);
            mMpris->setCanGoPrevious(true);
            mMpris->setCanSeek(true);
            mMpris->setMetadata({{Mpris::metadataToString(Mpris::TrackId), track->getTrackId()},
                                 {Mpris::metadataToString(Mpris::Title), track->title},
                                 {Mpris::metadataToString(Mpris::Length), track->duration * 1000000LL},
                                 {Mpris::metadataToString(Mpris::Artist), track->artist},
                                 {Mpris::metadataToString(Mpris::Album), track->album}});
        }
    }

    void Player::updateReplayGainVolume()
    {
        const int targetVolume = computeReplayGainVolume(mCurrentReplayGain, true);
        QMediaPlayer* active = activePlayer();
        if (active->volume() != targetVolume) {
            active->setVolume(targetVolume);
        }
    }

    void Player::updateStandbyReplayGainVolume()
    {
        if (mPreloadedUrl.isEmpty()) {
            return;
        }
        const int targetVolume = computeReplayGainVolume(mPreloadedReplayGain, false);
        QMediaPlayer* standby = standbyPlayer();
        if (standby->volume() != targetVolume) {
            standby->setVolume(targetVolume);
        }
    }
}
