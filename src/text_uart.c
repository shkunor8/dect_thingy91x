/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

/*
 * Line-oriented text I/O on the UART aliased as hello-dect-text-uart.
 *
 * RX is interrupt driven: bytes are collected into a line buffer in the ISR and
 * each complete line (ended by CR or LF, or a full buffer) is queued to a thread,
 * which hands it to the application callback. TX uses polled output.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/logging/log.h>

#include "text_uart.h"

LOG_MODULE_REGISTER(hello_dect_text_uart, CONFIG_HELLO_DECT_MAC_LOG_LEVEL);

#define TEXT_UART_NODE DT_ALIAS(hello_dect_text_uart)

#define TEXT_LINE_QUEUE_DEPTH 4
#define TEXT_THREAD_PRIORITY  6

struct text_line {
	uint16_t len;
	uint8_t data[CONFIG_HELLO_DECT_TEXT_MAX_LEN];
};

static const struct device *const text_uart_dev = DEVICE_DT_GET(TEXT_UART_NODE);

static text_uart_line_cb_t line_cb;

K_MSGQ_DEFINE(text_line_q, sizeof(struct text_line), TEXT_LINE_QUEUE_DEPTH, 4);
static K_MUTEX_DEFINE(text_tx_lock);

static K_THREAD_STACK_DEFINE(text_stack, CONFIG_HELLO_DECT_TEXT_THREAD_STACK_SIZE);
static struct k_thread text_thread;

/* Line being assembled; only touched from the ISR. */
static struct text_line rx_line;
static uint32_t rx_dropped_lines;

static void rx_line_finish(void)
{
	if (rx_line.len == 0) {
		/* Ignore empty lines, e.g. the LF of a CRLF pair. */
		return;
	}

	if (k_msgq_put(&text_line_q, &rx_line, K_NO_WAIT) != 0) {
		rx_dropped_lines++;
	}
	rx_line.len = 0;
}

static void text_uart_isr(const struct device *dev, void *user_data)
{
	uint8_t buf[32];
	int n;

	ARG_UNUSED(user_data);

	while (uart_irq_update(dev) && uart_irq_is_pending(dev)) {
		if (!uart_irq_rx_ready(dev)) {
			continue;
		}

		n = uart_fifo_read(dev, buf, sizeof(buf));
		for (int i = 0; i < n; i++) {
			if (buf[i] == '\r' || buf[i] == '\n') {
				rx_line_finish();
				continue;
			}

			rx_line.data[rx_line.len++] = buf[i];
			if (rx_line.len == sizeof(rx_line.data)) {
				/* Full buffer: send what we have, continue in a new message. */
				rx_line_finish();
			}
		}
	}
}

static void text_thread_fn(void *p1, void *p2, void *p3)
{
	struct text_line line;
	uint32_t reported_drops = 0;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	while (1) {
		k_msgq_get(&text_line_q, &line, K_FOREVER);

		if (rx_dropped_lines != reported_drops) {
			LOG_WRN("Text RX queue full, %u line(s) dropped",
				rx_dropped_lines - reported_drops);
			reported_drops = rx_dropped_lines;
		}

		line_cb(line.data, line.len);
	}
}

void text_uart_write(const uint8_t *data, size_t len)
{
	k_mutex_lock(&text_tx_lock, K_FOREVER);
	for (size_t i = 0; i < len; i++) {
		uart_poll_out(text_uart_dev, data[i]);
	}
	k_mutex_unlock(&text_tx_lock);
}

void text_uart_puts(const char *str)
{
	text_uart_write((const uint8_t *)str, strlen(str));
}

int text_uart_start(text_uart_line_cb_t cb)
{
	int err;

	if (cb == NULL) {
		return -EINVAL;
	}

	if (!device_is_ready(text_uart_dev)) {
		LOG_ERR("Text UART %s not ready", text_uart_dev->name);
		return -ENODEV;
	}

	line_cb = cb;

	k_thread_create(&text_thread, text_stack, K_THREAD_STACK_SIZEOF(text_stack),
			text_thread_fn, NULL, NULL, NULL,
			TEXT_THREAD_PRIORITY, 0, K_NO_WAIT);
	k_thread_name_set(&text_thread, "text");

	err = uart_irq_callback_user_data_set(text_uart_dev, text_uart_isr, NULL);
	if (err) {
		LOG_ERR("Failed to set text UART callback: %d", err);
		return err;
	}
	uart_irq_rx_enable(text_uart_dev);

	LOG_INF("Text messaging on %s (max %d bytes per message)",
		text_uart_dev->name, CONFIG_HELLO_DECT_TEXT_MAX_LEN);

	return 0;
}
