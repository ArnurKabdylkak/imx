/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * ENET1 (nxp,enet) clock roots and RGMII mode, as U-Boot programs them when
 * it brings up its FEC driver. Runs before the network drivers.
 */

#include <zephyr/init.h>
#include <fsl_clock.h>
#include "imx8mp_eth_gpr.h"

static int imx8mp_enet1_init(void)
{
	CLOCK_DisableClock(kCLOCK_Enet1);

	/* ENET AXI 266 MHz, ENET1 RGMII reference 125 MHz, 1588 timer 25 MHz */
	CLOCK_UpdateRoot(kCLOCK_RootEnetAxi, kCLOCK_EnetAxiRootmuxSysPll1Div3, 1U, 1U);
	CLOCK_UpdateRoot(kCLOCK_RootEnetRef, kCLOCK_EnetRefRootmuxSysPll2Div8, 1U, 1U);
	CLOCK_UpdateRoot(kCLOCK_RootEnetTimer, kCLOCK_EnetTimerRootmuxSysPll2Div10, 1U, 4U);
	CLOCK_EnableRoot(kCLOCK_RootEnetAxi);
	CLOCK_EnableRoot(kCLOCK_RootEnetRef);
	CLOCK_EnableRoot(kCLOCK_RootEnetTimer);

	imx8mp_gpr1_update(GPR1_ENET1_TX_CLK_SEL | GPR1_ENET1_RGMII_EN, GPR1_ENET1_RGMII_EN);

	CLOCK_EnableClock(kCLOCK_Sim_enet);
	CLOCK_EnableClock(kCLOCK_Enet1);

	return 0;
}

SYS_INIT(imx8mp_enet1_init, PRE_KERNEL_2, 0);
