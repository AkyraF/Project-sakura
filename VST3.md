# LMMS VST3 fork

This fork adds **native VST3 hosting** to LMMS (based on `v1.3.0-alpha.2`).
Upstream LMMS only hosts VST2 (VeSTige / VST effect); this fork adds two
new plug-ins built on the Steinberg VST3 SDK (3.8+, MIT licensed):

| Plug-in | Type | Notes |
| --- | --- | --- |
| `vst3instrument.dll` ("VST3 Host") | Instrument | Load any VST3 instrument (`*.vst3` bundle) on a track, like VeSTige for VST2. Drag & drop from the file browser / Explorer works (descriptor extension `vst3`). |
| `vst3effect.dll` ("VST3") | Effect | VST3 effects appear in the *Add effect* dialog, scanned from the standard VST3 directories plus LMMS's VST directory. |

Both share `plugins/Vst3Base`:

- bundle loading via Steinberg's hosting `Module`/`PlugProvider`
  (adapted from the SDK `audiohost`/`editorhost` examples)
- bus-arrangement negotiation (prefers a stereo main output; stereo
  input for effects), sample-accurate MIDI events (notes, poly-pressure;
  pitch-bend / channel-pressure / CC via `IMidiMapping` parameters when
  declared, otherwise legacy MIDI CC events)
- automatable parameters: every parameter the plug-in marks
  automatable becomes an LMMS model (automation tracks, controllers);
  plug-ins advertising thousands of internal MIDI-controller
  placeholders (e.g. OpenUtau Bridge, Samplab) only expose the real ones
- component state (preset) save/restore in project files
- the plug-in's own editor in a native Win32 window
  (`IPlugView` attached to an `HWND`), resizable

## Building (Windows x64)

LMMS alpha.2's MSVC CI configuration is used: MSVC 2022 + Qt 6.8
(`win64_msvc2022_64`) + vcpkg + Ninja.

1. Clone this fork and the VST3 SDK into the repo root
   (the SDK is a separate git repo, intentionally not vendored):

   ```
   git clone --recurse-submodules --shallow-submodules https://github.com/steinbergmedia/vst3sdk.git vst3sdk
   git submodule update --init --recursive   # LMMS's own submodules
   ```

2. Install Qt 6.8.3 MSVC 2022 x64 (e.g. with `aqtinstall`:
   `aqt install-qt windows desktop 6.8.3 win64_msvc2022_64`), bootstrap
   vcpkg, then from an MSVC x64 developer prompt:

   ```
   build_fork.bat            # configure (Qt path / vcpkg path inside) + build
   ```

   After a successful build, `build_fork.bat` runs `sync_dist.ps1`,
   which assembles `dist\` — a standalone runnable copy (`lmms.exe`
   with all runtime DLLs beside it resolved via dumpbin, `plugins\`,
   `data\`, and the Qt platform/imageformat plugins). Launch that
   with `launch_fork.bat` (no PATH setup needed; settings are kept
   in `dist\.lmmsrc.xml`, portable mode). Logs from builds/renders
   go to `logs\` at the repo root.

   **Important:** build from a path *without spaces* (e.g. `C:\lmms-vst3-fork`).
   vcpkg's autotools-based ports (e.g. gperf) break when the build tree
   path contains spaces.

3. The VST3 plug-ins are built automatically when the SDK is present at
   `<repo>/vst3sdk` (override with `-DLMMS_VST3_SDK_PATH=...`). They are
   Windows-x86_64-only for now; on other platforms they are skipped.

## Using it

- **Instruments:** add a *VST3 Host* instrument track, click **Open...**
  and select a `.vst3` bundle folder (standard location:
  `C:\Program Files\Common Files\VST3`), or drag a `.vst3` bundle from
  the file browser onto a track / the Song Editor. **Plug-in GUI** shows
  the plug-in's editor; **Parameters...** lists automatable parameters.
- **Effects:** open *Add effect* — VST3 effects are listed with the
  plug-in's class name. Their controls dialog offers the plug-in GUI
  and the parameter list.
- Bundles with several classes (instrument + effect, ARA, …) load the
  first matching class; ARA classes are skipped for instruments.

## Limitations / notes

- Plug-ins run **in-process** (unlike VST2, which LMMS isolates in
  `RemoteVstPlugin64.exe`). A crashing VST3 plug-in can crash LMMS.
  There is no 32-bit VST3 support (VST3 is 64-bit only on Windows here).
- Latency compensation is not reported to LMMS yet.
- MIDI output of effects (e.g. NeuralNote's audio-to-MIDI) is not routed.
- `sforzando.vst3` currently fails during plug-in `initialize()` with
  Steinberg's own `PlugProvider` pattern (verified with a standalone
  probe); most other tested plug-ins (OpenUtau Bridge, Samplab,
  NeuralNote) load and process correctly.

## Native UTAU instrument (no UtauV required for playback)

`utauinstrument.dll` ("UTAU" in the instrument list) is a built-in
voicebank renderer:

- Pick a voicebank folder (contains `character.txt` and `oto.ini`
  files, possibly in pitch subfolders like `CALM (D4)`). Aliases are
  indexed recursively; Shift-JIS `oto.ini` files are decoded via the
  Windows CP932 code page. Entries whose wav is missing are skipped.
- Piano-roll notes sing through the bank: each note's lyric
  (double-click a note in the piano roll to edit it; empty = the
  instrument's default lyric, `"a"` unless changed) is matched to the
  best oto alias for that pitch, pitch-shifted by resampling, and the
  steady region is looped for the note's duration with a short
  release. Lyrics are shown on the notes in the piano roll and saved
  in the project (`lyric` attribute on `<note>`).
- Rendering uses UtauV's **Worldline classic resampler** vendored in
  `plugins/UtauInstrument/worldline` (plus pinned WORLD/spline/libnpy
  in `third_party/`, UtauV patches applied; pYIN falls back to DIO,
  CLI entry point removed). Requests match UtauV's
  `SynthRequestWrapper` defaults (`flag_P=86`, `flag_Mv=100`, raw oto
  cutoff convention) and use the bank's `.frq` pitch data when
  present. Results are cached per alias/pitch/length; the plain
  `Sample` playback path remains as fallback.
- Alias selection follows a selectable **phonemizer** (instrument
  view, saved per track; `.ustx` import sets it from the track's
  phonemizer). The menu is the UtauV/OpenUtau registry organized by
  language category (a category dropdown filters the phonemizer
  dropdown; UtauV label format, sorted by tag) - AI-singer
  phonemizers (DiffSinger/Enunu/Neutrino/Voicevox/Vogen) are
  excluded as unsupported by the UTAU engine; each entry maps
  to an alias-selection strategy: *Japanese VCV (legacy)* —
  `"{prevVowel} {lyric}"`, `"* {lyric}"`, lyric, `"- {lyric}"`;
  *Japanese presamp (JA VCV & CVVC)* — the full UtauV branch
  structure (phrase-start, glottal-stop three-case handling,
  sokuon as prev/current, priority consonants, dictionary
  decomposition from `presamp.ini` `[VOWEL]`/`[CONSONANT]`/`[REPLACE]`
  when present, heuristic tables otherwise), including inserted
  preC (`"-C"`) and trailing VC phonemes; *Japanese CVVC* — main
  phoneme tests plus trailing VC insertion; *EN-JA Hybrid VCV+VCCV*
  (Akyra) — per-lyric language detection delegating to Japanese VCV
  or English VCCV with cross-language neighbour vowel proxies,
  ported from UtauV. Other-language UTAU phonemizers (Korean,
  Chinese, French, …) use the closest strategy family (VCV/CVVC/
  Direct) over the per-note lyrics. The old *Direct lyric* code (3)
  remains internal as a fallback and is not in the menu.
  Phonetic hints (`[...]` in the lyric), phoneme overrides (forced
  alias/offset/deltas), `VEL`/`ALT`/`SHFT` attributes, and extender
  (`+`/`...`) notes are honored. Romaji lyrics are also tried as
  kana. Lyric/alias matching is encoding-tolerant (NFC
  normalization, half-width kana and full-width romaji folded in,
  case-insensitive romaji tiers, hiragana/katakana script variants
  appended after the primary tests, previous-note hints used for
  the VCV/CVVC tail vowel) so uncommon but valid inputs still find
  their slices. Transition slices start after the preutterance so the
  consonant lands on the beat. Alias lookup is subbank-aware:
  `character.yaml` prefix/suffix/tone-ranges are parsed; exact
  mapped hits are collected across all tests first (first
  color-matching hit wins, OpenUtau semantics), with prefix/suffix
  and contains matches only as fallbacks, and entries whose tone
  falls in the note's subbank range with the wanted color preferred.
- **Per-note expressions** (OpenUtau phoneme expressions) are stored
  on the note and applied everywhere OU applies them: `VEL`
  (consonant stretch + con_vel; defaults to LMMS note volume),
  `VOL`/`ATK`/`DEC` (envelope gains + resampler volume), `GEN`/`BRE`/
  `LPF`/`NORM` (resampler flags `g`/`B`/`H`/`P`; Worldline uses
  `g`/`P`), `MOD` (modulation), `SHFT` (lookup tone shift), `ALT`
  (alternate take suffix), `DIR` (direct/raw-slice phones in the
  Worldline path). Serialized as `exp*`/`toneshift`/`alt`/`direct`/
  `ovr*` attributes on `<note>`.
- **Pitch editing** follows OpenUtau: pitch points (x in ms, y in
  0.1-semitone units, per-point shape `l`/`i`/`o`/`s`/`p`, plus
  `snap_first`) and `tuning` are stored on the note and evaluated
  by the engine at render time (summed with LMMS detuning
  automation, the stored `pitd` part curve, vibrato and MOD+).
  The piano roll draws the evaluated pitch curve **over the notes**
  (UTAU clips only), following OpenUtau's RenderPitchBend +
  PitchPointEditState: curve and point handles on every note with
  at least two points (first point filled when snap-first is on;
  new notes get OU's default portamento points at −40/+40 ms).
  Drag a handle with
  neighbour clamps (behind the ShowPitch toggle — the Pitch Bend
  toolbar button (Shift+T) toggles it on UTAU clips, persisted;
  when on, pitch
  bending is available in all normal modes including Pitch Bend
  (detuning) on UTAU clips, without interfering with note clicking
  outside the tight curve/handle hit areas; last point locked to
  the note tone, first point
  locked when snap-first is on, Ctrl = semitone snap, Shift = match
  previous point, Alt+Shift = match next), drag onto a neighbour
  or double-click to delete, right-click a point for its shape and
  snap-first toggle. Pressing on the curve adds a point there
  (spline default, so bends follow neighbouring points) and drags
  it in continuous milliseconds (no grid). A
  separate **Pitch Draw** tool (toolbar, Shift+P) freehand-stamps
  PITD deviations over notes, like OpenUtau's DrawPitch. Imported pitch
  points (USTX `pitch.data`, classic `.ust` PBS/PBW/PBY/PBM) and
  the `pitd` curve land in this system un-baked; a USTX may carry
  both at once (drawn PITD curve plus per-note points), and they
  are imported to their respective systems and summed at render,
  as in OpenUtau. Projects saved by
  older builds (pitch baked into LMMS detuning automation) migrate
  on piano-roll open: detuning samples convert to pitch points
  (vibrato/PITD/tuning subtracted, since the engine re-applies
  them separately) and the detuning clip is cleared; the `dyn` part
  curve is folded into per-note `VOL` at each note's midpoint.
  Classic `.ust` imports also convert `VBR` vibrato,
  `Velocity`/`Intensity`/`Modulation`, and `Flags` (incl. `t`
  tuning with Tool2 units).
- **Voice colors** are fully supported: every note can carry an
  explicit color (saved as `voicecolor` on `<note>`; `""` = explicit
  default) or inherit the track default color (saved per track). The
  piano roll has a side panel (UTAU clips only) with a per-note color
  combo (applies to the clicked/selected notes), a track-default
  combo, and an effective-color readout; colored notes show a
  bottom stripe in a per-color hue. Alias lookup strongly prefers
  entries from subbanks of the wanted color (falling back to other
  colors only when the bank has no slice in that color). `.ustx`
  import maps `clr` note expressions (index into the track's
  `voice_color_names`) and track-level `clr` defaults.

Playback is phrase-based like OpenUtau's render engine: a GUI-thread
snapshot of the track's notes is turned into phoneme phrases
(ValidateOverlap/ValidateEnvelope timing with VOL/ATK/DEC envelopes,
pitch curves from note pitches + detuning automation), rendered
automatically in the background (Worldline `PhraseSynth` for the
built-in engine; per-phoneme slices overlap-added with envelopes for
external/simple engines), cached by content hash, and mixed by
`play()` at the song position (restart/loop snaps the output
position, no stale tails). Nothing is ever synthesized or
snapshotted on the audio thread during realtime playback — the
worker renders nearest-the-playhead first (current phrase, then
future, then past) and runs to completion regardless of playback
state: seeks/cancels never abort a pass, a newer snapshot simply
supersedes it (rendered phrases stay cached), and phrases whose
render fails are retried until they succeed. `play()` only mixes
finished phrases, staying silent until they are ready, like
OpenUtau. (An earlier version rendered cache-miss phrases inline in
`play()`, which blocked the audio thread and caused dropouts.)
Offline export renders inline as needed. Muted tracks (including tracks muted by another
track's solo) and muted clips are not snapshotted or rendered at all;
the phrase cache is kept, so unmuting plays instantly. The piano roll shows a lyric
strip and a voice-color side panel for UTAU tracks (click a note to
edit its lyric inline; double-click also works), and lyrics are drawn
overflowing the note width so words stay readable.

Limitations: live MIDI input is not rendered (the engine is
score-driven); vibrato simplex-noise variation is approximated
(plain sine vibrato + vol-link are exact); XSYC cross-synthesis,
per-phoneme `eng` engine overrides, and the `shfc` curve are not
modeled (niche/experimental in OpenUtau); `.mrq` (moresampler)
frequency files are not parsed for MOD+ (`.frq` is). Tempo maps
are supported: USTX `tempos` segments (and per-note `.ust` tempos)
are written to LMMS tempo automation and integrated in snapshot
timing. Part curves `genc`/`brec`/`tenc`/`voic` are stored per
track and fed to the Worldline curves, and all five curves
(`pitd`/`genc`/`brec`/`tenc`/`voic`) are editable in the piano
roll's bottom lane (toggle modes; Select/Pen/Eraser tools, range
delete and Ctrl+C/X/V clipboard work per curve, erasing resets to
the curve's own default); part curves shift along when their clip
is dragged in the song editor; `pitd` is baked into
detuning and `dyn` folded into per-note VOL. Worldline phrases
are also disk-cached (`%LOCALAPPDATA%/LMMS/lmms-utau/phrases/`),
and the concat engines phase-align segment boundaries
(convergence-style correlation correction). The instrument view
and piano-roll side panel show a live render status
(`Rendering… X/Y`, `Ready`, `Muted`, …). The piano roll also has a
**direct voicebank preview** that bypasses phrase rendering:
clicking/holding a piano key (or computer key) plays that pitch's
slice right away, and click-holding a note previews its own
lyric/color slice — both sustained for exactly as long as they are
held (dragging across pitches re-previews, release fades out).
Preview lengths follow the phoneme's own extension rules: the
slice is baked 6 s long the way the engine itself extends a
phoneme (Worldline single-phone render, or the simple engine's
internal oto loop), then played linearly while held — no
output-domain looping seam.

To take notes back into UtauV/OpenUtau, export the track as MIDI
(lyrics are not carried by MIDI); a direct `.ustx` export is planned.

The instrument view has a dedicated menu: voicebank/resampler
library dropdowns (below), default lyric, and a **resampler engine**
selector — built-in
Worldline (default), simple playback, or an **external resampler
executable** (classic UTAU `.exe` invoked with the standard
args incl. flags string and base64 pitch bend, e.g. TIPS/fresamp).
Pitch curves (pitch points, PITD, detuning, vibrato) apply in all
three engines: Worldline via its f0 curve, external via the bend
argument, and simple via varispeed warping of the slice.

**Voicebank/resampler libraries:** *Settings → Paths* has "UTAU
voicebanks directory" and "UTAU resamplers directory" entries
(e.g. an OpenUtau install's `Singers/` and `Resamplers/` folders).
The instrument view's **Voicebank** dropdown lists installed banks
found under the voicebanks directory (folders carrying
`character.txt`/`character.yaml`; oto-only subfolders of a bank are
not listed separately), and the **External resampler** dropdown
lists `.exe` files at the resamplers root or one subfolder deep
(picking one switches the engine to External). Banks/resamplers
outside the libraries (loaded via import or older projects) appear
in the dropdowns as extra entries. Rendering is automatic, and the
track default voice color lives in the piano-roll side panel. The
UST/USTX importer
also resolves singers/resamplers from these configured directories
first.
Per-note detuning automation is sampled every 5 ms into the
resampler pitch bend (cents) for both engines.

**Importing OpenUtau projects:** *File → Import…* accepts `.ustx`
and `.ust` (the `UstImport` filter). USTX tracks become UTAU
instrument tracks with the singer voicebank resolved from the
Settings voicebanks directory first, then standard `Singers/`
locations (portable installs are found by walking up from
the project folder; override with `$LMMS_UTAU_SINGERS_ROOT`), the
track's resampler (`renderer_settings.resampler`) resolved under
the Settings resamplers directory / `Resamplers/` the same way,
notes with lyrics, and pitch curves
converted to detuning automation. Tempo/time signature are applied.
`.ust` import is basic (tempo, VoiceDir bank, Length/NoteNum/Lyric/
Velocity; pitch-bend lines are skipped). Verified against
`spica.ustx`: 11 tracks, 1821 notes.

## Diagnostics

`vst3probe/` contains a standalone console probe (no LMMS) that loads a
bundle, dumps factory classes/buses/parameters and runs silent process
blocks:

```
vst3probe\run_probe.bat "C:\Program Files\Common Files\VST3\OpenUtau Bridge.vst3"
```

Load success/failure is also logged (`[VST3] ...`) to stderr, which is
visible in console/render runs.
