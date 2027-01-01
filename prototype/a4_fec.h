#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { A4_FEC_BYTES = 224, A4_FEC_MAX_DATA = 16, A4_FEC_PARITY = 2 };
typedef uint8_t a4_fec_shard_t[A4_FEC_BYTES];

// One group has k data shards (1..16), then P at k and Q at k+1.
// Supply storage for all k+2 shards and zero-pad the final data shard.
// P = XOR(data[i]), Q = XOR(2^i * data[i]) in GF(256) modulo 0x11d.
bool a4_fec_encode(a4_fec_shard_t *group, unsigned k);

// Bit i marks an erased shard, including parity. Only erased shards are written.
// Invalid inputs and >2 erasures return false without modifying the group.
// This repairs known erasures, not silent corruption. Check the assembled
// JPEG's CRC32 separately over its original length, excluding padding.
bool a4_fec_recover(a4_fec_shard_t *group, unsigned k, uint32_t missing);
