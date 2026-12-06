#pragma once

#include <stdint.h>

enum {
    RTL_HARDWARE_ACCESS_CYCLE_ESTIMATE = 256,
    RTL_APU_PORT_ACCESS_CYCLE_ESTIMATE = 8
};

#ifdef __cplusplus
extern "C" {
#endif

void recomp_write_internal_reg(uint16_t register_address, uint8_t value);
uint8_t recomp_read_internal_reg(uint16_t register_address);
unsigned rtl_poll_apu_port_zero(unsigned port, uint8_t *status);

#ifdef __cplusplus
}
#endif
