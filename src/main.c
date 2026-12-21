/*
 * Copyright (c) 2025 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/net_mgmt.h>
#include <zephyr/net/net_event.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/conn_mgr_connectivity.h>
#include <zephyr/net/socket.h>
#include <zephyr/net/dns_resolve.h>
#include <zephyr/net/hostname.h>
#include <zephyr/posix/netdb.h>
#include <zephyr/posix/unistd.h>
#include <zephyr/posix/arpa/inet.h>
#include <zephyr/posix/sys/socket.h>

#if defined(CONFIG_DK_LIBRARY)
#include <dk_buttons_and_leds.h>
#endif

#include <modem/nrf_modem_lib.h>
#include <nrf_modem.h>

#include <net/dect/dect_net_l2_mgmt.h>
#include <net/dect/dect_net_l2.h>

#include <zephyr/sys/byteorder.h>

#if defined(CONFIG_HELLO_DECT_IMU)
#include "imu_packet.h"
#endif
#if defined(CONFIG_HELLO_DECT_IMU_TX)
#include "imu.h"
#endif
#if defined(CONFIG_HELLO_DECT_TEXT)
#include <net/dect/dect_utils.h>
#include "text_packet.h"
#include "text_uart.h"
#endif

/* Features that send their own UDP packets via hello_dect_udp_send() */
#if defined(CONFIG_HELLO_DECT_IMU_TX) || defined(CONFIG_HELLO_DECT_TEXT)
#define HELLO_DECT_APP_TX 1
#endif

LOG_MODULE_REGISTER(hello_dect, CONFIG_HELLO_DECT_MAC_LOG_LEVEL);

/* Modem fault handler */
void nrf_modem_fault_handler(struct nrf_modem_fault_info *fault_info)
{
	LOG_ERR("Modem fault: reason=%d, program_counter=0x%x",
		fault_info->reason, fault_info->program_counter);

	__ASSERT(false, "Modem crash detected, halting application");
}

/* Network interface */
static struct net_if *dect_iface;

/* Network management callback */
static struct net_mgmt_event_callback net_conn_mgr_cb;
static struct net_mgmt_event_callback net_if_cb;

/* Application state */
static bool dect_connected;
static uint32_t message_counter;
static struct sockaddr_in6 peer_addr;
static bool peer_resolved;
static atomic_t recv_socket_atomic = ATOMIC_INIT(-1);

/* UDP port used for demo messages, IMU and text packets */
#define HELLO_DECT_UDP_PORT 12345

/* Socket receive timeout in seconds */
#define SOCKET_RECV_TIMEOUT_SEC 5

/* Device configuration based on Kconfig */
#if defined(CONFIG_DECT_DEFAULT_DEV_TYPE_FT)
#define DEVICE_TYPE_STR "FT"
static char *local_hostname = "dect-nr+-ft-device";
static char *peer_hostname = "dect-nr+-pt-device.local";
#elif defined(CONFIG_DECT_DEFAULT_DEV_TYPE_PT)
#define DEVICE_TYPE_STR "PT"
static char *local_hostname = "dect-nr+-pt-device";
static char *peer_hostname = "dect-nr+-ft-device.local";
#else
#error "Either CONFIG_DECT_DEFAULT_DEV_TYPE_FT or _PT must be defined."
#endif

/* Forward declarations */
static void hello_dect_max_tx_work_handler(struct k_work *work);
#if defined(CONFIG_HELLO_DECT_DEMO_MESSAGES)
static void hello_dect_mac_tx_demo_message(void);
#endif
static void hello_dect_mac_resolve_peer_address(void);
static void hello_dect_mac_set_hostname(void);
static void hello_dect_mac_rx_thread(void);

/* Peer resolution (and, if enabled, demo message) work */
static K_WORK_DELAYABLE_DEFINE(tx_work, hello_dect_max_tx_work_handler);

/* Retry interval for resolving the peer when demo messages are disabled */
#define PEER_RESOLVE_RETRY_SEC 10

/* LED 2 turn-off work definition (LED 2 blinks on each demo message sent) */
#if defined(CONFIG_DK_LIBRARY) && defined(CONFIG_HELLO_DECT_DEMO_MESSAGES)
static void hello_dect_led2_off_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(led2_off_work, hello_dect_led2_off_work_handler);
#endif

static void hello_dect_max_tx_work_handler(struct k_work *work)
{
	if (!dect_connected) {
		return;
	}

	/* Try to resolve peer if not already resolved */
	if (!peer_resolved) {
		hello_dect_mac_resolve_peer_address();
	}

#if defined(CONFIG_HELLO_DECT_DEMO_MESSAGES)
	hello_dect_mac_tx_demo_message();

	/* Reschedule work */
	k_work_schedule(&tx_work, K_SECONDS(CONFIG_HELLO_DECT_MAC_DEMO_INTERVAL));
#else
	/* No demo traffic: only keep retrying until the peer is resolved. */
	if (!peer_resolved) {
		k_work_schedule(&tx_work, K_SECONDS(PEER_RESOLVE_RETRY_SEC));
	}
#endif
}

#if defined(CONFIG_DK_LIBRARY) && defined(CONFIG_HELLO_DECT_DEMO_MESSAGES)
static void hello_dect_led2_off_work_handler(struct k_work *work)
{
	/* Turn off LED 2 after 1 second delay */
	dk_set_led_off(DK_LED2);
}
#endif

static void hello_dect_mac_resolve_peer_address(void)
{
	int ret;
	struct addrinfo hints = {0};
	struct addrinfo *result;
	char addr_str[NET_IPV6_ADDR_LEN];

	hints.ai_family = AF_INET6;
	hints.ai_flags = AI_ADDRCONFIG;

	LOG_INF("Resolving peer hostname: %s", peer_hostname);

	ret = getaddrinfo(peer_hostname, NULL, &hints, &result);
	if (ret == 0 && result != NULL) {
		memcpy(&peer_addr, result->ai_addr, sizeof(peer_addr));
		peer_addr.sin6_port = htons(HELLO_DECT_UDP_PORT);
		peer_resolved = true;

		net_addr_ntop(AF_INET6, &peer_addr.sin6_addr, addr_str, sizeof(addr_str));
		LOG_INF("Peer resolved to: %s", addr_str);

		freeaddrinfo(result);
	} else {
		LOG_WRN("Failed to resolve peer hostname (%s): %d", peer_hostname, ret);
		peer_resolved = false;
	}
}

#if defined(CONFIG_HELLO_DECT_DEMO_MESSAGES)
static void hello_dect_mac_tx_demo_message(void)
{
	int sock, ret;
	char message[512];
	char addr_str[NET_IPV6_ADDR_LEN];

	snprintf(message, sizeof(message),
		"Hello DECT NR+ from %s (name: %s) device! Message #%u",
		DEVICE_TYPE_STR, local_hostname, ++message_counter);

	sock = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
	if (sock < 0) {
		LOG_ERR("Failed to create socket: %d", errno);
		return;
	}

	if (peer_resolved) {
		/* Send to discovered peer */
		net_addr_ntop(AF_INET6, &peer_addr.sin6_addr, addr_str, sizeof(addr_str));
		LOG_INF("Sending to peer: %s", addr_str);

		ret = sendto(sock, message, strlen(message), 0,
			     (struct sockaddr *)&peer_addr, sizeof(peer_addr));
	} else {
		/* Fallback to multicast */
		struct sockaddr_in6 mcast_addr = {0};

		mcast_addr.sin6_family = AF_INET6;
		mcast_addr.sin6_port = htons(HELLO_DECT_UDP_PORT);

		/* Well known IPv6 link local scope all nodes multicast address (FF02::1) */
		net_ipv6_addr_create_ll_allnodes_mcast((struct in6_addr *)&mcast_addr.sin6_addr);

		LOG_INF("Sending to multicast (peer not resolved)");

		ret = sendto(sock, message, strlen(message), 0,
			     (struct sockaddr *)&mcast_addr, sizeof(mcast_addr));
	}

	if (ret < 0) {
		LOG_ERR("Failed to send message: %d", errno);
	} else {
		LOG_INF("Sent: %s", message);

#if defined(CONFIG_DK_LIBRARY)
		/* Cancel any pending LED 2 turn-off work */
		k_work_cancel_delayable(&led2_off_work);
		/* Turn on LED 2 to indicate successful transmission */
		dk_set_led_on(DK_LED2);
		/* Schedule LED 2 to turn off after 1 second */
		k_work_schedule(&led2_off_work, K_SECONDS(1));
#endif
	}

	close(sock);
}
#endif /* CONFIG_HELLO_DECT_DEMO_MESSAGES */

static void hello_dect_mac_print_network_info(struct net_if *iface)
{
	LOG_INF("=== Network Interface Information ===");
	LOG_INF("Interface: %s", net_if_get_device(iface)->name);
	LOG_INF("Device type: %s", DEVICE_TYPE_STR);
}

static int hello_dect_mac_start_udp_listener(void)
{
	struct sockaddr_in6 addr = {0};
	struct timeval timeout = {
		.tv_sec = SOCKET_RECV_TIMEOUT_SEC,
		.tv_usec = 0
	};
	int ret;
	int sock;

	if (atomic_get(&recv_socket_atomic) >= 0) {
		return 0;  /* Already listening */
	}

	sock = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
	if (sock < 0) {
		LOG_ERR("Failed to create receive socket: %d", errno);
		return -errno;
	}

	/* Set receive timeout to avoid blocking forever */
	ret = setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
	if (ret < 0) {
		LOG_WRN("Failed to set socket receive timeout: %d", errno);
		/* Continue anyway - socket will block indefinitely */
	}

	addr.sin6_family = AF_INET6;
	addr.sin6_port = htons(HELLO_DECT_UDP_PORT);
	addr.sin6_addr = in6addr_any;

	ret = bind(sock, (struct sockaddr *)&addr, sizeof(addr));
	if (ret < 0) {
		LOG_ERR("Failed to bind receive socket: %d", errno);
		close(sock);
		return -errno;
	}

	atomic_set(&recv_socket_atomic, sock);
	LOG_INF("UDP listener started on port %d (timeout: %ds)",
		HELLO_DECT_UDP_PORT, SOCKET_RECV_TIMEOUT_SEC);
	return 0;
}

static void hello_dect_mac_stop_udp_listener(void)
{
	int sock = atomic_get(&recv_socket_atomic);

	if (sock >= 0) {
		atomic_set(&recv_socket_atomic, -1);
		close(sock);
		LOG_INF("UDP listener stopped");
	}
}

#if defined(HELLO_DECT_APP_TX)
/* This device's DECT NR+ long RD ID, read once at startup; used as sender ID. */
static uint32_t own_long_rd_id;

/*
 * Send one application packet (IMU or text) over a persistent UDP socket.
 *
 * @param dst Destination; NULL sends to the resolved peer (peer_addr).
 *
 * May be called from several threads; serialized by a mutex.
 */
static int hello_dect_udp_send(const uint8_t *data, size_t len,
			       const struct sockaddr_in6 *dst_in)
{
	static K_MUTEX_DEFINE(app_tx_lock);
	static int app_sock = -1;
	struct sockaddr_in6 dst;
	int ret = 0;

	if (!dect_connected || (dst_in == NULL && !peer_resolved)) {
		return -ENOTCONN;
	}

	memcpy(&dst, dst_in ? dst_in : &peer_addr, sizeof(dst));
	dst.sin6_port = htons(HELLO_DECT_UDP_PORT);

	k_mutex_lock(&app_tx_lock, K_FOREVER);

	if (app_sock < 0) {
		app_sock = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
		if (app_sock < 0) {
			ret = -errno;
			LOG_ERR("Failed to create application socket: %d", errno);
			goto out;
		}
	}

	if (sendto(app_sock, data, len, 0, (struct sockaddr *)&dst, sizeof(dst)) < 0) {
		ret = -errno;
		LOG_WRN("sendto failed: %d", errno);
	}

out:
	k_mutex_unlock(&app_tx_lock);
	return ret;
}

static uint32_t hello_dect_own_long_rd_id(void)
{
	static struct dect_settings settings;
	int ret;

	ret = net_mgmt(NET_REQUEST_DECT_SETTINGS_READ, dect_iface, &settings, sizeof(settings));
	if (ret) {
		LOG_WRN("Failed to read DECT settings: %d", ret);
		return 0;
	}

	return settings.identities.transmitter_long_rd_id;
}
#endif /* HELLO_DECT_APP_TX */

#if defined(CONFIG_HELLO_DECT_IMU_TX)
/* PT: send one IMU packet to the resolved FT. Called from the IMU thread. */
static int hello_dect_imu_send(const uint8_t *data, size_t len)
{
	return hello_dect_udp_send(data, len, NULL);
}
#endif /* CONFIG_HELLO_DECT_IMU_TX */

#if defined(CONFIG_HELLO_DECT_TEXT)
/*
 * Text messaging in a star cluster: one FT, several PTs.
 *
 * Every device has the link-local address fe80::<FT ID>:<own ID>, so any device
 * can be addressed by its 32-bit long RD ID. The DECT NR+ L2 on the FT forwards
 * unicast between PTs, and copies link-local multicast (ff02::1) to all PTs.
 *
 * Text UART syntax:
 *   PT:   <text>                  to the FT
 *         @ft <text>              to the FT
 *         @<id> <text>            to one other device (PT or FT)
 *   FT:   <text>, @all <text>     to all PTs
 *         @<id>[,<id>...] <text>  to one or several PTs
 *   Both: /who                    list the FT and the PTs
 * IDs are long RD IDs in hex, as shown in received-message prefixes.
 */

#if defined(CONFIG_DECT_CLUSTER_MAX_CHILD_ASSOCIATION_COUNT)
#define TEXT_MAX_PTS CONFIG_DECT_CLUSTER_MAX_CHILD_ASSOCIATION_COUNT
#else
#define TEXT_MAX_PTS 20
#endif

/* FT: associated PTs, kept from association events. PT: our FT (parent). */
static K_MUTEX_DEFINE(text_roster_lock);
static uint32_t text_roster[TEXT_MAX_PTS];
static int text_roster_count;
static uint32_t text_parent_id;

static struct net_mgmt_event_callback dect_assoc_cb;

static void text_reply(const char *msg)
{
	text_uart_puts(msg);
	text_uart_puts("\r\n");
}

static bool text_roster_has(uint32_t id)
{
	bool found = false;

	k_mutex_lock(&text_roster_lock, K_FOREVER);
	for (int i = 0; i < text_roster_count; i++) {
		if (text_roster[i] == id) {
			found = true;
			break;
		}
	}
	k_mutex_unlock(&text_roster_lock);

	return found;
}

/* Copy the roster; returns the number of PTs. */
static int text_roster_copy(uint32_t *ids, int max)
{
	int n;

	k_mutex_lock(&text_roster_lock, K_FOREVER);
	n = MIN(text_roster_count, max);
	memcpy(ids, text_roster, n * sizeof(ids[0]));
	k_mutex_unlock(&text_roster_lock);

	return n;
}

static void text_roster_update(uint32_t id, bool add)
{
	k_mutex_lock(&text_roster_lock, K_FOREVER);
	for (int i = 0; i < text_roster_count; i++) {
		if (text_roster[i] == id) {
			if (!add) {
				text_roster[i] = text_roster[--text_roster_count];
			}
			k_mutex_unlock(&text_roster_lock);
			return;
		}
	}
	if (add && text_roster_count < TEXT_MAX_PTS) {
		text_roster[text_roster_count++] = id;
	}
	k_mutex_unlock(&text_roster_lock);
}

static void text_roster_clear(void)
{
	k_mutex_lock(&text_roster_lock, K_FOREVER);
	text_roster_count = 0;
	text_parent_id = 0;
	k_mutex_unlock(&text_roster_lock);
}

static void hello_dect_assoc_event_handler(struct net_mgmt_event_callback *cb,
					   uint64_t mgmt_event, struct net_if *iface)
{
	const struct dect_association_changed_evt *evt = cb->info;
	bool created;

	if (mgmt_event != NET_EVENT_DECT_ASSOCIATION_CHANGED || evt == NULL) {
		return;
	}

	if (evt->association_change_type == DECT_ASSOCIATION_CREATED) {
		created = true;
	} else if (evt->association_change_type == DECT_ASSOCIATION_RELEASED) {
		created = false;
	} else {
		return;
	}

	if (evt->neighbor_role == DECT_NEIGHBOR_ROLE_CHILD) {
		text_roster_update(evt->long_rd_id, created);
		LOG_INF("PT %08x %s", evt->long_rd_id, created ? "joined" : "left");
	} else {
		k_mutex_lock(&text_roster_lock, K_FOREVER);
		text_parent_id = created ? evt->long_rd_id : 0;
		k_mutex_unlock(&text_roster_lock);
	}
}

/* Long RD ID of the cluster's FT (this device, on the FT). 0 if not known yet. */
static uint32_t text_ft_id(void)
{
#if defined(CONFIG_DECT_DEFAULT_DEV_TYPE_FT)
	return own_long_rd_id;
#else
	uint32_t id;
	struct net_in6_addr *ll;

	k_mutex_lock(&text_roster_lock, K_FOREVER);
	id = text_parent_id;
	k_mutex_unlock(&text_roster_lock);
	if (id) {
		return id;
	}

	/* Fallback: our link-local address is fe80::<FT ID>:<own ID>. */
	ll = net_if_ipv6_get_ll(dect_iface, NET_ADDR_ANY_STATE);
	return ll ? dect_utils_lib_sink_rd_id_from_ipv6_addr((struct in6_addr *)ll) : 0;
#endif
}

/* Link-local unicast address of a device in this cluster. */
static bool text_addr_for_id(uint32_t id, struct sockaddr_in6 *sa)
{
	struct in6_addr prefix = {0};
	uint32_t ft_id = text_ft_id();

	if (ft_id == 0 || id == 0) {
		return false;
	}

	prefix.s6_addr[0] = 0xfe;
	prefix.s6_addr[1] = 0x80;
	memset(sa, 0, sizeof(*sa));
	sa->sin6_family = AF_INET6;

	return dect_utils_lib_net_ipv6_addr_create_from_sink_and_long_rd_id(
		prefix, ft_id, id, (struct in6_addr *)&sa->sin6_addr);
}

static size_t text_pkt_build(uint8_t *buf, enum text_pkt_type type, enum text_pkt_scope scope,
			     const void *payload, size_t len)
{
	struct text_pkt_hdr *hdr = (struct text_pkt_hdr *)buf;

	hdr->magic[0] = TEXT_PKT_MAGIC0;
	hdr->magic[1] = TEXT_PKT_MAGIC1;
	hdr->version = TEXT_PKT_VERSION;
	hdr->type = type;
	hdr->device_id = sys_cpu_to_le32(own_long_rd_id);
	hdr->scope = scope;
	hdr->reserved = 0;
	hdr->len = sys_cpu_to_le16((uint16_t)len);
	if (len) {
		memcpy(buf + sizeof(*hdr), payload, len);
	}

	return TEXT_PKT_SIZE(len);
}

/* Parse a long RD ID: 1-8 hex digits, optional 0x prefix. */
static bool text_parse_id(const char *s, uint32_t *id)
{
	uint32_t v = 0;
	int digits = 0;

	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
		s += 2;
	}
	for (; *s; s++, digits++) {
		char c = *s;

		if (digits == 8) {
			return false;
		}
		v <<= 4;
		if (c >= '0' && c <= '9') {
			v |= c - '0';
		} else if (c >= 'a' && c <= 'f') {
			v |= c - 'a' + 10;
		} else if (c >= 'A' && c <= 'F') {
			v |= c - 'A' + 10;
		} else {
			return false;
		}
	}
	if (digits == 0 || v == 0) {
		return false;
	}
	*id = v;
	return true;
}

static bool text_word_is(const char *word, const char *keyword)
{
	for (; *word && *keyword; word++, keyword++) {
		char c = (*word >= 'A' && *word <= 'Z') ? *word - 'A' + 'a' : *word;

		if (c != *keyword) {
			return false;
		}
	}
	return *word == '\0' && *keyword == '\0';
}

/* /who: the FT prints its roster; a PT asks the FT. */
static void text_cmd_who(void)
{
#if defined(CONFIG_DECT_DEFAULT_DEV_TYPE_FT)
	uint32_t ids[TEXT_MAX_PTS];
	char line[40];
	int n = text_roster_copy(ids, ARRAY_SIZE(ids));

	snprintk(line, sizeof(line), "FT %08x (you)", own_long_rd_id);
	text_reply(line);
	for (int i = 0; i < n; i++) {
		snprintk(line, sizeof(line), "PT %08x", ids[i]);
		text_reply(line);
	}
	snprintk(line, sizeof(line), "(%d PT%s)", n, n == 1 ? "" : "s");
	text_reply(line);
#else
	uint8_t pkt[TEXT_PKT_SIZE(0)];
	struct sockaddr_in6 dst;
	size_t len;

	if (!dect_connected) {
		text_reply("! not connected");
		return;
	}
	if (!text_addr_for_id(text_ft_id(), &dst)) {
		text_reply("! FT not known yet");
		return;
	}
	len = text_pkt_build(pkt, TEXT_PKT_TYPE_WHO_REQ, TEXT_PKT_SCOPE_DIRECT, NULL, 0);
	if (hello_dect_udp_send(pkt, len, &dst)) {
		text_reply("! send failed");
	}
#endif
}

/* Called from the text thread for each line typed on the text UART. */
static void hello_dect_text_line_handler(const uint8_t *text, size_t text_len)
{
	static uint8_t pkt[TEXT_PKT_SIZE(CONFIG_HELLO_DECT_TEXT_MAX_LEN)];
	char line[CONFIG_HELLO_DECT_TEXT_MAX_LEN + 1];
	uint32_t targets[TEXT_MAX_PTS];
	int n_targets = 0;
	bool to_all = false;
	struct sockaddr_in6 dst;
	char reply[64];
	const char *msg;
	size_t msg_len, len;
	char *p;
	int sent = 0;

	memcpy(line, text, text_len);
	line[text_len] = '\0';
	for (p = line; *p == ' '; p++) {
	}
	if (*p == '\0') {
		return;
	}

	if (strncmp(p, "/who", 4) == 0 && (p[4] == '\0' || p[4] == ' ')) {
		text_cmd_who();
		return;
	}

	if (*p == '@') {
		char *tok = p + 1;
		char *sp = strchr(tok, ' ');

		if (sp == NULL) {
			text_reply("! usage: @<target> <message>");
			return;
		}
		*sp = '\0';
		for (msg = sp + 1; *msg == ' '; msg++) {
		}

		if (text_word_is(tok, "all")) {
			if (!IS_ENABLED(CONFIG_DECT_DEFAULT_DEV_TYPE_FT)) {
				text_reply("! @all is only available on the FT");
				return;
			}
			to_all = true;
		} else if (text_word_is(tok, "ft")) {
			if (IS_ENABLED(CONFIG_DECT_DEFAULT_DEV_TYPE_FT)) {
				text_reply("! this is the FT: use @all or @<id>");
				return;
			}
			targets[n_targets++] = text_ft_id();
			if (targets[0] == 0) {
				text_reply("! FT not known yet");
				return;
			}
		} else {
			for (char *id_str = strtok_r(tok, ",", &sp); id_str;
			     id_str = strtok_r(NULL, ",", &sp)) {
				if (n_targets == ARRAY_SIZE(targets) ||
				    !text_parse_id(id_str, &targets[n_targets])) {
					snprintk(reply, sizeof(reply), "! bad ID '%s'", id_str);
					text_reply(reply);
					return;
				}
				if (targets[n_targets] == own_long_rd_id) {
					text_reply("! that ID is this device");
					return;
				}
				n_targets++;
			}
			if (n_targets == 0) {
				text_reply("! usage: @<target> <message>");
				return;
			}
			if (n_targets > 1 && !IS_ENABLED(CONFIG_DECT_DEFAULT_DEV_TYPE_FT)) {
				text_reply("! a PT sends to one device: @ft or @<id>");
				return;
			}
		}
	} else {
		msg = p;
		if (IS_ENABLED(CONFIG_DECT_DEFAULT_DEV_TYPE_FT)) {
			to_all = true;
		} else {
			targets[n_targets] = text_ft_id();
			if (targets[n_targets] == 0) {
				text_reply(dect_connected ? "! FT not known yet" : "! not connected");
				return;
			}
			n_targets++;
		}
	}

	msg_len = strlen(msg);
	if (msg_len == 0) {
		text_reply("! empty message");
		return;
	}
	if (!dect_connected) {
		text_reply("! not connected");
		return;
	}

	if (to_all) {
		if (text_roster_copy(targets, ARRAY_SIZE(targets)) == 0) {
			text_reply("! no PTs connected");
			return;
		}
		memset(&dst, 0, sizeof(dst));
		dst.sin6_family = AF_INET6;
		net_ipv6_addr_create_ll_allnodes_mcast((struct in6_addr *)&dst.sin6_addr);
		len = text_pkt_build(pkt, TEXT_PKT_TYPE_MSG, TEXT_PKT_SCOPE_ALL, msg, msg_len);
		if (hello_dect_udp_send(pkt, len, &dst)) {
			text_reply("! send failed");
			return;
		}
		LOG_INF("Text sent to all PTs (%u bytes): %s", (unsigned int)msg_len, msg);
		return;
	}

	len = text_pkt_build(pkt, TEXT_PKT_TYPE_MSG,
			     n_targets > 1 ? TEXT_PKT_SCOPE_GROUP : TEXT_PKT_SCOPE_DIRECT,
			     msg, msg_len);
	for (int i = 0; i < n_targets; i++) {
		if (IS_ENABLED(CONFIG_DECT_DEFAULT_DEV_TYPE_FT) && !text_roster_has(targets[i])) {
			snprintk(reply, sizeof(reply), "! %08x is not connected (see /who)",
				 targets[i]);
			text_reply(reply);
			continue;
		}
		if (!text_addr_for_id(targets[i], &dst) || hello_dect_udp_send(pkt, len, &dst)) {
			snprintk(reply, sizeof(reply), "! send to %08x failed", targets[i]);
			text_reply(reply);
			continue;
		}
		LOG_INF("Text sent to %08x (%u bytes): %s", targets[i], (unsigned int)msg_len, msg);
		sent++;
	}
	ARG_UNUSED(sent);
}

/* FT: answer a PT's /who with [FT ID, PT IDs...]. Called from the RX thread. */
static void text_send_who_resp(const struct sockaddr_in6 *src)
{
	uint8_t pkt[TEXT_PKT_SIZE(sizeof(uint32_t) * (TEXT_MAX_PTS + 1))];
	uint32_t ids[TEXT_MAX_PTS + 1];
	struct sockaddr_in6 dst;
	int n;
	size_t len;

	ids[0] = own_long_rd_id;
	n = 1 + text_roster_copy(&ids[1], TEXT_MAX_PTS);
	for (int i = 0; i < n; i++) {
		ids[i] = sys_cpu_to_le32(ids[i]);
	}

	memcpy(&dst, src, sizeof(dst));
	len = text_pkt_build(pkt, TEXT_PKT_TYPE_WHO_RESP, TEXT_PKT_SCOPE_DIRECT, ids,
			     n * sizeof(ids[0]));
	if (hello_dect_udp_send(pkt, len, &dst)) {
		LOG_WRN("Failed to send /who response");
	}
}

/* PT: print the FT's /who response. */
static void text_print_who_resp(const uint8_t *payload, size_t len)
{
	char line[40];
	int n = len / sizeof(uint32_t);

	for (int i = 0; i < n; i++) {
		uint32_t id = sys_get_le32(payload + i * sizeof(uint32_t));

		snprintk(line, sizeof(line), "%s %08x%s", i == 0 ? "FT" : "PT", id,
			 id == own_long_rd_id ? " (you)" : "");
		text_reply(line);
	}
	snprintk(line, sizeof(line), "(%d PT%s)", n - 1, n == 2 ? "" : "s");
	text_reply(line);
}

/* Returns true if the datagram was a text packet (valid or not). */
static bool hello_dect_handle_text_packet(const uint8_t *buf, size_t len,
					  const struct sockaddr_in6 *src, const char *src_str)
{
	const struct text_pkt_hdr *hdr = (const struct text_pkt_hdr *)buf;
	const uint8_t *payload = buf + sizeof(*hdr);
	char prefix[32];
	uint16_t payload_len;
	uint32_t sender;

	if (len < 2 || buf[0] != TEXT_PKT_MAGIC0 || buf[1] != TEXT_PKT_MAGIC1) {
		return false;
	}

	if (len < 3 || hdr->version != TEXT_PKT_VERSION) {
		LOG_WRN("Text packet version %u from %s not supported (expected %u)",
			len >= 3 ? buf[2] : 0, src_str, TEXT_PKT_VERSION);
		return true;
	}

	payload_len = len >= sizeof(*hdr) ? sys_le16_to_cpu(hdr->len) : 0;
	if (len < sizeof(*hdr) || len != TEXT_PKT_SIZE(payload_len)) {
		LOG_WRN("Malformed text packet (%u bytes) from %s", (unsigned int)len, src_str);
		return true;
	}

	sender = sys_le32_to_cpu(hdr->device_id);
	if (sender == own_long_rd_id) {
		return true; /* Our own multicast */
	}

	switch (hdr->type) {
	case TEXT_PKT_TYPE_MSG:
		snprintk(prefix, sizeof(prefix), "<%08x%s> ", sender,
			 hdr->scope == TEXT_PKT_SCOPE_ALL     ? " to all"
			 : hdr->scope == TEXT_PKT_SCOPE_GROUP ? " to group"
							      : "");
		text_uart_puts(prefix);
		text_uart_write(payload, payload_len);
		text_uart_puts("\r\n");
		LOG_INF("Text from %08x (%s): %.*s", sender, src_str, (int)payload_len,
			(const char *)payload);
		break;
	case TEXT_PKT_TYPE_WHO_REQ:
		if (IS_ENABLED(CONFIG_DECT_DEFAULT_DEV_TYPE_FT)) {
			LOG_INF("/who request from %08x", sender);
			text_send_who_resp(src);
		}
		break;
	case TEXT_PKT_TYPE_WHO_RESP:
		if (!IS_ENABLED(CONFIG_DECT_DEFAULT_DEV_TYPE_FT)) {
			text_print_who_resp(payload, payload_len);
		}
		break;
	default:
		LOG_WRN("Unknown text packet type %u from %s", hdr->type, src_str);
		break;
	}

	return true;
}
#endif /* CONFIG_HELLO_DECT_TEXT */

#if defined(CONFIG_HELLO_DECT_IMU)
/* Per-sender state on the receiving side, used to detect lost IMU packets. */
#define IMU_RX_MAX_SENDERS 8

struct imu_rx_sender {
	uint32_t device_id;
	uint16_t next_seq;
	uint32_t received;
	uint32_t lost;
	bool in_use;
};

static struct imu_rx_sender imu_rx_senders[IMU_RX_MAX_SENDERS];

static struct imu_rx_sender *imu_rx_sender_get(uint32_t device_id)
{
	struct imu_rx_sender *free_slot = NULL;

	for (int i = 0; i < IMU_RX_MAX_SENDERS; i++) {
		if (imu_rx_senders[i].in_use && imu_rx_senders[i].device_id == device_id) {
			return &imu_rx_senders[i];
		}
		if (!imu_rx_senders[i].in_use && free_slot == NULL) {
			free_slot = &imu_rx_senders[i];
		}
	}

	if (free_slot) {
		*free_slot = (struct imu_rx_sender){ .device_id = device_id, .in_use = true };
	}
	return free_slot;
}

/* Returns true if the datagram was an IMU packet (valid or not). */
static bool hello_dect_handle_imu_packet(const uint8_t *buf, size_t len, const char *src)
{
	const struct imu_pkt_hdr *hdr = (const struct imu_pkt_hdr *)buf;
	const struct imu_pkt_sample *s;
	struct imu_rx_sender *sender;
	uint32_t device_id;
	uint16_t seq;

	if (len < 2 || buf[0] != IMU_PKT_MAGIC0 || buf[1] != IMU_PKT_MAGIC1) {
		return false;
	}

	if (len < sizeof(*hdr) || hdr->version != IMU_PKT_VERSION || hdr->count == 0 ||
	    hdr->count > IMU_PKT_MAX_SAMPLES || len != IMU_PKT_SIZE(hdr->count)) {
		LOG_WRN("Malformed IMU packet (%u bytes) from %s", (unsigned int)len, src);
		return true;
	}

	device_id = sys_le32_to_cpu(hdr->device_id);
	seq = sys_le16_to_cpu(hdr->seq);

	sender = imu_rx_sender_get(device_id);
	if (sender) {
		int16_t gap = (int16_t)(seq - sender->next_seq);

		if (sender->received > 0 && gap < 0) {
			/* Sequence went backwards: the sender restarted, start counting afresh. */
			LOG_INF("IMU sender 0x%08x restarted (seq %u, expected %u)",
				device_id, seq, sender->next_seq);
			sender->received = 0;
			sender->lost = 0;
		} else if (sender->received > 0 && gap > 0) {
			sender->lost += gap;
		}
		sender->next_seq = seq + 1;
		sender->received++;
	}

	/* Log the first sample of each packet; the full batch is available in hdr/s. */
	s = (const struct imu_pkt_sample *)(buf + sizeof(*hdr));
	LOG_INF("IMU 0x%08x seq %u t0 %u ms (%u x %u Hz) "
		"a[mg] %d %d %d  g[0.1dps] %d %d %d  rx %u lost %u",
		device_id, seq, sys_le32_to_cpu(hdr->t0_ms), hdr->count,
		sys_le16_to_cpu(hdr->rate_hz),
		(int16_t)sys_le16_to_cpu(s->accel_mg[0]), (int16_t)sys_le16_to_cpu(s->accel_mg[1]),
		(int16_t)sys_le16_to_cpu(s->accel_mg[2]), (int16_t)sys_le16_to_cpu(s->gyro_ddps[0]),
		(int16_t)sys_le16_to_cpu(s->gyro_ddps[1]), (int16_t)sys_le16_to_cpu(s->gyro_ddps[2]),
		sender ? sender->received : 0, sender ? sender->lost : 0);

	return true;
}
#endif /* CONFIG_HELLO_DECT_IMU */

static void hello_dect_mac_rx_thread(void)
{
	char buffer[512];
	struct sockaddr_in6 src_addr;
	socklen_t addr_len;
	int ret;
	int sock;
	char addr_str[NET_IPV6_ADDR_LEN];

	while (1) {
		sock = atomic_get(&recv_socket_atomic);
		if (sock < 0) {
			k_sleep(K_SECONDS(1));
			continue;
		}

		addr_len = sizeof(src_addr);
		ret = recvfrom(sock, buffer, sizeof(buffer) - 1, 0,
			       (struct sockaddr *)&src_addr, &addr_len);

		if (ret < 0) {
			if (errno == EAGAIN || errno == EWOULDBLOCK) {
				/* Timeout - check if socket is still valid and continue */
				continue;
			}
			/* Check if socket was closed by another thread */
			if (atomic_get(&recv_socket_atomic) < 0) {
				LOG_DBG("Socket closed, waiting for reconnect");
				continue;
			}
			LOG_ERR("recvfrom failed: %d", errno);
			k_sleep(K_SECONDS(1));
			continue;
		}

		if (ret > 0) {
			net_addr_ntop(AF_INET6, &src_addr.sin6_addr,
				      addr_str, sizeof(addr_str));
#if defined(CONFIG_HELLO_DECT_IMU)
			if (hello_dect_handle_imu_packet((const uint8_t *)buffer, ret, addr_str)) {
				continue;
			}
#endif
#if defined(CONFIG_HELLO_DECT_TEXT)
			if (hello_dect_handle_text_packet((const uint8_t *)buffer, ret,
							  &src_addr, addr_str)) {
				continue;
			}
#endif
			buffer[ret] = '\0';
			LOG_INF("Received %d bytes from %s: %s",
				ret, addr_str, buffer);
		}
	}
}

static void net_conn_mgr_event_handler(struct net_mgmt_event_callback *cb,
				       uint64_t mgmt_event, struct net_if *iface)
{
	/* Only handle events for our DECT interface */
	if (iface != dect_iface) {
		return;
	}
	if (mgmt_event == NET_EVENT_L4_CONNECTED) {
		LOG_INF("NET_EVENT_L4_CONNECTED");
	} else if (mgmt_event == NET_EVENT_L4_DISCONNECTED) {
		LOG_INF("NET_EVENT_L4_DISCONNECTED");
	}
}

static void net_if_event_handler(struct net_mgmt_event_callback *cb,
				 uint64_t mgmt_event, struct net_if *iface)
{
	/* Only handle events for our DECT interface */
	if (iface != dect_iface) {
		return;
	}
	if (mgmt_event == NET_EVENT_IF_UP) {
		LOG_INF("DECT NR+ interface is UP with local IPv6 addressing");
		dect_connected = true;
		hello_dect_mac_print_network_info(iface);

		/* Start UDP listener */
		hello_dect_mac_start_udp_listener();

		/* Start demo work and schedule peer resolution */
		k_work_schedule(&tx_work, K_SECONDS(5));  /* First run after 5 seconds */

#if defined(CONFIG_DK_LIBRARY)
		/* Turn on LED 1 to indicate connection */
		dk_set_led_on(DK_LED1);
#endif

	} else if (mgmt_event == NET_EVENT_IF_DOWN) {
		LOG_INF("DECT NR+ interface is DOWN");
		dect_connected = false;
		peer_resolved = false;
#if defined(CONFIG_HELLO_DECT_TEXT)
		text_roster_clear();
#endif
		/* Reset message counter for new session */
		message_counter = 0;
		hello_dect_mac_stop_udp_listener();
		k_work_cancel_delayable(&tx_work);

#if defined(CONFIG_DK_LIBRARY)
		/* Turn off LED 1 to indicate disconnection */
		dk_set_led_off(DK_LED1);
#endif
	}
}

#if defined(CONFIG_DK_LIBRARY)
static void button_handler(uint32_t button_states, uint32_t has_changed)
{
	int ret;

	if (has_changed & button_states & DK_BTN1_MSK) {
		LOG_INF("Button 1 pressed - initiating connection");
		ret = conn_mgr_if_connect(dect_iface);
		if (ret < 0) {
			LOG_ERR("Failed to initiate connection: %d", ret);
		} else {
			LOG_INF("Connection initiated");
		}
	}

	if (has_changed & button_states & DK_BTN2_MSK) {
		LOG_INF("Button 2 pressed - disconnecting");
		ret = conn_mgr_if_disconnect(dect_iface);
		if (ret < 0) {
			LOG_ERR("Failed to disconnect: %d", ret);
		} else {
			LOG_INF("Disconnect initiated");
		}
	}
}
#endif

static void hello_dect_mac_set_hostname(void)
{
	if (net_hostname_set(local_hostname, strlen(local_hostname))) {
		LOG_ERR("Failed to set hostname %s", local_hostname);
	} else {
		LOG_INF("Hostname set to: %s", local_hostname);
	}
}

int main(void)
{
	int err;

	LOG_INF("=== Hello DECT NR+ Sample Application ===");
	LOG_INF("Device type: %s", DEVICE_TYPE_STR);

	/* Set hostname based on device type */
	hello_dect_mac_set_hostname();

	/* Setup network management callbacks for L4 connected/disconnected events */
	net_mgmt_init_event_callback(&net_conn_mgr_cb, net_conn_mgr_event_handler,
				     NET_EVENT_L4_CONNECTED | NET_EVENT_L4_DISCONNECTED);
	net_mgmt_add_event_callback(&net_conn_mgr_cb);

	net_mgmt_init_event_callback(&net_if_cb,
				     net_if_event_handler,
				     (NET_EVENT_IF_UP |
				      NET_EVENT_IF_DOWN));
	net_mgmt_add_event_callback(&net_if_cb);

#if defined(CONFIG_HELLO_DECT_TEXT)
	/* Track associations: the FT's list of PTs, and a PT's FT */
	net_mgmt_init_event_callback(&dect_assoc_cb, hello_dect_assoc_event_handler,
				     NET_EVENT_DECT_ASSOCIATION_CHANGED);
	net_mgmt_add_event_callback(&dect_assoc_cb);
#endif

	/* Get the DECT network interface */
	dect_iface = net_if_get_first_by_type(&NET_L2_GET_NAME(DECT));
	if (!dect_iface) {
		LOG_ERR("No DECT interface found");
		return -ENODEV;
	}

	/* Initialize modem library and this triggers DECT NR+ stack initialization */
#if defined(CONFIG_NRF_MODEM_LIB)
	err = nrf_modem_lib_init();
	if (err) {
		LOG_ERR("Failed to initialize modem library: %d", err);
		return err;
	}
#endif

#if defined(CONFIG_DK_LIBRARY)
	/* Initialize DK library for buttons and LEDs */
	err = dk_buttons_init(button_handler);
	if (err) {
		LOG_WRN("Failed to initialize buttons: %d", err);
	}

	err = dk_leds_init();
	if (err) {
		LOG_WRN("Failed to initialize LEDs: %d", err);
	} else {
		/* Initialize LEDs to OFF state */
		dk_set_led_off(DK_LED1);
		dk_set_led_off(DK_LED2);
	}
#endif

#if !defined(CONFIG_NET_L2_DECT_CONN_MGR_AUTO_CONNECT)
	/* Initiate connection using connection manager */
	LOG_INF("Initiating DECT connection...");
	err = conn_mgr_if_connect(dect_iface);
	if (err) {
		LOG_ERR("Failed to initiate connection: %d", err);
		return err;
	}
#endif
#if defined(HELLO_DECT_APP_TX)
	own_long_rd_id = hello_dect_own_long_rd_id();
#endif
#if defined(CONFIG_HELLO_DECT_TEXT)
	err = text_uart_start(hello_dect_text_line_handler);
	if (err) {
		LOG_ERR("Failed to start text messaging: %d", err);
	}
#endif
#if defined(CONFIG_HELLO_DECT_IMU_TX)
	/* Samples are only sent once connected and the FT is resolved. */
	err = imu_start(hello_dect_imu_send, own_long_rd_id);
	if (err) {
		LOG_ERR("Failed to start IMU streaming: %d", err);
	}
#endif

	LOG_INF("Hello DECT application started successfully");
#if defined(CONFIG_DK_LIBRARY)
	LOG_INF("Press button 1 to connect, button 2 to disconnect");
#endif

	/* Main application loop - run UDP receive in main thread */
	hello_dect_mac_rx_thread();

	return 0;
}
