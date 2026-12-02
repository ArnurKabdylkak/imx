/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * i.MX8M Plus IOMUXC GPR1: Ethernet interface selection for ENET1 and
 * ENET_QOS. The GPR block is not in the SoC MMU table, map it on first use.
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/device_mmio.h>
#include <zephyr/sys/util.h>
#include "imx8mp_eth_gpr.h"

#define IOMUXC_GPR_BASE 0x30340000UL
#define IOMUXC_GPR_SIZE 0x10000UL
#define IOMUXC_GPR1     0x4UL

static mm_reg_t gpr_base;
static struct k_spinlock gpr_lock;

void imx8mp_gpr1_update(uint32_t clear, uint32_t set)
{
	k_spinlock_key_t key = k_spin_lock(&gpr_lock);
	uint32_t val;

	if (gpr_base == 0U) {
		device_map(&gpr_base, IOMUXC_GPR_BASE, IOMUXC_GPR_SIZE, K_MEM_CACHE_NONE);
	}

	val = sys_read32(gpr_base + IOMUXC_GPR1);
	val = (val & ~clear) | set;
	sys_write32(val, gpr_base + IOMUXC_GPR1);

	k_spin_unlock(&gpr_lock, key);
}
