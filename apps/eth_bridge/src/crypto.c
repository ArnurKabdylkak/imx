// SPDX-License-Identifier: Apache-2.0
/*
 * CONFIG_BRIDGE_CRYPTO: кадр открытой стороны целиком шифруется в TA
 * tee_cipher и уходит на шифрованную сторону как
 *
 *   | ff:ff:ff:ff:ff:ff | MAC порта | BRIDGE_ETHERTYPE | запись tee_cipher |
 *
 * MAC-адреса абонентов внутри записи и наружу не видны. Обратно: кадры с
 * BRIDGE_ETHERTYPE расшифровываются, остальные отбрасываются.
 *
 * Фрагментации нет: открытый кадр длиннее ETH_FRAME_MAX - 14 - overhead
 * (1468 байт для AES-GCM при CONFIG_NET_VLAN, MTU абонентов 1450 без тега)
 * отбрасывается.
 */

#include <errno.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/ethernet.h>
#include <zephyr/net/net_pkt.h>
#include "bridge.h"
#include "tee_cipher.h"

LOG_MODULE_REGISTER(bridge_crypto, LOG_LEVEL_INF);

#define ETH_HDR       sizeof(struct net_eth_hdr)
#define ETH_FRAME_MAX NET_ETH_MAX_FRAME_SIZE

/* ТЕСТОВЫЙ ключ, тот же в apps/secure_udp и tools/tc_peer.py */
static const uint8_t test_key[64] = {
	0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
	0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f,
	0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x2b, 0x2c, 0x2d, 0x2e, 0x2f,
	0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x3b, 0x3c, 0x3d, 0x3e, 0x3f,
};

/* по буферу на направление: каждое обслуживает свой поток */
static uint8_t enc_in[ETH_FRAME_MAX], enc_out[ETH_FRAME_MAX];
static uint8_t dec_in[ETH_FRAME_MAX], dec_out[ETH_FRAME_MAX];

int bridge_crypto_init(void)
{
	struct tc_info info;
	int rc;

	rc = tc_open(&info);
	if (rc != 0) {
		LOG_ERR("tee_cipher TA: %d", rc);
		return rc;
	}

	rc = tc_set_key(test_key, info.key_len);
	if (rc != 0) {
		LOG_ERR("set key: %d", rc);
		return rc;
	}

	LOG_INF("tee_cipher alg 0x%02x, max plaintext frame %zu bytes", info.alg,
		ETH_FRAME_MAX - ETH_HDR - tc_overhead());
	return 0;
}

static int send_frame(struct net_if *out, const uint8_t *hdr, size_t hdr_len,
		      const uint8_t *body, size_t body_len)
{
	struct net_pkt *pkt;

	pkt = net_pkt_alloc_with_buffer(out, hdr_len + body_len, NET_AF_UNSPEC, 0, K_NO_WAIT);
	if (pkt == NULL) {
		return -ENOMEM;
	}

	if (net_pkt_write(pkt, hdr, hdr_len) != 0 ||
	    (body_len > 0 && net_pkt_write(pkt, body, body_len) != 0)) {
		net_pkt_unref(pkt);
		return -ENOBUFS;
	}

	return bridge_send(out, pkt);
}

int bridge_encrypt(struct net_pkt *in, struct net_if *out)
{
	size_t len = net_pkt_get_len(in);
	size_t rec_len = sizeof(enc_out) - ETH_HDR;
	struct net_eth_hdr hdr;
	int rc;

	if (len + ETH_HDR + tc_overhead() > ETH_FRAME_MAX) {
		net_pkt_unref(in);
		return -EMSGSIZE;
	}

	net_pkt_cursor_init(in);
	rc = net_pkt_read(in, enc_in, len);
	net_pkt_unref(in);
	if (rc != 0) {
		return rc;
	}

	rc = tc_encrypt(NULL, 0, enc_in, len, enc_out, &rec_len);
	if (rc != 0) {
		return rc;
	}

	memset(hdr.dst.addr, 0xff, sizeof(hdr.dst.addr));
	memcpy(hdr.src.addr, net_if_get_link_addr(out)->addr, sizeof(hdr.src.addr));
	hdr.type = htons(CONFIG_BRIDGE_ETHERTYPE);

	return send_frame(out, (uint8_t *)&hdr, ETH_HDR, enc_out, rec_len);
}

int bridge_decrypt(struct net_pkt *in, struct net_if *out)
{
	size_t len = net_pkt_get_len(in);
	size_t pt_len = sizeof(dec_out);
	struct net_eth_hdr *hdr = (struct net_eth_hdr *)dec_in;
	int rc;

	if (len <= ETH_HDR || len > sizeof(dec_in)) {
		net_pkt_unref(in);
		return -EMSGSIZE;
	}

	net_pkt_cursor_init(in);
	rc = net_pkt_read(in, dec_in, len);
	net_pkt_unref(in);
	if (rc != 0) {
		return rc;
	}

	/* на шифрованной стороне принимаются только записи моста */
	if (ntohs(hdr->type) != CONFIG_BRIDGE_ETHERTYPE) {
		return -EPROTO;
	}

	rc = tc_decrypt(NULL, 0, dec_in + ETH_HDR, len - ETH_HDR, dec_out, &pt_len);
	if (rc != 0) {
		return rc;
	}
	if (pt_len < ETH_HDR) {
		return -EBADMSG;
	}

	return send_frame(out, dec_out, pt_len, NULL, 0);
}
