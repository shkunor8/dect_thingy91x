/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#ifndef TEXT_UART_H_
#define TEXT_UART_H_

#include <stddef.h>
#include <stdint.h>

/**
 * Callback invoked from the text thread for each complete line read from the UART.
 *
 * @param text Line contents, without line ending. Not NUL-terminated.
 * @param len  Line length in bytes (1..CONFIG_HELLO_DECT_TEXT_MAX_LEN).
 */
typedef void (*text_uart_line_cb_t)(const uint8_t *text, size_t len);

/**
 * Start reading lines from the hello-dect-text-uart UART.
 *
 * @param line_cb Called with each line, in thread context (sockets may be used).
 *
 * @return 0 on success, negative errno otherwise.
 */
int text_uart_start(text_uart_line_cb_t line_cb);

/**
 * Write bytes to the text UART. Blocking; safe to call from any thread.
 */
void text_uart_write(const uint8_t *data, size_t len);

/**
 * Write a NUL-terminated string to the text UART.
 */
void text_uart_puts(const char *str);

#endif /* TEXT_UART_H_ */
