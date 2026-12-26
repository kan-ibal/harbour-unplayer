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
#include <limits>
#include <utility>

#include <QCoreApplication>
#include <QDBusObjectPath>
#include <QDebug>
#include <QFileInfo>
#include <QMediaContent>

#include <MprisPlayer>

#ifdef UNPLAYER_SAILFISHOS
#include <notification.h>
#endif

#include "ffmpegmanager.h"
#include "ffmpegplayer.h"
#include "fileutils.h"
#include "queue.h"
#include "settings.h"

namespace unplayer
{
    namespace
    {
        constexpr qint64 gaplessLookaheadMs = 250;
        constexpr int gaplessRetireTimeoutMs = 400;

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

        double computeReplayGainLinear(const std::optional<tagutils::ReplayGainInfo>& replayGain, bool logDetails)
        {
            const auto settings = Settings::instance();
            if (!settings->replayGainEnabled()) {
                return 1.0;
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

            if (logDetails) {
                qInfo("ReplayGain: gain = %s dB, peak = %s, total = %.2f dB, linear = %.4f",
                      gainDb ? QByteArray::number(*gainDb, 'f', 2).constData() : "none",
                      peak ? QByteArray::number(*peak, 'f', 6).constData() : "none",
                      totalGainDb,
                      linearGain);
            }
            return std::clamp(linearGain, 0.0, 2.0);
        }

        int computeReplayGainVolume(const std::optional<tagutils::ReplayGainInfo>& replayGain, bool logDetails)
        {
            const double linearGain = computeReplayGainLinear(replayGain, logDetails);
            return std::clamp(static_cast<int>(std::lround(linearGain * 100.0)), 0, 100);
        }

        std::optional<tagutils::ReplayGainInfo> loadReplayGainInfo(const QUrl& url)
        {
            if (url.isLocalFile()) {
                const QString filePath(url.path());
                return tagutils::getTrackReplayGainInfo(filePath, fileutils::extensionFromSuffix(QFileInfo(filePath).suffix()));
            }
            return std::nullopt;
        }

        qint64 trackDurationMs(const QueueTrack* track)
        {
            return (track && track->duration > 0) ? (static_cast<qint64>(track->duration) * 1000LL) : 0;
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

        void showFFmpegErrorNotification(const QString& errorString)
        {
            Notification notification;
            notification.setIsTransient(true);
            notification.setPreviewSummary(qApp->translate("unplayer", "Error playing file"));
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
        return usingFFmpeg()
                ? (mFFmpegPlayer->state() == QMediaPlayer::PlayingState)
                : (activePlayer()->state() == QMediaPlayer::PlayingState);
    }

    qint64 Player::duration() const
    {
        return usingFFmpeg() ? mFFmpegPlayer->duration() : activePlayer()->duration();
    }

    qint64 Player::position() const
    {
        return usingFFmpeg() ? mFFmpegPlayer->position() : activePlayer()->position();
    }

    void Player::setPosition(qint64 position)
    {
        if (usingFFmpeg()) {
            mFFmpegPlayer->setPosition(position);
            return;
        }
        mGaplessHandoffTimer.stop();
        activePlayer()->setPosition(position);
        scheduleGaplessHandoff();
    }

    bool Player::isSeekable() const
    {
        return usingFFmpeg() ? mFFmpegPlayer->isSeekable() : activePlayer()->isSeekable();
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
        if (usingFFmpeg()) {
            mFFmpegPlayer->play();
        } else {
            activePlayer()->play();
        }
    }

    void Player::pause()
    {
        if (usingFFmpeg()) {
            mFFmpegPlayer->pause();
            return;
        }
        mGaplessHandoffTimer.stop();
        activePlayer()->pause();
    }

    void Player::stop()
    {
        mGaplessHandoffTimer.stop();
        retireOldPlayer();
        clearPreloadedTrack();
        if (usingFFmpeg()) {
            mFFmpegPlayer->stop();
        } else {
            activePlayer()->stop();
        }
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
          mFFmpegPlayer(new FFmpegPlayer(this)),
          mQueue(new Queue(this)),
          mMpris(new MprisPlayer(this)),
          mUseFFmpeg(Settings::instance()->audioBackend() == AudioBackend::FFmpeg),
          mSettingNewTrack(false),
          mHandlingGaplessTransition(false),
          mRestoringTracks(false),
          mStopAfterEos(false),
          mStoppedAfterEos(false),
          mReportedState(QMediaPlayer::StoppedState)
    {
        fileutils::setFFmpegSupport(mUseFFmpeg, FFmpegManager::instance()->executablePath());
        mPreloadTimer.setSingleShot(true);
        mPreloadTimer.setInterval(100);
        QObject::connect(&mPreloadTimer, &QTimer::timeout, this, &Player::preloadNextTrackIfNeeded);

        mGaplessHandoffTimer.setSingleShot(true);
        mGaplessHandoffTimer.setTimerType(Qt::PreciseTimer);
        QObject::connect(&mGaplessHandoffTimer, &QTimer::timeout, this, &Player::onGaplessHandoffTimeout);

        mRetireTimer.setSingleShot(true);
        mRetireTimer.setInterval(gaplessRetireTimeoutMs);
        QObject::connect(&mRetireTimer, &QTimer::timeout, this, &Player::retireOldPlayer);

        mMpris->setServiceName(QLatin1String("unplayer"));
        mMpris->setIdentity(QLatin1String("Unplayer"));
        mMpris->setDesktopEntry(QLatin1String("harbour-unplayer"));
        mMpris->setCanControl(true);
        mMpris->setPlaybackStatus(Mpris::Stopped);
        updateMprisMetadata(nullptr);

        mMpris->setLoopStatus(loopStatus(mQueue->repeatMode()));
        QObject::connect(mQueue, &Queue::repeatModeChanged, this, [=]() {
            mMpris->setLoopStatus(loopStatus(mQueue->repeatMode()));
        });

        mMpris->setShuffle(mQueue->isShuffle());
        QObject::connect(mQueue, &Queue::shuffleChanged, this, [=]() {
            mMpris->setShuffle(mQueue->isShuffle());
        });

        QObject::connect(mQueue, &Queue::mediaArtChanged, this, [this]() {
            const int index = mQueue->currentIndex();
            if (index >= 0 && index < static_cast<int>(mQueue->tracks().size())) {
                updateMprisMetadata(mQueue->tracks()[static_cast<size_t>(index)].get());
            }
        });

        for (size_t i = 0; i < mPlayers.size(); ++i) {
            QMediaPlayer* player = mPlayers[i];
            player->setNotifyInterval(50);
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
                    mMpris->setCanSeek(mQueue->currentIndex() != -1 && seek);
                    emit seekableChanged(seek);
                    scheduleGaplessHandoff();
                }
            });
        }

        QObject::connect(mFFmpegPlayer, &FFmpegPlayer::stateChanged, this, &Player::handleFFmpegStateChanged);
        QObject::connect(mFFmpegPlayer, &FFmpegPlayer::positionChanged, this, [this](qint64 pos) {
            if (usingFFmpeg() && !mSettingNewTrack) {
                mMpris->setPosition(pos * 1000);
                emit positionChanged(pos);
            }
        });
        QObject::connect(mFFmpegPlayer, &FFmpegPlayer::durationChanged, this, [this](qint64 dur) {
            if (usingFFmpeg() && !mSettingNewTrack) {
                emit durationChanged(dur);
            }
        });
        QObject::connect(mFFmpegPlayer, &FFmpegPlayer::seekableChanged, this, [this](bool seek) {
            if (usingFFmpeg() && !mSettingNewTrack) {
                mMpris->setCanSeek(mQueue->currentIndex() != -1 && seek);
                emit seekableChanged(seek);
            }
        });
        QObject::connect(mFFmpegPlayer, &FFmpegPlayer::endOfMedia, this, [this]() {
            if (usingFFmpeg()) {
                handleEndOfMedia();
            }
        });
        QObject::connect(mFFmpegPlayer, &FFmpegPlayer::gaplessTransitioned, this, [this](const QUrl&) {
            if (!usingFFmpeg()) {
                return;
            }
            mCurrentReplayGain = std::move(mPreloadedReplayGain);
            mPreloadedUrl.clear();
            mPreloadedReplayGain.reset();
            mHandlingGaplessTransition = true;
            mQueue->nextOnEos();
            mHandlingGaplessTransition = false;
            schedulePreloadNextTrack();
        });
        QObject::connect(mFFmpegPlayer, &FFmpegPlayer::error, this, &Player::handleFFmpegError);

        const auto settings = Settings::instance();
        QObject::connect(settings, &Settings::audioBackendChanged, this, [this](AudioBackend::Backend) {
            switchBackend();
        });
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
                if (usingFFmpeg()) {
                    mFFmpegPlayer->stop();
                    mFFmpegPlayer->setMedia(QUrl(), 0, 1.0);
                } else {
                    activePlayer()->stop();
                    activePlayer()->setMedia(QMediaContent());
                    updateReplayGainVolume();
                }
                mSettingNewTrack = false;

                syncActivePlayerState();
                updateMprisMetadata(nullptr);
            } else {
                const QueueTrack* track = mQueue->tracks()[static_cast<size_t>(mQueue->currentIndex())].get();
                qInfo() << "track =" << track->url;

                if (usingFFmpeg()) {
                    if (!mRestoringTracks && Settings::instance()->gaplessPlayback() && mFFmpegPlayer->hasPreloaded(track->url)) {
                        mCurrentReplayGain = std::move(mPreloadedReplayGain);
                        mPreloadedUrl.clear();
                        mPreloadedReplayGain.reset();
                        mSettingNewTrack = true;
                        mFFmpegPlayer->switchToPreloaded();
                        mSettingNewTrack = false;
                        syncActivePlayerState();
                        updateMprisMetadata(track);
                        schedulePreloadNextTrack();
                        return;
                    }

                    clearPreloadedTrack();
                    mCurrentReplayGain = loadReplayGainInfo(track->url);
                    const double linearGain = computeReplayGainLinear(mCurrentReplayGain, true);

                    mSettingNewTrack = true;
                    mFFmpegPlayer->setMedia(track->url, trackDurationMs(track), linearGain);
                    mSettingNewTrack = false;

                    if (mRestoringTracks) {
                        if (setAsCurrentWasSet) {
                            mFFmpegPlayer->setPosition(Settings::instance()->playerPosition());
                        }
                        mRestoringTracks = false;
                    } else {
                        mFFmpegPlayer->play();
                    }

                    syncActivePlayerState();
                    updateMprisMetadata(track);
                    schedulePreloadNextTrack();
                    return;
                }

                if (!mRestoringTracks && Settings::instance()->gaplessPlayback() && canUsePreloadedTrack(track->url)) {
                    switchToPreloadedPlayer(false);
                    updateMprisMetadata(track);
                    schedulePreloadNextTrack();
                    scheduleGaplessHandoff();
                    return;
                }

                retireOldPlayer();
                clearPreloadedTrack();

                mCurrentReplayGain = loadReplayGainInfo(track->url);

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
        QObject::connect(mMpris, &MprisPlayer::playPauseRequested, this, [this]() {
            if (isPlaying()) {
                pause();
            } else {
                play();
            }
        });
        QObject::connect(mMpris, &MprisPlayer::stopRequested, this, &Player::stop);
        QObject::connect(mMpris, &MprisPlayer::nextRequested, this, [this]() {
            if (mQueue->currentIndex() >= 0 && !mQueue->tracks().empty()) {
                mQueue->next();
            }
        });
        QObject::connect(mMpris, &MprisPlayer::previousRequested, this, [this]() {
            if (mQueue->currentIndex() >= 0 && !mQueue->tracks().empty()) {
                mQueue->previous();
            }
        });
        QObject::connect(mMpris, &MprisPlayer::setPositionRequested, this, [=](const QDBusObjectPath& trackId, qint64 positionUs) {
            const QMediaPlayer::State curState = usingFFmpeg() ? mFFmpegPlayer->state() : activePlayer()->state();
            const int index = mQueue->currentIndex();
            if (curState == QMediaPlayer::StoppedState
                    || index < 0
                    || index >= static_cast<int>(mQueue->tracks().size())
                    || positionUs < 0) {
                return;
            }
            if (trackId.path() != mQueue->tracks()[static_cast<size_t>(index)]->getTrackId()) {
                return;
            }
            const qint64 targetMs = positionUs / 1000;
            const qint64 durMs = duration();
            if (durMs > 0 && targetMs > durMs) {
                return;
            }
            setPosition(targetMs);
            mMpris->setPosition(targetMs * 1000);
        });
        QObject::connect(mMpris, &MprisPlayer::seekRequested, this, [=](qint64 offsetUs) {
            const QMediaPlayer::State curState = usingFFmpeg() ? mFFmpegPlayer->state() : activePlayer()->state();
            if (curState != QMediaPlayer::StoppedState) {
                const qint64 durMs = duration();
                const qint64 maxMs = (durMs > 0) ? durMs : std::numeric_limits<qint64>::max();
                const qint64 targetMs = std::clamp<qint64>(position() + (offsetUs / 1000), 0, maxMs);
                setPosition(targetMs);
                mMpris->setPosition(targetMs * 1000);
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

    bool Player::usingFFmpeg() const
    {
        return mUseFFmpeg;
    }

    void Player::handleFFmpegStateChanged(QMediaPlayer::State newState)
    {
        if (!usingFFmpeg() || mSettingNewTrack) {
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
                mMpris->setPlaybackStatus(Mpris::Stopped);
                break;
            case QMediaPlayer::PlayingState:
                mMpris->setPlaybackStatus(Mpris::Playing);
                if (mStoppedAfterEos) {
                    mStoppedAfterEos = false;
                    mQueue->nextOnEos();
                } else {
                    schedulePreloadNextTrack();
                }
                break;
            case QMediaPlayer::PausedState:
                mMpris->setPlaybackStatus(Mpris::Paused);
                break;
            }
        }
    }

    void Player::handleFFmpegError(const QString& message)
    {
        if (!usingFFmpeg()) {
            return;
        }
        qWarning() << "FFmpeg error:" << message;
#ifdef UNPLAYER_SAILFISHOS
        showFFmpegErrorNotification(message);
#endif
    }

    void Player::switchBackend()
    {
        const bool newUseFFmpeg = (Settings::instance()->audioBackend() == AudioBackend::FFmpeg);
        if (newUseFFmpeg == mUseFFmpeg) {
            return;
        }

        const bool wasPlaying = isPlaying();
        const qint64 savedPosition = position();

        mGaplessHandoffTimer.stop();
        retireOldPlayer();
        clearPreloadedTrack();

        mSettingNewTrack = true;
        if (mUseFFmpeg) {
            mFFmpegPlayer->stop();
            mFFmpegPlayer->setMedia(QUrl(), 0, 1.0);
        } else {
            activePlayer()->stop();
            activePlayer()->setMedia(QMediaContent());
        }
        mUseFFmpeg = newUseFFmpeg;
        fileutils::setFFmpegSupport(mUseFFmpeg, FFmpegManager::instance()->executablePath());
        mSettingNewTrack = false;

        if (mQueue->currentIndex() != -1) {
            const QueueTrack* track = mQueue->tracks()[static_cast<size_t>(mQueue->currentIndex())].get();
            mCurrentReplayGain = loadReplayGainInfo(track->url);
            if (mUseFFmpeg) {
                const double linearGain = computeReplayGainLinear(mCurrentReplayGain, true);
                mSettingNewTrack = true;
                mFFmpegPlayer->setMedia(track->url, trackDurationMs(track), linearGain);
                mSettingNewTrack = false;
                if (savedPosition > 0) {
                    mFFmpegPlayer->setPosition(savedPosition);
                }
                if (wasPlaying) {
                    mFFmpegPlayer->play();
                }
            } else {
                mSettingNewTrack = true;
                activePlayer()->setMedia(track->url);
                updateReplayGainVolume();
                mSettingNewTrack = false;
                if (savedPosition > 0) {
                    activePlayer()->setPosition(savedPosition);
                }
                if (wasPlaying) {
                    activePlayer()->play();
                }
            }
            syncActivePlayerState();
            updateMprisMetadata(track);
            schedulePreloadNextTrack();
            scheduleGaplessHandoff();
        } else {
            syncActivePlayerState();
            updateMprisMetadata(nullptr);
        }
    }

    void Player::handleStateChanged(size_t playerIndex, QMediaPlayer::State newState)
    {
        if (usingFFmpeg()) {
            return;
        }
        if (mPlayers[playerIndex] == mRetiringPlayer) {
            if (newState == QMediaPlayer::StoppedState) {
                QTimer::singleShot(0, this, &Player::retireOldPlayer);
            }
            return;
        }

        if (playerIndex != mActivePlayerIndex) {
            if (newState == QMediaPlayer::PausedState) {
                scheduleGaplessHandoff();
            }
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
        if (usingFFmpeg()) {
            return;
        }
        if (mPlayers[playerIndex] == mRetiringPlayer) {
            if (status == QMediaPlayer::EndOfMedia || status == QMediaPlayer::InvalidMedia) {
                QTimer::singleShot(0, this, &Player::retireOldPlayer);
            }
            return;
        }

        if (playerIndex != mActivePlayerIndex) {
            if (status == QMediaPlayer::LoadedMedia || status == QMediaPlayer::BufferedMedia) {
                if (!mPreloadedUrl.isEmpty() && mPlayers[playerIndex]->state() == QMediaPlayer::StoppedState) {
                    mPlayers[playerIndex]->pause();
                }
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
        const QMediaPlayer* standby = standbyPlayer();
        if (standby->state() != QMediaPlayer::PausedState) {
            return false;
        }
        const QMediaPlayer::MediaStatus status = standby->mediaStatus();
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

        syncActivePlayerState(retireAsynchronously);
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

    void Player::syncActivePlayerState(bool preservePlayingState)
    {
        const QMediaPlayer::State newState = usingFFmpeg() ? mFFmpegPlayer->state() : activePlayer()->state();
        const bool keepPlaying = preservePlayingState && mReportedState == QMediaPlayer::PlayingState && newState == QMediaPlayer::PausedState;
        if (!keepPlaying && newState != mReportedState) {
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

        const qint64 pos = position();
        const bool seek = isSeekable();
        mMpris->setPosition(pos * 1000);
        mMpris->setCanSeek(mQueue->currentIndex() != -1 && seek);
        emit durationChanged(duration());
        emit positionChanged(pos);
        emit seekableChanged(seek);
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
        if (usingFFmpeg()) {
            if (mPreloadedUrl != nextTrack->url) {
                mPreloadedUrl = nextTrack->url;
                mPreloadedReplayGain = loadReplayGainInfo(nextTrack->url);
            }
            mFFmpegPlayer->preloadNext(nextTrack->url, trackDurationMs(nextTrack), computeReplayGainLinear(mPreloadedReplayGain, false));
            return;
        }

        if (mPreloadedUrl == nextTrack->url && standbyPlayer()->mediaStatus() != QMediaPlayer::InvalidMedia) {
            updateStandbyReplayGainVolume();
            scheduleGaplessHandoff();
            return;
        }

        QMediaPlayer* standby = standbyPlayer();
        standby->stop();

        mPreloadedUrl = nextTrack->url;
        mPreloadedReplayGain = loadReplayGainInfo(nextTrack->url);

        updateStandbyReplayGainVolume();
        standby->setMedia(nextTrack->url);
        standby->pause();
        qInfo() << "Gapless: pre-rolled next track" << nextTrack->url;
    }

    void Player::clearPreloadedTrack()
    {
        mPreloadTimer.stop();
        mGaplessHandoffTimer.stop();
        if (mFFmpegPlayer) {
            mFFmpegPlayer->clearPreload();
        }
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
        if (usingFFmpeg()
                || !Settings::instance()->gaplessPlayback()
                || mStopAfterEos
                || mRestoringTracks
                || mRetiringPlayer != nullptr
                || activePlayer()->state() != QMediaPlayer::PlayingState
                || !activePlayer()->isSeekable()) {
            mGaplessHandoffTimer.stop();
            return;
        }

        const qint64 dur = activePlayer()->duration();
        if (dur <= 1000) {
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

        constexpr qint64 coarseThresholdMs = gaplessLookaheadMs + 1000;
        int delayMs = 0;
        if (remainingMs > coarseThresholdMs) {
            delayMs = static_cast<int>(std::min<qint64>(remainingMs - coarseThresholdMs, 60000));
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
        if (dur <= 1000 || pos < 0) {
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
            mMpris->setCanSeek(isSeekable());

            QVariantMap metadata;
            metadata.insert(Mpris::metadataToString(Mpris::TrackId),
                            QVariant::fromValue(QDBusObjectPath(track->getTrackId())));
            if (!track->title.isEmpty()) {
                metadata.insert(Mpris::metadataToString(Mpris::Title), track->title);
            }
            if (track->duration > 0) {
                metadata.insert(Mpris::metadataToString(Mpris::Length),
                                static_cast<qint64>(track->duration) * 1000000LL);
            }
            if (!track->artist.isEmpty()) {
                metadata.insert(Mpris::metadataToString(Mpris::Artist), QStringList{track->artist});
            }
            if (!track->album.isEmpty()) {
                metadata.insert(Mpris::metadataToString(Mpris::Album), track->album);
            }
            const QString mediaArt(mQueue->currentMediaArt());
            if (!mediaArt.isEmpty() && !mediaArt.startsWith(QLatin1String("image://"))) {
                const QUrl artUrl(mediaArt.startsWith(QLatin1String("file://"))
                                  ? QUrl(mediaArt)
                                  : QUrl::fromLocalFile(mediaArt));
                if (artUrl.isValid()) {
                    metadata.insert(QStringLiteral("mpris:artUrl"), artUrl.toString());
                }
            }
            mMpris->setMetadata(metadata);
        }
    }

    void Player::updateReplayGainVolume()
    {
        if (usingFFmpeg()) {
            mFFmpegPlayer->setLinearGain(computeReplayGainLinear(mCurrentReplayGain, true));
            return;
        }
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
        if (usingFFmpeg()) {
            mFFmpegPlayer->setPreloadLinearGain(computeReplayGainLinear(mPreloadedReplayGain, false));
            return;
        }
        const int targetVolume = computeReplayGainVolume(mPreloadedReplayGain, false);
        QMediaPlayer* standby = standbyPlayer();
        if (standby->volume() != targetVolume) {
            standby->setVolume(targetVolume);
        }
    }
}
