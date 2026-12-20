# Hearth (based on psp5 by 08Weber)
"""Packages release zips (ARK-5, ARK-4, PSP Go) from dist/ and dist-ark4/.

    python3 tools/make_release.py 1.0.0

Each zip includes:
    PSP/GAME/PSP5/EBOOT.PBP   - Hearth launcher app
    PSP/GAME/PSP5/PLAYER.PBP  - Standalone HW-accelerated MP4 player
    ARK_LAUNCHER/VBOOT.PBP    - Same launcher binary, optional ARK autoboot replacement
    READ ME.txt               - Short install guide

Build first with:
    bash tools/build.sh
    bash tools/build.sh ark4
"""
import os
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

README = """Hearth v{version} for {ark}
Fork of 08Weber/psp5 (GPL-3.0) - https://github.com/anirudhprashant/hearth-psp

This zip is for PSPs running {ark} (PSP-1000, PSP-2000, PSP-3000, and PSP Street E1000).
{other}

Install:
  1. Copy the PSP folder onto your PSP's memory stick (merge folders).
  2. Start Hearth from Game -> Memory Stick.

Optional - use Hearth as ARK's launcher:
  Rename PSP/SAVEDATA/ARK_01234/VBOOT.PBP to VBOOT_ARKMENU.PBP, then copy
  ARK_LAUNCHER/VBOOT.PBP from this zip into PSP/SAVEDATA/ARK_01234/.

Folders:
  ISO/     ISO/CSO/ZSO games
  MUSIC/   .mp3 / .m4a music
  VIDEO/   .mp4 movies (H.264 Main L3.0, 480x272, no B-frames, AAC 48 kHz) + optional .THM
  BOOKS/   .txt books + optional matching .jpg/.png cover art

Stuck? Hold SELECT while turning on the PSP to boot the stock XMB.
Full guide: https://github.com/anirudhprashant/hearth-psp/blob/main/INSTALL.md
"""

README_GO = """Hearth v{version} for PSP Go with {ark}
Fork of 08Weber/psp5 (GPL-3.0) - https://github.com/anirudhprashant/hearth-psp

This zip is for the PSP Go (PSP-N1000) running {ark}.
{other}

Install:
  1. Connect the PSP Go via USB (Settings -> USB Connection).
  2. Copy the PSP folder onto the PSP Go's internal storage (merge folders).
  3. Start Hearth from Game -> System Storage.

Optional - use Hearth as ARK's launcher:
  Rename PSP/SAVEDATA/ARK_01234/VBOOT.PBP to VBOOT_ARKMENU.PBP, then copy
  ARK_LAUNCHER/VBOOT.PBP from this zip into PSP/SAVEDATA/ARK_01234/.

Stuck? Hold SELECT while turning on the PSP to boot the stock XMB.
Full guide: https://github.com/anirudhprashant/hearth-psp/blob/main/INSTALL.md
"""


def make(version, ark, dist, go=False):
    eboot = os.path.join(ROOT, dist, "PSP", "GAME", "PSP5", "EBOOT.PBP")
    player = os.path.join(ROOT, dist, "PSP", "GAME", "PSP5", "PLAYER.PBP")
    if not os.path.isfile(eboot):
        sys.exit(f"missing: {eboot} - build first")
    if not os.path.isfile(player):
        sys.exit(f"missing: {player} - build first")
    kind = "PSPGo-" if go else ""
    other_ark = "ARK-4" if ark == "ARK-5" else "ARK-5"
    other = (
        f"Running {other_ark}? Use hearth-v{version}-{kind}{other_ark.replace('-', '')}.zip instead.\n"
        + (
            f"Not a PSP Go? Use hearth-v{version}-{ark.replace('-', '')}.zip instead."
            if go
            else f"PSP Go? Use hearth-v{version}-PSPGo-{ark.replace('-', '')}.zip instead."
        )
    )
    name = f"hearth-v{version}-{kind}{ark.replace('-', '')}.zip"
    out = os.path.join(ROOT, "release", name)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    text = (README_GO if go else README).format(version=version, ark=ark, other=other).replace("\n", "\r\n")
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        z.write(eboot, "PSP/GAME/PSP5/EBOOT.PBP")
        z.write(player, "PSP/GAME/PSP5/PLAYER.PBP")
        z.write(eboot, "ARK_LAUNCHER/VBOOT.PBP")
        z.writestr("READ ME.txt", text)
    print(out, os.path.getsize(out))


if __name__ == "__main__":
    v = sys.argv[1] if len(sys.argv) > 1 else "1.0.0"
    make(v, "ARK-5", "dist")
    make(v, "ARK-4", "dist-ark4")
    make(v, "ARK-5", "dist", go=True)
    make(v, "ARK-4", "dist-ark4", go=True)
