/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BRIDGE_H
#define BRIDGE_H

#include <zephyr/net/net_if.h>
#include <zephyr/net/net_pkt.h>

/*
 * Преобразование кадра между портами (шифрование). Вызывается в потоке
 * пересылки. Владение in переходит функции: она отправляет новый кадр
 * через bridge_send() и освобождает in. Возвращает 0 или отрицательный
 * код ошибки (кадр отброшен).
 */
int bridge_crypto_init(void);
int bridge_encrypt(struct net_pkt *in, struct net_if *out);
int bridge_decrypt(struct net_pkt *in, struct net_if *out);

/* отправить готовый кадр (с Ethernet-заголовком) как есть; забирает pkt */
int bridge_send(struct net_if *out, struct net_pkt *pkt);

#endif /* BRIDGE_H */
