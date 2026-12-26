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

#include "fileutils.h"

#include <initializer_list>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <QDebug>
#include <QLatin1Char>
#include <QLatin1String>
#include <QMutex>
#include <QMutexLocker>
#include <QProcess>
#include <QStringList>

#include "stdutils.h"

namespace unplayer
{
    namespace fileutils
    {
        namespace
        {
            const QLatin1String flacSuffix("flac");
            const QLatin1String alacSuffix("alac");
            const QLatin1String aacSuffix("aac");

            const QLatin1String m4aSuffix("m4a");
            const QLatin1String f4aSuffix("f4a");
            const QLatin1String m4bSuffix("m4b");
            const QLatin1String f4bSuffix("f4b");

            const QLatin1String mp3Suffix("mp3");
            const QLatin1String mpgaSuffix("mpga");

            const QLatin1String ogaSuffix("oga");
            const QLatin1String oggSuffix("ogg");
            const QLatin1String opusSuffix("opus");
            const QLatin1String spxSuffix("spx");

            const QLatin1String apeSuffix("ape");

            const QLatin1String wavSuffix("wav");

            const QLatin1String aiffSuffix("aiff");
            const QLatin1String aifSuffix("aif");

            struct FFmpegCapabilities
            {
                QMutex mutex;
                bool enabled = false;
                QString executablePath;
                std::unordered_set<QString> extensions;
                std::unordered_set<QString> decoders;
            };

            FFmpegCapabilities& ffmpegCapabilities()
            {
                static FFmpegCapabilities caps;
                return caps;
            }

            bool hasAnyDecoder(const std::unordered_set<QString>& decoders, std::initializer_list<const char*> names)
            {
                for (const char* name : names) {
                    if (decoders.find(QLatin1String(name)) != decoders.end()) {
                        return true;
                    }
                }
                return false;
            }

            bool hasDemuxer(const std::unordered_set<QString>& demuxers, const char* name)
            {
                return demuxers.find(QLatin1String(name)) != demuxers.end();
            }

            std::unordered_set<QString> probeDemuxers(const QString& executablePath)
            {
                std::unordered_set<QString> result;
                QProcess proc;
                proc.start(executablePath, QStringList{QStringLiteral("-hide_banner"), QStringLiteral("-demuxers")});
                if (!proc.waitForStarted(2000) || !proc.waitForFinished(3000)
                        || proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
                    proc.kill();
                    proc.waitForFinished(500);
                    return result;
                }

                const QStringList lines(QString::fromUtf8(proc.readAllStandardOutput()).split(QLatin1Char('\n')));
                bool headerPassed = false;
                for (const QString& rawLine : lines) {
                    const QString line(rawLine.trimmed());
                    if (!headerPassed) {
                        if (line.startsWith(QLatin1String("--"))) {
                            headerPassed = true;
                        }
                        continue;
                    }
                    const QStringList parts(line.split(QLatin1Char(' '), QString::SkipEmptyParts));
                    if (parts.size() >= 2 && parts.at(0).contains(QLatin1Char('D'))) {
                        const QStringList names(parts.at(1).split(QLatin1Char(','), QString::SkipEmptyParts));
                        for (const QString& name : names) {
                            result.insert(name.toLower());
                        }
                    }
                }
                return result;
            }

            std::unordered_set<QString> probeAudioDecoders(const QString& executablePath)
            {
                std::unordered_set<QString> result;
                QProcess proc;
                proc.start(executablePath, QStringList{QStringLiteral("-hide_banner"), QStringLiteral("-decoders")});
                if (!proc.waitForStarted(2000) || !proc.waitForFinished(3000)
                        || proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
                    proc.kill();
                    proc.waitForFinished(500);
                    return result;
                }

                const QStringList lines(QString::fromUtf8(proc.readAllStandardOutput()).split(QLatin1Char('\n')));
                bool headerPassed = false;
                for (const QString& rawLine : lines) {
                    const QString line(rawLine.trimmed());
                    if (!headerPassed) {
                        if (line.startsWith(QLatin1String("------"))) {
                            headerPassed = true;
                        }
                        continue;
                    }
                    const QStringList parts(line.split(QLatin1Char(' '), QString::SkipEmptyParts));
                    if (parts.size() >= 2 && parts.at(0).startsWith(QLatin1Char('A'))) {
                        result.insert(parts.at(1).toLower());
                    }
                }
                return result;
            }

            void addExtensions(std::unordered_set<QString>& target, std::initializer_list<const char*> exts)
            {
                for (const char* ext : exts) {
                    target.insert(QLatin1String(ext));
                }
            }

            std::unordered_set<QString> buildSupportedExtensions(const std::unordered_set<QString>& demuxers,
                                                                 const std::unordered_set<QString>& decoders)
            {
                std::unordered_set<QString> exts;

                if ((hasDemuxer(demuxers, "wv") || hasDemuxer(demuxers, "wavpack"))
                        && hasAnyDecoder(decoders, {"wavpack"})) {
                    addExtensions(exts, {"wv", "wvp", "wvc"});
                }
                if (hasDemuxer(demuxers, "tta") && hasAnyDecoder(decoders, {"tta"})) {
                    addExtensions(exts, {"tta"});
                }
                if ((hasDemuxer(demuxers, "mpc") || hasDemuxer(demuxers, "mpc8"))
                        && hasAnyDecoder(decoders, {"mpc7", "mpc8"})) {
                    addExtensions(exts, {"mpc", "mp+", "mpp"});
                }
                if (hasDemuxer(demuxers, "ac3") && hasAnyDecoder(decoders, {"ac3", "ac3_fixed"})) {
                    addExtensions(exts, {"ac3"});
                }
                if (hasDemuxer(demuxers, "eac3") && hasAnyDecoder(decoders, {"eac3"})) {
                    addExtensions(exts, {"eac3", "ec3"});
                }
                if ((hasDemuxer(demuxers, "dts") || hasDemuxer(demuxers, "dtshd"))
                        && hasAnyDecoder(decoders, {"dca"})) {
                    addExtensions(exts, {"dts", "dtshd"});
                }
                if (hasDemuxer(demuxers, "truehd") && hasAnyDecoder(decoders, {"truehd"})) {
                    addExtensions(exts, {"thd", "truehd"});
                }
                if (hasDemuxer(demuxers, "mlp") && hasAnyDecoder(decoders, {"mlp"})) {
                    addExtensions(exts, {"mlp"});
                }
                if (hasDemuxer(demuxers, "asf")
                        && hasAnyDecoder(decoders, {"wmav1", "wmav2", "wmapro", "wmalossless", "wmavoice"})) {
                    addExtensions(exts, {"wma", "asf"});
                }
                if (hasDemuxer(demuxers, "matroska")) {
                    addExtensions(exts, {"mka"});
                }
                if (hasDemuxer(demuxers, "webm")) {
                    addExtensions(exts, {"weba"});
                }
                if (hasDemuxer(demuxers, "mp3") || hasDemuxer(demuxers, "mp2")) {
                    if (hasAnyDecoder(decoders, {"mp1", "mp1float"})) {
                        addExtensions(exts, {"mp1"});
                    }
                    if (hasAnyDecoder(decoders, {"mp2", "mp2float"})) {
                        addExtensions(exts, {"mp2", "m2a", "mpa"});
                    }
                }
                if (hasDemuxer(demuxers, "amr") || hasDemuxer(demuxers, "amrnb") || hasDemuxer(demuxers, "amrwb")) {
                    if (hasAnyDecoder(decoders, {"amrnb", "libopencore_amrnb"})) {
                        addExtensions(exts, {"amr"});
                    }
                    if (hasAnyDecoder(decoders, {"amrwb", "libopencore_amrwb"})) {
                        addExtensions(exts, {"awb"});
                    }
                }
                if (hasDemuxer(demuxers, "dsf")
                        && hasAnyDecoder(decoders, {"dsd_lsbf", "dsd_msbf", "dsd_lsbf_planar", "dsd_msbf_planar"})) {
                    addExtensions(exts, {"dsf", "dsd"});
                }
                if (hasDemuxer(demuxers, "iff")
                        && hasAnyDecoder(decoders, {"dsd_lsbf", "dsd_msbf", "dsd_lsbf_planar", "dsd_msbf_planar", "dst"})) {
                    addExtensions(exts, {"dff"});
                }
                if (hasDemuxer(demuxers, "shorten") && hasAnyDecoder(decoders, {"shorten"})) {
                    addExtensions(exts, {"shn"});
                }
                if (hasDemuxer(demuxers, "tak") && hasAnyDecoder(decoders, {"tak"})) {
                    addExtensions(exts, {"tak"});
                }
                if (hasDemuxer(demuxers, "ofr") || hasDemuxer(demuxers, "la")) {
                    addExtensions(exts, {"ofr", "ofs", "la"});
                }
                if (hasDemuxer(demuxers, "rm")
                        && hasAnyDecoder(decoders, {"cook", "ra_144", "ra_288", "sipr", "ralf", "atrac3"})) {
                    addExtensions(exts, {"ra", "ram", "rm", "rmj"});
                }
                if (hasDemuxer(demuxers, "au")) {
                    addExtensions(exts, {"au", "snd"});
                }
                if (hasDemuxer(demuxers, "voc")) {
                    addExtensions(exts, {"voc"});
                }
                if (hasDemuxer(demuxers, "caf")) {
                    addExtensions(exts, {"caf"});
                }
                if (hasDemuxer(demuxers, "w64")) {
                    addExtensions(exts, {"w64"});
                }
                if (hasDemuxer(demuxers, "aiff")) {
                    addExtensions(exts, {"aifc", "aiffc"});
                }
                if (hasDemuxer(demuxers, "wav")) {
                    addExtensions(exts, {"rf64", "bwf"});
                }
                if (hasDemuxer(demuxers, "aac")) {
                    addExtensions(exts, {"adts"});
                }
                if (hasDemuxer(demuxers, "mov")) {
                    addExtensions(exts, {"m4r", "m4p", "3ga", "3gp", "3g2"});
                }
                if (hasDemuxer(demuxers, "oma") && hasAnyDecoder(decoders, {"atrac3", "atrac3p", "atrac3al", "atrac3pal"})) {
                    addExtensions(exts, {"oma", "aa3", "at3"});
                }
                if (hasDemuxer(demuxers, "aa")) {
                    addExtensions(exts, {"aa", "aax"});
                }
                if (hasDemuxer(demuxers, "gsm") && hasAnyDecoder(decoders, {"gsm", "gsm_ms", "libgsm", "libgsm_ms"})) {
                    addExtensions(exts, {"gsm"});
                }
                if (hasDemuxer(demuxers, "qcp") && hasAnyDecoder(decoders, {"qcelp", "evrc"})) {
                    addExtensions(exts, {"qcp"});
                }
                if (hasDemuxer(demuxers, "sbc") && hasAnyDecoder(decoders, {"sbc"})) {
                    addExtensions(exts, {"sbc"});
                }
                if (hasDemuxer(demuxers, "g722") && hasAnyDecoder(decoders, {"g722"})) {
                    addExtensions(exts, {"g722"});
                }
                if (hasDemuxer(demuxers, "g723_1") && hasAnyDecoder(decoders, {"g723_1"})) {
                    addExtensions(exts, {"g723"});
                }
                if (hasDemuxer(demuxers, "g726") && hasAnyDecoder(decoders, {"g726", "g726le"})) {
                    addExtensions(exts, {"g726"});
                }
                if (hasDemuxer(demuxers, "g729") && hasAnyDecoder(decoders, {"g729"})) {
                    addExtensions(exts, {"g729"});
                }
                if (hasDemuxer(demuxers, "ilbc") && hasAnyDecoder(decoders, {"ilbc"})) {
                    addExtensions(exts, {"ilbc"});
                }
                if (hasDemuxer(demuxers, "adx") && hasAnyDecoder(decoders, {"adpcm_adx"})) {
                    addExtensions(exts, {"adx"});
                }
                if (hasDemuxer(demuxers, "ast")) {
                    addExtensions(exts, {"ast"});
                }
                if (hasDemuxer(demuxers, "brstm")) {
                    addExtensions(exts, {"brstm"});
                }
                if (hasDemuxer(demuxers, "bfstm")) {
                    addExtensions(exts, {"bfstm"});
                }
                if (hasDemuxer(demuxers, "bcstm")) {
                    addExtensions(exts, {"bcstm"});
                }
                if (hasDemuxer(demuxers, "aea") && hasAnyDecoder(decoders, {"atrac1"})) {
                    addExtensions(exts, {"aea"});
                }
                if (hasDemuxer(demuxers, "sox")) {
                    addExtensions(exts, {"sox"});
                }
                if (hasDemuxer(demuxers, "ircam")) {
                    addExtensions(exts, {"sf", "ircam"});
                }
                if (hasDemuxer(demuxers, "nist")) {
                    addExtensions(exts, {"nist", "sph"});
                }
                if (hasDemuxer(demuxers, "pvf")) {
                    addExtensions(exts, {"pvf"});
                }
                if (hasDemuxer(demuxers, "avr")) {
                    addExtensions(exts, {"avr"});
                }
                if (hasDemuxer(demuxers, "mmf")) {
                    addExtensions(exts, {"mmf"});
                }
                if (hasDemuxer(demuxers, "rso")) {
                    addExtensions(exts, {"rso"});
                }
                if (hasDemuxer(demuxers, "ape")) {
                    addExtensions(exts, {"apl", "mac"});
                }
                if (hasDemuxer(demuxers, "flac")) {
                    addExtensions(exts, {"fla"});
                }
                if (hasDemuxer(demuxers, "ogg")) {
                    addExtensions(exts, {"ogx"});
                }
                if (hasDemuxer(demuxers, "sbg")) {
                    addExtensions(exts, {"sbg"});
                }
                if (hasDemuxer(demuxers, "adp")) {
                    addExtensions(exts, {"adp"});
                }
                if (hasDemuxer(demuxers, "xa")) {
                    addExtensions(exts, {"xa"});
                }
                if (hasDemuxer(demuxers, "vag")) {
                    addExtensions(exts, {"vag"});
                }
                if (hasDemuxer(demuxers, "svag")) {
                    addExtensions(exts, {"svag"});
                }
                if (hasDemuxer(demuxers, "fsb")) {
                    addExtensions(exts, {"fsb"});
                }
                if (hasDemuxer(demuxers, "hca")) {
                    addExtensions(exts, {"hca"});
                }
                if (hasDemuxer(demuxers, "binka")) {
                    addExtensions(exts, {"binka"});
                }
                if (hasDemuxer(demuxers, "wsaud")) {
                    addExtensions(exts, {"aud"});
                }
                if (hasDemuxer(demuxers, "libopenmpt") || hasDemuxer(demuxers, "libmodplug") || hasDemuxer(demuxers, "libgme")) {
                    addExtensions(exts, {"mod", "s3m", "xm", "it", "mptm", "umx"});
                }

                return exts;
            }
        }

        void setFFmpegSupport(bool enabled, const QString& executablePath)
        {
            FFmpegCapabilities& caps = ffmpegCapabilities();
            bool shouldProbe = false;
            {
                QMutexLocker locker(&caps.mutex);
                caps.enabled = enabled;
                if (executablePath != caps.executablePath) {
                    caps.executablePath = executablePath;
                    caps.extensions.clear();
                    caps.decoders.clear();
                    shouldProbe = !executablePath.isEmpty();
                } else if (enabled && !executablePath.isEmpty() && caps.extensions.empty() && caps.decoders.empty()) {
                    shouldProbe = true;
                }
            }

            if (!shouldProbe) {
                return;
            }

            const std::unordered_set<QString> demuxers(probeDemuxers(executablePath));
            std::unordered_set<QString> decoders(probeAudioDecoders(executablePath));
            std::unordered_set<QString> extensions(buildSupportedExtensions(demuxers, decoders));

            qInfo("FFmpeg capabilities probed from %s: %zu demuxers, %zu audio decoders, %zu extra extensions",
                  qPrintable(executablePath),
                  demuxers.size(),
                  decoders.size(),
                  extensions.size());

            QMutexLocker locker(&caps.mutex);
            if (caps.executablePath == executablePath) {
                caps.decoders = std::move(decoders);
                caps.extensions = std::move(extensions);
            }
        }

        Extension extensionFromSuffix(const QString& suffix)
        {
            return extensionFromSuffixLowered(suffix.toLower());
        }

        Extension extensionFromSuffixLowered(const QString& suffixLowered)
        {
            static const std::unordered_map<QString, Extension> extensions{
                {flacSuffix, Extension::FLAC},
                {alacSuffix, Extension::ALAC},
                {aacSuffix, Extension::AAC},

                {m4aSuffix, Extension::M4A},
                {f4aSuffix, Extension::M4A},
                {m4bSuffix, Extension::M4A},
                {f4bSuffix, Extension::M4A},

                {mp3Suffix, Extension::MP3},
                {mpgaSuffix, Extension::MP3},

                {ogaSuffix, Extension::OGG},
                {oggSuffix, Extension::OGG},
                {opusSuffix, Extension::OPUS},
                {spxSuffix, Extension::SPX},

                {apeSuffix, Extension::APE},

                {wavSuffix, Extension::WAV},

                {aiffSuffix, Extension::AIFF},
                {aifSuffix, Extension::AIFF},
            };
            static const auto end(extensions.end());

            const auto found(extensions.find(suffixLowered));
            if (found != end) {
                return found->second;
            }

            FFmpegCapabilities& caps = ffmpegCapabilities();
            QMutexLocker locker(&caps.mutex);
            if (caps.enabled && caps.extensions.find(suffixLowered) != caps.extensions.end()) {
                return Extension::FFmpeg;
            }

            return Extension::Other;
        }

        AudioCodec audioCodecFromSuffixLowered(const QString& suffixLowered)
        {
            static const std::unordered_map<QString, AudioCodec> codecMap{
                {QLatin1String("mp1"), AudioCodec::MP1},
                {QLatin1String("mp2"), AudioCodec::MP2},
                {QLatin1String("m2a"), AudioCodec::MP2},
                {QLatin1String("mpa"), AudioCodec::MP2},
                {QLatin1String("wma"), AudioCodec::WMA},
                {QLatin1String("asf"), AudioCodec::WMA},
                {QLatin1String("wv"), AudioCodec::WavPack},
                {QLatin1String("wvp"), AudioCodec::WavPack},
                {QLatin1String("wvc"), AudioCodec::WavPack},
                {QLatin1String("mpc"), AudioCodec::Musepack},
                {QLatin1String("mp+"), AudioCodec::Musepack},
                {QLatin1String("mpp"), AudioCodec::Musepack},
                {QLatin1String("tta"), AudioCodec::TTA},
                {QLatin1String("ac3"), AudioCodec::AC3},
                {QLatin1String("eac3"), AudioCodec::EAC3},
                {QLatin1String("ec3"), AudioCodec::EAC3},
                {QLatin1String("dts"), AudioCodec::DTS},
                {QLatin1String("dtshd"), AudioCodec::DTS},
                {QLatin1String("thd"), AudioCodec::TrueHD},
                {QLatin1String("truehd"), AudioCodec::TrueHD},
                {QLatin1String("mlp"), AudioCodec::MLP},
                {QLatin1String("amr"), AudioCodec::AMR},
                {QLatin1String("awb"), AudioCodec::AMR},
                {QLatin1String("dsf"), AudioCodec::DSD},
                {QLatin1String("dff"), AudioCodec::DSD},
                {QLatin1String("dsd"), AudioCodec::DSD},
                {QLatin1String("shn"), AudioCodec::Shorten},
                {QLatin1String("tak"), AudioCodec::TAK},
                {QLatin1String("ra"), AudioCodec::RealAudio},
                {QLatin1String("ram"), AudioCodec::RealAudio},
                {QLatin1String("rm"), AudioCodec::RealAudio},
                {QLatin1String("rmj"), AudioCodec::RealAudio},
                {QLatin1String("at3"), AudioCodec::ATRAC},
                {QLatin1String("aa3"), AudioCodec::ATRAC},
                {QLatin1String("oma"), AudioCodec::ATRAC},
                {QLatin1String("aea"), AudioCodec::ATRAC},
                {QLatin1String("gsm"), AudioCodec::GSM},
                {QLatin1String("aifc"), AudioCodec::AIFFC},
                {QLatin1String("aiffc"), AudioCodec::AIFFC},
                {QLatin1String("rf64"), AudioCodec::LPCM},
                {QLatin1String("bwf"), AudioCodec::LPCM},
                {QLatin1String("w64"), AudioCodec::LPCM},
                {QLatin1String("au"), AudioCodec::LPCM},
                {QLatin1String("snd"), AudioCodec::LPCM},
                {QLatin1String("voc"), AudioCodec::LPCM},
                {QLatin1String("adts"), AudioCodec::AAC},
                {QLatin1String("fla"), AudioCodec::FLAC},
                {QLatin1String("apl"), AudioCodec::APE},
                {QLatin1String("mac"), AudioCodec::APE},
            };

            const auto found(codecMap.find(suffixLowered));
            if (found != codecMap.end()) {
                return found->second;
            }
            return AudioCodec::FFmpeg;
        }

        bool isExtensionSupported(const QString& suffix)
        {
            return extensionFromSuffix(suffix) != Extension::Other;
        }

        bool isVideoExtensionSupported(const QString& suffix)
        {
            static const std::unordered_set<QString> videoMimeTypesExtensions{
                QLatin1String("mp4"),
                QLatin1String("m4v"),
                QLatin1String("f4v"),
                QLatin1String("lrv"),

                /*QLatin1String("mpeg"),
                QLatin1String("mpg"),
                QLatin1String("mp2"),
                QLatin1String("mpe"),
                QLatin1String("vob"),*/

                QLatin1String("mkv"),

                QLatin1String("ogv")
            };
            return contains(videoMimeTypesExtensions, suffix.toLower());
        }

        bool isAudioCodecSupported(AudioCodec audioCodec)
        {
            if (audioCodec == AudioCodec::Unknown) {
                return false;
            }

            switch (audioCodec) {
            case AudioCodec::FLAC:
            case AudioCodec::ALAC:
            case AudioCodec::AAC:
            case AudioCodec::MP3:
            case AudioCodec::Vorbis:
            case AudioCodec::Opus:
            case AudioCodec::Speex:
            case AudioCodec::APE:
            case AudioCodec::LPCM:
                return true;
            default:
                break;
            }

            FFmpegCapabilities& caps = ffmpegCapabilities();
            QMutexLocker locker(&caps.mutex);
            if (!caps.enabled) {
                return false;
            }
            if (caps.decoders.empty()) {
                return false;
            }

            switch (audioCodec) {
            case AudioCodec::AIFFC:
            case AudioCodec::FFmpeg:
                return true;
            case AudioCodec::MP1:
                return hasAnyDecoder(caps.decoders, {"mp1", "mp1float"});
            case AudioCodec::MP2:
                return hasAnyDecoder(caps.decoders, {"mp2", "mp2float"});
            case AudioCodec::WMA:
                return hasAnyDecoder(caps.decoders, {"wmav1", "wmav2", "wmapro", "wmalossless", "wmavoice"});
            case AudioCodec::WavPack:
                return hasAnyDecoder(caps.decoders, {"wavpack"});
            case AudioCodec::Musepack:
                return hasAnyDecoder(caps.decoders, {"mpc7", "mpc8"});
            case AudioCodec::TTA:
                return hasAnyDecoder(caps.decoders, {"tta"});
            case AudioCodec::AC3:
                return hasAnyDecoder(caps.decoders, {"ac3", "ac3_fixed"});
            case AudioCodec::EAC3:
                return hasAnyDecoder(caps.decoders, {"eac3"});
            case AudioCodec::DTS:
                return hasAnyDecoder(caps.decoders, {"dca"});
            case AudioCodec::TrueHD:
                return hasAnyDecoder(caps.decoders, {"truehd"});
            case AudioCodec::MLP:
                return hasAnyDecoder(caps.decoders, {"mlp"});
            case AudioCodec::AMR:
                return hasAnyDecoder(caps.decoders, {"amrnb", "amrwb", "libopencore_amrnb", "libopencore_amrwb"});
            case AudioCodec::DSD:
                return hasAnyDecoder(caps.decoders, {"dsd_lsbf", "dsd_msbf", "dsd_lsbf_planar", "dsd_msbf_planar", "dst"});
            case AudioCodec::Shorten:
                return hasAnyDecoder(caps.decoders, {"shorten"});
            case AudioCodec::TAK:
                return hasAnyDecoder(caps.decoders, {"tak"});
            case AudioCodec::RealAudio:
                return hasAnyDecoder(caps.decoders, {"cook", "ra_144", "ra_288", "sipr", "ralf"});
            case AudioCodec::ATRAC:
                return hasAnyDecoder(caps.decoders, {"atrac1", "atrac3", "atrac3p", "atrac3al", "atrac3pal"});
            case AudioCodec::GSM:
                return hasAnyDecoder(caps.decoders, {"gsm", "gsm_ms", "libgsm", "libgsm_ms"});
            default:
                return false;
            }
        }

        QString audioCodecDisplayName(AudioCodec audioCodec)
        {
            switch (audioCodec) {
            case AudioCodec::FLAC:
                return QLatin1String("FLAC");
            case AudioCodec::ALAC:
                return QLatin1String("ALAC");
            case AudioCodec::AAC:
                return QLatin1String("AAC");
            case AudioCodec::MP3:
                return QLatin1String("MP3");
            case AudioCodec::Vorbis:
                return QLatin1String("Vorbis");
            case AudioCodec::Opus:
                return QLatin1String("Opus");
            case AudioCodec::Speex:
                return QLatin1String("Speex");
            case AudioCodec::APE:
                return QLatin1String("APE");
            case AudioCodec::LPCM:
                return QLatin1String("LPCM");
            case AudioCodec::MP1:
                return QLatin1String("MP1");
            case AudioCodec::MP2:
                return QLatin1String("MP2");
            case AudioCodec::WMA:
                return QLatin1String("WMA");
            case AudioCodec::WavPack:
                return QLatin1String("WavPack");
            case AudioCodec::Musepack:
                return QLatin1String("Musepack");
            case AudioCodec::TTA:
                return QLatin1String("TTA");
            case AudioCodec::AC3:
                return QLatin1String("AC-3");
            case AudioCodec::EAC3:
                return QLatin1String("E-AC-3");
            case AudioCodec::DTS:
                return QLatin1String("DTS");
            case AudioCodec::TrueHD:
                return QLatin1String("TrueHD");
            case AudioCodec::MLP:
                return QLatin1String("MLP");
            case AudioCodec::AMR:
                return QLatin1String("AMR");
            case AudioCodec::DSD:
                return QLatin1String("DSD");
            case AudioCodec::Shorten:
                return QLatin1String("Shorten");
            case AudioCodec::TAK:
                return QLatin1String("TAK");
            case AudioCodec::RealAudio:
                return QLatin1String("RealAudio");
            case AudioCodec::ATRAC:
                return QLatin1String("ATRAC");
            case AudioCodec::GSM:
                return QLatin1String("GSM");
            case AudioCodec::FFmpeg:
                return QLatin1String("FFmpeg");
            case AudioCodec::AIFFC:
                return QLatin1String("AIFF-C");
            case AudioCodec::Unknown:
            default:
                return QString();
            }
        }
    }
}
