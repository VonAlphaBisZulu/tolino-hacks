#!/bin/sh
# Installer. Nickel's updater unpacks this file from .kobo/update.tar at boot
# and runs: driver.sh <archive> stage1 <product>
#
# The program files are kept in /etc/tolino-hacks and copied to .adds. A
# firmware update replaces the root partition, so install again after one.

ARCHIVE="$1"
STAGE="$2"
[ "$STAGE" = stage1 ] || exit 1

SRC=/etc/tolino-hacks
NEW=/etc/tolino-hacks.new
LOG=/mnt/onboard/.adds/install.log

install_files() {
    rm -rf "$NEW"
    mkdir -p "$NEW" || return 1
    tar xf "$ARCHIVE" -C "$NEW" files || return 1
    [ -f "$NEW/files/VERSION" ] && [ -f "$NEW/files/th.py" ] || return 1
    # The generated SSH password belongs to the device, not to the version.
    [ -f "$SRC/ssh_password" ] && cp -p "$SRC/ssh_password" "$NEW/ssh_password"
    rm -rf "$SRC"
    mv "$NEW" "$SRC"
}

install_boot_script() {
    cat > /etc/init.d/S99custom << 'EOF'
#!/bin/sh
# tolino-hacks: runs before rc.local starts nickel.
SRC=/etc/tolino-hacks/files
ADDS=/mnt/onboard/.adds

case "$1" in
    start)
        mkdir -p "$ADDS"
        # NickelHook renames the library while nickel starts and puts the name
        # back after 15 seconds. If it is still renamed, the last start was cut
        # short: by a crash, or just by switching off. Try twice more, then
        # leave the menu out so that the device stays usable.
        if [ -f "$ADDS/libtolinom.so" ]; then
            rm -f "$ADDS/failed-starts"
        elif [ -f "$ADDS/libtolinom.so.failsafe" ]; then
            n=$(cat "$ADDS/failed-starts" 2>/dev/null)
            if [ "${n:-0}" -lt 2 ]; then
                echo $((${n:-0} + 1)) > "$ADDS/failed-starts"
                mv "$ADDS/libtolinom.so.failsafe" "$ADDS/libtolinom.so"
            fi
        fi
        if ! cmp -s "$SRC/VERSION" "$ADDS/VERSION"; then
            cp -r "$SRC/." "$ADDS/" && rm -f "$ADDS/libtolinom.so.failsafe" "$ADDS/failed-starts"
            # Left over from versions before 0.5
            for f in clear-inbox inbox-count pull-inbox ssh-start ssh-stop sysinfo \
                     wifi-reconnect epdc-server cloud-connect cloud-disconnect cloud-status; do
                rm -f "$ADDS/$f.sh"
            done
            if [ ! -f "$ADDS/epdc-fast-default-set" ]; then
                touch "$ADDS/tolinom-epdc-fast" "$ADDS/epdc-fast-default-set"
            fi
            if [ ! -f "$ADDS/embed-default-set" ]; then
                touch "$ADDS/tolinom-embed" "$ADDS/embed-default-set"
            fi
            sync
        fi
        python3 "$ADDS/th.py" boot
        ;;
    stop)
        python3 "$ADDS/th.py" ssh stop
        python3 "$ADDS/th.py" tunnel stop
        ;;
esac
EOF
    chmod 755 /etc/init.d/S99custom
    ln -sf ../init.d/S99custom /etc/rc5.d/S99custom
}

# Load the menu library into nickel. The line is the same as in older versions.
patch_rc_local() {
    grep -q tolinom /etc/rc.local && return 0
    cp -p /etc/rc.local /etc/rc.local.tolino-new || return 1
    sed -i 's|^/usr/local/Kobo/nickel -platform kobo|if [ -f /mnt/onboard/.adds/libtolinom.so ] \&\& [ ! -f /mnt/onboard/.adds/tolinom.disabled ]; then\n    export LD_PRELOAD=/mnt/onboard/.adds/libtolinom.so\nfi\n&|' /etc/rc.local.tolino-new
    grep -q tolinom /etc/rc.local.tolino-new && sh -n /etc/rc.local.tolino-new || return 1
    mv /etc/rc.local.tolino-new /etc/rc.local
}

mkdir -p /mnt/onboard/.adds
if install_files && install_boot_script && patch_rc_local; then
    # The next start copies the files again.
    rm -f /mnt/onboard/.adds/VERSION
    echo "$(date) installed $(cat $SRC/files/VERSION)" >> "$LOG"
else
    echo "$(date) install FAILED" >> "$LOG"
fi
sync
# "Failed" on purpose: the updater then deletes update.tar and restarts
# normally, instead of continuing in the recovery system.
exit 1
