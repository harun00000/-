cmake_minimum_required(VERSION 3.16)

set(CMAKE_C_COMPILER gcc)
project(library_sim LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

find_package(Threads REQUIRED)

add_executable(library_sim
    app/main.c
    src/book.c
    src/reader.c
    src/request.c
    src/simulation.c
    src/main_utils.c
    src/config.c
    src/logger.c
    src/statistics.c
)
target_include_directories(library_sim PRIVATE include)
target_compile_options(library_sim PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(library_sim PRIVATE Threads::Threads)

add_executable(library_4_5
    app/main.c
    src/book.c
    src/reader.c
    src/request.c
    src/simulation.c
    src/main_utils.c
    src/config.c
    src/logger.c
    src/statistics.c
    src/process_4_5.c
)
target_include_directories(library_4_5 PRIVATE include)
target_compile_definitions(library_4_5 PRIVATE LIBRARY_PROCESS_4_5)
target_compile_options(library_4_5 PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(library_4_5 PRIVATE rt)

add_executable(library_6
    app/main.c
    src/book.c
    src/reader.c
    src/request.c
    src/simulation.c
    src/main_utils.c
    src/config.c
    src/logger.c
    src/statistics.c
    src/process_6.c
)
target_include_directories(library_6 PRIVATE include)
target_compile_definitions(library_6 PRIVATE LIBRARY_PROCESS_6)
target_compile_options(library_6 PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(library_6 PRIVATE rt)

add_library(library_7_8_common STATIC
    src/book.c
    src/reader.c
    src/request.c
    src/simulation.c
    src/main_utils.c
    src/config.c
    src/logger.c
    src/statistics.c
    src/process_7_8.c
)
target_include_directories(library_7_8_common PUBLIC include)
target_compile_definitions(library_7_8_common PUBLIC LIBRARY_PROCESS_7_8)
target_compile_options(library_7_8_common PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(library_7_8_common PUBLIC rt)

foreach(role coordinator librarian reader)
    add_executable(library_7_8_${role} app/${role}_7_8.c)
    target_compile_options(library_7_8_${role} PRIVATE -Wall -Wextra -Wpedantic)
    target_link_libraries(library_7_8_${role} PRIVATE library_7_8_common)
endforeach()

add_library(library_10_common STATIC
    src/book.c
    src/reader.c
    src/request.c
    src/simulation.c
    src/main_utils.c
    src/config.c
    src/logger.c
    src/statistics.c
    src/ipc_10.c
    src/participant_10.c
    src/process_10.c
)
target_include_directories(library_10_common PUBLIC include)
target_compile_definitions(library_10_common PUBLIC LIBRARY_PROCESS_10)
target_compile_options(library_10_common PRIVATE -Wall -Wextra -Wpedantic)
include(CheckSymbolExists)
check_symbol_exists(mq_open "mqueue.h" LIBRARY_10_MQ_IN_LIBC)
if(NOT LIBRARY_10_MQ_IN_LIBC)
    target_link_libraries(library_10_common PUBLIC rt)
endif()

foreach(role coordinator librarian reader)
    add_executable(library_10_${role} app/${role}_10.c)
    target_compile_options(library_10_${role} PRIVATE -Wall -Wextra -Wpedantic)
    target_link_libraries(library_10_${role} PRIVATE library_10_common)
endforeach()

add_library(library_tcp_network STATIC src/network.c src/protocol.c)
target_include_directories(library_tcp_network PUBLIC include)
target_compile_options(library_tcp_network PRIVATE -Wall -Wextra -Wpedantic)

add_executable(library_server
    app/server_main.c
    src/server.c
    src/book.c
    src/reader.c
    src/request.c
    src/simulation.c
    src/config.c
    src/main_utils.c
    src/logger.c
    src/statistics.c
)
target_compile_definitions(library_server PRIVATE LIBRARY_TCP)
target_compile_options(library_server PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(library_server PRIVATE library_tcp_network)

foreach(role reader librarian)
    add_executable(library_${role}_client app/${role}_client_main.c src/client.c src/reader.c)
    target_compile_options(library_${role}_client PRIVATE -Wall -Wextra -Wpedantic)
    target_link_libraries(library_${role}_client PRIVATE library_tcp_network)
endforeach()

add_executable(library_observer_client app/observer_client_main.c)
target_compile_options(library_observer_client PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(library_observer_client PRIVATE library_tcp_network)

add_library(library_udp_model STATIC
    src/book.c src/reader.c src/request.c src/simulation.c
    src/config.c src/main_utils.c src/logger.c src/statistics.c
)
target_include_directories(library_udp_model PUBLIC include)
target_compile_definitions(library_udp_model PUBLIC LIBRARY_TCP)
target_compile_options(library_udp_model PRIVATE -Wall -Wextra -Wpedantic)

add_library(library_udp_network STATIC src/udp_network.c src/udp_protocol.c)
target_include_directories(library_udp_network PUBLIC include)
target_compile_options(library_udp_network PRIVATE -Wall -Wextra -Wpedantic)

add_executable(library_udp_server app/udp_server_main.c src/udp_server.c)
target_compile_options(library_udp_server PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(library_udp_server PRIVATE library_udp_network library_udp_model)

foreach(role reader librarian observer)
    add_executable(library_udp_${role}_client app/udp_${role}_client_main.c src/udp_client.c src/reader.c)
    target_compile_options(library_udp_${role}_client PRIVATE -Wall -Wextra -Wpedantic)
    target_link_libraries(library_udp_${role}_client PRIVATE library_udp_network)
endforeach()
