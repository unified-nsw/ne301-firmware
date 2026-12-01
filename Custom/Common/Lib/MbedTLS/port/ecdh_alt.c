/**
  ******************************************************************************
  * @file    ecdh_alt.c
  * @brief   mbedTLS ECDH PKA offload (P-256) via pka_p256_alt
  *
  * SiteSentry fork (us-v4.3.1-7): curves other than P-256 (a server that picks P-384 or
  * P-521 for the key exchange) used to be refused; they now use software, the same steps as
  * mbedTLS's own ecdh.c (not compiled while these ALT switches are on). P-256 still uses the PKA.
  ******************************************************************************
  */

#define MBEDTLS_ALLOW_PRIVATE_ACCESS   /* the point's X coordinate (SiteSentry fork) */
#include "common.h"

#if defined(MBEDTLS_ECDH_C)
#if defined(MBEDTLS_ECDH_GEN_PUBLIC_ALT) || defined(MBEDTLS_ECDH_COMPUTE_SHARED_ALT)

#include "mbedtls/ecdh.h"
#include "mbedtls/error.h"
#include "pka_p256_alt.h"

#if defined(MBEDTLS_ECDH_GEN_PUBLIC_ALT)
int mbedtls_ecdh_gen_public(mbedtls_ecp_group *grp,
                            mbedtls_mpi *d,
                            mbedtls_ecp_point *Q,
                            int (*f_rng)(void *, unsigned char *, size_t),
                            void *p_rng)
{
    if (grp != NULL && grp->id == MBEDTLS_ECP_DP_SECP256R1) {
        return pka_p256_ecdh_gen_public(grp, d, Q, f_rng, p_rng);
    }
    if (grp == NULL || d == NULL || Q == NULL) {
        return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }
    /* SiteSentry fork: software, as ecdh.c (a private key, then Q = d G) */
    return mbedtls_ecp_gen_keypair(grp, d, Q, f_rng, p_rng);
}
#endif

#if defined(MBEDTLS_ECDH_COMPUTE_SHARED_ALT)
int mbedtls_ecdh_compute_shared(mbedtls_ecp_group *grp,
                                mbedtls_mpi *z,
                                const mbedtls_ecp_point *Q,
                                const mbedtls_mpi *d,
                                int (*f_rng)(void *, unsigned char *, size_t),
                                void *p_rng)
{
    int ret = MBEDTLS_ERR_ERROR_CORRUPTION_DETECTED;
    mbedtls_ecp_point P;

    if (grp != NULL && grp->id == MBEDTLS_ECP_DP_SECP256R1) {
        return pka_p256_ecdh_compute_shared(grp, z, Q, d);
    }
    if (grp == NULL || z == NULL || Q == NULL || d == NULL) {
        return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }

    /* SiteSentry fork: software, as ecdh.c (mbedtls_ecp_mul checks Q is on the curve) */
    mbedtls_ecp_point_init(&P);
    MBEDTLS_MPI_CHK(mbedtls_ecp_mul(grp, &P, d, Q, f_rng, p_rng));
    if (mbedtls_ecp_is_zero(&P)) {
        ret = MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
        goto cleanup;
    }
    MBEDTLS_MPI_CHK(mbedtls_mpi_copy(z, &P.X));

cleanup:
    mbedtls_ecp_point_free(&P);
    return ret;
}
#endif

#endif /* ALT */
#endif /* MBEDTLS_ECDH_C */
