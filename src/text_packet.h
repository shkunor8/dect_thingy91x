/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

/*
 * Text messaging packet format, used between all devices of one cluster
 * (one FT, several PTs).
 *
 * Sent as a single UDP datagram, all fields little-endian:
 *
 *   struct text_pkt_hdr  (12 bytes)
 *   hdr.len bytes of payload, depending on hdr.type:
 *     TEXT_PKT_TYPE_MSG:      text (UTF-8, not NUL-terminated, no line ending)
 *     TEXT_PKT_TYPE_WHO_REQ:  none (PT asks the FT for the device list)
 *     TEXT_PKT_TYPE_WHO_RESP: uint32_t long RD IDs; the first is the FT,
 *                             the rest are the associated PTs
 *
 * Addressing is done at the IPv6 level (link-local fe80::<FT ID>:<target ID>,
 * or ff02::1 for all); hdr.scope only tells the receiver how the message was
 * addressed, for display.
 */

#ifndef TEXT_PACKET_H_
#define TEXT_PACKET_H_

#include <stdint.h>
#include <zephyr/toolchain.h>

#define TEXT_PKT_MAGIC0  'T'
#define TEXT_PKT_MAGIC1  'X'
#define TEXT_PKT_VERSION 2

enum text_pkt_type {
	TEXT_PKT_TYPE_MSG = 0,
	TEXT_PKT_TYPE_WHO_REQ = 1,
	TEXT_PKT_TYPE_WHO_RESP = 2,
};

enum text_pkt_scope {
	TEXT_PKT_SCOPE_DIRECT = 0, /* Sent to this device only */
	TEXT_PKT_SCOPE_GROUP = 1,  /* Sent to a list of devices (FT only) */
	TEXT_PKT_SCOPE_ALL = 2,    /* Sent to all PTs (FT only) */
};

struct text_pkt_hdr {
	uint8_t magic[2];   /* TEXT_PKT_MAGIC0, TEXT_PKT_MAGIC1 */
	uint8_t version;    /* TEXT_PKT_VERSION */
	uint8_t type;       /* enum text_pkt_type */
	uint32_t device_id; /* Sender's DECT NR+ long RD ID */
	uint8_t scope;      /* enum text_pkt_scope (TEXT_PKT_TYPE_MSG only) */
	uint8_t reserved;   /* 0 */
	uint16_t len;       /* Number of payload bytes following the header */
} __packed;

BUILD_ASSERT(sizeof(struct text_pkt_hdr) == 12, "Unexpected text header size");

#define TEXT_PKT_SIZE(n) (sizeof(struct text_pkt_hdr) + (n))

#endif /* TEXT_PACKET_H_ */
