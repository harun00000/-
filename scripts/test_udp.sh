#!/usr/bin/env bash
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cmake -S "$root" -B "$root/build" > /dev/null
cmake --build "$root/build" --target library_udp_server library_udp_librarian_client library_udp_reader_client library_udp_observer_client -j 4 > /dev/null
cases=("$root"/tests/udp_cases/*.sh)
passed=0
for file in "${cases[@]}"; do
    name=${file##*/}
    printf '[%d/%d] %s\n' "$((passed+1))" "${#cases[@]}" "${name%.sh}"
    if timeout --kill-after=3s 90s bash "$file"; then
        passed=$((passed+1))
    else
        echo "FAILED: $name" >&2
        exit 1
    fi
done
printf '%d/%d tests passed\n' "$passed" "${#cases[@]}"
