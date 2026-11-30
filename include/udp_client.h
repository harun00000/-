#ifndef UDP_CLIENT_H
#define UDP_CLIENT_H
#include "udp_network.h"

/** @brief Запускает рабочую роль или независимого наблюдателя по UDP. */
bool udp_client_run(UdpRole role, const UdpOptions *options);
#endif
