
#include "hex_formatters.h"

#include <ctype.h>
#include <stdint.h>

static void byteToHex(uint8_t inb, char *hex) {
    uint8_t nibh = (inb >> 4) & 0xf;
    uint8_t nibl = (inb     ) & 0xf;
    char ochh = nibh < 10 ? '0' + nibh : 'a' + (nibh - 10);
    char ochl = nibl < 10 ? '0' + nibl : 'a' + (nibl - 10);
    *hex++ = ochh;
    *hex   = ochl;
}

// compacts format bytes as hex and possible ascii
// hex must be size 2*len + 4 and ascii must be size len + 1
void bin_to_hexdump16(const char *buf, size_t len, char *hex, char *ascii) {
    size_t maxl = 16;
    if (len > maxl) { len = maxl; }
    size_t i = 0;
    char *hexptr = hex;
    while (i < len) {
        char inb = buf[i];
        byteToHex(inb, hexptr);
        hexptr += 2;
        char asch = isprint((int)inb) ? inb : '.'; 
        if (((i % 4) == 3) && (i < (len-1))) {
            *hexptr++ = '_';
        }
        ascii[i] = asch;
        i++;
    }
    *hexptr = 0;
    ascii[i] = 0;
}
