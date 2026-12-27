#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 The Chamesle Project
# tell mag about the packages FreeBSD's pkg installed: name, version, dependencies, files. Nothing is installed,
# removed or changed outside mag's database, and pkg's own stays as it is. What mag already has is left alone.
# usage: adopt-pkg.sh [ROOT]     writes ROOT/var/lib/mag
set -e
db=${1%/}/var/lib/mag
t=$(mktemp -d /var/tmp/adopt.XXXXXX)
trap 'rm -rf "$t"' EXIT
mkdir -p "$db"
pkg query -a '%n %v %a' >"$t/pkgs"
pkg query -a '%n %dn' >"$t/deps"
pkg query -a '%n %Fp' >"$t/files"
mkdir "$t/db"
awk '{print $1}' "$t/pkgs" | (cd "$t/db" && xargs mkdir)
awk -v d="$t/db" '
	FILENAME ~ /pkgs$/ { f = d "/" $1; print $2 >(f "/version"); close(f "/version"); print "" >(f "/provides"); close(f "/provides")
		printf "" >(f "/deps"); close(f "/deps"); printf "" >(f "/files"); close(f "/files"); printf "" >(f "/etcsums"); close(f "/etcsums")
		if ($3 == 0) { printf "" >(f "/explicit"); close(f "/explicit") }
		next }
	{ out = d "/" $1 (FILENAME ~ /deps$/ ? "/deps" : "/files"); if (out != last) { if (last) close(last); last = out }
		sub(/^[^ ]* \/?/, ""); print >>out }
' "$t/pkgs" "$t/deps" "$t/files"
n=0
for p in "$t"/db/*; do
	[ -e "$db/${p##*/}" ] && continue
	mv "$p" "$db/"; n=$((n + 1))
done
echo "$n packages adopted from pkg"
