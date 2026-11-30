#ifndef UDP_PROTOCOL_H
#define UDP_PROTOCOL_H
#include "udp_network.h"
#include "simulation_events.h"

enum
{
    UDP_MESSAGE_SIZE = 44,
    UDP_BATCH_CAPACITY = 512,
    UDP_RETRY_MS = 150,
    UDP_RETRIES = 10,
    UDP_OBSERVER_CAPACITY = 8,
    UDP_OBSERVER_TTL_MS = 1200,
    UDP_WORKER_TTL_MS = 4000
};

typedef enum UdpType
{
    UDP_REGISTER = 1,
    UDP_NEXT,
    UDP_OPERATION,
    UDP_PHASE_DONE,
    UDP_ACK,
    UDP_KEEPALIVE,
    UDP_BYE,
    UDP_REPLY,
    UDP_EVENT,
    UDP_SCHEDULE,
    UDP_OBSERVER_EVENT,
    UDP_FINISHED,
    UDP_ERROR,
    UDP_WORKER_SYNC,
    UDP_CHALLENGE
} UdpType;

typedef enum UdpStatus
{
    UDP_WAIT,
    UDP_START,
    UDP_END,
    UDP_OK
} UdpStatus;

typedef struct UdpMessage
{
    uint32_t type;
    uint32_t role;
    uint32_t message_id;
    int32_t reader_index;
    int32_t day;
    int32_t book_id;
    int32_t code;
    int32_t value;
    uint32_t sequence_index;
    uint32_t sequence_count;
    uint32_t session_id;
} UdpMessage;

/** @brief Кодирует отдельные 32-битные поля, не отправляя структуру. */
bool udp_encode(const UdpMessage *message, unsigned char buffer[UDP_MESSAGE_SIZE]);
/** @brief Декодирует и проверяет внешний фиксированный пакет. */
bool udp_decode(const unsigned char *buffer, size_t size, UdpMessage *message);
/** @brief Отправляет одну датаграмму; EAGAIN допускает последующий retry. */
bool udp_send(int fd, const struct sockaddr_in *peer, const UdpMessage *message);
/** @brief Принимает пакет: 1 - корректный, 0 - нет пакета/пакет отклонён, -1 - ошибка socket. */
int udp_receive(int fd, struct sockaddr_in *peer, UdpMessage *message);
/** @brief Печатает проверенное предметное событие или границу фазы. */
void udp_print_event(const UdpMessage *message);
#endif
