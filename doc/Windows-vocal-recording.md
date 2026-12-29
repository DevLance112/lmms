# Record a vocal take on Windows

This experimental fork adds microphone recording to the Song Editor in Windows builds with SDL2. It uses a new file-backed sample track for each take. Try a short take in a copy of a project before a full session.

## First take

1. In **Edit → Settings → Audio**, select **SDL (Simple DirectMedia Layer)**. Restart LMMS if you changed the audio interface. Choose your headphones for playback. Check that Windows permits desktop apps to use the microphone.
2. Stop playback, turn off loop points and place the Song Editor playhead where you want the vocal to begin. Leave a bar of music to count yourself in.
3. Click **Record vocals with song** to sing over the arrangement, or **Record vocals** for the mic alone. No empty clip or armed track is required.
4. Select the microphone and check the WAV folder shown. For a read-only or network project, click **Browse** and choose a writable local folder. **Mono mix** averages the two channels. For an interface with a mic on input 1 or 2, choose **Left only** or **Right only** to use that input at full level.
5. Click **Start recording**. The level meter shows the recorded signal. Reduce the interface gain if it clips. Use headphone monitoring on your interface if you want to hear yourself live.
6. Click **Stop and keep take** or press **Space**. Closing the active dialog or pressing Escape also finishes the take. The new track appears at the bottom of the song. Play it back and save the project. Mute an earlier take before recording another if you want it out of the backing mix.

## Files and recovery

- Each take is a separate 48 kHz, 32-bit float mono WAV. The default folder is **Recordings** next to a saved project, or **Recordings** under the LMMS user samples folder for a new song. The file remains there after a normal Save As. Removing a clip leaves its WAV on disk.
- Undo removes the most recent vocal clip from its track and preserves the WAV. Redo restores the clip. To move a song, use **Save As Project Bundle (with resources)** and copy the resulting folder. An ordinary project references the WAV. Keep the referenced files in place.
- The writer uses a unique temporary file and publishes a WAV after closing the data and finalizing its header. A stopped or overloaded recording can produce a shorter take. Check any warning and listen through the end.
- If the app crashes or cannot rename the file, look for a `Vocal-*.part` in the displayed folder. Work on a copy. If a renamed copy does not open as WAV, try importing its raw data as little-endian 32-bit float, mono, 48,000 Hz, skipping this version's 58-byte header. Save the result to a new WAV. Incomplete data may be unrecoverable.

## Timing and current limits

- **Latency correction** on the accompanied recording dialog advances a consistently late voice by trimming the beginning of the clip. The WAV stays intact. To calibrate, record a known click through a loopback input, measure how late it lands and enter that delay in milliseconds for your next take. Reset to 0 after changing hardware. Correction rounds to a song tick and is ignored if it would remove the entire take.
- Use a steady tempo and a single pass. Capture and song playback start in succession. Separate devices may drift, and tempo changes can affect sample placement. Hardware latency and drift require [loopback testing](Windows-recording-research.md#06-is-a-vocal-on-the-beat-at-both-ends-of-a-take).
- The ten-minute cap limits the memory needed when LMMS decodes the waveform. A full take uses about 110 MiB for the WAV and can require more than 330 MiB of memory during import. Stop and start again for longer sessions.
- Recording uses SDL input and playback. It does not change how other playback drivers use configured inputs. There is no software mic monitoring, punch-in, automatic latency detection, recording into existing clips or simultaneous multi-mic capture. The dialog blocks editing and seeking until Stop.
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

The [research backlog](Windows-recording-research.md) separates reported upstream issues from proposed hardware experiments. Synthetic tests cannot establish physical input latency, acoustic quality, device hot-plug behavior or Windows privacy settings.
