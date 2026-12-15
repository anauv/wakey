// LilyGO T-2CAN-FD V1.0 pin map (from Xinyuan-LilyGO/T-2Can pin_config.h + schematic)
#pragma once

// CAN B: ESP32-S3 built-in TWAI controller -> isolated transceiver (TD501MCANFD)
#define PIN_TWAI_TX   7
#define PIN_TWAI_RX   6

// CAN A: MCP2518FD on SPI (40 MHz crystal on V1.0) -> isolated transceiver
#define PIN_SPI_SCK   12
#define PIN_SPI_MOSI  11
#define PIN_SPI_MISO  13
#define PIN_MCP_CS    10
#define PIN_MCP_INT   8     // INT#
#define PIN_MCP_INT0  9     // INT0#/GPIO0 (unused)
#define PIN_MCP_INT1  3     // INT1#/GPIO1 via DIP switch (unused, IO3 is a strapping pin)

#define PIN_BOOT      0
