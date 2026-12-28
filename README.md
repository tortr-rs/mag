mag
===

The system management of [Chamesle GNU/Noel](https://chamesle.org) in one C file: packages, services, the init (winchester) and the boot loader (mag-boot).
It installs prebuilt packages from apk and pacman repos, FreeBSD's and more: it reads their signed index, works out what a package needs, checks every download against the index and its signature, and puts
the files in place. gzip, zstd, tar, rsa, ed25519, OpenPGP and plain http are in mag itself; for https it runs a
download command (curl, else wget, else ftp).

    ./build.sh               builds ./mag on c.h (x86_64); efi, bios: mag-boot
    cc -DLIBC -static mag.c  builds it on a libc, for any other cpu

    mag update               gets the index of every repo
    mag install tmux         tmux and what it needs, after a y
    mag remove tmux          mag help has the rest

`/etc/mag/repos` has one repo a line (the url above the arch directory), `/etc/mag/keys` the public keys the
indexes are signed with, `/etc/mag/arch` which builds to get, `x86_64` or `x86` and so on. It is written on
the first install, and without it mag goes by the machine.

CRUX ports work too. A line `crux https://crux.nu/ports/crux-3.8/opt` in `/etc/mag/repos` is a port tree: `mag
update` gets the files that changed, as httpup does, and `mag build foo` builds the port and installs it. The
`.signature` of the port is checked with its key (`opt.pub` in `/etc/mag/keys`, ed25519 is in mag too), then
the sources against it, and `build()` runs with bash. What a repo has built wins over a port of the same name;
`mag install` takes a port only when no repo has it. A port gets build-base, pkgconf and bash, and the `-dev`
package of every dependency that comes built.

Void and Exherbo work as well: `void https://github.com/void-linux/void-packages` and `exherbo
https://gitlab.exherbo.org/exherbo/arbor`. `mag update` gets the tree as a tarball. A Void template is run with
the helpers in the tree's `common/`, as xbps-src runs it, and its sources are checked against the template's sha256.
An exheres is run on a small exheres-0 in mag, with the tree's exlibs. Neither tree is signed, and exheres have no
checksums for their sources.

pacman repos are read as they are: `pacman https://repo.parabola.nu/extra/os` (the url above the arch
directory). mag reads the database, checks a package against its sha256 there and its OpenPGP signature (RSA or
ed25519) with the keyrings in `/usr/share/pacman/keyrings` and any `*.gpg` in `/etc/mag/keys`, runs its
`.INSTALL` and, after the run, the hooks in `/usr/share/libalpm/hooks` as pacman does. A name in two pacman repos
comes from the first, as in pacman. `aur https://aur.archlinux.org` adds the AUR: its metadata dump is the index,
and a package is built with makepkg as nobody, with its build dependencies from the binary repos first.

What it does on the way: files are checked against what other packages own before anything is touched, they
are put in place with a rename so a running program is never half written, and a changed file under /etc is
left alone (the new one comes as `.new`). A package's scripts run inside the root; one whose interpreter is not
installed yet waits until the end. Every package keeps its file list in `var/lib/mag`, so `remove`, `files`,
`owns` and `autoremove` need nothing else.

Other systems' repos come after mag's own and never stand in for a dependency: `deb URL SUITE COMPONENT...`
(Debian, Ubuntu), `rpm URL` (a repomd repo: Fedora, RHEL, openSUSE), `gentoo URL`, `pkgsrc URL`, `freebsd URL`,
`dragonfly URL` and `openbsd URL`. A `.deb` or `.rpm` installs alone, by name (`deb:NAME` picks the repo) or as a file:

    mag install ./bat.deb
    mag install ./gh.rpm

Its dependencies are that system's names and its scripts are not run. `.deb` members can be gzip, xz or zstd.

FreeBSD's packages install like a repo of mag's own, with their dependencies, which is what Noel runs natively:

    freebsd https://pkg.freebsd.org/FreeBSD:15:amd64/latest

The packagesite is the index, and each package is checked against its sum there (blake2b-512, or sha256 on older
sites). Its scripts run, the Lua ones as the sh they amount to, and pkg's triggers after the last package. The rest are listed for `search` and `info`; `mag fetch` gets an
ebuild or a port's Makefile with its distfiles, checked against their sums.

On Noel every other system's packages keep their files in `/compat/NAME`, with that system's libc and names: each
one with an `etc/mag/repos` is a system mag keeps along with / itself. Their programs run side by side with the rest
and see the real /, /home and /tmp; Noel gives each its own system's libraries by where it lives.

    mag install parabola:htop    from /compat/parabola's repos, with its dependencies; htop gets a link in /usr/local/bin
    mag mounts                   mounts the /proc, /sys and /dev they need (winchester does at boot)

`mag update`, `upgrade`, `search` and `list` go through all of them.

Chamesle's own parts come as signed packages from chamesle.org/repo, so `mag upgrade` updates the whole system.

`MAG_ROOT` installs somewhere else than /, `MAG_ARCH` overrides the arch, `MAG_FETCH` is the download command.

mag-boot
--------

`./build.sh efi` and `./build.sh bios` make mag-boot from the same file: Chamesle's boot loader. It finds the partition
with /boot/noel/kernel on it (UFS, ext4 or ZFS), reads /boot/device.hints and /boot/loader.conf there, puts the kernel, its
modules and the processor's microcode in memory and starts Noel. On UEFI that is a grey screen with the C and a turning
wheel, and Noel keeps that picture until the desktop or the login is there; any key brings the disks to start from, with single user mode, a prompt, the other kernels in /boot, safe graphics
and a verbose start below them, and T the same as a text menu. A BIOS machine has the text menu.

winchester
----------

mag is also Chamesle's PID 1 and service supervisor. Called as `init` (or running as PID 1) it boots the machine;
called as `winchester` or `svc`, or as `mag svc` / `mag winchester`, it is the service manager's command:

    svc fire sshd            start, with what it needs (alias: start)
    svc cease sshd           stop, and what needs it first (alias: stop)
    svc reload sshd          stop and start again (alias: restart)
    svc magdump sshd         kill -9 everything of it, no stop scripts, and start it cold; shot down on screen, in a terminal
    svc chamber sshd         start it at boot (alias: enable): a link in /etc/winchester/enabled
    svc unchamber sshd       (alias: disable)
    svc status [sshd]        svc list, svc logs [-f] sshd, svc show sshd
    winchester --standalone  the supervisor without being PID 1, beside OpenRC or any init

It runs the four common service formats where they already are, side by side, and a dependency may name a
service of any of them:

- OpenRC, `/etc/init.d/<name>`: sourced into `sh` with a small compat prelude, as openrc does, for `depend()`, the
  variables (`command`, `command_args`, `command_background`, `supervisor=supervise-daemon`, `pidfile`,
  `command_user`, `respawn_*`...), `/etc/conf.d/<name>` and the script's own `start()`, `stop()` and `*_pre`/`*_post`
- runit, `/etc/sv/<name>/run`: `finish` with the exit code and signal, `log/run` fed its stdout, `down`
- dinit, `/etc/dinit.d/<name>`: process, bgprocess, scripted and internal services, `depends-on`, `waits-for`,
  `restart`, `restart-limit-*`, `logfile`, `pid-file`, `run-as`, `env-file`...
- systemd, `/etc/systemd/system`, `/run/systemd/system`, `/usr/lib/systemd/system`, `/lib/systemd/system`: Requires,
  Wants, After, Before, Type simple/exec/forking/oneshot (notify, dbus, idle as simple), the Exec lines with their
  `- + ! : @` prefixes, PIDFile, User, Group, WorkingDirectory, Environment, EnvironmentFile, Restart, RestartSec,
  TimeoutStopSec, KillSignal, KillMode, RemainAfterExit, drop-ins and templates (`foo@.service`, `%i %I %n %N %p`)

A service's output is in `/var/log/winchester/<name>.log`, with winchester's own lines about it. Restarts follow the
format (runit always, a second later if it died fast; supervise-daemon's `respawn_max`; systemd's 5 in 10 seconds;
dinit's `restart-limit-count`), and stopping sends TERM and CONT to the process group, then KILL after the timeout.

As PID 1 it mounts /proc, /sys, /dev, /dev/pts, /dev/shm, /run and /tmp, sets the hostname, runs
`/etc/winchester/boot` (fsck, `mount -a`: what the machine needs), applies sysctl.d, starts what is chambered in
dependency order and reaps orphans. `svc reboot | poweroff | halt`, or TERM and ctrl-alt-del to reboot, USR1 to
halt, USR2 to power off: the services stop in reverse order, `/etc/winchester/shutdown` runs, then everything left
gets TERM and KILL, the disks are unmounted and / goes read-only. With nothing chambered, or `single` on the kernel
line, it gives a shell on the console. Called as `init` when it is not PID 1, it only takes `init 0` and `init 6`.

The mag package brings `/usr/bin/winchester` and `/usr/bin/svc`; `/sbin/init` is mag with the winchester-init package,
which the Linux Chamesle had; on Chamesle 1 winchester is the init from the start. It replaces the package that owned `/sbin/init` (apk's `replaces`: that
one's upgrades leave the file alone), remembers the old init and puts it back when it is removed, and brings the boot
and shutdown hooks, con on the consoles and `winchester-adopt`, which chambers what OpenRC's runlevels start.
`init=/usr/bin/winchester` on the kernel line tries it for one boot. As PID 1 it gives every service the usual `PATH`,
whatever the initramfs left, and an OpenRC script's helpers (`mountinfo`, `fstabinfo`...) are found in OpenRC's
`libexec/rc/bin`.

    tests/winchester.sh      winchester's tests: all four formats, dependency order, fire, cease, reload, magdump,
                             crash restarts, and PID 1 inside unshare -Upfrmu

`WINCHESTER_ROOT` puts every path under a directory, `WINCHESTER_SOCK` moves the control socket
(`/run/winchester.sock`), `WINCHESTER_SH` is the shell for OpenRC scripts.

Licence
-------

GPL 3 or later, in [LICENSE](LICENSE). c.h, the C library it is built on, is LGPL 3 or later, in [COPYING.LESSER](COPYING.LESSER).
Copyright (c) 2026 The Chamesle Project.

Name and logo
-------------

The code is free to use, change and share under its licence. The Chamesle name, the layered C logo and Taupi
stand for the Chamesle Project: please give your own version its own name and logo.
