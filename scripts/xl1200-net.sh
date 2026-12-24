#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Unified Linux TAP / Layer-2 Ethernet bridge / optional IPv4 NAT helper for
# ivory-xl1200 (IPv4/TCP, Chaosnet 0x0804, DECnet Phase IV 0x6003).

set -euo pipefail

ACTION=""
BRIDGE=""
TAP_LIST=("xl1200tap0")
CIDR="10.12.0.1/24"
ENABLE_NAT=0
OWNER_USER="${SUDO_USER:-${USER:-$(id -un)}}"

usage() {
    cat <<EOF
Usage:
  $(basename "$0") up [options]       Create TAP(s) (and optional L2 bridge / NAT) and bring UP
  $(basename "$0") down [options]     Tear down firewall rules, TAP(s), and optional bridge
  $(basename "$0") status [options]   Show link, address, forwarding, FDB, and firewall state

Options:
  --taps "<t0 t1 ...>" Space-separated TAP names (default: "xl1200tap0"; with --bridge: "tap-xl0 tap-xl1")
  --bridge <name>      Attach TAP(s) to a local L2 bridge (e.g. br-xl1200; stp_state=0, forward_delay=0)
  --cidr <ip/prefix>   Host IPv4 CIDR on bridge or sole TAP, or 'none' (default: ${CIDR})
  --nat                Enable IPv4 masquerade NAT out default uplink (TAP mode only)
  --user <username>    Non-root owner for persistent TAPs (default: ${OWNER_USER})
  -h, --help           Show this help

Examples:
  sudo $(basename "$0") up --taps xl1200tap0 --nat
  sudo $(basename "$0") up --bridge br-xl1200 --taps "tap-xl0 tap-xl1"
  $(basename "$0") status --bridge br-xl1200
  sudo $(basename "$0") down --bridge br-xl1200
EOF
}

[[ $# -ge 1 ]] || { usage; exit 0; }
ACTION="$1"
shift
[[ "$ACTION" == "-h" || "$ACTION" == "--help" ]] && { usage; exit 0; }

TAPS_EXPLICIT=0
while [[ $# -gt 0 ]]; do
    case "$1" in
        --taps)   [[ $# -ge 2 ]] || exit 2; read -r -a TAP_LIST <<< "$2"; TAPS_EXPLICIT=1; shift 2 ;;
        --bridge) [[ $# -ge 2 ]] || exit 2; BRIDGE="$2"; shift 2 ;;
        --cidr)   [[ $# -ge 2 ]] || exit 2; CIDR="$2"; shift 2 ;;
        --nat)    ENABLE_NAT=1; shift ;;
        --user)   [[ $# -ge 2 ]] || exit 2; OWNER_USER="$2"; shift 2 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "error: unknown option '$1'" >&2; usage >&2; exit 2 ;;
    esac
done

if [[ -n "$BRIDGE" && "$TAPS_EXPLICIT" -eq 0 ]]; then
    TAP_LIST=("tap-xl0" "tap-xl1")
fi

as_root() { (( EUID == 0 )) && "$@" || sudo "$@"; }
default_uplink_if() { ip route show default 2>/dev/null | awk '/^default/ {for(i=1;i<=NF;i++) if($i=="dev"){print $(i+1); exit}}'; }

IPT_COMMENT="xl1200-net:${BRIDGE:-${TAP_LIST[0]}}"
NFT_TABLE="xl1200_nat_${TAP_LIST[0]}"

case "$ACTION" in
    up)
        id -u "$OWNER_USER" >/dev/null 2>&1 || { echo "error: user '$OWNER_USER' not found" >&2; exit 1; }
        if [[ -n "$BRIDGE" ]]; then
            if ip link show dev "$BRIDGE" >/dev/null 2>&1; then
                as_root ip link set dev "$BRIDGE" type bridge stp_state 0 forward_delay 0 mcast_snooping 0
            else
                as_root ip link add name "$BRIDGE" type bridge stp_state 0 forward_delay 0 mcast_snooping 0
            fi
            as_root ip addr flush dev "$BRIDGE" || true
            [[ "$CIDR" != "none" ]] && as_root ip addr add "$CIDR" dev "$BRIDGE"
            as_root ip link set dev "$BRIDGE" up
        fi
        for tap in "${TAP_LIST[@]}"; do
            if ! ip link show dev "$tap" >/dev/null 2>&1; then
                as_root ip tuntap add dev "$tap" mode tap user "$OWNER_USER"
            fi
            if [[ -n "$BRIDGE" ]]; then
                as_root ip addr flush dev "$tap" || true
                as_root ip link set dev "$tap" master "$BRIDGE"
            elif [[ "${#TAP_LIST[@]}" -eq 1 && "$CIDR" != "none" ]]; then
                as_root ip addr flush dev "$tap" || true
                as_root ip addr add "$CIDR" dev "$tap"
            fi
            as_root ip link set dev "$tap" up
        done
        if [[ -n "$BRIDGE" ]] && command -v iptables >/dev/null 2>&1; then
            as_root iptables -C INPUT -i "$BRIDGE" -m comment --comment "$IPT_COMMENT" -j ACCEPT 2>/dev/null || \
                as_root iptables -I INPUT 1 -i "$BRIDGE" -m comment --comment "$IPT_COMMENT" -j ACCEPT
            as_root iptables -C FORWARD -i "$BRIDGE" -o "$BRIDGE" -m comment --comment "$IPT_COMMENT" -j ACCEPT 2>/dev/null || \
                as_root iptables -I FORWARD 1 -i "$BRIDGE" -o "$BRIDGE" -m comment --comment "$IPT_COMMENT" -j ACCEPT
        elif [[ "$ENABLE_NAT" -eq 1 ]]; then
            as_root sysctl -w net.ipv4.ip_forward=1 >/dev/null
            uplink="$(default_uplink_if || true)"
            if command -v nft >/dev/null 2>&1; then
                as_root nft delete table ip "$NFT_TABLE" 2>/dev/null || true
                as_root nft add table ip "$NFT_TABLE"
                as_root nft "add chain ip $NFT_TABLE postrouting { type nat hook postrouting priority srcnat; policy accept; }"
                as_root nft "add chain ip $NFT_TABLE forward { type filter hook forward priority filter; policy accept; }"
                if [[ -n "$uplink" ]]; then
                    as_root nft add rule ip "$NFT_TABLE" postrouting oifname "$uplink" ip saddr "$CIDR" masquerade
                    as_root nft add rule ip "$NFT_TABLE" forward iifname "${TAP_LIST[0]}" oifname "$uplink" accept
                    as_root nft add rule ip "$NFT_TABLE" forward iifname "$uplink" oifname "${TAP_LIST[0]}" ct state related,established accept
                else
                    as_root nft add rule ip "$NFT_TABLE" postrouting ip saddr "$CIDR" masquerade
                fi
            elif command -v iptables >/dev/null 2>&1 && [[ -n "$uplink" ]]; then
                as_root iptables -t nat -C POSTROUTING -s "$CIDR" -o "$uplink" -j MASQUERADE 2>/dev/null || \
                    as_root iptables -t nat -A POSTROUTING -s "$CIDR" -o "$uplink" -j MASQUERADE
            fi
        fi
        echo "Ready. Attach emulator with: --eth-tap ${TAP_LIST[0]}"
        ;;
    down)
        if [[ -n "$BRIDGE" ]] && command -v iptables >/dev/null 2>&1; then
            while as_root iptables -D INPUT -i "$BRIDGE" -m comment --comment "$IPT_COMMENT" -j ACCEPT 2>/dev/null; do :; done
            while as_root iptables -D FORWARD -i "$BRIDGE" -o "$BRIDGE" -m comment --comment "$IPT_COMMENT" -j ACCEPT 2>/dev/null; do :; done
        fi
        command -v nft >/dev/null 2>&1 && as_root nft delete table ip "$NFT_TABLE" 2>/dev/null || true
        for tap in "${TAP_LIST[@]}"; do
            if ip link show dev "$tap" >/dev/null 2>&1; then
                as_root ip link set dev "$tap" down || true
                as_root ip tuntap del dev "$tap" mode tap || true
            fi
        done
        if [[ -n "$BRIDGE" ]] && ip link show dev "$BRIDGE" >/dev/null 2>&1; then
            as_root ip link set dev "$BRIDGE" down || true
            as_root ip link del dev "$BRIDGE" type bridge || true
        fi
        ;;
    status)
        if [[ -n "$BRIDGE" ]]; then
            ip -d addr show dev "$BRIDGE" 2>/dev/null || echo "Bridge '$BRIDGE' not present."
            command -v bridge >/dev/null 2>&1 && bridge fdb show br "$BRIDGE" 2>/dev/null || true
        fi
        for tap in "${TAP_LIST[@]}"; do
            ip -d addr show dev "$tap" 2>/dev/null || echo "TAP '$tap' not present."
        done
        echo "ip_forward=$(cat /proc/sys/net/ipv4/ip_forward 2>/dev/null || echo '?')"
        ;;
    *) echo "error: unknown action '$ACTION'" >&2; usage >&2; exit 2 ;;
esac
