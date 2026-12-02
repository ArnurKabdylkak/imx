/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Клиент TA tee_cipher (OP-TEE). Ничего не знает об алгоритме: параметры
 * шифра берутся из TA, наружу отдаются готовые записи.
 */
#ifndef TEE_CIPHER_H
#define TEE_CIPHER_H

#include <stddef.h>
#include <stdint.h>

struct tc_info {
	uint8_t alg;        /* TC_ALG_* */
	uint32_t key_len;
	uint32_t nonce_len;
	uint32_t tag_len;
};

int tc_open(struct tc_info *info);
void tc_close(void);

/* только для отладки: ключ передаётся из normal world */
int tc_set_key(const uint8_t *key, size_t len);

/* дополнительный объём записи относительно открытого текста */
size_t tc_overhead(void);

/* *out_len: на входе размер out, на выходе длина записи/текста */
int tc_encrypt(const uint8_t *aad, size_t aad_len, const uint8_t *in, size_t len,
	       uint8_t *out, size_t *out_len);
/* -EBADMSG: запись подделана или зашифрована другим ключом/алгоритмом */
int tc_decrypt(const uint8_t *aad, size_t aad_len, const uint8_t *in, size_t len,
	       uint8_t *out, size_t *out_len);

#endif /* TEE_CIPHER_H */
