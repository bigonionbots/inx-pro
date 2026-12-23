// BTstack configuration for Inx's game mode on the Metalio (ESP32-S31): a Bluetooth gamepad host
// (Bluepad32), Classic and LE. Based on BTstack's port/esp32 config and Bluepad32's Pico W config,
// without audio, mesh or RFCOMM.

#ifndef BTSTACK_CONFIG_H
#define BTSTACK_CONFIG_H

// Port related features
#define HAVE_ASSERT
#define HAVE_EMBEDDED_TIME_MS
#define HAVE_FREERTOS_INCLUDE_PREFIX
#define HAVE_FREERTOS_TASK_NOTIFICATIONS
// Pools come from the heap, so nothing is reserved in internal RAM on a normal (reader) boot.
#define HAVE_MALLOC

#define ENABLE_CLASSIC
#define ENABLE_BLE

// Logging (to the serial console through hci_dump, packets off).
#define ENABLE_LOG_ERROR
#define ENABLE_PRINTF_HEXDUMP

// LE (for gamepads that only do LE)
#define ENABLE_GATT_CLIENT_PAIRING
#define ENABLE_LE_CENTRAL
#define ENABLE_LE_PERIPHERAL
#define ENABLE_LE_DATA_LENGTH_EXTENSION
#define ENABLE_LE_PRIVACY_ADDRESS_RESOLUTION
#define ENABLE_LE_SECURE_CONNECTIONS
#define ENABLE_MICRO_ECC_FOR_LE_SECURE_CONNECTIONS
#define ENABLE_CROSS_TRANSPORT_KEY_DERIVATION

// Buffers
#define HCI_OUTGOING_PRE_BUFFER_SIZE 4
#define HCI_ACL_PAYLOAD_SIZE (1691 + 4)
#define HCI_ACL_CHUNK_SIZE_ALIGNMENT 4

// No ENABLE_HCI_CONTROLLER_TO_HOST_FLOW_CONTROL: the S31 controller rejects Host Buffer Size (0x11).
#define HCI_HOST_ACL_PACKET_LEN 1024
#define HCI_HOST_ACL_PACKET_NUM 4
#define HCI_HOST_SCO_PACKET_LEN 0
#define HCI_HOST_SCO_PACKET_NUM 0

#define HCI_RESET_RESEND_TIMEOUT_MS 1000

// Bonds, kept in NVS (port/esp32/btstack_tlv_esp32.c)
#define NVM_NUM_LINK_KEYS 8
#define NVM_NUM_DEVICE_DB_ENTRIES 8
#define MAX_NR_LE_DEVICE_DB_ENTRIES 8
#define MAX_ATT_DB_SIZE 512

#endif  // BTSTACK_CONFIG_H
