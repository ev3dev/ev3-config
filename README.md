ev3-config
==========

This Debian package contains settings for LEGO MINDSTORMS EV3 running ev3dev:

* `/etc/sysctl.d/ev3.conf` keeps kernel messages off the console, so that they do
  not show up on top of programs on the screen.
* `/etc/apt/apt.conf.d/50ev3-filter` hides packages that are of little use on an
  EV3 from `apt`. With the full package lists of Debian, `apt update` runs out of
  memory. The file explains how to turn this off.

`apt/hidden-packages` is made by `apt/select-packages`, which also has the rules
for the selection. To update it, run:

    apt/select-packages > apt/hidden-packages

An EV3 that already has the package lists only shows newly added packages after
Debian has changed its list, or after `sudo rm -r /var/lib/apt/lists`.
