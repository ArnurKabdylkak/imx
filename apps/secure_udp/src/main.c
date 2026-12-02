// SPDX-License-Identifier: Apache-2.0
/*
 * Шифрованный UDP через OP-TEE: все операции с ключом выполняет TA tee_cipher
 * в secure world. Приложение принимает записи на UDP-порт, расшифровывает их
 * в TEE и отвечает зашифрованной записью "ACK: <текст>".
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/net/socket.h>
#include <zephyr/logging/log.h>
#include <tee_cipher_ta.h>
#include "tee_cipher.h"

LOG_MODULE_REGISTER(secure_udp, LOG_LEVEL_INF);

#define PORT    CONFIG_SECURE_UDP_PORT
#define MAX_PKT 1472

/*
 * ТЕСТОВЫЙ ключ: тот же в tools/tc_peer.py. Берутся первые key_len байт,
 * поэтому подходит любому алгоритму с ключом до 64 байт. Для реальной
 * системы ключ должен вырабатываться или храниться внутри TEE.
 */
static const uint8_t test_key[64] = {
	0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
	0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f,
	0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x2b, 0x2c, 0x2d, 0x2e, 0x2f,
	0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x3b, 0x3c, 0x3d, 0x3e, 0x3f,
};

static uint8_t rx[MAX_PKT], pt[MAX_PKT], tx[MAX_PKT];

static const char *alg_name(uint8_t alg)
{
	switch (alg) {
	case TC_ALG_AES_256_GCM: return "AES-256-GCM";
	case TC_ALG_AES_256_CCM: return "AES-256-CCM";
	default: return "unknown";
	}
}

/* шифрование, расшифровка и отказ на подделанной записи */
static int self_test(void)
{
	static const char msg[] = "self-test";
	size_t rec_len = sizeof(tx), len = sizeof(pt);
	int rc;

	rc = tc_encrypt(NULL, 0, msg, sizeof(msg), tx, &rec_len);
	if (rc) {
		return rc;
	}
	rc = tc_decrypt(NULL, 0, tx, rec_len, pt, &len);
	if (rc || len != sizeof(msg) || memcmp(pt, msg, len)) {
		return rc ? rc : -EIO;
	}

	tx[rec_len - 1] ^= 1;
	len = sizeof(pt);
	if (tc_decrypt(NULL, 0, tx, rec_len, pt, &len) != -EBADMSG) {
		return -EIO;
	}
	return 0;
}

static void serve(void)
{
	struct sockaddr_in addr = {
		.sin_family = AF_INET,
		.sin_port = htons(PORT),
		.sin_addr.s_addr = htonl(INADDR_ANY),
	};
	int sock = zsock_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);

	if (sock < 0 || zsock_bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		LOG_ERR("socket/bind: %d", errno);
		return;
	}
	LOG_INF("listening on UDP %s:%d", CONFIG_NET_CONFIG_MY_IPV4_ADDR, PORT);

	while (1) {
		struct sockaddr_in peer;
		socklen_t peer_len = sizeof(peer);
		size_t len = sizeof(pt) - 1, rec_len;
		char reply[MAX_PKT];
		int n, rc;

		n = zsock_recvfrom(sock, rx, sizeof(rx), 0, (struct sockaddr *)&peer, &peer_len);
		if (n < 0) {
			continue;
		}

		rc = tc_decrypt(NULL, 0, rx, n, pt, &len);
		if (rc) {
			LOG_WRN("drop %d-byte record: %s", n,
				rc == -EBADMSG ? "authentication failed" : "bad record");
			continue;
		}
		pt[len] = '\0';
		LOG_INF("rx %d bytes -> \"%s\"", n, (char *)pt);

		len = MIN(len, sizeof(reply) - tc_overhead() - 6);
		n = snprintf(reply, sizeof(reply), "ACK: %.*s", (int)len, (char *)pt);
		rec_len = sizeof(tx);
		if (tc_encrypt(NULL, 0, reply, n, tx, &rec_len) == 0) {
			zsock_sendto(sock, tx, rec_len, 0, (struct sockaddr *)&peer, peer_len);
		}
	}
}

int main(void)
{
	struct tc_info info;
	int rc;

	rc = tc_open(&info);
	if (rc) {
		LOG_ERR("tee_cipher TA: %d", rc);
		return 0;
	}
	LOG_INF("TA tee_cipher: %s (alg 0x%02x), key %u, nonce %u, tag %u",
		alg_name(info.alg), info.alg, info.key_len, info.nonce_len, info.tag_len);

	rc = tc_set_key(test_key, info.key_len);
	if (rc) {
		LOG_ERR("set key: %d", rc);
		return 0;
	}

	rc = self_test();
	LOG_INF("self-test: %s", rc ? "FAILED" : "OK");
	if (rc) {
		return 0;
	}

	serve();
	return 0;
}
