#include "udp_client.h"
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char *argv[])
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    UdpOptions options;
    if (!udp_parse_options(argc, argv, UDP_LIBRARIAN, &options))
    {
        return EXIT_FAILURE;
    }
    if (options.show_help)
    {
        udp_print_help(UDP_LIBRARIAN);
        return EXIT_SUCCESS;
    }
    return udp_client_run(UDP_LIBRARIAN, &options) ? EXIT_SUCCESS : EXIT_FAILURE;
}
