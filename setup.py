#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.11"
# dependencies = ["questionary==2.1.1"]
# ///

import hashlib
import shutil
import stat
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
BOOT_RELEASE = "v2025.07-Beagle-11.01.05"
BOOT_URL = f"https://github.com/beagleboard/u-boot-beagley-ai/releases/download/{BOOT_RELEASE}"
BOOT_FILES = {
    "tiboot3.bin": "02a4853aa6730d7f42031b3cc66698444ed1c7b7bbcb3a38815302ef42711efe",
    "tispl.bin": "9aa2ba21648bed95a3783a33108d106c647c10e16daafeb50d70c205acc3ba47",
    "u-boot.img": "4901ab69f9e27830f0ac4c2b20b7f22c4ff2f8d82c2af856aef730cbae1d654b",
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
    """Fetch BeagleY-AI boot firmware and provide the FAT tools used by project builds."""
    for name, checksum in BOOT_FILES.items():
        download_verified(SDK_DIR / "beagley-boot" / name, f"{BOOT_URL}/{name}", checksum)

    prepare_fat_tools()


def prepare_fat_tools() -> None:
    if all(shutil.which(tool) for tool in ("mformat", "mcopy", "mmd")):
        return
    package = SDK_DIR / "mtools_4.0.33-1+really4.0.32-1_amd64.deb"
    download_verified(
        package,
        f"https://deb.debian.org/debian/pool/main/m/mtools/{package.name}",
        "972e0857ff43dbfc4c9255844c97b5d2cb0287720216d04c95b4e7fa483aec99",
    )
    subprocess.run(["dpkg-deb", "--extract", package, SDK_DIR / "mtools"], check=True)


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
