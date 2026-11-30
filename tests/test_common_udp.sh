#!/usr/bin/env bash
set -euo pipefail
udp_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
pids=()
workers=()
observers=()
declare -A reaped=()
fail() { echo "FAIL: $*; логи: ${log_dir:-нет}" >&2; exit 1; }
cleanup_udp()
{
    local pid
    for pid in "${pids[@]}"; do
        if [[ ! ${reaped[$pid]+yes} ]]; then
            kill -CONT "$pid" 2>/dev/null || true
            kill -TERM "$pid" 2>/dev/null || true
        fi
    done
    for pid in "${pids[@]}"; do
        if [[ ! ${reaped[$pid]+yes} ]]; then wait "$pid" 2>/dev/null || true; fi
    done
}
trap cleanup_udp EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
begin_udp()
{
    log_dir=$(mktemp -d "$udp_root/build/udp-test.XXXXXX")
    port=$((22000 + BASHPID % 20000))
    pids=(); workers=(); observers=(); reaped=()
    echo "Логи: $log_dir"
}
start_udp()
{
    local file=$1
    shift
    "$@" > "$log_dir/$file.log" 2>&1 &
    pid=$!
    pids+=("$pid")
}
await_log()
{
    local file=$1 pattern=$2
    for ((attempt=0; attempt<400; ++attempt)); do
        if grep -q "$pattern" "$log_dir/$file.log"; then return; fi
        sleep 0.01
    done
    fail "нет события '$pattern' в $file"
}
server_udp()
{
    config=${1:-fifo.txt}
    shift || true
    start_udp server env "UDP_TEST_DROP=${server_drop:-}" "${udp_bin:-$udp_root/build}/library_udp_server" \
        --host 127.0.0.1 --port "$port" -c "$udp_root/tests/configs/$config" "$@"
    server_pid=$pid
    await_log server '^UDP Server готов:'
}
workers_udp()
{
    local count index
    count=$(awk '/^[[:space:]]*reader[[:space:]]*=/{n++} END {print n+0}' "$udp_root/tests/configs/$config")
    start_udp librarian "${udp_bin:-$udp_root/build}/library_udp_librarian_client" --host 127.0.0.1 --port "$port"
    workers+=("$pid")
    for ((index=0; index<count; ++index)); do
        start_udp "reader_$index" env "UDP_TEST_DROP=${client_drop:-}" \
            "UDP_TEST_DUPLICATE=${duplicate:-}" "UDP_TEST_STALE=${stale:-}" \
            "${udp_bin:-$udp_root/build}/library_udp_reader_client" --host 127.0.0.1 --port "$port" --reader "$index"
        workers+=("$pid")
    done
}
observer_udp()
{
    local name=$1
    start_udp "$name" env "UDP_TEST_DROP=${observer_drop:-}" "${udp_bin:-$udp_root/build}/library_udp_observer_client" --host 127.0.0.1 --port "$port"
    observers+=("$pid")
    await_log "$name" 'Observer подключён'
}
wait_udp()
{
    local item=$1 expected=${2:-0} status=0
    wait "$item" || status=$?
    reaped[$item]=1
    [[ $status == "$expected" ]] || fail "PID $item: exit=$status, ожидался $expected"
    ! kill -0 "$item" 2>/dev/null || fail "PID $item остался жить"
}
finish_udp()
{
    local item
    for item in "${workers[@]}"; do wait_udp "$item"; done
    for item in "${observers[@]}"; do
        if [[ ! ${reaped[$item]+yes} ]]; then wait_udp "$item"; fi
    done
    wait_udp "$server_pid"
    grep -q 'Выдано книг:' "$log_dir/server.log" || fail 'нет итоговой статистики'
}
full_udp()
{
    begin_udp
    server_udp "${1:-fifo.txt}" "${@:2}"
    workers_udp
    finish_udp
}
snapshot_udp()
{
    grep -E '^(Приходов читателей:|Выдано книг:|Возвращено книг:|Создано заявок:|Выполнено заявок:|Отправлено уведомлений:)' "$log_dir/server.log" > "$1.stats"
    cat "$log_dir"/reader_*.log | grep '^День .*;' | sort > "$1.events"
    grep -c '^День [0-9]*: завершён$' "$log_dir/server.log" >> "$1.stats"
}
baseline_udp()
{
    baseline=$(mktemp -d "$udp_root/build/udp-baseline.XXXXXX")
    full_udp fifo.txt
    snapshot_udp "$baseline/base"
}
compare_udp()
{
    snapshot_udp "$log_dir/current"
    diff -u "$baseline/base.stats" "$log_dir/current.stats" || fail 'изменена статистика'
    diff -u "$baseline/base.events" "$log_dir/current.events" || fail 'повторены или потеряны события'
}
expect_udp_failure()
{
    local status=0
    timeout 8s "$@" > "$log_dir/invalid.log" 2>&1 || status=$?
    [[ $status -eq 1 ]] || fail "неверный код отказа $status"
}
raw_udp_packet()
{
    local value shift bits octet escaped packet=''
    for value in "$@"; do
        for bits in 24 16 8 0; do
            octet=$(((value >> bits) & 255))
            printf -v escaped '\\%03o' "$octet"
            packet+=$escaped
        done
    done
    printf '%b' "$packet" >&"$raw_fd"
}
