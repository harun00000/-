#!/usr/bin/env bash
set -euo pipefail
source "$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)/test_common_udp.sh"
source "$udp_root/tests/udp_scenarios.sh"
bonus_reconnect librarian

natural_finish_reconnect librarian 1
natural_finish_reconnect librarian 0
