/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef EAS_SUBSYS_BT_HCI_RPMSG_H
#define EAS_SUBSYS_BT_HCI_RPMSG_H

#ifdef __cplusplus
extern "C" {
#endif

/** RPMsg endpoint name the network-core hci_ipc firmware announces
 * (zephyr,bt-hci-ipc binding default, hardcoded in the sample). */
#define BT_RCI_EPT_NAME "nrf_bt_hci"

#ifdef __cplusplus
}
#endif

#endif /* EAS_SUBSYS_BT_HCI_RPMSG_H */
