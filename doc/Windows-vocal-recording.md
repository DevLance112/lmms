# Record a vocal take on Windows

This experimental fork adds microphone recording to the Song Editor in Windows builds with SDL2. It uses a new file-backed sample track for each take. Try a short take in a copy of a project before a full session.

## First take

1. In **Edit → Settings → Audio**, select **SDL (Simple DirectMedia Layer)**. Restart LMMS if you changed the audio interface. Choose your headphones for playback. Check that Windows permits desktop apps to use the microphone.
2. Stop playback. For one take, turn off loop points and place the Song Editor playhead where the vocal should begin. Leave a bar of music to count yourself in. For repeated takes, set a loop and see [Loop takes](#loop-takes).
3. In the Song Editor toolbar, choose **Mic + song** (**Ctrl+Shift+R**) to sing over the arrangement or **Mic** (**Ctrl+Alt+R**) to record your voice alone. The shortcuts work within the Song Editor. The Piano Roll's recording buttons capture notes.
4. Select your microphone and check the WAV folder. Tab moves from microphone to input channel. Choose **Mono mix** for a USB mono mic. If only one input on a stereo interface is connected, select **Left only** or **Right only** to keep its full level. For a read-only or network project, use **Browse** to select a writable local folder.
5. Click **Start recording** or press **Enter**. Check the meter and waveform. If they stay near silence for the first second, check the physical mute switch and input channel. Some muted microphones still deliver tiny nonzero samples. Reduce the interface gain if it clips.
6. Click **Stop and keep take** or press **Space**. Closing the active dialog or pressing Escape also finishes the take. The completion message names the new track at the bottom of the Song Editor. Put the playhead at the take's beginning, press **Space** to listen and save the project. Mute an earlier take before recording another if you want it out of the backing mix.

### Choosing a channel

- A mono microphone records at full level. Selecting **Right only** on a detected mono device gives an error because that channel does not exist.
- For two sources such as a vocal mic and a guitar on the same interface, select the stereo input and **Split left and right into two tracks**. The left and right sides each get a full-level mono WAV. Both tracks play centered after recording. Pan them as desired in the song. Split requires two channels reported by the driver. For two separate devices, use the following procedure.
- On a stereo input, **Mono mix** averages left and right. Opposite polarity can cancel a voice. LMMS warns if the channels nearly cancel or the selected input misses the side with signal. Stop, select the connected side and record again. Existing recordings stay unchanged.
- LMMS checks the layout SDL reports and rejects inputs with more than two channels. If Windows exposes a pre-mixed input, select a mono or stereo endpoint in your interface settings. The app cannot recover channels mixed together by a driver.
- Changing the LMMS master volume affects playback only. The mic can still pick up speakers in the room. Use headphones and check the meter.

## Record two devices together

This experimental mode creates two independent mono tracks. If you need accurate stereo timing or repeated loop passes, use two inputs on one interface with **Split** instead.

1. Stop playback and turn off the song loop. Open **Mic** or **Mic + song**. Choose input A by name. Choose **Mono mix**, **Left only** or **Right only** for that device.
2. Set **Second input** to a different named recording device. Choose its channel under **Input B**. Start is unavailable when A is the Windows default or the same device as B. Some drivers expose one physical device under several names. Verify each source on the meters.
3. For **Mic + song**, enter a separate correction for each device if known. **Measure delay** checks A and **Measure B…** checks B. Each plays chirps after confirmation. Use headphones again before recording. Monitoring follows A only.
4. Click **Start recording**. Both inputs must open successfully before the recorder accepts either signal. Watch the A and B meters. Press **Space** to keep both. A device error ends both recordings and keeps usable audio. The WAV and recovery filenames include **-A-** or **-B-**. Undo removes one clip at a time and leaves both files on disk.

Each device has its own clock. Record a clap near the beginning and end to check alignment before using a long take. LMMS compares packet arrival times and file lengths, and estimates relative clock drift on takes of at least ten seconds. These are delivery estimates. Hardware latency can differ even when the numbers match. Adjust the clips after listening. The recorder never pads or stretches a file to hide a difference. Input B starts off every time you reopen the dialog.

## Headphone monitoring

Software monitoring starts **off** each time you open the recorder. If your interface offers direct monitoring, that usually gives the shortest delay. Use only one monitoring path to avoid hearing an echo.

1. Connect headphones and select that output **by name** in the SDL audio settings. Restart LMMS. The recorder disables monitoring on the Windows default, ambiguous or fallback output. Verify the displayed output yourself. LMMS cannot tell whether a named output feeds speakers or headphones.
2. With the headphones at a comfortable level, check **Monitor in headphones** before Start. Keep speakers off to avoid feedback. Split mode sends left and right to their respective ears. The other input choices play centered. The monitor signal is mixed into playback after the master fader with a maximum contribution of −18 dBFS. The master fader does not mute the monitor.
3. Optionally check **Cut lows (100 Hz)** before recording. This reduces low frequencies in the headphones. The recorded WAVs always contain the original selected input. The backing, filter and monitor level stay out of the files. A microphone can still pick up sound in the room.
4. Uncheck the monitor to silence it immediately while continuing the take. If enabled at Start, you can switch it back on during the same take. Output loss disables monitoring. Check the dry recording if either device disconnects.

**Monitor queue** shows the smoothed time from receiving an input packet to mixing it in the playback callback. Windows, converters and headphone hardware add more delay. Do not enter this number as recording compensation. A monitor gap means the headphone feed had an interruption. Captured audio has its own buffer and separate warnings.

### Use mixer effects in headphones

Set up a mixer channel with **Amplifier**, **Bass Booster**, **ReverbSC** or a combination of these. Enable the effects rack. In the recording dialog, check **Monitor in headphones** and choose that channel under **Headphone FX**. At Start, the monitor copies the effect settings into a separate processor. It uses the rack order and wet levels. The channel fader, mute and sends are independent. This keeps monitoring out of the project mix, exports and recorded WAVs.

Use up to eight enabled effects. Racks with other plug-ins, linked controls, controllers or automation are unsupported. If the recorder reports a problem before Start, choose **No mixer effects** or set up a supported channel. Changing the mixer later does not change a running monitor. Muting the monitor clears its reverb tail.

## Loop takes

1. In the Song Editor, set loop points and enable looping. Choose **Mic + song**. Recording begins at the left marker even if the playhead is elsewhere. Use a steady tempo and a loop between 250 ms and ten minutes. For latency measurement in Split mode, measure the connected side first and then choose Split.
2. Leave **Loop passes** at **Until I press Stop**, or set a pass count for an exact finish. Watch the counter. Each completed pass is saved immediately, with a pass number in the filename and an L or R tag for Split. The waveform displays up to ten seconds of input peaks, with separate rows for Split. Turn **Show live waveform** off for the timer and meter alone.
3. Press **Space** to keep all passes, including the last partial one. After Stop, every pass starts at the same position on a new track. The last complete pass plays. Other passes are muted so they do not sum together. If the first pass is incomplete, it plays. Mute and unmute tracks to audition different takes.

The limit is ten minutes **total** or 100 mono passes (50 stereo pairs), whichever comes first. For a consistently late mic, correction adds a lead-in to the first WAV and trims that clip once. Later WAVs follow the corrected boundaries. This assumes a steady device clock. Check alignment by ear before editing a long performance. Changing loop settings, seeking or pausing during an accompanied take ends recording and preserves the audio already captured.

## Files and recovery

- Each take is a separate 48 kHz, 32-bit float mono WAV. The default folder is **Recordings** next to a saved project, or **Recordings** under the LMMS user samples folder for a new song. The file remains there after a normal Save As. Removing a clip leaves its WAV on disk.
- Undo removes the most recent vocal clip from its track and preserves the WAV. Redo restores the clip. To move a song, use **Save As Project Bundle (with resources)** and copy the resulting folder. An ordinary project references the WAV. Keep the referenced files in place.
- The writer uses a unique temporary file and publishes a WAV after closing the data and finalizing its header. A stopped or overloaded recording can produce a shorter take. Check any warning and listen through the end.
- If the app crashes or cannot rename the file, place the playhead at the intended start, open **Record vocals → Recover take…** and choose the `Vocal-*.part` from the recording folder. Stop any running recorder first. LMMS validates the header, copies complete frames into a new WAV beside the original, and adds a track without applying a trim. The original stays in place. If the folder is read-only or full, copy the file to a writable folder first.
- The recorder asks Windows to flush data to storage about once per second. Incomplete frames, damaged headers and audio still in memory at a crash may be lost. If a project is replaced during a take, look for the saved WAV in the original folder. The new song will not receive that take.

## Timing and current limits

- In **Record vocals with song**, use **Measure delay…** with the microphone near the speakers at a comfortable volume. After confirmation LMMS plays three quiet chirps, records about 2.5 seconds and removes the test recording. It offers a correction only for three consistent matches. Speaker distance and room reflections affect the estimate. Switch back to headphones for singing. Remeasure if the playback path changes.
- **Latency correction** advances a consistently late voice by trimming the beginning of the clip. The WAV stays intact. You can also enter a measured delay in milliseconds. Correction rounds to a song tick and is ignored if it would remove the entire take. After an accompanied take, LMMS remembers the last correction for an explicitly named input and output. Select both by name to enable reuse. Windows defaults can change, so they start at zero.
- **Mic + song** needs a steady tempo with tempo automation and tempo controllers disabled. **Mic** records once at the playhead without playback, even if loop points are enabled. With looping off, both modes use the position at Start, including between beats and after the last clip. Hardware latency and drift require [loopback testing](Windows-recording-research.md#06-is-a-vocal-on-the-beat-at-both-ends-of-a-take).
- A take stops at ten minutes. One full take needs about 110 MiB for its WAV. An isolated ten-minute test peaked near 331 MiB for the process at normal zoom. Extreme zoom can allocate another 220 MiB to display every sample. Large projects and additional takes need more memory. Start a new take for longer sessions.
- Recording uses SDL input and playback. In this Windows build, SDL and PortAudio leave the microphone closed during ordinary playback. Monitoring is available only during recording. The recorder does not support arbitrary mixer plug-ins, punch-in, continuous drift correction or recording into existing clips. The dialog blocks editing and seeking until Stop. Split and two-device recording each use twice the mono disk space and can roughly double the memory used for new samples.
- A missing named input should be selected again explicitly. Some Windows drivers can substitute silence or reroute the system default after a disconnect. Check the meter and verify the result after any device change.

## Build and test

Use the [LMMS build guide](https://github.com/LMMS/lmms/wiki/Compiling) and initialize submodules. A native x64 build can use the following commands from an MSYS2 UCRT64 shell in the repository. The optional 32-bit VST bridge is disabled in this example.

```sh
git submodule update --init --recursive
pacman -S --needed git make perl perl-xml-parser perl-List-MoreUtils \
  mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,pkgconf,qt6-base,qt6-svg,fftw,fltk,fluidsynth,libgig,libsamplerate,libsndfile,lilv,lv2,portaudio,sdl2-compat,stk}
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DWANT_QT6=ON -DWANT_SDL=ON -DWANT_VST_32=OFF -DBUILD_TESTING=ON \
  -DCMAKE_INSTALL_PREFIX="$PWD/target"
cmake --build build --parallel 8
QT_QPA_PLATFORM=offscreen ctest --test-dir build -R Vocal --output-on-failure
cmake --install build
```

Run from the build environment so its Qt plugins and runtime DLLs are available. When deploying outside MSYS2, include the Qt Windows platform plugin and runtime dependencies. The SDL2 compatibility package also needs `SDL3.dll` beside `SDL2.dll`. For an isolated local copy, place `portable_mode.txt` beside the installed `lmms.exe` before the first launch.

### Optional software checks

The Windows tests include the dialog at normal and 150% scaling, device format checks, transport interruptions, waveform comparisons and factory previews. The preview test uses its own isolated host in the test build. Leave the plug-ins with their matching build.

- Run `build/tests/VocalLongTakeTest.exe` for accelerated synthetic takes of 30, 180 and 600 seconds. It reports recording, Stop, import, painting and project reload separately. It checks every sample after reload.
- For Windows export checks, install NumPy and SoundFile in a Python 3 environment. Run `python tests/WindowsVocalExport.py path/to/portable` from the repository root. Add `--evidence path/to/results` to keep generated WAVs and measurements. This checks the 18 combinations of source rate, export rate and reopening at a different engine rate using 44.1, 48 and 96 kHz.

### Optional hardware checks

`VocalHardwareTest.exe` is built with the tests and excluded from CTest. Run it from an MSYS2 build environment or from a portable test build containing the executable. Use exact device names from the SDL settings. The following examples assume PowerShell in the executable's folder. Change the two placeholder names first.

```powershell
$mic = 'your exact microphone name'
$out = 'your exact speaker name'
$env:QT_FORCE_STDERR_LOGGING = '1'
$env:SDL_AUDIODRIVER = 'wasapi'
$env:SDL_AUDIO_DRIVER = 'wasapi'
.\VocalHardwareTest.exe --mic $mic
```

Say a few words during the 1.7 second mic test. If the signal is good, run one of the following checks. Keep the speakers at a comfortable volume and let each run finish so the temporary recording is removed.

| Arguments after the executable | Check |
| --- | --- |
| `--loops $mic` | About 2.6 seconds of silent backing. Checks ten passes, a partial pass, waveform accuracy, frame counts and an audible signal. |
| `--split $mic` | Same test with a stereo input. Supply distinct sounds on each side. A mono device cannot pass this test. |
| `--timing $mic $out 256` or `--timing $mic $out 1024` | Checks the same loops with a silent monitor queue. Measures software packet age and checks for gaps. The microphone signal is never sent to the output. |
| `--timing-fx $mic $out 256` or `--timing-fx $mic $out 1024` | Runs the silent monitor test with a reference Amplifier and ReverbSC chain. Reports processed output frames. No mic audio goes to playback. |
| `--pair $mic $secondMic` | Opens both named inputs for 12 seconds. Supply a distinct signal on each. Checks both files, timing and warnings, then deletes the temporary recordings. Use this only when ready to record both devices. |
| `--playback $mic $out SDL` or `--playback $mic $out PortAudio` | Inspect Windows microphone activity during two seconds idle and two seconds of silent playback with a previously configured mic. This mode starts no recorder. |
| `--chirps $mic $out` | Three quiet chirps through an LMMS sample track. Prints the delay in milliseconds. |
| `--repeat $mic $out` | Ten takes alternating ticks 0 and 307 at 120 BPM. Prints suggested correction, predicted median error after tick rounding and spread. |
| `--drift $mic $out` | Two groups of chirps five minutes apart. Compares the beginning and end. Allow about 56 MiB of temporary recording space and several hundred MiB of memory. |

Exit code 3 on a loop test means the structure passed but the input signal was silent or too similar across both channels. Other nonzero exits indicate an incomplete check, an error or a missed timing target. A clock estimate compares frame delivery to the song timeline. Only matched chirps measure speaker-to-microphone delay and acoustic drift. See the [research results and remaining checks](Windows-recording-research.md).
