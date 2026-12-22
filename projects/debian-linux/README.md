# Headless Debian

The official BeagleY-AI Debian 13 IoT userspace runs with a project-built
TI kernel and matching modules. The board keeps the 1 Mbaud JST console,
uses Ethernet DHCP and generates fresh SSH host keys on first boot.
The browser editor listens only on loopback for access over SSH.
