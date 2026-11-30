"""SiteSentry fork, host tests only: a TLS front for a plain TCP server, as MediaMTX's rtmps
listener is a TLS front for its RTMP server. ffmpeg can serve rtmp:// but not rtmps://, so
rtmps_e2e.sh puts this in front of it.

Usage: python3 tls_proxy.py <listen port> <cert.pem> <key.pem> <target port> <connections>
"""
import socket
import ssl
import sys
import threading


def pipe(src, dst):
    try:
        while True:
            data = src.recv(65536)
            if not data:
                break
            dst.sendall(data)
    except OSError:
        pass
    finally:
        for s in (src, dst):
            try:
                s.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass


def main():
    port, cert, key, target, count = int(sys.argv[1]), sys.argv[2], sys.argv[3], int(sys.argv[4]), int(sys.argv[5])
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    ctx.load_cert_chain(cert, key)
    srv = socket.socket()
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", port))
    srv.listen(4)
    srv.settimeout(30)
    threads = []
    for _ in range(count):
        try:
            raw, _ = srv.accept()
        except socket.timeout:
            break
        try:
            tls = ctx.wrap_socket(raw, server_side=True)
        except (ssl.SSLError, OSError) as e:
            print(f"tls_proxy: handshake refused by the client ({e.__class__.__name__})", flush=True)
            raw.close()
            continue
        back = socket.create_connection(("127.0.0.1", target))
        for a, b in ((tls, back), (back, tls)):
            t = threading.Thread(target=pipe, args=(a, b), daemon=True)
            t.start()
            threads.append(t)
    for t in threads:
        t.join(30)


if __name__ == "__main__":
    main()
