// SPDX-License-Identifier: Apache-2.0
/*
 * Прозрачный L2-мост между ENET1 и ENET_QOS i.MX8M Plus.
 *
 * Кадры перехватываются фильтром пакетов в net_recv_data(), до стека
 * Zephyr: у DWC QoS это контекст прерывания, поэтому фильтр только ставит
 * кадр в очередь своего порта, а пересылкой занимается поток направления.
 * Кадр уходит в другой порт без копирования (тот же net_pkt). С
 * CONFIG_BRIDGE_CRYPTO поток вместо этого шифрует/расшифровывает кадр.
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/ethernet.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/net_pkt.h>
#include <zephyr/net/net_pkt_filter.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/atomic.h>
#include "bridge.h"

LOG_MODULE_REGISTER(eth_bridge, LOG_LEVEL_INF);

#define STACK_SIZE 4096

enum role {
	ROLE_PLAIN,  /* открытая сторона: входящее шифруется */
	ROLE_CIPHER, /* шифрованная сторона: входящее расшифровывается */
};

struct port {
	const char *name;
	const struct device *dev;
	enum role role;
	struct net_if *iface;
	struct port *peer;
	struct k_fifo queue;
	atomic_t queued;
	/* принято, отправлено в этот порт; отброшено: очередь, нет линка, крипто */
	atomic_t rx, tx, drop_queue, drop_link, drop_crypto;
};

#if defined(CONFIG_BRIDGE_PLAIN_ENET1)
#define PLAIN_NODE  DT_NODELABEL(enet_mac)
#define CIPHER_NODE DT_NODELABEL(eqos)
#else
#define PLAIN_NODE  DT_NODELABEL(eqos)
#define CIPHER_NODE DT_NODELABEL(enet_mac)
#endif

static struct port ports[] = {
	{ .name = "plain", .dev = DEVICE_DT_GET(PLAIN_NODE), .role = ROLE_PLAIN },
	{ .name = "cipher", .dev = DEVICE_DT_GET(CIPHER_NODE), .role = ROLE_CIPHER },
};

static struct port *port_of(struct net_if *iface)
{
	for (size_t i = 0; i < ARRAY_SIZE(ports); i++) {
		if (ports[i].iface == iface) {
			return &ports[i];
		}
	}
	return NULL;
}

/* контекст драйвера (у DWC QoS - прерывание): только очередь */
static bool capture(struct npf_test *test, struct net_pkt *pkt)
{
	struct port *in = port_of(net_pkt_iface(pkt));

	ARG_UNUSED(test);

	if (in == NULL) {
		return false; /* не порт моста: пусть обрабатывает стек */
	}

	atomic_inc(&in->rx);
	if (atomic_get(&in->queued) >= CONFIG_BRIDGE_QUEUE_DEPTH) {
		atomic_inc(&in->drop_queue);
		return true; /* NET_DROP: стек освободит кадр */
	}

	/* стек освободит свою ссылку после NET_DROP, наша уходит в очередь */
	net_pkt_ref(pkt);
	atomic_inc(&in->queued);
	k_fifo_put(&in->queue, pkt);
	return true;
}

static struct {
	struct npf_test test;
} capture_test = { .test = { .fn = capture } };

static NPF_RULE(capture_rule, NET_DROP, capture_test);

int bridge_send(struct net_if *out, struct net_pkt *pkt)
{
	struct port *p = port_of(out);

	if (!net_if_is_up(out)) {
		atomic_inc(&p->drop_link);
		net_pkt_unref(pkt);
		return -ENETDOWN;
	}

	net_pkt_set_iface(pkt, out);
	net_pkt_set_l2_bridged(pkt, true); /* заголовок уже в кадре */
	net_pkt_cursor_init(pkt);

	/* при CONFIG_NET_TC_TX_COUNT=0 отправка синхронная, ссылку забирает стек */
	net_if_queue_tx(out, pkt);
	atomic_inc(&p->tx);
	return 0;
}

static void forward_thread(void *a, void *b, void *c)
{
	struct port *in = a;
	struct net_if *out = in->peer->iface;

	ARG_UNUSED(b);
	ARG_UNUSED(c);

	while (true) {
		struct net_pkt *pkt = k_fifo_get(&in->queue, K_FOREVER);
		int rc;

		atomic_dec(&in->queued);

		if (!IS_ENABLED(CONFIG_BRIDGE_CRYPTO)) {
			(void)bridge_send(out, pkt);
			continue;
		}

		rc = in->role == ROLE_PLAIN ? bridge_encrypt(pkt, out) : bridge_decrypt(pkt, out);
		if (rc != 0) {
			atomic_inc(&in->drop_crypto);
		}
	}
}

K_THREAD_STACK_ARRAY_DEFINE(stacks, 2, STACK_SIZE);
static struct k_thread threads[2];

int main(void)
{
	for (size_t i = 0; i < ARRAY_SIZE(ports); i++) {
		struct port *p = &ports[i];

		p->iface = net_if_lookup_by_dev(p->dev);
		if (p->iface == NULL) {
			LOG_ERR("%s: no interface for %s", p->name, p->dev->name);
			return 0;
		}
		k_fifo_init(&p->queue);
	}
	ports[0].peer = &ports[1];
	ports[1].peer = &ports[0];

	if (IS_ENABLED(CONFIG_BRIDGE_CRYPTO) && bridge_crypto_init() != 0) {
		return 0;
	}

	for (size_t i = 0; i < ARRAY_SIZE(ports); i++) {
		struct port *p = &ports[i];
		int rc = net_eth_promisc_mode(p->iface, true);

		if (rc != 0 && rc != -EALREADY) {
			LOG_ERR("%s: promiscuous mode: %d", p->name, rc);
			return 0;
		}
		k_thread_create(&threads[i], stacks[i], STACK_SIZE, forward_thread, p, NULL, NULL,
				K_PRIO_COOP(CONFIG_BRIDGE_THREAD_PRIORITY), 0, K_NO_WAIT);
		k_thread_name_set(&threads[i], p->name);
		LOG_INF("%s: %s (iface %d)", p->name, p->dev->name, net_if_get_by_iface(p->iface));
	}

	npf_insert_recv_rule(&capture_rule);
	LOG_INF("bridge up, %s", IS_ENABLED(CONFIG_BRIDGE_CRYPTO) ? "encrypted" : "plain");
	return 0;
}

static int cmd_stats(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	for (size_t i = 0; i < ARRAY_SIZE(ports); i++) {
		struct port *p = &ports[i];

		shell_print(sh, "%-6s %-24s %s rx %lu tx %lu  drop: queue %lu link %lu crypto %lu",
			    p->name, p->dev->name,
			    p->iface != NULL && net_if_is_up(p->iface) ? "up  " : "down",
			    (unsigned long)atomic_get(&p->rx),
			    (unsigned long)atomic_get(&p->tx),
			    (unsigned long)atomic_get(&p->drop_queue),
			    (unsigned long)atomic_get(&p->drop_link),
			    (unsigned long)atomic_get(&p->drop_crypto));
	}
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(bridge_cmds,
	SHELL_CMD(stats, NULL, "Frame counters per port", cmd_stats),
	SHELL_SUBCMD_SET_END);
SHELL_CMD_REGISTER(bridge, &bridge_cmds, "L2 bridge", NULL);
