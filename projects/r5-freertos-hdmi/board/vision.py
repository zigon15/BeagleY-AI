"""Build separately replaceable FAT files and their signed firmware descriptors."""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile

from model import CACHE_BASE, CACHE_BYTES


def canonical_depth(network, work):
    """Reproduce the PC-tested FastDepth image for the pinned 11.02 importer."""
    # sPerfSimConfig_t contains two temporary host paths. Paths are not
    # runtime inputs and must not invalidate previously installed P2 files.
    filename = os.fsencode(work/"depth.bin")+b"\0"
    start = network.index(filename)
    if network.count(filename) != 1 or not network.startswith(os.fsencode(work/"depth")+b"\0",start+1024):
        raise ValueError("Unexpected FastDepth performance simulator metadata")
    for offset, label in ((start,b"depth.bin"),(start+1024,b"depth")):
        network[offset:offset+512] = label.ljust(512,b"\0")

    # The serialized graph compiler database (gc.h) retains host addresses
    # for pBufList, pWLList and pWLAuxList. TIDL resolves lists by offset.
    # The final workload also varies in the high byte of its metadata.
    # Only accept the exact known network after normalizing these fields.
    gc, = struct.unpack_from("<I",network,164)
    if gc != 0x22b4c0 or len(network) != 2851904:
        raise ValueError("Unsupported FastDepth graph layout")
    for field in (24,77588,77604):
        struct.pack_into("<Q",network,gc+field,0)
    network[gc+573195] = 0xdf
    if hashlib.sha256(network).hexdigest() != "b4bb069a040944be26d13fd38156326a5c9474dc78b3b0417cd017f65adbc260":
        raise ValueError("FastDepth differs from the validated J722S graph")
    return network


def compile_depth(archive, tools, dest, samples):
    # The 11.01 archive is a source of ONNX weights only. Rebuild against
    # the exact J722S TIDL in the firmware (different network and IO ABIs).
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
        work = Path(tmp)
        (work/"fast-depth.onnx").write_bytes(archive.extractfile("model/fast-depth.onnx").read())
        (work/"input.f32").write_bytes(b"".join(path.read_bytes() for path in samples))
        for name, src in {
            "device_config.cfg": "test/testvecs/config/import/device_config.cfg",
            "ti_cnnperfsim.out": "utils/perfsim/ti_cnnperfsim.out",
            "PC_dsp_test_dl_algo.out": "test/PC_dsp_test_dl_algo.out",
        }.items():
            (work/name).symlink_to(tools/src)
        (work/"import.cfg").write_text(f"""modelType = 2
inputNetFile = "fast-depth.onnx"
outputNetFile = "depth.bin"
outputParamsFile = "depth_io_"
numParamBits = 8
numFeatureBits = 8
inFileFormat = 1
inData = "input.f32"
inElementType = 6
outElementType = 6
numFrames = {len(samples)}
perfSimTool = ./ti_cnnperfsim.out
perfSimConfig = ./device_config.cfg
graphVizTool = ./unused
tidlStatsTool = ./PC_dsp_test_dl_algo.out
addDataConvertToNet = 3
calibrationOption = 7
numFramesBiasCalibration = {len(samples)}
""")
        importer = tools/"utils/tidlModelImport/out"
        log = dest.parent/"fastdepth.log"
        with log.open("wb") as stream:
            subprocess.run([importer/"tidl_model_import.out","import.cfg"],cwd=work,
                           env=dict(os.environ,LD_LIBRARY_PATH=str(importer),TIDL_TOOLS_PATH=str(work)),
                           stdout=stream,stderr=subprocess.STDOUT,check=True,timeout=240)
        report = log.read_text(errors="replace")
        if "Successful Workload Creation" not in report or "ERROR" in report or "failed" in report:
            raise RuntimeError(f"FastDepth compilation failed: {log}")
        network = bytearray((work/"depth.bin").read_bytes())
        (dest/"depth.bin").write_bytes(canonical_depth(network,work))
        shutil.copyfile(work/"depth_io_1.bin",dest/"depth.io")


def build(sdk, tools, obj):
    assets = {}
    for name, (_, filename, digest) in json.loads(Path(__file__).with_name("assets.json").read_text()).items():
        path = sdk/filename
        if not path.exists() or hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise ValueError(f"Missing or incorrect {path}; run the HDMI model stage of setup.py")
        assets[name] = path
    assets["elephant"] = obj/"elephant.jpg"
    dest = obj/"models"
    dest.mkdir(exist_ok=True)
    def sample(src, dst, w, h, mode):
        subprocess.run([obj/"samples",assets[src],dst,str(w),str(h),mode],check=True)
        return dst
    lines = ["#pragma once", '#include "model_layout.h"', '#include "vision.h"',
             "typedef struct { const char *path; uint32_t address, bytes; uint8_t sha[32]; } ModelFile;",
             "typedef struct { ModelFile net, io, reference; } ModelFiles;",
             "static const ModelFiles files[SCENE_COUNT] = {"]
    cursor = CACHE_BASE + (16 << 20)
    if (obj/"data.img").stat().st_size > cursor-CACHE_BASE:
        raise ValueError("Base models exceed the first 16 MiB of model DDR")
    for name, photo, w, h in (("faces","portrait",416,416), ("classify","elephant",224,224),
                              ("pose","human",640,640), ("depth","objects",224,224),
                              ("pose6d","objects",640,480)):
        ref = sample(photo,dest/(name+".ref"),w,h,name)
        with tarfile.open(assets[name]) as archive:
            if name == "depth":
                calibration = [sample(src,obj/(src+".f32"),224,224,name)
                               for src in ("elephant","portrait","human","objects")]
                compile_depth(archive,tools,dest,calibration)
            else:
                for suffix, ext in (("net.bin","bin"),("io_1.bin","io")):
                    data = archive.extractfile("artifacts/subgraph_0_tidl_"+suffix).read()
                    (dest/(name+"."+ext)).write_bytes(data)
            if name == "classify":
                labels = re.findall(r"^  name: (.+)",archive.extractfile("dataset.yaml").read().decode(),re.M)
                if len(labels) != 1000:
                    raise ValueError("Expected 1000 ImageNet labels")
                short = [label.split(",")[0].strip("'")[:24] for label in labels]
                (obj/"imagenet.h").write_text("static const char *const imagenet[] = {\n" +
                                             ",\n".join(map(json.dumps,short)) + "\n};\n")
        net, io = dest/(name+".bin"), dest/(name+".io")
        desc = io.read_bytes()
        if (net.read_bytes()[:4] != bytes.fromhex("23042620") or len(desc) != 378392 or
                struct.unpack_from("<I",desc,2072)[0] != w or struct.unpack_from("<I",desc,2584)[0] != h):
            raise ValueError(f"Unexpected TIDL version or dimensions: {name}")
        lines.append(f"    [{name.upper()}] = {{")
        for path in (net,io,ref):
            data = path.read_bytes()
            digest = ",".join(map(str,hashlib.sha256(data).digest()))
            lines.append(f'        {{"/data/{path.name}", 0x{cursor:08x}U, {len(data)}U, {{{digest}}}}},')
            cursor += (len(data)+4095) & ~4095
        lines.append("    },")
    if cursor > CACHE_BASE+CACHE_BYTES:
        raise ValueError("Model files exceed DDR cache")
    (obj/"model_files.h").write_text("\n".join(lines+["};",""]))


if __name__ == "__main__":
    build(*(Path(s).resolve() for s in sys.argv[1:]))
