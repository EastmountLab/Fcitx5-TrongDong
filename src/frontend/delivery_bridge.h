/* SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef TD_DELIVERY_BRIDGE_H
#define TD_DELIVERY_BRIDGE_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct TdDeliveryBridge TdDeliveryBridge;
typedef void (*TdDeliveryDone)(void* user, int result);
TdDeliveryBridge* td_delivery_bridge_new(void);
void td_delivery_bridge_free(TdDeliveryBridge*);
void td_delivery_bridge_start(TdDeliveryBridge*);
void td_delivery_bridge_set_active(TdDeliveryBridge*, int active);
uint64_t td_delivery_bridge_focus_generation(TdDeliveryBridge*);
uint64_t td_delivery_bridge_next_request(TdDeliveryBridge*);
int td_delivery_bridge_submit_ebpf(TdDeliveryBridge*, uint64_t request, uint32_t erase,
                                   const char* text, size_t len, TdDeliveryDone, void* user,
                                   uint64_t focus_generation);
void td_delivery_bridge_cancel(TdDeliveryBridge*, uint64_t request);
void td_delivery_bridge_set_codec_policy(TdDeliveryBridge*, uint8_t default_codec);
int td_delivery_bridge_submit_uinput(TdDeliveryBridge*, uint32_t erase, const char* text,
                                     size_t len, uint8_t codec);
#ifdef __cplusplus
}
#endif
#endif
