# Installing Hearth

Hearth runs on PSP-1000, PSP-2000, PSP-3000, PSP Street E1000, and PSP Go running **ARK-5** or **ARK-4**.

## 1. Download or Build

Grab the matching zip from [Releases](https://github.com/anirudhprashant/hearth-psp/releases) (choose `ARK5` or `ARK4`, and `PSPGo` for PSP Go), or build from source with `bash tools/build.sh` (or `bash tools/build.sh ark4`).

## 2. Copy Files to the PSP

Connect your PSP via USB and copy the `PSP/` folder from the zip to the root of your Memory Stick (or internal storage on PSP Go), merging folders:

```
ms0:/
├── PSP/
│   ├── GAME/
│   │   └── PSP5/
│   │       ├── EBOOT.PBP      # Hearth launcher
│   │       └── PLAYER.PBP     # Standalone HW-accelerated MP4 player (keep next to EBOOT.PBP!)
│   └── SAVEDATA/
│       └── ARK_01234/
│           └── VBOOT.PBP      # Optional: copy ARK_LAUNCHER/VBOOT.PBP here to autoboot Hearth
├── ISO/                       # .iso / .cso / .zso games
├── MUSIC/                     # .mp3 / .m4a music
├── VIDEO/                     # .mp4 movies (optional subfolders + matching .THM posters)
└── BOOKS/                     # .txt books (+ optional matching .jpg/.png cover art)
```

> **Optional — autoboot Hearth instead of ARK Menu:**
> Rename your existing `PSP/SAVEDATA/ARK_01234/VBOOT.PBP` to `VBOOT_ARKMENU.PBP`, then copy `ARK_LAUNCHER/VBOOT.PBP` from the release zip into `PSP/SAVEDATA/ARK_01234/`.

## 3. First Launch & Recovery

- Launch Hearth from **Game → Memory Stick** (or reboot if installed as `VBOOT.PBP`).
- **Stuck or want the stock XMB?** Hold **SELECT** while powering on the PSP to bypass the ARK launcher.
- **Updating later:** replace both `EBOOT.PBP` and `PLAYER.PBP` in `PSP/GAME/PSP5/` (and `VBOOT.PBP` if using autoboot). Hearth remembers settings, reading progress, and movie resume positions in `PSP5/`.

## 4. Adding Books & Movies

- **Books:** drop UTF-8 `.txt` files into `ms0:/BOOKS/`. Use `## Chapter Title` lines for automatic chapter jumps. Add a matching `<BookName>.jpg`, `.jpeg`, or `.png` (ideally 2:3 portrait ratio) next to the `.txt` file (or in `ms0:/PSP5/covers/`) for 3D hardcover art.
- **Movies:** drop PSP-compatible `.mp4` files into `ms0:/VIDEO/` (subfolders like `ms0:/VIDEO/Series/` are grouped automatically). Use `python3 tools/encode_psp_video.py` to convert incompatible videos to H.264 Main L3.0 (`480×272`, `refs=1`, `bf=0`, `-g 48`, 48 kHz stereo AAC).
  - Controls: **X** / **START** Pause, **Left/Right** ±15s, **L/R** ±60s, **Triangle/Up/Down** Toggle HUD, **O** / **SELECT** Save position & return to Hearth.

## 5. Recommended ARK Settings

Hearth works cleanly with ARK's defaults. If you see unusual memory issues inside `PLAYER.PBP`, try toggling `always, highmem:forcemax, on` off in ARK settings.
