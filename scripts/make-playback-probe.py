"""Regenerate the numbered Windows test clip using Pillow and FFmpeg with libx264."""

from pathlib import Path
import argparse
import subprocess

from PIL import Image, ImageDraw, ImageFont


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ffmpeg", default="ffmpeg")
    args = parser.parse_args()
    output = Path(__file__).resolve().parents[1] / "packaging/windows/diagnostics/FrameOrder60.mp4"
    width, height, count = 960, 540, 720
    label = ImageFont.load_default(size=25)
    digits = ImageFont.load_default(size=180)
    base = Image.new("L", (width, height), 20)
    draw = ImageDraw.Draw(base)
    draw.text((480, 64), "SOURCE FRAME    /    60 FPS", font=label, fill=195, anchor="mm")
    draw.line((120, 355, 839, 355), fill=85, width=3)
    for tick in range(0, count, 60):
        draw.line((120 + tick, 351, 120 + tick, 363), fill=145, width=2)
    draw.text((480, 471), "000   -   719", font=label, fill=180, anchor="mm")
    command = [
        args.ffmpeg, "-hide_banner", "-loglevel", "error", "-y",
        "-f", "rawvideo", "-pixel_format", "gray", "-video_size", f"{width}x{height}",
        "-framerate", "60", "-i", "pipe:0", "-an", "-c:v", "libx264", "-pix_fmt", "yuv420p",
        "-crf", "18", "-g", "120", "-bf", "3", "-x264-params", "b-adapt=0:scenecut=0",
        "-movflags", "+faststart", str(output),
    ]
    with subprocess.Popen(command, stdin=subprocess.PIPE) as encoder:
        for n in range(count):
            frame = base.copy()
            canvas = ImageDraw.Draw(frame)
            canvas.text((480, 210), f"{n:03d}", font=digits, fill=245, anchor="mm")
            canvas.rectangle((116 + n, 337, 124 + n, 360), fill=245)
            for bit in range(10):
                x = 210 + 54 * bit
                canvas.rectangle((x, 397, x + 46, 423), fill=227 if n & (1 << (9 - bit)) else 47)
            encoder.stdin.write(frame.tobytes())
        encoder.stdin.close()
        if encoder.wait():
            raise RuntimeError("Could not encode numbered probe.")

    # Read the barcode from each decoded picture to verify the presentation order.
    strip = subprocess.check_output([
        args.ffmpeg, "-loglevel", "error", "-i", str(output), "-vf", "crop=960:2:0:410",
        "-f", "rawvideo", "-pix_fmt", "gray", "pipe:1",
    ])
    if len(strip) != count * width * 2:
        raise ValueError("Unexpected decoded length.")
    for n in range(count):
        row = strip[n * width * 2 : n * width * 2 + width]
        ordinal = sum((row[233 + 54 * bit] > 128) << (9 - bit) for bit in range(10))
        if ordinal != n:
            raise ValueError(f"Picture {n} has barcode {ordinal}.")


if __name__ == "__main__":
    main()
