/*
 * SampleDecoder.cpp - Decodes audio files in various formats
 *
 * Copyright (c) 2023 saker <sakertooth@gmail.com>
 *
 * This file is part of LMMS - https://lmms.io
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 *
 */

#include "SampleDecoder.h"

#include <QFile>
#include <QString>
#include <QtEndian>
#include <algorithm>
#include <memory>
#include <sndfile.h>
#include <utility>

#ifdef LMMS_HAVE_OGGVORBIS
#include <vorbis/vorbisfile.h>
#endif

#include "AudioEngine.h"
#include "DrumSynth.h"
#include "Engine.h"
#include "LmmsTypes.h"

#ifdef LMMS_HAVE_VOCAL_RECORDER
#include "VocalRecorder.h"
#endif

namespace lmms {

namespace {

auto decodeSampleSF(const QString& audioFile) -> std::optional<SampleDecoder::Result>;
auto decodeSampleDS(const QString& audioFile) -> std::optional<SampleDecoder::Result>;
#ifdef LMMS_HAVE_OGGVORBIS
auto decodeSampleOggVorbis(const QString& audioFile) -> std::optional<SampleDecoder::Result>;
#endif

static constexpr std::array decoders = {&decodeSampleSF,
#ifdef LMMS_HAVE_OGGVORBIS
	&decodeSampleOggVorbis,
#endif
	&decodeSampleDS};

// Use one decoded stereo buffer plus a small interleaved block, even for long mono takes.
auto readSndFile(QFile& file, int expectedFrames = 0, int expectedRate = 0) -> std::optional<SampleDecoder::Result>
try
{
	auto sfInfo = SF_INFO{};
	const std::unique_ptr<SNDFILE, decltype(&sf_close)> sndFile{
		sf_open_fd(file.handle(), SFM_READ, &sfInfo, false), &sf_close};
	if (!sndFile || sfInfo.frames <= 0 || sfInfo.channels <= 0 || sfInfo.samplerate <= 0) { return std::nullopt; }
	if (expectedFrames && (sfInfo.frames != expectedFrames || sfInfo.samplerate != expectedRate
		|| sfInfo.channels != 1
		|| (sfInfo.format & (SF_FORMAT_TYPEMASK | SF_FORMAT_SUBMASK)) != (SF_FORMAT_WAV | SF_FORMAT_FLOAT)))
	{
		return std::nullopt;
	}

	std::vector<SampleFrame> result;
	if (std::cmp_greater(sfInfo.frames, result.max_size())) { return std::nullopt; }
	const auto frames = static_cast<std::size_t>(sfInfo.frames);
	const auto channels = static_cast<std::size_t>(sfInfo.channels);
	const auto block = std::min(frames, std::max<std::size_t>(1, 8192 / channels));
	std::vector<sample_t> interleaved(block * channels);
	// A compressed file may legitimately claim more frames than bytes. Grow as
	// frames arrive in that case, rather than trusting a huge count in a tiny file.
	if (std::cmp_less_equal(frames, file.size())) { result.reserve(frames); }
	for (std::size_t offset = 0; offset < frames;)
	{
		const auto count = std::min(block, frames - offset);
		const auto read = sf_readf_float(sndFile.get(), interleaved.data(), static_cast<sf_count_t>(count));
		if (expectedFrames && read != static_cast<sf_count_t>(count)) { return std::nullopt; }
		if (read <= 0) { break; }
		for (std::size_t i = 0; i < static_cast<std::size_t>(read); ++i)
		{
			// Duplicate mono or take the first stereo pair as before.
			const auto* frame = interleaved.data() + i * channels;
			result.emplace_back(frame[0], frame[channels == 1 ? 0 : 1]);
		}
		offset += static_cast<std::size_t>(read);
	}
	if (result.empty()) { return std::nullopt; }
	return SampleDecoder::Result{std::move(result), sfInfo.samplerate};
}
catch (const std::bad_alloc&)
{
	return std::nullopt;
}

auto decodeSampleSF(const QString& audioFile) -> std::optional<SampleDecoder::Result>
{
	QFile file{audioFile};
	if (!file.open(QIODevice::ReadOnly)) { return std::nullopt; }
	return readSndFile(file);
}

auto decodeSampleDS(const QString& audioFile) -> std::optional<SampleDecoder::Result>
{
	// Populated by DrumSynth::GetDSFileSamples
	int_sample_t* dataPtr = nullptr;

	auto ds = DrumSynth{};
	const auto engineRate = Engine::audioEngine()->outputSampleRate();
	const auto frames = ds.GetDSFileSamples(audioFile, dataPtr, DEFAULT_CHANNELS, engineRate);
	const auto data = std::unique_ptr<int_sample_t[]>{dataPtr}; // NOLINT, we have to use a C-style array here

	if (frames <= 0 || !data) { return std::nullopt; }

	auto result = std::vector<SampleFrame>(frames);
	src_short_to_float_array(data.get(), &result[0][0], frames * DEFAULT_CHANNELS);

	return SampleDecoder::Result{std::move(result), static_cast<int>(engineRate)};
}

#ifdef LMMS_HAVE_OGGVORBIS
auto decodeSampleOggVorbis(const QString& audioFile) -> std::optional<SampleDecoder::Result>
{
	static auto s_read = [](void* buffer, size_t size, size_t count, void* stream) -> size_t {
		auto file = static_cast<QFile*>(stream);
		return file->read(static_cast<char*>(buffer), size * count);
	};

	static auto s_seek = [](void* stream, ogg_int64_t offset, int whence) -> int {
		auto file = static_cast<QFile*>(stream);
		if (whence == SEEK_SET) { file->seek(offset); }
		else if (whence == SEEK_CUR) { file->seek(file->pos() + offset); }
		else if (whence == SEEK_END) { file->seek(file->size() + offset); }
		else { return -1; }
		return 0;
	};

	static auto s_close = [](void* stream) -> int {
		auto file = static_cast<QFile*>(stream);
		file->close();
		return 0;
	};

	static auto s_tell = [](void* stream) -> long {
		auto file = static_cast<QFile*>(stream);
		return file->pos();
	};

	static ov_callbacks s_callbacks = {s_read, s_seek, s_close, s_tell};

	// TODO: Remove use of QFile
	auto file = QFile{audioFile};
	if (!file.open(QIODevice::ReadOnly)) { return std::nullopt; }

	auto vorbisFile = OggVorbis_File{};
	if (ov_open_callbacks(&file, &vorbisFile, nullptr, 0, s_callbacks) < 0) { return std::nullopt; }

	const auto vorbisInfo = ov_info(&vorbisFile, -1);
	if (vorbisInfo == nullptr) { return std::nullopt; }

	const auto numChannels = vorbisInfo->channels;
	const auto sampleRate = vorbisInfo->rate;
	const auto numSamples = ov_pcm_total(&vorbisFile, -1);
	if (numSamples < 0) { return std::nullopt; }

	auto buffer = std::vector<float>(numSamples);
	auto output = static_cast<float**>(nullptr);

	auto totalSamplesRead = 0;
	while (true)
	{
		auto samplesRead = ov_read_float(&vorbisFile, &output, numSamples, 0);

		if (samplesRead < 0) { return std::nullopt; }
		else if (samplesRead == 0) { break; }

		std::copy_n(*output, samplesRead, buffer.begin() + totalSamplesRead);
		totalSamplesRead += samplesRead;
	}

	auto result = std::vector<SampleFrame>(totalSamplesRead / numChannels);
	for (auto i = std::size_t{0}; i < result.size(); ++i)
	{
		if (numChannels == 1) { result[i] = {buffer[i], buffer[i]}; }
		else if (numChannels > 1) { result[i] = {buffer[i * numChannels], buffer[i * numChannels + 1]}; }
	}

	ov_clear(&vorbisFile);
	return SampleDecoder::Result{std::move(result), static_cast<int>(sampleRate)};
}
#endif // LMMS_HAVE_OGGVORBIS
} // namespace

#ifdef LMMS_HAVE_VOCAL_RECORDER
auto SampleDecoder::decodeVocalTake(const QString& audioFile, int expectedFrames, int sampleRate) -> std::optional<Result>
{
	if (sampleRate != VocalRecorder::SampleRate || expectedFrames <= 0
		|| expectedFrames > VocalRecorder::MaxSeconds * VocalRecorder::SampleRate)
	{
		return std::nullopt;
	}
	// VocalTakeWriter's 58-byte mono float WAV. libsndfile can clamp a corrupt size
	// field to EOF, so also require the finalized size fields on this same handle.
	constexpr int headerBytes = 58;
	const auto payload = static_cast<quint32>(expectedFrames) * 4;
	QFile file{audioFile};
	if (!file.open(QIODevice::ReadOnly | QIODevice::Unbuffered) || file.size() != headerBytes + payload)
	{
		return std::nullopt;
	}
	const auto header = file.read(headerBytes);
	if (header.size() != headerBytes || qFromLittleEndian<quint32>(header.constData() + 4) != headerBytes + payload - 8
		|| qFromLittleEndian<quint32>(header.constData() + 24) != static_cast<quint32>(sampleRate)
		|| qFromLittleEndian<quint32>(header.constData() + 46) != static_cast<quint32>(expectedFrames)
		|| qFromLittleEndian<quint32>(header.constData() + 54) != payload || !file.seek(0))
	{
		return std::nullopt;
	}
	return readSndFile(file, expectedFrames, sampleRate);
}
#endif

auto SampleDecoder::supportedAudioTypes() -> const std::vector<AudioType>&
{
	static const auto s_audioTypes = [] {
		auto types = std::vector<AudioType>();

		// Add DrumSynth by default since that support comes from us
		types.push_back(AudioType{"DrumSynth", "ds"});

		auto sfFormatInfo = SF_FORMAT_INFO{};
		auto simpleTypeCount = 0;
		sf_command(nullptr, SFC_GET_SIMPLE_FORMAT_COUNT, &simpleTypeCount, sizeof(int));

		// TODO: Ideally, this code should be iterating over the major formats, but some important extensions such as
		// *.ogg are not included. This is planned for future versions of sndfile.
		for (int simple = 0; simple < simpleTypeCount; ++simple)
		{
			sfFormatInfo.format = simple;
			sf_command(nullptr, SFC_GET_SIMPLE_FORMAT, &sfFormatInfo, sizeof(sfFormatInfo));

			auto it = std::ranges::find(types, sfFormatInfo.extension, &AudioType::extension);
			if (it != types.end()) { continue; }

			auto name = std::string{sfFormatInfo.extension};
			std::ranges::transform(name, name.begin(), [](unsigned char ch) { return std::toupper(ch); });

			types.push_back(AudioType{std::move(name), sfFormatInfo.extension});
		}

		std::ranges::sort(types, {}, &AudioType::name);
		return types;
	}();
	return s_audioTypes;
}

auto SampleDecoder::decode(const QString& audioFile) -> std::optional<Result>
{
	auto result = std::optional<Result>{};
	for (const auto& decoder : decoders)
	{
		result = decoder(audioFile);
		if (result) { break; }
	}

	return result;
}

} // namespace lmms
