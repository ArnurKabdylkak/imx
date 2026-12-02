/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Интерфейс TA tee_cipher: общий для TA (OP-TEE), клиента (Zephyr) и
 * проверочного скрипта на ПК (tools/tc_peer.py).
 *
 * Интерфейс не зависит от алгоритма: клиент узнаёт параметры шифра через
 * TC_CMD_GET_INFO и передаёт/получает готовые записи. Сам шифр выбирается
 * при сборке TA (CFG_TA_CIPHER, см. tee/ta/sub.mk).
 *
 * Формат записи (всё, что уходит в сеть):
 *
 *   | tc_hdr (8) | nonce (nonce_len) | шифртекст (= длине открытого) | tag (tag_len) |
 *
 * Заголовок аутентифицируется: AAD = tc_hdr || AAD клиента.
 */
#ifndef TEE_CIPHER_TA_H
#define TEE_CIPHER_TA_H

#include <stdint.h>

#define TA_TEE_CIPHER_UUID                                                     \
	{ 0x7d5e0505, 0x606d, 0x4412,                                          \
	  { 0xac, 0x95, 0x21, 0xa9, 0xb8, 0xe9, 0x36, 0x89 } }

/* тот же UUID байтами, в порядке для tee_open_session_arg.uuid */
#define TA_TEE_CIPHER_UUID_BYTES                                               \
	{ 0x7d, 0x5e, 0x05, 0x05, 0x60, 0x6d, 0x44, 0x12,                      \
	  0xac, 0x95, 0x21, 0xa9, 0xb8, 0xe9, 0x36, 0x89 }

/*
 * p0: VALUE_OUTPUT  a = идентификатор алгоритма (TC_ALG_*), b = длина ключа
 * p1: VALUE_OUTPUT  a = nonce_len, b = tag_len
 */
#define TC_CMD_GET_INFO 0

/*
 * Только для отладки: загрузить ключ из normal world.
 * p0: MEMREF_INPUT  ключ (длина = key_len из GET_INFO)
 */
#define TC_CMD_SET_KEY 1

/*
 * p0: MEMREF_INPUT или NONE  AAD клиента
 * p1: MEMREF_INPUT           открытый текст
 * p2: MEMREF_OUTPUT          запись; размер = TC_HDR_LEN + nonce + текст + tag
 */
#define TC_CMD_ENCRYPT 2

/*
 * p0: MEMREF_INPUT или NONE  AAD клиента (тот же, что при шифровании)
 * p1: MEMREF_INPUT           запись
 * p2: MEMREF_OUTPUT          открытый текст
 */
#define TC_CMD_DECRYPT 3

/* идентификаторы алгоритмов в tc_hdr.alg */
#define TC_ALG_AES_256_GCM 0x01
#define TC_ALG_AES_256_CCM 0x02

#define TC_MAGIC0  'T'
#define TC_MAGIC1  'C'
#define TC_VERSION 1
#define TC_HDR_LEN 8

struct tc_hdr {
	uint8_t magic[2];
	uint8_t version;
	uint8_t alg;
	uint8_t nonce_len;
	uint8_t tag_len;
	uint8_t reserved[2];
};

#endif /* TEE_CIPHER_TA_H */
