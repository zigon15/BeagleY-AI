"""Prepare the J722S CSI driver and RM assignments for the MCU R5F."""

import re
import struct
import sys
import xml.etree.ElementTree as ET
from pathlib import Path


def resources(cfg):
    # MCU host 30 has direct routes for DMASS1 virtual interrupts 16..23.
    # Neither MAIN R5F nor Linux runs in this project. Move the MAIN grant,
    # narrowing its interrupt range to the MCU route 16 -> IRQ 129.
    sbl = (cfg / "boardcfg_sbldata_blob.bin").read_bytes()
    kind, offset, length = struct.unpack_from("<HHH", sbl, 10)
    old = new = sbl[offset:offset+length]
    if kind != 12 or len(old) != length:
        raise ValueError("Unrecognized RM table")
    for dev, sub, start, count in [(199, 14, 8, 32), (199, 33, 0, 32),
                                    (200, 10, 22, 18), (200, 13, 12344, 64)]:
        resource = (dev << 6) | sub
        before = struct.pack("<HHHBB", start, count, resource, 38, 0)
        if new.count(before) != 1:
            raise ValueError(f"Unexpected DMASS1 assignment {resource}")
        if sub == 10:
            start, count = 16, 1
        new = new.replace(before, struct.pack("<HHHBB", start, count, resource, 30, 0))
    return old, new


def provision(cfg, out):
    old, new = resources(cfg)
    # The SCI Server embeds its own copy of the RM assignments.
    sources = [out] if out.is_file() else [
        cfg / "boardcfg_blob.bin", cfg / "boardcfg_sbldata_blob.bin", out / "sbl.bin"]
    for source in sources:
        data = source.read_bytes()
        if data.count(old) != 1:
            raise ValueError(f"Unexpected RM table in {source}")
        name = "camera.bin" if source.name == "sbl.bin" else source.name
        (source if out.is_file() else out / name).write_bytes(data.replace(old, new))


def tuning(src, out):
    # TI IMX219 linear RAW10 tuning: the DCC parser flattens 12 filters
    # with four 6x6 phases each into the FCP coefficient array.
    xml = (src / "IMX219_flxd_cfa.xml").read_text()
    filters = xml.split("//FirCoefs")[1]
    coeff = re.findall(r"-?\d+", re.sub(r"//[^\n]*", "", filters))
    if len(coeff) != 1728:
        raise ValueError("Unexpected IMX219 CFA layout")
    header = "static Fcp_CfaConfig cfa = {\n    .coeff = {" + ",".join(coeff) + "},\n"
    for name, key in [("gradHzPh", "GradHzMask"), ("gradVtPh", "GradVtMask"),
                      ("intsBitField", "IntensityMask"), ("intsShiftPh", "IntensityShift"),
                      ("thr", "Thr"), ("coreSel", "bitMaskSel"), ("coreBlendMode", "blendMode")]:
        rows = re.findall(r"(\{[0-9, ]+\}),?\s*//(?:Set[01])?" + key, xml)
        if len(rows) != (1 if name.startswith("core") else 2):
            raise ValueError(f"Missing IMX219 {key}")
        values = rows[0] if len(rows) == 1 else "{" + ",".join(rows) + "}"
        header += f"    .{name} = {values},\n"
    header += "};\n"
    for name, filename, n in [("decomp", "lut_remap_10bto16b", 639),
                               ("meterLut", "lut_remap_16bto10b", 639),
                               ("tone", "lut_viss_fcc_gamma", 513)]:
        values = [int(x) for x in (src / (filename + ".txt")).read_text().split()]
        if (len(values) != n or values != sorted(values) or values[0] != 0 or
                values[-1] != (65535 if name == "decomp" else 1023)):
            raise ValueError(f"Unexpected IMX219 {filename}")
        header += f"static uint32_t {name}[] = {{" + ",".join(map(str, values)) + "};\n"
    out.write_text(header)


def denoise(src, out):
    """Extract the single linear RAW10 profile supplied for the IMX219."""
    def profile(name, tag, count):
        xml = ET.parse(src / f"IMX219_viss_{name}.xml")
        packages = xml.findall(f".//parameter_package/{tag}")
        if int(xml.findtext("dcc_header/camera_module_id")) != 219 or len(packages) != 1:
            raise ValueError(f"Unexpected sensor or region count: {name}")
        body = re.sub(r"//[^\n]*", "", packages[0].text)
        values = [int(v) for v in re.findall(r"-?\d+", body)]
        if len(values) != count or values[0] != 1:
            raise ValueError(f"Unexpected IMX219 {name} profile")
        return values

    def array(values):
        return "{" + ",".join(map(str, values)) + "}"

    dpc = profile("otf_dpc", "cfg_rawfe_dpc_otf", 17)
    nsf = profile("nsf4", "cfg_nsf4v_dcc", 258)
    # The three 4x12 arrays are X, Y and slope, one curve per Bayer site.
    # This sensor profile disables lens shading and uses unity WB as a
    # placeholder. The camera task supplies the current gains at run time.
    if nsf[2] or any(nsf[151:-4]) or nsf[-4:] != [512]*4:
        raise ValueError("Unexpected NSF4 shading or WB settings")
    header = f"""static const uint32_t dpcThreshold[8] = {array(dpc[1::2])};
static const uint32_t dpcSlope[8] = {array(dpc[2::2])};
enum {{ NSF_MODE = {nsf[1]}, NSF_KNEE = {nsf[3]} }};
static const uint32_t noiseScale[3] = {array(nsf[4:7])};
static const int32_t noiseCurve[4][12][3] = {{
"""
    for site in range(4):
        base = 7+12*site
        row = [array(nsf[i:i+97:48]) for i in range(base, base+12)]
        header += "    " + array(row) + ",\n"
    out.write_text(header + "};\n")


def drivers(src, out):
    # SDK supplies these files only in its MAIN R5 library. Compile them with
    # the MCU's ABI and interrupt IDs. Leave the installed SDK untouched.
    files = list((src / "csirx/v0").rglob("*.c")) + list((src / "fvid2/v0").glob("*.c"))
    for path in files:
        text = path.read_text()
        if path.name == "fvid2_drvMgr.c":
            # The SDK's printf takes a blocking mutex even from callbacks.
            # Use the application's error counters and task-level reports.
            text = "#undef FVID2_CFG_TRACE_ENABLE\n" + text
        if path.name == "csirx_soc.c":
            # The stock SDK waits indefinitely when a ribbon is missing.
            text, count = re.subn(r"(while\s*\((?:value != 0x1U|0U ==[^;{}]+)\)\s*\{)",
                                  r"\1\n            if (!--budget) { cameraPhyTimeout = 1; return; }", text)
            if count != 6:
                raise ValueError("Unexpected D-PHY wait loops")
            for name in ("CoreLaneReady", "CoreCommonReady"):
                i = text.index("{", text.index("void CsirxDrv_dphyrx"+name))
                text = text[:i+1] + "\n    unsigned budget = 2000000;\n" + text[i+1:]
            text = "volatile unsigned cameraPhyTimeout;\n" + text
        if path.name == "csirx_drv.c":
            text = text.replace("ClockP_sleep(1U)", "ClockP_usleep(1000U)")
        (out / path.name).write_text(text)


if __name__ == "__main__":
    {"drivers": drivers, "provision": provision, "tuning": tuning,
     "denoise": denoise}[sys.argv[1]](*map(Path, sys.argv[2:]))
