#!/usr/bin/env python3
"""Encode video files into PSP hardware-decoder-safe MP4s (+ optional .THM poster).

Why these exact flags?
- H.264 Main profile, Level 3.0 (avcC 014d401e): Sony's real libmp4.prx rejects
  Constrained Baseline (0x80617006) produced by libx264 with cabac=0.
- Max 1 reference frame, zero B-frames (-bf 0): the PSP Media Engine AVC decoder
  rejects >3 refs or B-frame reordering with 0x80628002.
- 48-frame GOP (-g 48): keeps keyframes every ~2-3 seconds for instant seeking.
- 48 kHz stereo AAC-LC (128k) + -movflags +faststart: clean seeking & playback.

Usage:
    python3 tools/encode_psp_video.py input.mkv -o out_dir/
    python3 tools/encode_psp_video.py input_dir/ -o out_dir/ --nvenc
"""
import argparse
import json
import subprocess
import sys
from pathlib import Path

VIDEO_EXTS = {".mp4", ".mkv", ".avi", ".mov", ".m4v", ".webm"}


def build_cmd(src: Path, dst: Path, nvenc: bool, cuda_decode: bool, cq: int, gop: int) -> list[str]:
    base = ["ffmpeg", "-y", "-loglevel", "error"]
    if nvenc and cuda_decode:
        vf = (
            "scale_cuda=480:272:force_original_aspect_ratio=decrease,"
            "hwdownload,format=nv12,pad=480:272:(ow-iw)/2:(oh-ih)/2"
        )
        base += ["-hwaccel", "cuda", "-hwaccel_output_format", "cuda", "-i", str(src)]
    else:
        vf = "scale=480:272:force_original_aspect_ratio=decrease,pad=480:272:(ow-iw)/2:(oh-ih)/2"
        base += ["-i", str(src)]

    base += ["-map", "0:v:0", "-map", "0:a:0", "-vf", vf]

    if nvenc:
        base += [
            "-c:v", "h264_nvenc",
            "-profile:v", "main",
            "-level", "3.0",
            "-pix_fmt", "yuv420p",
            "-bf", "0",
            "-g", str(gop),
            "-rc", "vbr",
            "-cq", str(cq),
            "-b:v", "0",
            "-maxrate", "1500k",
            "-bufsize", "3000k",
            "-preset", "p1",
        ]
    else:
        base += [
            "-c:v", "libx264",
            "-profile:v", "main",
            "-level", "3.0",
            "-pix_fmt", "yuv420p",
            "-x264-params", f"ref=1:bframes=0:keyint={gop}:min-keyint=12",
            "-g", str(gop),
            "-crf", str(cq),
            "-preset", "veryfast",
        ]

    base += [
        "-c:a", "aac",
        "-ar", "48000",
        "-ac", "2",
        "-b:a", "128k",
        "-movflags", "+faststart",
        str(dst),
    ]
    return base


def make_thm(video: Path, thm: Path, timestamp: str = "00:01:00") -> None:
    cmd = [
        "ffmpeg", "-y", "-loglevel", "error",
        "-ss", timestamp, "-i", str(video),
        "-frames:v", "1",
        "-vf", "scale=160:120:force_original_aspect_ratio=increase,crop=160:120",
        "-f", "image2", str(thm),
    ]
    if subprocess.run(cmd).returncode != 0:
        # Fallback for short clips
        cmd[cmd.index("-ss") + 1] = "00:00:01"
        subprocess.run(cmd, check=False)


def verify(path: Path) -> tuple[bool, str]:
    out = subprocess.check_output(
        [
            "ffprobe", "-v", "error",
            "-select_streams", "v:0",
            "-show_entries", "stream=codec_name,profile,level,width,height,has_b_frames",
            "-of", "json", str(path),
        ],
        text=True,
    )
    streams = json.loads(out).get("streams", [])
    if not streams:
        return False, "no video stream"
    s = streams[0]
    ok = (
        s.get("codec_name") == "h264"
        and s.get("profile") == "Main"
        and int(s.get("level", 0)) == 30
        and int(s.get("width", 0)) == 480
        and int(s.get("height", 0)) == 272
        and int(s.get("has_b_frames", 1)) == 0
    )
    return ok, json.dumps(s)


def encode_one(src: Path, out_dir: Path, nvenc: bool, cq: int, gop: int, thm: bool) -> bool:
    dst = out_dir / f"{src.stem}.mp4"
    print(f"Encoding: {src.name} -> {dst.name}")
    if nvenc:
        r = subprocess.run(build_cmd(src, dst, True, True, cq, gop))
        if r.returncode != 0:
            print("  CUDA decode failed, falling back to CPU decode + NVENC...")
            r = subprocess.run(build_cmd(src, dst, True, False, cq, gop))
    else:
        r = subprocess.run(build_cmd(src, dst, False, False, cq, gop))

    if r.returncode != 0:
        print(f"  FAILED (ffmpeg exit {r.returncode})")
        return False

    ok, detail = verify(dst)
    if not ok:
        print(f"  VERIFY FAILED: {detail}")
        return False

    if thm:
        make_thm(dst, out_dir / f"{src.stem}.THM")
    print(f"  OK ({dst.stat().st_size // (1024 * 1024)} MB)")
    return True


def main() -> int:
    ap = argparse.ArgumentParser(description="Encode videos into PSP-safe H.264 Main L3.0 MP4s.")
    ap.add_argument("input", type=Path, help="Video file or directory of videos")
    ap.add_argument("-o", "--output", type=Path, required=True, help="Output directory")
    ap.add_argument("--nvenc", action="store_true", help="Use NVIDIA h264_nvenc (faster GPU encoding)")
    ap.add_argument("--cq", type=int, default=23, help="Quality value (CRF/CQ, default: 23)")
    ap.add_argument("--gop", type=int, default=48, help="Keyframe interval in frames (default: 48)")
    ap.add_argument("--no-thm", action="store_true", help="Skip generating 160x120 .THM poster thumbnails")
    args = ap.parse_args()

    args.output.mkdir(parents=True, exist_ok=True)
    if args.input.is_file():
        sources = [args.input]
    elif args.input.is_dir():
        sources = sorted(p for p in args.input.iterdir() if p.is_file() and p.suffix.lower() in VIDEO_EXTS)
    else:
        print(f"Input not found: {args.input}", file=sys.stderr)
        return 1

    if not sources:
        print("No matching video files found.", file=sys.stderr)
        return 1

    ok_count = sum(
        encode_one(s, args.output, args.nvenc, args.cq, args.gop, not args.no_thm)
        for s in sources
    )
    print(f"Done: {ok_count}/{len(sources)} encoded cleanly.")
    return 0 if ok_count == len(sources) else 1


if __name__ == "__main__":
    raise SystemExit(main())
