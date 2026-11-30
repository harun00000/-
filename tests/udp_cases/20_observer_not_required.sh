#!/usr/bin/env bash
set -euo pipefail
source "$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)/test_common_udp.sh"
# обязательный состав запускается без наблюдателя и завершает все дни
full_udp fifo.txt
[[ $(grep -c '^День [0-9]*: завершён$' "$log_dir/server.log") -eq 9 ]]
! grep -q 'Observer зарегистрирован' "$log_dir/server.log"
for file in "$log_dir/librarian.log" "$log_dir"/reader_*.log; do
    grep -q 'Моделирование завершено' "$file"
done
