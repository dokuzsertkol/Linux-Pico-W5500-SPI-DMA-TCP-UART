#ifndef SERVER_H
#define SERVER_H

#include <stdint.h>

#define TCP_PORT 5000

#define UART_ID         uart0
#define UART_BAUDRATE   115200
#define UART_TX_PIN     0

#define SPI_PORT        spi0
#define SPI_BAUDRATE    1000000

#define SPI_RX_PIN  16
#define SPI_CS_PIN  17
#define SPI_SCK_PIN 18
#define SPI_TX_PIN  19
#define W5500_RST_PIN 20
#define W5500_INT_PIN 21

#define SOCKET0_REG  1
#define SOCKET0_RX   3

#define RX_BUFFER_SIZE 2048

// common registers
#define GAR   0x0001
#define SUBR  0x0005
#define SHAR  0x0009
#define SIPR  0x000F

// socket 0 registers
#define SN_MR           0x0000
#define SN_CR           0x0001
#define SN_IR           0x0002
#define SN_SR           0x0003
#define SN_PORT         0x0004
#define SN_RXBUF_SIZE   0x001E
#define SN_TXBUF_SIZE   0x001F
#define SN_RX_RSR       0x0026
#define SN_RX_RD        0x0028

// socket commands
#define CMD_OPEN    0x01
#define CMD_LISTEN  0x02
#define CMD_CLOSE   0x10
#define CMD_RECV    0x40

// socket states
#define SOCK_CLOSED       0x00
#define SOCK_INIT         0x13
#define SOCK_LISTEN       0x14
#define SOCK_ESTABLISHED  0x17
#define SOCK_CLOSE_WAIT   0x1C

#define SN_IMR  0x002C
#define SIMR    0x0018

// socket interrupt bits
#define INT_CON     0x01
#define INT_DISCON  0x02
#define INT_RECV    0x04
#define INT_TIMEOUT 0x08

#define UART_HEARTBEAT_INTERVAL_MS 1000

#define PHYCFGR 0x002E
#define VERSIONR 0x0039

typedef struct {
    uint64_t tcp_received_bytes;
    uint64_t uart_sent_bytes;
    uint64_t packets_received;
    uint64_t packets_forwarded;
    uint64_t invalid_packets;

    uint64_t previous_tcp_received_bytes;
    uint64_t previous_uart_sent_bytes;

    uint32_t last_stats_time;
    float tcp_received_kbps;
    float uart_sent_kbps;

    uint32_t last_packet_counter;
    uint16_t payload_size;
} ServerStats;

#endif