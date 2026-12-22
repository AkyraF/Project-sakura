<p align="center">
  <img src="logo.png" width="160" alt="Utams Sakura logo">
</p>

# Utams Sakura

**Utams Sakura** is a fork of [LMMS](https://lmms.io) 1.3.0-alpha.2 (GPLv2+)
with native singing-synthesis instruments built in. It is not stock LMMS:
alongside the full LMMS workflow it ships a native UTAU engine and a native
VOCALOID4-library player — no external wrappers, no extracted audio,
installed voicebanks are read in place. It is tuned for a stable,
low-CPU experience on a normal PC (see Performance below).

## Screenshots

### Main track list
![Utams Sakura track list](docs/screenshots/track-list.png)

### UTAU Piano Roll (Phenomizer Engine U)
![UTAU piano roll](docs/screenshots/utau-piano-roll.png)

### SoundFont Player (SF2 / SF3)
<img src="docs/screenshots/sf2-player.png" width="420" alt="SoundFont Player">

## Instruments

### Phenomizer Engine U (UTAU)
- Phrase-buffered UTAU rendering engine modeled on OpenUtau (phonemize →
  overlap/envelope validation → WORLD/classic resampling), fully in-process
- Phonemizers: JA VCV, JA presamp, JA CVVC, EN–JA Hybrid, plus the UtauV
  registry set (AI-singer phonemizers excluded)
- `.ust` / `.ustx` import (tempos, pitch points, part curves, expressions)
- Piano-roll tooling: lyric strip + editing, phoneme lane (drag timing,
  override menu, first-click write-in, right-click reset), pitch points,
  PITD/GEN/BRE/TEN/VOIC curve lanes, voice colors, side panel, preview
  with portamento glide and async true-pitch rebake
- Automatic background rendering; export-safe (export owns rendering)
- UTAU only: Engine U never loads VOCALOID libraries (`.ddi/.ddb` folders are
  rejected with a pointer to Engine V, and the VOCALOID phonemizer is not
  registered on this side)

### Phenomizer Engine V (VOCALOID4)
- Loads installed VOCALOID4 libraries (`.ddb`/`.ddi`) natively, in place —
  nothing is unpacked or copied; multi-style banks appear as voice colors.
  VOCALOID3 libraries installed under the same VoiceDB layout are supported
  through this same VOCALOID4 (.ddb) support
- VOCALOID2 libraries (`.ddb` + the generation's own `.ddi`: plain `DBS `
  header without a format version or `ARR2` root, 32-bit articulation frame
  tables) are read natively too; the sample data is the same format.
  VOCALOID1 libraries use a completely different first-generation database
  (no `.ddi` index and no PCM segments), so they are not supported
- Dedicated articulation phonemizer (X-SAMPA) with VCV-style timing and
  note-to-note portamento (smooth/legacy toggle)
- `.vsqx` / `.vpr` import (binary `.vsq` not supported), including
  tempo/velocity curves and PIT/PBS pitch curves
- Same piano-roll phoneme/pitch workflows as the UTAU side, kept strictly
  separate from UTAU phonemizers

### VST hosting
- Native in-process VST3 hosting (instruments and effects) via the
  Steinberg VST3 SDK — no wrapper processes
- Single-file `.vst3` plug-ins and `.vst3` bundle folders are discovered
  automatically; instrument and effect classes appear as sub-plugins in the
  Plugin Browser, with a scan cache and off-GUI-thread loading
- **Movable VST3 timing region**: on VST3 instrument tracks a region clip
  can be shown over the track whose left edge offsets the plug-in's own
  timeline relative to LMMS tracks, with playback gated to the region. The
  region draws a real waveform of the plug-in's output (rendered from the
  track's notes and captured live while playing). Use the **Timing region**
  / **Refresh preview** buttons on the instrument, or right-click the
  region. Region mode is enabled automatically for external-timeline
  plug-ins such as VOCALOID VSTi / Synthesizer V / OpenUtau; region state
  and waveform cache are saved with the project
- VOCALOID6 VSTi is supported (plug-ins that return `kNotImplemented` from
  `setProcessing` are handled)
- VST2 hosting via Vestige

## Editing
- Track groups (folders): Ctrl+click track names to select two or more tracks,
  then use **Group selected tracks** in the Song Editor toolbar or the track
  gear menu. Collapsed folder rows show a merged preview of the child tracks'
  clips and notes without merging the track data; click a folder header to
  expand or collapse it, right-click it to rename or ungroup.
- Copy/paste effect chains and individual effects between tracks and mixer
  channels (right-click an effect rack or effect).
- Export active tracks to multi-track MIDI (one track per active instrument
  track), OpenUtau USTX, or VOCALOID4 VSQX from the File menu.

## Performance / UI
- Stable, low CPU use: the startup core-pinning bug (a MIDI device keeping
  one CPU core at ~100% for the whole session) is fixed — devices are now
  opened lazily, audio waits sleep instead of busy-spinning, and idle /
  playback CPU stays at a few percent
- GPU-backed editors (ANGLE), vsync-phased frame pacing, sub-tick
  continuous scrolling
- Parallel plugin discovery + VST3 scan cache, shared multicore but
  bounded render pool (threads capped, below-normal priority), bounded
  caches — tuned to run comfortably on a normal laptop PC without
  monopolizing the machine

## Building

Requirements: Windows, Visual Studio 2022 (MSVC x64), CMake + Ninja,
Qt 6.8.3 (MSVC), vcpkg. A path **without spaces** is strongly recommended
(e.g. `C:\lmms-vst3-fork`).

```bat
build_fork.bat        :: configure + build + sync dist\
launch_fork.bat       :: run dist\UtamsSakura.exe
```

`sync_dist.ps1` assembles a standalone `dist\` (exe renamed
`UtamsSakura.exe`, runtime DLLs, `plugins\`, `data\`). The distribution
zip `Utams-Sakura-1.3-win64.zip` is built from `dist\` (config excluded).

## Notes
- A Sega Genesis chip instrument is included in the source and builds as
  work in progress; it is **not** yet a finished, stable feature and is not
  part of the advertised feature set above.
- No voicebank audio is included. Point the instrument at your installed
  banks (UTAU singers dir; `C:/Program Files (x86)/VoiceDB` for VOCALOID4).
- VOCALOID4 support is a clean-room loader for the community-documented
  `.ddb` format; no Yamaha code, assets, or bank data ship with this repo.
  Descriptive naming (“VOCALOID4 (.ddb)”) is nominative only.
- Third-party components retain their own licenses (see `LICENSE` files in
  tree): Steinberg VST3 SDK examples (MIT), WORLD (BSD-style), spline and
  libnpy (MIT), ddb-tools format research (MIT).

## License
GPLv2 or later, following LMMS. See `COPYING` for details.
