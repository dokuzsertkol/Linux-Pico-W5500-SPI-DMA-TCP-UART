#ifndef PROTOCOL_H
#define PROTOCOL_H

#include <stdint.h>

#define MAX_PAYLOAD_SIZE 1024
#define HEADER_SIZE sizeof(Header)

#define MAGIC_BYTE_1 0xFA
#define MAGIC_BYTE_2 0xCE
#define MAGIC_SIZE 2

typedef enum {
    P_DATA = 0,
    P_UART_HEARTBEAT,
} PacketID;

typedef struct __attribute__((packed)) {
    uint8_t magic[MAGIC_SIZE];
    uint8_t id;
    uint16_t payload_size;
    uint32_t counter;
} Header;


typedef struct __attribute__((packed)) {
    Header header;
    uint8_t payload[MAX_PAYLOAD_SIZE];
} Packet;

#endif
