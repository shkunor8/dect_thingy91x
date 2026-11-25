/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

/*
 * BMI270 sampling and packetizing for IMU streaming (PT side).
 *
 * A periodic timer paces sampling at CONFIG_HELLO_DECT_IMU_SAMPLE_RATE_HZ. Each sample is
 * converted to fixed-point (mg, 0.1 dps) and collected into a batch of
 * CONFIG_HELLO_DECT_IMU_SAMPLES_PER_PACKET samples, which is handed to the send callback.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>

#include "imu.h"
#include "imu_packet.h"

LOG_MODULE_REGISTER(hello_dect_imu, CONFIG_HELLO_DECT_MAC_LOG_LEVEL);

#define IMU_NODE DT_NODELABEL(accelerometer_hp)

BUILD_ASSERT(DT_NODE_HAS_STATUS(IMU_NODE, okay),
	     "accelerometer_hp (BMI270) must be enabled in devicetree");
BUILD_ASSERT(CONFIG_HELLO_DECT_IMU_SAMPLES_PER_PACKET <= IMU_PKT_MAX_SAMPLES,
	     "Too many samples per packet");

/* Sensor ODR runs at twice the read rate so every read sees a fresh sample. */
#define IMU_ODR_HZ (2 * CONFIG_HELLO_DECT_IMU_SAMPLE_RATE_HZ)

/* Full-scale ranges. The BMI270 driver takes these in g and dps. */
#define IMU_ACCEL_RANGE_G   4
#define IMU_GYRO_RANGE_DPS  500

/* The send callback runs the UDP/IPv6/DECT TX path in this thread's context. */
#define IMU_THREAD_STACK_SIZE CONFIG_HELLO_DECT_IMU_THREAD_STACK_SIZE
#define IMU_THREAD_PRIORITY   5

static const struct device *const imu_dev = DEVICE_DT_GET(IMU_NODE);

static imu_send_cb_t send_cb;
static uint32_t imu_device_id;

static K_SEM_DEFINE(sample_sem, 0, 1);
static struct k_timer sample_timer;

static K_THREAD_STACK_DEFINE(imu_stack, IMU_THREAD_STACK_SIZE);
static struct k_thread imu_thread;

static uint8_t pkt_buf[IMU_PKT_SIZE(CONFIG_HELLO_DECT_IMU_SAMPLES_PER_PACKET)];

static void sample_timer_handler(struct k_timer *timer)
{
	ARG_UNUSED(timer);
	k_sem_give(&sample_sem);
}

/* m/s^2 (sensor_value) -> milli-g */
static int16_t accel_to_mg(const struct sensor_value *val)
{
	int64_t micro_ms2 = sensor_value_to_micro(val);

	return (int16_t)CLAMP(micro_ms2 * 1000 / SENSOR_G, INT16_MIN, INT16_MAX);
}

/* rad/s (sensor_value) -> 0.1 degrees per second */
static int16_t gyro_to_ddps(const struct sensor_value *val)
{
	int64_t micro_rad = sensor_value_to_micro(val);

	/* 1 rad = 572.9578 x 0.1 deg */
	return (int16_t)CLAMP(micro_rad * 5729578LL / 10000000000LL, INT16_MIN, INT16_MAX);
}

static int imu_configure(void)
{
	struct sensor_value val;
	int err;

	if (!device_is_ready(imu_dev)) {
		LOG_ERR("BMI270 device not ready");
		return -ENODEV;
	}

	val = (struct sensor_value){ .val1 = IMU_ACCEL_RANGE_G };
	err = sensor_attr_set(imu_dev, SENSOR_CHAN_ACCEL_XYZ, SENSOR_ATTR_FULL_SCALE, &val);
	if (err) {
		LOG_ERR("Failed to set accel range: %d", err);
		return err;
	}

	val = (struct sensor_value){ .val1 = IMU_GYRO_RANGE_DPS };
	err = sensor_attr_set(imu_dev, SENSOR_CHAN_GYRO_XYZ, SENSOR_ATTR_FULL_SCALE, &val);
	if (err) {
		LOG_ERR("Failed to set gyro range: %d", err);
		return err;
	}

	/* Setting a non-zero ODR also powers up the respective sensor. */
	val = (struct sensor_value){ .val1 = IMU_ODR_HZ };
	err = sensor_attr_set(imu_dev, SENSOR_CHAN_ACCEL_XYZ, SENSOR_ATTR_SAMPLING_FREQUENCY, &val);
	if (err) {
		LOG_ERR("Failed to set accel ODR: %d", err);
		return err;
	}

	err = sensor_attr_set(imu_dev, SENSOR_CHAN_GYRO_XYZ, SENSOR_ATTR_SAMPLING_FREQUENCY, &val);
	if (err) {
		LOG_ERR("Failed to set gyro ODR: %d", err);
		return err;
	}

	return 0;
}

static int imu_read_sample(struct imu_pkt_sample *sample)
{
	struct sensor_value accel[3];
	struct sensor_value gyro[3];
	int err;

	err = sensor_sample_fetch(imu_dev);
	if (err) {
		return err;
	}

	err = sensor_channel_get(imu_dev, SENSOR_CHAN_ACCEL_XYZ, accel);
	if (err) {
		return err;
	}

	err = sensor_channel_get(imu_dev, SENSOR_CHAN_GYRO_XYZ, gyro);
	if (err) {
		return err;
	}

	for (int i = 0; i < 3; i++) {
		sample->accel_mg[i] = sys_cpu_to_le16(accel_to_mg(&accel[i]));
		sample->gyro_ddps[i] = sys_cpu_to_le16(gyro_to_ddps(&gyro[i]));
	}

	return 0;
}

static void imu_thread_fn(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	struct imu_pkt_hdr *hdr = (struct imu_pkt_hdr *)pkt_buf;
	struct imu_pkt_sample *samples = (struct imu_pkt_sample *)(pkt_buf + sizeof(*hdr));
	uint16_t seq = 0;
	uint8_t count = 0;
	uint32_t sent = 0;
	uint32_t dropped = 0;
	uint32_t t0_ms = 0;
	int err;

	while (1) {
		k_sem_take(&sample_sem, K_FOREVER);

		if (count == 0) {
			t0_ms = k_uptime_get_32();
		}

		err = imu_read_sample(&samples[count]);
		if (err) {
			LOG_WRN("IMU read failed: %d", err);
			continue;
		}

		if (++count < CONFIG_HELLO_DECT_IMU_SAMPLES_PER_PACKET) {
			continue;
		}

		hdr->magic[0] = IMU_PKT_MAGIC0;
		hdr->magic[1] = IMU_PKT_MAGIC1;
		hdr->version = IMU_PKT_VERSION;
		hdr->count = count;
		hdr->device_id = sys_cpu_to_le32(imu_device_id);
		hdr->seq = sys_cpu_to_le16(seq++);
		hdr->rate_hz = sys_cpu_to_le16(CONFIG_HELLO_DECT_IMU_SAMPLE_RATE_HZ);
		hdr->t0_ms = sys_cpu_to_le32(t0_ms);

		err = send_cb(pkt_buf, IMU_PKT_SIZE(count));
		if (err) {
			dropped++;
		} else {
			sent++;
		}
		count = 0;

		/* Periodic status, roughly every 10 seconds of data. */
		if (((sent + dropped) % (10 * CONFIG_HELLO_DECT_IMU_SAMPLE_RATE_HZ /
					 CONFIG_HELLO_DECT_IMU_SAMPLES_PER_PACKET)) == 0) {
			LOG_INF("IMU packets sent: %u, not sent: %u", sent, dropped);
		}
	}
}

int imu_start(imu_send_cb_t cb, uint32_t device_id)
{
	int err;

	if (cb == NULL) {
		return -EINVAL;
	}

	err = imu_configure();
	if (err) {
		return err;
	}

	send_cb = cb;
	imu_device_id = device_id;

	k_thread_create(&imu_thread, imu_stack, K_THREAD_STACK_SIZEOF(imu_stack),
			imu_thread_fn, NULL, NULL, NULL,
			IMU_THREAD_PRIORITY, 0, K_NO_WAIT);
	k_thread_name_set(&imu_thread, "imu");

	k_timer_init(&sample_timer, sample_timer_handler, NULL);
	k_timer_start(&sample_timer, K_MSEC(1000 / CONFIG_HELLO_DECT_IMU_SAMPLE_RATE_HZ),
		      K_MSEC(1000 / CONFIG_HELLO_DECT_IMU_SAMPLE_RATE_HZ));

	LOG_INF("IMU streaming started: %d Hz, %d samples/packet, accel +/-%d g, gyro +/-%d dps",
		CONFIG_HELLO_DECT_IMU_SAMPLE_RATE_HZ, CONFIG_HELLO_DECT_IMU_SAMPLES_PER_PACKET,
		IMU_ACCEL_RANGE_G, IMU_GYRO_RANGE_DPS);

	return 0;
}
