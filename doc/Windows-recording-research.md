# Direct vocal recording on Windows

The first milestone is one singer recording over a song, stopping, hearing the take in time and reopening it tomorrow. Start with **01–06**. A take that sounds fine once can still be missing from a saved project.

This is a research and test plan. **Reported** means someone observed a problem on an upstream branch. **Code** means a behavior is visible in the [unmodified source at 1fe6e87](https://github.com/LMMS/lmms/tree/1fe6e87832bfc8fd207c6442345515dd048bb7ca). **Probe** identifies a risk to test. The checks and numerical thresholds below are proposals. They do not certify this fork or imply that every old bug still exists.

## What this fork covers

Start with the [Windows recording guide](Windows-vocal-recording.md). All 12 CTest suites passed on Windows 11 x64, Release build with Qt 6.12.1 and SDL2 compatibility mode. These automated tests isolate the recorder from physical hardware. The [opt-in hardware check](../tests/VocalHardwareTest.cpp) ran separately on Windows WASAPI. Its USB microphone was physically muted. This allowed testing delivery and release, but left voice quality and acoustic timing unverified.

| Items | Evidence in this branch | Next investigation |
| --- | --- | --- |
| 01 · Microphone | Windows reported an active capture session during the take and no session after exit. [Device tests](../tests/VocalBufferTest.cpp) reject missing, ambiguous and invalid names. The dialog warns when even the peak stays below about −90 dBFS. | Check an unmuted voice, a busy device, permission denial and physical disconnect/reconnect. |
| 02 · Audio path | [Buffer tests](../tests/VocalBufferTest.cpp) checked the exact order of 646,464 numbered frames across a 275 ms writer stall, two ring wraps and an uneven tail. Overflow and malformed packets stop the take. The hardware run wrote every frame delivered to the callback. | Profile a large real session under disk contention. Driver loss before SDL's callback is outside the counters. |
| 03 · Transport | [Recorder tests](../tests/VocalRecorderTest.cpp) completed 100 rapid start/stop cycles, including immediate Stop, retry and handle checks. [Dialog tests](../tests/VocalRecordingDialogTest.cpp) exercised Space, repeated Stop, reentry, window close, an external export and project replacement. The interrupted take stayed on disk without adding a clip to a replacement song or an export in progress. | Exercise whole-app shutdown and transitions during startup and finalization. |
| 04 · Persistence | Two overlapping takes made before and after first save survived undo/redo, MMP and MMPZ Save As. Every decoded sample matched after both source WAVs were deleted and the bundled folder moved to a Unicode path. Missing sources leave the song unchanged. | Repeat with a separate Windows profile or machine. |
| 05 · Recovery | [Writer tests](../tests/VocalTakeWriterTest.cpp) recovered 53,255 synthetic frames after forced process termination. They also cover active-file refusal, torn headers, incomplete tails, failed writes and rename collisions. The dialog recovered a new clip without altering the partial file. Device loss was simulated. | Test real USB removal, sleep/resume, a full volume and power loss separately. A process kill cannot establish power-loss durability. |
| 06 · Timing | The dialog recognized an 81 ms simulated delay, retained the prior value on cancellation or poor matches and removed its preview. Ten offline renders verified correction at two positions. Live frame counts yielded a clock estimate only. | Repeat the chirp trials and five-minute acoustic test unmuted. Verify a shared interface separately. |
| 11, 12 | A take is limited to ten minutes and is added to the project after Stop. | Profile the full ten minutes and render representative projects before and after the change. |
| 13, 14 | Deferred features include monitoring, separate simultaneous inputs and repeated loop takes. | Establish a stable timing baseline first. |

### Results for this Windows build

- **Idle and playback.** With the USB input configured, sampled Windows audio sessions showed no capture by the test process during two seconds idle followed by two seconds of silent playback on each driver. SDL used 44.1 kHz. PortAudio WASAPI rejected 44.1 kHz on this output and passed at its reported native 48 kHz. Only SDL supports the vocal recording dialog's capture path.
- **Physical stream.** Separate USB input and integrated speaker output, 48 kHz mono WAV, 44.1 kHz LMMS playback, 256-frame playback buffer. During 302.466 seconds including the marker margins, the recorder received and saved 14,517,248 frames, with zero rejected. At 300.011 seconds it had saved 14,400,000 frames. A linear fit of written-frame time minus song-timeline time estimated +3.57 ms per five minutes. This estimate includes scheduling and buffering. The muted endpoint peaked near −135 dBFS. Neither group of chirps matched, so the acoustic check failed and no calibration was applied. The test removed its temporary recordings.
- **Offline correction.** At 120 BPM a 50 ms delay rounds to five ticks of trim. Ten stereo renders alternated start ticks 0 and 307, using three synthetic markers per take delayed by 50 ms in a 48 kHz mono source. The median absolute offset across the 30 rendered markers was 2.04 ms and the range was 0.023 ms. These figures describe clip playback and rounding only.
- **Offline pitch and duration.** A one-second 440 Hz mono WAV at tick 48 rendered at 44.1 kHz with a 440 Hz peak. The signal above 0.002 amplitude spanned 0.50002 to 1.49998 seconds. The two channels agreed within 0.001.
- **Startup timing.** One synthetic dialog run missed the exact 81 ms expectation. Four immediate diagnostic repeats measured 81 ms. The recorder now opens and flushes the destination before opening the microphone, removing file startup time from the interval between device open and unpause. The physical stream results above predate this sequencing change. Repeat the live test with the mic unmuted before relying on calibration.

## What upstream learned

- The [2014 recording request](https://github.com/LMMS/lmms/issues/1297) led to several attempts. [#3947](https://github.com/LMMS/lmms/pull/3947), [#4531](https://github.com/LMMS/lmms/pull/4531) and [#4994](https://github.com/LMMS/lmms/pull/4994) combined input, audio processing, clip edits and live drawing. [Reviewers](https://github.com/LMMS/lmms/pull/4994#issuecomment-730911883) found that live waveform updates added threading and stability problems.
- [#5990](https://github.com/LMMS/lmms/pull/5990) narrowed the work. Its [continuation #7786](https://github.com/LMMS/lmms/pull/7786) remains a draft. Its four headline issues were a dead Record button, saving samples, JACK input and locking in the capture path. [#7899](https://github.com/LMMS/lmms/pull/7899) removed a redundant control on the feature branch. [#7567](https://github.com/LMMS/lmms/pull/7567) added JACK capture to mainline. Neither change provides the complete Windows recording workflow.
- [#7903](https://github.com/LMMS/lmms/pull/7903) explores a ring buffer, [#7627](https://github.com/LMMS/lmms/pull/7627) exports sample data and [#7538](https://github.com/LMMS/lmms/pull/7538) explores storage. Review and test each separately. The [experimental recorder #8074](https://github.com/LMMS/lmms/pull/8074) targets Linux ALSA.

## P0 — Protect the recording and the project

### 01. Can a Windows user select a working microphone and release it afterwards?

**Reported** — [A Windows tester had disabled controls](https://github.com/LMMS/lmms/pull/5990#issuecomment-1220150443) with an armed clip. [#7520](https://github.com/LMMS/lmms/issues/7520) describes microphone use while idle. **Code** — [SDL](https://github.com/LMMS/lmms/blob/1fe6e87832bfc8fd207c6442345515dd048bb7ca/src/core/audio/AudioSdl.cpp#L95-L135) opens input at startup and may fall back to the default. [PortAudio](https://github.com/LMMS/lmms/blob/1fe6e87832bfc8fd207c6442345515dd048bb7ca/src/core/audio/AudioPortAudio.cpp#L149-L201) can open a configured input while its callback ignores the data.

- **Experiment** — Inspect Windows microphone activity before launch, at idle, during playback, during a take and after Stop. Repeat with each playback driver, a missing selected mic, a busy device and [desktop microphone permission](https://support.microsoft.com/en-us/windows/privacy/turn-on-app-permissions-for-your-microphone-in-windows) denied. Distinguish any existing playback-driver access from the recorder's own stream.
- **Pass** — Only explicit recording or monitoring activates input. The UI identifies the source. Missing or denied input produces a useful reason and leaves playback usable. An explicitly selected device never silently changes. Stop releases capture and retry works.

### 02. Can the audio path keep up without blocking or dropping frames?

**Code** — [AudioEngine::pushInputFrames](https://github.com/LMMS/lmms/blob/1fe6e87832bfc8fd207c6442345515dd048bb7ca/src/core/AudioEngine.cpp#L172-L197) takes a model lock and can allocate. [#7903 review](https://github.com/LMMS/lmms/pull/7903#discussion_r2116575539) also identified the danger of subtracting unsigned frame counts at capacity.

- **Experiment** — Feed numbered frames in variable blocks, including empty, exactly full, oversized and wraparound cases. Stall the consumer for 250 ms and then beyond capacity. Profile callbacks under heavy playback and disk load. Count received, written and rejected frames separately.
- **Pass** — No waiting for the UI, disk I/O, model lock or allocation in a real-time callback. All accepted frames appear once, in order, including the last partial block. No arithmetic wrap or out-of-bounds access. Overload is detected and reported, with a usable partial take where possible.

### 03. Does Stop always finish one take, even when the song changes?

**Reported** — [Repeated resizing caused multiple writers and hangs](https://github.com/LMMS/lmms/pull/3947#issuecomment-387741180). [A previous SDL shutdown investigation](https://github.com/LMMS/lmms/pull/6070) considered capture callback timing.

- **Experiment** — Run 100 rapid start/stop cycles. Double-click Record, press Space and Stop together, stop before the first packet, resize or delete tracks, switch songs, close LMMS and start export while capturing. Test each action during startup and finalization too.
- **Pass** — Exactly one writer and at most one new clip per take. Unsupported transitions are blocked or finish safely. No empty clip, stale callback, cross-project insertion, hang, retained device or rising handle count. The old song and previous takes survive.

### 04. Will the take survive saving and moving the project?

**Reported** — [Embedded audio enlarged project files](https://github.com/LMMS/lmms/pull/5990#issuecomment-2233885139). [Save with resources failed](https://github.com/LMMS/lmms/pull/7786#discussion_r2159148072) because the clip had no source file. [Export and reload raced](https://github.com/LMMS/lmms/pull/7627#issuecomment-2571262458).

- **Experiment** — Record before and after the first project save. Make two takes at the same position. Save as MMP and MMPZ, reopen, undo/redo, then save with resources. Move only the bundled folder to a clean Windows profile with spaces and non-ASCII characters in the path. Render the vocal solo.
- **Pass** — Each completed take has a unique, closed, decodable file before the clip references it. Ordinary saves reopen with the source present. The moved bundle works without the original files. Compare decoded frame counts and sample values. Existing takes are unchanged. No large embedded recording payload or failed resource copy.

### 05. What survives a lost device, failed write or crash?

**Probe** — Upstream discussed [crash loss between saves](https://github.com/LMMS/lmms/pull/5990#issuecomment-2569892285). Microsoft documents [device invalidation](https://learn.microsoft.com/en-us/windows/win32/coreaudio/recovering-from-an-invalid-device-error) and [capture packet flags](https://learn.microsoft.com/en-us/windows/win32/api/audioclient/nf-audioclient-iaudiocaptureclient-getbuffer) for WASAPI.

- **Experiment** — In a disposable project, unplug USB mid-word, change the default input, suspend/resume and simulate permission loss, short writes, disk full, failed final rename and forced shutdown. For WASAPI, inject valid silence, discontinuities and bad timestamps separately.
- **Pass** — Valid silence retains duration. Data loss is visible. No silent source switch or false success. Earlier files remain intact. Every salvageable take has a discoverable path and a tested recovery method. Measure how many seconds are lost after a crash and whether retry needs a restart.

### 06. Is a vocal on the beat at both ends of a take?

**Reported** — [A timing report](https://github.com/LMMS/lmms/pull/5990#issuecomment-2185308543) used human tapping. [A reviewer proposed recording the click itself](https://github.com/LMMS/lmms/pull/5990#issuecomment-2198740423). [Older tests](https://github.com/LMMS/lmms/pull/3947) also lost part of the ending.

- **Experiment** — Route a known click track through a suitable loopback input. Record at bar 1 and from a nonzero playhead ten times. Include markers near both ends. Test one shared interface and a USB mic with a separate output clock. Match the rapid click peaks in the soloed render against the source. Compute offset in ms as `1000 × (observed frame − expected frame) / sample rate`. Compare the first and last offsets over five minutes, or the supported take limit if shorter.
- **Pass** — After calibration, target median absolute offset at most 10 ms, run-to-run spread at most one playback block, and drift at most 10 ms per five minutes. Preserve first and last markers. Check [tick rounding](https://github.com/LMMS/lmms/blob/1fe6e87832bfc8fd207c6442345515dd048bb7ca/src/core/SampleClip.cpp#L255-L290) separately. A constant offset may need compensation. A growing error calls for clock or rate investigation.

## P1 — Verify everyday use

| Item and evidence | Experiment | Pass condition |
| --- | --- | --- |
| **07. Mono and channel selection.** [Left-only audio](https://github.com/LMMS/lmms/pull/5990#issuecomment-2185308543) and [multi-input requests](https://github.com/LMMS/lmms/pull/5990#issuecomment-2555618242). | Feed a test tone on the left, then right, then a true mono mic. Try inverted stereo and a multichannel interface. Change master volume while recording. | A selected mono source plays centered at consistent gain. No accidental channel mix, phase cancellation, playback bleed or change in the recorded level from the master fader. Unsupported layouts are explained. |
| **08. Sample rate and playback.** [Wrong pitch](https://github.com/LMMS/lmms/pull/3947#issuecomment-398212328) and [high-rate distortion](https://github.com/LMMS/lmms/pull/3947#issuecomment-392239246). | Feed a 1 kHz tone for 10 seconds. Cross 44.1 and 48 kHz input/output, then try 96 kHz if available. Reopen and export at another rate. | Correct file header and duration, tone within 1 Hz. Source data unchanged after changing project settings. Unsupported formats fail before recording. |
| **09. Start position and repeats.** [Stale offsets](https://github.com/LMMS/lmms/pull/3947#issuecomment-343935100) and [loop failures](https://github.com/LMMS/lmms/pull/3947#issuecomment-343685834). | Start between beats. Retake at an earlier bar. Try enabled loops, seeking, tempo automation, end of song and playback beyond the last clip. | Each take starts at the intended position. Prior takes remain available. Unsupported operations are clearly disabled or safely terminate the take. No unexpected restart or overwrite. |
| **10. Visibility.** [Discoverability and inactive buttons](https://github.com/LMMS/lmms/pull/5990#issuecomment-841828782). | Ask a new user to capture and replay one line. Repeat with no usable input. Check keyboard navigation and 150% display scaling. | The user can distinguish MIDI from microphone capture, see when recording starts and ends, find the take and understand any failure. |
| **11. Long takes.** [Waveform CPU growth](https://github.com/LMMS/lmms/pull/3947#issuecomment-392239246). **Code** — [Decoding](https://github.com/LMMS/lmms/blob/1fe6e87832bfc8fd207c6442345515dd048bb7ca/src/core/SampleDecoder.cpp#L61-L95) can hold mono and stereo copies simultaneously. | Measure CPU, working set, disk growth and Stop-to-playable time at 30 seconds, 3 minutes and the supported limit. Try a synthetic oversized WAV header. | Capture memory stays bounded. Stop, reload and waveform painting stay within the measured budget. Document limits and stop cleanly before file-size or memory exhaustion. |
| **12. Existing projects.** [Preview and waveform regressions](https://github.com/LMMS/lmms/pull/4531). | Compare old projects and factory previews on the baseline and fork. Test MIDI, sample playback, preset previews, export and Save with resources without ever recording. | No new input requirement, broken previews, missing samples, changed timing or silent export. Build without Windows capture on another platform. |

## P2 — Expand after a reliable single vocal

- **13. Monitoring and multiple inputs.** [#8027](https://github.com/LMMS/lmms/issues/8027) requests concurrent sources and mixer monitoring. Route two distinctive test signals through headphones. Verify isolated takes, explicit opt-in monitoring, no recording of the backing track and a measured monitoring delay. Keep dry recording independent of monitoring effects.
- **14. Live waveforms and loop takes.** [#4531](https://github.com/LMMS/lmms/pull/4531) reported display corruption when resizing. Compare an elapsed timer and level meter with a throttled preview. Resize while recording ten loops. Require one recoverable take per pass, stable CPU usage, correct undo and no change in recorded frame counts.

## Evidence to collect

Use synthetic signals first. For hardware validation, test Windows 11 x64 and each additional supported Windows version. Cover a built-in mic, USB mic and two-input interface, using small and large supported playback buffers. Record a result per configuration, including failures and unsupported combinations.

| Item | Build and Windows version | Input / output and driver | Rates, channels, buffer | Expected vs observed | Evidence | Verdict |
| --- | --- | --- | --- | --- | --- | --- |
| 06 | Windows 11 x64 Release | Physically muted USB mic and separate speakers, SDL WASAPI | 48 kHz mono take, 44.1 kHz playback, 256 frames | Expected six markers. Matched zero. | +3.57 ms per five minutes from capture frame count versus song timeline | Acoustic delay and drift unresolved |

Keep test tones, logs and project fixtures separate from personal vocals. Re-run 01–06 after changing device setup, buffering, transport or sample persistence. Keep each change independently reviewable, following [the original contributor’s retrospective](https://github.com/LMMS/lmms/pull/5990#issuecomment-2144018089).
