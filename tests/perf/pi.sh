#!/usr/bin/env bash
# Runs the perf benchmarks and the parity check on the frame itself (a Pi Zero 2 W), where the
# time matters. Photos are read from, and results written to, the Pi's /tmp; the panel and the
# running slideshow are not touched.
# Needs two photos of your own in tests/perf/inputs/ (not in git): portrait.jpeg and
# landscape.jpeg. golden.txt holds the hashes for the pair it was written with; with other
# photos, write it again from a commit you trust (`pi.sh parity --write`). Run by `perfgate`.
#   pi.sh bench preview|thumb <input>   prints "ms: N" for one run, timed on the Pi
#   pi.sh stages <input> [blur|crop]    per-stage times
#   pi.sh cost preview|thumb <input>    one run: "cpu_ms: N" (user+system), "rss_kb: N" (peak), "ms: N"
#   pi.sh parity [--write]              compare every output with tests/perf/golden.txt
set -euo pipefail
cd "$(dirname "$0")/../.."
HOST=${BLOT_PERF_HOST:-${BLOT_HOST:-$(head -1 .blot-host 2>/dev/null || true)}}
[ -n "$HOST" ] || { echo "pi.sh: set BLOT_HOST or write user@host to .blot-host" >&2; exit 2; }
DIR=/tmp/blot-perf
SSH=(ssh -o BatchMode=yes -o ControlMaster=auto -o ControlPath=/tmp/blot-perf-%C -o ControlPersist=120 "$HOST")

push() {
  "${SSH[@]}" "mkdir -p $DIR/state $DIR/in"
  rsync -a -e "ssh -o ControlPath=/tmp/blot-perf-%C" tests/perf/inputs/ "$HOST:$DIR/in/"
  rsync -a --checksum -e "ssh -o ControlPath=/tmp/blot-perf-%C" build/blot build/stages build/pixhash "$HOST:$DIR/"
  "${SSH[@]}" "printf 'folder=$DIR/in\nfit=%s\norientation=%s\nsaturation=0.5\n' blur landscape > $DIR/blur.conf;
               printf 'folder=$DIR/in\nfit=%s\norientation=%s\nsaturation=0.5\n' crop portrait > $DIR/crop.conf"
}
ENV="BLOT_STATE=$DIR/state BLOT_CONFIG=$DIR/blur.conf"

case "${1:-}" in
  bench)
    push
    case "$2" in
      preview) CMD="$DIR/blot preview $DIR/in/$3 $DIR/bench.png" ;;
      thumb) CMD="$DIR/blot thumb $DIR/in/$3 $DIR/bench.jpg" ;;
      *) exit 2 ;;
    esac
    "${SSH[@]}" "a=\$(date +%s%N); $ENV $CMD 2>/dev/null; b=\$(date +%s%N); echo ms: \$(( (b - a) / 1000000 ))"
    ;;
  cost)
    push
    case "$2" in
      preview) CMD="$DIR/blot preview $DIR/in/$3 $DIR/bench.png" ;;
      thumb) CMD="$DIR/blot thumb $DIR/in/$3 $DIR/bench.jpg" ;;
      *) exit 2 ;;
    esac
    "${SSH[@]}" "env $ENV python3 -c 'import resource,subprocess,sys,time
t=time.time(); subprocess.run(sys.argv[1:],stderr=subprocess.DEVNULL,check=True)
r=resource.getrusage(resource.RUSAGE_CHILDREN)
print(\"cpu_ms:\",int((r.ru_utime+r.ru_stime)*1000)); print(\"rss_kb:\",r.ru_maxrss); print(\"ms:\",int((time.time()-t)*1000))' $CMD"
    ;;
  stages)
    push
    "${SSH[@]}" "$DIR/stages $DIR/in/$2 ${3:-blur} 3"
    ;;
  parity)
    push
    OUT=$("${SSH[@]}" "set -e; cd $DIR; rm -rf out; mkdir out
      for f in in/*; do n=\$(basename \$f)
        $ENV ./blot preview \$f out/\$n.blur.png 2>/dev/null
        BLOT_STATE=$DIR/state BLOT_CONFIG=$DIR/crop.conf ./blot preview \$f out/\$n.crop.png 2>/dev/null
        $ENV ./blot thumb \$f out/\$n.thumb.jpg
        echo \$n blur \$(./pixhash out/\$n.blur.png)
        echo \$n crop \$(./pixhash out/\$n.crop.png)
        echo \$n thumb \$(sha256sum < out/\$n.thumb.jpg | cut -c1-32)
      done")
    if [ "${2:-}" = --write ]; then echo "$OUT" > tests/perf/golden.txt; echo "$OUT"; exit 0; fi
    diff <(echo "$OUT") tests/perf/golden.txt
    ;;
  *) exit 2 ;;
esac
