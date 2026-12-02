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
#include <string.h>
#include <zephyr/cache.h>
#include <zephyr/sys/device_mmio.h>
#include <fsl_clock.h>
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
	/* принято, отправлено в этот порт; отброшено: очередь, нет линка,
	 * длиннее NET_ETH_MAX_FRAME_SIZE, крипто
	 */
	atomic_t rx, tx, drop_queue, drop_link, drop_size, drop_crypto;
	/* поток этого входа: кадров обработано, циклов таймера на обработку */
	uint64_t fwd_frames, fwd_cycles;
	/* максимальная глубина очереди с последнего сброса */
	atomic_t queued_max;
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
	atomic_val_t depth = atomic_inc(&in->queued) + 1;

	if (depth > atomic_get(&in->queued_max)) {
		atomic_set(&in->queued_max, depth);
	}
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

	/* драйвер ENET1 копирует кадр в буфер NET_ETH_MAX_FRAME_SIZE без проверки */
	if (net_pkt_get_len(pkt) > NET_ETH_MAX_FRAME_SIZE) {
		atomic_inc(&p->drop_size);
		net_pkt_unref(pkt);
		return -EMSGSIZE;
	}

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
		uint64_t t0 = k_cycle_get_64();
		int rc = 0;

		atomic_dec(&in->queued);

		if (!IS_ENABLED(CONFIG_BRIDGE_CRYPTO)) {
			(void)bridge_send(out, pkt);
		} else {
			rc = in->role == ROLE_PLAIN ? bridge_encrypt(pkt, out)
						    : bridge_decrypt(pkt, out);
		}
		if (rc != 0) {
			atomic_inc(&in->drop_crypto);
		}

		in->fwd_cycles += k_cycle_get_64() - t0;
		in->fwd_frames++;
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
		int rc = net_if_set_promisc(p->iface);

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

		shell_print(sh, "%-6s %-24s %s rx %lu tx %lu  drop: queue %lu link %lu size %lu "
			    "crypto %lu",
			    p->name, p->dev->name,
			    p->iface != NULL && net_if_is_up(p->iface) ? "up  " : "down",
			    (unsigned long)atomic_get(&p->rx),
			    (unsigned long)atomic_get(&p->tx),
			    (unsigned long)atomic_get(&p->drop_queue),
			    (unsigned long)atomic_get(&p->drop_link),
			    (unsigned long)atomic_get(&p->drop_size),
			    (unsigned long)atomic_get(&p->drop_crypto));
		shell_print(sh, "       %s -> %s: %llu frames, %llu ns/frame, queue max %ld",
			    p->name, p->peer != NULL ? p->peer->name : "?",
			    (unsigned long long)p->fwd_frames,
			    p->fwd_frames == 0U ? 0ULL :
			    (unsigned long long)k_cyc_to_ns_floor64(p->fwd_cycles) / p->fwd_frames,
			    (long)atomic_get(&p->queued_max));
	}
	return 0;
}

static int cmd_reset(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	for (size_t i = 0; i < ARRAY_SIZE(ports); i++) {
		struct port *p = &ports[i];

		atomic_clear(&p->rx);
		atomic_clear(&p->tx);
		atomic_clear(&p->drop_queue);
		atomic_clear(&p->drop_link);
		atomic_clear(&p->drop_size);
		atomic_clear(&p->drop_crypto);
		atomic_clear(&p->queued_max);
		p->fwd_frames = 0U;
		p->fwd_cycles = 0U;
	}
	shell_print(sh, "counters cleared");
	return 0;
}

#define BENCH_N 10000U

/* регистры ENET1/ENET_QOS для диагностики: отображаются один раз */
static mm_reg_t regs_enet, regs_eqos;

static void map_diag_regs(void)
{
	if (regs_enet == 0U) {
		device_map(&regs_enet, DT_REG_ADDR(DT_NODELABEL(enet)), 0x1000, K_MEM_CACHE_NONE);
	}
	if (regs_eqos == 0U) {
		device_map(&regs_eqos, DT_REG_ADDR(DT_NODELABEL(eqos)), 0x1000, K_MEM_CACHE_NONE);
	}
}

static void bench_print(const struct shell *sh, const char *what, uint64_t cycles)
{
	shell_print(sh, "  %-32s %6llu ns", what,
		    (unsigned long long)k_cyc_to_ns_floor64(cycles) / BENCH_N);
}

/* стоимость отдельных операций пути кадра, по BENCH_N повторов */
static int cmd_bench(const struct shell *sh, size_t argc, char **argv)
{
	static uint8_t src[NET_ETH_MAX_FRAME_SIZE] __aligned(64);
	static uint8_t dst[NET_ETH_MAX_FRAME_SIZE] __aligned(64);
	volatile uint32_t sink = 0U;
	uint64_t t;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	map_diag_regs();

	shell_print(sh, "per operation, %u runs:", BENCH_N);

	t = k_cycle_get_64();
	for (uint32_t i = 0U; i < BENCH_N; i++) {
		memcpy(dst, src, 1514U);
		sink += dst[i % 1514U];
	}
	bench_print(sh, "memcpy 1514 B (cached)", k_cycle_get_64() - t);

	t = k_cycle_get_64();
	for (uint32_t i = 0U; i < BENCH_N; i++) {
		sys_cache_data_flush_range(dst, 1514U);
	}
	bench_print(sh, "dcache clean 1514 B", k_cycle_get_64() - t);

	t = k_cycle_get_64();
	for (uint32_t i = 0U; i < BENCH_N; i++) {
		sys_cache_data_invd_range(dst, 1514U);
	}
	bench_print(sh, "dcache invalidate 1514 B", k_cycle_get_64() - t);

	t = k_cycle_get_64();
	for (uint32_t i = 0U; i < BENCH_N; i++) {
		sink += sys_read32(regs_enet + 0x4U); /* ENET EIR */
	}
	bench_print(sh, "ENET1 register read", k_cycle_get_64() - t);

	t = k_cycle_get_64();
	for (uint32_t i = 0U; i < BENCH_N; i++) {
		sink += sys_read32(regs_eqos + 0x110U); /* MAC_VERSION */
	}
	bench_print(sh, "ENET_QOS register read", k_cycle_get_64() - t);

	t = k_cycle_get_64();
	for (uint32_t i = 0U; i < BENCH_N; i++) {
		struct net_pkt *pkt = net_pkt_rx_alloc_with_buffer(ports[0].iface, 1514U,
								    NET_AF_UNSPEC, 0, K_NO_WAIT);

		if (pkt == NULL) {
			shell_error(sh, "net_pkt alloc failed at %u", i);
			return -ENOMEM;
		}
		net_pkt_unref(pkt);
	}
	bench_print(sh, "net_pkt rx alloc+free 1514 B", k_cycle_get_64() - t);

	t = k_cycle_get_64();
	for (uint32_t i = 0U; i < BENCH_N; i++) {
		struct net_pkt *pkt = net_pkt_rx_alloc_with_buffer(ports[0].iface, 1514U,
								    NET_AF_UNSPEC, 0, K_NO_WAIT);

		if (pkt == NULL) {
			return -ENOMEM;
		}
		(void)net_pkt_write(pkt, src, 1514U);
		net_pkt_cursor_init(pkt);
		(void)net_pkt_read(pkt, dst, 1514U);
		net_pkt_unref(pkt);
	}
	bench_print(sh, "net_pkt alloc+write+read+free", k_cycle_get_64() - t);

	ARG_UNUSED(sink);
	return 0;
}

/* регистры и счётчики MIB контроллера ENET1 (с момента его инициализации) */
static int cmd_mib(const struct shell *sh, size_t argc, char **argv)
{
	ENET_Type *e;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	map_diag_regs();
	e = (ENET_Type *)regs_enet;

	shell_print(sh, "ENET1 ECR 0x%08x (speed %s), RCR 0x%08x (FCE %u, 10T %u), "
		    "TCR 0x%08x (FDEN %u)",
		    e->ECR, (e->ECR & ENET_ECR_SPEED_MASK) != 0U ? "1000" : "10/100",
		    e->RCR, (e->RCR & ENET_RCR_FCE_MASK) != 0U,
		    (e->RCR & ENET_RCR_RMII_10T_MASK) != 0U,
		    e->TCR, (e->TCR & ENET_TCR_FDEN_MASK) != 0U);
	shell_print(sh, "  tx: packets %u ok %u deferred %u late-col %u excess-col %u "
		    "fifo-underrun %u carrier-err %u pause %u",
		    e->RMON_T_PACKETS, e->IEEE_T_FRAME_OK, e->IEEE_T_DEF, e->IEEE_T_LCOL,
		    e->IEEE_T_EXCOL, e->IEEE_T_MACERR, e->IEEE_T_CSERR, e->IEEE_T_FDXFC);
	shell_print(sh, "  rx: packets %u ok %u dropped %u fifo-overflow %u pause %u",
		    e->RMON_R_PACKETS, e->IEEE_R_FRAME_OK, e->IEEE_R_DROP, e->IEEE_R_MACERR,
		    e->IEEE_R_FDXFC);
	return 0;
}

static int cmd_cpu(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	shell_print(sh, "ARM PLL %u Hz, %u CPU(s), timer %u Hz",
		    CLOCK_GetFreq(kCLOCK_ArmPllClk), (unsigned int)arch_num_cpus(),
		    sys_clock_hw_cycles_per_sec());
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(bridge_cmds,
	SHELL_CMD(stats, NULL, "Frame counters and forwarding cost per port", cmd_stats),
	SHELL_CMD(reset, NULL, "Clear counters", cmd_reset),
	SHELL_CMD(cpu, NULL, "A53 clock and CPU count", cmd_cpu),
	SHELL_CMD(bench, NULL, "Cost of single frame-path operations", cmd_bench),
	SHELL_CMD(mib, NULL, "ENET1 MAC registers and MIB counters", cmd_mib),
	SHELL_SUBCMD_SET_END);
SHELL_CMD_REGISTER(bridge, &bridge_cmds, "L2 bridge", NULL);
