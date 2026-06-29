#!/usr/bin/env python3
"""Visual regression comparison for CTR native renderer.

Compares reference frames against test frames using SSIM.
Generates diff images for any frames below the similarity threshold.

Usage:
    python tools/compare_frames.py reference/ test/ [--threshold 0.95]
    python tools/compare_frames.py reference/ test/ --generate-diff
"""
import argparse
import sys
from pathlib import Path

try:
    from PIL import Image
    import numpy as np
except ImportError:
    print("Install dependencies: uv pip install pillow numpy", file=sys.stderr)
    sys.exit(1)


def ssim_channel(a, b, C1=6.5025, C2=58.5225):
    """Compute SSIM for a single channel (float64 arrays, values 0-255)."""
    mu_a = a.mean()
    mu_b = b.mean()
    sigma_a_sq = ((a - mu_a) ** 2).mean()
    sigma_b_sq = ((b - mu_b) ** 2).mean()
    sigma_ab = ((a - mu_a) * (b - mu_b)).mean()

    num = (2 * mu_a * mu_b + C1) * (2 * sigma_ab + C2)
    den = (mu_a**2 + mu_b**2 + C1) * (sigma_a_sq + sigma_b_sq + C2)
    return num / den


def compute_ssim(img_a, img_b):
    """Compute mean SSIM across RGB channels."""
    a = np.asarray(img_a, dtype=np.float64)
    b = np.asarray(img_b, dtype=np.float64)
    if a.shape != b.shape:
        return 0.0
    channels = min(a.shape[2], 3) if a.ndim == 3 else 1
    if a.ndim == 2:
        return ssim_channel(a, b)
    return np.mean([ssim_channel(a[:, :, c], b[:, :, c]) for c in range(channels)])


def generate_diff_image(img_a, img_b):
    """Generate a highlighted diff image (red = different pixels)."""
    a = np.asarray(img_a, dtype=np.int16)
    b = np.asarray(img_b, dtype=np.int16)
    if a.shape != b.shape:
        return None
    diff = np.abs(a - b).astype(np.uint8)
    if diff.ndim == 3:
        diff_gray = diff.max(axis=2)
    else:
        diff_gray = diff
    result = np.asarray(img_a, dtype=np.uint8).copy()
    mask = diff_gray > 2
    if result.ndim == 3:
        result[mask, 0] = 255
        result[mask, 1] = 0
        result[mask, 2] = 0
    return Image.fromarray(result)


def main():
    parser = argparse.ArgumentParser(description="Compare CTR renderer frames")
    parser.add_argument("reference", type=Path, help="Directory with reference PNGs")
    parser.add_argument("test", type=Path, help="Directory with test PNGs")
    parser.add_argument("--threshold", type=float, default=0.95, help="SSIM threshold for PASS")
    parser.add_argument("--generate-diff", action="store_true", help="Save diff images")
    parser.add_argument("--diff-dir", type=Path, default=None, help="Output dir for diffs")
    args = parser.parse_args()

    if not args.reference.is_dir():
        print(f"ERROR: {args.reference} is not a directory", file=sys.stderr)
        return 1
    if not args.test.is_dir():
        print(f"ERROR: {args.test} is not a directory", file=sys.stderr)
        return 1

    ref_files = sorted(args.reference.glob("frame_*.png"))
    if not ref_files:
        ref_files = sorted(args.reference.glob("frame_*.bmp"))
    if not ref_files:
        print("ERROR: No reference frames found (frame_*.png or frame_*.bmp)", file=sys.stderr)
        return 1

    diff_dir = args.diff_dir or (args.test / "diffs")
    if args.generate_diff:
        diff_dir.mkdir(parents=True, exist_ok=True)

    passed = 0
    failed = 0
    missing = 0

    for ref_path in ref_files:
        stem = ref_path.stem
        test_path = args.test / ref_path.name
        if not test_path.exists():
            test_path = args.test / (stem + ".bmp")
        if not test_path.exists():
            print(f"  MISSING  {stem}")
            missing += 1
            continue

        ref_img = Image.open(ref_path).convert("RGB")
        test_img = Image.open(test_path).convert("RGB")
        score = compute_ssim(ref_img, test_img)

        if score >= args.threshold:
            print(f"  PASS     {stem}  (SSIM={score:.4f})")
            passed += 1
        else:
            print(f"  FAIL     {stem}  (SSIM={score:.4f} < {args.threshold})")
            failed += 1
            if args.generate_diff:
                diff_img = generate_diff_image(ref_img, test_img)
                if diff_img:
                    diff_img.save(diff_dir / f"{stem}_diff.png")

    print(f"\nResults: {passed} passed, {failed} failed, {missing} missing")
    return 1 if failed > 0 else 0


if __name__ == "__main__":
    sys.exit(main())
