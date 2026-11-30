#define _POSIX_C_SOURCE 200809L
#include "udp_client.h"
#include "udp_protocol.h"
#include "reader.h"
#include "check.h"
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

typedef struct UdpClient
{
    int fd;
    struct sockaddr_in server;
    UdpRole role;
    int reader_index;
    uint32_t next_id;
    uint32_t session_id;
    bool shutdown;
    bool synced_applied;
    int synced_day;
    int final_day;
    Reader reader;
    UdpMessage response[UDP_BATCH_CAPACITY];
    bool received[UDP_BATCH_CAPACITY];
    size_t count;
} UdpClient;

static volatile sig_atomic_t observer_stop = 0;

static void stop_observer(int signal_number)
{
    (void)signal_number;
    observer_stop = 1;
}

static UdpMessage make_request(UdpClient *client, UdpType type, int day)
{
    SOFT_ASSERT(client->next_id < UINT32_MAX - 1, "Исчерпаны номера UDP", ((UdpMessage){0}));
    return (UdpMessage){.type = type,
        .role = client->role,
        .message_id = ++client->next_id,
        .session_id = client->session_id,
        .reader_index = client->reader_index,
        .day = day};
}

static bool acknowledge(UdpClient *client, uint32_t id)
{
    UdpMessage ack = {.type = UDP_ACK,
        .role = client->role,
        .message_id = id,
        .reader_index = client->reader_index,
        .session_id = client->session_id,
        .day = client->final_day};
    return udp_send(client->fd, &client->server, &ack);
}

static bool receive_part(UdpClient *client, const UdpMessage *message, uint32_t id, size_t *parts)
{
    if (message->type == UDP_OBSERVER_EVENT && client->role == UDP_OBSERVER)
    {
        udp_print_event(message);
        return true;
    }
    if (message->session_id != client->session_id || message->role != UDP_SERVER || message->message_id != id)
    {
        return true;
    }
    if (message->type == UDP_ERROR)
    {
        fprintf(stderr, "UDP Server отклонил запрос id=%u\n", id);
        return false;
    }
    if (message->type != UDP_REPLY && message->type != UDP_EVENT && message->type != UDP_SCHEDULE &&
        message->type != UDP_WORKER_SYNC)
    {
        return true;
    }
    if (message->day < 0 || message->sequence_count == 0 || message->sequence_index >= message->sequence_count ||
        (client->count != 0 && client->count != message->sequence_count) ||
        (message->type == UDP_WORKER_SYNC &&
            (client->role == UDP_OBSERVER || message->reader_index != client->reader_index || message->book_id != 0 ||
                message->value != 0 || message->code < 0 || message->code > 1)) ||
        (message->type == UDP_REPLY && (message->code < UDP_WAIT || message->code > UDP_OK)) ||
        (message->type == UDP_SCHEDULE && (client->role != UDP_READER || message->day < 1)) ||
        (message->type == UDP_EVENT && (message->code < EVENT_ARRIVAL || message->code > EVENT_BOOK_RESERVED ||
                                           message->reader_index < 0 || message->reader_index >= 20)))
    {
        fprintf(stderr, "Некорректная часть ответа UDP\n");
        return false;
    }
    client->count = message->sequence_count;
    size_t index = message->sequence_index;
    // один ответ учитывается один раз независимо от повторов датаграмм
    if (!client->received[index])
    {
        // синхронизацию принимаем только из проверенной части текущего ответа
        if (message->type == UDP_WORKER_SYNC)
        {
            client->synced_day = message->day;
            client->synced_applied = (message->code & 1) != 0;
        }
        client->received[index] = true;
        client->response[index] = *message;
        ++*parts;
    }
    return true;
}

static void checkpoint(const char *point, int day);

static bool exchange(UdpClient *client, const UdpMessage *initial)
{
    SOFT_ASSERT(client != NULL && initial != NULL, "Нет рабочего обмена UDP", false);
    UdpMessage pending = *initial;
    const UdpMessage *request = &pending;
    memset(client->received, 0, sizeof client->received);
    client->count = 0;
    size_t parts = 0;
    for (int attempt = 0; attempt < UDP_RETRIES; ++attempt)
    {
        if (attempt > 0)
        {
            fprintf(stderr, "UDP retry id=%u; получено=%zu/%zu\n", request->message_id, parts, client->count);
        }
        if (!udp_send(client->fd, &client->server, request))
        {
            return false;
        }
        // тестовый повтор не меняет номер логического запроса
        if ((request->type == UDP_OPERATION || request->type == UDP_PHASE_DONE) &&
            getenv("UDP_TEST_DUPLICATE") != NULL && *getenv("UDP_TEST_DUPLICATE") != '\0')
        {
            udp_send(client->fd, &client->server, request);
        }
        if (request->type == UDP_OPERATION && attempt == 0)
        {
            checkpoint("sent", request->day);
        }
        int64_t deadline = udp_now() + UDP_RETRY_MS;
        while (udp_now() < deadline)
        {
            struct pollfd descriptor = {.fd = client->fd, .events = POLLIN};
            int remaining = (int)(deadline - udp_now());
            if (remaining <= 0)
            {
                break;
            }
            int ready = poll(&descriptor, 1, remaining);
            if (ready < 0 && errno != EINTR)
            {
                perror("poll UDP client");
                return false;
            }
            if (ready <= 0)
            {
                continue;
            }
            struct sockaddr_in peer;
            UdpMessage message;
            int result = udp_receive(client->fd, &peer, &message);
            if (result < 0)
            {
                return false;
            }
            if (result == 0 || !udp_same_endpoint(&peer, &client->server) || message.role != UDP_SERVER ||
                message.session_id != client->session_id)
            {
                continue;
            }
            if (message.type == UDP_CHALLENGE && request->type == UDP_REGISTER &&
                message.message_id == request->message_id && message.code > 0)
            {
                pending.code = message.code;
                if (!udp_send(client->fd, &client->server, &pending))
                {
                    return false;
                }
                continue;
            }
            if (message.type == UDP_FINISHED && message.code == 1)
            {
                acknowledge(client, message.message_id);
                puts("Server остановлен по сигналу");
                client->shutdown = true;
                return true;
            }
            if (!receive_part(client, &message, request->message_id, &parts))
            {
                return false;
            }
            if (client->count != 0 && parts == client->count)
            {
                if (client->response[client->count - 1].type != UDP_REPLY)
                {
                    return false;
                }
                if (client->role != UDP_OBSERVER && client->response[client->count - 1].code == UDP_END)
                {
                    client->final_day = client->response[client->count - 1].day;
                }
                return acknowledge(client, request->message_id);
            }
        }
    }
    fprintf(stderr, "UDP retry исчерпаны: id=%u\n", request->message_id);
    return false;
}

static void print_results(UdpClient *client)
{
    for (size_t idx = 0; idx < client->count; ++idx)
    {
        const UdpMessage *message = &client->response[idx];
        if (message->type == UDP_EVENT)
        {
            udp_print_event(message);
        }
    }
}

static bool worker_linger(UdpClient *client, const UdpMessage *request)
{
    // финальный ответ повторяется сервером до ACK, не являясь новой операцией
    int64_t deadline = udp_now() + UDP_RETRY_MS * 3;
    while (udp_now() < deadline)
    {
        struct pollfd descriptor = {.fd = client->fd, .events = POLLIN};
        if (poll(&descriptor, 1, UDP_RETRY_MS) > 0)
        {
            struct sockaddr_in peer;
            UdpMessage message;
            if (udp_receive(client->fd, &peer, &message) == 1 && udp_same_endpoint(&peer, &client->server) &&
                message.role == UDP_SERVER && message.session_id == client->session_id &&
                message.message_id == request->message_id && message.type == UDP_REPLY && message.code == UDP_END)
            {
                acknowledge(client, message.message_id);
            }
        }
    }
    return true;
}

static bool observer_linger(UdpClient *client);

static void checkpoint(const char *point, int day)
{
    const char *selected = getenv("UDP_TEST_STOP");
    const char *selected_day = getenv("UDP_TEST_DAY");
    if (selected != NULL && strcmp(selected, point) == 0 && day == (selected_day == NULL ? 1 : atoi(selected_day)))
    {
        printf("UDP checkpoint %s day=%d\n", point, day);
        raise(SIGSTOP);
    }
}

static bool worker_run(UdpClient *client)
{
    UdpMessage request = make_request(client, UDP_REGISTER, 0);
    if (!exchange(client, &request))
    {
        return false;
    }
    if (client->shutdown)
    {
        return observer_linger(client);
    }
    // при reconnect после последнего дня регистрация уже содержит итог
    if (client->response[client->count - 1].code == UDP_END)
    {
        print_results(client);
        puts("Моделирование завершено");
        return worker_linger(client, &request);
    }
    for (size_t idx = 0; idx < client->count; ++idx)
    {
        if (client->response[idx].type == UDP_SCHEDULE)
        {
            if (client->reader.visit_count >= READER_VISIT_CAPACITY)
            {
                return false;
            }
            client->reader.visit_days[client->reader.visit_count++] = client->response[idx].day;
        }
    }
    printf("Регистрация подтверждена: %s %d; расписание=%d\n", client->role == UDP_READER ? "Reader" : "Librarian",
        client->reader_index, client->reader.visit_count);
    print_results(client);
    printf("UDP session=%u\n", client->session_id);
    const char *old_session = getenv("UDP_TEST_OLD_SESSION");
    if (old_session != NULL)
    {
        UdpMessage old = make_request(client, UDP_BYE, 0);
        old.session_id = (uint32_t)strtoul(old_session, NULL, 10);
        udp_send(client->fd, &client->server, &old);
        old.type = UDP_ACK;
        old.message_id = UINT32_MAX;
        udp_send(client->fd, &client->server, &old);
        old.type = UDP_OPERATION;
        old.message_id = 100000;
        old.day = 1;
        udp_send(client->fd, &client->server, &old);
    }
    int day = 0;
    for (;;)
    {
        request = make_request(client, UDP_NEXT, day);
        if (!exchange(client, &request))
        {
            return false;
        }
        if (client->shutdown)
        {
            return observer_linger(client);
        }
        print_results(client);
        UdpMessage reply = client->response[client->count - 1];
        if (reply.code == UDP_END)
        {
            puts("Моделирование завершено");
            return worker_linger(client, &request);
        }
        if (reply.code == UDP_WAIT)
        {
            poll(NULL, 0, 5);
            continue;
        }
        if (reply.code != UDP_START || reply.day <= day)
        {
            return false;
        }
        day = reply.day;
        checkpoint("before", day);
        printf("Начало фазы: день %d\n", day);
        if (!(client->synced_day == day && client->synced_applied) &&
            (client->role == UDP_LIBRARIAN || is_reader_visit_on_said_day(&client->reader, day)))
        {
            request = make_request(client, UDP_OPERATION, day);
            if (!exchange(client, &request))
            {
                return false;
            }
            if (client->shutdown)
            {
                return observer_linger(client);
            }
            print_results(client);
            if (getenv("UDP_TEST_STALE") != NULL && *getenv("UDP_TEST_STALE") != '\0')
            {
                UdpMessage stale = request;
                stale.day = day - 1;
                stale.message_id += 1000000;
                udp_send(client->fd, &client->server, &stale);
            }
        }
        checkpoint("result", day);
        request = make_request(client, UDP_PHASE_DONE, day);
        if (!exchange(client, &request))
        {
            return false;
        }
        if (client->shutdown)
        {
            return observer_linger(client);
        }
        print_results(client);
        printf("День %d: фаза завершена\n", day);
        checkpoint("done", day);
    }
}

static bool observer_linger(UdpClient *client)
{
    // повторяем финальный ACK при потере первого подтверждения
    int64_t deadline = udp_now() + UDP_RETRY_MS * 3;
    while (udp_now() < deadline)
    {
        struct pollfd descriptor = {.fd = client->fd, .events = POLLIN};
        if (poll(&descriptor, 1, UDP_RETRY_MS) > 0)
        {
            struct sockaddr_in peer;
            UdpMessage message;
            if (udp_receive(client->fd, &peer, &message) == 1 && udp_same_endpoint(&peer, &client->server) &&
                message.role == UDP_SERVER && message.session_id == client->session_id &&
                message.type == UDP_FINISHED && message.message_id == UINT32_MAX)
            {
                acknowledge(client, message.message_id);
            }
        }
    }
    return true;
}

static bool observer_run(UdpClient *client)
{
    struct sigaction action = {0};
    action.sa_handler = stop_observer;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, NULL) != 0 || sigaction(SIGTERM, &action, NULL) != 0)
    {
        perror("sigaction Observer");
        return false;
    }
    client->shutdown = false;
    UdpMessage registration = make_request(client, UDP_REGISTER, 0);
    if (!exchange(client, &registration))
    {
        return false;
    }
    if (client->shutdown)
    {
        return observer_linger(client);
    }
    printf("Observer подключён; текущий день %d; события с момента подключения\n",
        client->response[client->count - 1].day);
    int64_t last_seen = udp_now();
    int64_t last_hello = 0;
    while (!observer_stop)
    {
        int64_t now = udp_now();
        if (now - last_seen > UDP_WORKER_TTL_MS + 1000)
        {
            fprintf(stderr, "Observer: Server не отвечает\n");
            return false;
        }
        if (now - last_hello >= 200)
        {
            UdpMessage hello = make_request(client, UDP_KEEPALIVE, 0);
            if (!udp_send(client->fd, &client->server, &hello))
            {
                return false;
            }
            last_hello = now;
        }
        struct pollfd descriptor = {.fd = client->fd, .events = POLLIN};
        int ready = poll(&descriptor, 1, 100);
        if (ready < 0 && errno != EINTR)
        {
            return false;
        }
        if (ready <= 0)
        {
            continue;
        }
        struct sockaddr_in peer;
        UdpMessage message;
        int result = udp_receive(client->fd, &peer, &message);
        if (result < 0)
        {
            return false;
        }
        if (result == 0 || !udp_same_endpoint(&peer, &client->server) || message.role != UDP_SERVER ||
            message.session_id != client->session_id)
        {
            continue;
        }
        if (message.type == UDP_OBSERVER_EVENT)
        {
            udp_print_event(&message);
            last_seen = now;
        }
        else if (message.type == UDP_KEEPALIVE)
        {
            last_seen = now;
        }
        else if (message.type == UDP_FINISHED && message.message_id == UINT32_MAX)
        {
            acknowledge(client, message.message_id);
            puts(message.code == 1 ? "Observer: Server остановлен по сигналу" : "Observer: моделирование завершено");
            return observer_linger(client);
        }
        else if (message.type == UDP_ERROR)
        {
            fprintf(stderr, "Observer: регистрация больше не активна\n");
            return false;
        }
    }
    UdpMessage bye = make_request(client, UDP_BYE, 0);
    // BYE ускоряет освобождение, timeout остаётся запасным механизмом
    udp_send(client->fd, &client->server, &bye);
    puts("Observer: BYE");
    return true;
}

bool udp_client_run(UdpRole role, const UdpOptions *options)
{
    SOFT_ASSERT(options != NULL && role >= UDP_LIBRARIAN && role <= UDP_OBSERVER, "Нет параметров UDP-клиента", false);
    UdpClient *client = calloc(1, sizeof *client);
    if (client == NULL)
    {
        perror("calloc UDP client");
        return false;
    }
    if (getrandom(&client->session_id, sizeof client->session_id, 0) != sizeof client->session_id ||
        client->session_id == 0)
    {
        free(client);
        return false;
    }
    client->role = role;
    client->reader_index = options->reader_index;
    client->fd = udp_open(NULL, 0);
    bool success = client->fd >= 0 && udp_address(options->host, options->port, &client->server);
    if (success)
    {
        success = role == UDP_OBSERVER ? observer_run(client) : worker_run(client);
    }
    udp_close(&client->fd);
    free(client);
    return success;
}
