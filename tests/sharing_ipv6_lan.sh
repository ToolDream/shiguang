#!/usr/bin/env bash
# No host interface, routes or firewall changes. No Internet in either namespace.
set -euo pipefail
if [[ ${1:-} != --isolated ]]; then
 root=$(cd "$(dirname "$0")/.." && pwd); dir=$(mktemp -d);trap 'rm -r "$dir"' EXIT
 (cd "$root/sharing" && GOTOOLCHAIN=local go test -c ./engine -o "$dir/peer")
 unshare -Urn timeout 50 bash "$root/tests/sharing_ipv6_lan.sh" --isolated "$dir"
 exit
fi
dir=$2
unshare -n sh -c 'touch "$1/ready"; exec sleep 48' sh "$dir" & child=$!
trap 'kill "$child" 2>/dev/null || :; wait "$child" 2>/dev/null || :' EXIT
for _ in {1..100};do [[ ! -e $dir/ready ]] || break;sleep .02;done
[[ -e $dir/ready ]]
ip link add sga type veth peer name sgb
ip link set sgb netns "$child"
setup(){ local s=$1;shift; "$@" ip link set lo up; "$@" ip link set "sg$s" up
 "$@" ip -6 addr add "fd28:74::$s/64" dev "sg$s" nodad
 "$@" ip -6 addr add "fe80::$s/64" dev "sg$s" nodad;}
setup a; setup b nsenter -t "$child" -n
export SG6_FIXTURE=$dir
SG6_SIDE=b nsenter -t "$child" -n "$dir/peer" -test.v -test.run '^TestIsolatedIPv6Pair$' -test.timeout 40s >"$dir/b.log" 2>&1 & b=$!
set +e
SG6_SIDE=a "$dir/peer" -test.v -test.run '^TestIsolatedIPv6Pair$' -test.timeout 40s; astatus=$?
wait "$b"; bstatus=$?
cat "$dir/b.log"; [[ $astatus == 0 && $bstatus == 0 ]]
