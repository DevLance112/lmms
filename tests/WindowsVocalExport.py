# SPDX-License-Identifier: GPL-2.0-or-later
"""Check synthetic vocal takes through the Windows portable LMMS CLI.

Run with Python 3, NumPy and SoundFile, e.g.
    python tests/WindowsVocalExport.py path/to/portable

All fixtures, per-process settings, renders and results stay in a fresh
temporary directory. Pass --evidence DIR to keep the files and JSON report.
No microphone or physical playback is involved.
"""

import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import subprocess
import tempfile
from xml.sax.saxutils import quoteattr

import numpy as np
import soundfile as sf


RATES = (44100, 48000, 96000)
HZ = 1000
LEVEL = 0.4
SECONDS = 10
TICKS_PER_SECOND = 96  # 120 BPM, 48 ticks per beat
STARTS = (0.5, 11.0)
TIMING_TOLERANCE = 0.002  # seconds


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def fixture(folder, rate):
    wave = folder / f"mono-{rate}.wav"
    project = wave.with_suffix(".mmp")
    signal = (LEVEL * np.sin(2 * np.pi * HZ * np.arange(SECONDS * rate) / rate)).astype("float32")
    sf.write(wave, signal, rate, subtype="FLOAT")
    info = sf.info(wave)
    if (info.format, info.subtype, info.channels, info.samplerate, info.frames) != (
            "WAV", "FLOAT", 1, rate, SECONDS * rate):
        raise ValueError(f"Incorrect source header: {info}")
    if not np.array_equal(sf.read(wave, dtype="float32")[0], signal):
        raise ValueError("Source differs from generated tone")

    clips = "\n".join(
        f'      <sampleclip pos="{round(start * TICKS_PER_SECOND)}" len="{SECONDS * TICKS_PER_SECOND}" '
        f'off="0" muted="0" src={quoteattr(wave.as_posix())} autoresize="1" sample_rate="{rate}"/>'
        for start in STARTS)
    project.write_text(f"""<?xml version="1.0"?>
<!DOCTYPE lmms-project>
<lmms-project type="song" version="32" creator="LMMS" creatorversion="1.3.0-alpha">
<head timesig_denominator="4" bpm="120" masterpitch="0" mastervol="100" timesig_numerator="4"/>
<song>
  <trackcontainer type="song">
    <track type="2" muted="0" name="Synthetic vocal" solo="0">
      <sampletrack vol="100" pan="0" mixch="0"/>
{clips}
    </track>
  </trackcontainer>
</song>
</lmms-project>
""", encoding="utf-8")
    return wave, project


def render(exe, project, output, engine_rate, rate):
    folder = output.parent
    config = output.with_suffix(".xml")
    work = folder / "workspace"
    plugins = work / "plugins"
    plugins.mkdir(parents=True, exist_ok=True)
    config.write_text(f"""<?xml version="1.0"?>
<!DOCTYPE lmms-config-file>
<lmms configversion="3" version="1.3.0-alpha+vocals">
  <paths workingdir={quoteattr(work.as_posix())} vstdir={quoteattr(plugins.as_posix())}
         ladspadir={quoteattr(plugins.as_posix())} sf2dir={quoteattr(work.as_posix())}
         gigdir={quoteattr(work.as_posix())}/>
  <audioengine samplerate="{engine_rate}" audiodev="Dummy (no sound output)" mididev="Dummy (no MIDI support)"/>
</lmms>
""", encoding="utf-8")
    env = os.environ.copy()
    env.update(SDL_AUDIODRIVER="dummy", SDL_AUDIO_DRIVER="dummy")
    for key in ("HOME", "USERPROFILE", "APPDATA", "LOCALAPPDATA", "TEMP", "TMP", "XDG_CONFIG_HOME"):
        env[key] = str(work)
    # LMMS baseName() requires that the --output path already exists.
    output.touch(exist_ok=False)
    with output.with_suffix(".log").open("wb") as log:
        subprocess.run([str(exe), "--config", str(config), "--render", str(project),
                        "--samplerate", str(rate), "--float", "--format", "wav", "--output", str(output)],
                       cwd=folder, env=env, stdout=log, stderr=subprocess.STDOUT,
                       timeout=90, check=True, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))


def measure_clip(signal, rate, start):
    # Ignore very small filter tails when finding the two separate audible ranges.
    offset = round((start - 0.2) * rate)
    region = signal[offset:round((start + SECONDS + 0.2) * rate)]
    indices = np.flatnonzero(np.abs(region) > 0.002)
    if not len(indices):
        raise ValueError(f"No tone at {start}s")
    onset = (offset + int(indices[0])) / rate
    end = (offset + int(indices[-1]) + 1) / rate

    # Inside the clip, catch missing periods and short level changes even if
    # the pitch of the whole file is correct. Each 10 ms block has 10 cycles.
    core = signal[round((start + 0.01) * rate):round((start + SECONDS - 0.01) * rate)]
    rms = np.sqrt(np.mean(core.reshape(-1, rate // 100) ** 2, axis=1))
    edges = np.flatnonzero((core[:-1] <= 0) & (core[1:] > 0))
    if len(edges) < 2:
        raise ValueError(f"No cycles at {start}s")
    crossings = edges - core[edges] / (core[edges + 1] - core[edges])
    freq = (len(crossings) - 1) * rate / (crossings[-1] - crossings[0])
    return {
        "onset_s": onset, "end_s": end, "duration_s": end - onset,
        "frequency_hz": float(freq), "peak": float(np.max(np.abs(region))),
        "max_rms_error": float(np.max(np.abs(rms - LEVEL / np.sqrt(2)))),
        "max_period_error_frames": float(np.max(np.abs(np.diff(crossings) - rate / HZ))),
    }


def analyze(path, rate, row):
    info = sf.info(path)
    if (info.format, info.subtype, info.channels, info.samplerate) != ("WAV", "FLOAT", 2, rate):
        raise ValueError(f"Incorrect export header: {info}")
    audio, _ = sf.read(path, always_2d=True)
    if len(audio) < round((STARTS[-1] + SECONDS) * rate) or not np.isfinite(audio).all():
        raise ValueError("Incomplete export or nonfinite samples")
    row["frames"] = len(audio)
    row["pcm_sha256"] = sha256(audio.tobytes()).hexdigest()
    row["channel_error"] = float(np.max(np.abs(audio[:, 0] - audio[:, 1])))
    if row["channel_error"] > 0.001:
        row["errors"].append("mono not centered")
    row["clips"] = [measure_clip(audio[:, 0], rate, start) for start in STARTS]
    for i, (start, clip) in enumerate(zip(STARTS, row["clips"]), 1):
        if max(abs(clip["onset_s"] - start), abs(clip["end_s"] - start - SECONDS),
               abs(clip["duration_s"] - SECONDS)) > TIMING_TOLERANCE:
            row["errors"].append(f"clip {i} timing")
        if abs(clip["frequency_hz"] - HZ) > 1:
            row["errors"].append(f"clip {i} pitch")
        if abs(clip["peak"] - LEVEL) > 0.02 or clip["max_rms_error"] > 0.003:
            row["errors"].append(f"clip {i} level")
        if clip["max_period_error_frames"] > 1:
            row["errors"].append(f"clip {i} missing or irregular periods")
    row["gap_s"] = row["clips"][1]["onset_s"] - row["clips"][0]["end_s"]
    if abs(row["gap_s"] - (STARTS[1] - STARTS[0] - SECONDS)) > TIMING_TOLERANCE:
        row["errors"].append("gap timing")
    silence = np.ones(len(audio), dtype=bool)
    for start in STARTS:
        silence[round((start - TIMING_TOLERANCE) * rate):round((start + SECONDS + TIMING_TOLERANCE) * rate)] = False
    row["silence_peak"] = float(np.max(np.abs(audio[silence])))
    if row["silence_peak"] > 0.0001:
        row["errors"].append("audio outside clips")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("portable", type=Path, help="Path to the portable directory containing lmms.exe")
    parser.add_argument("--evidence", type=Path, help="Keep fixtures and logs in a new folder under DIR")
    args = parser.parse_args()
    exe = args.portable.resolve() / "lmms.exe"
    if not exe.is_file():
        parser.error(f"Missing {exe}")
    if args.evidence:
        args.evidence.mkdir(parents=True, exist_ok=True)
        folder = Path(tempfile.mkdtemp(dir=args.evidence.resolve(), prefix="run-"))
        print(f"Evidence written to {folder}", flush=True)
        return run_matrix(exe, folder)
    with tempfile.TemporaryDirectory(prefix="lmms-rates-") as temp:
        return run_matrix(exe, Path(temp))


def run_matrix(exe, folder):
    results = []
    report = {"exe": str(exe), "exe_sha256": digest(exe), "results": results}
    for index, source_rate in enumerate(RATES):
        wave, project = fixture(folder, source_rate)
        source_hash, project_hash = digest(wave), digest(project)
        first_pass = {}
        # A separate process reads the saved project on every export. Reopen
        # the same project after changing the engine rate and changing exports.
        for attempt, engine_rate in enumerate((source_rate, RATES[(index + 1) % len(RATES)]), 1):
            for rate in RATES:
                output = folder / f"{source_rate}-to-{rate}-pass{attempt}.wav"
                row = {"source_hz": source_rate, "engine_hz": engine_rate, "output_hz": rate,
                       "pass": attempt, "file": output.name, "source_sha256": source_hash,
                       "project_sha256": project_hash, "errors": []}
                results.append(row)
                try:
                    render(exe, project, output, engine_rate, rate)
                    analyze(output, rate, row)
                    if attempt == 1:
                        first_pass[rate] = row["pcm_sha256"]
                    elif row["pcm_sha256"] != first_pass.get(rate):
                        row["errors"].append("decoded export changed on reopen")
                except subprocess.CalledProcessError as exc:
                    row["errors"].append(f"LMMS exited with {exc.returncode}, see {output.stem}.log")
                except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as exc:
                    row["errors"].append(str(exc))
                for path, expected in ((wave, source_hash), (project, project_hash)):
                    if not path.is_file() or digest(path) != expected:
                        row["errors"].append(f"{path.name} changed")
                verdict = "FAIL " + ", ".join(row["errors"]) if row["errors"] else "PASS"
                print(f"{output.stem} (engine {engine_rate}) {verdict}", flush=True)
                (folder / "results.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    failed = sum(bool(row["errors"]) for row in results)
    print(f"{len(results) - failed}/{len(results)} renders passed")
    return int(failed != 0)


if __name__ == "__main__":
    raise SystemExit(main())
