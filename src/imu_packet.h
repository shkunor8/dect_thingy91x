/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

/*
 * IMU streaming packet format, shared by the PT (producer) and FT (consumer).
 *
 * Sent as a single UDP datagram, all fields little-endian:
 *
 *   struct imu_pkt_hdr      (16 bytes)
 *   struct imu_pkt_sample   (12 bytes) x hdr.count
 */

#ifndef IMU_PACKET_H_
#define IMU_PACKET_H_

#include <stdint.h>
#include <zephyr/toolchain.h>

#define IMU_PKT_MAGIC0  'I'
#define IMU_PKT_MAGIC1  'M'
#define IMU_PKT_VERSION 1

/* Upper bound on samples per packet, keeps datagrams well below typical MTU. */
#define IMU_PKT_MAX_SAMPLES 32

struct imu_pkt_hdr {
	uint8_t magic[2];   /* IMU_PKT_MAGIC0, IMU_PKT_MAGIC1 */
	uint8_t version;    /* IMU_PKT_VERSION */
	uint8_t count;      /* Number of samples following the header */
	uint32_t device_id; /* Sender's DECT NR+ long RD ID */
	uint16_t seq;       /* Packet sequence number, wraps */
	uint16_t rate_hz;   /* Sample rate; sample i was taken at t0_ms + i * 1000 / rate_hz */
	uint32_t t0_ms;     /* Sender uptime (ms) of the first sample */
} __packed;

struct imu_pkt_sample {
	int16_t accel_mg[3];    /* Acceleration X/Y/Z in milli-g */
	int16_t gyro_ddps[3];   /* Angular rate X/Y/Z in 0.1 degrees per second */
} __packed;

BUILD_ASSERT(sizeof(struct imu_pkt_hdr) == 16, "Unexpected IMU header size");
BUILD_ASSERT(sizeof(struct imu_pkt_sample) == 12, "Unexpected IMU sample size");

#define IMU_PKT_SIZE(n) (sizeof(struct imu_pkt_hdr) + (n) * sizeof(struct imu_pkt_sample))

#endif /* IMU_PACKET_H_ */
