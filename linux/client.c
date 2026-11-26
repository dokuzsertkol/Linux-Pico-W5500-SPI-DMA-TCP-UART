#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <termios.h>
#include <poll.h>
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include "../shared/protocol.h"
#include "client.h"

static double get_time_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);

    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void print_stats(Stats *stats, bool tcp_connected, bool uart_connected, bool force) {
    double now = get_time_seconds();
    double elapsed = now - stats->last_stats_time;

    if (stats->awaiting_response && !stats->timeout_reported && (now - stats->last_packet_received_time) * 1000.0 >= PACKET_TIMEOUT_MS) {
        stats->timed_out_packets++;
        stats->timeout_reported = true;
    }

    if (!force && elapsed < 0.25) return;

    uint64_t tcp_interval_bytes = stats->tcp_sent_bytes - stats->previous_tcp_bytes;
    uint64_t uart_interval_bytes = stats->uart_received_bytes - stats->previous_uart_bytes;

    stats->tcp_sent_kbps = tcp_interval_bytes * 8.0 / elapsed / 1000.0;
    stats->uart_received_kbps = uart_interval_bytes * 8.0 / elapsed / 1000.0;

    stats->previous_tcp_bytes = stats->tcp_sent_bytes;
    stats->previous_uart_bytes = stats->uart_received_bytes;
    stats->last_stats_time = now;

    double tcp_sent_mb = stats->tcp_sent_bytes / 1000000.0;
    double uart_received_mb = stats->uart_received_bytes / 1000000.0;

    double success_rate = stats->packets_sent > 0 ? stats->packets_received * 100.0 / stats->packets_sent : 0.0;

    printf(
        "\033[2J\033[H"
        "LINUX CLIENT\n"
        "==============================\n"
        "Success Rate: %.2f%%\n\n"
        "TCP Sent:  %.3f MB | %.3f Kbps\n"
        "UART Read: %.3f MB | %.3f Kbps\n\n"
        "Packets Sent:          %llu\n"
        "Packets Received:      %llu\n"
        "Last Packet Counter:   %u\n"
        "Payload Size:     %u bytes\n\n"
        "Lost Packets:           %llu\n"
        "Timed Out:              %llu\n"
        "Pending Reply:          %s\n"
        "Pending Packet Counter: %u\n"
        "Corrupted Packets:      %llu\n"
        "Corrupted Bytes:        %llu\n\n"
        "TCP Connection: %s\n"
        "UART Connection: %s\n"
        "==============================\n",
        success_rate,
        tcp_sent_mb,
        stats->tcp_sent_kbps,
        uart_received_mb,
        stats->uart_received_kbps,
        (unsigned long long)stats->packets_sent,
        (unsigned long long)stats->packets_received,
        stats->last_packet_counter,
        stats->payload_size,
        (unsigned long long)stats->lost_packets,
        (unsigned long long)stats->timed_out_packets,
        stats->awaiting_response ? "WAITING" : "NONE",
        stats->awaiting_counter,
        (unsigned long long)stats->corrupted_packets,
        (unsigned long long)stats->corrupted_bytes,
        tcp_connected ? "CONNECTED" : "DISCONNECTED",
        uart_connected ? "CONNECTED" : "DISCONNECTED"
    );

    fflush(stdout);
}

static bool tcp_is_connected(int sock) {
    if (sock < 0) return false;

    int socket_error = 0;
    socklen_t socket_error_length = sizeof(socket_error);

    if (getsockopt(sock, SOL_SOCKET, SO_ERROR, &socket_error, &socket_error_length) < 0) return false;

    if (socket_error != 0) {
        errno = socket_error;
        return false;
    }

    struct pollfd pfd = {
        .fd = sock,
        .events = POLLIN,
        .revents = 0
    };

    int poll_result = poll(&pfd, 1, 0);
    if (poll_result < 0) {
        if (errno == EINTR) {
            return true;
        }
        return false;
    }

    if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
        uint8_t byte;
        ssize_t result = recv(sock, &byte, 1, MSG_PEEK | MSG_DONTWAIT);

        if (result == 0 || (result < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) return false;
        return result > 0;
    }

    if (poll_result == 0) return true;

    if (pfd.revents & POLLIN) {
        uint8_t byte;
        ssize_t result = recv(sock, &byte, 1, MSG_PEEK | MSG_DONTWAIT);

        if (result == 0) return false;

        if (result < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return true;
            
            return false;
        }

        return true;
    }
    return true;
}

static int open_serial(void) {
    int fd = open(SERIAL_DEVICE, O_RDONLY | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) return -1;

    struct termios tty;
    if (tcgetattr(fd, &tty) < 0) {
        close(fd);
        return -1;
    }

    cfmakeraw(&tty);

    cfsetispeed(&tty, SERIAL_BAUDRATE);
    cfsetospeed(&tty, SERIAL_BAUDRATE);

    tty.c_cflag &= ~PARENB;
    tty.c_cflag &= ~CSTOPB;
    tty.c_cflag &= ~CSIZE;
    tty.c_cflag |= CS8 | CLOCAL | CREAD;

    tty.c_cc[VMIN] = 0;
    tty.c_cc[VTIME] = 0;

    if (tcsetattr(fd, TCSANOW, &tty) < 0) {
        close(fd);
        return -1;
    }

    return fd;
}

static bool read_uart_usb(int *fd, uint8_t *buffer, size_t length, bool *uart_connected, double *last_heartbeat_time, 
                            Stats *stats, int sock, bool *tcp_connected) {
    size_t received = 0;
    while (received < length) {
        if (!tcp_is_connected(sock)) {
            *tcp_connected = false;
            print_stats(stats, *tcp_connected, *uart_connected, true);
            return false;
        }

        struct pollfd pfd = {
            .fd = *fd,
            .events = POLLIN
        };

        int result = poll(&pfd, 1, SERIAL_TIMEOUT);
        if (result < 0) {
            if (errno == EINTR) continue;

            close(*fd);
            *fd = -1;
            if (*uart_connected) {
                *uart_connected = false;
                fprintf(stderr, "\nUART Connection: DISCONNECTED\n");
                fflush(stderr);
            }
            return false;
        }
        if (result == 0) {
            if (*uart_connected && (get_time_seconds() - *last_heartbeat_time) * 1000.0 >= UART_HEARTBEAT_TIMEOUT_MS) {
                *uart_connected = false;
                fprintf(stderr, "\nUART Connection: DISCONNECTED\n");
                fflush(stderr);
            }

            print_stats(stats, *tcp_connected, *uart_connected, false);
            continue;
        }

        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            close(*fd);
            *fd = -1;
            if (*uart_connected) {
                *uart_connected = false;
                fprintf(stderr, "\nUART Connection: DISCONNECTED\n");
                fflush(stderr);
            }
            return false;
        }

        if (pfd.revents & POLLIN) {
            ssize_t bytes = read(*fd, buffer + received, length - received);
            if (bytes > 0) {
                received += bytes;
                continue;
            }
            if (bytes < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (bytes == 0) continue;

            close(*fd);
            *fd = -1;
            if (*uart_connected) {
                *uart_connected = false;
                fprintf(stderr, "\nUART Connection: DISCONNECTED\n");
                fflush(stderr);
            }
            return false;
        }
    }

    return true;
}

static bool read_uart_header(int *fd, Header *header, bool *uart_connected, double *last_heartbeat_time,
                            Stats *stats, int sock, bool *tcp_connected) {
    uint8_t byte;
    bool previous_magic = false;

    while (true) {
        if (!read_uart_usb(fd, &byte, 1, uart_connected, last_heartbeat_time, stats, sock, tcp_connected)) return false;

        if (previous_magic && byte == MAGIC_BYTE_2) {
            uint8_t *header_bytes = (uint8_t *)header;

            header_bytes[0] = MAGIC_BYTE_1;
            header_bytes[1] = MAGIC_BYTE_2;

            previous_magic = false;

            return read_uart_usb(fd, header_bytes + MAGIC_SIZE, HEADER_SIZE - MAGIC_SIZE,
                uart_connected, last_heartbeat_time, stats, sock, tcp_connected
            );
        }

        previous_magic = (byte == MAGIC_BYTE_1);
    }
}

static bool send_packet(int sock, uint32_t counter, const uint8_t *payload, uint16_t payload_size) {
    if (payload_size > MAX_PAYLOAD_SIZE) {
        errno = EMSGSIZE;
        return false;
    }

    Packet packet = {
        .header = {
            .magic = { MAGIC_BYTE_1, MAGIC_BYTE_2 },
            .id = P_DATA,
            .payload_size = htons(payload_size),
            .counter = htonl(counter),
        },
    };
    memcpy(packet.payload, payload, payload_size);

    size_t total = HEADER_SIZE + payload_size, sent_total = 0;
    while (sent_total < total) {
        ssize_t sent = send(sock, (const uint8_t *)&packet + sent_total, total - sent_total, MSG_NOSIGNAL);
        if (sent > 0) {
            sent_total += sent;
            continue;
        }
        if (sent < 0 && errno == EINTR) continue;

        return false;
    }

    return true;
}

static int connect_to_server(void) {
    while (true) {
        int sock = socket(AF_INET, SOCK_STREAM, 0);
        if (sock < 0) {
            perror("socket");
            sleep(RECONNECT_DELAY);
            continue;
        }

        struct sockaddr_in server_addr = {
            .sin_family = AF_INET,
            .sin_port = htons(SERVER_PORT)
        };

        inet_pton(AF_INET, SERVER_IP, &server_addr.sin_addr);

        printf("Connecting to Pico...\n");

        int enable = 1;
        setsockopt(sock, SOL_SOCKET, SO_KEEPALIVE, &enable, sizeof(enable));
        int keepalive_time = 2;
        setsockopt(sock, IPPROTO_TCP, TCP_KEEPIDLE, &keepalive_time, sizeof(keepalive_time));
        int keepalive_interval = 1;
        setsockopt(sock, IPPROTO_TCP, TCP_KEEPINTVL, &keepalive_interval, sizeof(keepalive_interval));
        int keepalive_probes = 3;
        setsockopt(sock, IPPROTO_TCP, TCP_KEEPCNT, &keepalive_probes, sizeof(keepalive_probes));

        struct timeval send_timeout = {
            .tv_sec = TCP_CONNECT_TIMEOUT_MS / 1000,
            .tv_usec = (TCP_CONNECT_TIMEOUT_MS % 1000) * 1000
        };
        setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &send_timeout, sizeof(send_timeout));

        int original_flags = fcntl(sock, F_GETFL, 0);
        if (original_flags < 0 || fcntl(sock, F_SETFL, original_flags | O_NONBLOCK) < 0) {
            perror("fcntl");
            close(sock);
            sleep(RECONNECT_DELAY);
            continue;
        }

        int connect_result = connect(sock, (struct sockaddr *)&server_addr, sizeof(server_addr));
        if (connect_result == 0) {
            fcntl(sock, F_SETFL, original_flags);
            printf("Connected successfully!\n");
            return sock;
        }

        if (connect_result < 0 && errno != EINPROGRESS) {
            perror("connect");
            close(sock);
            sleep(RECONNECT_DELAY);
            continue;
        }

        struct pollfd pfd = {
            .fd = sock,
            .events = POLLOUT,
            .revents = 0
        };

        int poll_result = poll(&pfd, 1, TCP_CONNECT_TIMEOUT_MS);
        if (poll_result > 0 && (pfd.revents & POLLOUT)) {
            int socket_error = 0;
            socklen_t socket_error_length = sizeof(socket_error);

            if (getsockopt(sock, SOL_SOCKET, SO_ERROR, &socket_error, &socket_error_length) == 0 &&
                socket_error == 0) {
                fcntl(sock, F_SETFL, original_flags);
                printf("Connected successfully!\n");
                return sock;
            }
            errno = socket_error;
        }
        else if (poll_result == 0) {
            errno = ETIMEDOUT;
        }

        perror("connect");
        close(sock);
        sleep(RECONNECT_DELAY);
    }
}

static bool reconnect_tcp(int *sock, Stats *stats, bool *tcp_connected, uint32_t counter, const uint8_t *payload,
                          uint16_t payload_size, bool *awaiting_response) {
    shutdown(*sock, SHUT_RDWR);
    close(*sock);

    *sock = connect_to_server();
    *tcp_connected = true;

    if (!send_packet(*sock, counter, payload, payload_size)) {
        *tcp_connected = false;
        fprintf(stderr, "TCP send failed after reconnect.\n");
        return false;
    }

    stats->tcp_sent_bytes += HEADER_SIZE + payload_size;
    stats->packets_sent++;
    *awaiting_response = true;
    stats->last_packet_received_time = get_time_seconds();

    return true;
}

int main(void) {
    int serial_fd = -1;
    bool uart_connected = false;
    bool tcp_connected = true;
    double last_heartbeat_time = get_time_seconds();

    // connect
    int sock = connect_to_server();

    // stats
    Stats stats = {
        .last_stats_time = get_time_seconds(),
        .last_received_counter = UINT32_MAX,
        .awaiting_counter = 0,
        .last_packet_received_time = get_time_seconds(),
        .awaiting_response = true,
    };

    uint32_t packet_counter = 0;
    uint32_t next_counter = 1;

    uint8_t rx_payload[MAX_PAYLOAD_SIZE];
    Header rx_header;

    // send first packet
    static uint8_t payload[100];
    memset(payload, 'X', sizeof(payload));

    const uint16_t payload_size = sizeof(payload);

    while (!send_packet(sock, packet_counter, payload, payload_size)) {
        perror("Initial TCP send");
        tcp_connected = false;

        shutdown(sock, SHUT_RDWR);
        close(sock);
        sock = connect_to_server();
        tcp_connected = true;
    }

    stats.tcp_sent_bytes += HEADER_SIZE + payload_size;
    stats.packets_sent++;

    while (true) {
        // tcp reconnect if needed
        if (!tcp_connected || !tcp_is_connected(sock)) {
            tcp_connected = false;
            print_stats(&stats, tcp_connected, uart_connected, true);

            if (reconnect_tcp(&sock, &stats, &tcp_connected, stats.awaiting_counter,
                    payload, payload_size, &stats.awaiting_response)) {
                printf("\nTCP Connection: CONNECTED\n");
                fflush(stdout);
            }

            continue;
        }

        // send new packet if the packet is lost
        if (stats.awaiting_response && (get_time_seconds() - stats.last_packet_received_time) * 1000.0 >= PACKET_TIMEOUT_MS) {
            if (!stats.timeout_reported) {
                stats.timed_out_packets++;
                stats.timeout_reported = true;
            }

            if (tcp_connected && uart_connected) {
                stats.awaiting_counter = next_counter++;

                if (!send_packet(sock, stats.awaiting_counter, payload, payload_size)) {
                    fprintf(stderr, "TCP connection lost. Reconnecting...\n");
                    tcp_connected = false;

                    if (!reconnect_tcp(&sock, &stats, &tcp_connected, stats.awaiting_counter,
                            payload, payload_size,&stats.awaiting_response)) {
                        continue;
                    }
                }
                else {
                    stats.tcp_sent_bytes += HEADER_SIZE + payload_size;
                    stats.packets_sent++;
                }

                stats.awaiting_response = true;
                stats.timeout_reported = false;
                stats.last_packet_received_time = get_time_seconds();
            }

            print_stats(&stats, tcp_connected, uart_connected, false);
        }

        // uart reconnect
        if (serial_fd < 0) {
            serial_fd = open_serial();
            if (serial_fd < 0) {
                print_stats(&stats, tcp_connected, uart_connected, false);
                sleep(1);
                continue;
            }

            printf("\nUART device detected: %s\n", SERIAL_DEVICE);
            fflush(stdout);
        }

        // read uart header
        if (!read_uart_header(&serial_fd, &rx_header, &uart_connected,
            &last_heartbeat_time, &stats, sock, &tcp_connected)) {
            continue;
        }

        uint16_t received_size = ntohs(rx_header.payload_size);
        uint32_t received_counter = ntohl(rx_header.counter);

        bool should_send_next = false;

        // uart heartbeat
        if (rx_header.id == P_UART_HEARTBEAT) {
            if (received_size != 0) {
                fprintf(stderr, "Invalid heartbeat payload size: %u\n", received_size);
                continue;
            }

            last_heartbeat_time = get_time_seconds();

            if (!uart_connected) {
                printf("\nUART Connection: CONNECTED\n");
                fflush(stdout);
            }

            uart_connected = true;
        }

        // read uart payload
        else if (rx_header.id == P_DATA) {
            if (received_size > MAX_PAYLOAD_SIZE) {
                fprintf(stderr, "Invalid packet size: %u\n", received_size);
                continue;
            }

            if (!read_uart_usb(&serial_fd, rx_payload, received_size, &uart_connected,
                    &last_heartbeat_time, &stats, sock, &tcp_connected)) {
                continue;
            }

            stats.uart_received_bytes += HEADER_SIZE + received_size;
            stats.packets_received++;
            stats.last_packet_received_time = get_time_seconds();

            stats.last_packet_counter = received_counter;
            stats.payload_size = received_size;

            // check if counter is expected
            uint32_t counter_delta = received_counter - stats.last_received_counter;
            if (counter_delta > 1 && counter_delta < UINT32_C(0x80000000)) {
                stats.lost_packets += counter_delta - 1;
            }
            if (counter_delta != 0 && counter_delta < UINT32_C(0x80000000)) {
                stats.last_received_counter = received_counter;
            }

            // detect corruption
            uint64_t packet_corrupted_bytes = 0;
            uint16_t compare_size = received_size < payload_size ? received_size : payload_size;
            for (uint16_t i = 0; i < compare_size; i++) {
                if (rx_payload[i] != payload[i]) {
                    packet_corrupted_bytes++;
                }
            }

            stats.corrupted_bytes += packet_corrupted_bytes;
            if (packet_corrupted_bytes > 0 || received_size != payload_size) {
                stats.corrupted_packets++;
            }

            // Handle response
            if (received_counter == stats.awaiting_counter && stats.awaiting_response) {
                stats.awaiting_response = false;
                stats.timeout_reported = false;
                should_send_next = true;
            }

            stats.last_packet_received_time = get_time_seconds();
        }
        else {
            fprintf(stderr, "Unknown packet ID: %u\n", rx_header.id);
            continue;
        }

        // print
        print_stats(&stats, tcp_connected, uart_connected, false);

        // forward existing packet
        if (should_send_next) {
            stats.awaiting_counter = next_counter++;

            if (!send_packet(sock, stats.awaiting_counter, payload, payload_size)) {
                fprintf(stderr, "TCP connection lost. Reconnecting...\n");
                tcp_connected = false;

                if (!reconnect_tcp(&sock, &stats, &tcp_connected, stats.awaiting_counter,
                        payload, payload_size, &stats.awaiting_response)) {
                    continue;
                }

                continue;
            }

            stats.tcp_sent_bytes += HEADER_SIZE + payload_size;
            stats.packets_sent++;

            stats.awaiting_response = true;
            stats.timeout_reported = false;
            stats.last_packet_received_time = get_time_seconds();
        }
    }

    shutdown(sock, SHUT_RDWR);
    close(sock);
    if (serial_fd >= 0) close(serial_fd);
    return EXIT_SUCCESS;
}