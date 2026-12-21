# 1.3.0

- Added the info button: runs a fixed list of read-only commands (mount, getprop, ps, df, logcat, dmesg, /proc files, ...) and writes each output to its own `.txt` file

# 1.2.0

- Added the dtb button: dumps the running device tree to `dtb.bin` (`/sys/firmware/fdt`), or to `devicetree.tar` of `/proc/device-tree` where the kernel has no blob

# 1.1.0

- Added the kernel button: dumps the running kernel's image (code and read-only data) from physical memory to `kernel.bin`

# 1.0.3

- Fixed: the rootFS and raw buttons were missing; the program is now built as a binary with a menu entry per button
- Fixed: a link named like a leftover `.partial` folder is removed instead of followed
- Fixed: raw images of mounts whose names collide (`/a/b`, `/a_b`) get distinct file names
- Fixed: a child mount listed before its parent no longer gets its folder entry twice
- Fixed: the space check adds the tar overhead for rootFS only
- Fixed: hard links are found through a hash table (large trees were quadratic)
- Fixed: a dump with every folder name taken, or an SELinux label over 1 KiB, is logged as such

# 1.0.2

- Added CHANGELOG
- Added the rootFS and raw dumps with a switch per filesystem
