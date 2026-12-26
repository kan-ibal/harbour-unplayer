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

#ifndef UNPLAYER_FFMPEGPLAYER_H
#define UNPLAYER_FFMPEGPLAYER_H

#include <QAudio>
#include <QAudioFormat>
#include <QByteArray>
#include <QMediaPlayer>
#include <QObject>
#include <QTimer>
#include <QUrl>

class QAudioOutput;
class QIODevice;
class QProcess;

namespace unplayer
{
    class FFmpegPlayer final : public QObject
    {
        Q_OBJECT
    public:
        explicit FFmpegPlayer(QObject* parent = nullptr);
        ~FFmpegPlayer() override;

        QMediaPlayer::State state() const;
        qint64 duration() const;
        qint64 position() const;
        bool isSeekable() const;

        void setMedia(const QUrl& url, qint64 durationMs, double linearGain);
        void setLinearGain(double linearGain);

        void play();
        void pause();
        void stop();
        void setPosition(qint64 positionMs);

        void preloadNext(const QUrl& url, qint64 durationMs, double linearGain);
        void setPreloadLinearGain(double linearGain);
        void clearPreload();
        bool hasPreloaded(const QUrl& url) const;
        bool switchToPreloaded();

    private:
        QProcess* createDecoderProcess(const QUrl& url, qint64 startPosMs);
        void ensureAudioOutput();
        void startActiveDecoder(qint64 startPosMs);
        void startPreloadDecoderIfReady();
        void setPreloadPaused(bool paused);
        void killProcess(QProcess*& proc, bool& finishedFlag);
        void pumpAudio();
        void readFromActiveProcess();
        void applyGainInPlace(QByteArray& pcm, double linearGain) const;
        void emitPositionIfChanged(bool force = false);
        void setState(QMediaPlayer::State newState);
        QString inputArgument(const QUrl& url) const;
        void transitionToPreloaded();

        QAudioFormat mFormat;
        QAudioOutput* mAudioOutput;
        QIODevice* mOutputDevice;
        qint64 mBytesPerFrame;
        qint64 mBytesPerSecond;

        QProcess* mActiveProcess;
        QProcess* mPreloadProcess;
        bool mActiveProcessFinished;
        bool mPreloadProcessFinished;
        bool mSuppressActiveError;
        QByteArray mActiveErrorBuffer;
        QByteArray mActiveBuffer;
        QByteArray mGainRemainder;

        QUrl mCurrentUrl;
        qint64 mCurrentDurationMs;
        double mCurrentLinearGain;
        bool mCurrentSeekable;

        QUrl mPreloadedUrl;
        qint64 mPreloadedDurationMs;
        double mPreloadedLinearGain;
        bool mPreloadStarted;
        bool mPreloadPaused;

        QMediaPlayer::State mState;
        qint64 mTrackBasePosMs;
        qint64 mTrackBytesWritten;
        qint64 mLastReportedPosMs;

        QTimer mPumpTimer;

    signals:
        void stateChanged(QMediaPlayer::State newState);
        void durationChanged(qint64 duration);
        void positionChanged(qint64 position);
        void seekableChanged(bool seekable);
        void endOfMedia();
        void gaplessTransitioned(const QUrl& url);
        void error(const QString& message);
    };
}

#endif // UNPLAYER_FFMPEGPLAYER_H
