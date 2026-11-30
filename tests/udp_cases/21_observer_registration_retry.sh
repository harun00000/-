#!/usr/bin/env bash
set -euo pipefail
source "$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)/test_common_udp.sh"
begin_udp
server_drop=register server_udp fifo.txt
observer_udp observer
# потерянное подтверждение повторяется без выделения второго слота
[[ $(grep -c 'Observer зарегистрирован;' "$log_dir/server.log") -eq 1 ]]
grep -q 'UDP test: drop register' "$log_dir/server.log"
grep -q 'UDP retry id=1' "$log_dir/observer.log"
workers_udp
finish_udp
grep -q 'моделирование начато' "$log_dir/observer.log"
grep -q 'Observer: моделирование завершено' "$log_dir/observer.log"
