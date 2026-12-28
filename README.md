ev3-config
==========

This Debian package contains settings for LEGO MINDSTORMS EV3 running ev3dev:

**Startup**

* `/etc/flash-kernel/bootscript/bootscr.ev3dev` is the boot script and
  `/usr/share/flash-kernel/db/00ev3dev.db` tells `flash-kernel` to use it.
* `/usr/lib/ev3-config/boot-progress.cpio` is a small initramfs. Its only program
  ([src/ev3-boot-progress.c](src/ev3-boot-progress.c)) mounts the SD card, starts
  systemd and shows a progress bar until brickman takes over the screen. It expects
  each startup to take as long as the last one. If the SD card can't be mounted or
  brickman does not appear in twice that time, it shows what is wrong and a link for
  help. To see the messages of the startup instead, for example when the kernel stops,
  add `boot_progress=no` to `/boot/flash/uEnv.txt`. This is also necessary if you
  change `root=` to something that is not a device file, such as `PARTUUID=`.
* `ev3-shutdown-progress.service` runs the same program during shutdown. This time,
  the bar gets shorter until the EV3 turns off or restarts.
* `ev3-grow-root.service` grows the root file system to fill the SD card. Only the
  ev3dev image enables it. It turns itself off after the first time.

**Memory and packages**

* `/etc/default/zramswap` makes 96 MB of compressed swap in memory.
* `/etc/apt/apt.conf.d/50ev3-filter` hides packages that are of little use on an
  EV3 from `apt`. With the full package lists of Debian, `apt update` runs out of
  memory. The file explains how to turn this off.
* `/etc/apt/apt.conf.d/00ev3dev` makes `apt` prefer packages from ev3dev.
* `99no-pdiffs` and `99no-translations` in the same directory make `apt update`
  faster and the lists smaller.

**Network**

* `/etc/ssh/sshd_config.d/ev3dev.conf` has the settings for the VS Code extension.
* `/etc/avahi/services` lets other computers find the EV3 by SSH.

**Programs, screen and sound**

* `/etc/brickrun.conf` lets the back button stop a program.
* `/etc/security/limits.d/robot-nice.conf` lets the user `robot` give programs a
  higher priority.
* `/etc/sysctl.d/ev3.conf` keeps kernel messages off the console, so that they do
  not show up on top of programs on the screen.
* `/usr/share/ev3-config/asound.state` has the default volume. It is only used when
  no volume is saved yet.

`/etc/default/zramswap` belongs to Debian's `zram-tools`.
[debian/transform](debian/transform) changes it when the package is built.

`apt/hidden-packages` is made by `apt/select-packages`, which also has the rules
for the selection. To update it, run:

    apt/select-packages > apt/hidden-packages

An EV3 that already has the package lists only shows newly added packages after
Debian has changed its list, or after `sudo rm -r /var/lib/apt/lists`.
