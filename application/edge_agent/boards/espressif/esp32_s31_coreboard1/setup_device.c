/* SPDX-License-Identifier: Apache-2.0 */

/* The only board-manager device, D7, is opt-in. Do not probe the audio
 * hardware during provisioning. The realtime service owns I2C0 and I2S0. */
#include "esp_board_manager_includes.h"
