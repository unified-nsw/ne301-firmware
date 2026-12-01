/**
  ******************************************************************************
  * @file    ecdsa_alt.c
  * @brief   mbedTLS ECDSA PKA offload (P-256) via pka_p256_alt
  *
  * SiteSentry fork (us-v4.3.1-7): the PKA code handles P-256 only, and the stock
  * mbedtls_ecdsa_verify() below refused every other curve. With MBEDTLS_ECDSA_VERIFY_ALT
  * defined, mbedTLS's own verify is not compiled, so a P-384 signature (ISRG Root X2 and
  * Root YE over Let's Encrypt's E and YE intermediates, which sign the server's certificate;
  * GTS Root R4) could not be checked at all and the certificate was refused as "not
  * trusted". Other curves now use software: the same steps as mbedTLS's ecdsa.c (SEC1 4.1.4),
  * on mbedTLS's public big number and curve functions. P-256 still uses the PKA.
  ******************************************************************************
  */

#define MBEDTLS_ALLOW_PRIVATE_ACCESS   /* the point's X coordinate (SiteSentry fork) */
#include "common.h"

#if defined(MBEDTLS_ECDSA_C)
#if defined(MBEDTLS_ECDSA_SIGN_ALT) || defined(MBEDTLS_ECDSA_VERIFY_ALT)

#include "mbedtls/ecdsa.h"
#include "mbedtls/error.h"
#include "pka_p256_alt.h"

#if defined(MBEDTLS_ECDSA_SIGN_ALT)
int mbedtls_ecdsa_sign(mbedtls_ecp_group *grp,
                       mbedtls_mpi *r,
                       mbedtls_mpi *s,
                       const mbedtls_mpi *d,
                       const unsigned char *buf,
                       size_t blen,
                       int (*f_rng)(void *, unsigned char *, size_t),
                       void *p_rng)
{
    if (grp != NULL && grp->id == MBEDTLS_ECP_DP_SECP256R1) {
        return pka_p256_ecdsa_sign(grp, r, s, d, buf, blen, f_rng, p_rng);
    }
    return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
}
#endif

#if defined(MBEDTLS_ECDSA_VERIFY_ALT)
/* SiteSentry fork: software verify for curves the PKA code does not take (P-384, P-521).
 * Step for step mbedTLS 3.6's mbedtls_ecdsa_verify_restartable() without the restart. */
static int ecdsa_verify_sw(mbedtls_ecp_group *grp,
                           const unsigned char *buf,
                           size_t blen,
                           const mbedtls_ecp_point *Q,
                           const mbedtls_mpi *r,
                           const mbedtls_mpi *s)
{
    int ret = MBEDTLS_ERR_ERROR_CORRUPTION_DETECTED;
    mbedtls_mpi e, s_inv, u1, u2;
    mbedtls_ecp_point R;
    size_t n_size, use_size;

    /* curves such as Curve25519 cannot be used for ECDSA */
    if (!mbedtls_ecdsa_can_do(grp->id) || grp->N.p == NULL) {
        return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }

    mbedtls_ecp_point_init(&R);
    mbedtls_mpi_init(&e); mbedtls_mpi_init(&s_inv);
    mbedtls_mpi_init(&u1); mbedtls_mpi_init(&u2);

    /* 1: r and s in 1..n-1 */
    if (mbedtls_mpi_cmp_int(r, 1) < 0 || mbedtls_mpi_cmp_mpi(r, &grp->N) >= 0 ||
        mbedtls_mpi_cmp_int(s, 1) < 0 || mbedtls_mpi_cmp_mpi(s, &grp->N) >= 0) {
        ret = MBEDTLS_ERR_ECP_VERIFY_FAILED;
        goto cleanup;
    }

    /* 3: the hash as a number: its leftmost nbits bits, reduced mod n */
    n_size = (grp->nbits + 7) / 8;
    use_size = blen > n_size ? n_size : blen;
    MBEDTLS_MPI_CHK(mbedtls_mpi_read_binary(&e, buf, use_size));
    if (use_size * 8 > grp->nbits) {
        MBEDTLS_MPI_CHK(mbedtls_mpi_shift_r(&e, use_size * 8 - grp->nbits));
    }
    if (mbedtls_mpi_cmp_mpi(&e, &grp->N) >= 0) {
        MBEDTLS_MPI_CHK(mbedtls_mpi_sub_mpi(&e, &e, &grp->N));
    }

    /* 4: u1 = e / s mod n, u2 = r / s mod n */
    MBEDTLS_MPI_CHK(mbedtls_mpi_inv_mod(&s_inv, s, &grp->N));
    MBEDTLS_MPI_CHK(mbedtls_mpi_mul_mpi(&u1, &e, &s_inv));
    MBEDTLS_MPI_CHK(mbedtls_mpi_mod_mpi(&u1, &u1, &grp->N));
    MBEDTLS_MPI_CHK(mbedtls_mpi_mul_mpi(&u2, r, &s_inv));
    MBEDTLS_MPI_CHK(mbedtls_mpi_mod_mpi(&u2, &u2, &grp->N));

    /* 5: R = u1 G + u2 Q */
    MBEDTLS_MPI_CHK(mbedtls_ecp_muladd(grp, &R, &u1, &grp->G, &u2, Q));
    if (mbedtls_ecp_is_zero(&R)) {
        ret = MBEDTLS_ERR_ECP_VERIFY_FAILED;
        goto cleanup;
    }

    /* 6 to 8: xR mod n must equal r */
    MBEDTLS_MPI_CHK(mbedtls_mpi_mod_mpi(&R.X, &R.X, &grp->N));
    if (mbedtls_mpi_cmp_mpi(&R.X, r) != 0) {
        ret = MBEDTLS_ERR_ECP_VERIFY_FAILED;
        goto cleanup;
    }

cleanup:
    mbedtls_ecp_point_free(&R);
    mbedtls_mpi_free(&e); mbedtls_mpi_free(&s_inv);
    mbedtls_mpi_free(&u1); mbedtls_mpi_free(&u2);
    return ret;
}

int mbedtls_ecdsa_verify(mbedtls_ecp_group *grp,
                         const unsigned char *buf,
                         size_t blen,
                         const mbedtls_ecp_point *Q,
                         const mbedtls_mpi *r,
                         const mbedtls_mpi *s)
{
    if (grp != NULL && grp->id == MBEDTLS_ECP_DP_SECP256R1) {
        return pka_p256_ecdsa_verify(grp, buf, blen, Q, r, s);
    }
    if (grp == NULL || buf == NULL || Q == NULL || r == NULL || s == NULL) {
        return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }
    return ecdsa_verify_sw(grp, buf, blen, Q, r, s);   /* SiteSentry fork */
}
#endif

#endif /* ALT */
#endif /* MBEDTLS_ECDSA_C */
