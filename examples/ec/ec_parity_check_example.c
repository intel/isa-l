#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "erasure_code.h"

// Demonstrate parity verification by recomputing encoded rows into separate
// application-owned buffers and comparing them with the stored parity.
#define EC_SOURCES   4
#define EC_PARITY    2
#define EC_FRAGMENTS (EC_SOURCES + EC_PARITY)
#define EC_LEN       4096

int
main(void)
{
        unsigned char encode_matrix[EC_FRAGMENTS * EC_SOURCES];
        unsigned char gftbls[32 * EC_SOURCES * EC_PARITY];
        unsigned char *fragments[EC_FRAGMENTS] = { NULL };
        unsigned char *dest_try[EC_PARITY] = { NULL };
        int i, j, ret = 1;

        for (i = 0; i < EC_FRAGMENTS; i++) {
                fragments[i] = malloc(EC_LEN);
                if (fragments[i] == NULL) {
                        fprintf(stderr, "alloc error: fragment %d\n", i);
                        goto cleanup;
                }
        }
        for (i = 0; i < EC_PARITY; i++) {
                dest_try[i] = malloc(EC_LEN);
                if (dest_try[i] == NULL) {
                        fprintf(stderr, "alloc error: temporary parity %d\n", i);
                        goto cleanup;
                }
        }

        // Use repeatable source data so the example has no random setup.
        for (i = 0; i < EC_SOURCES; i++)
                for (j = 0; j < EC_LEN; j++)
                        fragments[i][j] = (unsigned char) (i * 29 + j * 17);

        gf_gen_cauchy1_matrix(encode_matrix, EC_FRAGMENTS, EC_SOURCES);
        ec_init_tables(EC_SOURCES, EC_PARITY, encode_matrix + EC_SOURCES * EC_SOURCES, gftbls);

        // Generate stored parity, then independently recompute into temporary buffers.
        ec_encode_data(EC_LEN, EC_SOURCES, EC_PARITY, gftbls, fragments, fragments + EC_SOURCES);
        ec_encode_data(EC_LEN, EC_SOURCES, EC_PARITY, gftbls, fragments, dest_try);

        for (i = 0; i < EC_PARITY; i++) {
                if (memcmp(dest_try[i], fragments[EC_SOURCES + i], EC_LEN) != 0) {
                        fprintf(stderr, "parity mismatch in fragment %d\n", EC_SOURCES + i);
                        goto cleanup;
                }
        }

        printf("parity verification: Pass\n");
        ret = 0;

cleanup:
        for (i = 0; i < EC_FRAGMENTS; i++)
                free(fragments[i]);
        for (i = 0; i < EC_PARITY; i++)
                free(dest_try[i]);

        return ret;
}