#include "udp_server.h"
#include "udp_protocol.h"
#include "check.h"
#include <poll.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "main_utils.h"

enum
{
    CACHE_SIZE = 2
};
typedef struct Response
{
    UdpMessage request;
    UdpMessage messages[UDP_BATCH_CAPACITY];
    size_t count;
} Response;

typedef struct Worker
{
    bool active;
    struct sockaddr_in endpoint;
    int64_t last_seen;
    uint32_t last_id;
    Response cache[CACHE_SIZE];
    // результат операции живёт дольше транспортного ответа
    Response operation;
    uint32_t pending_session;
    uint32_t pending_request;
    int pending_challenge;
    int64_t pending_until;
    struct sockaddr_in pending_endpoint;
    uint32_t session_id;
    uint32_t retired[16];
    unsigned retired_count;
    UdpMessage inbox[UDP_BATCH_CAPACITY];
    size_t inbox_count;
    bool applied;
    bool done;
    bool finished_ack;
} Worker;

typedef struct Observer
{
    bool active;
    bool finished_ack;
    struct sockaddr_in endpoint;
    uint32_t session_id;
    int64_t last_seen;
} Observer;

typedef enum Phase
{
    WAITING,
    LIBRARIAN,
    READERS,
    FINISHED
} Phase;
typedef struct UdpServer
{
    int fd;
    Simulation *simulation;
    int total_days;
    Phase phase;
    Worker workers[MAX_READERS + 1];
    Observer observers[UDP_OBSERVER_CAPACITY];
    uint32_t event_id;
    uint32_t challenge_counter;
    int64_t started;
    int64_t finished_at;
    int64_t final_sent;
    bool failed;
    bool shutdown;
} UdpServer;

static UdpMessage final_message(void)
{
    return (UdpMessage){.type = UDP_FINISHED, .role = UDP_SERVER, .message_id = UINT32_MAX, .reader_index = -1};
}

static void observer_send(UdpServer *server, const UdpMessage *event)
{
    SOFT_ASSERT_VOID(server != NULL && event != NULL, "Нет события наблюдателям");
    UdpMessage message = *event;
    message.type = UDP_OBSERVER_EVENT;
    message.message_id = ++server->event_id;
    for (int idx = 0; idx < UDP_OBSERVER_CAPACITY; ++idx)
    {
        Observer *observer = &server->observers[idx];
        message.session_id = observer->session_id;
        if (observer->active && !udp_send(server->fd, &observer->endpoint, &message))
        {
            observer->active = false;
        }
    }
}

static void observe(UdpServer *server, SimulationEvent event, int reader)
{
    UdpMessage message = {
        .role = UDP_SERVER, .reader_index = reader, .day = server->simulation->current_day, .code = event};
    observer_send(server, &message);
}

static void append_event(UdpServer *server, int slot, const UdpMessage *message)
{
    SOFT_ASSERT_VOID(slot >= 0 && slot <= server->simulation->reader_count, "Неверный внутренний slot");
    Worker *worker = &server->workers[slot];
    if (worker->inbox_count >= UDP_BATCH_CAPACITY - 1)
    {
        fprintf(stderr, "Переполнение рабочих событий UDP\n");
        server->failed = true;
        return;
    }
    worker->inbox[worker->inbox_count++] = *message;
}

static void on_event(void *context, SimulationEvent event, int reader_id, int book_id, int day, int value)
{
    UdpServer *server = context;
    SOFT_ASSERT_VOID(server != NULL, "Нет контекста UDP-события");
    int index = -1;
    for (int idx = 0; idx < server->simulation->reader_count; ++idx)
    {
        if (server->simulation->readers[idx].id == reader_id)
        {
            index = idx;
        }
    }
    SOFT_ASSERT_VOID(index >= 0, "Нет читателя предметного события");
    UdpMessage message = {.type = UDP_EVENT,
        .role = UDP_SERVER,
        .reader_index = index,
        .day = day,
        .book_id = book_id,
        .code = event,
        .value = value};
    observer_send(server, &message);
    if (server->phase == LIBRARIAN)
    {
        append_event(server, 0, &message);
        if (event == EVENT_NOTIFICATION || event == EVENT_BOOK_RESERVED || event == EVENT_BOOK_RETURNED)
        {
            append_event(server, index + 1, &message);
        }
    }
    else
    {
        append_event(server, index + 1, &message);
    }
}

static void start_day(UdpServer *server)
{
    SOFT_ASSERT_VOID(server->simulation->current_day < server->total_days, "Исчерпаны дни UDP");
    if (server->simulation->current_day == 0)
    {
        observe(server, EVENT_SIMULATION_START, -1);
    }
    ++server->simulation->current_day;
    server->phase = LIBRARIAN;
    for (int idx = 0; idx <= server->simulation->reader_count; ++idx)
    {
        server->workers[idx].operation.count = 0;
        server->workers[idx].applied = false;
        server->workers[idx].done = false;
    }
    observe(server, EVENT_DAY_START, -1);
    observe(server, EVENT_LIBRARIAN_START, -1);
    printf("День %d: начало серверной фазы возвратов\n", server->simulation->current_day);
}

static void advance(UdpServer *server)
{
    if (server->phase == WAITING)
    {
        for (int idx = 0; idx <= server->simulation->reader_count; ++idx)
        {
            if (!server->workers[idx].active)
            {
                return;
            }
        }
        start_day(server);
    }
    else if (server->phase == LIBRARIAN && server->workers[0].done)
    {
        observe(server, EVENT_LIBRARIAN_DONE, -1);
        server->phase = READERS;
        for (int idx = 0; idx < server->simulation->reader_count; ++idx)
        {
            observe(server, EVENT_READER_START, idx);
        }
    }
    else if (server->phase == READERS)
    {
        for (int idx = 1; idx <= server->simulation->reader_count; ++idx)
        {
            if (!server->workers[idx].done)
            {
                return;
            }
        }
        observe(server, EVENT_DAY_DONE, -1);
        printf("День %d: завершён\n", server->simulation->current_day);
        if (server->simulation->current_day < server->total_days)
        {
            start_day(server);
        }
        else
        {
            server->phase = FINISHED;
            server->simulation->finished = true;
            observe(server, EVENT_SIMULATION_DONE, -1);
            simulation_print_results(server->simulation);
            server->finished_at = udp_now();
        }
    }
}

static void reject(UdpServer *server, const struct sockaddr_in *peer, const UdpMessage *request)
{
    UdpMessage message = {.type = UDP_ERROR,
        .role = UDP_SERVER,
        .message_id = request->message_id,
        .session_id = request->session_id,
        .reader_index = request->reader_index,
        .day = server->simulation->current_day,
        .sequence_count = 1};
    udp_send(server->fd, peer, &message);
    fprintf(stderr, "UDP: отклонён пакет type=%u id=%u day=%d\n", request->type, request->message_id, request->day);
}

static void send_response(UdpServer *server, const Worker *worker, const Response *response)
{
    SOFT_ASSERT_VOID(response->count > 0 && response->count <= UDP_BATCH_CAPACITY, "Неверный размер ответа UDP");
    for (size_t idx = 0; idx < response->count; ++idx)
    {
        UdpMessage message = response->messages[idx];
        message.session_id = worker->session_id;
        if (!udp_send(server->fd, &worker->endpoint, &message))
        {
            server->failed = true;
            return;
        }
    }
}

static bool same_request(const UdpMessage *left, const UdpMessage *right)
{
    UdpMessage first_request = *left, second_request = *right;
    if (left->type == UDP_REGISTER && right->type == UDP_REGISTER)
    {
        first_request.code = 0;
        second_request.code = 0;
    }
    left = &first_request;
    right = &second_request;
    unsigned char first[UDP_MESSAGE_SIZE], second[UDP_MESSAGE_SIZE];
    return udp_encode(left, first) && udp_encode(right, second) && memcmp(first, second, sizeof first) == 0;
}

static bool active_phase(const UdpServer *server, int slot)
{
    return (slot == 0 && server->phase == LIBRARIAN) || (slot > 0 && server->phase == READERS);
}

static bool apply_request(UdpServer *server, Worker *worker, int slot, const UdpMessage *request, Response *response)
{
    int day = server->simulation->current_day;
    UdpStatus status = UDP_OK;
    if (request->type == UDP_REGISTER)
    {
        if (server->phase == FINISHED)
        {
            status = UDP_END;
        }
        if (worker->applied && !worker->done)
        {
            for (size_t idx = 0; idx + 1 < worker->operation.count; ++idx)
            {
                response->messages[response->count++] = worker->operation.messages[idx];
            }
        }
        response->messages[response->count++] = (UdpMessage){.type = UDP_WORKER_SYNC,
            .role = UDP_SERVER,
            .reader_index = slot - 1,
            .day = day,
            .code = worker->applied ? 1 : 0};
        if (slot > 0)
        {
            const Reader *reader = &server->simulation->readers[slot - 1];
            for (int idx = 0; idx < reader->visit_count; ++idx)
            {
                response->messages[response->count++] = (UdpMessage){
                    .type = UDP_SCHEDULE, .role = UDP_SERVER, .reader_index = slot - 1, .day = reader->visit_days[idx]};
            }
        }
    }
    else if (request->type == UDP_NEXT)
    {
        status =
            server->phase == FINISHED ? UDP_END : (active_phase(server, slot) && !worker->done ? UDP_START : UDP_WAIT);
    }
    else if (request->type == UDP_OPERATION || request->type == UDP_PHASE_DONE)
    {
        if (request->day != day || !active_phase(server, slot) || worker->done)
        {
            return false;
        }
        bool visit = slot == 0 || is_reader_visit_on_said_day(&server->simulation->readers[slot - 1], day);
        if (request->type == UDP_OPERATION)
        {
            if (worker->applied || !visit)
            {
                return false;
            }
            worker->applied = true;
            printf("UDP операция: роль=%s индекс=%d день=%d\n", slot == 0 ? "Librarian" : "Reader", slot - 1, day);
            if (slot == 0)
            {
                simulation_process_returns(server->simulation, day);
            }
            else
            {
                simulation_process_reader(server->simulation, slot - 1, day);
            }
            if (!simulation_validate(server->simulation, server->total_days))
            {
                server->failed = true;
                return false;
            }
        }
        else
        {
            if (visit && !worker->applied)
            {
                return false;
            }
            worker->done = true;
            if (slot > 0)
            {
                observe(server, EVENT_READER_DONE, slot - 1);
            }
            advance(server);
        }
    }
    else
    {
        return false;
    }
    // сохраняем полный многочастный ответ до его первой отправки
    for (size_t idx = 0; idx < worker->inbox_count; ++idx)
    {
        if (response->count >= UDP_BATCH_CAPACITY - 1)
        {
            server->failed = true;
            return false;
        }
        response->messages[response->count++] = worker->inbox[idx];
    }
    worker->inbox_count = 0;
    response->messages[response->count++] = (UdpMessage){.type = UDP_REPLY,
        .role = UDP_SERVER,
        .reader_index = slot - 1,
        .day = day,
        .code = status,
        .value = server->total_days};
    return true;
}

// неподтверждённый REGISTER не меняет роль и предметный прогресс
static bool confirm_registration(
    UdpServer *server, Worker *worker, const struct sockaddr_in *peer, const UdpMessage *request)
{
    int64_t now = udp_now();
    if (now < 0)
    {
        server->failed = true;
        return false;
    }
    bool current = worker->pending_session == request->session_id && worker->pending_request == request->message_id &&
                   now < worker->pending_until && udp_same_endpoint(peer, &worker->pending_endpoint);
    if (current && request->code == worker->pending_challenge)
    {
        worker->pending_until = 0;
        return true;
    }
    if (!current)
    {
        if (server->challenge_counter >= INT32_MAX)
        {
            reject(server, peer, request);
            return false;
        }
        worker->pending_session = request->session_id;
        worker->pending_request = request->message_id;
        worker->pending_endpoint = *peer;
        worker->pending_challenge = (int)++server->challenge_counter;
        worker->pending_until = now + UDP_RETRY_MS * UDP_RETRIES + 300;
    }
    UdpMessage challenge = {.type = UDP_CHALLENGE,
        .role = UDP_SERVER,
        .reader_index = request->reader_index,
        .session_id = request->session_id,
        .message_id = request->message_id,
        .code = worker->pending_challenge};
    udp_send(server->fd, peer, &challenge);
    return false;
}

static void worker_packet(UdpServer *server, const struct sockaddr_in *peer, const UdpMessage *request)
{
    if ((request->role == UDP_READER &&
            (request->reader_index < 0 || request->reader_index >= server->simulation->reader_count)) ||
        (request->role == UDP_LIBRARIAN && request->reader_index != -1))
    {
        reject(server, peer, request);
        return;
    }
    int slot = request->role == UDP_LIBRARIAN ? 0 : request->reader_index + 1;
    if (request->message_id == 0 ||
        (request->message_id == UINT32_MAX && !(server->shutdown && request->type == UDP_ACK)) ||
        request->book_id != 0 || (request->type != UDP_REGISTER && request->code != 0) || request->value != 0 ||
        request->sequence_count != 0 || request->sequence_index != 0 || request->day < 0)
    {
        reject(server, peer, request);
        return;
    }
    Worker *worker = &server->workers[slot];
    // новая регистрация меняет адрес, сохраняя предметный прогресс
    bool final_reconnect = server->phase == FINISHED && !server->shutdown && worker->session_id != 0;
    if (request->type == UDP_REGISTER &&
        (!worker->active || (final_reconnect && (worker->session_id != request->session_id ||
                                                    !udp_same_endpoint(peer, &worker->endpoint)))))
    {
        bool retired = request->session_id == worker->session_id;
        for (unsigned idx = 0; idx < 16; ++idx)
        {
            retired = retired || worker->retired[idx] == request->session_id;
        }
        if (server->shutdown || (server->phase == FINISHED && !final_reconnect) || request->session_id == 0 || retired)
        {
            reject(server, peer, request);
            return;
        }
        if (!confirm_registration(server, worker, peer, request))
        {
            return;
        }
        if (worker->session_id != 0)
        {
            worker->retired[worker->retired_count++ % 16] = worker->session_id;
        }
        worker->session_id = request->session_id;
        worker->active = true;
        worker->endpoint = *peer;
        worker->last_id = 0;
        worker->finished_ack = false;
        memset(worker->cache, 0, sizeof worker->cache);
        printf("UDP регистрация: роль=%u индекс=%d\n", request->role, request->reader_index);
    }
    if (!worker->active || request->session_id != worker->session_id || !udp_same_endpoint(peer, &worker->endpoint))
    {
        reject(server, peer, request);
        return;
    }
    worker->last_seen = udp_now();
    if (request->type == UDP_ACK)
    {
        if (server->shutdown && request->message_id == UINT32_MAX)
        {
            worker->finished_ack = true;
            return;
        }
        for (int idx = 0; idx < CACHE_SIZE; ++idx)
        {
            const Response *cached = &worker->cache[idx];
            if (cached->count > 0 && cached->request.message_id == request->message_id &&
                cached->messages[cached->count - 1].code == UDP_END)
            {
                worker->finished_ack = true;
            }
        }
        return;
    }
    if (server->shutdown)
    {
        UdpMessage final = final_message();
        final.code = 1;
        final.session_id = worker->session_id;
        udp_send(server->fd, peer, &final);
        return;
    }
    for (int idx = 0; idx < CACHE_SIZE; ++idx)
    {
        Response *cached = &worker->cache[idx];
        if (cached->count > 0 && cached->request.message_id == request->message_id)
        {
            if (!same_request(&cached->request, request))
            {
                reject(server, peer, request);
                return;
            }
            printf(
                "UDP duplicate: роль=%u индекс=%d id=%u\n", request->role, request->reader_index, request->message_id);
            send_response(server, worker, cached);
            return;
        }
    }
    if (request->message_id <= worker->last_id || request->message_id == UINT32_MAX || request->book_id != 0 ||
        (request->type != UDP_REGISTER && request->code != 0) || request->value != 0 || request->sequence_count != 0 ||
        request->sequence_index != 0 || request->day < 0)
    {
        reject(server, peer, request);
        return;
    }
    // неверный запрос не должен вытеснить корректный ответ из кэша
    Response candidate = {.request = *request};
    Response *response = &candidate;
    if (!apply_request(server, worker, slot, request, response))
    {
        response->count = 0;
        reject(server, peer, request);
        return;
    }
    worker->last_id = request->message_id;
    for (size_t idx = 0; idx < response->count; ++idx)
    {
        response->messages[idx].message_id = request->message_id;
        response->messages[idx].sequence_index = (uint32_t)idx;
        response->messages[idx].sequence_count = (uint32_t)response->count;
    }
    worker->cache[request->message_id % CACHE_SIZE] = *response;
    if (request->type == UDP_OPERATION)
    {
        worker->operation = *response;
    }
    send_response(server, worker, response);
    advance(server);
}

static void observer_packet(UdpServer *server, const struct sockaddr_in *peer, const UdpMessage *request)
{
    if ((request->type != UDP_REGISTER && request->type != UDP_KEEPALIVE && request->type != UDP_BYE &&
            request->type != UDP_ACK) ||
        request->session_id == 0 || request->message_id == 0 || request->book_id != 0 || request->day != 0 ||
        request->code != 0 || request->value != 0 || request->sequence_count != 0 || request->sequence_index != 0)
    {
        reject(server, peer, request);
        return;
    }
    int slot = -1;
    for (int idx = 0; idx < UDP_OBSERVER_CAPACITY; ++idx)
    {
        if (server->observers[idx].active && udp_same_endpoint(peer, &server->observers[idx].endpoint))
        {
            slot = idx;
            break;
        }
    }
    if (slot < 0 && request->type == UDP_REGISTER && server->phase != FINISHED)
    {
        for (int idx = 0; idx < UDP_OBSERVER_CAPACITY; ++idx)
        {
            if (!server->observers[idx].active)
            {
                slot = idx;
                server->observers[idx] =
                    (Observer){.active = true, .endpoint = *peer, .session_id = request->session_id};
                printf("Observer зарегистрирован; slot=%d\n", slot);
                break;
            }
        }
    }
    if (slot < 0)
    {
        reject(server, peer, request);
        return;
    }
    if (request->session_id == 0 || request->session_id != server->observers[slot].session_id)
    {
        reject(server, peer, request);
        return;
    }
    Observer *observer = &server->observers[slot];
    observer->last_seen = udp_now();
    if (request->type == UDP_REGISTER)
    {
        UdpMessage message = {.type = UDP_REPLY,
            .role = UDP_SERVER,
            .session_id = request->session_id,
            .message_id = request->message_id,
            .reader_index = -1,
            .day = server->simulation->current_day,
            .code = UDP_OK,
            .sequence_count = 1};
        udp_send(server->fd, peer, &message);
    }
    else if (request->type == UDP_BYE)
    {
        observer->active = false;
        printf("Observer BYE; slot=%d\n", slot);
    }
    else if (request->type == UDP_ACK)
    {
        if (request->message_id == UINT32_MAX)
        {
            observer->finished_ack = true;
        }
    }
    else if (request->type == UDP_KEEPALIVE)
    {
        UdpMessage hello = {.type = UDP_KEEPALIVE,
            .role = UDP_SERVER,
            .session_id = request->session_id,
            .message_id = request->message_id,
            .reader_index = -1};
        udp_send(server->fd, peer, &hello);
    }
    else
    {
        reject(server, peer, request);
    }
}

static bool tick(UdpServer *server)
{
    int64_t now = udp_now();
    if (now < 0)
    {
        return false;
    }
    for (int idx = 0; idx < UDP_OBSERVER_CAPACITY; ++idx)
    {
        Observer *observer = &server->observers[idx];
        if (observer->active && now - observer->last_seen > UDP_OBSERVER_TTL_MS)
        {
            observer->active = false;
            printf("Observer timeout; slot=%d\n", idx);
        }
    }
    if (server->phase == FINISHED)
    {
        if (now - server->final_sent >= UDP_RETRY_MS)
        {
            for (int idx = 0; idx <= server->simulation->reader_count; ++idx)
            {
                Worker *worker = &server->workers[idx];
                for (int entry = 0; !worker->finished_ack && entry < CACHE_SIZE; ++entry)
                {
                    Response *cached = &worker->cache[entry];
                    if (cached->count > 0 && cached->messages[cached->count - 1].code == UDP_END)
                    {
                        send_response(server, worker, cached);
                    }
                }
            }
            UdpMessage message = final_message();
            message.day = server->simulation->current_day;
            message.code = server->shutdown ? 1 : 0;
            if (server->shutdown)
            {
                for (int idx = 0; idx <= server->simulation->reader_count; ++idx)
                {
                    Worker *worker = &server->workers[idx];
                    if (worker->active && !worker->finished_ack)
                    {
                        message.session_id = worker->session_id;
                        udp_send(server->fd, &worker->endpoint, &message);
                    }
                }
            }
            for (int idx = 0; idx < UDP_OBSERVER_CAPACITY; ++idx)
            {
                Observer *observer = &server->observers[idx];
                if (observer->active && !observer->finished_ack)
                {
                    message.session_id = observer->session_id;
                    udp_send(server->fd, &observer->endpoint, &message);
                }
            }
            server->final_sent = now;
        }
        return true;
    }
    for (int idx = 0; idx <= server->simulation->reader_count; ++idx)
    {
        Worker *worker = &server->workers[idx];
        if (worker->active && now - worker->last_seen > UDP_WORKER_TTL_MS)
        {
            worker->active = false;
            printf("UDP timeout обязательного участника %d; ожидание reconnect\n", idx - 1);
        }
    }
    return true;
}

static bool all_final_acknowledged(const UdpServer *server)
{
    for (int idx = 0; idx <= server->simulation->reader_count; ++idx)
    {
        if (!server->workers[idx].finished_ack)
        {
            return false;
        }
    }
    for (int idx = 0; idx < UDP_OBSERVER_CAPACITY; ++idx)
    {
        if (server->observers[idx].active && !server->observers[idx].finished_ack)
        {
            return false;
        }
    }
    return true;
}

bool udp_server_run(Simulation *simulation, const UdpOptions *options)
{
    SOFT_ASSERT(simulation != NULL && options != NULL, "Нет данных UDP-сервера", false);
    UdpServer *server = calloc(1, sizeof *server);
    if (server == NULL)
    {
        perror("calloc UDP server");
        return false;
    }
    server->fd = udp_open(options->host, options->port);
    server->simulation = simulation;
    server->total_days = options->total_days;
    server->started = udp_now();
    if (!setup_signal_handlers())
    {
        udp_close(&server->fd);
        free(server);
        return false;
    }
    bool success = server->fd >= 0 && server->started >= 0;
    simulation->event_handler = on_event;
    simulation->event_context = server;
    if (success)
    {
        printf(
            "UDP Server готов: %s:%u; Readers=%d\n", options->host, (unsigned)options->port, simulation->reader_count);
    }
    while (success && !server->failed)
    {
        if (stop_requested && !server->shutdown)
        {
            // завершаем обмен обычным циклом, а не обработчиком сигнала
            puts("UDP shutdown");
            server->shutdown = true;
            server->phase = FINISHED;
            server->finished_at = udp_now();
            for (int idx = 0; idx <= simulation->reader_count; ++idx)
            {
                server->workers[idx].finished_ack = false;
            }
            for (int idx = 0; idx < UDP_OBSERVER_CAPACITY; ++idx)
            {
                server->observers[idx].finished_ack = false;
            }
        }
        if (!tick(server))
        {
            success = false;
            break;
        }
        if (server->phase == FINISHED &&
            udp_now() - server->finished_at >
                (server->shutdown ? UDP_RETRY_MS * UDP_RETRIES + 300 : (all_final_acknowledged(server) ? 900 : 6000)))
        {
            break;
        }
        struct pollfd descriptor = {.fd = server->fd, .events = POLLIN};
        int ready = poll(&descriptor, 1, 25);
        if (ready < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
        }
        if (ready < 0)
        {
            perror("poll UDP server");
            success = false;
            break;
        }
        if (ready > 0)
        {
            // ограничиваем обработку пакетов за проход, чтобы таймеры не голодали
            for (int idx = 0; idx < 64; ++idx)
            {
                struct sockaddr_in peer;
                UdpMessage request;
                int received = udp_receive(server->fd, &peer, &request);
                if (received <= 0)
                {
                    success = received == 0;
                    break;
                }
                if (request.role == UDP_OBSERVER && request.reader_index == -1)
                {
                    observer_packet(server, &peer, &request);
                }
                else if (request.role == UDP_LIBRARIAN || request.role == UDP_READER)
                {
                    worker_packet(server, &peer, &request);
                }
                else
                {
                    reject(server, &peer, &request);
                }
            }
        }
    }
    success = success && !server->failed;
    simulation->event_handler = NULL;
    simulation->event_context = NULL;
    udp_close(&server->fd);
    free(server);
    return success;
}
