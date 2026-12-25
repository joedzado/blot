#!/usr/bin/env bash
# Cross-compile blot and the web page on the Mac, copy them to the Pi, and
# swap them in for InkyPi.
# usage: [TIME_SERVER=host] ./deploy.sh [user@host]
#   user@host: the Pi and the account the frame runs as (needs sudo). Left out: $BLOT_HOST,
#   else the first line of .blot-host in this folder (not in git).
#   TIME_SERVER: NTP server for the Pi's clock (e.g. a machine on the LAN when the
#   Pi has no internet). Set: written to systemd-timesyncd with no internet
#   fallback. Unset: the Pi's time settings are left alone.
set -euo pipefail
cd "$(dirname "$0")"
HOST=${1:-${BLOT_HOST:-$(head -1 .blot-host 2>/dev/null || true)}}
[ -n "$HOST" ] || { echo "usage: ./deploy.sh user@host   (or set BLOT_HOST, or write it to .blot-host)" >&2; exit 2; }
TIME_SERVER=${TIME_SERVER:-}
REVET=${REVET:-revet}
STRIP=${STRIP:-$(command -v llvm-strip || echo /opt/homebrew/opt/llvm/bin/llvm-strip)}

./cross.sh
(cd web && "$REVET" build --target linux-arm64)
"$STRIP" -o build/blot-web web/build/linux-arm64/revet

scp build/blot build/blot-web systemd/blot.service systemd/blot-web.service blot.conf "$HOST:/tmp/"
ssh "$HOST" TIME_SERVER="$TIME_SERVER" '
  set -e
  # Keep the programs being replaced, one copy each, to go back to by hand.
  for p in blot blot-web; do
    [ ! -f /usr/local/bin/$p ] || sudo cp -p /usr/local/bin/$p /usr/local/bin/$p.prev
  done
  sudo install -m 755 /tmp/blot /usr/local/bin/blot
  sudo install -m 755 /tmp/blot-web /usr/local/bin/blot-web
  # Both services run as the account that deploys.
  U=$(id -un) G=$(id -gn)
  for u in blot blot-web; do
    sed "s/^User=.*/User=$U/" /tmp/$u.service | sudo tee /etc/systemd/system/$u.service >/dev/null
  done
  if [ ! -f /etc/blot-web.env ]; then
    echo "REVET_COOKIE_KEY=$(openssl rand -hex 32)" | sudo tee /etc/blot-web.env >/dev/null
    sudo chmod 600 /etc/blot-web.env
  fi
  # Config: owned by that account so scp and the web page can edit it. An existing
  # config is never overwritten; push changes with scp (see blot.conf).
  sudo install -d -o "$U" -g "$G" -m 755 /etc/blot
  [ -f /etc/blot/blot.conf ] || install -m 644 /tmp/blot.conf /etc/blot/blot.conf
  # Photo folder + upload landing dirs: revet rejects world-readable upload dirs.
  sudo install -d -o "$U" -g "$G" -m 755 /var/lib/blot /var/lib/blot/photos /var/lib/blot/web
  sudo install -d -o "$U" -g "$G" -m 700 /var/lib/blot/web/app/uploads/files/incoming
  sudo install -d -o "$U" -g "$G" -m 750 /var/lib/blot/web/app/uploads/files/validated
  if [ -n "$TIME_SERVER" ]; then
    sudo install -d /etc/systemd/timesyncd.conf.d
    printf "[Time]\n# Written by blot deploy.sh (TIME_SERVER).\nNTP=%s\nFallbackNTP=\n" "$TIME_SERVER" |
      sudo tee /etc/systemd/timesyncd.conf.d/blot.conf >/dev/null
    sudo systemctl enable systemd-timesyncd >/dev/null 2>&1
    sudo systemctl restart systemd-timesyncd
  fi
  sudo systemctl daemon-reload
  sudo systemctl disable --now inkypi frame-watch 2>/dev/null || true
  sudo systemctl enable blot blot-web
  sudo systemctl restart blot blot-web
  systemctl --no-pager --lines=0 status blot blot-web | grep -E "●|Active"
'
