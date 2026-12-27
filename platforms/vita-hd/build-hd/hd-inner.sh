#!/usr/bin/env bash
# Runs INSIDE the Vita build container (run-hd.sh: VITA_BUILD_IMAGE). usage: hd-inner.sh gen|build|all|link|sh <args>
set -uo pipefail
export VITASDK=/opt/vitasdk PATH=/opt/vitasdk/bin:$PATH
cmd=$1; shift
mkdir -p /work/hd
case $cmd in
  gen) python3 -I /build/gen_ninja.py /src /work/hd /opt/vitasdk /vdeps ;;
  build) python3 -I /build/gen_ninja.py /src /work/hd /opt/vitasdk /vdeps && ninja -C /work/hd -k 0 -j9 "$@" ;;
  all) python3 -I /build/gen_ninja.py /src /work/hd /opt/vitasdk /vdeps && ninja -C /work/hd -k 0 -j9 && bash /build/hd-link.sh "$@" ;;
  link) bash /build/hd-link.sh "$@" ;;
  sh) bash -c "$*" ;;
  *) echo "unknown $cmd"; exit 2 ;;
esac
