# Hearth

A modern PSP launcher forked from [`08Weber/psp5`](https://github.com/08Weber/psp5) (GPL-3.0), built to run cleanly on real hardware (PSP-1000, PSP-2000, PSP-3000, PSP Street E1000, and PSP Go) under ARK-5 or ARK-4.

It adds a **dynamic time-of-day theme system**, a **standalone hardware-accelerated H.264/AAC MP4 player**, a **native TXT Books reader with 3D hardcover art, offline WordNet lookup and selectable reading fonts**, **cross-media search**, and several hard-won real-PSP stability fixes so others don't have to hit the same traps.

---

## Screenshots

![Hearth Home screen — Boreal evening wallpaper with dynamic Alpine Twilight Blue accent](docs/screenshots/home.png)

| Books Shelf (3D Hardcovers) | Books Reader |
|---|---|
| ![Books library with 3D hardcover covers](docs/screenshots/books-shelf.png) | ![Books reader displaying Chapter 1](docs/screenshots/books-reader.png) |

| Movies Grid | Hardware MP4 Player (`PLAYER.PBP`) |
|---|---|
| ![Movies poster grid](docs/screenshots/movies.png) | ![Standalone hardware MP4 player HUD](docs/screenshots/player.png) |

| Mood Playlists | Fullscreen Now Playing (Vinyl + Live Spectrum) |
|---|---|
| ![Music mood playlists with frosted glass Now Playing card](docs/screenshots/music-playlists.png) | ![Fullscreen Now Playing with spinning vinyl and 16-band live spectrum](docs/screenshots/music-full.png) |

| Settings | Cross-Media Search |
|---|---|
| ![Settings screen with dynamic accents](docs/screenshots/settings.png) | ![Cross-media search screen](docs/screenshots/search.png) |

<p align="center">
  <img src="docs/screenshots/books-portrait.png" alt="Books shelf rotated to Portrait mode" width="320"><br>
  <em>Books library rotated to Portrait mode (<code>START</code>)</em>
</p>

---

## Highlights

- **Time-of-day Boreal theme & dynamic accents**
  - Four embedded wallpapers swap automatically by local clock time (Morning / Day / Evening / Night).
  - UI accents, focus glows, toggles, search rings, Books shelf highlights, and the movie player scrubber follow the active wallpaper palette instead of staying stuck on one static color:
    - **Morning (05–10):** Frost Sky (`#92CEE8`)
    - **Day (11–16):** Boreal Emerald (`#6ED4A8`)
    - **Evening (17–20):** Alpine Twilight Blue (`#7EB8FF`)
    - **Night (21–04):** Aurora Ice Cyan (`#7AD6F2`)
  - All classic themes from `psp5` (Ember, PS5 shell colors, PS1–PS4) are still included.
  - Boot greeting automatically uses your PSP's System Nickname (or a clean generic greeting if unset/default).

- **Native hardware-accelerated MP4 player (`PLAYER.PBP`)**
  - Uses Sony's official `sceMp4` + `sceMpegAvcResourceInit` + `sceMpegAvcDecode` + `sceMp4AacDecode` pipeline.
  - Runs as a separate companion EBOOT (`ms0:/PSP/GAME/PSP5/PLAYER.PBP`) with `PSP_HEAP_SIZE_KB(1024)` so `0x08C00000` stays completely free for the Media Engine AVC decoder.
  - **Flicker-free double buffering:** presents via `sceDisplaySetFrameBuf(..., PSP_DISPLAY_SETBUF_NEXTFRAME)` *before* `sceDisplayWaitVblankStart()`, with `sceGuTexFlush()` and ME framebuffer dcache invalidation.
  - **Directional keyframe seeking:** `find_keyframe_dir()` guarantees `+15s`/`-15s` (`D-pad`) and `+60s`/`-60s` (`L`/`R`) always move to the next/previous keyframe even on wide GOPs (>15s), with instant paused-seek preview.
  - **Smooth playback pacing:** guarantees `≥333/166 MHz` CPU/bus clock, contiguous 16-buffer audio ring (~340 ms card-stall cushion), 32-sample video buffer, sub-millisecond interpolated audio clock (`g_audioTickUs`), pre-draw frame flips, and 1-frame catch-up after transient SD hitches.
  - **Per-movie resume timestamps** saved automatically in `ms0:/PSP5/video.pos`.

- **Native Books reader (`ms0:/BOOKS/*.txt`) with 3D hardcover covers**
  - Single-read RAM loading (6 MB cap) with visible-page word wrapping and `##` chapter navigation (`Triangle`). `###` lines render as non-indexed bold subheadings (play scenes, section breaks).
  - Place a matching `<Title>.jpg`, `.jpeg`, or `.png` next to `<Title>.txt` in `ms0:/BOOKS/` (or in `ms0:/PSP5/covers/`). Hearth decodes and resizes it to exact 2× (`112×156`) for crisp typography and renders it as a **3D physical hardcover** with beveled ivory right/bottom page blocks, leaf striations, extending back-cover board, 3-stop cylindrical spine lighting, and a 3px lift + ambient accent glow when selected.
  - Falls back to generated colored covers when no cover image is provided.
  - **Offline dictionary lookup:** hold `Square` (~0.4 s) for word-by-word highlighting (`D-pad` moves, `L`/`R` turns pages) with WordNet 3.0 definitions read on demand from `ms0:/PSP5/dictionary.dat` (built by `tools/make_dictionary.py`; license in `tools/LICENSE-WORDNET.txt`). If the file is absent the reader reports `Dictionary missing: PSP5/dictionary.dat`.
  - **Selectable reading fonts (`Display → Font`):** default crisp Sans (`NewRodin`), plus any serif fonts installed in `ms0:/PSP5/font/`: `hearth-literata`, `hearth-atkinson`, `hearth-baskerville` (each `<name>.pgf` + `<name>-bold.pgf`, hinted FreeType 18 px PGFs with a 360-char Latin subset so they pre-cache and swizzle in the 512×512 glyph cache exactly like the stock fonts). Fonts missing from the card are skipped in the cycle; stock Sony Serif is the fallback when none are installed. Saved as `__font=` in `books.pos` (legacy `__serif=1` migrates to Literata).
  - **Both-hand Portrait rotation (`START`):** cycles Landscape → Portrait (CW) → Portrait (CCW), remapping D-pad automatically.
  - Night, Sepia, Boreal, and Paper reader themes, 4 font sizes (`Up`/`Down`), battery-saving idle, and saved reading progress in `ms0:/PSP5/books.pos`.

- **Cross-media Search, Mood Playlists & Live Spectrum Music Player**
  - Search across Games/Apps, Music, Movies, and Books in one place.
  - Native `.m3u` / `.m3u8` **Mood Playlists** from `ms0:/MUSIC/Playlists/` with optional `#PLAYLIST:`, `#EXTDESC:`, and `#EXTCOLOR:RRGGBB` headers, scoped playback queue (Next/Prev/Shuffle/Repeat stay inside the active playlist), and 4-view navigation (`Tracks · Playlists · Albums · Artists`).
  - Real-time **16-band DFT audio spectrum visualizer** with peak-hold caps and mirrored reflection, album-art/mood dominant-color ambient washes, frosted glass rows, and a **spinning vinyl record** in fullscreen Now Playing (`START`).
  - Folder-grouped Movies poster grid with year badges and 2-line wrapped titles.
  - **Control Center live telemetry:** pressing `HOME` shows a right-aligned status pill with live CPU/bus MHz, free RAM (or active Street OC target when paired with `oc_street.prx`), battery %, time left/AC state, temperature, and voltage.
  - **Optional PSP Street OC integration:** when `ms0:/seplugins/oc_street.prx` is present, Settings → Performance exposes a **Street OC** selector (`Off` / `515 MHz` / `534 MHz`) backed by `ms0:/seplugins/oc_street.cfg`.
  - **Campfire** idle mode when charging/on power.

- **Real-hardware stability fixes**
  - Enlarged `gfx.c` GU display list (`128 KB → 512 KB`) to prevent `.bss` overflow during rotated portrait `intraFont` triangle rendering.
  - `ms_reinsert()` calls `sceIoDevctl(..., 0x0240D81E, ...)` in kernel mode via `kuKernelCall` after exiting USB mode to flush stale `fatms0:` / ARK `mscache` directory tables.
  - `PLAYER.PBP` lives in `ms0:/PSP/GAME/PSP5/PLAYER.PBP` next to `EBOOT.PBP` (a directory Hearth never writes to).
  - Properly sets `param.size = sizeof(param)` on `sceKernelLoadExecVSH*` launches.
  - Imports `sceVideocodec` weakly (`0x4009`) instead of pspsdk's non-weak `0x4001` stub.

---

## Encoding Movies for PSP Hardware Decoding

Sony's real `libmp4.prx` and Media Engine AVC decoder are **strict**. Two common encoding mistakes will fail on real PSP hardware:

| Error | Cause | Fix |
|---|---|---|
| `0x80617006` / `0x80617008` in `sceMp4RegistTrack` | Constrained Baseline (`cabac=0` from libx264) or oversized sample tables | Encode with **H.264 Main profile, Level 3.0** (`avcC 014d401e`) |
| `0x80628002` in `sceMpegAvcDecode` | More than 3 reference frames or B-frame reordering | Use **`ref=1` and `-bf 0`** |
| Fast-forward stuck on 15s presses | Wide GOP (>15s) | Use **`-g 48`** (and Hearth's directional seeking handles wide GOPs anyway) |

Use the included generic helper script ([tools/encode_psp_video.py](tools/encode_psp_video.py)):

```bash
# CPU (libx264)
python3 tools/encode_psp_video.py /path/to/videos -o /path/to/out

# NVIDIA GPU (much faster)
python3 tools/encode_psp_video.py /path/to/videos -o /path/to/out --nvenc
```

It outputs `480×272` H.264 Main L3.0 (`bf=0`, `refs=1`, `-g 48`), `48 kHz` stereo AAC 128 kbps, `-movflags +faststart`, and matching `160×120` `.THM` thumbnails, then verifies each file with `ffprobe`.

---

## Converting Project Gutenberg EPUBs for the Books Reader

```bash
python3 tools/epub_to_hearth.py -o /path/to/out ~/Books/*.epub
```

Each `.epub` becomes `<Title>.txt` + `<Title>.jpg` in the output directory (copy both to `ms0:/BOOKS/`). The converter strips Project Gutenberg boilerplate (title/TOC pages, license/footer blocks, tables, transcriber notes), emits `##` for work titles/parts/chapters/acts and `###` for play scenes or section subheadings, keeps verse and drama line breaks, normalizes dashes/quotes/ellipses, and resizes the embedded cover to 360 px tall. The reader loads books up to 6 MB.

---

## Building from Source

Requires [PSPSDK / pspdev](https://github.com/pspdev/pspdev) (`psp-gcc`, `intraFont`, `libpng`, `libjpeg`, `libcisoread`, `lz4`, `zlib`).

```bash
# ARK-5 build (outputs dist/PSP/GAME/PSP5/{EBOOT.PBP,PLAYER.PBP})
bash tools/build.sh

# ARK-4 build (outputs dist-ark4/PSP/GAME/PSP5/{EBOOT.PBP,PLAYER.PBP})
bash tools/build.sh ark4

# Package release zips into release/
python3 tools/make_release.py 1.0.0
```

## Testing in PPSSPP 2.0+ (with real Sony `libmp4.prx`)

PPSSPP 2.0+ can execute real PSP firmware `libmp4.prx` / `mp4msv.prx` modules so you can catch hardware errors like `0x80617006` locally:

1. Install PSP 6.61 firmware into `<memstick>/PSP/NAND/flash0/`.
2. Set in `ppsspp.ini`: `PSPModel = 1`, `PSPFirmwareVersion = 661`, `DisableHLEFlags = 256`, `IgnoreBadMemAccess = False`.
3. Pass `.../EBOOT.PBP` (not `PLAYER.PBP`) on the PPSSPP CLI — PPSSPP appends `/EBOOT.PBP` to non-`EBOOT.PBP` paths.
4. Build the companion player's scripted test binary with `make -C player test` (`player/test-build/EBOOT.PBP`, reads `ms0:/PSP5/player_test.txt`).

---

## Credits & License

- **Upstream project:** [`08Weber/psp5`](https://github.com/08Weber/psp5) by 08Weber.
- **License:** [GNU General Public License v3.0](LICENSE).
- **Note on exiting movies:** `PLAYER.PBP` is a standalone process; pressing **O** takes ~4–5 seconds to return to Hearth because `sceKernelExitGame()` triggers a normal PSP soft-reboot back into ARK + `VBOOT.PBP`.
