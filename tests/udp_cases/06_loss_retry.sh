#!/usr/bin/env bash
set -euo pipefail
source "$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)/test_common_udp.sh"
source "$udp_root/tests/udp_scenarios.sh"
loss

registration_confirm_loss
