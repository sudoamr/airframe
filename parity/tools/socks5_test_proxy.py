#!/usr/bin/env python3
"""A small proxy for testing airside's proxy support: SOCKS5 with
username/password auth (RFC 1929), CONNECT and UDP ASSOCIATE, and HTTP CONNECT
with Basic auth on the same port. Logs every request.

  socks5_test_proxy.py [--port 1081] [--user u --password p]
"""
import argparse
import ipaddress
import select
import socket
import struct
import threading


def log(*a):
    print(*a, flush=True)


def read_exact(s, n):
    data = b""
    while len(data) < n:
        chunk = s.recv(n - len(data))
        if not chunk:
            raise EOFError
        data += chunk
    return data


def read_addr(s):
    atyp = read_exact(s, 1)[0]
    if atyp == 1:
        host = socket.inet_ntoa(read_exact(s, 4))
    elif atyp == 3:
        host = read_exact(s, read_exact(s, 1)[0]).decode()
    elif atyp == 4:
        host = socket.inet_ntop(socket.AF_INET6, read_exact(s, 16))
    else:
        raise ValueError("atyp")
    port = struct.unpack("!H", read_exact(s, 2))[0]
    return host, port


def reply(s, code, host="0.0.0.0", port=0):
    s.sendall(b"\x05" + bytes([code]) + b"\x00\x01" + socket.inet_aton(host) +
              struct.pack("!H", port))


def pipe(a, b):
    try:
        while True:
            r, _, _ = select.select([a, b], [], [])
            for x in r:
                data = x.recv(65536)
                if not data:
                    return
                (b if x is a else a).sendall(data)
    except OSError:
        pass
    finally:
        a.close()
        b.close()


def udp_relay(control, client_ip):
    """SOCKS5 UDP: datagrams from the client carry a header naming the
    destination; replies get a header naming the source."""
    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp.bind(("0.0.0.0", 0))
    reply(control, 0, "127.0.0.1", udp.getsockname()[1])
    client_addr = None
    try:
        while True:
            r, _, _ = select.select([udp, control], [], [])
            if control in r:
                if not control.recv(1):
                    return
            if udp in r:
                data, addr = udp.recvfrom(65536)
                if addr[0] == client_ip or addr[0] == "127.0.0.1" and client_addr is None or addr == client_addr:
                    client_addr = addr
                    atyp = data[3]
                    if atyp == 1:
                        host = socket.inet_ntoa(data[4:8]); rest = data[8:]
                    elif atyp == 3:
                        n = data[4]; host = data[5:5 + n].decode(); rest = data[5 + n:]
                    else:
                        host = socket.inet_ntop(socket.AF_INET6, data[4:20]); rest = data[20:]
                    port = struct.unpack("!H", rest[:2])[0]
                    payload = rest[2:]
                    log(f"UDP -> {host}:{port} ({len(payload)} bytes)")
                    udp.sendto(payload, (socket.gethostbyname(host), port))
                else:
                    header = b"\x00\x00\x00\x01" + socket.inet_aton(addr[0]) + struct.pack("!H", addr[1])
                    log(f"UDP <- {addr[0]}:{addr[1]} ({len(data)} bytes)")
                    if client_addr:
                        udp.sendto(header + data, client_addr)
    finally:
        udp.close()
        control.close()


def handle_http(conn, first, user, password):
    head = first
    while b"\r\n\r\n" not in head:
        chunk = conn.recv(4096)
        if not chunk:
            return
        head += chunk
    lines = head.split(b"\r\n\r\n")[0].decode().split("\r\n")
    method, target, _ = lines[0].split(" ", 2)
    headers = {k.lower(): v.strip() for k, v in (l.split(":", 1) for l in lines[1:] if ":" in l)}
    if user is not None:
        import base64
        want = "Basic " + base64.b64encode(f"{user}:{password}".encode()).decode()
        if headers.get("proxy-authorization") != want:
            log("HTTP AUTH refused")
            conn.sendall(b"HTTP/1.1 407 Proxy Authentication Required\r\nProxy-Authenticate: Basic realm=x\r\nContent-Length: 0\r\n\r\n")
            conn.close()
            return
    if method != "CONNECT":
        conn.sendall(b"HTTP/1.1 405 Method Not Allowed\r\nContent-Length: 0\r\n\r\n")
        conn.close()
        return
    host, port = target.rsplit(":", 1)
    log(f"HTTP CONNECT {host}:{port}")
    up = socket.create_connection((host.strip("[]"), int(port)), timeout=10)
    up.settimeout(None)
    conn.sendall(b"HTTP/1.1 200 Connection established\r\n\r\n")
    pipe(conn, up)


def handle(conn, user, password):
    try:
        first = conn.recv(1, socket.MSG_PEEK)
        if first and first != b"\x05":
            handle_http(conn, b"", user, password)
            return
        ver, n = read_exact(conn, 2)
        methods = read_exact(conn, n)
        need_auth = user is not None
        if need_auth:
            if 2 not in methods:
                conn.sendall(b"\x05\xff"); return
            conn.sendall(b"\x05\x02")
            read_exact(conn, 1)
            u = read_exact(conn, read_exact(conn, 1)[0]).decode()
            p = read_exact(conn, read_exact(conn, 1)[0]).decode()
            ok = u == user and p == password
            conn.sendall(b"\x01" + (b"\x00" if ok else b"\x01"))
            if not ok:
                log("AUTH refused", u); return
        else:
            conn.sendall(b"\x05\x00")
        _, cmd, _ = read_exact(conn, 3)
        host, port = read_addr(conn)
        if cmd == 1:
            log(f"CONNECT {host}:{port}")
            up = socket.create_connection((host, port), timeout=10)
            up.settimeout(None)
            reply(conn, 0)
            pipe(conn, up)
        elif cmd == 3:
            log(f"UDP ASSOCIATE (client says {host}:{port})")
            udp_relay(conn, conn.getpeername()[0])
        else:
            reply(conn, 7)
    except Exception as e:  # noqa: BLE001
        log("error", type(e).__name__, e)
        conn.close()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=1081)
    ap.add_argument("--user")
    ap.add_argument("--password")
    a = ap.parse_args()
    srv = socket.socket()
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", a.port))
    srv.listen(64)
    log(f"socks5 test proxy on 127.0.0.1:{a.port}")
    while True:
        conn, _ = srv.accept()
        threading.Thread(target=handle, args=(conn, a.user, a.password), daemon=True).start()


if __name__ == "__main__":
    main()
