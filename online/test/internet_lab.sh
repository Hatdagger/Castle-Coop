#!/usr/bin/env bash
# A small simulated internet for testing Xenia Netplay mode with two copies of the game (root,
# Linux). "Internet" bridge 203.0.113.0/24 with the stand-in server at 203.0.113.1:36000, and two
# home routers that NAT their own LAN:
#   rA: 203.0.113.2, LAN 192.168.1.0/24, host machine hA = 192.168.1.2, UPnP (fake_igd with
#       real DNAT rules)
#   rB: 203.0.113.3, LAN 192.168.2.0/24, guest machine hB = 192.168.2.2, no UPnP, and its NAT
#       moves UDP source ports to 50000-50999 like many home and carrier routers
# Run games with: ip netns exec hA <hod ...> --online.lobby=xenia:http://203.0.113.1:36000
#   internet_lab.sh up | down
set -e
here=$(cd "$(dirname "$0")" && pwd)
if [ "$1" = down ]; then
  pkill -f xenia_standin.mjs || true; pkill -f fake_igd.mjs || true
  for n in rA rB hA hB; do ip netns del $n 2>/dev/null || true; done
  ip link del br-net 2>/dev/null || true
  exit 0
fi
ip link add br-net type bridge; ip addr add 203.0.113.1/24 dev br-net; ip link set br-net up
setup() {
  X=$1; W=$2; L=$3
  ip netns add r$X; ip netns add h$X
  ip link add w$X type veth peer name wan; ip link set wan netns r$X; ip link set w$X master br-net; ip link set w$X up
  ip link add lan type veth peer name eth0 netns h$X; ip link set lan netns r$X
  ip -n r$X addr add $W/24 dev wan; ip -n r$X addr add $L.1/24 dev lan
  for i in wan lan lo; do ip -n r$X link set $i up; done
  ip netns exec r$X sysctl -qw net.ipv4.ip_forward=1
  ip -n h$X addr add $L.2/24 dev eth0; ip -n h$X link set eth0 up; ip -n h$X link set lo up
  ip -n h$X route add default via $L.1
}
setup A 203.0.113.2 192.168.1
setup B 203.0.113.3 192.168.2
ip netns exec rA iptables -t nat -A POSTROUTING -o wan -j MASQUERADE
ip netns exec rB iptables -t nat -A POSTROUTING -o wan -p udp -j MASQUERADE --to-ports 50000-50999 --random
ip netns exec rB iptables -t nat -A POSTROUTING -o wan -j MASQUERADE
nohup node "$here/xenia_standin.mjs" 36000 203.0.113.1 > /tmp/xenia_standin.log 2>&1 &
nohup ip netns exec rA node "$here/fake_igd.mjs" 192.168.1.1 --iptables wan > /tmp/fake_igd.log 2>&1 &
echo "internet lab up: server 203.0.113.1:36000, host netns hA, guest netns hB (logs in /tmp)"
