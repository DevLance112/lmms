// SPDX-License-Identifier: GPL-2.0-or-later
// Explicit, interactive hardware check. Never registered with CTest.
#include <QCoreApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QFile>
#include <QSet>
#include <QTemporaryDir>
#include <QThread>

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "AudioSdl.h"
#include "AudioPortAudio.h"
#include "ConfigManager.h"
#include "MidiDummy.h"
#include "SampleClip.h"
#include "SampleDecoder.h"
#include "Song.h"
#include "VocalMonitor.h"
#include "VocalRecorder.h"
#include "VocalRecordingDialog.h"
#include "VocalTiming.h"

namespace lmms {
namespace {
// Requires two distinct, explicitly named endpoints. The originals are never
// replayed and are removed with the test's temporary folder on every return.
int runPair(const QString& inputA, const QString& inputB, const QString& directory)
{
	auto song = Engine::getSong();
	song->clearProject();
	song->setTempo(120);
	VocalRecorder a, b;
	using Input = VocalRecorder::Input;
	if (!a.startPair(inputA, Input::Mix, directory, b, inputB, Input::Mix))
	{
		qWarning() << a.stop().error;
		return 1;
	}
	QElapsedTimer watch;
	watch.start();
	while (watch.elapsed() < 12000 && !a.interrupted() && !b.interrupted())
	{
		QCoreApplication::processEvents();
		QThread::msleep(10);
	}
	a.stopPair(b);
	const auto first = a.stop();
	const auto second = b.stop();
	const auto timing = VocalRecorder::pairTiming(first, second);
	qInfo() << "input_A_frames" << first.frames << "input_B_frames" << second.frames
		<< "start_skew_ms" << timing.startSkewMs << "duration_difference_ms" << timing.durationDeltaMs
		<< "estimated_drift_ms" << timing.driftMs << "drift_available" << timing.driftAvailable;
	if (first.path == second.path || !timing.available || !timing.driftAvailable) { return 1; }
	for (const auto* result : {&first, &second})
	{
		if (!result->error.isEmpty() || result->frames < 10 * VocalRecorder::SampleRate
			|| result->receivedFrames != static_cast<quint64>(result->frames) || result->rejectedFrames
			|| result->takes.size() != 1
			|| !SampleDecoder::decodeVocalTake(result->path, result->frames, VocalRecorder::SampleRate))
		{
			qWarning() << "Pair interrupted or invalid." << result->error;
			return 1;
		}
	}
	// The empty test project stays stopped and is never saved or played.
	if (addVocalPair(first, second, TimePos{307}, 50, 125) != 2) { return 1; }
	for (int i = 0; i < 2; ++i)
	{
		auto clip = dynamic_cast<SampleClip*>(song->tracks().at(i)->getClip(0));
		if (!clip || clip->startPosition().getTicks() != 307 || clip->startTimeOffset().getTicks() != (i ? -12 : -5)
			|| clip->sample().sampleSize() != static_cast<std::size_t>(i ? second.frames : first.frames)) { return 1; }
	}
	song->clearProject();
	qInfo() << "Paired tracks imported with independent non-destructive trims.";
	if (!timing.warning.isEmpty()) { qWarning() << timing.warning; return 1; }
	if (std::min(first.peak, second.peak) <= VocalRecorder::QuietPeak)
	{
		qWarning() << "At least one input was nearly silent.";
		return 3;
	}
	qInfo() << "Two independent files verified. Callback times exclude physical input latency.";
	return 0;
}

// Run the real transport with a silent arrangement. Do not monitor, replay,
// or print microphone samples. All WAVs belong to main's temporary directory.
int runLoops(const QString& mic, const QString& directory, bool split, AudioSdl* timingOutput, bool effects)
{
	constexpr int tick = 307;
	constexpr int loopTicks = 24;
	constexpr int passes = 10;
	constexpr int rate = VocalRecorder::SampleRate;
	constexpr int passFrames = rate / 4; // 24 ticks at 120 BPM.
	constexpr int target = passes * passFrames + passFrames / 2;
	const int channels = split ? 2 : 1;
	auto song = Engine::getSong();
	song->clearProject();
	song->metronome().setActive(false);
	song->setTempo(120);
	auto& timeline = song->getTimeline(Song::PlayMode::Song);
	timeline.setLoopPoints(tick, tick + loopTicks);
	timeline.setLoopEnabled(true);
	timeline.setTicks(tick, false);

	// Timing-only exercises the callback queue and rate conversion but never
	// mixes the microphone into the hardware output, even if Windows is unmuted.
	VocalMonitor timing(VocalRecorder::Input::Mix, false, VocalMonitor::Output::TimingOnly);
	std::vector<double> ages;
	VocalRecorder recorder;
	if (timingOutput)
	{
		QString error;
		if (effects && !timing.prepareReferenceEffects(error))
		{
			qWarning() << "Cannot prepare the silent effects probe." << error;
			return 1;
		}
		if (!timingOutput->startVocalMonitor(timing))
		{
			qWarning() << "Cannot attach the silent timing probe to the named output.";
			return 1;
		}
		recorder.setMonitor(&timing);
	}
	recorder.setLoop(passFrames);
	// start() checks that exactly one named endpoint matches, with no fallback.
	if (mic.isEmpty() || !recorder.start(mic, split ? VocalRecorder::Input::Split : VocalRecorder::Input::Mix, directory))
	{
		qWarning() << "Cannot start the named input. Check its exact name, format and permissions.";
		return 1;
	}
	int wraps = 0;
	QObject counter;
	const auto connection = QObject::connect(&timeline, &Timeline::positionJumped, &counter,
		[&] { ++wraps; }, Qt::QueuedConnection);
	std::array<QVector<float>, 2> live;
	QElapsedTimer timer;
	timer.start();
	song->playSong();
	while (timer.elapsed() < 4000 && recorder.frames() < target && !recorder.interrupted())
	{
		QCoreApplication::processEvents();
		if (timingOutput && timer.elapsed() > 250 && timing.delayMs() >= 0) { ages.push_back(timing.delayMs()); }
		if (live[0].isEmpty() && recorder.frames() >= passFrames * 5)
		{
			for (int c = 0; c < channels; ++c) { live[c] = recorder.preview(c); }
		}
		QThread::msleep(8);
	}
	// Neither the initial seek nor Stop's playhead reset counts as a wrap.
	QObject::disconnect(connection);
	QCoreApplication::sendPostedEvents(&counter);
	// Match the dialog's stop order. Once capture has stopped, leaving the
	// monitor running while decoding the WAVs creates a spurious underrun.
	const auto liveGaps = timing.dropouts();
	const auto processed = timing.effectFrames();
	const bool outputLost = timingOutput && timing.lostOutput();
	timing.setEnabled(false);
	song->stop();
	const auto result = recorder.stop();
	if (timingOutput) { timingOutput->stopVocalMonitor(timing); }
	qInfo() << "input_channels" << recorder.inputChannels() << "wav_rate" << rate
			<< "start_tick" << tick << "wraps" << wraps << "elapsed_ms" << timer.elapsed()
			<< "received" << result.receivedFrames << "accepted" << result.acceptedFrames
			<< "written" << result.frames << "rejected" << result.rejectedFrames
			<< "files" << result.takes.size() << "peak" << result.peak;
	const int tail = result.frames - passes * passFrames;
	if (!result.error.isEmpty() || wraps != passes || tail <= 0 || tail >= passFrames
		|| result.receivedFrames != result.acceptedFrames || result.rejectedFrames
		|| result.acceptedFrames != static_cast<quint64>(result.frames)
		|| result.takes.size() != (passes + 1) * channels || (split && recorder.inputChannels() != 2))
	{
		qWarning() << "Loop transport, capture totals or file count did not match ten passes plus a partial pass.";
		return 1;
	}

	std::array<std::vector<float>, 2> samples;
	QSet<QString> paths;
	for (int i = 0; i < result.takes.size(); ++i)
	{
		const auto& take = result.takes[i];
		const int pass = i / channels;
		const int channel = i % channels;
		const int expected = pass < passes ? passFrames : tail;
		const auto audio = SampleDecoder::decodeVocalTake(take.path, expected, rate);
		if (!audio || audio->sampleRate != rate || audio->data.size() != static_cast<std::size_t>(expected)
			|| take.frames != expected || take.pass != pass || take.channel != channel || paths.contains(take.path))
		{
			qWarning() << "Invalid loop WAV or take order at pass" << pass + 1 << "channel" << channel + 1;
			return 1;
		}
		paths.insert(take.path);
		for (const auto& frame : audio->data)
		{
			if (!std::isfinite(frame.left()) || frame.left() != frame.right()) { return 1; }
			samples[channel].push_back(frame.left());
		}
	}
	// A 250 ms boundary falls halfway through a 20 ms bin on odd passes.
	// Reconstruct the continuous preview from the independently decoded files.
	constexpr int binFrames = rate / 50;
	std::array<float, 2> peaks{};
	for (int c = 0; c < channels; ++c)
	{
		QVector<float> expected;
		float peak = 0;
		for (int i = 0; i < result.frames; ++i)
		{
			peak = std::max(peak, std::abs(samples[c][i]));
			peaks[c] = std::max(peaks[c], peak);
			if ((i + 1) % binFrames == 0) { expected.append(peak); peak = 0; }
		}
		if (recorder.preview(c) != expected || live[c].isEmpty() || live[c] != expected.mid(0, live[c].size()))
		{
			qWarning() << "Live waveform does not match the recorded frames on channel" << c + 1;
			return 1;
		}
	}
	if (result.peak != std::max(peaks[0], peaks[1])) { qWarning() << "Peak mismatch."; return 1; }
	qInfo() << "Loop structure and waveform passed. Frames per pass" << passFrames
			<< "tail_frames" << tail << "preview_bins_per_channel" << result.frames / binFrames;
	if (timingOutput)
	{
		if (outputLost || ages.size() < 20) { qWarning() << "Insufficient monitor timing data."; return 1; }
		std::sort(ages.begin(), ages.end());
		qInfo() << "silent_queue_median_ms" << ages[ages.size() / 2] << "p95_ms" << ages[ages.size() * 95 / 100]
				<< "monitor_gaps" << liveGaps << "excludes Windows and physical device delay";
		if (effects)
		{
			qInfo() << "silent_effect_frames" << processed;
			if (processed < 2u * Engine::audioEngine()->outputSampleRate()) { return 1; }
		}
		if (liveGaps) { return 1; }
	}
	if (peaks[0] <= VocalRecorder::QuietPeak || (split && peaks[1] <= VocalRecorder::QuietPeak))
	{
		qWarning() << "Signal check incomplete. At least one selected channel is nearly silent.";
		return 3;
	}
	if (split)
	{
		// Ask for distinct sources. Reject duplicated or inverted copies with
		// arbitrary gain. This is a smoke check, not a crosstalk measurement.
		double ll = 0, rr = 0, lr = 0;
		for (int i = 0; i < result.frames; ++i)
		{
			const double l = samples[0][i], r = samples[1][i];
			ll += l * l;
			rr += r * r;
			lr += l * r;
		}
		if (std::abs(lr) >= 0.995 * std::sqrt(ll * rr))
		{
			qWarning() << "Signal check incomplete. Feed two distinct signals into the left and right inputs.";
			return 3;
		}
	}
	qInfo() << "Signal check passed.";
	return 0;
}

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
	const bool timing = (args.size() == 4 || (args.size() == 5 && (args[4] == "256" || args[4] == "1024")))
		&& (args[1] == "--timing" || args[1] == "--timing-fx");
	const bool pair = args.size() == 4 && args[1] == "--pair";
	const bool loops = timing || (args.size() == 3 && (args[1] == "--loops" || args[1] == "--split"));
	const bool micOnly = args.size() == 3 && args[1] == "--mic";
	const bool acoustic = args.size() == 4 && (args[1] == "--chirps" || args[1] == "--repeat" || args[1] == "--drift");
	if ((!micOnly && !loops && !acoustic && !playbackOnly && !pair) || args[2].isEmpty()
		|| ((acoustic || playbackOnly || timing || pair) && args[3].isEmpty()))
	{
		qInfo() << "Use --mic|--loops|--split <input>, --timing|--timing-fx <input> <output> [256|1024], "
				   "--pair <inputA> <inputB>, "
				   "--chirps|--repeat|--drift <input> <output>, or --playback <input> <output> SDL|PortAudio."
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
	if (acoustic || playbackOnly || timing) { config->setValue("audiosdl", "device", args[3]); }
	if (timing && args.size() == 5) { config->setValue("audioengine", "framesperaudiobuffer", args[4]); }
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
	if (loops || pair)
	{
		const int status = !ok ? 1 : pair ? runPair(args[2], args[3], temp.path())
			: runLoops(args[2], temp.path(), args[1] == "--split", timing ? sdl : nullptr, args[1] == "--timing-fx");
		Engine::destroy();
		if (!temp.remove()) { qWarning() << "Cannot remove temporary recording folder" << temp.path(); return 1; }
		return status;
	}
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
