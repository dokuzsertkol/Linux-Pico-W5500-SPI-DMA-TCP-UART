#include <stdio.h>
#include <pico/stdlib.h>
#include <hardware/spi.h>
#include <hardware/uart.h>
#include <hardware/gpio.h>
#include <hardware/dma.h>
#include "../shared/protocol.h"
#include "server.h"

static int dma_rx_channel;
static int dma_tx_channel;

static Header rx_header;
static uint8_t rx_payload[MAX_PAYLOAD_SIZE];
static uint8_t dma_dummy_byte = 0x00;

static volatile bool w5500_interrupt_received = false;

static ServerStats server_stats;

static void w5500_read(uint8_t block, uint16_t address, uint8_t *data, uint16_t length) {
    uint8_t header[3] = {
        address >> 8,
        address & 0xFF,
        (block << 3)
    };

    gpio_put(SPI_CS_PIN, 0);

    spi_write_blocking(SPI_PORT, header, 3);
    spi_read_blocking(SPI_PORT, 0x00, data, length);

    gpio_put(SPI_CS_PIN, 1);
}

static void w5500_write(uint8_t block, uint16_t address, const uint8_t *data, uint16_t length) {
    uint8_t header[3] = {
        address >> 8,
        address & 0xFF,
        (block << 3) | 0x04
    };

    gpio_put(SPI_CS_PIN, 0);

    spi_write_blocking(SPI_PORT, header, 3);
    spi_write_blocking(SPI_PORT, data, length);

    gpio_put(SPI_CS_PIN, 1);
}

static bool w5500_is_present(void) {
    uint8_t version;
    w5500_read(0, VERSIONR, &version, 1);
    return version == 0x04;
}

static bool w5500_network_is_configured(void) {
    uint8_t ip[4];
    w5500_read(0, SIPR, ip, sizeof(ip));

    return ip[0] == 192 && ip[1] == 168 && ip[2] == 9 && ip[3] == 1;
}

static bool reset_and_initialize_w5500(void) {
    gpio_put(W5500_RST_PIN, 0);
    sleep_ms(10);
    gpio_put(W5500_RST_PIN, 1);

    for (uint8_t attempt = 0; attempt < 100; attempt++) {
        if (w5500_is_present()) break;
        
        sleep_ms(10);
    }

    if (!w5500_is_present()) return false;

    const uint8_t mac[6] = {0x02, 0x08, 0x08, 0x10, 0x00, 0x02};
    const uint8_t ip[4] = {192, 168, 9, 1};
    const uint8_t subnet[4] = {255, 255, 255, 0};
    const uint8_t gateway[4] = {0, 0, 0, 0};

    w5500_write(0, SHAR, mac, sizeof(mac));
    w5500_write(0, SIPR, ip, sizeof(ip));
    w5500_write(0, SUBR, subnet, sizeof(subnet));
    w5500_write(0, GAR, gateway, sizeof(gateway));

    return w5500_network_is_configured();
}

static void w5500_gpio_callback(uint gpio, uint32_t events) {
    if (gpio == W5500_INT_PIN) w5500_interrupt_received = true;
}

static uint8_t w5500_read_socket_register(uint16_t address) {
    uint8_t value;
    w5500_read(SOCKET0_REG, address, &value, 1);
    return value;
}

static void w5500_read_dma(uint8_t block, uint16_t address, uint8_t *data, uint16_t length) {
    if (length == 0) return;

    uint8_t header[3] = {
        address >> 8,
        address & 0xFF,
        (block << 3)
    };

    gpio_put(SPI_CS_PIN, 0);
    spi_write_blocking(SPI_PORT, header, 3);

    dma_channel_config rx_config = dma_channel_get_default_config(dma_rx_channel);
    channel_config_set_transfer_data_size(&rx_config, DMA_SIZE_8);
    channel_config_set_read_increment(&rx_config, false);
    channel_config_set_write_increment(&rx_config, true);
    channel_config_set_dreq(&rx_config, spi_get_dreq(SPI_PORT, false));

    dma_channel_config tx_config = dma_channel_get_default_config(dma_tx_channel);
    channel_config_set_transfer_data_size(&tx_config, DMA_SIZE_8);
    channel_config_set_read_increment(&tx_config, false);
    channel_config_set_write_increment(&tx_config, false);
    channel_config_set_dreq(&tx_config, spi_get_dreq(SPI_PORT, true));

    dma_channel_configure(dma_rx_channel, &rx_config, data,
        &spi_get_hw(SPI_PORT)->dr, length, false
    );
    
    dma_channel_configure(dma_tx_channel, &tx_config, &spi_get_hw(SPI_PORT)->dr,
        &dma_dummy_byte, length, false
    );

    dma_start_channel_mask((1u << dma_rx_channel) | (1u << dma_tx_channel));

    dma_channel_wait_for_finish_blocking(dma_rx_channel);
    dma_channel_wait_for_finish_blocking(dma_tx_channel);

    while (spi_is_busy(SPI_PORT)) tight_loop_contents();

    gpio_put(SPI_CS_PIN, 1);
}

static bool tcp_read(uint8_t *buffer, uint16_t length) {
    uint16_t received = 0;

    while (received < length) {
        if (w5500_read_socket_register(SN_SR) != SOCK_ESTABLISHED) return false;

        uint8_t data[2];
        w5500_read(SOCKET0_REG, SN_RX_RSR, data, 2);

        uint16_t available = ((uint16_t)data[0] << 8) | data[1];
        if (available == 0) {
            tight_loop_contents();
            continue;
        }

        uint16_t remaining = length - received;
        uint16_t to_read = available < remaining ? available : remaining;

        w5500_read(SOCKET0_REG, SN_RX_RD, data, 2);
        uint16_t rd = ((uint16_t)data[0] << 8) | data[1];

        uint16_t copied = 0;

        while (copied < to_read) {
            uint16_t offset = rd & (RX_BUFFER_SIZE - 1);
            uint16_t bytes_to_end = RX_BUFFER_SIZE - offset;

            uint16_t part = to_read - copied;
            if (part > bytes_to_end) part = bytes_to_end;

            w5500_read_dma(SOCKET0_RX, offset, buffer + received + copied, part);

            rd += part;
            copied += part;
        }

        data[0] = rd >> 8;
        data[1] = rd & 0xFF;

        w5500_write(SOCKET0_REG, SN_RX_RD, data, 2);

        uint8_t command = CMD_RECV;
        w5500_write(SOCKET0_REG, SN_CR, &command, 1);

        while (w5500_read_socket_register(SN_CR) != 0) tight_loop_contents();

        received += to_read;
    }

    return true;
}

static void send_uart_heartbeat(void) {
    Header heartbeat = {
        .magic = { MAGIC_BYTE_1, MAGIC_BYTE_2 },
        .id = P_UART_HEARTBEAT,
        .payload_size = 0,
        .counter = 0
    };

    uart_write_blocking(UART_ID, (const uint8_t *)&heartbeat, HEADER_SIZE);
}

static bool receive_and_forward_packet(void) {
    Packet packet;
    if (!tcp_read((uint8_t *)&packet, HEADER_SIZE)) return false;

    server_stats.tcp_received_bytes += HEADER_SIZE;

    uint8_t *header_bytes = (uint8_t *)&packet;

    if (header_bytes[0] != MAGIC_BYTE_1 || header_bytes[1] != MAGIC_BYTE_2) {
        server_stats.invalid_packets++;
        printf("Invalid TCP magic bytes!\n");
        return false;
    }

    uint16_t payload_size = ((uint16_t)header_bytes[3] << 8) | header_bytes[4];

    uint32_t packet_counter = ((uint32_t)header_bytes[5] << 24) | ((uint32_t)header_bytes[6] << 16)
                                | ((uint32_t)header_bytes[7] << 8) | header_bytes[8];

    if (packet.header.id != P_DATA || payload_size > MAX_PAYLOAD_SIZE) {
        server_stats.invalid_packets++;
        return false;
    }

    if (!tcp_read((uint8_t *)&packet + HEADER_SIZE, payload_size)) return false;

    server_stats.tcp_received_bytes += payload_size;
    server_stats.packets_received++;

    uart_write_blocking(UART_ID, (uint8_t *)&packet, HEADER_SIZE + payload_size);

    server_stats.uart_sent_bytes += HEADER_SIZE + payload_size;
    server_stats.packets_forwarded++;
    server_stats.last_packet_counter = packet_counter;
    server_stats.payload_size = payload_size;

    return true;
}

static bool wait_for_socket_command(void) {
    absolute_time_t deadline = make_timeout_time_ms(1000);
    while (!time_reached(deadline)) {
        if (!w5500_is_present()) return false;
        
        if (w5500_read_socket_register(SN_CR) == 0) return true;
        
        tight_loop_contents();
    }

    return false;
}

static void handle_w5500_interrupts(void) {
    while (gpio_get(W5500_INT_PIN) == 0) {
        uint8_t interrupt_status = w5500_read_socket_register(SN_IR);

        uint8_t socket_status = w5500_read_socket_register(SN_SR);

        if (socket_status == SOCK_ESTABLISHED) {
            uint8_t data[2];

            while (true) {
                w5500_read(SOCKET0_REG, SN_RX_RSR, data, 2);

                uint16_t rx_size = ((uint16_t)data[0] << 8) | data[1];
                if (rx_size < HEADER_SIZE || !receive_and_forward_packet()) break;
            }
        }
        else if (socket_status == SOCK_CLOSE_WAIT) {
            uint8_t command = CMD_CLOSE;
            w5500_write(SOCKET0_REG, SN_CR, &command, 1);
            wait_for_socket_command();
        }

        if (interrupt_status != 0) {
            w5500_write(SOCKET0_REG, SN_IR, &interrupt_status, 1);   
        }
        else break;
    }
}

static bool start_tcp_server(void) {
    if (!w5500_is_present()) return false;

    uint8_t command = CMD_CLOSE;
    w5500_write(SOCKET0_REG, SN_CR, &command, 1);
    if (!wait_for_socket_command()) return false;

    uint8_t value = 0xFF;
    w5500_write(SOCKET0_REG, SN_IR, &value, 1);

    value = 0x01;
    w5500_write(SOCKET0_REG, SN_MR, &value, 1);

    uint8_t data[2] = {
        TCP_PORT >> 8,
        TCP_PORT & 0xFF
    };
    w5500_write(SOCKET0_REG, SN_PORT, data, 2);

    value = 0x02;
    w5500_write(SOCKET0_REG, SN_RXBUF_SIZE, &value, 1);
    w5500_write(SOCKET0_REG, SN_TXBUF_SIZE, &value, 1);

    value = INT_CON | INT_DISCON | INT_RECV | INT_TIMEOUT;
    w5500_write(SOCKET0_REG, SN_IMR, &value, 1);

    uint8_t socket_mask = 0x01;
    w5500_write(0, SIMR, &socket_mask, 1);

    command = CMD_OPEN;
    w5500_write(SOCKET0_REG, SN_CR, &command, 1);
    if (!wait_for_socket_command()) return false;

    if (w5500_read_socket_register(SN_SR) != SOCK_INIT) {
        return false;
    }

    command = CMD_LISTEN;
    w5500_write(SOCKET0_REG, SN_CR, &command, 1);
    if (!wait_for_socket_command()) return false;

    return w5500_read_socket_register(SN_SR) == SOCK_LISTEN;
}

static bool w5500_ethernet_link_is_up(void) {
    if (!w5500_is_present()) return false;

    uint8_t phy_status;
    w5500_read(0, PHYCFGR, &phy_status, 1);
    return (phy_status & 0x01) != 0;
}

static void print_server_stats(bool tcp_connected, bool ethernet_link_up) {
    uint32_t now = to_ms_since_boot(get_absolute_time());
    uint32_t elapsed_ms = now - server_stats.last_stats_time;

    if (elapsed_ms < 250) return;

    uint64_t tcp_interval = server_stats.tcp_received_bytes - server_stats.previous_tcp_received_bytes;
    uint64_t uart_interval = server_stats.uart_sent_bytes - server_stats.previous_uart_sent_bytes;

    server_stats.tcp_received_kbps = (tcp_interval * 8000.0f) / (elapsed_ms * 1000.0f);
    server_stats.uart_sent_kbps = (uart_interval * 8000.0f) / (elapsed_ms * 1000.0f);

    server_stats.previous_tcp_received_bytes = server_stats.tcp_received_bytes;
    server_stats.previous_uart_sent_bytes = server_stats.uart_sent_bytes;
    server_stats.last_stats_time = now;

    printf(
        "\033[2J\033[H"
        "PICO SERVER\n"
        "==============================\n"
        "TCP Received:  %.3f MB | %.3f Kbps\n"
        "UART Sent:     %.3f MB | %.3f Kbps\n\n"
        "Packets Received:  %llu\n"
        "Packets Forwarded: %llu\n"
        "Invalid Packets:   %llu\n\n"
        "Last Forwarded Packet\n"
        "  Counter: %lu\n"
        "  Payload: %u bytes\n\n"
        "Ethernet Link: %s\n"
        "TCP Connection: %s\n"
        "==============================\n",
        server_stats.tcp_received_bytes / 1000000.0f,
        server_stats.tcp_received_kbps,
        server_stats.uart_sent_bytes / 1000000.0f,
        server_stats.uart_sent_kbps,
        (unsigned long long)server_stats.packets_received,
        (unsigned long long)server_stats.packets_forwarded,
        (unsigned long long)server_stats.invalid_packets,
        (unsigned long)server_stats.last_packet_counter,
        server_stats.payload_size,
        ethernet_link_up ? "UP" : "DOWN",
        tcp_connected ? "CONNECTED" : "DISCONNECTED"
    );
}

int main(void) {
    stdio_init_all();
    sleep_ms(5000);

    printf("Pico debug started!\n");

    // uart init (usb)
    uart_init(UART_ID, UART_BAUDRATE);
    gpio_set_function(UART_TX_PIN, GPIO_FUNC_UART);

    // w5500 init (eth)
    spi_init(SPI_PORT, SPI_BAUDRATE);

    gpio_set_function(SPI_TX_PIN, GPIO_FUNC_SPI);
    gpio_set_function(SPI_RX_PIN, GPIO_FUNC_SPI);
    gpio_set_function(SPI_SCK_PIN, GPIO_FUNC_SPI);

    dma_rx_channel = dma_claim_unused_channel(true);
    dma_tx_channel = dma_claim_unused_channel(true);

    gpio_init(SPI_CS_PIN);
    gpio_set_dir(SPI_CS_PIN, GPIO_OUT);
    gpio_put(SPI_CS_PIN, 1);

    gpio_init(W5500_RST_PIN);
    gpio_set_dir(W5500_RST_PIN, GPIO_OUT);

    if (!reset_and_initialize_w5500()) {
        printf("W5500 initialization failed!\n");
    }

    gpio_init(W5500_INT_PIN);
    gpio_set_dir(W5500_INT_PIN, GPIO_IN);
    gpio_pull_up(W5500_INT_PIN);

    gpio_set_irq_enabled_with_callback(W5500_INT_PIN, GPIO_IRQ_EDGE_FALL, true, &w5500_gpio_callback);

    while (true) {
        if (w5500_is_present() && w5500_network_is_configured() && start_tcp_server()) break;

        printf("W5500 not ready; resetting and retrying.\n");
        reset_and_initialize_w5500();
        sleep_ms(1000);
    }

    uint32_t last_heartbeat = to_ms_since_boot(get_absolute_time());
    uint32_t last_network_check = last_heartbeat;
    server_stats.last_stats_time = last_heartbeat;

    while (true) {
        if (w5500_interrupt_received || gpio_get(W5500_INT_PIN) == 0) {
            w5500_interrupt_received = false;
            handle_w5500_interrupts();
        }

        uint32_t now = to_ms_since_boot(get_absolute_time());

        if ((uint32_t)(now - last_heartbeat) >= UART_HEARTBEAT_INTERVAL_MS) {
            send_uart_heartbeat();
            last_heartbeat = now;
        }

        if ((uint32_t)(now - last_network_check) >= 1000) {
            last_network_check = now;

            if (!w5500_is_present() || !w5500_network_is_configured()) {
                printf("W5500 unavailable or configuration lost.\n");

                if (reset_and_initialize_w5500() && start_tcp_server()) {
                    printf("W5500 recovered.\n");
                }
            } else {
                uint8_t socket_status = w5500_read_socket_register(SN_SR);
                bool ethernet_link_up = w5500_ethernet_link_is_up();
                if ((!ethernet_link_up && socket_status == SOCK_ESTABLISHED) ||
                    (ethernet_link_up && socket_status != SOCK_LISTEN &&
                     socket_status != SOCK_ESTABLISHED)) {
                    if (!start_tcp_server()) {
                        printf("Ethernet link %s, socket state 0x%02X; listener restart failed.\n", ethernet_link_up ? "up" : "down", socket_status);
                    }
                    else {
                        printf("W5500 listener restarted after Ethernet link %s (socket state 0x%02X).\n", ethernet_link_up ? "up" : "down", socket_status);
                    }
                }
            }
        }

        bool ethernet_link_up = w5500_ethernet_link_is_up();
        bool tcp_connected = ethernet_link_up && w5500_read_socket_register(SN_SR) == SOCK_ESTABLISHED;
        print_server_stats(tcp_connected, ethernet_link_up);

        tight_loop_contents();
    }
    return 0;
}