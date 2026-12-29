# Record a vocal take on Windows

This experimental fork adds microphone recording to the Song Editor in Windows builds with SDL2. It uses a new file-backed sample track for each take. Try a short take in a copy of a project before a full session.

## First take

1. In **Edit → Settings → Audio**, select **SDL (Simple DirectMedia Layer)**. Restart LMMS if you changed the audio interface. Choose your headphones for playback. Check that Windows permits desktop apps to use the microphone.
2. Stop playback, turn off loop points and place the Song Editor playhead where you want the vocal to begin. Leave a bar of music to count yourself in.
3. In the Song Editor toolbar, choose **Mic + song** (**Ctrl+Shift+R**) to sing over the arrangement or **Mic** (**Ctrl+Alt+R**) to record your voice alone. The shortcuts work within the Song Editor. The Piano Roll's recording buttons capture notes.
4. Select your microphone and check the WAV folder. Tab moves from microphone to input channel. Choose **Mono mix** for a USB mono mic. If only one input on a stereo interface is connected, select **Left only** or **Right only** to keep its full level. For a read-only or network project, use **Browse** to select a writable local folder.
5. Click **Start recording** or press **Enter**. The level meter shows the recorded signal. If it stays near silence for the first second, check the physical mute switch and input channel. Some muted microphones still deliver tiny nonzero samples. Reduce the interface gain if it clips. Use headphone monitoring on your interface if you want to hear yourself live.
6. Click **Stop and keep take** or press **Space**. Closing the active dialog or pressing Escape also finishes the take. The completion message names the new track at the bottom of the Song Editor. Put the playhead at the take's beginning, press **Space** to listen and save the project. Mute an earlier take before recording another if you want it out of the backing mix.

### Choosing a channel

- A mono microphone records at full level. Selecting **Right only** on a detected mono device gives an error because that channel does not exist.
- On a stereo input, **Mono mix** averages left and right. Opposite polarity can cancel a voice. LMMS warns if the channels nearly cancel or the selected input misses the side with signal. Stop, select the connected side and record again. Existing recordings stay unchanged.
- LMMS checks the layout SDL reports and rejects inputs with more than two channels. If Windows exposes a pre-mixed input, select a mono or stereo endpoint in your interface settings. The app cannot recover channels mixed together by a driver.
- Changing the LMMS master volume affects playback only. The mic can still pick up speakers in the room. Use headphones and check the meter.

## Files and recovery

- Each take is a separate 48 kHz, 32-bit float mono WAV. The default folder is **Recordings** next to a saved project, or **Recordings** under the LMMS user samples folder for a new song. The file remains there after a normal Save As. Removing a clip leaves its WAV on disk.
- Undo removes the most recent vocal clip from its track and preserves the WAV. Redo restores the clip. To move a song, use **Save As Project Bundle (with resources)** and copy the resulting folder. An ordinary project references the WAV. Keep the referenced files in place.
- The writer uses a unique temporary file and publishes a WAV after closing the data and finalizing its header. A stopped or overloaded recording can produce a shorter take. Check any warning and listen through the end.
- If the app crashes or cannot rename the file, place the playhead at the intended start, open **Record vocals → Recover take…** and choose the `Vocal-*.part` from the recording folder. Stop any running recorder first. LMMS validates the header, copies complete frames into a new WAV beside the original, and adds a track without applying a trim. The original stays in place. If the folder is read-only or full, copy the file to a writable folder first.
- The recorder asks Windows to flush data to storage about once per second. Incomplete frames, damaged headers and audio still in memory at a crash may be lost. If a project is replaced during a take, look for the saved WAV in the original folder. The new song will not receive that take.

## Timing and current limits

- In **Record vocals with song**, use **Measure delay…** with the microphone near the speakers at a comfortable volume. After confirmation LMMS plays three quiet chirps, records about 2.5 seconds and removes the test recording. It offers a correction only for three consistent matches. Speaker distance and room reflections affect the estimate. Switch back to headphones for singing. Remeasure if the playback path changes.
- **Latency correction** advances a consistently late voice by trimming the beginning of the clip. The WAV stays intact. You can also enter a measured delay in milliseconds. Correction rounds to a song tick and is ignored if it would remove the entire take. After an accompanied take, LMMS remembers the last correction for an explicitly named input and output. Select both by name to enable reuse. Windows defaults can change, so they start at zero.
- **Mic + song** needs a steady tempo with looping, tempo automation and tempo controllers disabled. You can use **Mic** to record without song playback. Each take uses the playhead position at Start, including between beats and after the last clip. Seeking or changing tempo during recording finishes the take and explains the interruption. Hardware latency and drift require [loopback testing](Windows-recording-research.md#06-is-a-vocal-on-the-beat-at-both-ends-of-a-take).
- A take stops at ten minutes. One full take needs about 110 MiB for its WAV. An isolated ten-minute test peaked near 331 MiB for the process at normal zoom. Extreme zoom can allocate another 220 MiB to display every sample. Large projects and additional takes need more memory. Start a new take for longer sessions.
- Recording uses SDL input and playback. In this Windows build, SDL and PortAudio leave the microphone closed during ordinary playback. There is no software mic monitoring, punch-in, continuous drift correction, recording into existing clips or simultaneous multi-mic capture. The dialog blocks editing and seeking until Stop.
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
| `--playback $mic $out SDL` or `--playback $mic $out PortAudio` | Inspect Windows microphone activity during two seconds idle and two seconds of silent playback with a previously configured mic. This mode starts no recorder. |
| `--chirps $mic $out` | Three quiet chirps through an LMMS sample track. Prints the delay in milliseconds. |
| `--repeat $mic $out` | Ten takes alternating ticks 0 and 307 at 120 BPM. Prints suggested correction, predicted median error after tick rounding and spread. |
| `--drift $mic $out` | Two groups of chirps five minutes apart. Compares the beginning and end. Allow about 56 MiB of temporary recording space and several hundred MiB of memory. |

A nonzero exit code indicates an incomplete check, an error or a missed timing target. A clock estimate compares frame delivery to the song timeline. Only matched chirps measure speaker-to-microphone delay and acoustic drift. See the [research results and remaining checks](Windows-recording-research.md).
