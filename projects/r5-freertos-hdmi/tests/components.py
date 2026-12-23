"""Check each signed application's linked components and active cores."""
from pathlib import Path
import re
import struct
import subprocess
import sys


BUILD = Path(__file__).resolve().parents[3] / "build"
FEATURES = {
    "cameraTaskStart", "displayStart", "renderBatch", "plotRender",
    "networkOpen", "TIDL_VISION_FXNS", "bcdmaOpen",
}
MODULES = {
    "camera": {"wkup": set(), "mcu": {"cameraTaskStart"}},
    "preview": {"wkup": set(), "mcu": {"cameraTaskStart", "displayStart"}},
    "plots": {"wkup": set(), "mcu": {"displayStart", "renderBatch", "plotRender"}},
    "inference": {"wkup": set(), "dsp": {"networkOpen", "TIDL_VISION_FXNS"}},
    "hdmi": {
        "wkup": {"plotRender"},
        "mcu": {"cameraTaskStart", "displayStart", "renderBatch", "bcdmaOpen"},
        "dsp": {"networkOpen", "TIDL_VISION_FXNS"},
    },
}
CORE_IDS = {"wkup": 1, "mcu": 0, "dsp": 3}


def headers():
    """Compile each family without unrelated include paths, SDK or mailbox."""
    groups = [
        (["core/dma/transfer.h", "media/frame.h", "media/geometry.h"], []),
        (["graphics/graphics.h", "graphics/render.h", "plot/plot.h"],
         ["core", "core/dma", "media", "graphics"]),
        (["camera/camera.h", "display/display.h", "display/video.h"], ["media", "core"]),
        (["inference/network.h", "storage/asset.h"], ["core"]),
        (["vision/vision.h", "vision/vision_ops.h"], ["media", "core", "inference"]),
    ]
    for names, deps in groups:
        for header in names:
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsyntax-only",
                            *["-Isrc/"+d for d in deps], "-include", "src/"+header,
                            "-x", "c", "/dev/null"], cwd=BUILD.parent, check=True)
    print("@INFO Independent public C11 headers passed\r")


def check(project):
    name = "r5-freertos-" + project
    base = BUILD / name
    obj = base / "work/obj"
    container = (obj / "app.multicore").read_bytes()
    magic, count, device, _ = struct.unpack_from("<4sIII", container)
    assert magic == b"MSTR" and device == 55 and count == len(MODULES[project]), name
    indexes = dict(struct.iter_unpack("<II", container[16:16+count*8]))
    assert set(indexes) == {CORE_IDS[core] for core in MODULES[project]}, name
    for core, required in MODULES[project].items():
        offset = indexes[CORE_IDS[core]]
        image = (obj / core / f"{core}.rprc").read_bytes()
        assert container[offset:offset+len(image)] == image, (name, core)
        symbols = (obj / core / f"{core}.map").read_text()
        linked = {f for f in FEATURES if re.search(r"\b"+f+r"\b", symbols)}
        assert linked == required, (name, core, linked, required)
    app = (obj / "app").read_bytes()
    assert app.endswith(container) and (base / "sd/stage/boot/app").read_bytes() == app, name
    if project == "inference":
        for asset in ("net.bin", "io.bin"):
            assert app.count((obj / "dsp" / asset).read_bytes()) == 1
    if project != "hdmi":
        assert not (base / "sd/stage/data").exists(), name
    print(f"@INFO {name} core selection, link maps and staged application passed\r")


if __name__ == "__main__":
    headers()
    if sys.argv[1:] != ["--headers-only"]:
        for project in sys.argv[1:] or MODULES:
            check(project)
