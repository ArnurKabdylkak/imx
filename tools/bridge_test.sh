#!/usr/bin/env bash
# Проверка L2-моста EVK (apps/eth_bridge) с одного ПК с двумя Ethernet-портами.
#
# Каждый порт ПК уходит в свой network namespace: иначе Linux доставит трафик
# между своими адресами внутри себя, мимо кабеля и моста.
#
#   sudo tools/bridge_test.sh up [IF_A] [IF_B]   порты в netns, адреса 10.99.0.1/.2
#   sudo tools/bridge_test.sh speed 100|1000     ограничить автосогласование портов ПК
#   sudo tools/bridge_test.sh test               ping, затем iperf3 TCP/UDP в обе стороны
#   sudo tools/bridge_test.sh vlan               то же поверх VLAN 10 (кадры 1522 байта)
#   sudo tools/bridge_test.sh down               вернуть порты и NetworkManager
#
# По умолчанию IF_A=enp0s31f6, IF_B=enp0s13f0u2c2.
set -euo pipefail

cmd="${1:-}"
NSA=brtest_a NSB=brtest_b
IPA=10.99.0.1 IPB=10.99.0.2
STATE=/run/bridge_test.ifaces
DUR="${DUR:-10}"

[ "$(id -u)" -eq 0 ] || { echo "нужен root: sudo $0 $*" >&2; exit 1; }

ifaces() {
	[ -f "$STATE" ] || { echo "сначала: sudo $0 up" >&2; exit 1; }
	read -r A B < "$STATE"
}

up() {
	local A="${1:-enp0s31f6}" B="${2:-enp0s13f0u2c2}"

	[ ! -f "$STATE" ] || { echo "уже поднято ($(cat "$STATE")), сначала down" >&2; exit 1; }
	echo "$A $B" > "$STATE"

	for i in "$A" "$B"; do
		nmcli dev set "$i" managed no 2>/dev/null || true
	done

	ip netns add "$NSA"
	ip netns add "$NSB"
	ip link set "$A" netns "$NSA"
	ip link set "$B" netns "$NSB"

	ip -n "$NSA" addr flush dev "$A"
	ip -n "$NSB" addr flush dev "$B"
	ip -n "$NSA" addr add "$IPA/24" dev "$A"
	ip -n "$NSB" addr add "$IPB/24" dev "$B"
	for ns in "$NSA" "$NSB"; do ip -n "$ns" link set lo up; done
	ip -n "$NSA" link set "$A" up
	ip -n "$NSB" link set "$B" up

	echo "$NSA: $A $IPA  MAC $(ip -n "$NSA" -br link show "$A" | awk '{print $3}')"
	echo "$NSB: $B $IPB  MAC $(ip -n "$NSB" -br link show "$B" | awk '{print $3}')"
	echo "ждём линк..."
	sleep 3
	ip netns exec "$NSA" ethtool "$A" | grep -E 'Speed|Link detected'
	ip netns exec "$NSB" ethtool "$B" | grep -E 'Speed|Link detected'
}

speed() {
	local s="${1:-}"
	ifaces
	case "$s" in 100|1000) ;; *) echo "speed 100|1000" >&2; exit 1 ;; esac
	# не всякий драйвер умеет (cdc_ether - нет): тогда порт остаётся как есть
	ip netns exec "$NSA" ethtool -s "$A" speed "$s" duplex full autoneg on ||
		echo "$A: скорость не меняется драйвером, оставлен как есть"
	ip netns exec "$NSB" ethtool -s "$B" speed "$s" duplex full autoneg on ||
		echo "$B: скорость не меняется драйвером, оставлен как есть"
	echo "автосогласование на $s Мбит/с, ждём линк..."
	sleep 4
	ip netns exec "$NSA" ethtool "$A" | grep -E 'Speed|Link detected'
	ip netns exec "$NSB" ethtool "$B" | grep -E 'Speed|Link detected'
}

test_bridge() {
	ifaces
	echo "== ping $IPA -> $IPB (ARP broadcast + unicast через мост)"
	ip netns exec "$NSA" ping -c 5 -W 1 "$IPB"

	echo "== ping с кадрами 1472 байта данных (кадр 1514, полный MTU)"
	ip netns exec "$NSA" ping -c 5 -W 1 -M do -s 1472 "$IPB"

	ip netns exec "$NSB" iperf3 -s -D -1 >/dev/null
	sleep 0.5
	echo "== iperf3 TCP $A -> $B, ${DUR} с"
	ip netns exec "$NSA" iperf3 -c "$IPB" -t "$DUR"

	ip netns exec "$NSB" iperf3 -s -D -1 >/dev/null
	sleep 0.5
	echo "== iperf3 TCP $B -> $A (-R), ${DUR} с"
	ip netns exec "$NSA" iperf3 -c "$IPB" -t "$DUR" -R

	ip netns exec "$NSB" iperf3 -s -D -1 >/dev/null
	sleep 0.5
	echo "== iperf3 UDP $A -> $B, ${RATE:-900M}, потери"
	ip netns exec "$NSA" iperf3 -c "$IPB" -t "$DUR" -u -b "${RATE:-900M}"

	ip netns exec "$NSB" iperf3 -s -D -1 >/dev/null
	sleep 0.5
	echo "== iperf3 UDP $B -> $A (-R), ${RATE:-900M}, потери"
	ip netns exec "$NSA" iperf3 -c "$IPB" -t "$DUR" -u -b "${RATE:-900M}" -R
}

test_vlan() {
	local VA=10.99.10.1 VB=10.99.10.2
	ifaces
	ip -n "$NSA" link show vl10 >/dev/null 2>&1 || {
		ip -n "$NSA" link add link "$A" name vl10 type vlan id 10
		ip -n "$NSB" link add link "$B" name vl10 type vlan id 10
		ip -n "$NSA" addr add "$VA/24" dev vl10
		ip -n "$NSB" addr add "$VB/24" dev vl10
		ip -n "$NSA" link set vl10 up
		ip -n "$NSB" link set vl10 up
		sleep 1
	}
	echo "== VLAN 10: ping $VA -> $VB"
	ip netns exec "$NSA" ping -c 5 -W 1 "$VB"

	echo "== VLAN 10: ping 1472 байта данных (кадр 1518 + FCS = 1522 на проводе)"
	ip netns exec "$NSA" ping -c 5 -W 1 -M do -s 1472 "$VB"

	echo "== VLAN 10: ping обратно 1472 байта"
	ip netns exec "$NSB" ping -c 5 -W 1 -M do -s 1472 "$VA"

	ip netns exec "$NSB" iperf3 -s -D -1 >/dev/null
	sleep 0.5
	echo "== VLAN 10: iperf3 TCP $A -> $B, ${DUR} с"
	ip netns exec "$NSA" iperf3 -c "$VB" -t "$DUR"
}

down() {
	ifaces
	ip -n "$NSA" link set "$A" netns 1 2>/dev/null || true
	ip -n "$NSB" link set "$B" netns 1 2>/dev/null || true
	ip netns del "$NSA" 2>/dev/null || true
	ip netns del "$NSB" 2>/dev/null || true
	for i in "$A" "$B"; do
		ethtool -s "$i" autoneg on advertise 0x3f 2>/dev/null || true
		nmcli dev set "$i" managed yes 2>/dev/null || true
	done
	rm -f "$STATE"
	echo "порты $A $B возвращены NetworkManager"
}

case "$cmd" in
	up)    shift; up "$@" ;;
	speed) shift; speed "$@" ;;
	test)  test_bridge ;;
	vlan)  test_vlan ;;
	down)  down ;;
	*)     sed -n 2,13p "$0"; exit 1 ;;
esac
