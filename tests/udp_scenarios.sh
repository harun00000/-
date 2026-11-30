#!/usr/bin/env bash
normal()
{
    full_udp normal_config.txt
    grep -q 'Моделирование завершено' "$log_dir/librarian.log"
    grep -q 'приход читателя' "$log_dir/reader_0.log"
}
boundary()
{
    full_udp one_reader_one_book.txt
    grep -q 'Выдано книг: 1' "$log_dir/server.log"
    grep -q '^День 1: завершён$' "$log_dir/server.log"
}
rules()
{
    local strategy index
    for strategy in fifo lifo; do
        full_udp "$strategy.txt"
        index=1
        [[ $strategy == fifo ]] || index=2
        first=$(grep '; книга зарезервирована, заявка закрыта;' "$log_dir/librarian.log" | head -1)
        [[ $first == "День 4; Reader $index;"* ]] || fail 'неверный выбор заявки'
        grep -q 'получение по собственному резерву' "$log_dir/reader_$index.log"
    done
    full_udp always_wait.txt
    grep -q 'выдача отложена по always_wait' "$log_dir/reader_1.log"
    ! grep -q '; получение книги;' "$log_dir/reader_1.log"
    full_udp on_unavailable.txt
    grep -q '; получение книги; книга 2;' "$log_dir/reader_1.log"
}
cli()
{
    begin_udp
    for role in server reader_client librarian_client observer_client; do
        "${udp_bin:-$udp_root/build}/library_udp_$role" --help > "$log_dir/help.log"
        grep -q "library_udp_$role" "$log_dir/help.log"
    done
    expect_udp_failure "${udp_bin:-$udp_root/build}/library_udp_server" --host wrong --port 5050
    expect_udp_failure "${udp_bin:-$udp_root/build}/library_udp_server" --host 127.0.0.1 --port 65536
    expect_udp_failure "${udp_bin:-$udp_root/build}/library_udp_server" --host 127.0.0.1 --port 0
    expect_udp_failure "${udp_bin:-$udp_root/build}/library_udp_reader_client" --host 0.0.0.0 --port 5050 --reader 0
    expect_udp_failure "${udp_bin:-$udp_root/build}/library_udp_reader_client" --host 127.0.0.1 --port 5050 --reader -1
    expect_udp_failure "${udp_bin:-$udp_root/build}/library_udp_observer_client" --host 127.0.0.1 --port 5050 -d 2
    server_udp one_reader_one_book.txt -d 3 -r 2
    exec {raw_fd}<> "/dev/udp/127.0.0.1/$port"
    printf broken >&"$raw_fd"
    raw_udp_packet 3 2 4 0 1 0 0 0 0 0 0
    raw_udp_packet 1 2 1 2147483647 0 0 0 0 0 0 0
    exec {raw_fd}>&-
    expect_udp_failure "${udp_bin:-$udp_root/build}/library_udp_reader_client" --host 127.0.0.1 --port "$port" --reader 2147483647
    workers_udp
    finish_udp
    grep -q '^День 3: завершён$' "$log_dir/server.log"
    grep -q 'день возврата 3' "$log_dir/reader_0.log"
}
duplicate_case()
{
    baseline_udp
    duplicate=1 full_udp fifo.txt
    compare_udp
    grep -q 'UDP duplicate:' "$log_dir/server.log"
    [[ $(grep -c 'роль=Reader индекс=0 день=1$' "$log_dir/server.log") -eq 1 ]]
}
loss()
{
    baseline_udp
    local mode
    for mode in response register schedule challenge; do
        server_drop=$mode full_udp fifo.txt
        compare_udp
        grep -q "UDP test: drop $mode" "$log_dir/server.log"
        grep -q 'UDP retry id=' "$log_dir"/reader_*.log "$log_dir/librarian.log"
        [[ $(grep -c 'UDP регистрация: роль=2 индекс=0' "$log_dir/server.log") -eq 1 ]]
    done
}
registration_confirm_loss()
{
    client_drop=confirm full_udp fifo.txt
    compare_udp
    grep -q "UDP test: drop confirm" "$log_dir/reader_0.log"
}

ack_loss()
{
    baseline_udp
    client_drop=ack duplicate=1 full_udp fifo.txt
    compare_udp
    grep -q 'UDP test: drop ack' "$log_dir/reader_0.log"
}
stale_packets()
{
    baseline_udp
    stale=1 full_udp fifo.txt
    compare_udp
    grep -q 'отклонён пакет type=3' "$log_dir/server.log"
}
exhaustion()
{
    begin_udp
    expect_udp_failure "${udp_bin:-$udp_root/build}/library_udp_reader_client" --host 127.0.0.1 --port "$port" --reader 0
    grep -q 'retry исчерпаны' "$log_dir/invalid.log"
    server_udp fifo.txt
    workers_udp
    await_log reader_0 "Регистрация подтверждена"
    kill -STOP "${workers[1]}"
    await_log server 'ожидание reconnect'
    kill -KILL "${workers[1]}"
    wait_udp "${workers[1]}" 137
    start_udp restored "${udp_bin:-$udp_root/build}/library_udp_reader_client" --host 127.0.0.1 --port "$port" --reader 0
    workers[1]=$pid
    finish_udp
}
observer_events()
{
    begin_udp
    server_udp fifo.txt
    observer_udp observer
    workers_udp
    finish_udp
    for event in 'день начат' 'Librarian начал фазу' 'Reader начал фазу' 'приход читателя' 'запрос книги' \
        'получение книги' 'книга недоступна' 'создана заявка' 'возврат книги' 'уведомление' 'книга зарезервирована' \
        'день завершён' 'моделирование завершено'; do
        grep -q "$event" "$log_dir/observer.log" || fail "нет события $event"
    done
}
multiple()
{
    baseline_udp
    begin_udp
    server_udp fifo.txt
    observer_udp a
    observer_udp b
    observer_udp c
    workers_udp
    finish_udp
    compare_udp
    for name in a b c; do grep '^День ' "$log_dir/$name.log" > "$log_dir/$name.events"; done
    diff -u "$log_dir/a.events" "$log_dir/b.events"
    diff -u "$log_dir/a.events" "$log_dir/c.events"
}
dynamic()
{
    begin_udp
    server_udp fifo.txt -d 180
    observer_udp a
    first=$pid
    observer_udp b
    workers_udp
    await_log server '^День 2: завершён$'
    kill -TERM "$first"
    wait_udp "$first"
    await_log server 'Observer BYE'
    observer_udp c
    finish_udp
    grep -Eq 'текущий день [1-9][0-9]*;' "$log_dir/c.log"
    grep -q 'моделирование завершено' "$log_dir/b.log"
    grep -q 'моделирование завершено' "$log_dir/c.log"
}
capacity()
{
    begin_udp
    server_udp fifo.txt
    for ((index=0; index<8; ++index)); do observer_udp "o$index"; done
    expect_udp_failure "${udp_bin:-$udp_root/build}/library_udp_observer_client" --host 127.0.0.1 --port "$port"
    kill -TERM "${observers[3]}"
    wait_udp "${observers[3]}"
    await_log server 'Observer BYE; slot=3'
    observer_udp replacement
    kill -KILL "${observers[4]}"
    wait_udp "${observers[4]}" 137
    await_log server 'Observer timeout; slot=4'
    observer_udp after_timeout
    [[ $(grep -c 'Observer зарегистрирован; slot=3' "$log_dir/server.log") -eq 2 ]]
    [[ $(grep -c 'Observer зарегистрирован; slot=4' "$log_dir/server.log") -eq 2 ]]
    workers_udp
    finish_udp
}
finish_loss()
{
    baseline_udp
    server_drop=finished full_udp fifo.txt
    compare_udp
    grep -q 'UDP test: drop finished' "$log_dir/server.log"
    client_drop=final_ack full_udp fifo.txt
    compare_udp
    grep -q 'UDP test: drop final_ack' "$log_dir/reader_0.log"
    begin_udp
    server_drop=observer_finished server_udp fifo.txt
    observer_drop=final_ack observer_udp observer
    workers_udp
    finish_udp
    grep -q 'UDP test: drop observer_finished' "$log_dir/server.log"
    grep -q 'Observer: моделирование завершено' "$log_dir/observer.log"
}
server_disappears()
{
    begin_udp
    server_udp fifo.txt -d 300
    observer_udp observer
    workers_udp
    await_log server '^День 2: завершён$'
    kill -KILL "$server_pid"
    wait_udp "$server_pid" 137
    for item in "${workers[@]}" "${observers[@]}"; do wait_udp "$item" 1; done
    grep -q 'Server не отвечает' "$log_dir/observer.log"
}

bonus_reconnect()
{
    local role=$1 point day target index
    baseline_udp
    for point in before sent result done; do
        begin_udp
        server_udp fifo.txt
        observer_udp observer
        start_udp librarian env UDP_TEST_STOP="$( [[ $role == librarian ]] && echo "$point" || true )" UDP_TEST_DAY=4 "${udp_bin:-$udp_root/build}/library_udp_librarian_client" --host 127.0.0.1 --port "$port"
        workers+=("$pid")
        for index in 0 1 2; do
            start_udp "reader_$index" env UDP_TEST_STOP="$( [[ $role == reader && $index == 0 ]] && echo "$point" || true )" "${udp_bin:-$udp_root/build}/library_udp_reader_client" --host 127.0.0.1 --port "$port" --reader "$index"
            workers+=("$pid")
        done
        target=0; day=4
        [[ $role != reader ]] || { target=1; day=1; }
        name=librarian; [[ $role != reader ]] || name=reader_0
        await_log "$name" "checkpoint $point day=$day"
        if [[ $point == sent ]]; then await_log server "индекс=$((target-1)) день=$day"; fi
        expect_udp_failure "${udp_bin:-$udp_root/build}/library_udp_${role}_client" --host 127.0.0.1 --port "$port" $( [[ $role == reader ]] && echo '--reader 0' || true )
        kill -KILL "${workers[$target]}"
        wait_udp "${workers[$target]}" 137
        await_log server 'ожидание reconnect'
        start_udp restored env "UDP_TEST_OLD_SESSION=$(sed -n 's/^UDP session=//p' "$log_dir/$name.log" | head -1)" "${udp_bin:-$udp_root/build}/library_udp_${role}_client" --host 127.0.0.1 --port "$port" $( [[ $role == reader ]] && echo '--reader 0' || true )
        workers[$target]=$pid
        finish_udp
        # old result may have been partly consumed; authoritative events are compared at Observer
        grep -E '^(Приходов читателей:|Выдано книг:|Возвращено книг:|Создано заявок:|Выполнено заявок:|Отправлено уведомлений:)' "$log_dir/server.log" > "$log_dir/reconnected.stats"
        head -6 "$baseline/base.stats" > "$log_dir/baseline.stats"
        diff -u "$log_dir/baseline.stats" "$log_dir/reconnected.stats"
        grep -E "^День [0-9]+;" "$log_dir/observer.log" | sort > "$log_dir/observer.events"
        diff -u "$baseline/base.events" "$log_dir/observer.events"
    done
}
bonus_sequence()
{
    begin_udp
    server_udp fifo.txt -d 100
    observer_udp observer
    workers_udp
    await_log reader_0 'Регистрация подтверждена'
    for index in 1 2; do kill -KILL "${workers[$index]}"; wait_udp "${workers[$index]}" 137; done
    await_log server 'ожидание reconnect'
    for index in 1 2; do
        start_udp "restored_$index" "${udp_bin:-$udp_root/build}/library_udp_reader_client" --host 127.0.0.1 --port "$port" --reader "$((index-1))"
        workers[$index]=$pid
    done
    finish_udp
}

# общий deadline проверяется также при отсутствующей и остановленной роли
bonus_shutdown()
{
    local signal scenario stopped item
    for signal in INT TERM; do
        for scenario in model waiting stopped registration; do
            begin_udp
            server_drop=schedule server_udp fifo.txt -d 1000
            observer_drop=final_ack observer_udp a
            observer_udp b
            client_drop=final_ack workers_udp
            if [[ $scenario == registration ]]; then
                await_log server 'UDP test: drop schedule'
                await_log server 'UDP регистрация: роль=2 индекс=2'
            else
                await_log server '^День 2: завершён$'
            fi
            stopped=''
            if [[ $scenario == waiting ]]; then
                kill -KILL "${workers[1]}"
                wait_udp "${workers[1]}" 137
                unset 'workers[1]'
                await_log server 'ожидание reconnect'
            elif [[ $scenario == stopped ]]; then
                stopped=${workers[1]}
                kill -STOP "$stopped"
                unset 'workers[1]'
            fi
            kill -"$signal" "$server_pid"
            await_log server 'UDP shutdown'
            expect_udp_failure "${udp_bin:-$udp_root/build}/library_udp_observer_client" --host 127.0.0.1 --port "$port"
            for item in "${workers[@]}" "${observers[@]}"; do wait_udp "$item"; done
            wait_udp "$server_pid"
            if [[ -n $stopped ]]; then
                kill -KILL "$stopped"
                wait_udp "$stopped" 137
            fi
        done
    done
}

natural_finish_reconnect()
{
    local role=$1 return_client=$2 target index
    begin_udp
    server_udp one_reader_one_book.txt
    observer_udp observer
    start_udp librarian env UDP_TEST_STOP="$( [[ $role == librarian ]] && echo done || echo before )" \
        "${udp_bin:-$udp_root/build}/library_udp_librarian_client" --host 127.0.0.1 --port "$port"
    workers+=("$pid")
    start_udp reader_0 env UDP_TEST_STOP="$( [[ $role == librarian ]] && echo before || echo done )" "${udp_bin:-$udp_root/build}/library_udp_reader_client" \
        --host 127.0.0.1 --port "$port" --reader 0
    workers+=("$pid")
    if [[ $role == librarian ]]; then
        await_log librarian 'checkpoint done day=1'
        target=0
    else
        # разрешаем библиотекарю закончить свою фазу
        await_log librarian 'checkpoint before day=1'
        kill -CONT "${workers[0]}"
        await_log reader_0 'checkpoint done day=1'
        target=1
    fi
    kill -KILL "${workers[$target]}"
    wait_udp "${workers[$target]}" 137
    unset 'workers[target]'
    # в случае Librarian оставшийся Reader останавливается после DONE
    if [[ $role == librarian ]]; then
        await_log reader_0 'checkpoint before day=1'
        kill -CONT "${workers[1]}"
    fi
    await_log server '^День 1: завершён$'
    if ((return_client)); then
        start_udp final_reconnect "${udp_bin:-$udp_root/build}/library_udp_${role}_client" \
            --host 127.0.0.1 --port "$port" $( [[ $role == reader ]] && echo '--reader 0' || true )
        workers+=("$pid")
    fi
    finish_udp
    [[ $(grep -c 'UDP операция: роль=Librarian' "$log_dir/server.log") -eq 1 ]]
    [[ $(grep -c 'UDP операция: роль=Reader' "$log_dir/server.log") -eq 1 ]]
    if ((return_client)); then grep -q 'Моделирование завершено' "$log_dir/final_reconnect.log"; fi
}
