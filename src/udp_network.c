#define _POSIX_C_SOURCE 200809L
#include "udp_network.h"
#include "check.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

static bool parse_number(const char *text, int minimum, int maximum, int *value)
{
    SOFT_ASSERT(text != NULL && value != NULL, "Нет аргумента разбора числа", false);
    char *end = NULL;
    errno = 0;
    // отклоняем переполнение и посторонние символы после числа
    long parsed = strtol(text, &end, 10);
    if (end == text || *end != '\0' || errno == ERANGE || parsed < minimum || parsed > maximum)
    {
        fprintf(stderr, "Ошибка: ожидается целое число от %d до %d: %s\n", minimum, maximum, text);
        return false;
    }
    *value = (int)parsed;
    return true;
}

bool udp_parse_options(int argc, char *argv[], UdpRole role, UdpOptions *options)
{
    SOFT_ASSERT(argc > 0 && argv != NULL && options != NULL, "Нет аргументов CLI", false);
    SOFT_ASSERT(role >= UDP_SERVER && role <= UDP_OBSERVER, "Неизвестная внутренняя роль", false);
    *options = (UdpOptions){.reader_index = -1};
    const struct option long_options[] = {{"host", required_argument, NULL, 'H'},
        {"port", required_argument, NULL, 'p'}, {"reader", required_argument, NULL, 'i'},
        {"config", required_argument, NULL, 'c'}, {"days", required_argument, NULL, 'd'},
        {"reading-days", required_argument, NULL, 'r'}, {"help", no_argument, NULL, 'h'}, {NULL, 0, NULL, 0}};
    opterr = 0;
    optind = 1;
    int option;
    // набор допустимых параметров зависит от роли программы
    while ((option = getopt_long(argc, argv, ":c:d:r:h", long_options, NULL)) != -1)
    {
        int port = 0;
        switch (option)
        {
            case 'H':
                options->host = optarg;
                break;
            case 'p':
                if (!parse_number(optarg, 1, 65535, &port))
                {
                    return false;
                }
                options->port = (uint16_t)port;
                break;
            case 'i':
                if (role != UDP_READER || !parse_number(optarg, 0, INT_MAX, &options->reader_index))
                {
                    fprintf(stderr, "Ошибка параметра --reader\n");
                    return false;
                }
                break;
            case 'c':
                if (role != UDP_SERVER || optarg[0] == '\0')
                {
                    fprintf(stderr, "Ошибка параметра --config\n");
                    return false;
                }
                options->config_filename = optarg;
                break;
            case 'd':
            case 'r':
                if (role != UDP_SERVER ||
                    !parse_number(optarg, 1, INT_MAX, option == 'd' ? &options->total_days : &options->reading_days))
                {
                    fprintf(stderr, "Ошибка параметров моделирования\n");
                    return false;
                }
                break;
            case 'h':
                options->show_help = true;
                break;
            default:
                fprintf(stderr, "Ошибка CLI: неизвестная опция или отсутствует значение\n");
                return false;
        }
    }
    if (optind != argc)
    {
        fprintf(stderr, "Ошибка CLI: лишние аргументы\n");
        return false;
    }
    if (options->show_help)
    {
        return true;
    }
    if (options->host == NULL || options->port == 0 || (role == UDP_READER && options->reader_index < 0))
    {
        fprintf(stderr, "Ошибка: обязательны --host, --port и для Reader --reader\n");
        return false;
    }
    // адрес привязки ко всем интерфейсам допустим только для сервера
    struct in_addr address;
    if (inet_pton(AF_INET, options->host, &address) != 1 || (role != UDP_SERVER && address.s_addr == htonl(INADDR_ANY)))
    {
        fprintf(stderr, "Ошибка IPv4: %s\n", options->host);
        return false;
    }
    return true;
}

void udp_print_help(UdpRole role)
{
    SOFT_ASSERT_VOID(role >= UDP_SERVER && role <= UDP_OBSERVER, "Неизвестная роль справки");
    const char *names[] = {"library_udp_server", "library_udp_librarian_client", "library_udp_reader_client",
        "library_udp_observer_client"};
    printf("Использование: %s --host IPv4 --port PORT", names[role]);
    if (role == UDP_SERVER)
    {
        printf(" [-c FILE] [-d DAYS] [-r READING_DAYS]");
    }
    if (role == UDP_READER)
    {
        printf(" --reader INDEX");
    }
    printf("\n-h, --help — справка\n");
    if (role == UDP_SERVER)
    {
        printf("-c, --config FILE; -d, --days N; -r, --reading-days N\nБез -c используются встроенные данные\n");
    }
}

#include <time.h>

bool udp_address(const char *host, uint16_t port, struct sockaddr_in *address)
{
    SOFT_ASSERT(host != NULL && address != NULL, "Нет адреса UDP", false);
    *address = (struct sockaddr_in){.sin_family = AF_INET, .sin_port = htons(port)};
    if (port == 0 || inet_pton(AF_INET, host, &address->sin_addr) != 1)
    {
        fprintf(stderr, "Неверный IPv4 или порт UDP\n");
        return false;
    }
    return true;
}

bool udp_same_endpoint(const struct sockaddr_in *left, const struct sockaddr_in *right)
{
    SOFT_ASSERT(left != NULL && right != NULL, "Нет endpoints", false);
    return left->sin_family == right->sin_family && left->sin_addr.s_addr == right->sin_addr.s_addr &&
           left->sin_port == right->sin_port;
}

int udp_open(const char *host, uint16_t port)
{
    struct sockaddr_in address = {.sin_family = AF_INET};
    if (host != NULL && !udp_address(host, port, &address))
    {
        return -1;
    }
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0)
    {
        perror("socket UDP");
        return -1;
    }
    // один неблокирующий socket обслуживается через poll
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0 ||
        bind(fd, (const struct sockaddr *)&address, sizeof address) != 0)
    {
        perror("подготовка UDP socket");
        udp_close(&fd);
    }
    return fd;
}

int64_t udp_now(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
    {
        perror("clock_gettime");
        return -1;
    }
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

void udp_close(int *fd)
{
    SOFT_ASSERT_VOID(fd != NULL, "Нет дескриптора UDP");
    if (*fd >= 0)
    {
        if (close(*fd) != 0)
        {
            perror("close UDP");
        }
        *fd = -1;
    }
}
