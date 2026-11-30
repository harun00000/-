#!/usr/bin/env bash
set -euo pipefail
source "$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)/test_common_udp.sh"
baseline_udp
begin_udp
server_udp fifo.txt
observer_udp observer
# зарегистрированный наблюдатель не может послать рабочую операцию
exec {raw_fd}<> "/dev/udp/127.0.0.1/$port"
# нулевая сессия не занимает свободный слот
for ((attempt=0; attempt<12; ++attempt)); do
    raw_udp_packet 1 3 50 -1 0 0 0 0 0 0 0
done
await_log server "отклонён пакет type=1 id=50"
raw_udp_packet 1 3 1 -1 0 0 0 0 0 0 1234
await_log server 'Observer зарегистрирован; slot=1'
raw_udp_packet 3 3 2 -1 1 0 0 0 0 0 1234
raw_udp_packet 4 3 3 -1 0 0 0 0 0 0 1234
await_log server 'отклонён пакет type=3 id=2'
await_log server 'отклонён пакет type=4 id=3'
raw_udp_packet 7 3 4 -1 0 0 0 0 0 0 1234
exec {raw_fd}>&-
await_log server 'Observer BYE; slot=1'
workers_udp
finish_udp
compare_udp
grep -q 'Observer: моделирование завершено' "$log_dir/observer.log"

# проверяем запоздавший SYNC и вытесненную сессию без новых тестовых файлов
cat > "$log_dir/validation.c" <<'C'
#include "src/udp_client.c"
#include "src/udp_server.c"
#include <assert.h>
int main(void)
{
    UdpClient *client = calloc(1, sizeof *client);
    assert(client != NULL);
    client->role = UDP_READER;
    client->reader_index = 0;
    client->session_id = 77;
    client->synced_day = 8;
    client->synced_applied = true;
    size_t parts = 0;
    UdpMessage sync = {.type = UDP_WORKER_SYNC, .role = UDP_SERVER, .session_id = 77,
        .message_id = 9, .reader_index = 0, .day = 2, .sequence_count = 2};
    assert(receive_part(client, &sync, 10, &parts));
    assert(client->synced_day == 8 && client->synced_applied && parts == 0);
    sync.message_id = 10;
    sync.session_id = 76;
    assert(receive_part(client, &sync, 10, &parts));
    assert(client->synced_day == 8 && parts == 0);
    sync.session_id = 77;
    sync.code = 2;
    assert(!receive_part(client, &sync, 10, &parts));
    assert(client->synced_day == 8 && client->synced_applied && parts == 0);
    sync.code = 0;
    assert(receive_part(client, &sync, 10, &parts));
    assert(client->synced_day == 2 && !client->synced_applied && parts == 1);
    sync.code = 1;
    assert(receive_part(client, &sync, 10, &parts));
    assert(!client->synced_applied && parts == 1);
    free(client);

    UdpServer *server = calloc(1, sizeof *server);
    Simulation simulation = {.reader_count = 1, .current_day = 1};
    assert(server != NULL);
    server->simulation = &simulation;
    server->fd = udp_open(NULL, 0);
    assert(server->fd >= 0);
    struct sockaddr_in peer;
    assert(udp_address("127.0.0.1", 59999, &peer));
    server->observers[0] = (Observer){.active = true, .endpoint = peer, .session_id = 55, .last_seen = 100};
    UdpMessage bad = {.type = UDP_REGISTER, .role = UDP_OBSERVER, .reader_index = -1, .message_id = 1};
    observer_packet(server, &peer, &bad);
    assert(server->observers[0].session_id == 55 && server->observers[0].last_seen == 100);

    Worker *worker = &server->workers[1];
    worker->active = true;
    worker->endpoint = peer;
    worker->session_id = 1000;
    worker->last_seen = 123;
    for (unsigned index = 0; index < 16; ++index) { worker->retired[index] = 100 + index; }
    Worker *before = malloc(sizeof *before);
    assert(before != NULL);
    memcpy(before, worker, sizeof *before);
    // сессия 4 уже вытеснена из retired, endpoint совпадает с текущим
    const unsigned types[] = {UDP_REGISTER, UDP_OPERATION, UDP_PHASE_DONE, UDP_KEEPALIVE, UDP_BYE, UDP_ACK};
    for (size_t index = 0; index < sizeof types / sizeof types[0]; ++index)
    {
        bad = (UdpMessage){.type = types[index], .role = UDP_READER, .reader_index = 0,
            .message_id = 2, .day = 1, .session_id = 4};
        worker_packet(server, &peer, &bad);
        assert(memcmp(before, worker, sizeof *before) == 0);
    }
    // более 16 регистраций: забытый REGISTER требует новый challenge
    worker->active = false;
    int first_challenge = 0;
    for (unsigned generation = 0; generation < 20; ++generation)
    {
        UdpMessage registration = {.type = UDP_REGISTER, .role = UDP_READER, .reader_index = 0,
            .message_id = 1, .session_id = 2000 + generation};
        worker_packet(server, &peer, &registration);
        assert(!worker->active);
        registration.code = worker->pending_challenge;
        if (generation == 0) { first_challenge = registration.code; }
        worker_packet(server, &peer, &registration);
        assert(worker->active && worker->session_id == registration.session_id);
        worker->active = false;
    }
    for (unsigned index = 0; index < 16; ++index) { assert(worker->retired[index] != 2000); }
    UdpMessage stale = {.type = UDP_REGISTER, .role = UDP_READER, .reader_index = 0,
        .message_id = 1, .session_id = 2000};
    int64_t seen = worker->last_seen;
    worker_packet(server, &peer, &stale);
    assert(!worker->active && worker->last_seen == seen);
    stale.code = first_challenge;
    worker_packet(server, &peer, &stale);
    assert(!worker->active && worker->last_seen == seen);
    UdpMessage fresh = stale; fresh.session_id = 3000; fresh.code = 0;
    worker_packet(server, &peer, &fresh);
    assert(!worker->active);
    fresh.code = worker->pending_challenge;
    struct sockaddr_in other_peer = peer;
    other_peer.sin_port = htons(59998);
    worker_packet(server, &other_peer, &fresh);
    assert(!worker->active && worker->last_seen == seen);
    // подтверждение другого endpoint также нельзя использовать повторно
    fresh.code = 0;
    worker_packet(server, &peer, &fresh);
    assert(!worker->active);
    fresh.code = worker->pending_challenge;
    worker_packet(server, &peer, &fresh);
    assert(worker->active && worker->session_id == 3000);
    udp_close(&server->fd);
    free(before);
    free(server);
    puts("SYNC and retired-session validation passed");
    return 0;
}
C
validation_flags=()
if [[ -n ${udp_bin:-} ]]; then validation_flags=(-fsanitize=address,undefined -fno-omit-frame-pointer); fi
cc "${validation_flags[@]}" -std=c11 -Wall -Wextra -Wpedantic -Werror -DLIBRARY_TCP -I "$udp_root" -I "$udp_root/include" \
    "$log_dir/validation.c" "${udp_bin:-$udp_root/build}/liblibrary_udp_network.a" "${udp_bin:-$udp_root/build}/liblibrary_udp_model.a" \
    -o "$log_dir/validation"
timeout 5s "$log_dir/validation" > "$log_dir/validation.log" 2>&1
grep -q 'SYNC and retired-session validation passed' "$log_dir/validation.log"
