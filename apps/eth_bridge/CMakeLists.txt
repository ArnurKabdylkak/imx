# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)

# EQOS glue и инициализация ENET1 для i.MX8MP
list(APPEND ZEPHYR_EXTRA_MODULES ${CMAKE_CURRENT_SOURCE_DIR}/../../zmod)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(eth_bridge)

target_sources(app PRIVATE src/main.c)

if(CONFIG_BRIDGE_CRYPTO)
  target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../tee/include
                                         ${CMAKE_CURRENT_SOURCE_DIR}/../../tee/client)
  target_sources(app PRIVATE src/crypto.c ../../tee/client/tee_cipher.c)
endif()
