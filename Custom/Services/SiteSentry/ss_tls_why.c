/**
 * @file ss_tls_why.c
 * @brief SiteSentry fork (us-v4.3.1-7): refused certificate reasons in plain words. See ss_tls_why.h.
 */
#include "ss_tls_why.h"
#include <string.h>

static const struct {
    uint32_t mask;
    const char *words;
} k_why[] = {
    { SS_TLS_NOT_TRUSTED, "not from a trusted root" },
    { SS_TLS_CN_MISMATCH, "wrong host name" },
    { SS_TLS_EXPIRED | SS_TLS_FUTURE, "expired or not yet valid" },
    { SS_TLS_BAD_MD | SS_TLS_BAD_PK | SS_TLS_BAD_KEY, "unsupported signature or key" },
    { SS_TLS_KEY_USAGE | SS_TLS_EXT_KEY_USAGE | SS_TLS_NS_CERT_TYPE, "not for a server" },
    { SS_TLS_REVOKED, "revoked" },
    { SS_TLS_MISSING, "no certificate sent" },
};

static void append(char *out, size_t n, size_t *len, const char *s)
{
    size_t k = strlen(s);
    if (*len + 1 >= n) return;
    if (k > n - 1 - *len) k = n - 1 - *len;
    memcpy(out + *len, s, k);
    *len += k;
    out[*len] = '\0';
}

unsigned ss_tls_why(uint32_t flags, unsigned max_items, char *out, size_t n)
{
    if (!out || n == 0) return 0;
    out[0] = '\0';
    size_t len = 0;
    unsigned count = 0;
    uint32_t known = 0;
    for (size_t i = 0; i < sizeof(k_why) / sizeof(k_why[0]); i++) known |= k_why[i].mask;
    for (size_t i = 0; i <= sizeof(k_why) / sizeof(k_why[0]); i++) {
        const char *w;
        if (i < sizeof(k_why) / sizeof(k_why[0])) {
            if (!(flags & k_why[i].mask)) continue;
            w = k_why[i].words;
        } else {
            if (!(flags & ~known)) continue;
            w = "other problem";
        }
        if (max_items && count >= max_items) break;
        if (count) append(out, n, &len, ", ");
        append(out, n, &len, w);
        count++;
    }
    return count;
}
