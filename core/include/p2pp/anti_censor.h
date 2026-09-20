#ifndef P2PP_ANTI_CENSOR_H
#define P2PP_ANTI_CENSOR_H

#include <stdint.h>
#include <stddef.h>

uint16_t p2pp_random_port(uint16_t min, uint16_t max);
void p2pp_random_bytes(uint8_t *buf, size_t len);
uint32_t p2pp_crc32c(const void *data, size_t len);
void p2pp_compute_node_id(uint8_t node_id[20], const uint8_t ip[4]);
void p2pp_pad_packet(uint8_t **buf, size_t *len, size_t target_min);
uint32_t p2pp_random_delay_ms(uint32_t min_ms, uint32_t max_ms);

#endif
