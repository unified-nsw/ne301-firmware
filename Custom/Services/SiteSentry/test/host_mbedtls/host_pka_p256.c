/*
 * SiteSentry fork, host tests only (us-v4.3.1-7): a software stand-in for the camera's P-256
 * PKA functions (Custom/Common/Lib/MbedTLS/port/pka_p256_alt.c), which drive the STM32N6 PKA
 * unit. The camera's port/ecdsa_alt.c and port/ecdh_alt.c call these for P-256, as on the
 * camera. Like the real ones, they take P-256 only and refuse any other curve, and the verify
 * uses the leftmost 32 bytes of a longer hash (hash_to_p256 in pka_p256_alt.c).
 * ss_host_pka_calls counts the calls, so a test can see which path a signature took.
 */
#define MBEDTLS_ALLOW_PRIVATE_ACCESS
#include "common.h"
#include <string.h>
#include "mbedtls/ecp.h"
#include "mbedtls/ecdsa.h"
#include "mbedtls/error.h"
#include "pka_p256_alt.h"

#include <stdio.h>

unsigned long ss_host_pka_calls;

static int urandom(void *ctx, unsigned char *buf, size_t len)
{
    (void)ctx;
    FILE *f = fopen("/dev/urandom", "rb");
    size_t n = f ? fread(buf, 1, len, f) : 0;
    if (f) fclose(f);
    return n == len ? 0 : MBEDTLS_ERR_ECP_RANDOM_FAILED;
}

static int p256_only(const mbedtls_ecp_group *grp)
{
    ss_host_pka_calls++;
    return grp != NULL && grp->id == MBEDTLS_ECP_DP_SECP256R1;
}

int pka_p256_ecdsa_verify(mbedtls_ecp_group *grp, const unsigned char *buf, size_t blen,
                          const mbedtls_ecp_point *Q, const mbedtls_mpi *r, const mbedtls_mpi *s)
{
    if (!p256_only(grp) || buf == NULL || Q == NULL || r == NULL || s == NULL) return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    int ret;
    unsigned char h[32] = { 0 };
    size_t n = blen > 32 ? 32 : blen;
    memcpy(h + (32 - n), buf, n);
    mbedtls_mpi e, w, u1, u2;
    mbedtls_ecp_point R;
    mbedtls_mpi_init(&e); mbedtls_mpi_init(&w); mbedtls_mpi_init(&u1); mbedtls_mpi_init(&u2);
    mbedtls_ecp_point_init(&R);
    if (mbedtls_mpi_cmp_int(r, 1) < 0 || mbedtls_mpi_cmp_mpi(r, &grp->N) >= 0 ||
        mbedtls_mpi_cmp_int(s, 1) < 0 || mbedtls_mpi_cmp_mpi(s, &grp->N) >= 0) {
        ret = MBEDTLS_ERR_ECP_VERIFY_FAILED;
        goto cleanup;
    }
    MBEDTLS_MPI_CHK(mbedtls_mpi_read_binary(&e, h, 32));
    MBEDTLS_MPI_CHK(mbedtls_mpi_mod_mpi(&e, &e, &grp->N));
    MBEDTLS_MPI_CHK(mbedtls_mpi_inv_mod(&w, s, &grp->N));
    MBEDTLS_MPI_CHK(mbedtls_mpi_mul_mpi(&u1, &e, &w));
    MBEDTLS_MPI_CHK(mbedtls_mpi_mod_mpi(&u1, &u1, &grp->N));
    MBEDTLS_MPI_CHK(mbedtls_mpi_mul_mpi(&u2, r, &w));
    MBEDTLS_MPI_CHK(mbedtls_mpi_mod_mpi(&u2, &u2, &grp->N));
    MBEDTLS_MPI_CHK(mbedtls_ecp_muladd(grp, &R, &u1, &grp->G, &u2, Q));
    MBEDTLS_MPI_CHK(mbedtls_mpi_mod_mpi(&R.X, &R.X, &grp->N));
    ret = (!mbedtls_ecp_is_zero(&R) && mbedtls_mpi_cmp_mpi(&R.X, r) == 0) ? 0 : MBEDTLS_ERR_ECP_VERIFY_FAILED;
cleanup:
    mbedtls_mpi_free(&e); mbedtls_mpi_free(&w); mbedtls_mpi_free(&u1); mbedtls_mpi_free(&u2);
    mbedtls_ecp_point_free(&R);
    return ret;
}

int pka_p256_ecdsa_sign(mbedtls_ecp_group *grp, mbedtls_mpi *r, mbedtls_mpi *s, const mbedtls_mpi *d,
                        const unsigned char *buf, size_t blen,
                        int (*f_rng)(void *, unsigned char *, size_t), void *p_rng)
{
    /* a TLS client without a client certificate never signs */
    (void)grp; (void)r; (void)s; (void)d; (void)buf; (void)blen; (void)f_rng; (void)p_rng;
    ss_host_pka_calls++;
    return MBEDTLS_ERR_PLATFORM_FEATURE_UNSUPPORTED;
}

int pka_p256_ecdh_gen_public(mbedtls_ecp_group *grp, mbedtls_mpi *d, mbedtls_ecp_point *Q,
                             int (*f_rng)(void *, unsigned char *, size_t), void *p_rng)
{
    if (!p256_only(grp)) return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    return mbedtls_ecp_gen_keypair(grp, d, Q, f_rng, p_rng);
}

int pka_p256_ecdh_compute_shared(mbedtls_ecp_group *grp, mbedtls_mpi *z,
                                 const mbedtls_ecp_point *Q, const mbedtls_mpi *d)
{
    if (!p256_only(grp)) return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    int ret;
    mbedtls_ecp_point P;
    mbedtls_ecp_point_init(&P);
    /* the PKA takes no random source; mbedTLS's software multiply needs one for blinding */
    MBEDTLS_MPI_CHK(mbedtls_ecp_mul(grp, &P, d, Q, urandom, NULL));
    MBEDTLS_MPI_CHK(mbedtls_ecp_is_zero(&P) ? MBEDTLS_ERR_ECP_BAD_INPUT_DATA : 0);
    MBEDTLS_MPI_CHK(mbedtls_mpi_copy(z, &P.X));
cleanup:
    mbedtls_ecp_point_free(&P);
    return ret;
}
