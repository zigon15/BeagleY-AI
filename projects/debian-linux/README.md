# Headless Debian

The official BeagleY-AI Debian 13 IoT userspace runs with a project-built
TI kernel, matching modules and a 1 Mbaud JST console. BeagleBoard's
first-boot service regenerates SSH host keys and the stock login requires
a password change. The vendor's browser editor accepts HTTPS connections
on all interfaces without authentication, including access to a shell.

On netboot cards the host sizes the root partition and Linux expands the
filesystem. Standalone SD cards keep BeagleBoard's normal partition resize.
