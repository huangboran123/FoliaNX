"""Validate and package FoliaNX (.nro + optional folia-sys exefs.nsp + FoliaNX.ovl) into a Switch SD-card release ZIP."""
from argparse import ArgumentParser
from hashlib import sha256
from pathlib import Path
from struct import unpack_from
from zipfile import ZIP_DEFLATED, ZipFile

NAME = "FoliaNX"
DISPLAY_NAME = "浮叶音乐"
AUTHOR = "huangboran"
VERSION = "v0.2.4"
SYS_TID = "42000000000F011A"
ROOT = Path(__file__).resolve().parent.parent


def verify_nro(data: bytes) -> tuple[str, str, str, int, int]:
    if len(data) < 0x100:
        raise ValueError("NRO file is unexpectedly small")
    if data[0x10:0x14] != b"NRO0":
        raise ValueError("Missing NRO0 header magic")

    nro_size, = unpack_from("<I", data, 0x18)
    if nro_size <= 0 or nro_size >= len(data):
        raise ValueError(f"Invalid NRO segment size {nro_size} for total size {len(data)}")

    aset_magic, _aset_ver, icon_off, icon_sz, nacp_off, nacp_sz, romfs_off, romfs_sz = unpack_from(
        "<4sI6Q", data, nro_size
    )
    if aset_magic != b"ASET":
        raise ValueError(f"Expected ASET section at offset {nro_size}, got {aset_magic!r}")
    if icon_sz < 1024:
        raise ValueError(f"Embedded NRO icon is missing or too small ({icon_sz} bytes)")
    if nacp_sz != 0x4000:
        raise ValueError(f"Expected 0x4000-byte NACP, got {nacp_sz}")
    if romfs_sz < 1024:
        raise ValueError(f"Embedded RomFS is missing or too small ({romfs_sz} bytes)")

    nacp_base = nro_size + nacp_off
    title_raw = data[nacp_base + 0x0000 : nacp_base + 0x0200]
    author_raw = data[nacp_base + 0x0200 : nacp_base + 0x0300]
    version_raw = data[nacp_base + 0x3060 : nacp_base + 0x3070]
    actual_title = title_raw.split(b"\x00", 1)[0].decode("utf-8", errors="replace")
    actual_author = author_raw.split(b"\x00", 1)[0].decode("utf-8", errors="replace")
    actual_version = version_raw.split(b"\x00", 1)[0].decode("utf-8", errors="replace")
    return actual_title, actual_author, actual_version, icon_sz, romfs_sz


def verify_pfs0(data: bytes) -> None:
    if len(data) < 0x100 or data[:4] != b"PFS0":
        raise ValueError("Invalid sysmodule exefs.nsp (missing PFS0 header)")


def verify_ovl(data: bytes) -> None:
    if len(data) < 0x100 or data[0x10:0x14] != b"NRO0":
        raise ValueError("Invalid Tesla/Ultrahand overlay .ovl (missing NRO0 header)")


def main() -> None:
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("nro", type=Path, help="Path to built FoliaNX.nro")
    parser.add_argument("--sysmodule", type=Path, default=None, help="Path to built folia-sys exefs.nsp")
    parser.add_argument("--overlay", type=Path, default=None, help="Path to built FoliaNX.ovl")
    parser.add_argument("--borealis-dir", type=Path, default=None, help="Borealis checkout for third-party licenses")
    parser.add_argument("--fonts-dir", type=Path, default=None, help="Fonts directory containing OFL licenses")
    args = parser.parse_args()

    data = args.nro.read_bytes()
    actual_title, actual_author, actual_version, icon_sz, romfs_sz = verify_nro(data)
    if actual_title != DISPLAY_NAME:
        raise ValueError(f"Expected NACP title {DISPLAY_NAME!r}, got {actual_title!r}")
    if actual_author != AUTHOR:
        raise ValueError(f"Expected NACP author {AUTHOR!r}, got {actual_author!r}")
    if actual_version != VERSION:
        raise ValueError(f"Expected NACP version {VERSION!r}, got {actual_version!r}")

    sys_data = None
    if args.sysmodule:
        sys_data = args.sysmodule.read_bytes()
        verify_pfs0(sys_data)

    ovl_data = None
    if args.overlay:
        ovl_data = args.overlay.read_bytes()
        verify_ovl(ovl_data)

    dist = ROOT / "dist"
    dist.mkdir(parents=True, exist_ok=True)

    nro_out = dist / f"{NAME}.nro"
    zip_out = dist / f"{NAME}-Switch.zip"
    nro_out.write_bytes(data)

    files = [nro_out]
    if sys_data is not None:
        sys_out = dist / "exefs.nsp"
        sys_out.write_bytes(sys_data)
        files.append(sys_out)
    if ovl_data is not None:
        ovl_out = dist / f"{NAME}.ovl"
        ovl_out.write_bytes(ovl_data)
        files.append(ovl_out)

    sd_dir = f"switch/{NAME}"
    nro_entry = f"{sd_dir}/{NAME}.nro"
    sys_dir = f"atmosphere/contents/{SYS_TID}"
    ovl_entry = f"switch/.overlays/{NAME}.ovl"

    with ZipFile(zip_out, "w", ZIP_DEFLATED, compresslevel=9) as zf:
        zf.write(nro_out, nro_entry)
        zf.write(ROOT / "README.md", f"{sd_dir}/README.md")
        home_md = ROOT / "HOME-MENU.md"
        if home_md.exists():
            zf.write(home_md, f"{sd_dir}/HOME-MENU.md")

        # Include Atmosphère sysmodule (folia-sys) for background playback + game volume mixing
        if sys_data is not None:
            zf.writestr(f"{sys_dir}/exefs.nsp", sys_data)
            toolbox_json = ROOT / "sysmodule" / "toolbox.json"
            if toolbox_json.exists():
                zf.write(toolbox_json, f"{sys_dir}/toolbox.json")
            zf.writestr(f"{sys_dir}/flags/boot2.flag", b"")

        # Include Tesla / Ultrahand Overlay (.ovl) for in-game control & floating lyrics
        if ovl_data is not None:
            zf.writestr(ovl_entry, ovl_data)

        # Include Borealis, third-party decoder/overlay & font licenses
        if args.borealis_dir and args.borealis_dir.exists():
            extern = args.borealis_dir / "library" / "lib" / "extern"
            candidates = [
                (args.borealis_dir / "LICENSE", "Borealis-LICENSE.txt"),
                (args.borealis_dir / "NOTICE", "Borealis-NOTICE.txt"),
                (extern / "nanovg/LICENSE", "NanoVG-LICENSE.txt"),
                (extern / "yoga/LICENSE", "Yoga-LICENSE.txt"),
                (extern / "fmt/LICENSE", "fmt-LICENSE.txt"),
                (extern / "tweeny/LICENSE", "Tweeny-LICENSE.txt"),
                (args.borealis_dir / "resources/material/LICENSE.txt", "MaterialIcons-LICENSE.txt"),
            ]
            for src_path, dst_name in candidates:
                if src_path.exists():
                    zf.write(src_path, f"{sd_dir}/licenses/{dst_name}")

        extra_licenses = [
            (ROOT / "third_party/dr_libs/LICENSE.txt", "dr_libs-LICENSE.txt"),
            (ROOT / "third_party/libtesla/LICENSE.txt", "libtesla-LICENSE.txt"),
            (ROOT / "third_party/faad2/COPYING", "FAAD2-COPYING.txt"),
            (ROOT / "third_party/alac/APPLE_LICENSE.txt", "ALAC-LICENSE.txt"),
            (ROOT / "third_party/opus/COPYING", "libopus-COPYING.txt"),
            (ROOT / "third_party/opus/LICENSE_PLEASE_READ.txt", "libopus-LICENSE_PLEASE_READ.txt"),
        ]
        for src_path, dst_name in extra_licenses:
            if src_path.exists():
                zf.write(src_path, f"{sd_dir}/licenses/{dst_name}")

        if args.fonts_dir and args.fonts_dir.exists():
            for ofl in ("NotoSansSC-OFL.txt", "NotoSerifSC-OFL.txt", "NotoSansKR-OFL.txt"):
                p = args.fonts_dir / ofl
                if p.exists():
                    zf.write(p, f"{sd_dir}/licenses/{ofl}")

    with ZipFile(zip_out) as zf:
        if zf.testzip() is not None or zf.read(nro_entry) != data:
            raise ValueError("Release ZIP failed CRC or NRO payload check")
        if sys_data is not None and zf.read(f"{sys_dir}/exefs.nsp") != sys_data:
            raise ValueError("Release ZIP failed sysmodule payload check")
        if ovl_data is not None and zf.read(ovl_entry) != ovl_data:
            raise ValueError("Release ZIP failed overlay payload check")

    files.append(zip_out)
    sums = "".join(f"{sha256(f.read_bytes()).hexdigest()}  {f.name}\n" for f in files)
    (dist / "SHA256SUMS.txt").write_text(sums, encoding="utf-8", newline="\n")

    extra_info = ""
    if sys_data is not None:
        extra_info += f", sys={len(sys_data)}B"
    if ovl_data is not None:
        extra_info += f", ovl={len(ovl_data)}B"
    print(f"{DISPLAY_NAME} ({NAME}) {actual_version} by {actual_author} verified: icon={icon_sz}B, romfs={romfs_sz}B, nro={len(data)}B{extra_info}")
    print(sums, end="")


if __name__ == "__main__":
    main()
