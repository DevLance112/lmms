# Direct vocal recording on Windows

The first milestone is one singer recording over a song, stopping, hearing the take in time and reopening it tomorrow. Start with **01–06**. A take that sounds fine once can still be missing from a saved project.

This is a research and test plan. **Reported** means someone observed a problem on an upstream branch. **Code** means a behavior is visible in the [unmodified source at 1fe6e87](https://github.com/LMMS/lmms/tree/1fe6e87832bfc8fd207c6442345515dd048bb7ca). **Probe** identifies a risk to test. The checks and numerical thresholds below are proposals. They do not certify this fork or imply that every old bug still exists.

## What this fork covers

Start with the [Windows recording guide](Windows-vocal-recording.md). All 15 CTest cases passed on Windows 11 x64, Release build with Qt 6.12.1 and SDL2 compatibility mode. These automated tests isolate the recorder from physical hardware. The [opt-in hardware check](../tests/VocalHardwareTest.cpp) ran separately on Windows WASAPI. Its USB microphone was physically muted. This allowed testing delivery and release, but left voice quality and acoustic timing unverified.

| Items | Evidence in this branch | Next investigation |
| --- | --- | --- |
| 01 · Microphone | Windows reported an active capture session during the take and no session after exit. [Device tests](../tests/VocalBufferTest.cpp) reject missing, ambiguous and invalid names. The dialog warns when even the peak stays below about −90 dBFS. | Check an unmuted voice, a busy device, permission denial and physical disconnect/reconnect. |
| 02 · Audio path | [Buffer tests](../tests/VocalBufferTest.cpp) checked the exact order of 646,464 numbered frames across a 275 ms writer stall, two ring wraps and an uneven tail. Overflow and malformed packets stop the take. The hardware run wrote every frame delivered to the callback. | Profile a large real session under disk contention. Driver loss before SDL's callback is outside the counters. |
| 03 · Transport | [Recorder tests](../tests/VocalRecorderTest.cpp) completed 100 rapid start/stop cycles, including immediate Stop, retry and handle checks. [Dialog tests](../tests/VocalRecordingDialogTest.cpp) exercised Space, repeated Stop, reentry, window close, an external export and project replacement. The interrupted take stayed on disk without adding a clip to a replacement song or an export in progress. | Exercise whole-app shutdown and transitions during startup and finalization. |
| 04 · Persistence | Two overlapping takes made before and after first save survived undo/redo, MMP and MMPZ Save As. Every decoded sample matched after both source WAVs were deleted and the bundled folder moved to a Unicode path. Missing sources leave the song unchanged. | Repeat with a separate Windows profile or machine. |
| 05 · Recovery | [Writer tests](../tests/VocalTakeWriterTest.cpp) recovered 53,255 synthetic frames after forced process termination. They also cover active-file refusal, torn headers, incomplete tails, failed writes and rename collisions. The dialog recovered a new clip without altering the partial file. Device loss was simulated. | Test real USB removal, sleep/resume, a full volume and power loss separately. A process kill cannot establish power-loss durability. |
| 06 · Timing | The dialog recognized an 81 ms simulated delay, retained the prior value on cancellation or poor matches and removed its preview. Ten offline renders verified correction at two positions. Live frame counts yielded a clock estimate only. | Repeat the chirp trials and five-minute acoustic test unmuted. Verify a shared interface separately. |
| 07–12 · Everyday use | [P1 results](#p1-results) cover channel selection, rates, retakes, keyboard operation, long takes and compatibility. | Finish the live and first-time user checks listed below. |
| 13, 14 | [P2 results](#p2-results) cover opt-in headphone monitoring, two isolated inputs on one interface, live waveforms and repeated loop takes. | Validate headphone sound and two physical sources on a shared interface. |
| 15, 16 | [P3 results](#p3-results) cover two independently clocked devices and live headphone effects copied from a mixer channel. | Check audible alignment on both devices and listen for headphone glitches in a busy project. |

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

### P1 results

The automated Windows tests use synthetic inputs. The short hardware check used a real USB microphone through SDL/WASAPI. Windows reported the physical mute was on. The test did not change Windows volume or mute settings.

| Item | What passed | What remains |
| --- | --- | --- |
| 07 · Channels | The physical endpoint reported one channel. In a short probe all 81,920 frames were saved at 48 kHz and none were rejected. The peak was about −135 dBFS and the app warned about silence. [Buffer tests](../tests/VocalBufferTest.cpp) cover mono, separate sides, inverted stereo and unsupported layouts. The [dialog test](../tests/VocalRecordingDialogTest.cpp) changed master volume while playing a different signal and checked every recorded sample. | Repeat with an audible voice and physical stereo/multichannel hardware. A Windows or SDL downmix before the exposed stream cannot be inspected here. |
| 08 · Rates | SDL converted ten seconds of 1 kHz mono at 44.1, 48 and 96 kHz to recorder WAVs. The [export matrix](../tests/WindowsVocalExport.py) crosses all three file and export rates, then reopens with a different engine rate. It checks pitch, level, duration, channel equality, the gap between clips, source integrity and identical decoded exports after reopening. | Hardware clock and analog distortion checks require an unmuted source and hardware supporting each rate. The recording format remains fixed at 48 kHz. |
| 09 · Transport | With looping off, takes start at the position when Start is pressed, even after moving the playhead in the setup dialog. Tests cover positions between beats, a retake earlier in the song, a start after the last clip, brief seek/loop/pause/tempo changes and rejecting automated tempo. P2 adds steady-tempo loop recording. | Recording across a variable tempo remains unsupported. |
| 10 · Visibility | The Song Editor distinguishes **Mic** and **Mic + song** from Piano Roll note capture. Tests at normal and 150% scale cover an unavailable saved mic, keyboard selection, Tab, Enter, Space, widget bounds, recording state and the resulting track. | Automated keyboard tests cannot establish whether a first-time singer finds everything independently. Try the short task below. |
| 11 · Long takes | All three accelerated benchmarks completed, including waveform rendering, save/reopen and every decoded sample. Tests reject oversized or inconsistent headers and compare the compact waveform to the original at normal and deep zoom. | The measurements below are from one machine. A continuous ten-minute vocal session with a busy arrangement is a separate check. |
| 12 · Existing projects | A baseline built at `1fe6e87` and the fork both played a factory drum and Triple Oscillator preset, then passed a moved project bundle check with the source removed. The standard Ubuntu build passed the eight non-recording tests. | These checks cover the bundled instruments and a small project set. They do not certify external VSTs or every historical project. |

### Long-take measurements

The [benchmark](../tests/VocalLongTakeTest.cpp) runs each length in a fresh process. It sends numbered 512-frame stereo packets through the real callback and file worker as fast as the buffer allows. It saves a mono float WAV, creates the track, draws its waveform 60 times at 1280 × 96, saves an MMPZ file and checks the reopened take frame by frame. CPU cost is process CPU time through Stop divided by simulated audio duration, expressed as a fraction of one core. This is an accelerated workload, so the percentages do not represent a real-time system CPU reading.

| Audio length | WAV bytes | Capture working set | CPU cost | Stop through import | Reload | Mean draw | Peak working set |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 30 s | 5,760,058 | 35.9 MiB | 0.156% | 67.2 ms | 21.1 ms | 0.95 ms | 52.5 MiB |
| 3 min | 34,560,058 | 36.0 MiB | 0.234% | 112.4 ms | 86.6 ms | 1.05 ms | 125.8 MiB |
| 10 min | 115,200,058 | 36.0 MiB | 0.206% | 243.7 ms | 225.2 ms | 0.81 ms | 330.9 MiB |

At ten minutes the writer stopped at frame 28,800,000 and the last marker survived. The first run with eager waveform generation peaked at 550.4 MiB. File-backed samples now share their source buffer and build full-resolution peaks only on deep zoom. That level can add 219.7 MiB for a ten-minute take. These figures are observations from the test computer, not guaranteed budgets for a loaded session.

### Compatibility and first use

The [playback test](../tests/VocalPlaybackTest.cpp) used the original factory drum and AnalogBell preset without microphone capture. Both builds reported sample and instrument peaks of 0.904809 and 0.594813. The non-Windows compatibility build used Ubuntu 24.04 x86-64, GCC 13.3, Qt 6.4.2, SDL 2.30 and PortAudio enabled, VST disabled and Release flags `-O0 -DNDEBUG`. It compiled without the Windows recording sources and ran with offscreen Qt and dummy audio.

The portable Windows executable passed all 18 rate checks. Across 36 ten-second clips the maximum duration error was 0.046 ms and the 1 kHz tones were within 0.001 Hz. The exported left and right samples matched exactly. No signal appeared in the silent control regions. Reopening at a different engine rate produced identical decoded exports for each source/output pair.

The baseline and fork each rendered an ordinary sample project and the factory `editing_note_volumes.mmp` tutorial three times at 44.1 kHz. The sample renders matched exactly. The MIDI tutorial had 680,192 frames per render, with the first and last audible frames at 260 and 626,619 using a 0.002 threshold. An initial strict peak comparison failed even between baseline runs. The oscillator output varied slightly between runs of both builds. The final timing and waveform comparison retained the exact start and end requirement and measured correlation above 0.9999 against the first baseline run.

For a first-use check, ask someone unfamiliar with the fork to open a disposable song, record one spoken line over the arrangement, locate and replay it, then repeat with the saved input disconnected. Observe whether they distinguish the microphone from MIDI, recognize the recording state and recover from a missing input without coaching. Do not retain a participant's recording without permission.

### Original P1 experiments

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

### P2 results

**13 · Monitoring and inputs.** The Windows SDL recorder splits the two inputs of a stereo interface into independent mono WAVs on a shared clock. The [monitor](../include/VocalMonitor.h) takes a separate copy of accepted input frames and mixes them only into the final SDL output. Each session starts with monitoring off. It requires a named, available playback device. Split mode puts each source in a different ear. A 100 Hz low-cut filter affects only the monitor. Losing the output disables the feed. This approach leaves the project mixer and exports independent of the live mic. It covers the two-source experiment in [the upstream request](https://github.com/LMMS/lmms/issues/8027) without implementing arbitrary mixer effects, mixer-channel arming or synchronization between independent USB devices.

- [Monitor tests](../tests/VocalMonitorTest.cpp) use separate 440 and 1297 Hz signals over a known backing, check the selected channels, gain, filter, mute, output loss and callback starvation, and verify that timing-only mode never changes the playback samples. [Buffer tests](../tests/VocalBufferTest.cpp) verify every recorded sample during monitor processing and a simulated monitor stall.
- Synthetic impulses at 48 kHz, replayed at 44.1 kHz, measured **35.31, 53.67 and 127.10 ms** of software delay for playback buffers of 256, 1024 and 4096 frames. At 48 kHz playback those delays were 32, 48 and 112 ms. The tests also cover 88.2, 96, 176.4 and 192 kHz playback. These are simulated sample timelines. Windows buffering, converters and headphone hardware are outside this test.

**14 · Waveforms and loop takes.** Each side publishes 20 ms peak bins. The dialog retains up to ten seconds, refreshes at most ten times per second and repaints from that snapshot on resize. A separate worker splits audio at cumulative rounded sample boundaries, including the tick-rounded correction only in the first file. Natural loop wraps still reset the playback engine. A manual seek or a change to the loop points ends the take. Manual Stop retains incomplete passes. Setting a pass count lets the callback stop at an exact frame even if the UI is busy.

- The [dialog test](../tests/VocalRecordingDialogTest.cpp) records separate left and right signals at tick 307, 120 BPM, with 24 ticks per pass and a one-tick lead-in. It compares timer and meter alone against the live waveform, resizes repeatedly, checks both rendered rows, toggles monitoring and compares every dry sample. Ten passes yield **120,500 frames per channel** spread over 20 WAVs. Pass ten plays by default. All earlier passes are muted. Tests undo and redo every clip, preserve the files and reopen the project.
- Fractional pass lengths, final partial passes, the file cap, invalid requests, a publication failure on one side and recovery of the partial file have separate tests. The session stops at ten minutes or 100 WAV files, matching the journal depth of one action per clip. This means at most 50 passes for two inputs. A long project can retain less earlier undo history.

**Windows hardware results.** The opt-in test ran the real song transport with an empty arrangement at tick 307. A named mono USB microphone supplied 48 kHz audio. The named integrated output ran at 44.1 kHz. Both endpoints were muted. Timing-only mode processed the monitor feed but skipped adding it to output. Both trials completed ten 12,000-frame passes and one 6,976-frame partial pass. The 132 complete preview bins matched the decoded WAVs in each trial. Windows showed an active microphone session during capture and none for the test process after exit. Temporary recordings were removed.

| Playback buffer | Received / written | Rejected | Monitor queue median / p95 | Live monitor gaps | Signal |
| --- | --- | --- | --- | --- | --- |
| 256 frames | 126,976 / 126,976 | 0 | 36.02 / 38.63 ms | 0 | Near −135 dBFS, exit 3 |
| 1024 frames | 126,976 / 126,976 | 0 | 43.59 / 44.97 ms | 0 | Near −135 dBFS, exit 3 |

These values sample the smoothed age of the oldest packet used in an output callback after 250 ms of warmup. They exclude acoustic and device delay. Early trials counted a gap at Stop on some runs. The monitor now starts with a three-packet reserve and the probe snapshots live counters before stopping input. Leaving the monitor running through WAV verification could count an underrun after the mic closed. The earlier runs cannot establish when those gaps occurred.

**Resize cost.** The Windows offscreen dialog test measured total process CPU time from Start through adding the tracks. Meter and waveform runs both kept exactly 120,500 frames per channel. These are short stress runs with repeated window layout changes, not a sustained CPU budget for a full song.

| Display scale | View | Resizes | Wall time | Process CPU time |
| --- | --- | --- | --- | --- |
| 100% | Meter | 81 | 2618 ms | 1078 ms |
| 100% | Meter and waveform | 80 | 2772 ms | 1328 ms |
| 150% | Meter | 78 | 2571 ms | 969 ms |
| 150% | Meter and waveform | 81 | 2766 ms | 1172 ms |

### Remaining live checks

With headphones connected, select their exact name and verify that a single voice is centered and that disabling the monitor silences it. Test an actual interface with the mic on the left and a second source on the right. Run the [split test](Windows-vocal-recording.md#optional-hardware-checks), audition each track alone, then listen through ten loop passes with monitoring on and off. Check timing against an audible reference at the first and last boundaries. A muted mono device cannot establish acoustic delay, channel separation through a physical interface, sound quality or feedback behavior.

## P3 results

The original plan ended at 14. This follow-up covers the two remaining needs from [the multiple-input and monitoring request](https://github.com/LMMS/lmms/issues/8027). See [recording with two devices](Windows-vocal-recording.md#record-two-devices-together) and [using mixer effects in headphones](Windows-vocal-recording.md#use-mixer-effects-in-headphones).

### 15. Independent inputs

**Question.** Can two Windows recording devices keep separate dry files when they start at different times, deliver different packet sizes or stop unexpectedly?

**Design.** The [recorder](../src/core/audio/VocalRecorder.cpp) validates two unique names against SDL's current input list. Both inputs open paused. A shared start flag admits packets only after both are running. Each input has a separate ring, writer, waveform, channel selection and optional delay correction. On a fault, the flag closes for both. Stop closes both inputs before waiting for the writers. Each file carries its A or B label through recovery. Input B is an explicit choice for each take. Monitoring follows A. Two-device mode uses one pass, with one mono track per device.

**Timing.** Different devices have independent clocks. Packet delivery times cannot establish physical sample alignment. The recorder reports the first callback difference and the difference in final WAV duration. With at least ten seconds of overlap and 100 packets on each side it also fits each stream's delivered audio time against the steady clock. A difference over 20 ms at startup, 25 ms in saved duration or 10 ms in estimated drift prompts an alignment check. These are warning thresholds. Neither file is padded, cut short or resampled to fit the other.

**Tests.** [Synthetic capture tests](../tests/VocalBufferTest.cpp) pushed 1,300 packets of 512 and 511 frames into independent rings. All 665,600 A samples and 664,300 B samples matched after decoding. The tests also checked duplicate and ambiguous names, startup rollback, a fault on B, recovery labels, repeated Stop and simulated clock drift. The [dialog test](../tests/VocalRecordingDialogTest.cpp) checked that the default device cannot be paired, the same name cannot be used twice and choosing Split blocks paired capture. A separate Windows probe rejected the same named USB mic twice before opening it. Differently named aliases of the same physical input cannot be detected reliably with SDL2.

The simulated five-minute case used two 512-frame streams, one 100 parts per million faster than the other, with alternating arrival jitter and a 40 ms delay on the last callback. The estimate tracked the expected 30 ms separation to within 0.1 ms. A short take reports packet and duration differences only. This simulation tests the estimator under known conditions and cannot certify the accuracy of a particular USB device.

The [paired import test](../tests/VocalRecorderTest.cpp) placed 48,000 and 46,789 frames on separate tracks at tick 307. At 120 BPM, corrections of 50 and 125 ms became five and twelve ticks of nondestructive trim. Track names, positions, trims and original sample counts survived undo, redo and reopening the compressed project. After removing A's test WAV, B still imported with its original correction.

### 16. Live headphone effects

**Question.** Can a singer hear the sound of a mixer rack without printing that sound into the recording, changing the mixer or leaving a delayed mic signal in the next export?

**Design.** The [monitor processor](../src/core/audio/VocalMonitorEffects.cpp) snapshots a selected channel's static effect controls at Start. It supports Amplifier, Bass Booster and ReverbSC in rack order, up to eight enabled effects. The callback processes a private copy after rendering the backing track. Wet levels apply before the monitor output limit. Mute clears private filter and reverb history. The monitor never feeds a project channel, and uses none of the channel's fader, routing or send state. The saved WAVs still come from the input writers. Racks containing other plug-ins, linked parameters, controllers or automation are outside this design and are rejected before capture.

**Native comparison.** The [playback test](../tests/VocalPlaybackTest.cpp) ran a stereo stimulus and its reverb tail through the native three-plug-in chain and the private processor. Maximum absolute sample difference was 2.24 × 10⁻⁸. The native rack settings and project modification flag were unchanged. The test deleted the source channel, checked monitor gain, muted and resumed into silence, and confirmed that timing-only mode left the playback samples unchanged. The dialog test rejected an empty rack before creating any recording.

**Physical stream.** Windows 11 x64, SDL WASAPI, a named mono USB input at 48 kHz and a named 44.1 kHz output. An explicit timing-only run exercised the actual callbacks with a reference Amplifier and ReverbSC chain. The output received no mic audio. Both endpoints stayed muted. Both runs completed ten passes plus a partial pass, verified the waveforms against the saved WAVs, released the microphone and removed the files. Both reported exit 3 because the input was near −135 dBFS.

| Playback buffer | Input frames received and saved | Rejected | Output frames processed with effects | Queue median / p95 | Gaps |
| --- | --- | --- | --- | --- | --- |
| 256 | 126,976 | 0 | 115,179 | 35.91 / 38.29 ms | 0 |
| 1024 | 126,464 | 0 | 114,369 | 51.11 / 52.91 ms | 0 |

The monitor and recorder use different rates and start times. Their frame totals should differ. Queue times exclude converters, Windows output buffering and acoustic delay. Listening through headphones, assessing room bleed and checking real singing still require an audible source.

## Evidence to collect

Use synthetic signals first. For hardware validation, test Windows 11 x64 and each additional supported Windows version. Cover a built-in mic, USB mic and two-input interface, using small and large supported playback buffers. Record a result per configuration, including failures and unsupported combinations.

| Item | Build and Windows version | Input / output and driver | Rates, channels, buffer | Expected vs observed | Evidence | Verdict |
| --- | --- | --- | --- | --- | --- | --- |
| 06 | Windows 11 x64 Release | Physically muted USB mic and separate speakers, SDL WASAPI | 48 kHz mono take, 44.1 kHz playback, 256 frames | Expected six markers. Matched zero. | +3.57 ms per five minutes from capture frame count versus song timeline | Acoustic delay and drift unresolved |

Keep test tones, logs and project fixtures separate from personal vocals. Re-run 01–06 after changing device setup, buffering, transport or sample persistence. Keep each change independently reviewable, following [the original contributor’s retrospective](https://github.com/LMMS/lmms/pull/5990#issuecomment-2144018089).
