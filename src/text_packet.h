/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

/*
 * Text message packet format, used in both directions between PT and FT.
 *
 * Sent as a single UDP datagram, all fields little-endian:
 *
 *   struct text_pkt_hdr  (10 bytes)
 *   hdr.len bytes of text (UTF-8, not NUL-terminated, no line ending)
 */

#ifndef TEXT_PACKET_H_
#define TEXT_PACKET_H_

#include <stdint.h>
#include <zephyr/toolchain.h>

#define TEXT_PKT_MAGIC0  'T'
#define TEXT_PKT_MAGIC1  'X'
#define TEXT_PKT_VERSION 1

struct text_pkt_hdr {
	uint8_t magic[2];   /* TEXT_PKT_MAGIC0, TEXT_PKT_MAGIC1 */
	uint8_t version;    /* TEXT_PKT_VERSION */
	uint8_t reserved;   /* 0 */
	uint32_t device_id; /* Sender's DECT NR+ long RD ID */
	uint16_t len;       /* Number of text bytes following the header */
} __packed;

BUILD_ASSERT(sizeof(struct text_pkt_hdr) == 10, "Unexpected text header size");

#define TEXT_PKT_SIZE(n) (sizeof(struct text_pkt_hdr) + (n))

#endif /* TEXT_PACKET_H_ */
