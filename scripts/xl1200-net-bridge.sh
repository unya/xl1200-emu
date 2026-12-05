#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Manage an isolated local Linux Layer-2 Ethernet bridge + user-owned persistent
# TAP interfaces for multi-node ivory-xl1200 networking (IPv4/TCP, Chaosnet
# 0x0804, DECnet Phase IV 0x6003). Does NOT touch host default routes or uplinks.

set -euo pipefail

BRIDGE="br-xl1200"
CIDR="10.12.0.1/24"
TAPS="tap-xl0 tap-xl1"
OWNER_USER="${SUDO_USER:-${USER:-$(id -un)}}"

usage() {
    cat <<EOF
Usage:
  $(basename "$0") up [options]       Create bridge + user-owned TAPs and bring links UP
  $(basename "$0") down [options]     Remove firewall rules, TAPs, and bridge
  $(basename "$0") status [options]   Show bridge, TAPs, IPs, FDB MAC table, and firewall state

Options:
  --bridge <name>      Bridge interface name (default: ${BRIDGE})
  --cidr <ip/prefix>   Host IPv4 CIDR on bridge, or 'none' (default: ${CIDR})
  --taps "<t0 t1 ...>" Space-separated TAP names (default: "${TAPS}")
  --user <username>    Non-root owner for persistent TAPs (default: ${OWNER_USER})
  -h, --help           Show this help

Examples:
  sudo $(basename "$0") up
  sudo $(basename "$0") up --bridge br-xl1200 --cidr 10.12.0.1/24 --taps "tap-xl0 tap-xl1"
  $(basename "$0") status
  sudo $(basename "$0") down
EOF
}

if [[ $# -lt 1 ]] || [[ "$1" == "-h" ]] || [[ "$1" == "--help" ]]; then
    usage
    exit 0
fi

ACTION="$1"
shift

while [[ $# -gt 0 ]]; do
    case "$1" in
        --bridge)
            [[ $# -ge 2 ]] || { echo "error: --bridge requires an argument" >&2; exit 1; }
            BRIDGE="$2"
            shift 2
            ;;
        --cidr)
            [[ $# -ge 2 ]] || { echo "error: --cidr requires an argument" >&2; exit 1; }
            CIDR="$2"
            shift 2
            ;;
        --taps)
            [[ $# -ge 2 ]] || { echo "error: --taps requires an argument" >&2; exit 1; }
            TAPS="$2"
            shift 2
            ;;
        --user)
            [[ $# -ge 2 ]] || { echo "error: --user requires an argument" >&2; exit 1; }
            OWNER_USER="$2"
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "error: unknown option '$1'" >&2
            usage >&2
            exit 1
            ;;
    esac
done

read -r -a TAP_LIST <<< "${TAPS}"
IPT_COMMENT="xl1200-net-bridge:${BRIDGE}"

as_root() {
    if (( EUID == 0 )); then
        "$@"
    else
        sudo "$@"
    fi
}

ipt_add_rule() {
    local chain="$1"
    shift
    if ! as_root iptables -C "${chain}" "$@" 2>/dev/null; then
        as_root iptables -I "${chain}" 1 "$@"
    fi
}

ipt_del_rule() {
    local chain="$1"
    shift
    while as_root iptables -C "${chain}" "$@" 2>/dev/null; do
        as_root iptables -D "${chain}" "$@" || break
    done
}

configure_firewall_up() {
    if command -v iptables >/dev/null 2>&1; then
        # Allow host <-> bridge IPv4/ICMP/TCP traffic (e.g. NixOS nixos-fw) and
        # intra-bridge forwarding (in case br_netfilter is loaded). Never touches
        # any uplink NIC or NAT table.
        ipt_add_rule INPUT -i "${BRIDGE}" -m comment --comment "${IPT_COMMENT}" -j ACCEPT
        ipt_add_rule FORWARD -i "${BRIDGE}" -o "${BRIDGE}" -m comment --comment "${IPT_COMMENT}" -j ACCEPT
        echo "  iptables ACCEPT rules ensured for ${BRIDGE} (INPUT + intra-bridge FORWARD)."
    fi

    if [[ -r /proc/sys/net/bridge/bridge-nf-call-iptables ]]; then
        local bnf
        bnf="$(cat /proc/sys/net/bridge/bridge-nf-call-iptables 2>/dev/null || echo '?')"
        if [[ "${bnf}" == "1" ]]; then
            echo "  note: br_netfilter bridge-nf-call-iptables=1 (intra-bridge FORWARD ACCEPT rule active)."
        fi
    fi

    if command -v nft >/dev/null 2>&1; then
        if as_root nft list tables 2>/dev/null | grep -q .; then
            echo "  note: host has active nftables tables; verify '${BRIDGE}' is not blocked by custom nft rules."
        fi
    fi
}

configure_firewall_down() {
    if command -v iptables >/dev/null 2>&1; then
        ipt_del_rule INPUT -i "${BRIDGE}" -m comment --comment "${IPT_COMMENT}" -j ACCEPT
        ipt_del_rule FORWARD -i "${BRIDGE}" -o "${BRIDGE}" -m comment --comment "${IPT_COMMENT}" -j ACCEPT
        echo "  Removed iptables rules for ${BRIDGE} (if any)."
    fi
}

case "${ACTION}" in
    up)
        if ! id -u "${OWNER_USER}" >/dev/null 2>&1; then
            echo "error: user '${OWNER_USER}' does not exist" >&2
            exit 1
        fi

        echo "Bringing up L2 bridge '${BRIDGE}' (CIDR: ${CIDR}, TAPs: ${TAPS}, owner: ${OWNER_USER})..."

        if ip link show dev "${BRIDGE}" >/dev/null 2>&1; then
            echo "  Bridge '${BRIDGE}' already exists; applying L2 settings."
            as_root ip link set dev "${BRIDGE}" type bridge stp_state 0 forward_delay 0 mcast_snooping 0
        else
            as_root ip link add name "${BRIDGE}" type bridge stp_state 0 forward_delay 0 mcast_snooping 0
            echo "  Created bridge '${BRIDGE}' (stp_state=0, forward_delay=0, mcast_snooping=0)."
        fi

        as_root ip addr flush dev "${BRIDGE}" || true
        if [[ "${CIDR}" != "none" ]]; then
            as_root ip addr add "${CIDR}" dev "${BRIDGE}"
            echo "  Assigned ${CIDR} to ${BRIDGE}."
        fi
        as_root ip link set dev "${BRIDGE}" up

        for tap in "${TAP_LIST[@]}"; do
            if ip link show dev "${tap}" >/dev/null 2>&1; then
                echo "  TAP '${tap}' already exists; re-enslaving to '${BRIDGE}'."
            else
                as_root ip tuntap add dev "${tap}" mode tap user "${OWNER_USER}"
                echo "  Created persistent TAP '${tap}' owned by '${OWNER_USER}'."
            fi
            as_root ip addr flush dev "${tap}" || true
            as_root ip link set dev "${tap}" master "${BRIDGE}"
            as_root ip link set dev "${tap}" up
        done

        configure_firewall_up

        echo "Ready. L2 bridge '${BRIDGE}' forwards all EtherTypes (0x0800 IPv4, 0x0806 ARP, 0x0804 Chaosnet, 0x6003 DECnet)."
        echo "Example dual-node launch:"
        echo "  Node A: --eth-tap ${TAP_LIST[0]:-tap-xl0} --mac 08:00:05:00:00:10"
        echo "  Node B: --eth-tap ${TAP_LIST[1]:-tap-xl1} --mac 08:00:05:00:00:11"
        ;;

    down)
        echo "Tearing down L2 bridge '${BRIDGE}' and TAPs (${TAPS})..."
        configure_firewall_down

        for tap in "${TAP_LIST[@]}"; do
            if ip link show dev "${tap}" >/dev/null 2>&1; then
                as_root ip link set dev "${tap}" nomaster 2>/dev/null || true
                as_root ip link set dev "${tap}" down || true
                as_root ip tuntap del dev "${tap}" mode tap 2>/dev/null || \
                    as_root ip link delete dev "${tap}" 2>/dev/null || true
                echo "  Deleted TAP '${tap}'."
            else
                echo "  TAP '${tap}' not present."
            fi
        done

        if ip link show dev "${BRIDGE}" >/dev/null 2>&1; then
            as_root ip link set dev "${BRIDGE}" down || true
            as_root ip link delete dev "${BRIDGE}" type bridge
            echo "  Deleted bridge '${BRIDGE}'."
        else
            echo "  Bridge '${BRIDGE}' not present."
        fi
        ;;

    status)
        echo "=== Bridge: ${BRIDGE} ==="
        if ip link show dev "${BRIDGE}" >/dev/null 2>&1; then
            ip -d addr show dev "${BRIDGE}"
        else
            echo "Bridge '${BRIDGE}' is not present."
        fi

        echo
        echo "=== Enslaved TAP Interfaces ==="
        for tap in "${TAP_LIST[@]}"; do
            if ip link show dev "${tap}" >/dev/null 2>&1; then
                ip -d link show dev "${tap}"
            else
                echo "TAP '${tap}' is not present."
            fi
        done

        echo
        echo "=== Bridge FDB MAC Table (${BRIDGE}) ==="
        if ip link show dev "${BRIDGE}" >/dev/null 2>&1; then
            if command -v bridge >/dev/null 2>&1; then
                bridge fdb show br "${BRIDGE}"
            else
                echo "(bridge tool not found)"
            fi
        else
            echo "(bridge not present)"
        fi

        echo
        echo "=== Sysctl & Firewall ==="
        for key in \
            /proc/sys/net/bridge/bridge-nf-call-iptables \
            /proc/sys/net/bridge/bridge-nf-call-arptables \
            /proc/sys/net/bridge/bridge-nf-call-ip6tables \
            /proc/sys/net/ipv4/ip_forward; do
            if [[ -r "${key}" ]]; then
                echo "${key}=$(cat "${key}")"
            fi
        done
        if command -v iptables >/dev/null 2>&1; then
            if (( EUID == 0 )); then
                iptables -S INPUT 2>/dev/null | grep -F "${IPT_COMMENT}" || echo "iptables INPUT: no ${IPT_COMMENT} rule"
                iptables -S FORWARD 2>/dev/null | grep -F "${IPT_COMMENT}" || echo "iptables FORWARD: no ${IPT_COMMENT} rule"
            else
                echo "(run 'status' with sudo to inspect iptables rules)"
            fi
        fi
        ;;

    *)
        echo "error: unknown action '${ACTION}'" >&2
        usage >&2
        exit 1
        ;;
esac
