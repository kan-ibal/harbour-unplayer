/*
 * Unplayer
 * Copyright (C) 2015-2020 Alexey Rochev <equeim@gmail.com>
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

#ifndef UNPLAYER_FILEUTILS_H
#define UNPLAYER_FILEUTILS_H

#include <QString>

namespace unplayer
{
    namespace fileutils
    {
        enum class Extension
        {
            FLAC,

            ALAC,
            AAC,
            M4A,

            MP3,

            OGG,
            OPUS,
            SPX,

            APE,

            WAV,
            AIFF,

            FFmpeg,

            Other
        };

        enum class AudioCodec
        {
            FLAC,
            ALAC,
            AAC,
            MP3,
            Vorbis,
            Opus,
            Speex,
            APE,
            LPCM,

            // Additional codecs supported by the FFmpeg backend
            MP1,
            MP2,
            WMA,
            WavPack,
            Musepack,
            TTA,
            AC3,
            EAC3,
            DTS,
            TrueHD,
            MLP,
            AMR,
            DSD,
            Shorten,
            TAK,
            RealAudio,
            ATRAC,
            GSM,
            FFmpeg,

            // Unsupported on QMediaPlayer (AIFFC is supported on FFmpeg backend)
            AIFFC,
            Unknown
        };

        void setFFmpegSupport(bool enabled, const QString& executablePath);

        Extension extensionFromSuffix(const QString& suffix);
        Extension extensionFromSuffixLowered(const QString& suffixLowered);
        AudioCodec audioCodecFromSuffixLowered(const QString& suffixLowered);
        bool isExtensionSupported(const QString& suffix);
        bool isVideoExtensionSupported(const QString& suffix);

        bool isAudioCodecSupported(AudioCodec audioCodec);
        QString audioCodecDisplayName(AudioCodec audioCodec);
    }
}

#endif // UNPLAYER_FILEUTILS_H
