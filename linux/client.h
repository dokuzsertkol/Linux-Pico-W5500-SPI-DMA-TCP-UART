#ifndef CLIENT_H
#define CLIENT_H

#include <stdbool.h>
#include <stdint.h>

#define SERVER_IP       "192.168.9.1"
#define SERVER_PORT     5000

#define SERIAL_DEVICE   "/dev/ttyUSB0"
#define SERIAL_BAUDRATE B115200

#define RECONNECT_DELAY 1
#define SERIAL_TIMEOUT  5000

#define UART_HEARTBEAT_TIMEOUT_MS 3000
#define TCP_CONNECT_TIMEOUT_MS    3000
#define PACKET_TIMEOUT_MS         10000


typedef struct {
    uint64_t tcp_sent_bytes;
    uint64_t uart_received_bytes;

    uint64_t packets_sent;
    uint64_t packets_received;

    uint64_t lost_packets;
    uint64_t timed_out_packets;
    uint64_t corrupted_packets;
    uint64_t corrupted_bytes;

    uint64_t previous_tcp_bytes;
    uint64_t previous_uart_bytes;

    double last_stats_time;
    double tcp_sent_kbps;
    double uart_received_kbps;

    uint32_t last_packet_counter;
    uint32_t last_received_counter;
    uint32_t awaiting_counter;
    double last_packet_received_time;
    bool awaiting_response;
    bool timeout_reported;
    uint16_t payload_size;
} Stats;

#endif