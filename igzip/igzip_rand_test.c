/**********************************************************************
  Copyright(c) 2011-2016 Intel Corporation All rights reserved.

  Redistribution and use in source and binary forms, with or without
  modification, are permitted provided that the following conditions
  are met:
    * Redistributions of source code must retain the above copyright
      notice, this list of conditions and the following disclaimer.
    * Redistributions in binary form must reproduce the above copyright
      notice, this list of conditions and the following disclaimer in
      the documentation and/or other materials provided with the
      distribution.
    * Neither the name of Intel Corporation nor the names of its
      contributors may be used to endorse or promote products derived
      from this software without specific prior written permission.

  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
  "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
  LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
  A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
  OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
  SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
  LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
  DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
  THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
  (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
  OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
**********************************************************************/

#define _FILE_OFFSET_BITS 64
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <stdarg.h>
#include <inttypes.h>

#include "igzip_lib.h"
#include "checksum_test_ref.h"
#include "inflate_std_vects.h"
#include <math.h>
#include "test.h"
#include "unaligned.h"

#ifdef HAVE_GETOPT
#include <getopt.h>
#endif

#ifndef RANDOMS
#define RANDOMS 0x40
#endif
#ifndef TEST_SEED
#define TEST_SEED 0x1234
#endif

#define MAX_BITS_COUNT 20
#define MIN_BITS_COUNT 8

#define IBUF_SIZE (1024 * 1024)

#define MAX_LARGE_COMP_BUF_SIZE (1024 * 1024)

#define PAGE_SIZE 4 * 1024

#define MAX_FILE_SIZE 0x7fff8fff

#define str1 "Short test string"
#define str2                                                                                       \
        "one two three four five six seven eight nine ten eleven twelve "                          \
        "thirteen fourteen fifteen sixteen"

#define TYPE0_HDR_SIZE 5     /* Size of a type 0 blocks header in bytes */
#define TYPE0_MAX_SIZE 65535 /* Max length of a type 0 block in bytes (excludes the header) */

#define MAX_LOOPS 20
/* Defines for the possible error conditions */
enum IGZIP_TEST_ERROR_CODES {
        IGZIP_COMP_OK = 0,

        MALLOC_FAILED,
        FILE_READ_FAILED,

        COMPRESS_INCORRECT_STATE,
        COMPRESS_INPUT_STREAM_INTEGRITY_ERROR,
        COMPRESS_OUTPUT_STREAM_INTEGRITY_ERROR,
        COMPRESS_END_OF_STREAM_NOT_SET,
        COMPRESS_ALL_INPUT_FAIL,
        COMPRESS_OUT_BUFFER_OVERFLOW,
        COMPRESS_LOOP_COUNT_OVERFLOW,
        COMPRESS_GENERAL_ERROR,

        INFLATE_END_OF_INPUT,
        INFLATE_INVALID_BLOCK_HEADER,
        INFLATE_INVALID_SYMBOL,
        INFLATE_OUT_BUFFER_OVERFLOW,
        INFLATE_LEFTOVER_INPUT,
        INFLATE_INCORRECT_OUTPUT_SIZE,
        INFLATE_INVALID_LOOK_BACK_DISTANCE,
        INFLATE_INPUT_STREAM_INTEGRITY_ERROR,
        INFLATE_OUTPUT_STREAM_INTEGRITY_ERROR,
        INVALID_GZIP_HEADER,
        INCORRECT_GZIP_TRAILER,
        INVALID_ZLIB_HEADER,
        INCORRECT_ZLIB_TRAILER,

        UNSUPPORTED_METHOD,

        INFLATE_GENERAL_ERROR,

        INVALID_FLUSH_ERROR,

        OVERFLOW_TEST_ERROR,
        RESULT_ERROR
};

static const uint32_t hdr_bytes = 300;

static const uint32_t gzip_trl_bytes = 8;
static const uint32_t zlib_trl_bytes = 4;
static const uint32_t gzip_extra_bytes = 18; /* gzip_hdr_bytes + gzip_trl_bytes */
static const uint32_t zlib_extra_bytes = 6;  /* zlib_hdr_bytes + zlib_trl_bytes */

int inflate_type = 0;

struct isal_hufftables *hufftables = NULL;
struct isal_hufftables *hufftables_subset = NULL;

#define HISTORY_SIZE 32 * 1024
#define MIN_LENGTH   3
#define MIN_DIST     1

struct test_options {
        int test_seed;
        int randoms;
        int do_large_test;
        int verbose;
};

struct test_options options;

void
init_options(void)
{
        options.test_seed = TEST_SEED;
        options.randoms = RANDOMS;
        options.do_large_test = 1;
#ifdef TEST_VERBOSE
        options.verbose = 1;
#else
        options.verbose = 0;
#endif
}

void
usage(void)
{
        fprintf(stderr, "Usage: igzip_rand_test [options] [FILES]\n"
                        "  -h          help, print this message\n"
                        "  -l          turn off large input test\n"
                        "  -r <iter>   number of randoms for each test\n"
                        "  -s <seed>   set rand() test seed\n"
                        "  -v          enable verbose test log\n");
        exit(1);
}

size_t
parse_options(int argc, char *argv[])
{
        init_options();
#ifdef HAVE_GETOPT
        int c;
        char optstring[] = "hlr:s:v";
        while ((c = getopt(argc, argv, optstring)) != -1) {
                switch (c) {
                case 'l':
                        options.do_large_test = 0;
                        break;
                case 'r':
                        options.randoms = atoi(optarg);
                        break;
                case 's':
                        options.test_seed = atoi(optarg);
                        break;
                case 'v':
                        options.verbose = 1;
                        break;
                case 'h':
                default:
                        usage();
                        break;
                }
        }
        return optind;
#else
        return 1;
#endif
}

/* Create random compressible data. This is achieved by randomly choosing a
 * random character, or to repeat previous data in the stream for a random
 * length and look back distance. The probability of a random character or a
 * repeat being chosen is semi-randomly chosen by setting max_repeat_data to be
 * differing values */
void
create_rand_repeat_data(uint8_t *data, int size)
{
        uint32_t next_data;
        uint8_t *data_start = data;
        uint32_t length, distance;
        uint32_t symbol_count = rand() % 255 + 1, swaps_left, tmp;
        uint32_t max_repeat_data = symbol_count;
        uint8_t symbols[256], *symbols_next, swap_val;

        /* An array of the powers of 2 (except the final element which is 0) */
        const uint32_t power_of_2_array[] = {
                0x00000001, 0x00000002, 0x00000004, 0x00000008, 0x00000010, 0x00000020, 0x00000040,
                0x00000080, 0x00000100, 0x00000200, 0x00000400, 0x00000800, 0x00001000, 0x00002000,
                0x00004000, 0x00008000, 0x00010000, 0x00020000, 0x00040000, 0x00080000, 0x00100000,
                0x00200000, 0x00400000, 0x00800000, 0x01000000, 0x02000000, 0x04000000, 0x08000000,
                0x10000000, 0x20000000, 0x40000000, 0x00000000
        };

        uint32_t power = (uint32_t) (rand() % (sizeof(power_of_2_array) / sizeof(uint32_t)));

        if (symbol_count > 128) {
                memset(symbols, 1, sizeof(symbols));
                swap_val = 0;
                swaps_left = 256 - symbol_count;
        } else {
                memset(symbols, 0, sizeof(symbols));
                swap_val = 1;
                swaps_left = symbol_count;
        }

        while (swaps_left > 0) {
                tmp = rand() % 256;
                if (symbols[tmp] != swap_val) {
                        symbols[tmp] = swap_val;
                        swaps_left--;
                }
        }

        symbols_next = symbols;
        for (tmp = 0; tmp < 256; tmp++) {
                if (symbols[tmp]) {
                        *symbols_next = tmp;
                        symbols_next++;
                }
        }

        max_repeat_data += power_of_2_array[power];

        if (size > 0) {
                size--;
                *data++ = rand();
        }

        while (size > 0) {
                next_data = rand() % max_repeat_data;
                if (next_data < symbol_count) {
                        *data++ = symbols[next_data];
                        size--;
                } else if (size < 3) {
                        *data++ = symbols[rand() % symbol_count];
                        size--;
                } else {
                        length = (rand() % 256) + MIN_LENGTH;
                        if (length > (uint32_t) size)
                                length = (rand() % (size - 2)) + MIN_LENGTH;

                        distance = (rand() % HISTORY_SIZE) + MIN_DIST;
                        if (distance > (uint32_t) (data - data_start))
                                distance = (rand() % (uint32_t) (data - data_start)) + MIN_DIST;
                        size -= length;
                        if (distance <= length) {
                                while (length-- > 0) {
                                        *data = *(data - distance);
                                        data++;
                                }
                        } else {
                                memcpy(data, data - distance, length);
                                data += length;
                        }
                }
        }
}

void
create_rand_dict(uint8_t *dict, uint32_t dict_len, uint8_t *buf, uint32_t buf_len)
{
        uint32_t dict_chunk_size, buf_chunk_size;
        while (dict_len > 0) {
                dict_chunk_size = rand() % IGZIP_K;
                dict_chunk_size = (dict_len >= dict_chunk_size) ? dict_chunk_size : dict_len;

                buf_chunk_size = rand() % IGZIP_K;
                buf_chunk_size = (buf_len >= buf_chunk_size) ? buf_chunk_size : buf_len;

                if (rand() % 3 == 0 && buf_len >= dict_len)
                        memcpy(dict, buf, dict_chunk_size);
                else
                        create_rand_repeat_data(dict, dict_chunk_size);

                dict_len -= dict_chunk_size;
                dict += dict_chunk_size;
                buf_len -= buf_chunk_size;
                buf += buf_chunk_size;
        }
}

int
get_rand_data_length(void)
{
        int max_mask = (1 << ((rand() % (MAX_BITS_COUNT - MIN_BITS_COUNT)) + MIN_BITS_COUNT)) - 1;
        return rand() & max_mask;
}

int
get_rand_level(void)
{
        return ISAL_DEF_MIN_LEVEL + rand() % (ISAL_DEF_MAX_LEVEL - ISAL_DEF_MIN_LEVEL + 1);
}

int
get_rand_level_buf_size(int level)
{
        int size;
        switch (level) {
        case 3:
                size = rand() % IBUF_SIZE + ISAL_DEF_LVL3_MIN;
                break;
        case 2:
                size = rand() % IBUF_SIZE + ISAL_DEF_LVL2_MIN;
                break;
        case 1:
        default:
                size = rand() % IBUF_SIZE + ISAL_DEF_LVL1_MIN;
        }
        return size;
}

void
print_error(int error_code)
{
        switch (error_code) {
        case IGZIP_COMP_OK:
                break;
        case MALLOC_FAILED:
                printf("error: failed to allocate memory\n");
                break;
        case FILE_READ_FAILED:
                printf("error: failed to read in file\n");
                break;
        case COMPRESS_INCORRECT_STATE:
                printf("error: incorrect stream internal state\n");
                break;
        case COMPRESS_INPUT_STREAM_INTEGRITY_ERROR:
                printf("error: inconsistent stream input buffer\n");
                break;
        case COMPRESS_OUTPUT_STREAM_INTEGRITY_ERROR:
                printf("error: inconsistent stream output buffer\n");
                break;
        case COMPRESS_END_OF_STREAM_NOT_SET:
                printf("error: end of stream not set\n");
                break;
        case COMPRESS_ALL_INPUT_FAIL:
                printf("error: not all input data compressed\n");
                break;
        case COMPRESS_OUT_BUFFER_OVERFLOW:
                printf("error: output buffer overflow while compressing data\n");
                break;
        case COMPRESS_GENERAL_ERROR:
                printf("error: compression failed\n");
                break;
        case INFLATE_END_OF_INPUT:
                printf("error: did not decompress all input\n");
                break;
        case INFLATE_INVALID_BLOCK_HEADER:
                printf("error: invalid header\n");
                break;
        case INFLATE_INVALID_SYMBOL:
                printf("error: invalid symbol found when decompressing input\n");
                break;
        case INFLATE_OUT_BUFFER_OVERFLOW:
                printf("error: output buffer overflow while decompressing data\n");
                break;
        case INFLATE_GENERAL_ERROR:
                printf("error: decompression failed\n");
                break;
        case INFLATE_LEFTOVER_INPUT:
                printf("error: the trailer of igzip output contains junk\n");
                break;
        case INFLATE_INCORRECT_OUTPUT_SIZE:
                printf("error: incorrect amount of data was decompressed\n");
                break;
        case INFLATE_INVALID_LOOK_BACK_DISTANCE:
                printf("error: invalid look back distance found while decompressing\n");
                break;
        case INFLATE_INPUT_STREAM_INTEGRITY_ERROR:
                printf("error: inconsistent input buffer\n");
                break;
        case INFLATE_OUTPUT_STREAM_INTEGRITY_ERROR:
                printf("error: inconsistent output buffer\n");
                break;
        case INVALID_GZIP_HEADER:
                printf("error: incorrect gzip header found when inflating data\n");
                break;
        case INCORRECT_GZIP_TRAILER:
                printf("error: incorrect gzip trailer found when inflating data\n");
                break;
        case INVALID_ZLIB_HEADER:
                printf("error: incorrect zlib header found when inflating data\n");
                break;
        case INCORRECT_ZLIB_TRAILER:
                printf("error: incorrect zlib trailer found when inflating data\n");
                break;
        case UNSUPPORTED_METHOD:
                printf("error: invalid compression method in wrapper header\n");
                break;
        case INVALID_FLUSH_ERROR:
                printf("error: invalid flush did not cause compression to error\n");
                break;
        case RESULT_ERROR:
                printf("error: decompressed data is not the same as the compressed data\n");
                break;
        case OVERFLOW_TEST_ERROR:
                printf("error: overflow undetected\n");
                break;
        default:
                printf("error: unknown error code\n");
        }
}

void
print_uint8_t(uint8_t *array, uint64_t length)
{
        const int line_size = 16;
        int i;

        printf("Length = %" PRIu64 "", length);
        for (i = 0; i < length; i++) {
                if ((i % line_size) == 0)
                        printf("\n0x%08x\t", i);
                else
                        printf(" ");
                printf("0x%02x,", array[i]);
        }
        printf("\n");
}

void
log_print(char *format, ...)
{
        va_list args;
        va_start(args, format);

        if (options.verbose)
                vfprintf(stdout, format, args);

        va_end(args);
}

void
log_uint8_t(uint8_t *array, uint64_t length)
{
        if (options.verbose)
                print_uint8_t(array, length);
}

void
log_error(int error_code)
{
        if (options.verbose)
                print_error(error_code);
}

uint32_t
check_gzip_trl(uint64_t gzip_trl, uint32_t inflate_crc, uint8_t *uncompress_buf,
               uint32_t uncompress_len)
{
        uint64_t trl;
        uint32_t crc, ret = 0;

        crc = crc32_gzip_refl_ref(0, uncompress_buf, uncompress_len);
        trl = ((uint64_t) uncompress_len << 32) | crc;

        if (crc != inflate_crc || trl != gzip_trl)
                ret = INCORRECT_GZIP_TRAILER;

        return ret;
}

uint32_t
check_zlib_trl(uint32_t zlib_trl, uint32_t inflate_adler, uint8_t *uncompress_buf,
               uint32_t uncompress_len)
{
        uint32_t trl, ret = 0;
        uint32_t adler;

        adler = adler_ref(1, uncompress_buf, uncompress_len);

        trl = (adler >> 24) | ((adler >> 8) & 0xFF00) | (adler << 24) | ((adler & 0xFF00) << 8);

        if (adler != inflate_adler || trl != zlib_trl) {
                ret = INCORRECT_ZLIB_TRAILER;
        }

        return ret;
}

int
inflate_stateless_pass(uint8_t *compress_buf, uint64_t compress_len, uint8_t *uncompress_buf,
                       uint32_t *uncompress_len, uint32_t gzip_flag)
{
        struct inflate_state state;
        int ret = 0, offset = 0;
        struct isal_gzip_header gz_hdr;
        struct isal_zlib_header z_hdr;

        state.next_in = compress_buf;
        state.avail_in = (uint32_t) compress_len;
        state.next_out = uncompress_buf;
        state.avail_out = *uncompress_len;

        if (gzip_flag == IGZIP_GZIP) {
                if (rand() % 2 == 0) {
                        memset(&gz_hdr, 0, sizeof(gz_hdr));
                        isal_inflate_reset(&state);
                        state.tmp_in_size = 0;
                        gzip_flag = ISAL_GZIP_NO_HDR_VER;

                        if (isal_read_gzip_header(&state, &gz_hdr) != 0)
                                return INVALID_GZIP_HEADER;
                }
        } else if (gzip_flag == IGZIP_ZLIB) {
                if (rand() % 2 == 0) {
                        memset(&z_hdr, 0, sizeof(z_hdr));
                        isal_inflate_reset(&state);
                        gzip_flag = ISAL_ZLIB_NO_HDR_VER;
                        if (isal_read_zlib_header(&state, &z_hdr) != 0)
                                return INVALID_ZLIB_HEADER;
                }
        }

        state.crc_flag = gzip_flag;

        ret = isal_inflate_stateless(&state);

        *uncompress_len = state.total_out;

        if (gzip_flag) {
                if (gzip_flag == IGZIP_GZIP || gzip_flag == IGZIP_GZIP_NO_HDR ||
                    gzip_flag == ISAL_GZIP_NO_HDR_VER) {
                        if (gzip_flag == IGZIP_GZIP || gzip_flag == ISAL_GZIP_NO_HDR_VER)
                                offset = gzip_trl_bytes;

                        if (!ret)
                                ret = check_gzip_trl(load_le_u64(state.next_in - offset), state.crc,
                                                     uncompress_buf, *uncompress_len);
                        else if (ret == ISAL_INCORRECT_CHECKSUM)
                                ret = INCORRECT_GZIP_TRAILER;
                        state.avail_in -= (gzip_trl_bytes - offset);
                } else if (gzip_flag == IGZIP_ZLIB || gzip_flag == IGZIP_ZLIB_NO_HDR ||
                           gzip_flag == ISAL_ZLIB_NO_HDR_VER) {
                        if (gzip_flag == IGZIP_ZLIB || gzip_flag == ISAL_ZLIB_NO_HDR_VER)
                                offset = zlib_trl_bytes;

                        if (!ret)
                                ret = check_zlib_trl(load_le_u32(state.next_in - offset), state.crc,
                                                     uncompress_buf, *uncompress_len);
                        else if (ret == ISAL_INCORRECT_CHECKSUM)
                                ret = INCORRECT_ZLIB_TRAILER;
                        state.avail_in -= (zlib_trl_bytes - offset);
                }
        }

        if (ret == 0 && state.avail_in != 0)
                ret = INFLATE_LEFTOVER_INPUT;

        return ret;
}

/* Check if that the state of the data stream is consistent */
int
inflate_state_valid_check(struct inflate_state *state, uint8_t *in_buf, uint32_t in_size,
                          uint8_t *out_buf, uint32_t out_size, uint32_t in_processed,
                          uint32_t out_processed, uint32_t data_size)
{
        uint32_t in_buffer_size, total_out, out_buffer_size;

        in_buffer_size =
                (in_size == 0) ? 0 : (uint32_t) (state->next_in - in_buf) + state->avail_in;

        /* Check for a consistent amount of data processed */
        if (in_buffer_size != in_size)
                return INFLATE_INPUT_STREAM_INTEGRITY_ERROR;

        total_out = (out_size == 0) ? out_processed
                                    : out_processed + (uint32_t) (state->next_out - out_buf);
        out_buffer_size =
                (out_size == 0) ? 0 : (uint32_t) (state->next_out - out_buf) + state->avail_out;

        /* Check for a consistent amount of data compressed */
        if (total_out != state->total_out || out_buffer_size != out_size)
                return INFLATE_OUTPUT_STREAM_INTEGRITY_ERROR;

        return 0;
}

/* Performs compression with checks to discover and verify the state of the
 * stream
 * state: inflate data structure which has been initialized to use
 * in_buf and out_buf as the buffers
 * compress_len: size of all input compressed data
 * data_size: size of all available output buffers
 * in_buf: next buffer of data to be inflated
 * in_size: size of in_buf
 * out_buf: next out put buffer where data is stored
 * out_size: size of out_buf
 * in_processed: the amount of input data which has been loaded into buffers
 * to be inflated, this includes the data in in_buf
 * out_processed: the amount of output data which has been decompressed and stored,
 * this does not include the data in the current out_buf
 */
int
isal_inflate_with_checks(struct inflate_state *state, uint32_t compress_len, uint32_t data_size,
                         uint8_t *in_buf, uint32_t in_size, uint32_t in_processed, uint8_t *out_buf,
                         uint32_t out_size, uint32_t out_processed)
{
        int ret, stream_check = 0;

        ret = isal_inflate(state);

        /* Verify the stream is in a valid state when no errors occurred */
        if (ret >= 0) {
                stream_check = inflate_state_valid_check(state, in_buf, in_size, out_buf, out_size,
                                                         in_processed, out_processed, data_size);
        }

        if (stream_check != 0)
                return stream_check;

        return ret;
}

int
inflate_multi_pass(uint8_t *compress_buf, uint64_t compress_len, uint8_t *uncompress_buf,
                   uint32_t *uncompress_len, uint32_t gzip_flag, uint8_t *dict, uint32_t dict_len,
                   uint32_t hist_bits)
{
        struct inflate_state *state = NULL;
        int ret = 0;
        uint8_t *comp_tmp = NULL, *uncomp_tmp = NULL;
        uint32_t comp_tmp_size = 0, uncomp_tmp_size = 0;
        uint32_t comp_processed = 0, uncomp_processed = 0;
        int32_t read_in_old = 0;
        uint32_t reset_test_flag = 0;

        state = malloc(sizeof(struct inflate_state));
        if (state == NULL) {
                printf("Failed to allocate memory\n");
                exit(1);
        }

        create_rand_repeat_data((uint8_t *) state, sizeof(*state));
        isal_inflate_init(state);

        if (rand() % 4 == 0) {
                /* Test reset */
                reset_test_flag = 1;
                create_rand_repeat_data((uint8_t *) state, sizeof(*state));
        }

        if (gzip_flag == IGZIP_GZIP_NO_HDR) {
                if (rand() % 2 == 0)
                        compress_len -= gzip_trl_bytes;
                else
                        gzip_flag = ISAL_GZIP_NO_HDR_VER;
        } else if (gzip_flag == IGZIP_ZLIB_NO_HDR) {
                if (rand() % 2 == 0)
                        compress_len -= zlib_trl_bytes;
                else
                        gzip_flag = ISAL_ZLIB_NO_HDR_VER;
        }

        state->next_in = NULL;
        state->next_out = NULL;
        state->avail_in = 0;
        state->avail_out = 0;
        state->crc_flag = gzip_flag;
        state->hist_bits = hist_bits;

        if (reset_test_flag)
                isal_inflate_reset(state);

        if (dict != NULL)
                isal_inflate_set_dict(state, dict, dict_len);

        while (1) {
                if (state->avail_in == 0) {
                        comp_tmp_size = rand() % (compress_len + 1);

                        if (comp_tmp_size >= compress_len - comp_processed)
                                comp_tmp_size = (uint32_t) (compress_len - comp_processed);

                        if (comp_tmp_size != 0) {
                                if (comp_tmp != NULL)
                                        free(comp_tmp);

                                comp_tmp = malloc(comp_tmp_size);

                                if (comp_tmp == NULL) {
                                        printf("Failed to allocate memory\n");
                                        ret = MALLOC_FAILED;
                                        goto exit_in_multi_pass;
                                }

                                memcpy(comp_tmp, compress_buf + comp_processed, comp_tmp_size);
                                comp_processed += comp_tmp_size;

                                state->next_in = comp_tmp;
                                state->avail_in = comp_tmp_size;
                        }
                }

                if (state->avail_out == 0) {
                        /* Save uncompressed data into uncompress_buf */
                        if (uncomp_tmp != NULL) {
                                memcpy(uncompress_buf + uncomp_processed, uncomp_tmp,
                                       uncomp_tmp_size);
                                uncomp_processed += uncomp_tmp_size;
                        }

                        uncomp_tmp_size = rand() % (*uncompress_len + 1);

                        /* Limit size of buffer to be smaller than maximum */
                        if (uncomp_tmp_size > *uncompress_len - uncomp_processed)
                                uncomp_tmp_size = *uncompress_len - uncomp_processed;

                        if (uncomp_tmp_size != 0) {

                                if (uncomp_tmp != NULL) {
                                        fflush(0);
                                        free(uncomp_tmp);
                                }

                                uncomp_tmp = malloc(uncomp_tmp_size);
                                if (uncomp_tmp == NULL) {
                                        printf("Failed to allocate memory\n");
                                        ret = MALLOC_FAILED;
                                        goto exit_in_multi_pass;
                                }
                                memset(uncomp_tmp, 0, uncomp_tmp_size);

                                state->avail_out = uncomp_tmp_size;
                                state->next_out = uncomp_tmp;
                        }
                }

                log_print("Pre inflate\n");
                log_print("compressed_size = 0x%05lx, in_processed = 0x%05x, in_size = 0x%05x, "
                          "avail_in = 0x%05x\n",
                          compress_len, comp_processed, comp_tmp_size, state->avail_in);
                log_print("data_size       = 0x%05x, out_processed  = 0x%05x, out_size  = 0x%05x, "
                          "avail_out  = 0x%05x, total_out  = 0x%05x\n",
                          *uncompress_len, uncomp_processed, uncomp_tmp_size, state->avail_out,
                          state->total_out);

                ret = isal_inflate_with_checks(state, (uint32_t) compress_len, *uncompress_len,
                                               comp_tmp, comp_tmp_size, comp_processed, uncomp_tmp,
                                               uncomp_tmp_size, uncomp_processed);

                log_print("Post inflate\n");
                log_print("compressed_size = 0x%05lx, in_processed = 0x%05x, in_size = 0x%05x, "
                          "avail_in = 0x%05x\n",
                          compress_len, comp_processed, comp_tmp_size, state->avail_in);
                log_print("data_size       = 0x%05x, out_processed  = 0x%05x, out_size  = 0x%05x, "
                          "avail_out  = 0x%05x, total_out  = 0x%05x\n",
                          *uncompress_len, uncomp_processed, uncomp_tmp_size, state->avail_out,
                          state->total_out);

                if (state->block_state == ISAL_BLOCK_FINISH || ret != 0) {
                        memcpy(uncompress_buf + uncomp_processed, uncomp_tmp, uncomp_tmp_size);
                        *uncompress_len = state->total_out;
                        break;
                }

                if (*uncompress_len - uncomp_processed == 0 && state->avail_out == 0 &&
                    state->tmp_out_valid - state->tmp_out_processed > 0) {
                        ret = ISAL_OUT_OVERFLOW;
                        break;
                }

                if (compress_len - comp_processed == 0 && state->avail_in == 0 &&
                    (state->block_state != ISAL_BLOCK_INPUT_DONE) &&
                    state->tmp_out_valid - state->tmp_out_processed == 0) {
                        if (state->read_in_length == read_in_old) {
                                ret = ISAL_END_INPUT;
                                break;
                        }
                        read_in_old = state->read_in_length;
                }
        }

        if (gzip_flag) {
                if (!ret) {
                        if (gzip_flag == IGZIP_GZIP || gzip_flag == IGZIP_GZIP_NO_HDR ||
                            gzip_flag == ISAL_GZIP_NO_HDR_VER) {
                                if (gzip_flag == ISAL_GZIP_NO_HDR_VER || gzip_flag == IGZIP_GZIP)
                                        compress_len -= gzip_trl_bytes;
                                ret = check_gzip_trl(load_le_u64(compress_buf + compress_len),
                                                     state->crc, uncompress_buf, *uncompress_len);
                        } else if (gzip_flag == IGZIP_ZLIB_NO_HDR) {
                                if (gzip_flag == IGZIP_ZLIB || gzip_flag == ISAL_ZLIB_NO_HDR_VER)
                                        compress_len -= zlib_trl_bytes;
                                ret = check_zlib_trl(load_le_u32(compress_buf + compress_len),
                                                     state->crc, uncompress_buf, *uncompress_len);
                        }
                }
        }
        if (ret == 0 && state->avail_in != 0)
                ret = INFLATE_LEFTOVER_INPUT;

exit_in_multi_pass:
        if (comp_tmp != NULL) {
                free(comp_tmp);
                comp_tmp = NULL;
        }

        if (uncomp_tmp != NULL) {
                free(uncomp_tmp);
                uncomp_tmp = NULL;
        }

        free(state);
        return ret;
}

int
inflate_ret_to_code(int ret)
{
        switch (ret) {
        case ISAL_DECOMP_OK:
                return 0;
        case ISAL_END_INPUT:
                return INFLATE_END_OF_INPUT;
        case ISAL_OUT_OVERFLOW:
                return INFLATE_OUT_BUFFER_OVERFLOW;
        case ISAL_INVALID_BLOCK:
                return INFLATE_INVALID_BLOCK_HEADER;
        case ISAL_INVALID_SYMBOL:
                return INFLATE_INVALID_SYMBOL;
        case ISAL_INVALID_LOOKBACK:
                return INFLATE_INVALID_LOOK_BACK_DISTANCE;
        default:
                return INFLATE_GENERAL_ERROR;
        }
}

/* Inflate the  compressed data and check that the decompressed data agrees with the input data */
int
inflate_check(uint8_t *z_buf, uint32_t z_size, uint8_t *in_buf, uint32_t in_size,
              uint32_t gzip_flag, uint8_t *dict, uint32_t dict_len, uint32_t hist_bits)
{
        /* Test inflate with reference inflate */

        int ret = 0;
        uint32_t test_size = in_size;
        uint8_t *test_buf = NULL;
        int mem_result = 0;
        int gzip_trl_result = 0;

        if (in_size > 0) {
                assert(in_buf != NULL);
                test_buf = malloc(test_size);
                if (test_buf == NULL)
                        return MALLOC_FAILED;
        }

        if (test_buf != NULL)
                memset(test_buf, 0xff, test_size);

        if (inflate_type == 0 && dict == NULL) {
                ret = inflate_stateless_pass(z_buf, z_size, test_buf, &test_size, gzip_flag);
                inflate_type = 1;
        } else {
                ret = inflate_multi_pass(z_buf, z_size, test_buf, &test_size, gzip_flag, dict,
                                         dict_len, hist_bits);
                inflate_type = 0;
        }

        if (test_buf != NULL)
                mem_result = memcmp(in_buf, test_buf, in_size);

        if (options.verbose && mem_result) {
                uint32_t i;
                for (i = 0; i < in_size; i++) {
                        if (in_buf[i] != test_buf[i]) {
                                log_print("First incorrect data at 0x%x of 0x%x, 0x%x != 0x%x\n", i,
                                          in_size, in_buf[i], test_buf[i]);
                                break;
                        }
                }
        }

        if (test_buf != NULL)
                free(test_buf);
        switch (ret) {
        case 0:
                break;
        case ISAL_END_INPUT:
                return INFLATE_END_OF_INPUT;
                break;
        case ISAL_INVALID_BLOCK:
                return INFLATE_INVALID_BLOCK_HEADER;
                break;
        case ISAL_INVALID_SYMBOL:
                return INFLATE_INVALID_SYMBOL;
                break;
        case ISAL_OUT_OVERFLOW:
                return INFLATE_OUT_BUFFER_OVERFLOW;
                break;
        case ISAL_INVALID_LOOKBACK:
                return INFLATE_INVALID_LOOK_BACK_DISTANCE;
                break;
        case INFLATE_LEFTOVER_INPUT:
                return INFLATE_LEFTOVER_INPUT;
                break;
        case INCORRECT_GZIP_TRAILER:
                gzip_trl_result = INCORRECT_GZIP_TRAILER;
                break;
        case INCORRECT_ZLIB_TRAILER:
                gzip_trl_result = INCORRECT_ZLIB_TRAILER;
                break;
        case ISAL_INCORRECT_CHECKSUM:
                if (gzip_flag == IGZIP_GZIP || gzip_flag == IGZIP_GZIP_NO_HDR ||
                    gzip_flag == ISAL_GZIP_NO_HDR_VER)
                        gzip_trl_result = INCORRECT_GZIP_TRAILER;
                else if (gzip_flag == IGZIP_ZLIB || gzip_flag == IGZIP_ZLIB_NO_HDR ||
                         gzip_flag == ISAL_ZLIB_NO_HDR_VER)
                        gzip_trl_result = INCORRECT_GZIP_TRAILER;
                break;
        case ISAL_UNSUPPORTED_METHOD:
                return UNSUPPORTED_METHOD;
        case INFLATE_INPUT_STREAM_INTEGRITY_ERROR:
                return INFLATE_INPUT_STREAM_INTEGRITY_ERROR;
                break;
        case INFLATE_OUTPUT_STREAM_INTEGRITY_ERROR:
                return INFLATE_OUTPUT_STREAM_INTEGRITY_ERROR;
                break;
        default:
                return INFLATE_GENERAL_ERROR;
                break;
        }

        if (test_size != in_size)
                return INFLATE_INCORRECT_OUTPUT_SIZE;

        if (mem_result)
                return RESULT_ERROR;

        if (gzip_trl_result == INCORRECT_GZIP_TRAILER)
                return INCORRECT_GZIP_TRAILER;

        else if (gzip_trl_result == INCORRECT_ZLIB_TRAILER)
                return INCORRECT_ZLIB_TRAILER;

        return 0;
}

/* Check if that the state of the data stream is consistent */
int
stream_valid_check(struct isal_zstream *stream, uint8_t *in_buf, uint32_t in_size, uint8_t *out_buf,
                   uint32_t out_size, uint32_t in_processed, uint32_t out_processed,
                   uint32_t data_size)
{
        uint32_t total_in, in_buffer_size, total_out, out_buffer_size;

        total_in = (in_size == 0)
                           ? in_processed
                           : (in_processed - in_size) + (uint32_t) (stream->next_in - in_buf);
        in_buffer_size =
                (in_size == 0) ? 0 : (uint32_t) (stream->next_in - in_buf) + stream->avail_in;

        /* Check for a consistent amount of data processed */
        if (total_in != stream->total_in || in_buffer_size != in_size)
                return COMPRESS_INPUT_STREAM_INTEGRITY_ERROR;

        total_out = (out_size == 0) ? out_processed
                                    : out_processed + (uint32_t) (stream->next_out - out_buf);
        out_buffer_size =
                (out_size == 0) ? 0 : (uint32_t) (stream->next_out - out_buf) + stream->avail_out;

        /* Check for a consistent amount of data compressed */
        if (total_out != stream->total_out || out_buffer_size != out_size) {
                return COMPRESS_OUTPUT_STREAM_INTEGRITY_ERROR;
        }

        return 0;
}

/* Performs compression with checks to discover and verify the state of the
 * stream
 * stream: compress data structure which has been initialized to use
 * in_buf and out_buf as the buffers
 * data_size: size of all input data
 * compressed_size: size of all available output buffers
 * in_buf: next buffer of data to be compressed
 * in_size: size of in_buf
 * out_buf: next out put buffer where data is stored
 * out_size: size of out_buf
 * in_processed: the amount of input data which has been loaded into buffers
 * to be compressed, this includes the data in in_buf
 * out_processed: the amount of output data which has been compressed and stored,
 * this does not include the data in the current out_buf
 */
int
isal_deflate_with_checks(struct isal_zstream *stream, uint32_t data_size, uint32_t compressed_size,
                         uint8_t *in_buf, uint32_t in_size, uint32_t in_processed, uint8_t *out_buf,
                         uint32_t out_size, uint32_t out_processed)
{
        int ret, stream_check;
        struct isal_zstate *state = &stream->internal_state;

        log_print("Pre compression\n");
        log_print("data_size       = 0x%05x, in_processed  = 0x%05x, in_size  = 0x%05x, avail_in  "
                  "= 0x%05x, total_in  = 0x%05x\n",
                  data_size, in_processed, in_size, stream->avail_in, stream->total_in);
        log_print("compressed_size = 0x%05x, out_processed = 0x%05x, out_size = 0x%05x, avail_out "
                  "= 0x%05x, total_out = 0x%05x\n",
                  compressed_size, out_processed, out_size, stream->avail_out, stream->total_out);

        ret = isal_deflate(stream);

        log_print("Post compression\n");
        log_print("data_size       = 0x%05x, in_processed  = 0x%05x, in_size  = 0x%05x, avail_in  "
                  "= 0x%05x, total_in  = 0x%05x\n",
                  data_size, in_processed, in_size, stream->avail_in, stream->total_in);
        log_print("compressed_size = 0x%05x, out_processed = 0x%05x, out_size = 0x%05x, avail_out "
                  "= 0x%05x, total_out = 0x%05x\n",
                  compressed_size, out_processed, out_size, stream->avail_out, stream->total_out);
        log_print("\n\n");

        /* Verify the stream is in a valid state */
        stream_check = stream_valid_check(stream, in_buf, in_size, out_buf, out_size, in_processed,
                                          out_processed, data_size);

        if (stream_check != 0)
                return stream_check;

        if (ret != IGZIP_COMP_OK)
                return COMPRESS_GENERAL_ERROR;

        /* Check if the compression is completed */
        if (state->state != ZSTATE_END)
                if (compressed_size - out_processed - (out_size - stream->avail_out) <= 0)
                        return COMPRESS_OUT_BUFFER_OVERFLOW;

        return ret;
}

void
set_random_hufftable(struct isal_zstream *stream, int level, uint8_t *data, uint32_t data_size)
{
        struct isal_hufftables *huff = hufftables;
        struct isal_huff_histogram hist;
        if (level == 0 || rand() % 16 == 0) {
                if (rand() % 8 == 0) {
                        huff = hufftables_subset;
                        memset(&hist, 0, sizeof(hist));
                        isal_update_histogram(data, data_size, &hist);
                        isal_create_hufftables_subset(huff, &hist);
                }

                isal_deflate_set_hufftables(stream, huff, rand() % 4);
        }
}

/* Compress the input data into the output buffer where the input buffer and
 * output buffer are randomly segmented to test state information for the
 * compression*/
int
compress_multi_pass(uint8_t *data, uint32_t data_size, uint8_t *compressed_buf,
                    uint32_t *compressed_size, uint32_t flush_type, uint32_t gzip_flag,
                    uint32_t level, uint8_t *dict, uint32_t dict_len, uint32_t hist_bits)
{
        int ret = IGZIP_COMP_OK;
        uint8_t *in_buf = NULL, *out_buf = NULL;
        uint32_t in_size = 0, out_size = 0;
        uint32_t in_processed = 0, out_processed = 0;
        struct isal_zstream *stream;
        struct isal_zstate *state;
        uint32_t loop_count = 0;
        uint32_t level_buf_size;
        uint8_t *level_buf = NULL;
        struct isal_hufftables *huff_tmp;
        uint32_t reset_test_flag = 0;
        uint8_t tmp_symbol;
        int no_mod = 0;
        struct isal_dict dict_str;

        log_print("Starting Compress Multi Pass\n");

        stream = malloc(sizeof(*stream));
        if (stream == NULL)
                return MALLOC_FAILED;
        state = &stream->internal_state;

        create_rand_repeat_data((uint8_t *) stream, sizeof(*stream));

        isal_deflate_init(stream);

        if (state->state != ZSTATE_NEW_HDR) {
                ret = COMPRESS_INCORRECT_STATE;
                goto exit_comp_multi_pass;
        }

        if (rand() % 4 == 0) {
                /* Test reset */
                reset_test_flag = 1;
                huff_tmp = stream->hufftables;
                create_rand_repeat_data((uint8_t *) stream, sizeof(*stream));

                /* Restore variables not necessarily set by user */
                stream->hufftables = huff_tmp;
                stream->end_of_stream = 0;
                stream->level = 0;
                stream->level_buf = NULL;
                stream->level_buf_size = 0;
        }

        stream->flush = flush_type;
        stream->end_of_stream = 0;

        /* These are set here to allow the loop to run correctly */
        stream->avail_in = 0;
        stream->avail_out = 0;
        stream->gzip_flag = gzip_flag;
        stream->level = level;
        stream->hist_bits = hist_bits;

        if (level >= 1) {
                level_buf_size = get_rand_level_buf_size(stream->level);
                level_buf = malloc(level_buf_size);
                if (level_buf == NULL) {
                        free(stream);
                        return MALLOC_FAILED;
                }
                create_rand_repeat_data(level_buf, level_buf_size);
                stream->level_buf = level_buf;
                stream->level_buf_size = level_buf_size;
        }

        if (reset_test_flag)
                isal_deflate_reset(stream);

        if (dict != NULL) {
                if (rand() % 2 == 0)
                        isal_deflate_set_dict(stream, dict, dict_len);
                else {
                        memset(&dict_str, 0, sizeof(dict_str));
                        isal_deflate_process_dict(stream, &dict_str, dict, dict_len);
                        isal_deflate_reset_dict(stream, &dict_str);
                }
        }

        while (1) {
                loop_count++;

                /* Setup in buffer for next round of compression */
                if (stream->avail_in == 0) {
                        if (flush_type == NO_FLUSH || state->state == ZSTATE_NEW_HDR) {
                                /* Randomly choose size of the next out buffer */
                                in_size = rand() % (data_size + 1);

                                /* Limit size of buffer to be smaller than maximum */
                                if (in_size >= data_size - in_processed) {
                                        in_size = data_size - in_processed;
                                        stream->end_of_stream = 1;
                                }

                                if (in_size != 0) {
                                        if (in_buf != NULL)
                                                free(in_buf);

                                        in_buf = malloc(in_size);
                                        if (in_buf == NULL) {
                                                ret = MALLOC_FAILED;
                                                goto exit_comp_multi_pass;
                                        }
                                        memcpy(in_buf, data + in_processed, in_size);
                                        in_processed += in_size;

                                        stream->avail_in = in_size;
                                        stream->next_in = in_buf;
                                }
                        }
                } else {
                        /* Randomly modify data after next in */
                        if (rand() % 4 == 0 && !no_mod) {

                                tmp_symbol = rand();
                                log_print("Modifying data at index 0x%x from 0x%x to 0x%x before "
                                          "recalling isal_deflate\n",
                                          in_processed - stream->avail_in,
                                          data[in_processed - stream->avail_in], tmp_symbol);
                                *stream->next_in = tmp_symbol;
                                data[in_processed - stream->avail_in] = tmp_symbol;
                        }
                }

                /* Setup out buffer for next round of compression */
                if (stream->avail_out == 0) {
                        /* Save compressed data into compressed_buf */
                        if (out_buf != NULL) {
                                memcpy(compressed_buf + out_processed, out_buf,
                                       out_size - stream->avail_out);
                                out_processed += out_size - stream->avail_out;
                        }

                        /* Randomly choose size of the next out buffer */
                        out_size = rand() % (*compressed_size + 1);

                        /* Limit size of buffer to be smaller than maximum */
                        if (out_size > *compressed_size - out_processed)
                                out_size = *compressed_size - out_processed;

                        if (out_size != 0) {
                                if (out_buf != NULL)
                                        free(out_buf);

                                out_buf = malloc(out_size);
                                if (out_buf == NULL) {
                                        ret = MALLOC_FAILED;
                                        goto exit_comp_multi_pass;
                                }

                                stream->avail_out = out_size;
                                stream->next_out = out_buf;
                        }
                }

                if (state->state == ZSTATE_NEW_HDR) {
                        set_random_hufftable(stream, level, data, data_size);
                        if (stream->hufftables == hufftables_subset)
                                no_mod = 1;
                        else
                                no_mod = 0;
                }

                ret = isal_deflate_with_checks(stream, data_size, *compressed_size, in_buf, in_size,
                                               in_processed, out_buf, out_size, out_processed);

                if (ret) {
                        if (ret == COMPRESS_OUT_BUFFER_OVERFLOW || ret == COMPRESS_INCORRECT_STATE)
                                memcpy(compressed_buf + out_processed, out_buf, out_size);
                        break;
                }

                /* Check if the compression is completed */
                if (state->state == ZSTATE_END) {
                        memcpy(compressed_buf + out_processed, out_buf, out_size);
                        *compressed_size = stream->total_out;
                        break;
                }
        }

exit_comp_multi_pass:
        if (stream != NULL)
                free(stream);
        if (level_buf != NULL)
                free(level_buf);
        if (in_buf != NULL)
                free(in_buf);
        if (out_buf != NULL)
                free(out_buf);

        if (ret == COMPRESS_OUT_BUFFER_OVERFLOW && flush_type == SYNC_FLUSH &&
            loop_count >= MAX_LOOPS)
                ret = COMPRESS_LOOP_COUNT_OVERFLOW;

        return ret;
}

/* Compress the input data into the outbuffer in one call to isal_deflate */
int
compress_single_pass(uint8_t *data, uint32_t data_size, uint8_t *compressed_buf,
                     uint32_t *compressed_size, uint32_t flush_type, uint32_t gzip_flag,
                     uint32_t level, uint8_t *dict, uint32_t dict_len, uint32_t hist_bits)
{
        int ret = IGZIP_COMP_OK;
        struct isal_zstream stream;
        struct isal_zstate *state = &stream.internal_state;
        uint32_t level_buf_size;
        uint8_t *level_buf = NULL;
        struct isal_hufftables *huff_tmp;
        uint32_t reset_test_flag = 0;
        struct isal_dict dict_str;

        log_print("Starting Compress Single Pass\n");

        create_rand_repeat_data((uint8_t *) &stream, sizeof(stream));

        isal_deflate_init(&stream);

        set_random_hufftable(&stream, level, data, data_size);

        if (state->state != ZSTATE_NEW_HDR)
                return COMPRESS_INCORRECT_STATE;

        if (rand() % 4 == 0) {
                /* Test reset */
                reset_test_flag = 1;
                huff_tmp = stream.hufftables;
                create_rand_repeat_data((uint8_t *) &stream, sizeof(stream));

                /* Restore variables not necessarily set by user */
                stream.hufftables = huff_tmp;
                stream.end_of_stream = 0;
                stream.level_buf = NULL;
                stream.level_buf_size = 0;
        }

        stream.flush = flush_type;
        stream.avail_in = data_size;
        stream.next_in = data;
        stream.avail_out = *compressed_size;
        stream.next_out = compressed_buf;
        stream.end_of_stream = 1;
        stream.gzip_flag = gzip_flag;
        stream.level = level;
        stream.hist_bits = hist_bits;

        if (level >= 1) {
                level_buf_size = get_rand_level_buf_size(stream.level);
                level_buf = malloc(level_buf_size);
                if (level_buf == NULL)
                        return MALLOC_FAILED;
                create_rand_repeat_data(level_buf, level_buf_size);
                stream.level_buf = level_buf;
                stream.level_buf_size = level_buf_size;
        }

        if (reset_test_flag)
                isal_deflate_reset(&stream);

        if (dict != NULL) {
                if (rand() % 2 == 0)
                        isal_deflate_set_dict(&stream, dict, dict_len);
                else {
                        memset(&dict_str, 0, sizeof(dict_str));
                        isal_deflate_process_dict(&stream, &dict_str, dict, dict_len);
                        isal_deflate_reset_dict(&stream, &dict_str);
                }
        }

        ret = isal_deflate_with_checks(&stream, data_size, *compressed_size, data, data_size,
                                       data_size, compressed_buf, *compressed_size, 0);

        if (level_buf != NULL)
                free(level_buf);

        /* Check if the compression is completed */
        if (state->state == ZSTATE_END)
                *compressed_size = stream.total_out;
        else if (flush_type == SYNC_FLUSH && stream.avail_out < 16)
                ret = COMPRESS_OUT_BUFFER_OVERFLOW;

        return ret;
}

/* Compress the input data repeatedly into the outbuffer
 * Compresses and verifies in place to decrease memory usage
 */
int
compress_ver_rep_buf(uint8_t *data, uint32_t data_size, uint64_t data_rep_size,
                     uint8_t *compressed_buf, uint32_t compressed_size, uint8_t *decomp_buf,
                     uint32_t decomp_buf_size, uint32_t flush_type, uint32_t gzip_flag,
                     uint32_t level)
{
        int ret = IGZIP_COMP_OK;
        struct isal_zstream stream;
        struct inflate_state state;
        uint32_t level_buf_size;
        uint8_t *level_buf = NULL;
        uint64_t data_remaining = data_rep_size;
        uint64_t data_verified = 0;
        uint32_t index;
        uint32_t out_size, cmp_size;
        uint32_t avail_out_start;

        log_print("Starting Compress and Verify Repeated Buffer\n");

        create_rand_repeat_data((uint8_t *) &stream, sizeof(stream));

        /* Setup compression stream */
        isal_deflate_init(&stream);
        stream.avail_in = 0;
        stream.next_in = NULL;
        stream.avail_out = 0;
        stream.next_out = NULL;

        set_random_hufftable(&stream, level, data, data_size);
        stream.flush = flush_type;
        stream.end_of_stream = 0;
        stream.gzip_flag = gzip_flag;
        stream.level = level;

        if (level >= 1) {
                level_buf_size = get_rand_level_buf_size(stream.level);
                level_buf = malloc(level_buf_size);
                if (level_buf == NULL)
                        return MALLOC_FAILED;
                create_rand_repeat_data(level_buf, level_buf_size);
                stream.level_buf = level_buf;
                stream.level_buf_size = level_buf_size;
        }

        /* Setup decompression stream */
        create_rand_repeat_data((uint8_t *) &state, sizeof(state));
        isal_inflate_init(&state);
        state.crc_flag = gzip_flag;

        while (data_remaining || stream.avail_in) {
                /* Compress the input buffer */
                if (stream.next_out == NULL) {
                        stream.avail_out = compressed_size;
                        stream.next_out = compressed_buf;
                }

                while (stream.avail_out > 0 && (data_remaining || stream.avail_in)) {
                        if (stream.avail_in == 0) {
                                stream.avail_in = data_size;
                                if (data_size >= data_remaining) {
                                        stream.avail_in = (uint32_t) data_remaining;
                                        stream.end_of_stream = 1;
                                }

                                stream.next_in = data;
                                data_remaining -= stream.avail_in;
                        }

                        ret = isal_deflate(&stream);

                        if (ret) {
                                if (level_buf != NULL)
                                        free(level_buf);
                                return COMPRESS_GENERAL_ERROR;
                        }
                }

                /* Verify the compressed buffer */
                state.next_in = compressed_buf;
                state.avail_in = compressed_size;
                state.next_out = NULL;
                state.avail_out = 0;
                create_rand_repeat_data(decomp_buf, decomp_buf_size);

                while (state.avail_out == 0) {
                        state.next_out = decomp_buf;
                        state.avail_out = decomp_buf_size;

                        /* Force decoding to stop when avail_out rolls over */
                        if ((1ULL << 32) - state.total_out < decomp_buf_size)
                                state.avail_out = (uint32_t) ((1ULL << 32) - state.total_out);

                        avail_out_start = state.avail_out;

                        ret = isal_inflate(&state);
                        if (ret) {
                                if (level_buf != NULL)
                                        free(level_buf);
                                return inflate_ret_to_code(ret);
                        }

                        /* Check data accuracy */
                        index = data_verified % data_size;
                        out_size = avail_out_start - state.avail_out;
                        cmp_size = (out_size > data_size - index) ? data_size - index : out_size;
                        ret |= memcmp(decomp_buf, data + index, cmp_size);
                        out_size -= cmp_size;
                        cmp_size = (out_size > index) ? index : out_size;
                        ret |= memcmp(decomp_buf + data_size - index, data, cmp_size);
                        out_size -= cmp_size;
                        ret |= memcmp(decomp_buf, decomp_buf + data_size, out_size);
                        if (ret) {
                                if (level_buf != NULL)
                                        free(level_buf);
                                return RESULT_ERROR;
                        }

                        data_verified += avail_out_start - state.avail_out;
                }
                stream.next_out = NULL;
        }

        if (level_buf != NULL)
                free(level_buf);

        return ret;
}

/* Statelessly compress the input buffer into the output buffer */
int
compress_stateless(uint8_t *data, uint32_t data_size, uint8_t *compressed_buf,
                   uint32_t *compressed_size, uint32_t flush_type, uint32_t gzip_flag,
                   uint32_t level, uint32_t hist_bits)
{
        int ret = IGZIP_COMP_OK;
        struct isal_zstream stream;
        uint32_t level_buf_size;
        uint8_t *level_buf = NULL;
        struct isal_hufftables *huff_tmp;
        uint32_t reset_test_flag = 0;

        create_rand_repeat_data((uint8_t *) &stream, sizeof(stream));

        isal_deflate_stateless_init(&stream);

        set_random_hufftable(&stream, level, data, data_size);

        if (rand() % 4 == 0) {
                /* Test reset */
                reset_test_flag = 1;
                huff_tmp = stream.hufftables;
                create_rand_repeat_data((uint8_t *) &stream, sizeof(stream));

                /* Restore variables not necessarily set by user */
                stream.hufftables = huff_tmp;
                stream.end_of_stream = 0;
                stream.level_buf = NULL;
                stream.level_buf_size = 0;
        }

        stream.avail_in = data_size;
        stream.next_in = data;
        stream.flush = flush_type;
        if (flush_type != NO_FLUSH)
                stream.end_of_stream = 1;
        stream.avail_out = *compressed_size;
        stream.next_out = compressed_buf;
        stream.gzip_flag = gzip_flag;
        stream.level = level;
        stream.hist_bits = hist_bits;

        if (level == 1) {
                /* This is to test case where level buf uses already existing
                 * internal buffers */
                level_buf_size = rand() % IBUF_SIZE;

                if (level_buf_size >= ISAL_DEF_LVL1_MIN) {
                        level_buf = malloc(level_buf_size);
                        if (level_buf == NULL)
                                return MALLOC_FAILED;
                        create_rand_repeat_data(level_buf, level_buf_size);
                        stream.level_buf = level_buf;
                        stream.level_buf_size = level_buf_size;
                }
        } else if (level > 1) {
                level_buf_size = get_rand_level_buf_size(level);
                level_buf = malloc(level_buf_size);
                if (level_buf == NULL)
                        return MALLOC_FAILED;
                create_rand_repeat_data(level_buf, level_buf_size);
                stream.level_buf = level_buf;
                stream.level_buf_size = level_buf_size;
        }

        if (reset_test_flag)
                isal_deflate_reset(&stream);

        ret = isal_deflate_stateless(&stream);

        if (level_buf != NULL)
                free(level_buf);

        /* verify the stream */
        if (stream.next_in - data != stream.total_in ||
            stream.total_in + stream.avail_in != data_size)
                return COMPRESS_INPUT_STREAM_INTEGRITY_ERROR;

        if (stream.next_out - compressed_buf != stream.total_out ||
            stream.total_out + stream.avail_out != *compressed_size) {
                return COMPRESS_OUTPUT_STREAM_INTEGRITY_ERROR;
        }

        if (ret != IGZIP_COMP_OK) {
                if (ret == STATELESS_OVERFLOW)
                        return COMPRESS_OUT_BUFFER_OVERFLOW;
                else if (ret == INVALID_FLUSH)
                        return INVALID_FLUSH_ERROR;
                else {
                        printf("Return due to ret = %d with level = %d or %d\n", ret, level,
                               stream.level);
                        return COMPRESS_GENERAL_ERROR;
                }
        }

        if (!stream.end_of_stream) {
                return COMPRESS_END_OF_STREAM_NOT_SET;
        }

        if (stream.avail_in != 0)
                return COMPRESS_ALL_INPUT_FAIL;

        *compressed_size = stream.total_out;

        return ret;
}

/* Statelessly compress the input buffer into the output buffer */
int
compress_stateless_full_flush(uint8_t *data, uint32_t data_size, uint8_t *compressed_buf,
                              uint32_t *compressed_size, uint32_t level, uint32_t hist_bits)
{
        int ret = IGZIP_COMP_OK;
        uint8_t *in_buf = NULL, *level_buf = NULL, *out_buf = compressed_buf;
        uint32_t in_size = 0, level_buf_size;
        uint32_t in_processed = 00;
        struct isal_zstream stream;
        uint32_t loop_count = 0;
        struct isal_hufftables *huff_tmp;
        uint32_t reset_test_flag = 0;

        log_print("Starting Stateless Compress Full Flush\n");

        create_rand_repeat_data((uint8_t *) &stream, sizeof(stream));

        isal_deflate_stateless_init(&stream);

        if (rand() % 4 == 0) {
                /* Test reset */
                reset_test_flag = 1;
                huff_tmp = stream.hufftables;
                create_rand_repeat_data((uint8_t *) &stream, sizeof(stream));

                /* Restore variables not necessarily set by user */
                stream.hufftables = huff_tmp;
                stream.end_of_stream = 0;
                stream.level_buf = NULL;
                stream.level_buf_size = 0;
                stream.gzip_flag = 0;
        }

        stream.flush = FULL_FLUSH;
        stream.end_of_stream = 0;
        stream.avail_out = *compressed_size;
        stream.next_out = compressed_buf;
        stream.level = level;
        stream.hist_bits = hist_bits;

        if (level == 1) {
                /* This is to test case where level_buf uses already existing
                 * internal buffers */
                level_buf_size = rand() % IBUF_SIZE;

                if (level_buf_size >= ISAL_DEF_LVL1_MIN) {
                        level_buf = malloc(level_buf_size);
                        if (level_buf == NULL)
                                return MALLOC_FAILED;
                        create_rand_repeat_data(level_buf, level_buf_size);
                        stream.level_buf = level_buf;
                        stream.level_buf_size = level_buf_size;
                }
        } else if (level > 1) {
                level_buf_size = get_rand_level_buf_size(level);
                level_buf = malloc(level_buf_size);
                if (level_buf == NULL)
                        return MALLOC_FAILED;
                create_rand_repeat_data(level_buf, level_buf_size);
                stream.level_buf = level_buf;
                stream.level_buf_size = level_buf_size;
        }

        if (reset_test_flag)
                isal_deflate_reset(&stream);

        while (1) {
                loop_count++;

                /* Randomly choose size of the next out buffer */
                in_size = rand() % (data_size + 1);

                /* Limit size of buffer to be smaller than maximum */
                if (in_size >= data_size - in_processed) {
                        in_size = data_size - in_processed;
                        stream.end_of_stream = 1;
                }

                stream.avail_in = in_size;

                if (in_size != 0) {
                        if (in_buf != NULL)
                                free(in_buf);

                        in_buf = malloc(in_size);
                        if (in_buf == NULL) {
                                ret = MALLOC_FAILED;
                                break;
                        }
                        memcpy(in_buf, data + in_processed, in_size);
                        in_processed += in_size;

                        stream.next_in = in_buf;
                }

                out_buf = stream.next_out;

                if (stream.internal_state.state == ZSTATE_NEW_HDR)
                        set_random_hufftable(&stream, level, data, data_size);

                ret = isal_deflate_stateless(&stream);

                assert(stream.internal_state.bitbuf.m_bit_count == 0);

                assert(compressed_buf == stream.next_out - stream.total_out);
                if (ret)
                        break;

                /* Verify that blocks are independent */
                ret = inflate_check(out_buf, (uint32_t) (stream.next_out - out_buf), in_buf,
                                    in_size, 0, NULL, 0, hist_bits);

                if (ret == INFLATE_INVALID_LOOK_BACK_DISTANCE) {
                        break;
                } else
                        ret = 0;

                /* Check if the compression is completed */
                if (in_processed == data_size) {
                        *compressed_size = stream.total_out;
                        break;
                }
        }

        if (level_buf != NULL)
                free(level_buf);

        if (in_buf != NULL)
                free(in_buf);

        if (ret == STATELESS_OVERFLOW && loop_count >= MAX_LOOPS)
                ret = COMPRESS_LOOP_COUNT_OVERFLOW;

        return ret;
}

/* Compress the input data into the output buffer where the input buffer and
 * is randomly segmented to test for independence of blocks in full flush
 * compression*/
int
compress_full_flush(uint8_t *data, uint32_t data_size, uint8_t *compressed_buf,
                    uint32_t *compressed_size, uint32_t gzip_flag, uint32_t level)
{
        int ret = IGZIP_COMP_OK;
        uint8_t *in_buf = NULL, *out_buf = compressed_buf, *level_buf = NULL;
        uint32_t in_size = 0, level_buf_size;
        uint32_t in_processed = 00;
        struct isal_zstream stream;
        struct isal_zstate *state = &stream.internal_state;
        uint32_t loop_count = 0;
        struct isal_hufftables *huff_tmp;
        uint32_t reset_test_flag = 0;

        log_print("Starting Compress Full Flush\n");

        create_rand_repeat_data((uint8_t *) &stream, sizeof(stream));

        isal_deflate_init(&stream);

        if (state->state != ZSTATE_NEW_HDR)
                return COMPRESS_INCORRECT_STATE;

        if (rand() % 4 == 0) {
                /* Test reset */
                reset_test_flag = 1;
                huff_tmp = stream.hufftables;
                create_rand_repeat_data((uint8_t *) &stream, sizeof(stream));

                /* Restore variables not necessarily set by user */
                stream.hufftables = huff_tmp;
                stream.end_of_stream = 0;
                stream.level_buf = NULL;
                stream.level_buf_size = 0;
                stream.hist_bits = 0;
        }

        stream.flush = FULL_FLUSH;
        stream.end_of_stream = 0;
        stream.avail_out = *compressed_size;
        stream.next_out = compressed_buf;
        stream.total_out = 0;
        stream.gzip_flag = gzip_flag;
        stream.level = level;

        if (level >= 1) {
                level_buf_size = get_rand_level_buf_size(stream.level);
                if (level_buf_size >= ISAL_DEF_LVL1_MIN) {
                        level_buf = malloc(level_buf_size);
                        if (level_buf == NULL)
                                return MALLOC_FAILED;
                        create_rand_repeat_data(level_buf, level_buf_size);
                        stream.level_buf = level_buf;
                        stream.level_buf_size = level_buf_size;
                }
        }

        if (reset_test_flag)
                isal_deflate_reset(&stream);

        while (1) {
                loop_count++;

                /* Setup in buffer for next round of compression */
                if (state->state == ZSTATE_NEW_HDR) {
                        /* Randomly choose size of the next out buffer */
                        in_size = rand() % (data_size + 1);

                        /* Limit size of buffer to be smaller than maximum */
                        if (in_size >= data_size - in_processed) {
                                in_size = data_size - in_processed;
                                stream.end_of_stream = 1;
                        }

                        stream.avail_in = in_size;

                        if (in_size != 0) {
                                if (in_buf != NULL)
                                        free(in_buf);

                                in_buf = malloc(in_size);
                                if (in_buf == NULL) {
                                        ret = MALLOC_FAILED;
                                        break;
                                }
                                memcpy(in_buf, data + in_processed, in_size);
                                in_processed += in_size;

                                stream.next_in = in_buf;
                        }

                        out_buf = stream.next_out;
                }

                if (state->state == ZSTATE_NEW_HDR)
                        set_random_hufftable(&stream, level, data, data_size);

                ret = isal_deflate(&stream);

                if (ret)
                        break;

                /* Verify that blocks are independent */
                if (state->state == ZSTATE_NEW_HDR || state->state == ZSTATE_END) {
                        ret = inflate_check(out_buf, (uint32_t) (stream.next_out - out_buf), in_buf,
                                            in_size, 0, NULL, 0, 0);

                        if (ret == INFLATE_INVALID_LOOK_BACK_DISTANCE)
                                break;
                        else
                                ret = 0;
                }

                /* Check if the compression is completed */
                if (state->state == ZSTATE_END) {
                        *compressed_size = stream.total_out;
                        break;
                }
        }

        if (level_buf != NULL)
                free(level_buf);

        if (in_buf != NULL)
                free(in_buf);

        if (ret == COMPRESS_OUT_BUFFER_OVERFLOW && loop_count >= MAX_LOOPS)
                ret = COMPRESS_LOOP_COUNT_OVERFLOW;

        return ret;
}

/*Compress the input buffer into the output buffer, but switch the flush type in
 * the middle of the compression to test what happens*/
int
compress_swap_flush(uint8_t *data, uint32_t data_size, uint8_t *compressed_buf,
                    uint32_t *compressed_size, uint32_t flush_type, int level, uint32_t gzip_flag)
{
        int ret = IGZIP_COMP_OK;
        struct isal_zstream stream;
        struct isal_zstate *state = &stream.internal_state;
        uint32_t partial_size;
        struct isal_hufftables *huff_tmp;
        uint32_t reset_test_flag = 0;
        uint32_t level_buf_size;
        uint8_t *level_buf = NULL;

        log_print("Starting Compress Swap Flush\n");

        isal_deflate_init(&stream);

        set_random_hufftable(&stream, 0, data, data_size);

        if (state->state != ZSTATE_NEW_HDR)
                return COMPRESS_INCORRECT_STATE;

        if (rand() % 4 == 0) {
                /* Test reset */
                reset_test_flag = 1;
                huff_tmp = stream.hufftables;
                create_rand_repeat_data((uint8_t *) &stream, sizeof(stream));

                /* Restore variables not necessarily set by user */
                stream.hufftables = huff_tmp;
                stream.end_of_stream = 0;
                stream.level = 0;
                stream.level_buf = NULL;
                stream.level_buf_size = 0;
        }

        partial_size = rand() % (data_size + 1);

        stream.flush = flush_type;
        stream.avail_in = partial_size;
        stream.next_in = data;
        stream.avail_out = *compressed_size;
        stream.next_out = compressed_buf;
        stream.end_of_stream = 0;
        stream.gzip_flag = gzip_flag;
        if (level) {
                stream.level = level;
                level_buf_size = get_rand_level_buf_size(stream.level);
                level_buf = malloc(level_buf_size);
                if (level_buf == NULL)
                        return MALLOC_FAILED;
                create_rand_repeat_data(level_buf, level_buf_size);
                stream.level_buf = level_buf;
                stream.level_buf_size = level_buf_size;
        }

        if (reset_test_flag)
                isal_deflate_reset(&stream);

        ret = isal_deflate_with_checks(&stream, data_size, *compressed_size, data, partial_size,
                                       partial_size, compressed_buf, *compressed_size, 0);

        if (ret)
                return ret;

        if (state->state == ZSTATE_NEW_HDR)
                set_random_hufftable(&stream, 0, data, data_size);

        flush_type = rand() % 3;

        stream.flush = flush_type;
        stream.avail_in = data_size - partial_size;
        stream.next_in = data + partial_size;
        stream.end_of_stream = 1;

        ret = isal_deflate_with_checks(&stream, data_size, *compressed_size, data + partial_size,
                                       data_size - partial_size, data_size, compressed_buf,
                                       *compressed_size, 0);

        if (ret == COMPRESS_GENERAL_ERROR)
                return INVALID_FLUSH_ERROR;

        *compressed_size = stream.total_out;

        if (stream.level_buf != NULL)
                free(stream.level_buf);

        return ret;
}

/* Test deflate_stateless */
int
test_compress_stateless(uint8_t *in_data, uint32_t in_size, uint32_t flush_type)
{
        int ret = IGZIP_COMP_OK;
        uint32_t z_size, overflow, gzip_flag, level, hist_bits;
        uint8_t *z_buf = NULL;
        uint8_t *in_buf = NULL;

        gzip_flag = rand() % 5;
        hist_bits = rand() % 16;
        level = get_rand_level();

        if (in_size != 0) {
                in_buf = malloc(in_size);

                if (in_buf == NULL)
                        return MALLOC_FAILED;

                memcpy(in_buf, in_data, in_size);
        }

        /* Test non-overflow case where a type 0 block is not written */
        z_size = 2 * in_size + hdr_bytes;
        if (gzip_flag == IGZIP_GZIP)
                z_size += gzip_extra_bytes;
        else if (gzip_flag == IGZIP_GZIP_NO_HDR)
                z_size += gzip_trl_bytes;
        else if (gzip_flag == IGZIP_ZLIB)
                z_size += zlib_extra_bytes;
        else if (gzip_flag == IGZIP_ZLIB_NO_HDR)
                z_size += zlib_trl_bytes;

        z_buf = malloc(z_size);

        if (z_buf == NULL) {
                ret = MALLOC_FAILED;
                goto exit_comp_stateless;
        }

        create_rand_repeat_data(z_buf, z_size);

        /* If flush type is invalid */
        if (flush_type != NO_FLUSH && flush_type != FULL_FLUSH) {
                ret = compress_stateless(in_buf, in_size, z_buf, &z_size, flush_type, gzip_flag,
                                         level, hist_bits);

                if (ret != INVALID_FLUSH_ERROR)
                        print_error(ret);
                else
                        ret = 0;

                if (z_buf != NULL)
                        free(z_buf);

                if (in_buf != NULL)
                        free(in_buf);

                return ret;
        }

        /* Else test valid flush type */
        ret = compress_stateless(in_buf, in_size, z_buf, &z_size, flush_type, gzip_flag, level,
                                 hist_bits);

        if (!ret)
                ret = inflate_check(z_buf, z_size, in_buf, in_size, gzip_flag, NULL, 0, hist_bits);

        if (options.verbose && ret) {
                log_print("Compressed array at level %d with gzip flag %d, flush type %d, and "
                          "window bits %d: ",
                          level, gzip_flag, flush_type, hist_bits);
                log_uint8_t(z_buf, z_size);
                log_print("\n");
                log_print("Data: ");
                log_uint8_t(in_buf, in_size);
        }

        if (z_buf != NULL)
                free(z_buf);

        print_error(ret);
        if (ret)
                return ret;

        /*Test non-overflow case where a type 0 block is possible to be written */
        z_size = TYPE0_HDR_SIZE * ((in_size + TYPE0_MAX_SIZE - 1) / TYPE0_MAX_SIZE) + in_size;

        if (gzip_flag == IGZIP_GZIP)
                z_size += gzip_extra_bytes;
        else if (gzip_flag == IGZIP_GZIP_NO_HDR)
                z_size += gzip_trl_bytes;
        else if (gzip_flag == IGZIP_ZLIB)
                z_size += zlib_extra_bytes;
        else if (gzip_flag == IGZIP_ZLIB_NO_HDR)
                z_size += zlib_trl_bytes;

        if (z_size <= gzip_extra_bytes)
                z_size += TYPE0_HDR_SIZE;

        if (z_size < 8)
                z_size = 8;

        z_buf = malloc(z_size);

        if (z_buf == NULL) {
                ret = MALLOC_FAILED;
                goto exit_comp_stateless;
        }

        create_rand_repeat_data(z_buf, z_size);

        ret = compress_stateless(in_buf, in_size, z_buf, &z_size, flush_type, gzip_flag, level,
                                 hist_bits);
        if (!ret)
                ret = inflate_check(z_buf, z_size, in_buf, in_size, gzip_flag, NULL, 0, hist_bits);
        if (ret) {
                log_print("Compressed array at level %d with gzip flag %d, flush type %d, and "
                          "hist_bits %d: ",
                          level, gzip_flag, flush_type, hist_bits);
                log_uint8_t(z_buf, z_size);
                log_print("\n");
                log_print("Data: ");
                log_uint8_t(in_buf, in_size);
        }

        if (!ret) {
                free(z_buf);
                z_buf = NULL;

                /* Test random overflow case */
                z_size = rand() % z_size;

                if (z_size > in_size)
                        z_size = rand() & in_size;

                if (z_size > 0) {
                        z_buf = malloc(z_size);

                        if (z_buf == NULL) {
                                ret = MALLOC_FAILED;
                                goto exit_comp_stateless;
                        }
                }

                overflow = compress_stateless(in_buf, in_size, z_buf, &z_size, flush_type,
                                              gzip_flag, level, hist_bits);

                if (overflow != COMPRESS_OUT_BUFFER_OVERFLOW) {
                        if (overflow == 0)
                                ret = inflate_check(z_buf, z_size, in_buf, in_size, gzip_flag, NULL,
                                                    0, hist_bits);

                        if (overflow != 0 || ret != 0) {
                                log_print("overflow error = %d\n", overflow);
                                log_error(overflow);
                                log_print("inflate ret = %d\n", ret);
                                log_error(ret);

                                log_print("Compressed array at level %d with gzip flag %d, flush "
                                          "type %d, and hist_bits %d: ",
                                          level, gzip_flag, flush_type, hist_bits);

                                log_uint8_t(z_buf, z_size);
                                log_print("\n");
                                log_print("Data: ");
                                log_uint8_t(in_buf, in_size);

                                printf("Failed on compress single pass overflow\n");
                                print_error(ret);
                                ret = OVERFLOW_TEST_ERROR;
                        }
                }
        }

        print_error(ret);
        if (ret) {
                if (z_buf != NULL) {
                        free(z_buf);
                        z_buf = NULL;
                }
                if (in_buf != NULL)
                        free(in_buf);
                return ret;
        }

        if (flush_type == FULL_FLUSH) {
                if (z_buf != NULL)
                        free(z_buf);

                z_size = 2 * in_size + MAX_LOOPS * (hdr_bytes + 5);

                z_buf = malloc(z_size);

                if (z_buf == NULL) {
                        ret = MALLOC_FAILED;
                        goto exit_comp_stateless;
                }

                create_rand_repeat_data(z_buf, z_size);

                /* Else test valid flush type */
                ret = compress_stateless_full_flush(in_buf, in_size, z_buf, &z_size, level,
                                                    hist_bits);

                if (!ret)
                        ret = inflate_check(z_buf, z_size, in_buf, in_size, 0, NULL, 0, hist_bits);
                else if (ret == COMPRESS_LOOP_COUNT_OVERFLOW)
                        ret = 0;

                print_error(ret);

                if (ret) {
                        log_print("Compressed array at level %d with gzip flag %d, flush type %d, "
                                  "and hist_bits %d: ",
                                  level, gzip_flag, FULL_FLUSH, hist_bits);
                        log_uint8_t(z_buf, z_size);
                        log_print("\n");
                        log_print("Data: ");
                        log_uint8_t(in_buf, in_size);
                }
        }

exit_comp_stateless:
        if (z_buf != NULL)
                free(z_buf);

        if (in_buf != NULL)
                free(in_buf);

        return ret;
}

/* Test deflate */
int
test_compress(uint8_t *in_buf, uint32_t in_size, uint32_t flush_type)
{
        int ret = IGZIP_COMP_OK, fin_ret = IGZIP_COMP_OK;
        uint32_t overflow = 0, gzip_flag, level, hist_bits;
        uint32_t z_size = 0, z_size_max = 0, z_compressed_size, dict_len = 0;
        uint8_t *z_buf = NULL, *dict = NULL;

        /* Test a non overflow case */
        if (flush_type == NO_FLUSH)
                z_size_max = 2 * in_size + hdr_bytes + 2;
        else if (flush_type == SYNC_FLUSH || flush_type == FULL_FLUSH)
                z_size_max = 2 * in_size + MAX_LOOPS * (hdr_bytes + 5);
        else {
                printf("Invalid Flush Parameter\n");
                return COMPRESS_GENERAL_ERROR;
        }

        gzip_flag = rand() % 5;
        hist_bits = rand() % 16;
        level = get_rand_level();

        z_size = z_size_max;

        if (gzip_flag == IGZIP_GZIP)
                z_size += gzip_extra_bytes;
        else if (gzip_flag == IGZIP_GZIP_NO_HDR)
                z_size += gzip_trl_bytes;
        else if (gzip_flag == IGZIP_ZLIB)
                z_size += zlib_extra_bytes;
        else if (gzip_flag == IGZIP_ZLIB_NO_HDR)
                z_size += zlib_trl_bytes;

        z_buf = malloc(z_size);
        if (z_buf == NULL) {
                print_error(MALLOC_FAILED);
                return MALLOC_FAILED;
        }
        create_rand_repeat_data(z_buf, z_size);

        if (rand() % 8 == 0) {
                dict_len = (rand() % IGZIP_HIST_SIZE) + 1;
                dict = malloc(dict_len);
                if (dict == NULL) {
                        print_error(MALLOC_FAILED);
                        fin_ret = MALLOC_FAILED;
                        goto test_compress_cleanup;
                }
                create_rand_dict(dict, dict_len, z_buf, z_size);
        }

        ret = compress_single_pass(in_buf, in_size, z_buf, &z_size, flush_type, gzip_flag, level,
                                   dict, dict_len, hist_bits);

        if (!ret)
                ret = inflate_check(z_buf, z_size, in_buf, in_size, gzip_flag, dict, dict_len,
                                    hist_bits);

        if (ret) {
                log_print("Compressed array at level %d with gzip flag %d, flush type %d, and "
                          "hist_bits %d: ",
                          level, gzip_flag, flush_type, hist_bits);
                log_uint8_t(z_buf, z_size);
                log_print("\n");
                if (dict != NULL) {
                        log_print("Using Dictionary: ");
                        log_uint8_t(dict, dict_len);
                        log_print("\n");
                }
                log_print("Data: ");
                log_uint8_t(in_buf, in_size);

                printf("Failed on compress single pass\n");
                print_error(ret);
        }

        if (dict != NULL) {
                free(dict);
                dict = NULL;
                dict_len = 0;
        }

        fin_ret |= ret;
        if (ret)
                goto test_compress_cleanup;

        z_compressed_size = z_size;
        z_size = z_size_max;
        create_rand_repeat_data(z_buf, z_size_max);

        if (rand() % 8 == 0) {
                dict_len = (rand() % IGZIP_HIST_SIZE) + 1;
                dict = malloc(dict_len);
                if (dict == NULL) {
                        print_error(MALLOC_FAILED);
                        return MALLOC_FAILED;
                }
                create_rand_dict(dict, dict_len, z_buf, z_size);
        }

        ret = compress_multi_pass(in_buf, in_size, z_buf, &z_size, flush_type, gzip_flag, level,
                                  dict, dict_len, hist_bits);

        if (!ret)
                ret = inflate_check(z_buf, z_size, in_buf, in_size, gzip_flag, dict, dict_len,
                                    hist_bits);

        if (ret) {
                log_print("Compressed array at level %d with gzip flag %d, flush type %d and "
                          "hist_bits %d: ",
                          level, gzip_flag, flush_type, hist_bits);
                log_uint8_t(z_buf, z_size);
                log_print("\n");
                if (dict != NULL) {
                        log_print("Using Dictionary: ");
                        log_uint8_t(dict, dict_len);
                        log_print("\n");
                }
                log_print("Data: ");
                log_uint8_t(in_buf, in_size);

                printf("Failed on compress multi pass\n");
                print_error(ret);
        }

        if (dict != NULL) {
                free(dict);
                dict = NULL;
                dict_len = 0;
        }

        fin_ret |= ret;
        if (ret)
                goto test_compress_cleanup;

        ret = 0;

        /* Test random overflow case */
        if (flush_type == SYNC_FLUSH && z_compressed_size > in_size)
                z_compressed_size = in_size + 1;

        z_size = rand() % z_compressed_size;
        create_rand_repeat_data(z_buf, z_size);

        overflow = compress_single_pass(in_buf, in_size, z_buf, &z_size, flush_type, gzip_flag,
                                        level, dict, dict_len, hist_bits);

        if (overflow != COMPRESS_OUT_BUFFER_OVERFLOW) {
                if (overflow == 0)
                        ret = inflate_check(z_buf, z_size, in_buf, in_size, gzip_flag, dict,
                                            dict_len, hist_bits);

                /* Rarely single pass overflow will compresses data
                 * better than the initial run. This is to stop that
                 * case from erroring. */
                if (overflow != 0 || ret != 0) {
                        log_print("overflow error = %d\n", overflow);
                        log_error(overflow);
                        log_print("inflate ret = %d\n", ret);
                        log_error(ret);

                        log_print("Compressed array at level %d with gzip flag %d, flush type %d, "
                                  "and hist_bits %d: ",
                                  level, gzip_flag, flush_type, hist_bits);
                        log_uint8_t(z_buf, z_size);
                        log_print("\n");
                        log_print("Data: ");
                        log_uint8_t(in_buf, in_size);

                        printf("Failed on compress single pass overflow\n");
                        print_error(ret);
                        ret = OVERFLOW_TEST_ERROR;
                }
        }

        fin_ret |= ret;
        if (ret)
                goto test_compress_cleanup;

        if (flush_type == NO_FLUSH) {
                create_rand_repeat_data(z_buf, z_size);

                overflow = compress_multi_pass(in_buf, in_size, z_buf, &z_size, flush_type,
                                               gzip_flag, level, dict, dict_len, hist_bits);

                if (overflow != COMPRESS_OUT_BUFFER_OVERFLOW) {
                        if (overflow == 0)
                                ret = inflate_check(z_buf, z_size, in_buf, in_size, gzip_flag, dict,
                                                    dict_len, hist_bits);

                        /* Rarely multi pass overflow will compresses data
                         * better than the initial run. This is to stop that
                         * case from erroring */
                        if (overflow != 0 || ret != 0) {
                                log_print("overflow error = %d\n", overflow);
                                log_error(overflow);
                                log_print("inflate ret = %d\n", ret);
                                log_error(ret);
                                log_print("Compressed array at level %d with gzip flag %d, flush "
                                          "type %d, and hist_bits %d: ",
                                          level, gzip_flag, flush_type, hist_bits);
                                log_uint8_t(z_buf, z_size);
                                log_print("\n");
                                log_print("Data: ");
                                log_uint8_t(in_buf, in_size);

                                printf("Failed on compress multi pass overflow\n");
                                print_error(ret);
                                ret = OVERFLOW_TEST_ERROR;
                        }
                }
                fin_ret |= ret;
        }

test_compress_cleanup:
        free(z_buf);

        return fin_ret;
}

/* Test swapping flush types in the middle of compression */
int
test_flush(uint8_t *in_buf, uint32_t in_size)
{
        int fin_ret = IGZIP_COMP_OK, ret;
        uint32_t z_size, flush_type = 0, gzip_flag, level;
        uint8_t *z_buf = NULL;

        gzip_flag = rand() % 5;
        level = get_rand_level();

        z_size = 2 * in_size + 2 * hdr_bytes + 8;
        if (gzip_flag == IGZIP_GZIP)
                z_size += gzip_extra_bytes;
        else if (gzip_flag == IGZIP_GZIP_NO_HDR)
                z_size += gzip_trl_bytes;
        else if (gzip_flag == IGZIP_ZLIB)
                z_size += zlib_extra_bytes;
        else if (gzip_flag == IGZIP_ZLIB_NO_HDR)
                z_size += zlib_trl_bytes;

        z_buf = malloc(z_size);

        if (z_buf == NULL)
                return MALLOC_FAILED;

        create_rand_repeat_data(z_buf, z_size);

        while (flush_type < 3)
                flush_type = rand() & 0xFFFF;

        /* Test invalid flush */
        ret = compress_single_pass(in_buf, in_size, z_buf, &z_size, flush_type, gzip_flag, level,
                                   NULL, 0, 0);

        if (ret == COMPRESS_GENERAL_ERROR)
                ret = 0;
        else {
                printf("Failed when passing invalid flush parameter\n");
                ret = INVALID_FLUSH_ERROR;
        }

        fin_ret |= ret;
        print_error(ret);

        create_rand_repeat_data(z_buf, z_size);

        /* Test swapping flush type */
        ret = compress_swap_flush(in_buf, in_size, z_buf, &z_size, rand() % 3, level, gzip_flag);

        if (!ret)
                ret = inflate_check(z_buf, z_size, in_buf, in_size, gzip_flag, NULL, 0, 0);

        if (ret) {
                log_print("Compressed array at level %d with gzip flag %d: ", level, gzip_flag);
                log_uint8_t(z_buf, z_size);
                log_print("\n");
                log_print("Data: ");
                log_uint8_t(in_buf, in_size);

                printf("Failed on swapping flush type\n");
                print_error(ret);
        }

        fin_ret |= ret;
        print_error(ret);

        free(z_buf);

        return fin_ret;
}

/* Test there are no length distance pairs across full flushes */
int
test_full_flush(uint8_t *in_buf, uint32_t in_size)
{
        int ret = IGZIP_COMP_OK;
        uint32_t z_size, gzip_flag, level;
        uint8_t *z_buf = NULL;

        gzip_flag = rand() % 5;
        level = get_rand_level();
        z_size = 2 * in_size + MAX_LOOPS * (hdr_bytes + 5);

        if (gzip_flag == IGZIP_GZIP)
                z_size += gzip_extra_bytes;
        else if (gzip_flag == IGZIP_GZIP_NO_HDR)
                z_size += gzip_trl_bytes;
        else if (gzip_flag == IGZIP_ZLIB)
                z_size += zlib_extra_bytes;
        else if (gzip_flag == IGZIP_ZLIB_NO_HDR)
                z_size += zlib_trl_bytes;

        z_buf = malloc(z_size);
        if (z_buf == NULL) {
                print_error(MALLOC_FAILED);
                return MALLOC_FAILED;
        }

        create_rand_repeat_data(z_buf, z_size);

        ret = compress_full_flush(in_buf, in_size, z_buf, &z_size, gzip_flag, level);

        if (!ret)
                ret = inflate_check(z_buf, z_size, in_buf, in_size, gzip_flag, NULL, 0, 0);

        if (ret) {
                log_print("Compressed array at level %d with gzip flag %d and flush type %d: ",
                          level, gzip_flag, FULL_FLUSH);
                log_uint8_t(z_buf, z_size);
                log_print("\n");
                log_print("Data: ");
                log_uint8_t(in_buf, in_size);

                printf("Failed on compress multi pass\n");
                print_error(ret);
        }

        free(z_buf);

        return ret;
}

/* Compress with FULL_FLUSH and small output buffers at each level, supplying more input
 * while a flush is still pending. Each input chunk is placed after data like the input,
 * so a match against history that the flush has dropped decodes to the wrong data. */
int
test_full_flush_pending(uint8_t *in_buf, uint32_t in_size)
{
        int ret = IGZIP_COMP_OK;
        struct isal_zstream stream;
        uint32_t i, level, chunk, out_size, in_processed, z_size, level_buf_size;
        uint8_t *z_buf, *chunk_buf, *level_buf = NULL;
        const uint32_t max_chunk = 128;

        if (in_size > 64 * 1024)
                in_size = 64 * 1024;
        if (in_size == 0)
                return IGZIP_COMP_OK;

        z_size = in_size + (in_size / 32 + 2) * (hdr_bytes + 5);
        z_buf = malloc(z_size);
        chunk_buf = malloc(IGZIP_HIST_SIZE + max_chunk);
        level_buf = malloc(ISAL_DEF_LVL3_DEFAULT);
        if (z_buf == NULL || chunk_buf == NULL || level_buf == NULL) {
                ret = MALLOC_FAILED;
                goto test_full_flush_pending_exit;
        }

        for (i = 0; i < IGZIP_HIST_SIZE; i++)
                chunk_buf[i] = in_buf[(i + in_size / 2) % in_size];

        for (level = ISAL_DEF_MIN_LEVEL; level <= ISAL_DEF_MAX_LEVEL && !ret; level++) {
                level_buf_size = get_rand_level_buf_size(level);
                if (level_buf_size > ISAL_DEF_LVL3_DEFAULT)
                        level_buf_size = ISAL_DEF_LVL3_DEFAULT;

                isal_deflate_init(&stream);
                stream.level = level;
                stream.level_buf = level_buf;
                stream.level_buf_size = level_buf_size;
                stream.flush = FULL_FLUSH;
                stream.avail_in = 0;
                stream.next_out = z_buf;
                in_processed = 0;

                while (stream.internal_state.state != ZSTATE_END) {
                        if (stream.avail_in == 0 && in_processed < in_size) {
                                chunk = rand() % (max_chunk - 31) + 32;
                                if (chunk > in_size - in_processed)
                                        chunk = in_size - in_processed;
                                memcpy(chunk_buf + IGZIP_HIST_SIZE, in_buf + in_processed, chunk);
                                stream.next_in = chunk_buf + IGZIP_HIST_SIZE;
                                stream.avail_in = chunk;
                                in_processed += chunk;
                                stream.end_of_stream = in_processed == in_size;
                        }

                        out_size = rand() % 96 + 1;
                        if (out_size > z_size - stream.total_out) {
                                ret = COMPRESS_OUT_BUFFER_OVERFLOW;
                                break;
                        }
                        stream.avail_out = out_size;

                        ret = isal_deflate(&stream);
                        if (ret)
                                break;
                }

                if (!ret)
                        ret = inflate_check(z_buf, stream.total_out, in_buf, in_size, 0, NULL, 0,
                                            0);

                if (ret) {
                        printf("Failed on compress with pending full flush at level %u\n", level);
                        print_error(ret);
                }
        }

test_full_flush_pending_exit:
        free(level_buf);
        free(chunk_buf);
        free(z_buf);

        return ret;
}

/* Start a stream at the given level and compress data[prefix, prefix + first) with FULL_FLUSH,
 * limiting the total output to out_size bytes (no limit when out_size is 0). With a dictionary
 * structure, data[0, prefix) is the dictionary; otherwise it is compressed first with
 * SYNC_FLUSH. prefix_out returns the output size before the full flush. */
static int
start_full_flush(struct isal_zstream *stream, uint32_t level, uint8_t *level_buf, uint8_t *data,
                 uint32_t prefix, struct isal_dict *dict, uint32_t first, uint8_t *z_buf,
                 uint32_t z_size, uint32_t out_size, uint32_t *prefix_out)
{
        int ret;

        isal_deflate_init(stream);
        stream->level = level;
        stream->level_buf = level_buf;
        stream->level_buf_size = ISAL_DEF_LVL3_DEFAULT;
        stream->next_out = z_buf;
        stream->avail_out = z_size;

        if (dict != NULL) {
                memset(dict, 0, sizeof(*dict));
                ret = isal_deflate_process_dict(stream, dict, data, prefix);
                if (!ret)
                        ret = isal_deflate_reset_dict(stream, dict);
                if (ret)
                        return ret;
        } else if (prefix) {
                stream->flush = SYNC_FLUSH;
                stream->next_in = data;
                stream->avail_in = prefix;
                ret = isal_deflate(stream);
                if (ret)
                        return ret;

                if (stream->avail_in != 0 || stream->internal_state.state != ZSTATE_NEW_HDR)
                        return COMPRESS_GENERAL_ERROR;
        }

        *prefix_out = stream->total_out;
        if (out_size)
                stream->avail_out = out_size - stream->total_out;

        stream->flush = FULL_FLUSH;
        stream->next_in = data + prefix;
        stream->avail_in = first;

        return isal_deflate(stream);
}

/* test_full_flush_pending_marker() starts the full flush at the start of the stream, after a sync
 * flush, or after a dictionary */
#define PENDING_MARKER_STARTS 3
#define PENDING_MARKER_CASES  ((ISAL_DEF_MAX_LEVEL - ISAL_DEF_MIN_LEVEL + 1) * PENDING_MARKER_STARTS)
#define PENDING_MARKER_ALL    ((1u << PENDING_MARKER_CASES) - 1)

/* Not every input can leave the sync marker pending at every level and start, so check further
 * inputs until each level and start has been checked, but at most this many */
#define PENDING_MARKER_MAX_INPUTS 64

static const char *pending_marker_start_name[PENDING_MARKER_STARTS] = { "", " after a sync flush",
                                                                        " after a dictionary" };

static uint32_t
pending_marker_case(uint32_t level, uint32_t start)
{
        return 1u << ((level - ISAL_DEF_MIN_LEVEL) * PENDING_MARKER_STARTS + start);
}

/* Leave the sync marker of a full flush pending at each level, then complete the stream with
 * more input. When the full flush follows a sync flush or a dictionary, the internal buffer
 * holds IGZIP_HIST_SIZE bytes of history, and the new input does not fit next to it. When the
 * full flush starts the stream, no history is kept. The data after the sync marker must
 * decompress on its own. A level and start at which no tried input and output size leaves the
 * sync marker pending is skipped; each level and start that is checked is added to *checked. */
int
test_full_flush_pending_marker(uint8_t *in_buf, uint32_t in_size, uint32_t *checked)
{
        int ret = IGZIP_COMP_OK;
        struct isal_zstream stream;
        struct isal_dict *dict = NULL;
        uint32_t i, j, level, start, prefix, first, out_size, prefix_out, full_out, pending_out;
        uint32_t marker, found, period, data_size, z_size;
        const uint32_t second = IGZIP_HIST_SIZE + 8 * 1024;
        uint8_t *z_buf, *data, *level_buf;
        int state;

        if (in_size == 0)
                return IGZIP_COMP_OK;

        data_size = 2 * IGZIP_HIST_SIZE + 16 + second;
        z_size = 2 * data_size + 1024;
        z_buf = malloc(z_size);
        data = malloc(data_size);
        level_buf = malloc(ISAL_DEF_LVL3_DEFAULT);
        dict = malloc(sizeof(*dict));
        if (z_buf == NULL || data == NULL || level_buf == NULL || dict == NULL) {
                ret = MALLOC_FAILED;
                goto test_full_flush_pending_marker_exit;
        }

        /* Repeat the input within half the history, so that every level compresses the data
         * with matches, including matches of the new input against data before the marker */
        period = in_size < IGZIP_HIST_SIZE / 2 ? in_size : IGZIP_HIST_SIZE / 2;
        for (i = 0; i < data_size; i++)
                data[i] = in_buf[i % period];

        for (level = ISAL_DEF_MIN_LEVEL; level <= ISAL_DEF_MAX_LEVEL && !ret; level++) {
                /* The full flush starts the stream, follows a sync flush, or follows a
                 * dictionary */
                for (start = 0; start < PENDING_MARKER_STARTS && !ret; start++) {
                        prefix = start ? IGZIP_HIST_SIZE : 0;

                        /* Find input and output sizes for the full flush that leave its sync
                         * marker pending */
                        first = 0;
                        pending_out = 0;
                        for (j = 0; j < 16 && !ret && !pending_out; j++) {
                                first = (start ? 1024 : IGZIP_HIST_SIZE) + j;
                                ret = start_full_flush(&stream, level, level_buf, data, prefix,
                                                       start == 2 ? dict : NULL, first, z_buf,
                                                       z_size, 0, &prefix_out);
                                full_out = stream.total_out;

                                for (out_size = full_out - 16; out_size < full_out && !ret;
                                     out_size++) {
                                        if (out_size <= prefix_out)
                                                continue;

                                        ret = start_full_flush(&stream, level, level_buf, data,
                                                               prefix, start == 2 ? dict : NULL,
                                                               first, z_buf, z_size, out_size,
                                                               &prefix_out);
                                        state = stream.internal_state.state;
                                        if (!ret && stream.avail_in == 0 &&
                                            (state == ZSTATE_SYNC_FLUSH ||
                                             state == ZSTATE_TMP_SYNC_FLUSH)) {
                                                pending_out = out_size;
                                                break;
                                        }
                                }
                        }

                        if (!ret && !pending_out)
                                continue;

                        /* Complete the stream with IGZIP_HIST_SIZE + 8 KB more input */
                        stream.next_in = data + prefix + first;
                        stream.avail_in = second;
                        stream.end_of_stream = 1;
                        for (i = 0; i < 8 && stream.internal_state.state != ZSTATE_END && !ret;
                             i++) {
                                stream.avail_out = z_size - stream.total_out;
                                ret = isal_deflate(&stream);
                        }

                        if (!ret && stream.internal_state.state != ZSTATE_END)
                                ret = COMPRESS_LOOP_COUNT_OVERFLOW;

                        if (!ret && start == 2)
                                ret = inflate_check(z_buf, stream.total_out, data + prefix,
                                                    first + second, 0, data, prefix, 0);
                        else if (!ret)
                                ret = inflate_check(z_buf, stream.total_out, data,
                                                    prefix + first + second, 0, NULL, 0, 0);

                        /* The sync marker follows the rest of the block, which fits in the
                         * temporary output buffer */
                        found = 0;
                        for (marker = pending_out;
                             marker < pending_out + 32 && marker + 4 <= stream.total_out;
                             marker++) {
                                if (z_buf[marker] == 0 && z_buf[marker + 1] == 0 &&
                                    z_buf[marker + 2] == 0xff && z_buf[marker + 3] == 0xff) {
                                        found = 1;
                                        break;
                                }
                        }

                        if (!ret && !found)
                                ret = COMPRESS_GENERAL_ERROR;

                        if (!ret)
                                ret = inflate_check(z_buf + marker + 4,
                                                    stream.total_out - marker - 4,
                                                    data + prefix + first, second, 0, NULL, 0, 0);

                        if (ret) {
                                printf("Failed on compress with a pending full flush sync marker "
                                       "at level %u%s\n",
                                       level, pending_marker_start_name[start]);
                                print_error(ret);
                        } else
                                *checked |= pending_marker_case(level, start);
                }
        }

test_full_flush_pending_marker_exit:
        free(dict);
        free(level_buf);
        free(data);
        free(z_buf);

        return ret;
}

/* Fail for each level and start at which test_full_flush_pending_marker() has not checked a
 * pending sync marker */
int
check_full_flush_pending_marker_cases(uint32_t checked)
{
        int ret = IGZIP_COMP_OK;
        uint32_t level, start;

        for (level = ISAL_DEF_MIN_LEVEL; level <= ISAL_DEF_MAX_LEVEL; level++) {
                for (start = 0; start < PENDING_MARKER_STARTS; start++) {
                        if (checked & pending_marker_case(level, start))
                                continue;

                        printf("Failed to leave a full flush sync marker pending at level %u%s\n",
                               level, pending_marker_start_name[start]);
                        ret = COMPRESS_GENERAL_ERROR;
                }
        }

        if (ret)
                print_error(ret);

        return ret;
}

/*
 * Inflates every prefix of a stream that starts with a dynamic block, stateless, and checks that
 * next_in + avail_in stays at the end of the input. When the input ends inside the block header,
 * inflate reads past its end, which must not move next_in past it.
 */
int
test_inflate_truncated(void)
{
        struct isal_zstream stream;
        struct inflate_state state;
        uint8_t *in_buf, *z_buf, *out_buf;
        uint32_t in_size = 4096, z_size = 2 * 4096 + 1024, len, i;
        int ret = IGZIP_COMP_OK, inflate_ret;

        in_buf = malloc(in_size);
        z_buf = malloc(z_size);
        out_buf = malloc(in_size);
        if (in_buf == NULL || z_buf == NULL || out_buf == NULL) {
                ret = MALLOC_FAILED;
                goto exit_truncated_test;
        }

        for (i = 0; i < in_size; i++)
                in_buf[i] = str2[i % (sizeof(str2) - 1)];

        isal_deflate_stateless_init(&stream);
        stream.next_in = in_buf;
        stream.avail_in = in_size;
        stream.next_out = z_buf;
        stream.avail_out = z_size;
        stream.end_of_stream = 1;
        if (isal_deflate_stateless(&stream) != COMP_OK || (z_buf[0] & 6) != 4) {
                printf("Deflate did not start the stream with a dynamic block\n");
                ret = COMPRESS_GENERAL_ERROR;
                goto exit_truncated_test;
        }

        for (len = 0; len <= stream.total_out; len++) {
                isal_inflate_init(&state);
                state.next_in = z_buf;
                state.avail_in = len;
                state.next_out = out_buf;
                state.avail_out = in_size;

                inflate_ret = isal_inflate_stateless(&state);

                if (state.avail_in > len || state.next_in + state.avail_in != z_buf + len) {
                        printf("Inflate of %u of %u bytes returned %d with next_in %+ld and "
                               "avail_in %u\n",
                               len, stream.total_out, inflate_ret, (long) (state.next_in - z_buf),
                               state.avail_in);
                        ret = INFLATE_INPUT_STREAM_INTEGRITY_ERROR;
                        break;
                }
        }

exit_truncated_test:
        free(in_buf);
        free(z_buf);
        free(out_buf);

        return ret;
}

int
test_inflate(struct vect_result *in_vector)
{
        int ret = IGZIP_COMP_OK;
        uint8_t *compress_buf = in_vector->vector, *out_buf = NULL;
        uint64_t compress_len = in_vector->vector_length;
        uint32_t out_size = 0;

        out_size = 10 * in_vector->vector_length;
        out_buf = malloc(out_size);
        if (out_buf == NULL)
                return MALLOC_FAILED;

        ret = inflate_stateless_pass(compress_buf, compress_len, out_buf, &out_size, 0);

        if (ret == INFLATE_LEFTOVER_INPUT)
                ret = ISAL_DECOMP_OK;

        if (ret != in_vector->expected_error)
                printf("Inflate return value incorrect, %d != %d\n", ret,
                       in_vector->expected_error);
        else
                ret = IGZIP_COMP_OK;

        if (!ret) {
                ret = inflate_multi_pass(compress_buf, compress_len, out_buf, &out_size, 0, NULL, 0,
                                         0);

                if (ret == INFLATE_LEFTOVER_INPUT)
                        ret = ISAL_DECOMP_OK;

                if (ret != in_vector->expected_error)
                        printf("Inflate return value incorrect, %d != %d\n", ret,
                               in_vector->expected_error);
                else
                        ret = IGZIP_COMP_OK;
        }

        free(out_buf);

        return ret;
}

/* Writes deflate bits, which fill each byte from its least significant bit */
struct bit_writer {
        uint8_t *next;
        uint64_t bits;
        uint32_t count;
};

static void
write_bits(struct bit_writer *bw, uint32_t value, uint32_t count)
{
        bw->bits |= (uint64_t) value << bw->count;
        bw->count += count;
        while (bw->count >= 8) {
                *bw->next++ = (uint8_t) bw->bits;
                bw->bits >>= 8;
                bw->count -= 8;
        }
}

/* Writes a Huffman code, which deflate stores from its most significant bit */
static void
write_code(struct bit_writer *bw, uint32_t code, uint32_t length)
{
        while (length > 0) {
                length--;
                write_bits(bw, (code >> length) & 1, 1);
        }
}

/* The errors that test_inflate_error() makes inflate find */
enum inflate_error_kind { BAD_LIT_LEN_SYMBOL, BAD_DIST_SYMBOL, BAD_LOOK_BACK, BAD_KINDS };

/*
 * Inflates a block with fixed codes of lit_count literals followed by an invalid lit/len symbol,
 * a length with an invalid distance symbol, or a length with a distance before the start of the
 * output, with pad bytes after the block and out_space bytes of output space after the literals.
 * Checks that inflate returns the error with the literals as its output, and with next_in +
 * avail_in and next_out + avail_out at the ends of the buffers.
 */
int
test_inflate_error(enum inflate_error_kind kind, uint32_t lit_count, uint32_t pad,
                   uint32_t out_space, int stateful)
{
        static const char *kind_names[] = { "invalid lit/len symbol", "invalid distance symbol",
                                            "invalid look back" };
        struct inflate_state state;
        struct bit_writer bw;
        uint8_t *in_buf, *out_buf;
        uint32_t in_size, out_size = lit_count + out_space, i;
        int ret, error = kind == BAD_LOOK_BACK ? ISAL_INVALID_LOOKBACK : ISAL_INVALID_SYMBOL;

        in_buf = malloc(lit_count + pad + 16);
        out_buf = malloc(out_size + 1);
        if (in_buf == NULL || out_buf == NULL) {
                free(in_buf);
                free(out_buf);
                return MALLOC_FAILED;
        }

        bw.next = in_buf;
        bw.bits = 0;
        bw.count = 0;

        /* Final block with fixed codes */
        write_bits(&bw, 1, 1);
        write_bits(&bw, 1, 2);

        for (i = 0; i < lit_count; i++)
                write_code(&bw, 0x30 + 'a', 8);

        if (kind == BAD_LIT_LEN_SYMBOL) {
                /* Lit/len symbol 286, which is not valid */
                write_code(&bw, 0xc0 + 286 - 280, 8);
        } else {
                /* Length 3 */
                write_code(&bw, 1, 7);

                if (kind == BAD_DIST_SYMBOL) {
                        /* Distance symbol 30, which is not valid */
                        write_code(&bw, 30, 5);
                } else {
                        /* Distance 24577, before the start of the output */
                        write_code(&bw, 29, 5);
                        write_bits(&bw, 0, 13);
                }
        }

        /* End of block, and the rest of the last byte */
        write_code(&bw, 0, 7);
        write_bits(&bw, 0, 7);

        memset(bw.next, 0, pad);
        in_size = (uint32_t) (bw.next - in_buf) + pad;

        isal_inflate_init(&state);
        state.next_in = in_buf;
        state.avail_in = in_size;
        state.next_out = out_buf;
        state.avail_out = out_size;

        if (stateful)
                ret = isal_inflate(&state);
        else
                ret = isal_inflate_stateless(&state);

        if (ret != error || state.total_out != lit_count || state.next_out != out_buf + lit_count ||
            state.avail_out != out_size - lit_count ||
            state.next_in + state.avail_in != in_buf + in_size) {
                printf("Inflate error state incorrect for %s %s with %u literals, %u pad, "
                       "%u output space: ret %d total_out %u next_out %+ld avail_out %u "
                       "next_in %+ld avail_in %u\n",
                       kind_names[kind], stateful ? "stateful" : "stateless", lit_count, pad,
                       out_space, ret, state.total_out, (long) (state.next_out - out_buf),
                       state.avail_out, (long) (state.next_in - in_buf), state.avail_in);
                ret = INFLATE_GENERAL_ERROR;
        } else {
                ret = IGZIP_COMP_OK;
                for (i = 0; i < lit_count; i++)
                        if (out_buf[i] != 'a')
                                ret = INFLATE_OUTPUT_STREAM_INTEGRITY_ERROR;
        }

        free(in_buf);
        free(out_buf);

        return ret;
}

/*
 * Runs test_inflate_error() with the error near and far from the ends of the buffers, which
 * decoders can handle in different code
 */
int
test_inflate_errors(void)
{
        static const uint32_t lit_counts[] = { 0, 1, 7, 100, 1000 };
        static const uint32_t pads[] = { 0, 3, 16, 64 };
        static const uint32_t out_spaces[] = { 0, 16, 300, 1024 };
        uint32_t i, l, p, o;
        int ret = 0;

        /* i / 2 is the kind of error, and i % 2 selects stateful inflate */
        for (i = 0; i < 2 * BAD_KINDS; i++)
                for (l = 0; l < sizeof(lit_counts) / sizeof(lit_counts[0]); l++)
                        for (p = 0; p < sizeof(pads) / sizeof(pads[0]); p++)
                                for (o = 0; o < sizeof(out_spaces) / sizeof(out_spaces[0]); o++)
                                        ret |= test_inflate_error(i / 2, lit_counts[l], pads[p],
                                                                  out_spaces[o], i % 2);

        return ret;
}

/* Base lengths and extra bits of the length symbols 257 to 285 */
static const uint16_t len_base[] = { 3,  4,  5,  6,   7,   8,   9,   10,  11, 13,
                                     15, 17, 19, 23,  27,  31,  35,  43,  51, 59,
                                     67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const uint8_t len_extra[] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                     2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };

/* Base distances and extra bits of the distance symbols */
static const uint16_t dist_base[] = {
        1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
        193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
};
static const uint8_t dist_extra[] = { 0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                      6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

/*
 * Code lengths of the dynamic blocks in test_inflate_copies(). Literals 'a' to 'f' and lengths 3
 * to 6 have 4-bit codes, so up to three symbols share one decode table entry. The codes of all
 * literals other than lower case letters, and of lengths 131 to 257, are longer than
 * ISAL_DECODE_LONG_BITS, and the codes of distances 7 to 12 and above 8192 are longer than
 * ISAL_DECODE_SHORT_BITS. Both codes are complete.
 */
static const struct {
        uint16_t first, last;
        uint8_t len;
} dyn_lit_lens[] = {
        { 'a', 'f', 4 },    { 257, 260, 4 },    { 261, 264, 5 },    { 265, 272, 6 },
        { 256, 256, 7 },    { 273, 280, 7 },    { 'g', 'z', 9 },    { 285, 285, 9 },
        { '0', '9', 13 },   { 'A', 'Z', 13 },   { 281, 284, 13 },   { 0x00, 0x2f, 14 },
        { 0x3a, 0x40, 14 }, { 0x5b, 0x60, 14 }, { 0x7b, 0x9b, 14 }, { 0x9c, 0xff, 15 }
};
static const uint8_t dyn_dist_lens[30] = { 3, 4, 2, 4, 3, 11, 12, 4, 4, 5, 5,  5,  6,  6,  6,
                                           5, 6, 7, 7, 7, 7,  6,  7, 8, 9, 10, 13, 14, 15, 15 };

/* The Huffman codes of a block with fixed or dynamic codes */
struct block_codes {
        int dynamic;
        uint16_t lit_code[288];
        uint8_t lit_len[288];
        uint16_t dist_code[30];
        uint8_t dist_len[30];
};

/* Assigns canonical Huffman codes to code lengths, as in RFC 1951 section 3.2.2 */
static void
make_canonical_codes(uint16_t *codes, const uint8_t *lens, uint32_t count)
{
        uint32_t len_count[16] = { 0 }, next_code[16], code = 0, i;

        for (i = 0; i < count; i++)
                len_count[lens[i]]++;
        len_count[0] = 0;
        for (i = 1; i < 16; i++) {
                code = (code + len_count[i - 1]) << 1;
                next_code[i] = code;
        }
        for (i = 0; i < count; i++)
                if (lens[i] != 0)
                        codes[i] = (uint16_t) next_code[lens[i]]++;
}

static void
init_block_codes(struct block_codes *fixed, struct block_codes *dyn)
{
        uint32_t i, j;

        memset(fixed, 0, sizeof(*fixed));
        for (i = 0; i < 288; i++)
                fixed->lit_len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
        memset(fixed->dist_len, 5, sizeof(fixed->dist_len));

        memset(dyn, 0, sizeof(*dyn));
        dyn->dynamic = 1;
        for (i = 0; i < sizeof(dyn_lit_lens) / sizeof(dyn_lit_lens[0]); i++)
                for (j = dyn_lit_lens[i].first; j <= dyn_lit_lens[i].last; j++)
                        dyn->lit_len[j] = dyn_lit_lens[i].len;
        memcpy(dyn->dist_len, dyn_dist_lens, sizeof(dyn->dist_len));

        make_canonical_codes(fixed->lit_code, fixed->lit_len, 288);
        make_canonical_codes(fixed->dist_code, fixed->dist_len, 30);
        make_canonical_codes(dyn->lit_code, dyn->lit_len, 288);
        make_canonical_codes(dyn->dist_code, dyn->dist_len, 30);
}

#define COPY_DATA_SIZE (64 * 1024)
#define COPY_COMP_SIZE (64 * 1024)
#define COPY_PAD       512 /* Bytes checked after the output space, and garbage after the input */

/* A deflate stream written symbol by symbol, and the data it decompresses to */
struct copy_stream {
        struct bit_writer bw;
        const struct block_codes *codes;
        uint32_t rand;
        uint8_t *comp;
        uint32_t comp_size;
        uint8_t *data;
        uint32_t data_size;
        uint8_t *in_buf;
        uint8_t *out_buf;
};

static void
copy_stream_init(struct copy_stream *s, uint32_t seed)
{
        s->bw.next = s->comp;
        s->bw.bits = 0;
        s->bw.count = 0;
        s->rand = seed;
        s->comp_size = 0;
        s->data_size = 0;
}

/* Xorshift, so the streams do not depend on rand() */
static uint32_t
copy_stream_rand(struct copy_stream *s)
{
        s->rand ^= s->rand << 13;
        s->rand ^= s->rand >> 17;
        s->rand ^= s->rand << 5;
        return s->rand;
}

static void
copy_stream_block_start(struct copy_stream *s, const struct block_codes *codes, int final)
{
        static const uint8_t code_len_order[19] = { 16, 17, 18, 0, 8,  7, 9,  6, 10, 5,
                                                    11, 4,  12, 3, 13, 2, 14, 1, 15 };
        uint32_t i;

        s->codes = codes;
        write_bits(&s->bw, final, 1);
        write_bits(&s->bw, codes->dynamic ? 2 : 1, 2);
        if (!codes->dynamic)
                return;

        /* All 286 lit/len and 30 distance code lengths, with a 4-bit code for each length */
        write_bits(&s->bw, 286 - 257, 5);
        write_bits(&s->bw, 30 - 1, 5);
        write_bits(&s->bw, 19 - 4, 4);
        for (i = 0; i < 19; i++)
                write_bits(&s->bw, code_len_order[i] < 16 ? 4 : 0, 3);
        for (i = 0; i < 286; i++)
                write_code(&s->bw, codes->lit_len[i], 4);
        for (i = 0; i < 30; i++)
                write_code(&s->bw, codes->dist_len[i], 4);
}

/* Writes the end of block symbol, and pads the last byte of the final block */
static void
copy_stream_block_end(struct copy_stream *s, int final)
{
        write_code(&s->bw, s->codes->lit_code[256], s->codes->lit_len[256]);
        if (final) {
                write_bits(&s->bw, 0, 7);
                s->comp_size = (uint32_t) (s->bw.next - s->comp);
        }
}

/* Writes a random literal. With dynamic codes, three in four literals have 4-bit codes. */
static void
copy_stream_lit(struct copy_stream *s)
{
        uint32_t r = copy_stream_rand(s);
        uint8_t lit = (uint8_t) (r >> 24);

        if (s->codes->dynamic && (r & 3) != 0)
                lit = (uint8_t) ('a' + (r >> 8) % 6);

        write_code(&s->bw, s->codes->lit_code[lit], s->codes->lit_len[lit]);
        s->data[s->data_size++] = lit;
}

static void
copy_stream_match(struct copy_stream *s, uint32_t len, uint32_t dist)
{
        uint32_t l = 28, d = 29, i;

        while (len < len_base[l])
                l--;
        while (dist < dist_base[d])
                d--;

        write_code(&s->bw, s->codes->lit_code[257 + l], s->codes->lit_len[257 + l]);
        write_bits(&s->bw, len - len_base[l], len_extra[l]);
        write_code(&s->bw, s->codes->dist_code[d], s->codes->dist_len[d]);
        write_bits(&s->bw, dist - dist_base[d], dist_extra[d]);

        for (i = 0; i < len; i++, s->data_size++)
                s->data[s->data_size] = s->data[s->data_size - dist];
}

/*
 * Writes literals until there are dist bytes of data, then a match at distance dist of each
 * length, after 0 to 3 literals
 */
static void
copy_stream_matches(struct copy_stream *s, const uint16_t *lens, uint32_t len_count, uint32_t dist)
{
        uint32_t i, j;

        while (s->data_size < dist)
                copy_stream_lit(s);

        for (i = 0; i < len_count; i++) {
                for (j = 0; j < i % 4; j++)
                        copy_stream_lit(s);
                copy_stream_match(s, lens[i], dist);
        }
}

/* Copies size bytes of the stream from offset to in_buf, followed by garbage */
static uint8_t *
copy_stream_input(struct copy_stream *s, uint32_t offset, uint32_t size)
{
        uint32_t i;

        memcpy(s->in_buf, s->comp + offset, size);
        for (i = 0; i < COPY_PAD; i++)
                s->in_buf[size + i] = (uint8_t) (0xa5 ^ i);

        return s->in_buf + size;
}

/*
 * Inflates the first in_size bytes of the stream into out_size bytes of output space. When
 * in_chunk is 0, inflate is stateless. Otherwise it is stateful and gets in_chunk bytes of input
 * per call. Garbage follows each piece of input, so a decoder that uses bytes past avail_in
 * decodes wrong data. Checks the return code and the output, that inflate writes nothing past the
 * output space, and that next_in + avail_in and next_out + avail_out are the ends of the buffers.
 */
static int
inflate_copy_stream(struct copy_stream *s, const char *name, uint32_t in_size, uint32_t out_size,
                    uint32_t in_chunk)
{
        struct inflate_state state;
        uint8_t *in_end = s->in_buf;
        uint32_t given, calls, expect_out, i;
        int ret = ISAL_DECOMP_OK, expect;

        for (i = 0; i < COPY_PAD; i++)
                s->out_buf[out_size + i] = (uint8_t) (0x5a ^ i);

        isal_inflate_init(&state);
        state.next_out = s->out_buf;
        state.avail_out = out_size;

        if (in_chunk == 0) {
                in_end = copy_stream_input(s, 0, in_size);
                state.next_in = s->in_buf;
                state.avail_in = in_size;
                ret = isal_inflate_stateless(&state);
        } else {
                given = 0;
                for (calls = 0; calls <= 2 * in_size; calls++) {
                        if (state.avail_in == 0 && given < in_size) {
                                state.avail_in =
                                        in_size - given < in_chunk ? in_size - given : in_chunk;
                                in_end = copy_stream_input(s, given, state.avail_in);
                                state.next_in = s->in_buf;
                                given += state.avail_in;
                        }
                        ret = isal_inflate(&state);
                        if (ret != ISAL_DECOMP_OK || state.block_state == ISAL_BLOCK_FINISH)
                                break;
                }
                if (ret == ISAL_DECOMP_OK && state.block_state != ISAL_BLOCK_FINISH)
                        ret = ISAL_END_INPUT;
        }

        if (in_size < s->comp_size)
                expect = ISAL_END_INPUT;
        else if (out_size < s->data_size)
                expect = ISAL_OUT_OVERFLOW;
        else
                expect = ISAL_DECOMP_OK;
        expect_out = out_size < s->data_size ? out_size : s->data_size;

        if (ret != expect || state.total_out > expect_out ||
            (expect != ISAL_END_INPUT && state.total_out != expect_out) ||
            state.next_out != s->out_buf + state.total_out ||
            state.avail_out != out_size - state.total_out ||
            state.next_in + state.avail_in != in_end ||
            memcmp(s->out_buf, s->data, state.total_out) != 0) {
                printf("Inflate %s of %s, %u of %u bytes into %u of %u bytes: ret %d (expected "
                       "%d) total_out %u next_out %+ld avail_out %u next_in %+ld avail_in %u\n",
                       in_chunk ? "stateful" : "stateless", name, in_size, s->comp_size, out_size,
                       s->data_size, ret, expect, state.total_out,
                       (long) (state.next_out - s->out_buf), state.avail_out,
                       (long) (state.next_in - s->in_buf), state.avail_in);
                return INFLATE_GENERAL_ERROR;
        }

        for (i = 0; i < COPY_PAD; i++) {
                if (s->out_buf[out_size + i] != (uint8_t) (0x5a ^ i)) {
                        printf("Inflate %s of %s into %u bytes wrote past the output space\n",
                               in_chunk ? "stateful" : "stateless", name, out_size);
                        return OVERFLOW_TEST_ERROR;
                }
        }

        return IGZIP_COMP_OK;
}

/*
 * Inflates streams with matches at distances that decoders may copy with overlapping vector
 * stores, and inflates them with the end of the output space and the end of the input at each
 * symbol, where decoders leave loops that do not check each store and read
 */
int
test_inflate_copies(void)
{
        static const uint16_t long_lens[] = { 63,  64,  65,  100, 127, 128,
                                              129, 200, 255, 256, 257, 258 };
        static const uint32_t far_dists[] = { 48,  63,  64,  65,   100,  255,
                                              256, 257, 258, 1000, 4097, 32768 };
        static const uint16_t sweep_lens[] = { 3,  4,  5,  6,  7,  8,  9,  10, 15,  16,  17,
                                               18, 31, 32, 33, 34, 63, 64, 65, 100, 200, 258 };
        static const uint32_t sweep_dists[] = { 1, 2, 3, 5, 7, 9, 15, 16, 31, 32, 258 };
        static const uint32_t in_chunks[] = { 1, 7, 8, 9, 31 };
        /* Covers the 320 bytes of output space that the aarch64 fast path keeps free, and more */
        const uint32_t out_extra = 400;
        struct block_codes *codes;
        struct copy_stream s;
        uint16_t lens[64];
        uint32_t len_count = 0, dist, i, j, k, size;
        char name[64];
        int ret = MALLOC_FAILED;

        codes = malloc(2 * sizeof(*codes));
        s.comp = malloc(COPY_COMP_SIZE);
        s.data = malloc(COPY_DATA_SIZE);
        s.in_buf = malloc(COPY_COMP_SIZE + COPY_PAD);
        s.out_buf = malloc(COPY_DATA_SIZE + out_extra + COPY_PAD);
        if (codes == NULL || s.comp == NULL || s.data == NULL || s.in_buf == NULL ||
            s.out_buf == NULL)
                goto exit_copies_test;

        init_block_codes(&codes[0], &codes[1]);

        /* Every length up to 40, so copies end at each byte of two vector stores, then longer ones
         */
        for (i = 3; i <= 40; i++)
                lens[len_count++] = (uint16_t) i;
        for (i = 0; i < sizeof(long_lens) / sizeof(long_lens[0]); i++)
                lens[len_count++] = long_lens[i];

        /* Single blocks with fixed or dynamic codes, and matches of each length at one distance */
        ret = IGZIP_COMP_OK;
        for (i = 0; i < 34 + sizeof(far_dists) / sizeof(far_dists[0]) && !ret; i++) {
                dist = i < 34 ? i + 1 : far_dists[i - 34];
                for (j = 0; j < 2 && !ret; j++) {
                        snprintf(name, sizeof(name), "%s block with distance %u",
                                 j ? "dynamic" : "fixed", dist);
                        copy_stream_init(&s, 2 * dist + j);
                        copy_stream_block_start(&s, &codes[j], 1);
                        copy_stream_matches(&s, lens, len_count, dist);
                        copy_stream_block_end(&s, 1);

                        ret = inflate_copy_stream(&s, name, s.comp_size, s.data_size, 0);
                        if (!ret)
                                ret = inflate_copy_stream(&s, name, s.comp_size,
                                                          s.data_size + out_extra, 0);
                        if (!ret)
                                ret = inflate_copy_stream(&s, name, s.comp_size, s.data_size,
                                                          s.comp_size);
                }
        }

        /*
         * A block with fixed codes then one with dynamic codes, or the reverse, inflated into each
         * output space size, from the input with up to 32 bytes cut off, and in pieces
         */
        for (i = 0; i < sizeof(sweep_dists) / sizeof(sweep_dists[0]) && !ret; i++) {
                dist = sweep_dists[i];
                for (j = 0; j < 2 && !ret; j++) {
                        snprintf(name, sizeof(name), "%s blocks with distance %u",
                                 j ? "dynamic and fixed" : "fixed and dynamic", dist);
                        copy_stream_init(&s, 2 * dist + j + 1000);
                        copy_stream_block_start(&s, &codes[j], 0);
                        copy_stream_matches(&s, sweep_lens,
                                            sizeof(sweep_lens) / sizeof(sweep_lens[0]), dist);
                        copy_stream_block_end(&s, 0);
                        copy_stream_block_start(&s, &codes[1 - j], 1);
                        copy_stream_matches(&s, sweep_lens,
                                            sizeof(sweep_lens) / sizeof(sweep_lens[0]), dist);
                        copy_stream_block_end(&s, 1);

                        for (size = 0; size <= s.data_size + out_extra && !ret; size++)
                                ret = inflate_copy_stream(&s, name, s.comp_size, size, 0);
                        for (size = s.comp_size - 32; size < s.comp_size && !ret; size++)
                                ret = inflate_copy_stream(&s, name, size, s.data_size + out_extra,
                                                          0);
                        for (k = 0; k < sizeof(in_chunks) / sizeof(in_chunks[0]) && !ret; k++)
                                ret = inflate_copy_stream(&s, name, s.comp_size, s.data_size,
                                                          in_chunks[k]);
                }
        }

exit_copies_test:
        free(codes);
        free(s.comp);
        free(s.data);
        free(s.in_buf);
        free(s.out_buf);

        return ret;
}

int
test_large(uint8_t *in_buf, uint32_t in_size, uint64_t large_size)
{

        int ret = IGZIP_COMP_OK;
        uint32_t gzip_flag, level;
        uint32_t z_size = 0, z_size_max = 0, tmp_buf_size;
        uint8_t *z_buf = NULL, *tmp_buf = NULL;
        int flush_type = NO_FLUSH;

        /* Test a non overflow case */
        z_size_max = MAX_LARGE_COMP_BUF_SIZE;

        gzip_flag = rand() % 5;
        level = get_rand_level();

        z_size = z_size_max;
        z_buf = malloc(z_size);
        if (z_buf == NULL) {
                print_error(MALLOC_FAILED);
                return MALLOC_FAILED;
        }
        create_rand_repeat_data(z_buf, z_size);

        tmp_buf_size = IBUF_SIZE;
        tmp_buf = malloc(tmp_buf_size);
        if (tmp_buf == NULL) {
                print_error(MALLOC_FAILED);
                free(z_buf);
                return MALLOC_FAILED;
        }

        ret = compress_ver_rep_buf(in_buf, in_size, large_size, z_buf, z_size, tmp_buf,
                                   tmp_buf_size, flush_type, gzip_flag, level);

        if (ret)
                print_error(ret);

        if (z_buf != NULL) {
                free(z_buf);
                z_buf = NULL;
        }

        if (tmp_buf != NULL) {
                free(tmp_buf);
                tmp_buf = NULL;
        }

        return ret;
}

/*
 * Streams of a non-final dynamic block and a final empty fixed block, where the output buffer can
 * end inside a lit/len decode table entry that holds literals followed by a length, and the match
 * copies from the first byte of the output. Stateless inflate into each smaller buffer must return
 * ISAL_OUT_OVERFLOW with the start of the output.
 */
/* 'a', copy 3 at distance 1, end of block: "aaaa" */
static uint8_t out_overflow_0[] = { 0x0c, 0xc1, 0x01, 0x01, 0x00, 0x00, 0x00, 0x82,
                                    0xa0, 0xad, 0xf8, 0x7f, 0x44, 0x81, 0xdb, 0x00 };
/* 'a', 'b', copy 3 at distance 2, end of block: "ababa" */
static uint8_t out_overflow_1[] = { 0x0c, 0xc1, 0x01, 0x01, 0x00, 0x00, 0x00, 0x82, 0xa0,
                                    0xad, 0xf8, 0x7f, 0x44, 0x81, 0x7e, 0x03, 0x00 };

int
test_inflate_out_overflow(uint8_t *z_buf, uint32_t z_size, char *out)
{
        struct inflate_state state;
        uint8_t out_buf[8];
        uint32_t size, out_size = (uint32_t) strlen(out);
        int ret;

        for (size = 0; size <= out_size; size++) {
                isal_inflate_init(&state);
                state.next_in = z_buf;
                state.avail_in = z_size;
                state.next_out = out_buf;
                state.avail_out = size;
                ret = isal_inflate_stateless(&state);
                if (ret != (size < out_size ? ISAL_OUT_OVERFLOW : ISAL_DECOMP_OK) ||
                    state.total_out != size || memcmp(out_buf, out, size)) {
                        printf("Inflate into %u of %u bytes returned %d with %u bytes\n", size,
                               out_size, ret, state.total_out);
                        return INFLATE_OUT_BUFFER_OVERFLOW;
                }
        }

        return 0;
}

/* Run multiple compression tests on data stored in a file */
int
test_compress_file(char *file_name)
{
        int ret = IGZIP_COMP_OK;
        uint32_t in_size;
        uint8_t *in_buf = NULL;
        FILE *in_file = NULL;

#ifdef _WIN32
        if (fopen_s(&in_file, file_name, "rb") != 0)
                in_file = NULL;
#else
        in_file = fopen(file_name, "rb");
#endif
        if (!in_file) {
                printf("Failed to open file %s\n", file_name);
                return FILE_READ_FAILED;
        }

        in_size = (uint32_t) (get_filesize(in_file));
        if (in_size == 0) {
                /* Check if it's a real error or just an empty file */
                if (fseek(in_file, 0, SEEK_END) != 0 || ftell(in_file) < 0)
                        printf("Failed to get file size for %s\n", file_name);
                else
                        printf("File %s has zero length\n", file_name);
                ret = FILE_READ_FAILED;
                goto exit_comp_file;
        }
        if (in_size > MAX_FILE_SIZE)
                in_size = MAX_FILE_SIZE;

        if (in_size != 0) {
                in_buf = malloc(in_size);
                if (in_buf == NULL) {
                        printf("Failed to allocate in_buf for test_compress_file\n");
                        ret = MALLOC_FAILED;
                        goto exit_comp_file;
                }
                if (fread(in_buf, 1, in_size, in_file) != in_size) {
                        printf("Failed to read in_buf from test_compress_file\n");
                        ret = FILE_READ_FAILED;
                        goto exit_comp_file;
                }
        }

        ret |= test_compress_stateless(in_buf, in_size, NO_FLUSH);
        if (!ret)
                ret |= test_compress_stateless(in_buf, in_size, SYNC_FLUSH);
        if (!ret)
                ret |= test_compress_stateless(in_buf, in_size, FULL_FLUSH);
        if (!ret)
                ret |= test_compress(in_buf, in_size, NO_FLUSH);
        if (!ret)
                ret |= test_compress(in_buf, in_size, SYNC_FLUSH);
        if (!ret)
                ret |= test_compress(in_buf, in_size, FULL_FLUSH);
        if (!ret)
                ret |= test_flush(in_buf, in_size);

        if (ret)
                printf("Failed on file %s\n", file_name);

exit_comp_file:
        if (in_buf != NULL)
                free(in_buf);

        fclose(in_file);
        return ret;
}

int
create_custom_hufftables(struct isal_hufftables *hufftables_custom, size_t file_count,
                         char *files[])
{
        long int file_length;
        struct isal_huff_histogram histogram;
        FILE *file;
        size_t i;

        memset(&histogram, 0, sizeof(histogram));

        for (i = 0; i < file_count; i++) {
                uint8_t *stream = NULL;

                printf("Processing %s\n", files[i]);
#ifdef _WIN32
                if (fopen_s(&file, files[i], "r") != 0)
                        file = NULL;
#else
                file = fopen(files[i], "r");
#endif
                if (file == NULL) {
                        printf("Error opening file\n");
                        return 1;
                }
                if (fseek(file, 0, SEEK_END) != 0) {
                        printf("Error seeking to end of file\n");
                        fclose(file);
                        return 1;
                }
                file_length = ftell(file);
                if (file_length < 0) {
                        printf("Error getting file position\n");
                        fclose(file);
                        return 1;
                }
                if (fseek(file, 0, SEEK_SET) != 0) {
                        printf("Error seeking to start of file\n");
                        fclose(file);
                        return 1;
                }
                long int start_pos = ftell(file);
                if (start_pos < 0) {
                        printf("Error getting file position\n");
                        fclose(file);
                        return 1;
                }
                file_length -= start_pos;

                if (file_length > 0) {
                        stream = malloc(file_length);
                        if (stream == NULL) {
                                printf("Failed to allocate memory to read in file\n");
                                fclose(file);
                                return 1;
                        }
                } else {
                        printf("Zero file length: %s\n", files[i]);
                        fclose(file);
                        return 1;
                }

                if (file_length > 0)
                        if (fread(stream, 1, file_length, file) != file_length) {
                                printf("Error occurred when reading file\n");
                                fclose(file);
                                free(stream);
                                stream = NULL;
                                return 1;
                        }

                /* Create a histogram of frequency of symbols found in stream to
                 * generate the huffman tree.*/
                isal_update_histogram(stream, file_length, &histogram);

                fclose(file);
                if (stream != NULL)
                        free(stream);
        }

        return isal_create_hufftables(hufftables_custom, &histogram);
}

int
main(int argc, char *argv[])
{
        int ret = 0, fin_ret = IGZIP_COMP_OK;
        size_t i = 0, j = 0;
        uint32_t in_size = 0, offset = 0, pending_marker_checked = 0;
        uint8_t *in_buf = NULL;
        struct isal_hufftables hufftables_custom, hufftables_sub;
        uint64_t iterations, large_buf_size;
        size_t argv_index;
        char **input_files;
        size_t file_count;

        argv_index = parse_options(argc, argv);

        input_files = &argv[argv_index];
        file_count = argc - argv_index;

        if (options.verbose) {
                setvbuf(stdout, NULL, _IONBF, 0);

                printf("Window Size: %d K\n", IGZIP_HIST_SIZE / 1024);
                printf("Test Seed  : %d\n", options.test_seed);
                printf("Randoms    : %d\n", options.randoms);
        }
        srand(options.test_seed);

        hufftables_subset = &hufftables_sub;
        if (file_count > 0) {
                ret = create_custom_hufftables(&hufftables_custom, file_count, input_files);
                if (ret == 0)
                        hufftables = &hufftables_custom;
                else {
                        printf("Failed to generate custom hufftable");
                        return -1;
                }
        }

        in_buf = malloc(IBUF_SIZE);

        if (in_buf == NULL) {
                fprintf(stderr, "Can't allocate in_buf memory\n");
                return -1;
        }

        memset(in_buf, 0, IBUF_SIZE);

        if (file_count > 0) {
                printf("igzip_rand_test files:                  ");

                for (i = 0; i < file_count; i++) {
                        ret = test_compress_file(input_files[i]);
                        if (ret)
                                break;
                }

                if (options.verbose)
                        printf("................");
                printf("%s\n", ret ? "Fail" : "Pass");
                if (ret)
                        goto main_exit;
        }

        printf("igzip_rand_test stateless:              ");

        ret = test_compress_stateless((uint8_t *) str1, sizeof(str1), NO_FLUSH);
        if (ret)
                goto exit_stateless_no_flush;

        ret = test_compress_stateless((uint8_t *) str2, sizeof(str2), NO_FLUSH);
        if (ret)
                goto exit_stateless_no_flush;

        for (i = 0; i < options.randoms; i++) {
                in_size = get_rand_data_length();
                offset = rand() % (IBUF_SIZE + 1 - in_size);
                in_buf += offset;

                create_rand_repeat_data(in_buf, in_size);

                ret = test_compress_stateless(in_buf, in_size, NO_FLUSH);

                in_buf -= offset;

                if (options.verbose && (i % (options.randoms / 16) == 0))
                        printf(".");

                if (ret)
                        goto exit_stateless_no_flush;
        }

        for (i = 0; i < options.randoms / 16; i++) {
                create_rand_repeat_data(in_buf, PAGE_SIZE);
                ret |= test_compress_stateless(in_buf, PAGE_SIZE, NO_FLUSH); // good for efence
                if (ret)
                        goto exit_stateless_no_flush;
        }

        ret = test_compress_stateless((uint8_t *) str1, sizeof(str1), SYNC_FLUSH);
        if (ret)
                goto exit_stateless_no_flush;

        ret = test_compress_stateless((uint8_t *) str2, sizeof(str2), SYNC_FLUSH);
        if (ret)
                goto exit_stateless_no_flush;

        for (i = 0; i < 16; i++) {
                in_size = get_rand_data_length();
                offset = rand() % (IBUF_SIZE + 1 - in_size);
                in_buf += offset;

                create_rand_repeat_data(in_buf, in_size);

                ret |= test_compress_stateless(in_buf, in_size, SYNC_FLUSH);

                in_buf -= offset;

                if (ret)
                        break;
        }

exit_stateless_no_flush:
        printf("%s\n", ret ? "Fail" : "Pass");
        if (ret)
                goto main_exit;

        printf("igzip_rand_test stateless FULL_FLUSH:   ");

        ret = test_compress_stateless((uint8_t *) str1, sizeof(str1), FULL_FLUSH);
        if (ret)
                goto exit_stateless_full_flush;

        ret = test_compress_stateless((uint8_t *) str2, sizeof(str2), FULL_FLUSH);
        if (ret)
                goto exit_stateless_full_flush;

        for (i = 0; i < options.randoms; i++) {
                in_size = get_rand_data_length();
                offset = rand() % (IBUF_SIZE + 1 - in_size);
                in_buf += offset;

                create_rand_repeat_data(in_buf, in_size);

                ret = test_compress_stateless(in_buf, in_size, FULL_FLUSH);

                in_buf -= offset;

                if (options.verbose && (i % (options.randoms / 16) == 0))
                        printf(".");

                if (ret)
                        goto exit_stateless_full_flush;
        }

        for (i = 0; i < options.randoms / 16; i++) {
                create_rand_repeat_data(in_buf, PAGE_SIZE);
                ret = test_compress_stateless(in_buf, PAGE_SIZE, FULL_FLUSH); // good for efence
                if (ret)
                        break;
        }

exit_stateless_full_flush:
        printf("%s\n", ret ? "Fail" : "Pass");
        if (ret)
                goto main_exit;

        printf("igzip_rand_test stateful  NO_FLUSH:     ");

        memcpy(in_buf, str1, sizeof(str1));
        ret = test_compress(in_buf, sizeof(str1), NO_FLUSH);
        if (ret)
                goto exit_stateful_no_flush;

        memcpy(in_buf, str2, sizeof(str2));
        ret |= test_compress(in_buf, sizeof(str2), NO_FLUSH);
        if (ret)
                goto exit_stateful_no_flush;

        for (i = 0; i < options.randoms; i++) {
                in_size = get_rand_data_length();
                offset = rand() % (IBUF_SIZE + 1 - in_size);
                in_buf += offset;

                create_rand_repeat_data(in_buf, in_size);

                ret |= test_compress(in_buf, in_size, NO_FLUSH);

                in_buf -= offset;
                if (options.verbose && (i % (options.randoms / 16) == 0))
                        printf(".");

                if (ret)
                        break;
        }

exit_stateful_no_flush:
        printf("%s\n", ret ? "Fail" : "Pass");
        if (ret)
                goto main_exit;

        printf("igzip_rand_test stateful  SYNC_FLUSH:   ");

        memcpy(in_buf, str1, sizeof(str1));
        ret = test_compress(in_buf, sizeof(str1), SYNC_FLUSH);
        if (ret)
                goto exit_stateful_sync_flush;

        memcpy(in_buf, str2, sizeof(str2));
        ret |= test_compress(in_buf, sizeof(str2), SYNC_FLUSH);
        if (ret)
                goto exit_stateful_sync_flush;

        for (i = 0; i < options.randoms; i++) {
                in_size = get_rand_data_length();
                offset = rand() % (IBUF_SIZE + 1 - in_size);
                in_buf += offset;

                create_rand_repeat_data(in_buf, in_size);

                ret |= test_compress(in_buf, in_size, SYNC_FLUSH);

                in_buf -= offset;

                if (options.verbose && (i % (options.randoms / 16) == 0))
                        printf(".");
                if (ret)
                        break;
        }

exit_stateful_sync_flush:
        printf("%s\n", ret ? "Fail" : "Pass");
        if (ret)
                goto main_exit;

        printf("igzip_rand_test stateful  FULL_FLUSH:   ");

        memcpy(in_buf, str1, sizeof(str1));
        ret = test_compress(in_buf, sizeof(str1), FULL_FLUSH);
        if (ret)
                goto exit_stateful_full_flush;

        memcpy(in_buf, str2, sizeof(str2));
        ret |= test_compress(in_buf, sizeof(str2), FULL_FLUSH);
        if (ret)
                goto exit_stateful_full_flush;

        for (i = 0; i < options.randoms; i++) {
                in_size = get_rand_data_length();
                offset = rand() % (IBUF_SIZE + 1 - in_size);
                in_buf += offset;

                create_rand_repeat_data(in_buf, in_size);

                ret |= test_compress(in_buf, in_size, FULL_FLUSH);

                in_buf -= offset;

                if (options.verbose && (i % (options.randoms / 16) == 0))
                        printf(".");
                if (ret)
                        goto exit_stateful_full_flush;
        }

        for (i = 0; i < options.randoms / 8; i++) {
                in_size = get_rand_data_length();
                offset = rand() % (IBUF_SIZE + 1 - in_size);
                in_buf += offset;

                create_rand_repeat_data(in_buf, in_size);

                ret |= test_full_flush(in_buf, in_size);
                ret |= test_full_flush_pending(in_buf, in_size);
                ret |= test_full_flush_pending_marker(in_buf, in_size, &pending_marker_checked);

                in_buf -= offset;

                if (ret)
                        break;
        }

        /* Check further inputs until each level and start has left a sync marker pending */
        for (i = 0;
             !ret && pending_marker_checked != PENDING_MARKER_ALL && i < PENDING_MARKER_MAX_INPUTS;
             i++) {
                in_size = get_rand_data_length();
                offset = rand() % (IBUF_SIZE + 1 - in_size);
                in_buf += offset;

                create_rand_repeat_data(in_buf, in_size);

                ret = test_full_flush_pending_marker(in_buf, in_size, &pending_marker_checked);

                in_buf -= offset;
        }

        if (!ret)
                ret = check_full_flush_pending_marker_cases(pending_marker_checked);

exit_stateful_full_flush:
        printf("%s\n", ret ? "Fail" : "Pass");
        if (ret)
                goto main_exit;

        printf("igzip_rand_test stateful  Change Flush: ");

        ret = test_flush((uint8_t *) str1, sizeof(str1));
        if (ret)
                goto exit_stateful_change_flush;

        ret |= test_flush((uint8_t *) str2, sizeof(str2));
        if (ret)
                goto exit_stateful_change_flush;

        for (i = 0; i < options.randoms / 4; i++) {
                in_size = get_rand_data_length();
                offset = rand() % (IBUF_SIZE + 1 - in_size);
                in_buf += offset;

                create_rand_repeat_data(in_buf, in_size);

                ret |= test_flush(in_buf, in_size);

                in_buf -= offset;

                if (options.verbose && (i % ((options.randoms / 4) / 16) == 0))
                        printf(".");
                if (ret)
                        break;
        }

exit_stateful_change_flush:
        printf("%s\n", ret ? "Fail" : "Pass");
        if (ret)
                goto main_exit;

        if (options.do_large_test) {
                printf("igzip_rand_test large input             ");

                iterations = options.randoms / 256 + 1;
                for (i = 0; i < iterations; i++) {
                        in_size = rand() % (32 * 1024) + 16 * 1024;
                        offset = rand() % (IBUF_SIZE + 1 - in_size);
                        in_buf += offset;

                        large_buf_size = 1;
                        large_buf_size <<= 32;
                        large_buf_size += rand() % (1024 * 1024) + 1;
                        create_rand_repeat_data(in_buf, in_size);

                        ret = test_large(in_buf, in_size, large_buf_size);

                        if (ret)
                                goto exit_large_test;

                        in_buf -= offset;

                        if (options.verbose) {
                                if (iterations < 16) {
                                        for (j = 0; j < 16 / iterations; j++)
                                                printf(".");
                                } else if (i % (iterations / 16) == 0)
                                        printf(".");
                        }
                }

                if (options.verbose && iterations < 16) {
                        for (j = (16 / iterations) * iterations; j < 16; j++)
                                printf(".");
                }

        exit_large_test:
                printf("%s\n", ret ? "Fail" : "Pass");
                if (ret)
                        goto main_exit;
        }

        printf("igzip_rand_test inflate   Truncated:    ");

        ret = test_inflate_truncated();

        if (options.verbose)
                printf("................");
        printf("%s\n", ret ? "Fail" : "Pass");
        if (ret)
                goto main_exit;

        printf("igzip_rand_test inflate   Std Vectors:  ");

        for (i = 0; i < sizeof(std_vect_array) / sizeof(struct vect_result); i++) {
                ret = test_inflate(&std_vect_array[i]);
                if (ret)
                        break;
        }

        if (!ret)
                ret = test_inflate_out_overflow(out_overflow_0, sizeof(out_overflow_0), "aaaa");
        if (!ret)
                ret = test_inflate_out_overflow(out_overflow_1, sizeof(out_overflow_1), "ababa");

        if (options.verbose)
                printf("................");
        printf("%s\n", ret ? "Fail" : "Pass");
        if (ret)
                goto main_exit;

        printf("igzip_rand_test inflate   Negative:     ");

        ret = test_inflate_errors();

        if (options.verbose)
                printf("................");
        printf("%s\n", ret ? "Fail" : "Pass");
        if (ret)
                goto main_exit;

        printf("igzip_rand_test inflate   Copies:       ");

        ret = test_inflate_copies();

        if (options.verbose)
                printf("................");
        printf("%s\n", ret ? "Fail" : "Pass");

main_exit:
        fin_ret |= ret;
        printf("igzip rand test finished: %s\n",
               (fin_ret != IGZIP_COMP_OK) ? "Some tests failed" : "All tests passed");

        free(in_buf);

        return (fin_ret == IGZIP_COMP_OK) ? EXIT_SUCCESS : EXIT_FAILURE;
}
