#ifndef UDP_NETWORK_H
#define UDP_NETWORK_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <netinet/in.h>

typedef enum UdpRole
{
    UDP_SERVER,
    UDP_LIBRARIAN,
    UDP_READER,
    UDP_OBSERVER
} UdpRole;

typedef struct UdpOptions
{
    const char *host;
    uint16_t port;
    const char *config_filename;
    int total_days;
    int reading_days;
    int reader_index;
    bool show_help;
} UdpOptions;

/** @brief Разбирает CLI соответствующей UDP-роли. */
bool udp_parse_options(int argc, char *argv[], UdpRole role, UdpOptions *options);
/** @brief Показывает справку UDP-программы. */
void udp_print_help(UdpRole role);
/** @brief Формирует IPv4 endpoint, проверяя внешний адрес и порт. */
bool udp_address(const char *host, uint16_t port, struct sockaddr_in *address);
/** @brief Сравнивает IPv4 и порт без сравнения padding. */
bool udp_same_endpoint(const struct sockaddr_in *left, const struct sockaddr_in *right);
/** @brief Создаёт неблокирующий UDP socket, привязывая сервер или эфемерный клиентский порт. */
int udp_open(const char *host, uint16_t port);
/** @brief Возвращает монотонное время в миллисекундах или -1 при ошибке. */
int64_t udp_now(void);
/** @brief Закрывает дескриптор, записывая -1. */
void udp_close(int *fd);
#endif
