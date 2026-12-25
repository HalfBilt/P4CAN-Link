#pragma once
// Waveshare ESP32-P4-WIFI6, P4 revision 1.X->3.2, C6/C5 ESP-Hosted over SDIO.
#define CAN_BODY_TX 20
#define CAN_BODY_RX 21
#define CAN_CHASSIS_TX 50
#define CAN_CHASSIS_RX 49
#define CAN_PARTY_TX 26
#define CAN_PARTY_RX 27
#define HOSTED_CLK 18
#define HOSTED_CMD 19
#define HOSTED_D0 14
#define HOSTED_D1 15
#define HOSTED_D2 16
#define HOSTED_D3 17
#define HOSTED_RESET 54
#ifndef P4CAN_HOSTED_C5
//DELETE THIS FOR C5
#define HOSTED_C6_BOOT 6
#endif
