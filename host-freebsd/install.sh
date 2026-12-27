#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 The Chamesle Project
# put Chamesle's parts on a running FreeBSD install, as root: mag and winchester as init, rifle's tools first in PATH.
# /bin, /sbin and /etc/rc stay, and so does /sbin/init: nothing boots differently until init_path says so.
# usage: install.sh MAG RIFLE
set -e
here=$(cd "$(dirname "$0")" && pwd)
c=/usr/chamesle
mkdir -p $c/bin $c/sbin /run /etc/dinit.d /etc/winchester/enabled
install -m 755 "$1" /usr/local/bin/mag
install -m 755 "$1" $c/sbin/init
install -m 755 "$2" /usr/local/bin/rifle
ln -sf mag /usr/local/bin/svc
ln -sf mag /usr/local/bin/winchester
# make and install stay the system's (bmake, and ports use install's flags), doas its own; foobar wipes the disk
for a in $(ls "$(dirname "$2")/bin"); do
	case $a in make|gmake|install|doas|foobar|'[') ;; *) ln -sf /usr/local/bin/rifle $c/bin/$a;; esac
done
cp "$here"/dinit.d/* /etc/dinit.d/
cp "$here"/winchester/* /etc/winchester/
for s in rc getty-ttyv0 getty-ttyv1 getty-ttyv2 getty-ttyv3 getty-ttyv4 getty-ttyv5 getty-ttyv6 getty-ttyv7; do
	ln -sf /etc/dinit.d/$s /etc/winchester/enabled/$s
done
if ! grep -q ':path=/usr/chamesle/bin' /etc/login.conf; then
	cp -p /etc/login.conf /etc/login.conf.before-chamesle
	sed -i '' '/^default:/,/^$/s|:path=/sbin|:path=/usr/chamesle/bin /sbin|' /etc/login.conf
	cap_mkdb /etc/login.conf
fi
