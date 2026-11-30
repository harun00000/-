#include "udp_protocol.h"
#include "check.h"
#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

bool udp_encode(const UdpMessage *message, unsigned char buffer[UDP_MESSAGE_SIZE])
{
    SOFT_ASSERT(message != NULL && buffer != NULL, "Нет данных кодирования UDP", false);
    const uint32_t fields[] = {message->type, message->role, message->message_id, (uint32_t)message->reader_index,
        (uint32_t)message->day, (uint32_t)message->book_id, (uint32_t)message->code, (uint32_t)message->value,
        message->sequence_index, message->sequence_count, message->session_id};
    for (size_t idx = 0; idx < 11; ++idx)
    {
        uint32_t value = htonl(fields[idx]);
        memcpy(buffer + idx * 4, &value, 4);
    }
    return true;
}

static int32_t signed_field(uint32_t value)
{
    return value <= INT32_MAX ? (int32_t)value : -1 - (int32_t)(UINT32_MAX - value);
}

bool udp_decode(const unsigned char *buffer, size_t size, UdpMessage *message)
{
    SOFT_ASSERT(buffer != NULL && message != NULL, "Нет данных декодирования UDP", false);
    if (size != UDP_MESSAGE_SIZE)
    {
        return false;
    }
    uint32_t fields[11];
    for (size_t idx = 0; idx < 11; ++idx)
    {
        uint32_t value;
        memcpy(&value, buffer + idx * 4, 4);
        fields[idx] = ntohl(value);
    }
    if (fields[0] < UDP_REGISTER || fields[0] > UDP_CHALLENGE || fields[1] > UDP_OBSERVER ||
        fields[8] >= UDP_BATCH_CAPACITY || fields[9] > UDP_BATCH_CAPACITY)
    {
        return false;
    }
    *message = (UdpMessage){fields[0], fields[1], fields[2], signed_field(fields[3]), signed_field(fields[4]),
        signed_field(fields[5]), signed_field(fields[6]), signed_field(fields[7]), fields[8], fields[9], fields[10]};
    return true;
}

static bool test_drop(const UdpMessage *message)
{
    static bool dropped = false;
    const char *mode = getenv("UDP_TEST_DROP");
    if (dropped || mode == NULL)
    {
        return false;
    }
    bool match = (strcmp(mode, "response") == 0 && message->type == UDP_EVENT) ||
                 (strcmp(mode, "challenge") == 0 && message->type == UDP_CHALLENGE) ||
                 (strcmp(mode, "confirm") == 0 && message->type == UDP_REGISTER && message->code > 0) ||
                 (strcmp(mode, "register") == 0 && message->type == UDP_REPLY && message->message_id == 1) ||
                 (strcmp(mode, "schedule") == 0 && message->type == UDP_SCHEDULE) ||
                 (strcmp(mode, "ack") == 0 && message->type == UDP_ACK) ||
                 (strcmp(mode, "final_ack") == 0 && message->type == UDP_ACK &&
                     (message->day > 0 || message->message_id == UINT32_MAX)) ||
                 (strcmp(mode, "observer_finished") == 0 && message->type == UDP_FINISHED) ||
                 (strcmp(mode, "finished") == 0 &&
                     (message->type == UDP_FINISHED || (message->type == UDP_REPLY && message->code == UDP_END)));
    if (match)
    {
        dropped = true;
        fprintf(stderr, "UDP test: drop %s id=%u seq=%u\n", mode, message->message_id, message->sequence_index);
    }
    return match;
}

bool udp_send(int fd, const struct sockaddr_in *peer, const UdpMessage *message)
{
    SOFT_ASSERT(fd >= 0 && peer != NULL && message != NULL, "Нет получателя UDP", false);
    if (test_drop(message))
    {
        return true;
    }
    unsigned char buffer[UDP_MESSAGE_SIZE];
    if (!udp_encode(message, buffer))
    {
        return false;
    }
    ssize_t sent;
    do
    {
        sent = sendto(fd, buffer, sizeof buffer, 0, (const struct sockaddr *)peer, sizeof *peer);
    } while (sent < 0 && errno == EINTR);
    if (sent < 0)
    {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ECONNREFUSED || errno == EHOSTUNREACH ||
            errno == ENETUNREACH)
        {
            return true;
        }
        perror("sendto UDP");
        return false;
    }
    return sent == UDP_MESSAGE_SIZE;
}

int udp_receive(int fd, struct sockaddr_in *peer, UdpMessage *message)
{
    SOFT_ASSERT(fd >= 0 && peer != NULL && message != NULL, "Нет буфера приёма UDP", -1);
    unsigned char buffer[UDP_MESSAGE_SIZE];
    socklen_t length = sizeof *peer;
    ssize_t received = recvfrom(fd, buffer, sizeof buffer, MSG_TRUNC, (struct sockaddr *)peer, &length);
    if (received < 0)
    {
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK || errno == ECONNREFUSED ||
            errno == EHOSTUNREACH || errno == ENETUNREACH)
        {
            return 0;
        }
        perror("recvfrom UDP");
        return -1;
    }
    return length == sizeof *peer && peer->sin_family == AF_INET && udp_decode(buffer, (size_t)received, message);
}

void udp_print_event(const UdpMessage *message)
{
    SOFT_ASSERT_VOID(message != NULL, "Нет события UDP");
    static const char *names[] = {"", "приход читателя", "запрос книги", "получение книги", "книга недоступна",
        "создана заявка", "возврат книги", "уведомление о возврате", "книга зарезервирована, заявка закрыта",
        "моделирование начато", "день начат", "Librarian начал фазу", "Librarian завершил фазу", "Reader начал фазу",
        "Reader завершил фазу", "день завершён", "моделирование завершено"};
    if (message->code < EVENT_ARRIVAL || message->code > EVENT_SIMULATION_DONE || message->day < 0)
    {
        return;
    }
    if (message->code > EVENT_BOOK_RESERVED)
    {
        printf("День %d: %s; Reader %d\n", message->day, names[message->code], message->reader_index);
        return;
    }
    const char *name = names[message->code];
    if (message->code == EVENT_BOOK_UNAVAILABLE && message->value == 1)
    {
        name = "выдача отложена по always_wait";
    }
    printf("День %d; Reader %d; %s; книга %d", message->day, message->reader_index, name, message->book_id);
    if (message->code == EVENT_BOOK_GIVEN)
    {
        printf("; день возврата %d", message->value);
    }
    if (message->code == EVENT_REQUEST_CREATED || message->code == EVENT_BOOK_RESERVED)
    {
        printf("; номер заявки %d", message->value);
    }
    if (message->code == EVENT_BOOK_REQUEST && message->value == 1)
    {
        printf("; получение по собственному резерву");
    }
    puts("");
}
