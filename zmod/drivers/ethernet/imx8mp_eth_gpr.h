/*
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef IMX8MP_ETH_GPR_H
#define IMX8MP_ETH_GPR_H

#include <stdint.h>
#include <zephyr/sys/util.h>

/* IOMUXC_GPR_GPR1 fields (i.MX8M Plus reference manual, IOMUXC GPR) */
#define GPR1_ENET1_TX_CLK_SEL      BIT(13)
#define GPR1_ENET_QOS_INTF_SEL     GENMASK(18, 16)
#define GPR1_ENET_QOS_INTF_RGMII   (1U << 16)
#define GPR1_ENET_QOS_CLK_GEN_EN   BIT(19)
#define GPR1_ENET_QOS_CLK_TX_SEL   BIT(20)
#define GPR1_ENET_QOS_RGMII_EN     BIT(21)
#define GPR1_ENET1_RGMII_EN        BIT(22)

/* read-modify-write of IOMUXC_GPR_GPR1, safe against concurrent callers */
void imx8mp_gpr1_update(uint32_t clear, uint32_t set);

#endif /* IMX8MP_ETH_GPR_H */
