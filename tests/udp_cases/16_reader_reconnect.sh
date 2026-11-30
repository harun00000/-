#!/usr/bin/env bash
set -euo pipefail
source "$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)/test_common_udp.sh"
source "$udp_root/tests/udp_scenarios.sh"
bonus_reconnect reader

natural_finish_reconnect reader 1
natural_finish_reconnect reader 0
