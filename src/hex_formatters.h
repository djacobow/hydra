#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Writes a hex string to hexstr and ascii to ascii.
// The caller needs to provide those buffers, and they must be sized appropriate
// for len.
//  hexstr : len * 2 + 3 + 1. (Thre three is for up to three underscores in the output)
//  ascii  : len + 1
void bin_to_hexdump16(const char *buf, size_t len, char *hexstr, char *ascii);

// Writes the hex string to hexstr. hexstr must be preallocated and provided by the
// caller. It mst be 2x * len + 1 bytes. There's no checking!
void bin_to_hexdump_unformatted(const char *buf, size_t len, char *hexstr);

#ifdef __cplusplus
}
#endif
