#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.11"
# dependencies = ["questionary==2.1.1"]
# ///

import hashlib
import json
import lzma
import shutil
import stat
import struct
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

import questionary

SDK_DIR = Path(__file__).resolve().parent / "sdk"
VERSION = "11.00.00.08"
INSTALL_DIR = SDK_DIR / f"ti-processor-sdk-linux-edgeai-j722s-evm-{VERSION.replace('.', '_')}"
INSTALLER = SDK_DIR / f"{INSTALL_DIR.name}-Linux-x86-Install.bin"
URL = (
    "https://dr-download.ti.com/software-development/software-development-kit-sdk/"
    f"MD-NQjfZVt1aJ/{VERSION}/{INSTALLER.name}"
)
# Published at https://www.ti.com/tool/download/PROCESSOR-SDK-LINUX-AM67A/11.00.00.08
SHA256 = "4a2d7cd292f185ddab981a813ec972437d69fdf221b30ce89637b955b90870ba"
UBOOT_REV = "919ec3cd84f39e6960d1705d4ba7f810bc1067fc"  # v2025.07-Beagle
FIRMWARE_REV = "33bec0e2ea9a25362c0c8243b2f1ed392dbc5b02"  # 11.01.05
BOOT_FIRMWARE = {
    "ti-sysfw/ti-fs-firmware-j722s-hs-cert.bin": "93b712860863682448fd83012736b86648b8efaf623a897fc16ad0d633d836ab",
    "ti-sysfw/ti-fs-firmware-j722s-hs-enc.bin": "c1d263f2bf847bc0d05a3c70b72365257f01a0877f3e39a9206a0f3402d9b496",
    "ti-sysfw/ti-fs-firmware-j722s-hs-fs-cert.bin": "a2e30b5b04295d6ba4f140c7f7fe06ba9533a934efdf87c0bfaf8cc87c75f1d4",
    "ti-sysfw/ti-fs-firmware-j722s-hs-fs-enc.bin": "2accb9ea7f08aa6984900e1ca551a2039064b67adebf55007ff5dcad0340defe",
    "ti-dm/j722s/ipc_echo_testb_mcu1_0_release_strip.xer5f": "6e253eaaa243ce517c5095efd9d19f22c5be424475ebb7b0b4c7c744b7796ea2",
}


def verified(path: Path, checksum: str) -> bool:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest() == checksum


def download_verified(destination: Path, url: str, checksum: str) -> None:
    if destination.is_file() and verified(destination, checksum):
        print(f"Already verified: {destination}")
        return

    destination.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=destination.parent) as temp:
        partial = Path(temp) / destination.name
        print(f"Downloading {destination.name}...", flush=True)
        subprocess.run(
            ["curl", "--fail", "--location", "--retry", "3",
             "--progress-bar" if sys.stderr.isatty() else "--silent", "--show-error",
             "--output", partial, url],
            check=True,
        )
        if not verified(partial, checksum):
            raise RuntimeError(f"SHA-256 mismatch for {destination.name}; discarding download.")
        partial.replace(destination)
    print(f"Verified: {destination}")


def download_and_verify_sdk() -> None:
    """Fetch the SDK installer into sdk/, reusing a copy that matches TI's checksum."""
    download_verified(INSTALLER, URL, SHA256)
    INSTALLER.chmod(INSTALLER.stat().st_mode | stat.S_IXUSR)


def prepare_sd_build_inputs() -> None:
    """Fetch the board bootloader source, TI firmware and host-side image tools."""
    boot = SDK_DIR / "beagley-boot"
    download_verified(
        boot / "u-boot-919ec3c.tar.gz", f"https://codeload.github.com/beagleboard/u-boot/tar.gz/{UBOOT_REV}",
        "d20afd925398afc1eba4bce653a27e304c0a3639c8c445b12d00aaaac0eb7a53",
    )
    for name, checksum in BOOT_FIRMWARE.items():
        download_verified(boot / "ti-firmware" / name,
                          f"https://raw.githubusercontent.com/beagleboard/ti-linux-firmware/{FIRMWARE_REV}/{name}",
                          checksum)
    env = boot / "venv"
    if not (env / "bin/python").is_file():
        subprocess.run(["uv", "venv", "--python", "/usr/bin/python3", env], check=True)
    subprocess.run(["uv", "pip", "install", "--python", env / "bin/python",
                    "pyelftools==0.32", "cryptography==46.0.7", "pycryptodomex==3.23.0",
                    "yamllint==1.37.1", "jsonschema==4.25.1", "setuptools==80.9.0",
                    "swig==4.2.1", "packaging==25.0"], check=True)
    prepare_fat_tools()


def prepare_fat_tools() -> None:
    if all(shutil.which(tool) for tool in ("mformat", "mcopy", "mmd", "mdir")):
        return
    package = SDK_DIR / "mtools_4.0.33-1+really4.0.32-1_amd64.deb"
    download_verified(
        package,
        f"https://deb.debian.org/debian/pool/main/m/mtools/{package.name}",
        "972e0857ff43dbfc4c9255844c97b5d2cb0287720216d04c95b4e7fa483aec99",
    )
    subprocess.run(["dpkg-deb", "--extract", package, SDK_DIR / "mtools"], check=True)


def cache_host_packages(directory: str, packages: list[str]) -> None:
    """Download missing Debian/Ubuntu packages; installation is a separate host operation."""
    cache = SDK_DIR / directory
    (cache / "partial").mkdir(parents=True, exist_ok=True)
    subprocess.run(
        ["apt-get", "--download-only", "--no-install-recommends", "--no-upgrade", "--no-remove", "--yes",
         "-o", f"Dir::Cache::archives={cache}", "-o", "Debug::NoLocking=1",
         "install", *packages],
        check=True,
    )


def prepare_debian_rootfs() -> None:
    """Fetch the official headless BeagleY-AI ARM64 image."""
    image = SDK_DIR / "beagley-ai-debian-13.7-iot-v7.3-k3-arm64-2026-10-24-10gb.img.xz"
    download_verified(image, f"https://files.beagle.cc/file/beagleboard-public-2021/images/{image.name}",
                      "3fbe4a8f9e3cfdedbce9bceb28e39f59ed5b9c54bb3ad1dd226c4886c279441c")
    root = image.with_suffix("").with_suffix(".ext4")
    root_digest = "131cfaa28978950cb3c388a5ba75a2815caaad2aa3a37d9d6300e9042772da3e"
    if not verified(root, root_digest):
        with lzma.open(image) as stream:
            mbr = stream.read(512)
        kind, start, count = struct.unpack_from("<B3xII", mbr, 466)
        if mbr[510:] != b"\x55\xaa" or kind != 0x83 or not start or not count:
            raise ValueError("Missing Debian root partition")
        with TemporaryDirectory(dir=SDK_DIR) as temp:
            target = Path(temp) / root.name
            with subprocess.Popen(["xz", "-T4", "-dc", image], stdout=subprocess.PIPE) as xz:
                subprocess.run(["dd", "iflag=fullblock,skip_bytes", f"skip={start * 512}", "bs=1M",
                                "conv=sparse", "status=none", f"of={target}"], stdin=xz.stdout, check=True)
                if xz.wait() or target.stat().st_size != count * 512 or not verified(target, root_digest):
                    raise ValueError("Incomplete Debian root partition")
            target.replace(root)
    subprocess.run(["uv", "run", "--no-project", "--with", "dissect.extfs==3.15",
                    "python", "-c", "import dissect.extfs"], check=True)


def prepare_kernel_build_tools() -> None:
    cache_host_packages("kernel-build-debs", [
        "build-essential", "bc", "bison", "flex", "pkg-config", "libssl-dev",
        "libelf-dev", "kmod", "fakeroot", "xz-utils", "rsync", "fdisk", "e2fsprogs",
        "python3-dev", "libgnutls28-dev", "uuid-dev", "openssl", "device-tree-compiler",
    ])


def prepare_updater_tools() -> None:
    prepare_fat_tools()
    cache_host_packages("updater-debs", [
        "make", "gcc", "libc6-dev", "patch", "openssl", "fdisk", "e2fsprogs", "iproute2", "tio",
    ])
    # Populate uv's script environment without starting the host or any service.
    subprocess.run(["uv", "run", "--script", SDK_DIR.parent / "netboot.py", "--help"],
                   stdout=subprocess.DEVNULL, check=True)
    subprocess.run(["uv", "run", "--script",
                    SDK_DIR.parent / "projects/r5-freertos-hdmi/tests/board.py", "--help"],
                   stdout=subprocess.DEVNULL, check=True)


def tidl_assets(release: Path) -> list[Path]:
    """Select the AM67A DSP runtime, PC test bench and compiled model archive."""
    tidl = release / "c7x-mma-tidl"
    assets = [release / "tisdk-adas-image-j722s-evm.tar.xz",
              release / "ivision/ivision.h", release / "ivision/ti/xdais/ialg.h",
              tidl / "arm-tidl/rt/inc/itidl_ti.h", tidl / "arm-tidl/rt/inc/itidl_io.h",
              tidl / "ti_dl/test/PC_dsp_test_dl_algo.out",
              tidl / "ti_dl/test/testvecs/config/import/device_config.cfg",
              tidl / "ti_dl/utils/perfsim/ti_cnnperfsim.out"]
    assets.extend(tidl / "ti_dl/utils/tidlModelImport/out" / name for name in
                  ("tidl_model_import.out", "tidl_model_import.so", "tidl_model_custom_import.so",
                   "tidl_model_import_onnx.so"))
    assets.extend(tidl / "ti_dl/lib/J722S/dsp/algo/release" / name for name in
                  ("tidl_algo.lib", "tidl_priv.lib", "tidl_kernels.lib", "tidl_ref.lib"))
    assets.extend(release / "mmalib_11_02_00_06/lib/C7524/release" / name for name in
                  ("mmalib_C7524.lib", "mmalib_cn_C7524.lib", "common_C7524.lib"))
    return assets


def prepare_hdmi_models() -> None:
    """Download pinned AM67A networks, the FastDepth source model and test images."""
    manifest = SDK_DIR.parent / "projects/r5-freertos-hdmi/board/assets.json"
    for source, filename, digest in json.loads(manifest.read_text()).values():
        if not source.startswith("https://"):
            source = f"https://software-dl.ti.com/jacinto7/esd/modelzoo/{source}/modelartifacts/AM67A/8bits/"
        download_verified(SDK_DIR / "hdmi-models" / filename, source + filename, digest)


def prepare_rtos_sdk() -> None:
    """Install the J722S MCU+ component, its build tools and the board DDR profile."""
    release = "ti-processor-sdk-rtos-j722s-evm-11_02_00_10"
    component = Path(release) / "mcu_plus_sdk_j722s_11_02_00_18"
    assets = [Path(release) / "SRVDEPS/include/stb/stb_truetype.h",
              Path(release) / "SRVDEPS/include/stb/stb_image.h",
              Path(release) / "psdk_rtos/docs/user_guide/_static/fonts/Lato-Regular.ttf"]
    assets.extend(tidl_assets(Path(release)))
    tuning = Path(release) / "imaging/sensor_drv/src/imx219/dcc_xmls/linear_10b"
    assets.extend(tuning / file for file in (
        "IMX219_flxd_cfa.xml", "lut_remap_10bto16b.txt", "lut_remap_16bto10b.txt",
        "lut_viss_fcc_gamma.txt", "IMX219_viss_otf_dpc.xml", "IMX219_viss_nsf4.xml"))
    missing = [path for path in assets if not (SDK_DIR / path).is_file()]
    if not (SDK_DIR / component / "imports.mak").is_file():
        missing.append(component)
    if missing:
        archive = SDK_DIR / f"{release}.tar.gz"
        download_verified(
            archive,
            "https://dr-download.ti.com/software-development/software-development-kit-sdk/"
            f"MD-1bSfTnVt5d/11.02.00.10/{archive.name}",
            "9d1a3a9836bc3872322cfc3083fce512f53ba149d5275eabeca89371ef827535",
        )
        with TemporaryDirectory(dir=SDK_DIR) as temp:
            subprocess.run(["tar", "-xzf", archive, "-C", temp, *missing], check=True)
            for path in missing:
                (SDK_DIR / path).parent.mkdir(parents=True, exist_ok=True)
                (Path(temp) / path).rename(SDK_DIR / path)

    tools = [
        ("MD-ayxs93eZNN/4.0.4.LTS", "ti_cgt_armllvm_4.0.4.LTS_linux-x64_installer.bin",
         "98c60ecc259a07a54be6fcc0f55990332f493bfe5dad460c0ba83963f5dcb06f",
         SDK_DIR, "ti-cgt-armllvm_4.0.4.LTS/bin/tiarmclang"),
        ("MD-707zYe3Rik/5.0.0.LTS", "ti_cgt_c7000_5.0.0.LTS_linux-x64_installer.bin",
         "00679f852732ad23cea97e6fa3648d7c2d9aca26c244451e8b07a91c1d20ee7f",
         SDK_DIR, "ti-cgt-c7000_5.0.0.LTS/bin/cl7x"),
        ("MD-nsUM6f7Vvb/1.26.2.4477", "sysconfig-1.26.2_4477-setup.run",
         "9a142af1eabc16dff5105d114163fc2d9cdfb0b213b5139d42f9a80285577e4f",
         SDK_DIR / "sysconfig_1.26.2", "sysconfig_1.26.2/dist/cli.js"),
    ]
    for release_path, file, digest, prefix, executable in tools:
        if (SDK_DIR / executable).is_file():
            continue
        installer = SDK_DIR / file
        download_verified(
            installer, "https://dr-download.ti.com/software-development/"
            f"ide-configuration-compiler-or-debugger/{release_path}/{file}", digest,
        )
        installer.chmod(0o700)
        subprocess.run([installer, "--mode", "unattended", "--prefix", prefix], check=True)

    profile = "k3-am67a-beagley-ddr-lp4.dtsi"
    download_verified(
        SDK_DIR / "beagley-boot" / profile,
        f"https://raw.githubusercontent.com/beagleboard/u-boot/{UBOOT_REV}/arch/arm/dts/{profile}",
        "109a685aa4c72b50c69eba72323f59954816df348e74bf28b3e9afaa9efb3659",
    )
    prepare_fat_tools()
    prepare_hdmi_models()


def extract_and_install_sdk() -> None:
    """Run TI's self-extracting installer in the repository's versioned SDK directory."""
    complete = INSTALL_DIR / ".setup-complete"
    if complete.is_file():
        print(f"Already installed: {INSTALL_DIR}")
        return

    # The toolchain embeds its prefix, so install directly at the final path.
    try:
        INSTALL_DIR.mkdir()
    except FileExistsError:
        raise RuntimeError(
            f"{INSTALL_DIR} already exists without a completed installation. "
            "If no installation is running, move it aside before retrying."
        ) from None

    print(f"Extracting and installing SDK in {INSTALL_DIR}...", flush=True)
    try:
        INSTALLER.chmod(INSTALLER.stat().st_mode | stat.S_IXUSR)
        subprocess.run(
            [INSTALLER, "--mode", "unattended", "--prefix", INSTALL_DIR],
            cwd=SDK_DIR,
            check=True,
        )
        if not (INSTALL_DIR / "linux-devkit/environment-setup-aarch64-oe-linux").is_file():
            raise RuntimeError("TI installer did not finish setting up the Linux devkit.")
        complete.touch()
    except BaseException:
        shutil.rmtree(INSTALL_DIR)
        raise
    print(f"Installed: {INSTALL_DIR}")


def main() -> None:
    stages = questionary.checkbox(
        "What would you like to do?",
        choices=[
            questionary.Choice(
                "Download and verify the SDK installer", value=download_and_verify_sdk,
            ),
            questionary.Choice(
                "Extract and install the SDK locally (downloads if needed)",
                value=extract_and_install_sdk,
            ),
            questionary.Choice("Prepare BeagleY-AI boot files and SD tools", value=prepare_sd_build_inputs),
            questionary.Choice("Download BeagleY-AI Debian IoT for debian-linux", value=prepare_debian_rootfs),
            questionary.Choice("Cache Linux kernel build host tools (Debian/Ubuntu)",
                               value=prepare_kernel_build_tools),
            questionary.Choice("Cache WKUP network updater host tools (Debian/Ubuntu)",
                               value=prepare_updater_tools),
            questionary.Choice("Prepare standalone R5 SDK (netboot and FreeRTOS projects)", value=prepare_rtos_sdk),
            questionary.Choice("Download HDMI model demos and reference images", value=prepare_hdmi_models),
        ],
    ).unsafe_ask()
    if extract_and_install_sdk in stages and download_and_verify_sdk not in stages:
        stages.insert(0, download_and_verify_sdk)
    for stage in stages:
        stage()


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(130)
    except (OSError, RuntimeError, subprocess.CalledProcessError) as error:
        sys.exit(str(error))
