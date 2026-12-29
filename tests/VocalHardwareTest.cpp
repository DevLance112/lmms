// SPDX-License-Identifier: GPL-2.0-or-later
// Explicit, interactive hardware check. Never registered with CTest.
#include <QCoreApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <vector>

#include "AudioSdl.h"
#include "AudioPortAudio.h"
#include "ConfigManager.h"
#include "MidiDummy.h"
#include "SampleClip.h"
#include "SampleDecoder.h"
#include "Song.h"
#include "VocalRecorder.h"
#include "VocalTiming.h"

namespace lmms {
namespace {
bool runTrial(const QString& mic, const QString& directory, int tick, int repeatMs, bool acoustic,
	std::vector<double>& delays)
{
	auto song = Engine::getSong();
	song->clearProject();
	song->setTempo(120);
	song->setPlayPos(tick, Song::PlayMode::Song);
	if (acoustic)
	{
		auto buffer = std::make_shared<SampleBuffer>(VocalTiming::reference(repeatMs), VocalTiming::Rate);
		auto track = Track::create(Track::Type::Sample, song);
		auto clip = static_cast<SampleClip*>(track->createClip(tick));
		clip->setSampleBuffer(std::move(buffer));
	}
	QThread::msleep(250);
	VocalRecorder recorder;
	if (!recorder.start(mic, VocalRecorder::Input::Mix, directory))
	{
		qWarning() << recorder.stop().error;
		return false;
	}
	qInfo() << "input_channels" << recorder.inputChannels() << "wav_rate" << VocalRecorder::SampleRate;
	QElapsedTimer timer;
	timer.start();
	song->playSong();
	const int duration = acoustic ? VocalTiming::DurationMs + repeatMs : 1700;
	int next = 0;
	int lastFrames = 0;
	auto lastProgress = 0LL;
	double sx = 0, sy = 0, sxx = 0, sxy = 0;
	int n = 0;
	while (timer.elapsed() < duration && !recorder.interrupted())
	{
		QCoreApplication::processEvents();
		const int frames = recorder.frames();
		if (frames != lastFrames) { lastFrames = frames; lastProgress = timer.elapsed(); }
		if (timer.elapsed() - lastProgress > 3000) { break; }
		if (timer.elapsed() >= next)
		{
			qInfo() << "elapsed_ms" << timer.elapsed() << "written" << frames;
			next += 30000;
		}
		if (timer.elapsed() > 500)
		{
			const auto guard = Engine::audioEngine()->requestChangesGuard();
			const double x = song->getMilliseconds() - tick * (1000. / 96.);
			const double y = frames / 48. - x;
			sx += x; sy += y; sxx += x*x; sxy += x*y; ++n;
		}
		QThread::msleep(19);
	}
	song->stop();
	const auto result = recorder.stop();
	qInfo() << "start_tick" << tick << "elapsed_ms" << timer.elapsed() << "received" << result.receivedFrames
			<< "written" << result.frames << "rejected" << result.rejectedFrames << "peak" << result.peak;
	if (!result.error.isEmpty() || result.path.isEmpty()) { qWarning() << result.error; return false; }
	auto audio = SampleDecoder::decode(result.path);
	if (!QFile::remove(result.path)) { qWarning() << "Cannot remove temporary test WAV"; return false; }
	if (!audio || audio->sampleRate != 48000 || audio->data.size() != result.receivedFrames) { return false; }
	if (repeatMs && n > 10 && n*sxx > sx*sx)
	{
		qInfo() << "capture_minus_transport_ms_per_5_min" << 300000. * (n*sxy - sx*sy) / (n*sxx - sx*sx);
	}
	if (result.peak <= VocalRecorder::QuietPeak)
	{
		qWarning() << "No audible signal. Check the input mute switch and microphone permissions.";
		return false;
	}
	if (!acoustic) { return true; }
	const auto first = VocalTiming::measure(audio->data);
	qInfo() << "start confidence" << first.confidence << "spread_ms" << first.spreadMs;
	if (!first.valid() || first.delayMs < 0)
	{
		qWarning() << "No usable delay. Check that the microphone can hear all three chirps.";
		return false;
	}
	qInfo() << "delay_ms" << first.delayMs;
	delays.push_back(first.delayMs);
	if (repeatMs)
	{
		const auto last = VocalTiming::measure(audio->data, repeatMs);
		qInfo() << "end confidence" << last.confidence << "spread_ms" << last.spreadMs;
		if (!last.valid()) { qWarning() << "Missing or inconsistent end chirps."; return false; }
		qInfo() << "end_delay_ms" << last.delayMs << "acoustic_drift_ms" << last.delayMs - first.delayMs;
		return std::abs(last.delayMs - first.delayMs) <= 10;
	}
	return true;
}
} // namespace
} // namespace lmms

int main(int argc, char** argv)
{
	using namespace lmms;
	QCoreApplication app(argc, argv);
	const auto args = app.arguments();
	const bool playbackOnly = args.size() == 5 && args[1] == "--playback" && (args[4] == "SDL" || args[4] == "PortAudio");
	const bool micOnly = args.size() == 3 && args[1] == "--mic";
	const bool acoustic = args.size() == 4 && (args[1] == "--chirps" || args[1] == "--repeat" || args[1] == "--drift");
	if ((!micOnly && !acoustic && !playbackOnly) || args[2].isEmpty() || (!micOnly && args[3].isEmpty()))
	{
		qInfo() << "Use --mic <input>, --chirps|--repeat|--drift <input> <output>, or --playback <input> <output> SDL|PortAudio."
				<< "These tests access real audio hardware.";
		return 2;
	}
	QTemporaryDir temp;
	if (!temp.isValid()) { return 2; }
	auto config = ConfigManager::inst();
	config->loadConfigFile(temp.filePath("test.xml"));
	config->setWorkingDir(temp.path() + "/");
	config->setValue("audioengine", "audiodev", AudioSdl::name());
	config->setValue("audioengine", "mididev", MidiDummy::name());
	if (acoustic || playbackOnly) { config->setValue("audiosdl", "device", args[3]); }
	if (playbackOnly)
	{
		// Emulate an existing user's saved input without starting a recorder.
		config->setValue("audiosdl", "inputdevice", args[2]);
		if (args[4] == "PortAudio")
		{
#ifdef LMMS_HAVE_PORTAUDIO
			// WASAPI shared mode may reject the engine's default 44.1 kHz.
			lmms::detail::PortAudioInitializationGuard portAudio;
			for (int i = 0; i < Pa_GetDeviceCount(); ++i)
			{
				auto device = Pa_GetDeviceInfo(i);
				if (device && device->maxOutputChannels >= 2 && QString::fromUtf8(device->name) == args[3]
					&& Pa_GetHostApiInfo(device->hostApi)->type == paWASAPI)
				{
					config->setValue("audioengine", "samplerate", QString::number(qRound(device->defaultSampleRate)));
					break;
				}
			}
			config->setValue("audioengine", "audiodev", AudioPortAudio::name());
			config->setValue("audioportaudio", "backend", "Windows WASAPI");
			config->setValue("audioportaudio", "inputdevice", args[2]);
			config->setValue("audioportaudio", "inputchannels", "1");
			config->setValue("audioportaudio", "outputdevice", args[3]);
			config->setValue("audioportaudio", "outputchannels", "2");
#else
			return 2;
#endif
		}
	}
	Engine::init(false);
	auto sdl = dynamic_cast<AudioSdl*>(Engine::audioEngine()->audioDev());
	bool ok = sdl && !sdl->usedPlaybackFallback();
	if (playbackOnly)
	{
#ifdef LMMS_HAVE_PORTAUDIO
		if (args[4] == "PortAudio") { ok = dynamic_cast<AudioPortAudio*>(Engine::audioEngine()->audioDev()) != nullptr; }
#endif
		if (ok)
		{
			qInfo() << args[4] << Engine::audioEngine()->outputSampleRate()
					<< "Hz idle for two seconds. Check Windows microphone activity.";
			QThread::msleep(2000);
			auto song = Engine::getSong();
			song->clearProject();
			Track::create(Track::Type::Sample, song);
			song->playSong();
			qInfo() << "Silent playback for two seconds. Check Windows microphone activity.";
			QThread::msleep(2000);
			song->stop();
		}
		else { qWarning() << "Failed to open requested playback driver."; }
		Engine::destroy();
		return temp.remove() && ok ? 0 : 1;
	}
	if (ok && acoustic)
	{
		int found = 0;
		for (int i = 0; i < SDL_GetNumAudioDevices(0); ++i)
		{
			if (QString::fromUtf8(SDL_GetAudioDeviceName(i, 0)) == args[3]) { ++found; }
		}
		ok = found == 1;
	}
	qInfo() << "driver" << SDL_GetCurrentAudioDriver() << "output_rate" << Engine::audioEngine()->outputSampleRate()
			<< "buffer" << Engine::audioEngine()->framesPerAudioBuffer();
	if (!ok) { qWarning() << "Requested playback device unavailable or ambiguous. Test stopped."; }
	const int trials = args[1] == "--repeat" ? 10 : 1;
	std::vector<double> delays;
	for (int i = 0; i < trials && ok; ++i)
	{
		ok = runTrial(args[2], temp.path(), i % 2 ? 307 : 0, args[1] == "--drift" ? 300000 : 0, acoustic, delays);
	}
	if (ok && trials == 10)
	{
		std::sort(delays.begin(), delays.end());
		const int correction = qRound((delays[4] + delays[5]) / 2);
		const double tickMs = 1000. / 96.; // 120 BPM
		const double applied = qRound(correction / tickMs) * tickMs;
		const double spread = delays.back() - delays.front();
		const double blockMs = 1000. * Engine::audioEngine()->framesPerAudioBuffer() / Engine::audioEngine()->outputSampleRate();
		for (auto& delay : delays) { delay = std::abs(delay - applied); }
		std::sort(delays.begin(), delays.end());
		const double residual = (delays[4] + delays[5]) / 2;
		qInfo() << "correction_ms" << correction << "predicted_median_error_ms" << residual
				<< "spread_ms" << spread << "playback_block_ms" << blockMs;
		ok = residual <= 10 && spread <= blockMs;
	}
	Engine::destroy();
	if (!temp.remove()) { qWarning() << "Please remove temporary test folder" << temp.path(); return 1; }
	return ok ? 0 : 1;
}
