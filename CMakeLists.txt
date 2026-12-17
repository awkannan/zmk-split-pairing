# SPDX-License-Identifier: MIT

if(CONFIG_ZMK_SPLIT_PAIRING)
  zephyr_include_directories(include)
  target_include_directories(app PRIVATE include)
  target_sources(app PRIVATE src/split_pairing.c)
  target_sources_ifdef(CONFIG_ZMK_BEHAVIOR_SPLIT_FORGET app PRIVATE src/behaviors/behavior_split_forget.c)
  target_sources_ifdef(CONFIG_ZMK_SPLIT_PAIRING_BOOT_RESET app PRIVATE src/boot_reset.c)
  target_sources_ifdef(CONFIG_ZMK_SPLIT_PAIRING_BSIM_TEST_SUPPORT app PRIVATE tests/bsim/support/bsim_support.c)
endif()
