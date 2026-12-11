# Boot base-linux over Ethernet once

**Pass condition:** a single UART log shows U-Boot loading this run's kernel and DTB, Linux mounting this run's NFS root and running `beagley-hello`, then an ordinary reboot reaching the known-good SD root. This procedure needs a physical BeagleY-AI; a successful build alone does not establish a pass.

## Prepare the host

Use a boot-tested SD image with this project's header-UART U-Boot. Older images use the 3-pin debug connector and cannot move their SPL console via Linux boot arguments. Connect the board directly to a dedicated host Ethernet interface. The examples below use host `192.168.67.1/24`, board `192.168.67.2`, `/srv/tftp`, and `/srv/nfs/beagley-ai`. Substitute a free subnet and your actual paths. Keep these settings on the bench host.

1. Build as your regular user, from the repository root:

   ```sh
   ./projects/base-linux/build.py ethernet -j4
   NET=$PWD/build/base-linux/ethernet
   (cd "$NET" && grep -E '^[0-9a-f]{64}  ' build-info.txt | sha256sum --check --strict)
   grep '^Linux: ' "$NET/build-info.txt"
   ```

2. On Debian/Ubuntu, `./setup.py` → **Cache manual network boot host tools** downloads any missing bench packages and dependencies into `sdk/network-boot-debs/`. It does not install or start services. If the host does not already provide them, the **host administrator** can install the cached packages separately (package installation may start services):

   ```sh
   sudo apt-get --no-download --no-install-recommends \
     -o "Dir::Cache::archives=$PWD/sdk/network-boot-debs" install tio tftpd-hpa nfs-kernel-server rpcbind
   ```

3. Locate the dedicated interface with `ip -br link`. In the example below replace `enp1s0`; use the interface connected to the board. These address changes last until removed or the host reboots:

   ```sh
   IF=enp1s0
   sudo ip link set "$IF" up
   sudo ip addr add 192.168.67.1/24 dev "$IF"
   ip route get 192.168.67.2
   ```

   Configure the host TFTP server to serve `/srv/tftp` read-only on `192.168.67.1:69/udp`. For `tftpd-hpa`, set `TFTP_DIRECTORY="/srv/tftp"`, `TFTP_ADDRESS="192.168.67.1:69"` and `TFTP_OPTIONS="--secure"` in `/etc/default/tftpd-hpa`. Create the directory before applying the service configuration. Enable NFSv3/TCP for this link. On a dedicated systemd bench host:

   ```sh
   sudo install -d -m 0755 /srv/tftp /srv/nfs/beagley-ai
   sudo systemctl restart tftpd-hpa
   sudo systemctl start rpcbind nfs-kernel-server
   rpcinfo -p 192.168.67.1
   ```

   Look for `nfs` version 3 over TCP and `mountd` version 3. If a firewall is active, allow the board on this link to reach TFTP (including its transfer port), rpcbind, mountd and NFS. No DHCP server is needed.

## Publish a fresh run

Keep the same Bash shell for the host commands. Make **new** directories for each boot. If a run directory already exists, stop and pick a new ID. Do not reuse or delete a tree while it serves a board's `/`.

```sh
RUN=base-linux-$(date -u +%Y%m%dT%H%M%SZ)
TFTP=/srv/tftp/$RUN
NFS=/srv/nfs/beagley-ai/$RUN
(
  set -eu -o pipefail
  sudo mkdir -m 0755 "$TFTP" "$NFS"
  sudo install -m 0644 "$NET/tftp/"{Image,k3-am67a-beagley-ai.dtb} "$TFTP/"
  (cd "$TFTP" && sed -nE 's|^([0-9a-f]{64}  )tftp/|\1|p' "$NET/build-info.txt" | sha256sum -c --strict)
  sudo tar --numeric-owner -xpf "$NET/rootfs.tar" -C "$NFS"
  sudo tar --numeric-owner --compare -f "$NET/rootfs.tar" -C "$NFS"
  sudo exportfs -i -o rw,sync,no_subtree_check,no_root_squash "192.168.67.2:$NFS"
)
```

Proceed only if publication succeeded. `no_root_squash` lets this board's root user operate on its own writable run tree; restrict the export to the board IP on the direct link. Check `sudo exportfs -v`. Record the ID, expected TFTP byte counts and SHA-256 values:

```sh
echo "$RUN"
wc -c "$TFTP/"{Image,k3-am67a-beagley-ai.dtb}
sha256sum "$TFTP/"{Image,k3-am67a-beagley-ai.dtb}
```

## Boot using the 40-pin header console

With the board off, connect a 3.3 V USB–UART adapter: **physical pin 8 (board TX) → adapter RX**, **pin 10 (board RX) ← adapter TX**, **pin 6 → GND**. Leave VCC disconnected and power the board via USB-C. Find the adapter with `ls -l /dev/serial/by-id/`. Start capture **before powering on**, replacing the device placeholder:

```sh
mkdir -p build/base-linux/uart
tio -b 115200 -d 8 -p none -s 1 -f none -L \
    --log-file "build/base-linux/uart/$RUN.log" /dev/serial/by-id/<probe>
```

Power on with the known-good card inserted. Interrupt the two-second U-Boot countdown with a key. At the U-Boot prompt, replace `RUN_ID` with the literal value of `$RUN` from the host:

```text
setenv run_id RUN_ID
setenv ipaddr 192.168.67.2
setenv serverip 192.168.67.1
printenv kernel_addr_r fdt_addr_r
tftpboot ${kernel_addr_r} ${run_id}/Image
```

Confirm `Bytes transferred` matches the host's `Image` size. If `help hash` lists SHA-256, compare `hash sha256 ${kernel_addr_r} ${filesize}` to the host digest **now**, before the DTB load changes `filesize`. Then:

```text
tftpboot ${fdt_addr_r} ${run_id}/k3-am67a-beagley-ai.dtb
```

Check that transfer's byte count and digest in the same way, using `${fdt_addr_r}`. Stop on any error or mismatch; a load address can still contain bytes from an earlier transfer. Once both loads succeed:

```text
setenv bootargs earlycon=ns16550a,mmio32,0x02810000 console=ttyS1,115200n8 root=/dev/nfs rw nfsroot=${serverip}:/srv/nfs/beagley-ai/${run_id},vers=3,tcp ip=${ipaddr}:${serverip}::255.255.255.0::eth0:off
booti ${kernel_addr_r} - ${fdt_addr_r}
```

These settings live in RAM. Do **not** issue `saveenv`. The supplied `base-linux` defconfig enables NFSv3 root and IP autoconfiguration; use the board's wired Linux interface name if it differs from `eth0`. Keeping `root=/dev/nfs` also prevents the SDK's `10-eth.network` and `15-eth.network` DHCP profiles from matching.

## Verify both roots

At the board's Linux console, log in and run:

```sh
cat /proc/cmdline
uname -r
awk '$2 == "/" {print $1, $2, $3}' /proc/mounts
beagley-hello
echo "beagley-hello exit: $?"
```

Require the `Linux:` release from this run's manifest (normally `6.12.17-base-linux`), `192.168.67.1:/srv/nfs/beagley-ai/<this run ID> / nfs`, the expected BeagleY-AI greeting and exit `0`. A greeting from SD does not count.

Run `reboot` from Linux and **let the countdown expire**. At the next login, repeat the mount and command-line checks. Expect the known-good SD root (ext4 for the repository's Linux images), no NFS-root boot argument, and the SD boot messages in the same UART log. Leave the NFS export available until this check succeeds. Then remove just this temporary export with `sudo exportfs -u "192.168.67.2:$NFS"` on the host. Exit `tio` with `Ctrl-T`, `q`; retain the transcript alongside the build manifest.
