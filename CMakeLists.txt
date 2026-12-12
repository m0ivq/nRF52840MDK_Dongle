# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.28.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(double_press_credentials)
include(${ZEPHYR_BASE}/samples/subsys/usb/common/common.cmake)
target_sources(app PRIVATE src/main.c)

# Keep firmware updates away from the flash partition holding FIDO keys.
add_custom_target(verify_fido_storage ALL
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_uf2_storage.py
          ${CMAKE_BINARY_DIR}/zephyr/zephyr.uf2
  DEPENDS zephyr_final
  VERBATIM)

