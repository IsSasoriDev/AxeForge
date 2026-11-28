#!/bin/sh
# Installs AxeForge on a running Avalon Nano 3S that has a shell (a debug image
# built from Canaan's SDK: root/root over SSH). Run it from the unpacked
# axeforge-nano3s.tar.gz:
#
#   scp axeforge-nano3s.tar.gz root@<miner>:/tmp/ && ssh root@<miner>
#   cd /tmp && tar xzf axeforge-nano3s.tar.gz && sh axeforge/install.sh
#
# It stops Canaan's web server (miner-web) and runs AxeForge on port 80 in its
# place. The miner itself (mm_miner, asic_miner, core_miner) is not touched.
# `sh install.sh --remove` puts miner-web back.
set -e
here=$(cd "$(dirname "$0")" && pwd)

if [ "$1" = "--remove" ]; then
    /etc/init.d/axeforge stop 2>/dev/null || true
    update-rc.d -f axeforge remove 2>/dev/null || rm -f /etc/rc?.d/*axeforge
    rm -f /etc/init.d/axeforge /usr/sbin/axeforged
    rm -rf /usr/share/axeforge
    update-rc.d miner-web defaults 91 09 2>/dev/null || true
    /etc/init.d/miner-web start
    echo "AxeForge removed, Canaan's web page is back."
    exit 0
fi

[ "$(id -u)" = 0 ] || { echo "Run it as root."; exit 1; }
[ -S /run/avalon_miner_api.sock ] || echo "Note: the miner API socket isn't there yet; AxeForge waits for it."
# the root file system has to take new files (a debug image's does)
touch /usr/sbin/.axeforge-test 2>/dev/null && rm -f /usr/sbin/.axeforge-test || {
    echo "The root file system is read-only here: build AxeForge into the image instead (meta-axeforge, see README)."
    exit 1
}

echo "Stopping Canaan's web server (miner-web)"
/etc/init.d/miner-web stop 2>/dev/null || true
update-rc.d -f miner-web remove 2>/dev/null || rm -f /etc/rc?.d/*miner-web

install -m 0755 "$here/axeforged" /usr/sbin/axeforged
mkdir -p /usr/share/axeforge/skeleton
cp "$here/index.html.gz" /usr/share/axeforge/
cp "$here"/skeleton/*.json /usr/share/axeforge/skeleton/
install -m 0755 "$here/axeforge.init" /etc/init.d/axeforge
update-rc.d axeforge defaults 91 09 2>/dev/null || ln -sf ../init.d/axeforge /etc/rc5.d/S91axeforge
/etc/init.d/axeforge start
echo "AxeForge is running: open http://$(ip -4 -o addr show scope global | awk '{print $4}' | cut -d/ -f1 | head -1)/"
