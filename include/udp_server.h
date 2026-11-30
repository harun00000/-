#ifndef UDP_SERVER_H
#define UDP_SERVER_H
#include "simulation.h"
#include "udp_network.h"

/** @brief Выполняет UDP-модель; исчезновение рабочей роли завершает запуск с ошибкой. */
bool udp_server_run(Simulation *simulation, const UdpOptions *options);
#endif
