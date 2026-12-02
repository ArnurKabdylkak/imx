/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Сменный шифр TA. Каждый файл ciphers/cipher_<name>.c определяет ровно
 * один объект cipher_impl; какой из них попадёт в TA, задаёт CFG_TA_CIPHER.
 *
 * Чтобы добавить алгоритм (свой или из GP API):
 *   1. завести TC_ALG_* в include/tee_cipher_ta.h;
 *   2. написать ciphers/cipher_<name>.c с cipher_impl;
 *   3. собрать TA с CFG_TA_CIPHER=<name>.
 * Остальной код TA, клиент в Zephyr и формат записи не меняются.
 */
#ifndef CIPHER_H
#define CIPHER_H

#include <tee_internal_api.h>

struct cipher_ops {
	uint8_t id;          /* TC_ALG_* */
	const char *name;
	uint32_t key_len;    /* байты */
	uint32_t nonce_len;  /* байты, >= 8: младшие 8 байт - счётчик */
	uint32_t tag_len;    /* байты */

	TEE_Result (*init)(void **ctx, const uint8_t *key, uint32_t key_len);
	/* out: len байт шифртекста, tag: tag_len байт */
	TEE_Result (*seal)(void *ctx, const uint8_t *nonce,
			   const uint8_t *aad, uint32_t aad_len,
			   const uint8_t *in, uint32_t len,
			   uint8_t *out, uint8_t *tag);
	/* TEE_ERROR_MAC_INVALID, если запись подделана */
	TEE_Result (*open)(void *ctx, const uint8_t *nonce,
			   const uint8_t *aad, uint32_t aad_len,
			   const uint8_t *in, uint32_t len,
			   uint8_t *out, const uint8_t *tag);
	void (*fini)(void *ctx);
};

extern const struct cipher_ops cipher_impl;

/* AEAD-алгоритмы GP API (GCM, CCM): общая реализация в cipher_gp_aead.c */
TEE_Result gp_aead_init(void **ctx, uint32_t alg, uint32_t tag_len,
			const uint8_t *key, uint32_t key_len);
TEE_Result gp_aead_seal(void *ctx, const uint8_t *nonce, uint32_t nonce_len,
			const uint8_t *aad, uint32_t aad_len,
			const uint8_t *in, uint32_t len,
			uint8_t *out, uint8_t *tag);
TEE_Result gp_aead_open(void *ctx, const uint8_t *nonce, uint32_t nonce_len,
			const uint8_t *aad, uint32_t aad_len,
			const uint8_t *in, uint32_t len,
			uint8_t *out, const uint8_t *tag);
void gp_aead_fini(void *ctx);

#endif /* CIPHER_H */
