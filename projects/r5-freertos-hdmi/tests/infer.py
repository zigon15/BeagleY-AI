"""Compare TI's reference and DSP/MMA emulation flows for every HDMI network."""

from pathlib import Path
from array import array
from concurrent.futures import ThreadPoolExecutor
import subprocess
import sys

runner, work = map(Path, sys.argv[1:])
# TI's test file reader expects floats; the network consumes uint8 at unit scale.
pixels = (work / "input.bin").read_bytes()
assert len(pixels) == 3 * 512 * 512
(work / "rgb.f32").write_bytes(array("f", iter(pixels)).tobytes())
(work / "mask.bin").unlink(missing_ok=True)
(work / "list.txt").write_text("1 infer.txt\n0\n")
(work / "infer.txt").write_text("""\
netBinFile = "../dsp/net.bin"
ioConfigFile = "../dsp/io_1.bin"
inFileFormat = 1
flowCtrl = 1
inData = "rgb.f32"
outData = "mask.bin"
numFrames = 1
writeOutput = 1
postProcType = 0
debugTraceLevel = 0
""")
def run(*options, cwd=work):
    completed = subprocess.run([runner, "list.txt", *options], cwd=cwd, check=True,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
    if any(word in completed.stdout.lower() for word in (b"warning", b"error", b"failed")):
        raise RuntimeError(completed.stdout.decode(errors="replace"))


run()
mask = (work / "mask.bin").read_bytes()
assert len(mask) == 128 * 128 and max(mask) < 32 and len(set(mask)) > 1
# Exercise the compiled data flow with TI's native C DSP and MMA kernels.
(work / "target.bin").unlink(missing_ok=True)
run("--flowCtrl", "12", "--outData", "target.bin")
assert (work / "target.bin").read_bytes() == mask
print("@INFO SS-8610 reference and target data flow matched on all 16384 labels\r")

photo = (work.parent / "dsp/elephant.bin").read_bytes()
assert len(photo) == 3 * 416 * 416
(work / "elephant.f32").write_bytes(array("f", iter(photo)).tobytes())
subprocess.run([work/"detection_layer",work.parent/"dsp/yolo.bin",work/"detector.bin"],check=True)
for mode, filename in [(1, "reference.bin"), (12, "detections.bin")]:
    (work / filename).unlink(missing_ok=True)
    run("--netBinFile", "detector.bin", "--ioConfigFile", "../dsp/yolo_io.bin",
        "--inData", "elephant.f32", "--outData", filename, "--flowCtrl", str(mode))
boxes = (work / "detections.bin").read_bytes()
assert len(boxes) == 200 * 6 * 4 and boxes == (work / "reference.bin").read_bytes()
print("@INFO OD-8200 reference and target data flow matched on both output tensors\r")


def compare(model):
    name, elements, byte_input = model
    folder = work/name
    folder.mkdir(exist_ok=True)
    (folder/"list.txt").write_text("1 infer.txt\n0\n")
    data = (work.parent/"dsp/models"/(name+".ref")).read_bytes()
    if byte_input:
        data = array("f",iter(data)).tobytes()
    (folder/"input.f32").write_bytes(data)
    net = f"../../dsp/models/{name}.bin"
    if name in ("faces","pose","pose6d"):
        subprocess.run([work/"detection_layer",folder/net,folder/"detector.bin"],check=True)
        net = "detector.bin"
    (folder/"infer.txt").write_text(f"""netBinFile = "{net}"
ioConfigFile = "../../dsp/models/{name}.io"
inFileFormat = 1
flowCtrl = 1
inData = "input.f32"
numFrames = 1
writeOutput = 1
postProcType = 0
debugTraceLevel = 0
""")
    for mode, filename in [(1,"reference.bin"),(12,"target.bin")]:
        (folder/filename).unlink(missing_ok=True)
        run("--outData",filename,"--flowCtrl",str(mode),cwd=folder)
    result = (folder/"target.bin").read_bytes()
    assert len(result) == elements*4 and result == (folder/"reference.bin").read_bytes(), name
    print(f"@INFO {name}: {elements} float outputs match TI reference and target flow\r")


with ThreadPoolExecutor(3) as pool:
    list(pool.map(compare,[("faces",1200,True),("classify",1000,True),("pose",11400,False),
                           ("depth",50176,False),("pose6d",3000,False)]))
