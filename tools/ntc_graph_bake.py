"""Offline, opt-in RTXNTC v0.10.1-beta conversion for opaque graph bakes."""
import argparse
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile


# name, channel swizzle, manifest semantics, BC target, expected DXGI format
# See MaterialGraphBake::Evaluate and TextureCompression::TargetFormat.
SLOTS = (
    ("BaseColor", "RGB", {"Albedo": "RGB"}, "BC7", 99),  # BC7_UNORM_SRGB
    ("Normal", "RG", {"Normal": "RG"}, "BC5", 83),
    ("MetallicRoughness", "RG", {"Metallic": "R", "Roughness": "G"}, "BC5", 83),
    ("AO", "R", {"AO": "R"}, "BC4", 80),
)


def image_size(path):
    with path.open("rb") as file:
        header = file.read(26)
    if len(header) != 26 or header[:16] != b"\x89PNG\r\n\x1a\n\0\0\0\rIHDR":
        raise ValueError(f"{path}: expected a PNG graph bake")
    width, height, depth, kind = struct.unpack(">IIBB", header[16:])
    if not width or not height or depth != 8 or kind not in (2, 6):
        raise ValueError(f"{path}: expected an RGB or RGBA 8-bit PNG")
    return width, height


def manifest(base, directory):
    suffix = "_BaseColor.png"
    if not base.name.endswith(suffix):
        raise ValueError(f"Expected a graph bake ending in {suffix}")
    size = image_size(base)
    textures = []
    for slot, channels, semantics, bc, _ in SLOTS:
        path = base.with_name(f"{base.name[:-len(suffix)]}_{slot}.png")
        if not path.exists():
            continue
        if image_size(path) != size:
            raise ValueError(f"{path}: size differs from BaseColor {size}; bake at a common resolution")
        textures.append({
            "name": slot, "fileName": Path(os.path.relpath(path, directory)).as_posix(),
            "bcFormat": bc, "channelSwizzle": channels, "isSRGB": slot == "BaseColor",
            "semantics": semantics,
        })
    return {"width": size[0], "height": size[1], "textures": textures}


def check_dds(path, width, height, dxgi):
    """Verify the CLI's DX10 Texture2D header, channel format and mip payload."""
    with path.open("rb") as file:
        header = file.read(148)
    if len(header) != 148 or header[:4] != b"DDS " or header[84:88] != b"DX10":
        raise ValueError(f"{path}: expected a DX10 DDS")
    size, _, h, w, _, _, mips = struct.unpack_from("<7I", header, 4)
    fmt, dimension, _, count = struct.unpack_from("<4I", header, 128)
    if (size, w, h, fmt, dimension, count) != (124, width, height, dxgi, 3, 1):
        raise ValueError(f"{path}: wrong DDS size or format (expected {width}x{height}, DXGI {dxgi})")
    if not 1 <= mips <= max(width, height).bit_length() or (max(w, h) > 4 and mips == 1):
        raise ValueError(f"{path}: invalid or missing mip chain")
    block_bytes = 8 if dxgi == 80 else 16
    length = 148
    for _ in range(mips):
        length += ((w + 3) // 4) * ((h + 3) // 4) * block_bytes
        w, h = max(w // 2, 1), max(h // 2, 1)
    if path.stat().st_size != length:
        raise ValueError(f"{path}: invalid DDS payload length")
    return {"file": f"dds/{path.name}", "bytes": length, "mips": mips, "dxgi": dxgi}


def convert(base, output, cli, bpp, backend, *, no_coop_vec=False):
    base, output, cli = base.resolve(), output.absolute(), cli.resolve(strict=True)
    if not cli.is_file() or (os.name == "nt" and cli.suffix.lower() != ".exe"):
        raise ValueError("Pass the NVIDIA ntc-cli executable, not a shell script")
    if not 1.0 <= bpp <= 20.0 or backend not in ("vk", "dx12"):
        raise ValueError("Expected 1..20 bits/pixel and vk or dx12")
    if output.exists() or output.is_symlink():
        raise FileExistsError(f"Refusing to overwrite {output}")
    data = manifest(base, output)
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="ntc-", dir=output.parent) as temp:
        # The staging folder has one more parent than the published one.
        stage = Path(temp) / "bundle"
        dds = stage / "dds"
        dds.mkdir(parents=True)
        recipe = stage / "manifest.json"
        recipe.write_text(json.dumps(manifest(base, stage), indent=2), encoding="utf-8")
        package = stage / "material.ntc"
        subprocess.run([str(cli), "--loadManifest", str(recipe), "--generateMips",
                        "--compress", "--bitsPerPixel", str(bpp), "--saveCompressed", str(package)],
                       check=True)
        ntc_bytes = package.stat().st_size
        if not ntc_bytes:
            raise ValueError("ntc-cli returned an empty package")
        restore = [str(cli), f"--{backend}", "--loadCompressed", str(package),
                   "--saveImages", str(dds), "--saveMips", "--bcFormat", "auto"]
        if no_coop_vec:
            restore.append("--no-coopVec")
        subprocess.run(restore, check=True)
        formats = {slot: dxgi for slot, _, _, _, dxgi in SLOTS}
        files = {}
        for tex in data["textures"]:
            name = tex["name"]
            files[name] = check_dds(dds / f"{name}.dds", data["width"], data["height"], formats[name])
        dds_bytes = sum(image["bytes"] for image in files.values())
        report = {
            "width": data["width"], "height": data["height"], "target_bpp": bpp,
            "ntc_bytes": ntc_bytes, "dds_bytes": dds_bytes, "combined_bytes": ntc_bytes + dds_bytes,
            "input_png_bytes": sum((output / t["fileName"]).resolve().stat().st_size for t in data["textures"]),
            "dds": files,
        }
        recipe.write_text(json.dumps(data, indent=2), encoding="utf-8")
        (stage / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
        stage.rename(output)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("base", type=Path, help="Opaque graph bake ending in _BaseColor.png (alpha discarded)")
    parser.add_argument("--plan", action="store_true", help="Show a manifest relative to the working directory; no writes")
    parser.add_argument("--cli", type=Path, help="Path to NVIDIA ntc-cli.exe")
    parser.add_argument("--output", type=Path, help="New staging/export directory on the input drive")
    parser.add_argument("--bpp", type=float, default=5.0)
    parser.add_argument("--backend", choices=["vk", "dx12"], default="vk", help="GPU API for BCn export")
    parser.add_argument("--no-coopVec", dest="no_coop_vec", action="store_true",
                        help="Disable Cooperative Vector for BCn export only (DP4a fallback)")
    args = parser.parse_args()
    try:
        if args.plan:
            result = manifest(args.base.resolve(), Path.cwd())
        else:
            if not args.cli or not args.output:
                parser.error("set --cli and --output, or use --plan to inspect inputs")
            result = convert(args.base, args.output, args.cli, args.bpp, args.backend,
                             no_coop_vec=args.no_coop_vec)
        print(json.dumps(result, indent=2))
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"NTC conversion failed: {error}\n")


if __name__ == "__main__":
    main()
