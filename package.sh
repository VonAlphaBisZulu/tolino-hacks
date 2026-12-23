#!/bin/bash
# Build update.tar from the compiled files.
set -euo pipefail
cd "$(dirname "$0")"
for f in libtolinom.so dropbearmulti; do
    [ -f "$f" ] || { echo "$f is missing, see the Makefile" >&2; exit 1; }
done
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir "$work/files"
cp driver.sh "$work/"
cp libtolinom.so dropbearmulti device/th.py VERSION config.example.json "$work/files/"
cp -r apps icons "$work/files/"
find "$work" -type f -exec chmod 644 {} + ; find "$work" -type d -exec chmod 755 {} +
chmod 755 "$work/driver.sh" "$work/files/dropbearmulti" "$work/files/th.py"
tar --owner=0 --group=0 --sort=name -C "$work" -cf update.tar driver.sh files
echo "update.tar: version $(cat VERSION), $(stat -c %s update.tar) bytes"
