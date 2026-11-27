#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Manage a persistent Linux TAP device + optional IPv4 NAT masquerade for
# Layer-2 Ethernet / Chaosnet / TCP-IP with ivory-xl1200 --eth-tap.

set -euo pipefail

usage() {
    cat <<EOF
Usage:
  $(basename "$0") up [tap_if] [cidr] [--no-nat]   Create TAP device, set UP, and configure NAT (default: xl1200tap0 10.12.0.1/24)
  $(basename "$0") down [tap_if]                   Tear down NAT rule and delete TAP device (default: xl1200tap0)
  $(basename "$0") status [tap_if]                 Show TAP link, addresses, forwarding & firewall state

Examples:
  $(basename "$0") up
  $(basename "$0") up xl1200tap0 10.12.0.1/24
  ./scripts/run-xl1200-macivory.sh --net tap:xl1200tap0
  $(basename "$0") down xl1200tap0
EOF
}

if [[ $# -lt 1 ]] || [[ "$1" == "-h" ]] || [[ "$1" == "--help" ]]; then
    usage
    exit 0
fi

ACTION="$1"
shift

TAP_IF="xl1200tap0"
CIDR="10.12.0.1/24"
ENABLE_NAT=1

pos_args=()
while [[ $# -gt 0 ]]; do
    case "$1" in
        --no-nat)
            ENABLE_NAT=0
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            pos_args+=("$1")
            shift
            ;;
    esac
done

if (( ${#pos_args[@]} >= 1 )); then
    TAP_IF="${pos_args[0]}"
fi
if (( ${#pos_args[@]} >= 2 )); then
    CIDR="${pos_args[1]}"
fi

OWNER_USER="${SUDO_USER:-$USER}"
NFT_TABLE="xl1200_nat_${TAP_IF}"

as_root() {
    if (( EUID == 0 )); then
        "$@"
    else
        sudo "$@"
    fi
}

default_uplink_if() {
    ip route show default 2>/dev/null | awk '/^default/ {for(i=1;i<=NF;i++) if($i=="dev"){print $(i+1); exit}}'
}

case "${ACTION}" in
    up)
        echo "Bringing up TAP '${TAP_IF}' (${CIDR}) for user '${OWNER_USER}'..."
        if ip link show "${TAP_IF}" >/dev/null 2>&1; then
            echo "  TAP interface '${TAP_IF}' already exists; reconfiguring."
        else
            as_root ip tuntap add dev "${TAP_IF}" mode tap user "${OWNER_USER}"
        fi
        as_root ip addr flush dev "${TAP_IF}" || true
        as_root ip addr add "${CIDR}" dev "${TAP_IF}"
        as_root ip link set dev "${TAP_IF}" up

        if (( ENABLE_NAT == 1 )); then
            as_root sysctl -w net.ipv4.ip_forward=1 >/dev/null
            uplink="$(default_uplink_if || true)"
            if command -v nft >/dev/null 2>&1; then
                as_root nft delete table ip "${NFT_TABLE}" 2>/dev/null || true
                as_root nft add table ip "${NFT_TABLE}"
                as_root nft "add chain ip ${NFT_TABLE} postrouting { type nat hook postrouting priority srcnat; policy accept; }"
                as_root nft "add chain ip ${NFT_TABLE} forward { type filter hook forward priority filter; policy accept; }"
                if [[ -n "${uplink}" ]]; then
                    as_root nft add rule ip "${NFT_TABLE}" postrouting oifname "${uplink}" ip saddr "${CIDR}" masquerade
                    as_root nft add rule ip "${NFT_TABLE}" forward iifname "${TAP_IF}" oifname "${uplink}" accept
                    as_root nft add rule ip "${NFT_TABLE}" forward iifname "${uplink}" oifname "${TAP_IF}" ct state related,established accept
                    echo "  NAT masquerade configured via nftables (${TAP_IF} -> ${uplink})."
                else
                    as_root nft add rule ip "${NFT_TABLE}" postrouting ip saddr "${CIDR}" masquerade
                    echo "  NAT masquerade configured via nftables (${TAP_IF} -> all uplinks)."
                fi
            elif command -v iptables >/dev/null 2>&1; then
                if [[ -n "${uplink}" ]]; then
                    as_root iptables -t nat -C POSTROUTING -s "${CIDR}" -o "${uplink}" -j MASQUERADE 2>/dev/null || \
                        as_root iptables -t nat -A POSTROUTING -s "${CIDR}" -o "${uplink}" -j MASQUERADE
                    echo "  NAT masquerade configured via iptables (${TAP_IF} -> ${uplink})."
                else
                    echo "  warning: no default route interface found for iptables NAT rule." >&2
                fi
            else
                echo "  warning: neither nft nor iptables found; TAP created without NAT." >&2
            fi
        fi

        echo "Ready. Launch emulator with: --eth-tap ${TAP_IF}"
        ;;

    down)
        echo "Tearing down TAP '${TAP_IF}'..."
        if command -v nft >/dev/null 2>&1; then
            as_root nft delete table ip "${NFT_TABLE}" 2>/dev/null || true
        fi
        if ip link show "${TAP_IF}" >/dev/null 2>&1; then
            as_root ip link set dev "${TAP_IF}" down || true
            as_root ip tuntap del dev "${TAP_IF}" mode tap
            echo "  Deleted TAP '${TAP_IF}'."
        else
            echo "  TAP '${TAP_IF}' not present."
        fi
        ;;

    status)
        if ip link show "${TAP_IF}" >/dev/null 2>&1; then
            ip -d addr show dev "${TAP_IF}"
        else
            echo "TAP '${TAP_IF}' is not present."
        fi
        echo "ip_forward=$(cat /proc/sys/net/ipv4/ip_forward 2>/dev/null || echo '?')"
        if command -v nft >/dev/null 2>&1; then
            nft list table ip "${NFT_TABLE}" 2>/dev/null || echo "nft table '${NFT_TABLE}' not present."
        fi
        ;;

    *)
        echo "error: unknown action '${ACTION}'" >&2
        usage >&2
        exit 1
        ;;
esac
