#!/usr/bin/env python3
# SiteSentry fork, host tests only (us-v4.3.1-8, 9009): a wake server that accepts the camera's
# login over TLS and answers its subscription with a chosen SUBACK return code: 0x80 (MQTT 3.1.1
# failure), 0x87 (not authorized: NanoMQ 0.25.7 sends it even on 3.1.1), 0x8F, or a granted QoS
# 0x00 to 0x02. mosquitto's own access list grants the subscription and filters what it delivers
# instead, so these answers are played here.
# Usage: wake_fake_broker.py <port> <cert> <key> [code, hex, default 80]   (one connection)
import socket, ssl, sys

port, cert, key = int(sys.argv[1]), sys.argv[2], sys.argv[3]
code = int(sys.argv[4], 16) if len(sys.argv) > 4 else 0x80
ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
ctx.load_cert_chain(cert, key)
srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(("127.0.0.1", port))
srv.listen(1)
srv.settimeout(30)
conn, _ = srv.accept()
tls = ctx.wrap_socket(conn, server_side=True)
tls.settimeout(10)

def packet():
    head = tls.recv(1)
    if not head:
        return None, b""
    mult, length = 1, 0
    while True:
        b = tls.recv(1)[0]
        length += (b & 127) * mult
        mult *= 128
        if not b & 128:
            break
    body = b""
    while len(body) < length:
        body += tls.recv(length - len(body))
    return head[0], body

try:
    t, _ = packet()
    if t is not None and t >> 4 == 1:              # CONNECT
        tls.sendall(bytes([0x20, 0x02, 0x00, 0x00]))  # CONNACK accepted
        t, body = packet()
        if t is not None and t >> 4 == 8:          # SUBSCRIBE
            tls.sendall(bytes([0x90, 0x03, body[0], body[1], code]))   # SUBACK with the chosen code
        packet()                                   # wait for the camera to go
except Exception:
    pass
tls.close()
