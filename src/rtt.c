/**
 * @file rtt.c
 * @brief Minimal RTT output. See rtt.h for why this is hand-written.
 */

#include "rtt.h"

#include <stdint.h>
#include <string.h>

/** Size of the outgoing ring buffer. 1 KB holds a healthy burst of log lines
 *  between host polls without being significant against 768 KB of RAM. */
#define RTT_BUFFER_SIZE 1024

/** Drop new data when the buffer is full — see the note in rtt.h. */
#define RTT_MODE_NO_BLOCK_SKIP 0u

/**
 * @brief One direction of one channel.
 *
 * The field order is **fixed by the format**, not by taste — the host parses
 * this structure out of raw memory, so nothing here may be reordered, padded
 * differently, or made a different width.
 */
typedef struct {
    const char *sName;       /**< Channel name, shown by the host tool. */
    char *pBuffer;           /**< The ring buffer itself. */
    unsigned int SizeOfBuffer;
    unsigned int WrOff;      /**< Written by the target only. */
    volatile unsigned int RdOff; /**< Written by the host only. */
    unsigned int Flags;      /**< Full-buffer behaviour. */
} rtt_buffer;

/**
 * @brief The control block the host goes looking for.
 *
 * `acID` holds the magic string. The host scans the target's RAM for it, which
 * is why this must live in RAM and not be optimised away — hence `used`.
 */
typedef struct {
    char acID[16];
    int MaxNumUpBuffers;
    int MaxNumDownBuffers;
    rtt_buffer aUp[1];   /**< Target -> host. */
    rtt_buffer aDown[1]; /**< Host -> target. Unused, but the host expects the
                              array to exist, so it is declared and left idle. */
} rtt_control_block;

static char rtt_up_buffer[RTT_BUFFER_SIZE];
static char rtt_down_buffer[16];

/**
 * `used` prevents the linker discarding a block nothing in the program reads.
 * `aligned(4)` because the host reads it as 32-bit words.
 *
 * The ID string is filled in at runtime by rtt_init rather than being a static
 * initialiser. If the literal "SEGGER RTT" sat in flash as well as RAM, a host
 * scanning memory could match the flash copy — which is not a control block —
 * and then read nonsense out of whatever follows it.
 */
/*
 * The name matters. Host tools locate the control block by looking for a
 * symbol called exactly `_SEGGER_RTT` in the ELF, and only fall back to
 * scanning RAM for the magic string if it is absent. Named anything else, this
 * works but nothing finds it — the firmware runs, the LED blinks, and the log
 * is silent, which is a confusing way to spend an evening.
 *
 * The leading underscore is theirs, not a convention of ours, so the linter
 * complaint about reserved identifiers is expected here.
 */
static volatile rtt_control_block _SEGGER_RTT __attribute__((used, aligned(4)));

/* Everything below refers to it by a shorter name. */
#define rtt_cb _SEGGER_RTT

void rtt_init(void) {
    rtt_cb.MaxNumUpBuffers = 1;
    rtt_cb.MaxNumDownBuffers = 1;

    rtt_cb.aUp[0].sName = "Terminal";
    rtt_cb.aUp[0].pBuffer = rtt_up_buffer;
    rtt_cb.aUp[0].SizeOfBuffer = sizeof(rtt_up_buffer);
    rtt_cb.aUp[0].WrOff = 0;
    rtt_cb.aUp[0].RdOff = 0;
    rtt_cb.aUp[0].Flags = RTT_MODE_NO_BLOCK_SKIP;

    rtt_cb.aDown[0].sName = "Terminal";
    rtt_cb.aDown[0].pBuffer = rtt_down_buffer;
    rtt_cb.aDown[0].SizeOfBuffer = sizeof(rtt_down_buffer);
    rtt_cb.aDown[0].WrOff = 0;
    rtt_cb.aDown[0].RdOff = 0;
    rtt_cb.aDown[0].Flags = RTT_MODE_NO_BLOCK_SKIP;

    /*
     * The ID goes in last, and byte by byte.
     *
     * Last, because the host may be scanning while we initialise: a block
     * found via its magic string must already have valid pointers behind it.
     * Byte by byte, so the compiler cannot turn this into a reference to a
     * string constant sitting in flash, which would give the host a second
     * place to match.
     */
    static const char id[] = "SEGGER RTT";
    for (unsigned int i = 0; i < sizeof(rtt_cb.acID); i++) {
        rtt_cb.acID[i] = (i < sizeof(id) - 1) ? id[i] : '\0';
    }
}

/**
 * @brief Bytes that can be written before catching up with the host.
 *
 * One slot is always left empty. Without that, a completely full buffer and a
 * completely empty one both have WrOff == RdOff, and neither side could tell
 * them apart.
 */
static unsigned int rtt_space_available(void) {
    unsigned int rd = rtt_cb.aUp[0].RdOff;
    unsigned int wr = rtt_cb.aUp[0].WrOff;

    if (rd > wr) {
        return rd - wr - 1u;
    }
    return rtt_cb.aUp[0].SizeOfBuffer - (wr - rd) - 1u;
}

void rtt_write(const void *data, size_t length) {
    const char *source = (const char *)data;

    if (length == 0u) {
        return;
    }

    unsigned int available = rtt_space_available();
    if (length > available) {
        /* Drop rather than block. A partial line is more useful than a hang,
         * and the host will see the gap in sequence numbers if it cares. */
        length = available;
        if (length == 0u) {
            return;
        }
    }

    unsigned int wr = rtt_cb.aUp[0].WrOff;
    unsigned int size = rtt_cb.aUp[0].SizeOfBuffer;
    unsigned int to_end = size - wr;

    if (length <= to_end) {
        memcpy(rtt_up_buffer + wr, source, length);
        wr += length;
        if (wr == size) {
            wr = 0u;
        }
    } else {
        /* Wraps: copy up to the end, then the remainder at the start. */
        memcpy(rtt_up_buffer + wr, source, to_end);
        memcpy(rtt_up_buffer, source + to_end, length - to_end);
        wr = length - to_end;
    }

    /*
     * Publish the new write offset only after the data is in place.
     *
     * The host is reading this memory concurrently over SWD. If the offset
     * became visible first, the host would be entitled to read bytes we had
     * not written yet. The barrier makes the ordering explicit rather than
     * relying on the compiler and the store buffer to happen to agree with us.
     */
    __asm volatile("dmb 0xF" ::: "memory");
    rtt_cb.aUp[0].WrOff = wr;
}

void rtt_print(const char *string) {
    rtt_write(string, strlen(string));
}

void rtt_println(const char *string) {
    rtt_write(string, strlen(string));
    rtt_write("\r\n", 2);
}

void rtt_print_int(int value) {
    /* Enough for -2147483648 plus a terminator. */
    char digits[12];
    unsigned int index = sizeof(digits);
    unsigned int magnitude;

    if (value < 0) {
        /* Negated as unsigned: -INT_MIN does not fit in an int, so doing this
         * in signed arithmetic would be undefined behaviour for exactly one
         * input, which is the sort of bug that survives every test. */
        magnitude = (unsigned int)(-(long)value);
    } else {
        magnitude = (unsigned int)value;
    }

    do {
        digits[--index] = (char)('0' + (magnitude % 10u));
        magnitude /= 10u;
    } while (magnitude != 0u);

    if (value < 0) {
        digits[--index] = '-';
    }

    rtt_write(digits + index, sizeof(digits) - index);
}

void rtt_print_hex(unsigned int value) {
    static const char lookup[] = "0123456789abcdef";
    char text[10];

    text[0] = '0';
    text[1] = 'x';
    for (unsigned int i = 0; i < 8u; i++) {
        text[2 + i] = lookup[(value >> ((7u - i) * 4u)) & 0xFu];
    }

    rtt_write(text, sizeof(text));
}
