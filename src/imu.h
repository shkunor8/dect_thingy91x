/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#ifndef IMU_H_
#define IMU_H_

#include <stddef.h>
#include <stdint.h>

/**
 * Callback invoked from the IMU thread when a packet is ready to send.
 *
 * @param data Encoded packet (see imu_packet.h).
 * @param len  Packet length in bytes.
 *
 * @return 0 if the packet was sent, negative errno otherwise.
 */
typedef int (*imu_send_cb_t)(const uint8_t *data, size_t len);

/**
 * Configure the BMI270 and start periodic sampling.
 *
 * @param send_cb   Called with each full packet.
 * @param device_id Identifier placed in every packet header.
 *
 * @return 0 on success, negative errno otherwise.
 */
int imu_start(imu_send_cb_t send_cb, uint32_t device_id);

#endif /* IMU_H_ */
