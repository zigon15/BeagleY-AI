# Headless Debian

The official BeagleY-AI Debian 13 IoT userspace runs with a project-built
TI kernel, matching modules and a 1 Mbaud JST console. BeagleBoard's
first-boot service regenerates SSH host keys and the stock login requires
a password change. The vendor's browser editor accepts HTTPS connections
on all interfaces without authentication, including access to a shell.

The project reserves 512 MiB for boot files. On standalone and netboot cards,
Linux grows the compact ext4 filesystem to fill the remaining partition.
