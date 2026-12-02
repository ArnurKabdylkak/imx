# SPDX-License-Identifier: Apache-2.0

if(CONFIG_ETH_IMX8MP_EQOS OR CONFIG_IMX8MP_ENET1_CLOCK_INIT)
  zephyr_library_named(imx8mp_eth)
  zephyr_library_include_directories(${ZEPHYR_BASE}/drivers/ethernet/dwc_mac
                                     ${ZEPHYR_BASE}/drivers/ethernet)
  zephyr_library_sources(imx8mp_eth_gpr.c)
  zephyr_library_sources_ifdef(CONFIG_ETH_IMX8MP_EQOS eth_imx8mp_eqos.c)
  zephyr_library_sources_ifdef(CONFIG_IMX8MP_ENET1_CLOCK_INIT imx8mp_enet1_init.c)
endif()
