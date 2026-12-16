/* SHA-256 (FIPS 180-4), for the Mach-O CodeDirectory's page hashes. Internal. */
#ifndef LCN_VS_SHA256_H
#define LCN_VS_SHA256_H

#include <stddef.h>
#include <stdint.h>

void vs_sha256(const uint8_t *data, size_t len, uint8_t out[32]);

#endif
