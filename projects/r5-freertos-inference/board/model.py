"""Extract only the two pinned SS-8610 artifacts for the signed image."""
import hashlib
from pathlib import Path
import sys
import tarfile

prefix = "opt/model_zoo/ONR-SS-8610-deeplabv3lite-mobv2-ade20k32-512x512/artifacts/subgraph_0_tidl_"
pending = {
    prefix+"net.bin": ("net.bin",4362068,"91e79ace031ac5796f1f3591cb85cfa068a579a254fbb5dc5fce611ba955a62a"),
    prefix+"io_1.bin": ("io.bin",378392,"5499022613029fcb746ceda02ff4bc84fd4039bbb13289e0c54cffbcf5035eea"),
}
with tarfile.open(sys.argv[1], "r|xz") as archive:
    for member in archive:
        name = member.name.removeprefix("./")
        if name not in pending or not member.isfile():
            continue
        target, size, digest = pending.pop(name)
        if member.size != size:
            raise SystemExit(f"Incorrect size for {name}")
        data = archive.extractfile(member).read()
        if hashlib.sha256(data).hexdigest() != digest:
            raise SystemExit(f"Incorrect digest for {name}")
        (Path(sys.argv[2])/target).write_bytes(data)
        if not pending:
            break
if pending:
    raise SystemExit(f"Missing network files: {list(pending)}")
