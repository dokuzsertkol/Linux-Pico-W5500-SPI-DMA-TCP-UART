# Ethernet-to-UART Communication System

A cross-platform communication system that bridges a Linux host and an embedded Raspberry Pi Pico through Ethernet and UART:

- A Linux client establishes and maintains a TCP connection with a Pico-based W5500 server.
- The Pico receives packets over Ethernet, validates them, and forwards them through UART.
- The Linux client reads the returned packets, tracks counters and payload integrity, and presents live connection and throughput information.

The project combines embedded firmware development, Linux socket and serial programming, network protocol design, hardware integration, and real-time monitoring.

## Architecture

```text
     Linux host                                          Raspberry Pi Pico
┌──────────────────┐       TCP/IP              SPI    ┌──────────────────┐
│client application│ ────────────────> W5500 ───────> │server application│
│                  │ 192.168.9.1:5000                 │                  │
│                  │                         UART     │                  │
│   /dev/ttyUSB0   │ <─────────  CP2102 <───────────  │ UART TX (GP0)    │
└──────────────────┘     USB             115200 baud  └──────────────────┘
```

The Linux application opens a TCP connection to the Pico and `/dev/ttyUSB0` for serial communication. It sends 100-byte data packets and waits for the matching counter to return over UART.

The Pico uses SPI DMA to read packets from the W5500 receive buffer, validates the shared packet header, and forwards the complete packet to UART. Heartbeat and recovery mechanisms keep both data paths observable and resilient.

## Project Capabilities

- Implements a custom binary packet protocol for reliable cross-platform communication.
- Manages W5500 Ethernet hardware directly through SPI, GPIO, interrupt, and socket registers.
- Uses Raspberry Pi Pico DMA for efficient W5500 receive-buffer transfers.
- Bridges Ethernet data to UART without using an intermediary operating system or protocol service.
- Detects packet loss, retransmission requirements, timeouts, payload corruption, and connection failures.
- Automatically reconnects the TCP and serial interfaces when connections are interrupted.
- Displays real-time throughput, packet, and connection statistics in terminal dashboards.
- Uses CMake for reproducible builds on both Linux and the Pico SDK toolchain.

## Repository Layout

```text
linux/
  client.c       Linux TCP client and USB/UART packet loop
  client.h       Client settings, thresholds, and statistics
pico/
  server.c       Pico W5500 TCP server and UART forwarder
  server.h       Pico pins, network settings, and registers
shared/
  protocol.h     Packet header and payload definitions
build-linux/     Existing Linux build output (if present)
build-pico/      Existing Pico build output (if present)
```

Build directories are generated locally and are ignored by Git.

## Packet Protocol

All packets use the structure defined in `shared/protocol.h`:

```c
typedef struct __attribute__((packed)) {
    uint8_t magic[2];       // 0xFA, 0xCE
    uint8_t id;             // P_DATA or P_UART_HEARTBEAT
    uint16_t payload_size;
    uint32_t counter;
} Header;
```

A data packet is `HEADER_SIZE + payload_size` bytes.

- `P_DATA = 0`: application data to forward over UART.
- `P_UART_HEARTBEAT = 1`: heartbeat sent by the Pico every second.
- Maximum payload size: 1024 bytes.
- Header magic bytes: `0xFA 0xCE`.
- The Linux client sends a fixed 100-byte payload containing `X`.
- Counters are incremented for retransmission and response tracking.

The Linux client identifies packet loss by gaps in received counters, handles response timeouts, and compares returned payload bytes to detect corruption.

## Hardware

### W5500 Connections

The Pico communicates with the W5500 through SPI0:

| Pico GPIO | W5500 / function |
| --------- | ---------------- |
| GP16      | MISO / RX        |
| GP17      | CS               |
| GP18      | SCK              |
| GP19      | MOSI / TX        |
| GP20      | Reset            |
| GP21      | Interrupt        |

Also connect W5500 power, ground, and an Ethernet cable. Consult your W5500 module's pinout for its `3V3`, `GND`, and voltage requirements.

### UART Connection

| Pico           | Linux/USB-UART device |
| -------------- | --------------------- |
| GP0 (UART0 TX) | RX                    |
| GND            | GND                   |

| Setting       | Value          |
| ------------- | -------------- |
| Baud rate     | 115200         |
| Data bits     | 8              |
| Parity        | None           |
| Stop bits     | 1              |
| Serial device | `/dev/ttyUSB0` |

The Pico sends UART heartbeats once per second. The Linux client considers the UART connection unavailable after three seconds without a heartbeat.

## Network Configuration

The Pico configures the W5500 directly:

| Setting     | Value               |
| ----------- | ------------------- |
| MAC         | `02:08:08:10:00:02` |
| IP address  | `192.168.9.1`       |
| Subnet mask | `255.255.255.0`     |
| Gateway     | `0.0.0.0`           |
| TCP port    | `5000`              |

Configure the Linux network interface with an address in the `192.168.9.0/24` subnet, for example `192.168.9.10`, and keep the Pico address as `192.168.9.1`.

The Linux client has 192.168.9.1 and port 5000 defined in `linux/client.h`.

## Building

### Linux Client

Requirements:

- A C compiler
- CMake 3.16 or newer
- Linux TCP and POSIX terminal APIs

```bash
cd linux
mkdir -p ../build-linux
cd ../build-linux
cmake ../linux
cmake --build .
```

The executable is `build-linux/client`.

### Pico Server

Requirements:

- Raspberry Pi Pico C/C++ SDK
- CMake 3.13 or newer
- A Pico-compatible ARM cross compiler
- `PICO_SDK_PATH` set to the SDK installation

For example:

```bash
export PICO_SDK_PATH=/path/to/pico-sdk
mkdir -p build-pico
cd build-pico
cmake ../pico
cmake --build .
```

The build produces the Pico firmware, normally `pico.uf2`, in `build-pico/`.

## Running

1. Flash `pico.uf2` to the Pico.
2. Connect and power the W5500.
3. Connect GP0/GND to a USB-UART adapter and plug it into the Linux host.
4. Set the Linux Ethernet interface address, for example:

   ```bash
   sudo ip addr add 192.168.9.10/24 dev eth0
   ```

   Use the actual interface name instead of `eth0` if needed.

5. Ensure `/dev/ttyUSB0` is accessible:

   ```bash
   sudo usermod -aG dialout "$USER"
   # Log out and back in, or use sudo for a one-time session
   ```

6. Start the client:

   ```bash
   ./build-linux/client
   ```

The client reconnects to TCP automatically and retries opening the UART device.

## Dashboard

Both programs print terminal dashboards.

The Pico dashboard shows:

- TCP bytes received and approximate receive throughput
- UART bytes sent and approximate transmit throughput
- Packets received and forwarded
- Invalid packet count
- Last packet counter and payload size
- Ethernet link and TCP connection state

The Linux dashboard shows:

- Success rate
- TCP sent and UART received throughput
- Sent, received, lost, timed-out, corrupted, and pending packets
- Last packet counter and payload size
- TCP and UART connection states

## Configuration Notes

Network and timeout settings are defined in:

- `pico/server.h`: Pico pins, SPI settings, W5500 address, TCP port, and heartbeat interval
- `linux/client.h`: server address, serial device, retries, and timeout thresholds
- `shared/protocol.h`: packet IDs and maximum payload size

## Troubleshooting

- **Pico does not connect**: verify W5500 wiring, reset/interrupt GPIOs, power, Ethernet cable, and SPI mode.
- **No TCP connection**: confirm the Linux interface is on `192.168.9.0/24` and can reach `192.168.9.1`.
- **No UART packets**: verify GP0, GND, `/dev/ttyUSB0`, baud rate, and USB-UART adapter permissions.
- **High corruption count**: check UART voltage levels, grounding, cable quality, and baud-rate stability.
- **Frequent retransmissions**: check TCP link stability, W5500 interrupt handling, UART forwarding, and timeout values.
