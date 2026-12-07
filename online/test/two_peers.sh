#!/usr/bin/env bash
# Two netplay peers on one machine, through the local lobby (wrangler dev) and a local coturn.
#   0. lan:    no lobby at all; the peers find each other by LAN broadcast (online.lobby = lan).
#   1. direct: the joiner finds the host's session and they connect over UDP (LAN/punched).
#   2. relay:  both peers refuse direct paths, so every packet goes through TURN.
# Needs: node + npm install in online/lobby, coturn (turnserver), and a built castle_net_peer
#   cmake -S src/online -B out/online -G Ninja && cmake --build out/online
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
peer="${PEER:-$root/out/online/castle_net_peer}"
ip="${TEST_IP:-$(hostname -I | awk '{print $1}')}"
lobby_port="${LOBBY_PORT:-8799}"
tmp="$(mktemp -d)"
pids=()
cleanup() { for p in "${pids[@]}"; do kill "$p" 2>/dev/null || true; done; wait 2>/dev/null || true; }
trap cleanup EXIT

echo "== coturn on $ip:3478"
turnserver -n --listening-ip="$ip" --relay-ip="$ip" --listening-port=3478 \
  --lt-cred-mech --user=castle:coop --realm=castle.test --no-tls --no-dtls \
  --min-port=49160 --max-port=49200 --no-cli --log-file=stdout > "$tmp/turn.log" 2>&1 &
pids+=($!)

echo "== lobby on 127.0.0.1:$lobby_port"
(cd "$root/online/lobby" && exec npx wrangler dev --ip 127.0.0.1 --port "$lobby_port" \
  --persist-to "$tmp/state" \
  --var "STUN_URLS:stun:$ip:3478" --var "STATIC_TURN_URLS:turn:$ip:3478?transport=udp" \
  --var STATIC_TURN_USERNAME:castle --var STATIC_TURN_CREDENTIAL:coop) > "$tmp/lobby.log" 2>&1 &
pids+=($!)
for _ in $(seq 120); do curl -sf "http://127.0.0.1:$lobby_port/v1/health" >/dev/null && break; sleep 0.5; done

run_pair() {
  local mode="$1"; shift
  local lobby="http://127.0.0.1:$lobby_port"
  [[ $mode == lan ]] && lobby=lan
  echo "== $mode"
  "$peer" --lobby "$lobby" --name Alucard --build "$mode" --host --seconds 25 "$@" \
    > "$tmp/host-$mode.log" 2>&1 &
  local host=$!
  sleep 2
  local rc=0
  "$peer" --lobby "$lobby" --name Shanoa --build "$mode" --join --expect 50 --seconds 20 "$@" \
    | tee "$tmp/join-$mode.log" || rc=$?
  wait "$host" || true
  cat "$tmp/host-$mode.log"
  return $rc
}

fail=0
run_pair lan || fail=1
grep -q "route=0" "$tmp/join-lan.log" || { echo "lan run did not use a LAN route"; fail=1; }
run_pair direct || fail=1
grep -q "route=1\|route=0" "$tmp/join-direct.log" || { echo "direct run did not use a direct route"; fail=1; }
run_pair relay --relay-only || fail=1
grep -q "route=2" "$tmp/join-relay.log" || { echo "relay run did not use the relay"; fail=1; }
if [[ $fail != 0 ]]; then echo "--- turn log"; tail -30 "$tmp/turn.log"; echo "--- lobby log"; tail -30 "$tmp/lobby.log"; fi
echo "== $([[ $fail == 0 ]] && echo PASS || echo FAIL)"
exit $fail
