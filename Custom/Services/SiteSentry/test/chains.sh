#!/bin/sh
# SiteSentry fork (us-v4.3.1-7): certificate chains shaped like the real public ones, checked with
# the camera's own mbedTLS configuration and ECDSA/ECDH code (chain_test, see chain_test.c).
#
# A test copy of each CA is made here with fresh keys (never a real private key), with the same
# key type, curve and signature hash as the real one:
#   ISRG Root X1  RSA 4096, sha256WithRSA        ISRG Root X2  P-384, ecdsa-with-SHA384
#   Root YR       RSA 4096, sha256WithRSA        Root YE       P-384, ecdsa-with-SHA384
#   GTS Root R1   RSA 4096, sha384WithRSA        GTS Root R4   P-384, ecdsa-with-SHA384
#   cross-signs   X2 by X1 (SHA-256), YR by X1 (SHA-256), YE by X2 (SHA-384)
#   intermediates E7 P-384 by X2, R11 RSA 2048 by X1, YR2 RSA 2048 by YR, YE2 P-384 by YE,
#                 WE1 P-256 by R4 (SHA-384), WR1 RSA 2048 by R1 (Cloudflare and Supabase Storage)
#   leaves        P-256 (certbot's default ECDSA key) or RSA 2048, for "localhost", signed by the
#                 intermediate with its hash: ecdsa-with-SHA384 under E7 and YE2, SHA-256 under
#                 WE1, sha256WithRSA under R11, YR2 and WR1; one P-384 leaf under E7.
# Each served chain (leaf first, as MediaMTX sends fullchain.pem) is checked offline, then in a
# real TLS handshake by the camera's live video TLS code (ss_rtmps.c) with openssl s_server.
# Usage: sh chains.sh <chain_test binary> <work dir> <public cert dir>
set -e
BIN=$1
DIR=$2
PUB=$3
mkdir -p "$DIR"
cd "$DIR"

ca_self() {  # name subject keytype hash
  case $3 in
    rsa4096) openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:4096 -out $1.key 2>/dev/null ;;
    p384) openssl ecparam -name secp384r1 -genkey -noout -out $1.key ;;
  esac
  openssl req -x509 -new -key $1.key -$4 -days 3650 -subj "$2" -out $1.pem \
    -addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign,cRLSign" 2>/dev/null
}
csr() {  # name subject keytype
  case $3 in
    rsa2048) openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:2048 -out $1.key 2>/dev/null ;;
    p256) openssl ecparam -name prime256v1 -genkey -noout -out $1.key ;;
    p384) openssl ecparam -name secp384r1 -genkey -noout -out $1.key ;;
    reuse) ;;
  esac
  openssl req -new -key $1.key -subj "$2" -out $1.csr 2>/dev/null
}
sign() {  # out csr-name issuer hash kind
  if [ "$5" = ca ]; then
    printf "basicConstraints=critical,CA:TRUE\nkeyUsage=critical,keyCertSign,cRLSign,digitalSignature\n" > ext.cnf
  else
    printf "basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature,keyEncipherment\nextendedKeyUsage=serverAuth\nsubjectAltName=DNS:localhost\n" > ext.cnf
  fi
  openssl x509 -req -in $2.csr -CA $3.pem -CAkey $3.key -CAcreateserial -$4 -days 3000 -extfile ext.cnf -out $1.pem 2>/dev/null
}

if [ ! -s ok ]; then
  ISRG="/C=US/O=Internet Security Research Group (SiteSentry test)"
  GEN_Y="/C=US/O=ISRG (SiteSentry test)"
  GTS="/C=US/O=Google Trust Services LLC (SiteSentry test)"
  LE="/C=US/O=Let's Encrypt (SiteSentry test)"
  ca_self x1 "$ISRG/CN=ISRG Root X1" rsa4096 sha256
  ca_self x2 "$ISRG/CN=ISRG Root X2" p384 sha384
  ca_self yr "$GEN_Y/CN=Root YR" rsa4096 sha256
  ca_self ye "$GEN_Y/CN=Root YE" p384 sha384
  ca_self gtsr1 "$GTS/CN=GTS Root R1" rsa4096 sha384
  ca_self gtsr4 "$GTS/CN=GTS Root R4" p384 sha384
  # cross-signs: the root's own key and name, issued by the older root
  cp x2.key x2c.key; csr x2c "$ISRG/CN=ISRG Root X2" reuse; sign x2-by-x1 x2c x1 sha256 ca
  cp yr.key yrc.key; csr yrc "$GEN_Y/CN=Root YR" reuse; sign yr-by-x1 yrc x1 sha256 ca
  cp ye.key yec.key; csr yec "$GEN_Y/CN=Root YE" reuse; sign ye-by-x2 yec x2 sha384 ca
  # intermediates
  csr e7 "$LE/CN=E7" p384; sign e7 e7 x2 sha384 ca
  csr r11 "$LE/CN=R11" rsa2048; sign r11 r11 x1 sha256 ca
  csr yr2 "$LE/CN=YR2" rsa2048; sign yr2 yr2 yr sha256 ca
  csr ye2 "$LE/CN=YE2" p384; sign ye2 ye2 ye sha384 ca
  csr we1 "$GTS/CN=WE1" p256; sign we1 we1 gtsr4 sha384 ca
  csr wr1 "$GTS/CN=WR1" rsa2048; sign wr1 wr1 gtsr1 sha256 ca
  # leaves
  csr leaf_e "/CN=localhost" p256; sign leaf_e leaf_e e7 sha384 leaf
  csr leaf_e384 "/CN=localhost" p384; sign leaf_e384 leaf_e384 e7 sha384 leaf
  csr leaf_r "/CN=localhost" rsa2048; sign leaf_r leaf_r r11 sha256 leaf
  csr leaf_yr "/CN=localhost" rsa2048; sign leaf_yr leaf_yr yr2 sha256 leaf
  csr leaf_ye "/CN=localhost" p256; sign leaf_ye leaf_ye ye2 sha384 leaf
  csr leaf_we "/CN=localhost" p256; sign leaf_we leaf_we we1 sha256 leaf
  csr leaf_wr "/CN=localhost" rsa2048; sign leaf_wr leaf_wr wr1 sha256 leaf
  # the roots the camera would hold: the test copies in the bundle's order, and subsets
  cat x1.pem x2.pem yr.pem ye.pem gtsr1.pem gtsr4.pem > bundle.pem
  cat x1.pem x2.pem gtsr1.pem gtsr4.pem > bundle9006.pem
  touch ok
fi

fail=0
port=48500
# case: name, leaf, served intermediates (in order), roots file, expect, [s_server options]
check() {
  name=$1; leaf=$2; chain=$3; roots=$4; expect=$5; opts=$6
  cat $leaf.pem > served.pem
  : > inter.pem
  for c in $chain; do cat $c.pem >> served.pem; cat $c.pem >> inter.pem; done
  "$BIN" verify "$name (offline)" served.pem $roots localhost $expect || fail=1
  port=$((port + 1))
  if [ -s inter.pem ]; then cc="-cert_chain inter.pem"; else cc=""; fi
  # shellcheck disable=SC2086
  openssl s_server -accept $port -cert $leaf.pem -key $leaf.key $cc $opts -naccept 1 -quiet >/dev/null 2>&1 &
  spid=$!
  sleep 0.3
  "$BIN" tls "$name (TLS handshake)" $port $roots localhost $expect || fail=1
  kill $spid 2>/dev/null || true
  wait $spid 2>/dev/null || true
}

echo "== Certificate chains shaped like the real ones, with the camera's mbedTLS =="
echo "Let's Encrypt, 2024 hierarchy (E and R intermediates)"
check "ECDSA leaf, E7 (P-384, SHA-384), root X2" leaf_e "e7" bundle.pem ok
check "ECDSA leaf, E7, X2 cross-signed by X1, roots X1 only" leaf_e "e7 x2-by-x1" x1.pem ok
check "ECDSA leaf, E7, X2 by X1, the camera's roots" leaf_e "e7 x2-by-x1" bundle.pem ok
check "P-384 leaf (certbot --elliptic-curve secp384r1), E7, root X2" leaf_e384 "e7" bundle.pem ok
check "ECDSA leaf, E7, P-384 key exchange (server prefers secp384r1)" leaf_e "e7" bundle.pem ok "-groups secp384r1"
check "RSA leaf, R11, root X1 (RSA 4096)" leaf_r "r11" bundle.pem ok
check "RSA leaf, R11, P-384 key exchange (server prefers secp384r1)" leaf_r "r11" bundle.pem ok "-groups secp384r1"
echo "Let's Encrypt, Generation Y (YR and YE)"
check "RSA leaf, YR2, Root YR" leaf_yr "yr2" bundle.pem ok
check "RSA leaf, YR2, Root YR by X1 (default chain), roots X1 only" leaf_yr "yr2 yr-by-x1" x1.pem ok
check "RSA leaf, YR2, Root YR by X1 (default chain), the camera's roots" leaf_yr "yr2 yr-by-x1" bundle.pem ok
check "RSA leaf, YR2 only (short chain), 9006's roots: refused" leaf_yr "yr2" bundle9006.pem 0x8
check "ECDSA leaf, YE2 (P-384), Root YE" leaf_ye "ye2" bundle.pem ok
check "ECDSA leaf, YE2, Root YE by X2, X2 by X1 (default chain), roots X1 only" leaf_ye "ye2 ye-by-x2 x2-by-x1" x1.pem ok
check "ECDSA leaf, YE2, Root YE by X2, roots X2 only" leaf_ye "ye2 ye-by-x2" x2.pem ok
check "ECDSA leaf, YE2 only (short chain), 9006's roots: refused" leaf_ye "ye2" bundle9006.pem 0x8
echo "Google Trust Services (Cloudflare, Supabase Storage)"
check "ECDSA leaf, WE1 (P-256 by R4 with SHA-384), GTS Root R4" leaf_we "we1" bundle.pem ok
check "RSA leaf, WR1, GTS Root R1 (RSA 4096)" leaf_wr "wr1" bundle.pem ok
echo "Refusals say why"
check "the leaf alone (no intermediate sent): refused, not trusted" leaf_e "" bundle.pem 0x8
check "a chain under a root the camera does not hold: refused" leaf_wr "wr1" x1.pem 0x8
cat leaf_r.pem r11.pem > served.pem
"$BIN" verify "RSA leaf, R11, wrong host name: refused (offline)" served.pem bundle.pem video.example 0x4 || fail=1

echo "== Real public certificates and the plain words =="
"$BIN" unit "$PUB" || fail=1
if [ $fail = 0 ]; then echo "All certificate chain checks passed"; fi
exit $fail
