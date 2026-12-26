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

#include "ffmpegplayer.h"

#include <algorithm>
#include <cmath>
#include <csignal>
#include <cstdint>
#ifdef Q_OS_UNIX
#include <sys/types.h>
#endif

#include <QAudioDeviceInfo>
#include <QAudioOutput>
#include <QCoreApplication>
#include <QDebug>
#include <QIODevice>
#include <QProcess>
#include <QStringList>
#include <QtEndian>

#include "ffmpegmanager.h"

namespace unplayer
{
    namespace
    {
        constexpr int pumpIntervalMs = 15;
        constexpr qint64 preloadBufferBytes = 256 * 1024;
        constexpr qint64 preloadWindowMs = 15000;
        constexpr int maxActiveBufferMultiplier = 1; // ~1 second of decoded PCM in memory
    }

    FFmpegPlayer::FFmpegPlayer(QObject* parent)
        : QObject(parent),
          mAudioOutput(nullptr),
          mOutputDevice(nullptr),
          mBytesPerFrame(4),
          mBytesPerSecond(44100 * 4),
          mActiveProcess(nullptr),
          mPreloadProcess(nullptr),
          mActiveProcessFinished(false),
          mPreloadProcessFinished(false),
          mSuppressActiveError(false),
          mCurrentDurationMs(0),
          mCurrentLinearGain(1.0),
          mCurrentSeekable(false),
          mPreloadedDurationMs(0),
          mPreloadedLinearGain(1.0),
          mPreloadStarted(false),
          mPreloadPaused(false),
          mState(QMediaPlayer::StoppedState),
          mTrackBasePosMs(0),
          mTrackBytesWritten(0),
          mLastReportedPosMs(-1)
    {
        mFormat.setSampleRate(44100);
        mFormat.setChannelCount(2);
        mFormat.setSampleSize(16);
        mFormat.setCodec(QStringLiteral("audio/pcm"));
        mFormat.setByteOrder(QAudioFormat::LittleEndian);
        mFormat.setSampleType(QAudioFormat::SignedInt);

        const QAudioDeviceInfo deviceInfo(QAudioDeviceInfo::defaultOutputDevice());
        if (!deviceInfo.isFormatSupported(mFormat)) {
            mFormat = deviceInfo.nearestFormat(mFormat);
            if (mFormat.sampleSize() != 16 || mFormat.sampleType() != QAudioFormat::SignedInt) {
                mFormat.setSampleSize(16);
                mFormat.setSampleType(QAudioFormat::SignedInt);
            }
            if (mFormat.channelCount() < 1) {
                mFormat.setChannelCount(2);
            }
            if (mFormat.sampleRate() <= 0) {
                mFormat.setSampleRate(44100);
            }
        }

        mBytesPerFrame = static_cast<qint64>(mFormat.channelCount() * (mFormat.sampleSize() / 8));
        if (mBytesPerFrame <= 0) {
            mBytesPerFrame = 4;
        }
        mBytesPerSecond = static_cast<qint64>(mFormat.sampleRate()) * mBytesPerFrame;

        mPumpTimer.setTimerType(Qt::PreciseTimer);
        mPumpTimer.setInterval(pumpIntervalMs);
        QObject::connect(&mPumpTimer, &QTimer::timeout, this, &FFmpegPlayer::pumpAudio);
    }

    FFmpegPlayer::~FFmpegPlayer()
    {
        stop();
    }

    QMediaPlayer::State FFmpegPlayer::state() const
    {
        return mState;
    }

    qint64 FFmpegPlayer::duration() const
    {
        return mCurrentDurationMs;
    }

    qint64 FFmpegPlayer::position() const
    {
        if (mCurrentUrl.isEmpty() || mBytesPerSecond <= 0) {
            return 0;
        }
        qint64 playedBytes = mTrackBytesWritten;
        if (mAudioOutput && (mState == QMediaPlayer::PlayingState || mState == QMediaPlayer::PausedState)) {
            const qint64 buffered = std::max<qint64>(0, static_cast<qint64>(mAudioOutput->bufferSize()) - static_cast<qint64>(mAudioOutput->bytesFree()));
            playedBytes = std::max<qint64>(0, playedBytes - buffered);
        }
        const qint64 pos = mTrackBasePosMs + (playedBytes * 1000LL) / mBytesPerSecond;
        if (mCurrentDurationMs > 0) {
            return std::min(pos, mCurrentDurationMs);
        }
        return std::max<qint64>(0, pos);
    }

    bool FFmpegPlayer::isSeekable() const
    {
        return mCurrentSeekable;
    }

    void FFmpegPlayer::setMedia(const QUrl& url, qint64 durationMs, double linearGain)
    {
        mPumpTimer.stop();
        killProcess(mActiveProcess, mActiveProcessFinished);
        mActiveBuffer.clear();
        mGainRemainder.clear();
        mActiveErrorBuffer.clear();

        if (mAudioOutput) {
            mAudioOutput->stop();
            mOutputDevice = nullptr;
        }

        mCurrentUrl = url;
        mCurrentDurationMs = std::max<qint64>(0, durationMs);
        mCurrentLinearGain = linearGain;
        mCurrentSeekable = (!url.isEmpty() && url.isLocalFile() && mCurrentDurationMs > 0);
        mTrackBasePosMs = 0;
        mTrackBytesWritten = 0;
        mLastReportedPosMs = -1;

        setState(QMediaPlayer::StoppedState);
        emit durationChanged(mCurrentDurationMs);
        emit seekableChanged(mCurrentSeekable);
        emitPositionIfChanged(true);
    }

    void FFmpegPlayer::setLinearGain(double linearGain)
    {
        mCurrentLinearGain = linearGain;
    }

    void FFmpegPlayer::play()
    {
        if (mCurrentUrl.isEmpty()) {
            return;
        }

        if (mState == QMediaPlayer::PlayingState) {
            return;
        }

        if (!FFmpegManager::instance()->isInstalled()) {
            emit error(qApp->translate("unplayer", "FFmpeg is not installed. Download it in Settings."));
            return;
        }

        ensureAudioOutput();
        if (!mAudioOutput) {
            emit error(qApp->translate("unplayer", "Failed to initialize audio output"));
            return;
        }

        if (mState == QMediaPlayer::PausedState && mOutputDevice && (mActiveProcess || !mActiveBuffer.isEmpty())) {
            mAudioOutput->resume();
            setState(QMediaPlayer::PlayingState);
            mPumpTimer.start();
            startPreloadDecoderIfReady();
            return;
        }

        mOutputDevice = mAudioOutput->start();
        if (!mOutputDevice) {
            emit error(qApp->translate("unplayer", "Failed to start audio output"));
            return;
        }

        startActiveDecoder(mTrackBasePosMs);
        setState(QMediaPlayer::PlayingState);
        mPumpTimer.start();
        startPreloadDecoderIfReady();
    }

    void FFmpegPlayer::pause()
    {
        if (mState != QMediaPlayer::PlayingState) {
            return;
        }
        mPumpTimer.stop();
        if (mAudioOutput) {
            mAudioOutput->suspend();
        }
        setState(QMediaPlayer::PausedState);
        emitPositionIfChanged(true);
    }

    void FFmpegPlayer::stop()
    {
        mPumpTimer.stop();
        killProcess(mActiveProcess, mActiveProcessFinished);
        clearPreload();
        mActiveBuffer.clear();
        mGainRemainder.clear();
        mActiveErrorBuffer.clear();

        if (mAudioOutput) {
            mAudioOutput->stop();
            mOutputDevice = nullptr;
        }

        mTrackBasePosMs = 0;
        mTrackBytesWritten = 0;
        setState(QMediaPlayer::StoppedState);
        emitPositionIfChanged(true);
    }

    void FFmpegPlayer::setPosition(qint64 positionMs)
    {
        if (!mCurrentSeekable || mCurrentUrl.isEmpty()) {
            return;
        }

        const qint64 clamped = (mCurrentDurationMs > 0)
                ? std::clamp<qint64>(positionMs, 0, mCurrentDurationMs)
                : std::max<qint64>(0, positionMs);

        mTrackBasePosMs = clamped;
        mTrackBytesWritten = 0;
        mActiveBuffer.clear();
        mGainRemainder.clear();
        mActiveErrorBuffer.clear();

        if (mState == QMediaPlayer::PlayingState) {
            if (mAudioOutput) {
                mAudioOutput->reset();
                mOutputDevice = mAudioOutput->start();
            }
            startActiveDecoder(clamped);
            startPreloadDecoderIfReady();
        } else if (mState == QMediaPlayer::PausedState) {
            if (mAudioOutput) {
                mAudioOutput->stop();
                mOutputDevice = nullptr;
            }
            killProcess(mActiveProcess, mActiveProcessFinished);
            setState(QMediaPlayer::StoppedState);
        }

        emitPositionIfChanged(true);
    }

    void FFmpegPlayer::preloadNext(const QUrl& url, qint64 durationMs, double linearGain)
    {
        if (url.isEmpty()) {
            clearPreload();
            return;
        }

        if (mPreloadedUrl == url) {
            mPreloadedDurationMs = std::max<qint64>(0, durationMs);
            mPreloadedLinearGain = linearGain;
            startPreloadDecoderIfReady();
            return;
        }

        clearPreload();
        mPreloadedUrl = url;
        mPreloadedDurationMs = std::max<qint64>(0, durationMs);
        mPreloadedLinearGain = linearGain;
        mPreloadStarted = false;
        startPreloadDecoderIfReady();
    }

    void FFmpegPlayer::setPreloadLinearGain(double linearGain)
    {
        mPreloadedLinearGain = linearGain;
    }

    void FFmpegPlayer::clearPreload()
    {
        killProcess(mPreloadProcess, mPreloadProcessFinished);
        mPreloadedUrl.clear();
        mPreloadedDurationMs = 0;
        mPreloadedLinearGain = 1.0;
        mPreloadStarted = false;
        mPreloadPaused = false;
    }

    bool FFmpegPlayer::hasPreloaded(const QUrl& url) const
    {
        return (!mPreloadedUrl.isEmpty() && mPreloadedUrl == url);
    }

    bool FFmpegPlayer::switchToPreloaded()
    {
        if (mPreloadedUrl.isEmpty()) {
            return false;
        }

        if (!FFmpegManager::instance()->isInstalled()) {
            emit error(qApp->translate("unplayer", "FFmpeg is not installed. Download it in Settings."));
            return false;
        }

        killProcess(mActiveProcess, mActiveProcessFinished);
        mActiveBuffer.clear();
        mGainRemainder.clear();
        mActiveErrorBuffer.clear();

        ensureAudioOutput();
        if (mAudioOutput) {
            mAudioOutput->reset();
            mOutputDevice = mAudioOutput->start();
        }

        transitionToPreloaded();
        if (!mActiveProcess) {
            startActiveDecoder(0);
        }
        setState(QMediaPlayer::PlayingState);
        mPumpTimer.start();
        return true;
    }

    void FFmpegPlayer::ensureAudioOutput()
    {
        if (mAudioOutput) {
            return;
        }
        mAudioOutput = new QAudioOutput(mFormat, this);
        mAudioOutput->setBufferSize(static_cast<int>(std::clamp<qint64>(mBytesPerSecond / 4, 16384, 131072)));
        mAudioOutput->setVolume(1.0);
        QObject::connect(mAudioOutput, &QAudioOutput::stateChanged, this, [this](QAudio::State audioState) {
            if (audioState == QAudio::StoppedState && mAudioOutput && mAudioOutput->error() != QAudio::NoError) {
                qWarning() << "FFmpegPlayer QAudioOutput error:" << mAudioOutput->error();
            }
        });
    }

    QString FFmpegPlayer::inputArgument(const QUrl& url) const
    {
        if (url.isLocalFile()) {
            return url.toLocalFile();
        }
        return url.toString();
    }

    QProcess* FFmpegPlayer::createDecoderProcess(const QUrl& url, qint64 startPosMs)
    {
        const QString ffmpegPath(FFmpegManager::instance()->executablePath());
        if (ffmpegPath.isEmpty()) {
            return nullptr;
        }

        auto* proc = new QProcess(this);
        proc->setProcessChannelMode(QProcess::SeparateChannels);

        QStringList args;
        args << QStringLiteral("-nostdin")
             << QStringLiteral("-v") << QStringLiteral("error")
             << QStringLiteral("-hide_banner");

        if (startPosMs > 0) {
            args << QStringLiteral("-ss") << QString::number(static_cast<double>(startPosMs) / 1000.0, 'f', 3);
        }

        args << QStringLiteral("-i") << inputArgument(url)
             << QStringLiteral("-vn")
             << QStringLiteral("-sn")
             << QStringLiteral("-dn")
             << QStringLiteral("-ac") << QString::number(mFormat.channelCount())
             << QStringLiteral("-ar") << QString::number(mFormat.sampleRate())
             << QStringLiteral("-f") << QStringLiteral("s16le")
             << QStringLiteral("pipe:1");

        proc->start(ffmpegPath, args, QIODevice::ReadOnly);
        return proc;
    }

    void FFmpegPlayer::startActiveDecoder(qint64 startPosMs)
    {
        killProcess(mActiveProcess, mActiveProcessFinished);
        mActiveBuffer.clear();
        mGainRemainder.clear();
        mActiveErrorBuffer.clear();
        mSuppressActiveError = false;
        mActiveProcessFinished = false;

        mActiveProcess = createDecoderProcess(mCurrentUrl, startPosMs);
        if (!mActiveProcess) {
            emit error(qApp->translate("unplayer", "FFmpeg executable not found"));
            setState(QMediaPlayer::StoppedState);
            return;
        }

        QProcess* proc = mActiveProcess;
        QObject::connect(proc, &QProcess::readyReadStandardError, this, [this, proc]() {
            if (proc == mActiveProcess) {
                mActiveErrorBuffer.append(proc->readAllStandardError());
            }
        });
        QObject::connect(proc, static_cast<void(QProcess::*)(int, QProcess::ExitStatus)>(&QProcess::finished),
                         this, [this, proc](int exitCode, QProcess::ExitStatus exitStatus) {
            if (proc != mActiveProcess) {
                return;
            }
            mActiveProcessFinished = true;
            mActiveErrorBuffer.append(proc->readAllStandardError());
            if (!mSuppressActiveError && (exitStatus != QProcess::NormalExit || exitCode != 0)) {
                const QString errMsg(QString::fromUtf8(mActiveErrorBuffer).trimmed());
                qWarning() << "FFmpeg exited with code" << exitCode << errMsg;
                emit error(errMsg.isEmpty()
                               ? qApp->translate("unplayer", "FFmpeg playback error (exit code %1)").arg(exitCode)
                               : errMsg.left(300));
            }
        });
        QObject::connect(proc, static_cast<void(QProcess::*)(QProcess::ProcessError)>(&QProcess::errorOccurred),
                         this, [this, proc](QProcess::ProcessError procError) {
            if (proc != mActiveProcess || mSuppressActiveError) {
                return;
            }
            if (procError == QProcess::FailedToStart) {
                mActiveProcessFinished = true;
                emit error(qApp->translate("unplayer", "Failed to start FFmpeg: %1").arg(proc->errorString()));
                stop();
            }
        });
    }

    void FFmpegPlayer::startPreloadDecoderIfReady()
    {
        if (mPreloadedUrl.isEmpty() || mPreloadStarted || mState != QMediaPlayer::PlayingState) {
            return;
        }

        if (!FFmpegManager::instance()->isInstalled()) {
            return;
        }

        if (mCurrentDurationMs > 0) {
            const qint64 remainingMs = mCurrentDurationMs - position();
            if (remainingMs > preloadWindowMs) {
                return;
            }
        }

        mPreloadStarted = true;
        mPreloadPaused = false;
        mPreloadProcessFinished = false;
        mPreloadProcess = createDecoderProcess(mPreloadedUrl, 0);
        if (!mPreloadProcess) {
            mPreloadStarted = false;
            return;
        }

        QProcess* proc = mPreloadProcess;
        QObject::connect(proc, &QProcess::readyReadStandardOutput, this, [this, proc]() {
            if (proc == mPreloadProcess && !mPreloadPaused && proc->bytesAvailable() >= preloadBufferBytes) {
                setPreloadPaused(true);
            }
        });
        QObject::connect(proc, static_cast<void(QProcess::*)(int, QProcess::ExitStatus)>(&QProcess::finished),
                         this, [this, proc](int, QProcess::ExitStatus) {
            if (proc == mPreloadProcess) {
                mPreloadProcessFinished = true;
                mPreloadPaused = false;
            } else if (proc == mActiveProcess) {
                mActiveProcessFinished = true;
            }
        });
        qInfo() << "FFmpeg gapless: pre-started decoder for" << mPreloadedUrl;
    }

    void FFmpegPlayer::setPreloadPaused(bool paused)
    {
#ifdef Q_OS_UNIX
        if (!mPreloadProcess || paused == mPreloadPaused) {
            return;
        }
        const qint64 pid = mPreloadProcess->processId();
        if (pid > 0) {
            if (::kill(static_cast<pid_t>(pid), paused ? SIGSTOP : SIGCONT) == 0) {
                mPreloadPaused = paused;
            }
        }
#else
        Q_UNUSED(paused)
#endif
    }

    void FFmpegPlayer::killProcess(QProcess*& proc, bool& finishedFlag)
    {
        if (!proc) {
            finishedFlag = false;
            return;
        }
        QProcess* p = proc;
        proc = nullptr;
        finishedFlag = false;
        p->disconnect(this);
        if (p->state() != QProcess::NotRunning) {
            p->kill();
            p->waitForFinished(300);
        }
        p->deleteLater();
    }

    void FFmpegPlayer::readFromActiveProcess()
    {
        if (!mActiveProcess) {
            return;
        }
        const qint64 maxBuffer = mBytesPerSecond * maxActiveBufferMultiplier;
        if (mActiveBuffer.size() >= maxBuffer) {
            return;
        }
        const qint64 available = mActiveProcess->bytesAvailable();
        if (available <= 0) {
            return;
        }
        const qint64 toRead = std::min(available, maxBuffer - static_cast<qint64>(mActiveBuffer.size()));
        QByteArray chunk(mActiveProcess->read(toRead));
        if (chunk.isEmpty()) {
            return;
        }

        if (!mGainRemainder.isEmpty()) {
            chunk.prepend(mGainRemainder);
            mGainRemainder.clear();
        }
        const int remainder = chunk.size() % static_cast<int>(mBytesPerFrame);
        if (remainder > 0) {
            mGainRemainder = chunk.right(remainder);
            chunk.chop(remainder);
        }
        if (!chunk.isEmpty()) {
            applyGainInPlace(chunk, mCurrentLinearGain);
            mActiveBuffer.append(chunk);
        }
    }

    void FFmpegPlayer::applyGainInPlace(QByteArray& pcm, double linearGain) const
    {
        if (std::abs(linearGain - 1.0) <= 1e-4) {
            return;
        }
        char* data = pcm.data();
        const int sampleCount = pcm.size() / 2;
        for (int i = 0; i < sampleCount; ++i) {
            const qint16 sample = qFromLittleEndian<qint16>(reinterpret_cast<const uchar*>(data + i * 2));
            const int scaled = std::clamp(static_cast<int>(std::lround(static_cast<double>(sample) * linearGain)), -32768, 32767);
            qToLittleEndian<qint16>(static_cast<qint16>(scaled), reinterpret_cast<uchar*>(data + i * 2));
        }
    }

    void FFmpegPlayer::transitionToPreloaded()
    {
        killProcess(mActiveProcess, mActiveProcessFinished);
        mActiveBuffer.clear();
        mGainRemainder.clear();
        mActiveErrorBuffer.clear();

        mCurrentUrl = mPreloadedUrl;
        mCurrentDurationMs = mPreloadedDurationMs;
        mCurrentLinearGain = mPreloadedLinearGain;
        mCurrentSeekable = (!mCurrentUrl.isEmpty() && mCurrentUrl.isLocalFile() && mCurrentDurationMs > 0);
        mTrackBasePosMs = 0;
        mTrackBytesWritten = 0;
        mLastReportedPosMs = -1;

        setPreloadPaused(false);
        mActiveProcess = mPreloadProcess;
        mActiveProcessFinished = mPreloadProcessFinished;
        mPreloadProcess = nullptr;
        mPreloadProcessFinished = false;
        mPreloadedUrl.clear();
        mPreloadedDurationMs = 0;
        mPreloadedLinearGain = 1.0;
        mPreloadStarted = false;
        mPreloadPaused = false;

        if (mActiveProcess) {
            QProcess* proc = mActiveProcess;
            proc->disconnect(this);
            QObject::connect(proc, &QProcess::readyReadStandardError, this, [this, proc]() {
                if (proc == mActiveProcess) {
                    mActiveErrorBuffer.append(proc->readAllStandardError());
                }
            });
            QObject::connect(proc, static_cast<void(QProcess::*)(int, QProcess::ExitStatus)>(&QProcess::finished),
                             this, [this, proc](int exitCode, QProcess::ExitStatus exitStatus) {
                if (proc != mActiveProcess) {
                    return;
                }
                mActiveProcessFinished = true;
                mActiveErrorBuffer.append(proc->readAllStandardError());
                if (!mSuppressActiveError && (exitStatus != QProcess::NormalExit || exitCode != 0)) {
                    const QString errMsg(QString::fromUtf8(mActiveErrorBuffer).trimmed());
                    qWarning() << "FFmpeg exited with code" << exitCode << errMsg;
                    emit error(errMsg.isEmpty()
                                   ? qApp->translate("unplayer", "FFmpeg playback error (exit code %1)").arg(exitCode)
                                   : errMsg.left(300));
                }
            });
            readFromActiveProcess();
        } else {
            startActiveDecoder(0);
        }

        emit durationChanged(mCurrentDurationMs);
        emit seekableChanged(mCurrentSeekable);
        emitPositionIfChanged(true);
    }

    void FFmpegPlayer::pumpAudio()
    {
        if (mState != QMediaPlayer::PlayingState || !mAudioOutput || !mOutputDevice) {
            return;
        }

        startPreloadDecoderIfReady();
        readFromActiveProcess();

        const int bytesFree = mAudioOutput->bytesFree();
        if (bytesFree > 0 && !mActiveBuffer.isEmpty()) {
            const int toWrite = std::min(bytesFree, mActiveBuffer.size());
            const qint64 written = mOutputDevice->write(mActiveBuffer.constData(), toWrite);
            if (written > 0) {
                mActiveBuffer.remove(0, static_cast<int>(written));
                mTrackBytesWritten += written;
            }
        }

        emitPositionIfChanged(false);

        const bool activeDone = (!mActiveProcess || (mActiveProcessFinished && mActiveProcess->bytesAvailable() <= 0));
        if (activeDone && mActiveBuffer.isEmpty()) {
            if (!mPreloadedUrl.isEmpty()) {
                const QUrl nextUrl(mPreloadedUrl);
                qInfo() << "FFmpeg gapless: seamless PCM handoff to" << nextUrl;
                transitionToPreloaded();
                emit gaplessTransitioned(nextUrl);
                // Immediately fill available audio buffer with first samples of the next track
                readFromActiveProcess();
                if (mAudioOutput && mOutputDevice && !mActiveBuffer.isEmpty()) {
                    const int freeNow = mAudioOutput->bytesFree();
                    if (freeNow > 0) {
                        const int toWrite = std::min(freeNow, mActiveBuffer.size());
                        const qint64 written = mOutputDevice->write(mActiveBuffer.constData(), toWrite);
                        if (written > 0) {
                            mActiveBuffer.remove(0, static_cast<int>(written));
                            mTrackBytesWritten += written;
                        }
                    }
                }
                return;
            }

            // Wait for hardware audio buffer to finish draining before emitting endOfMedia
            const qint64 buffered = std::max<qint64>(0, static_cast<qint64>(mAudioOutput->bufferSize()) - static_cast<qint64>(mAudioOutput->bytesFree()));
            if (buffered <= mBytesPerFrame * 8) {
                mPumpTimer.stop();
                killProcess(mActiveProcess, mActiveProcessFinished);
                mAudioOutput->stop();
                mOutputDevice = nullptr;
                setState(QMediaPlayer::StoppedState);
                emit endOfMedia();
            }
        }
    }

    void FFmpegPlayer::emitPositionIfChanged(bool force)
    {
        const qint64 pos = position();
        if (force || std::abs(pos - mLastReportedPosMs) >= 100 || (pos == 0 && mLastReportedPosMs != 0)) {
            mLastReportedPosMs = pos;
            emit positionChanged(pos);
        }
    }

    void FFmpegPlayer::setState(QMediaPlayer::State newState)
    {
        if (newState != mState) {
            mState = newState;
            emit stateChanged(mState);
        }
    }
}
