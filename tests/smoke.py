#!/usr/bin/env python3
"""Cross-platform executable smoke test for hev-socks5-server.

This is intentionally small and self-contained: it uses only loopback
networking, starts a real server binary, and speaks real SOCKS4/SOCKS5 to it.
It complements, but does not replace, the deeper Linux namespace test suite.
"""
import argparse
import os
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from hevtest import client


class EchoEndpoint:
    """TCP and UDP echo endpoints bound to ephemeral ports."""

    def __init__(self, bind_host="127.0.0.1"):
        self.bind_host = bind_host
        self.closed = False

        self.tcp = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.tcp.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.tcp.bind((bind_host, 0))
        self.tcp.listen(64)
        self.tcp_port = self.tcp.getsockname()[1]

        self.udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.udp.bind((bind_host, 0))
        self.udp_port = self.udp.getsockname()[1]

        threading.Thread(target=self._accept_loop, daemon=True).start()
        threading.Thread(target=self._udp_loop, daemon=True).start()

    def _accept_loop(self):
        while not self.closed:
            try:
                conn, _ = self.tcp.accept()
            except OSError:
                return
            conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            threading.Thread(target=self._tcp_echo, args=(conn,),
                             daemon=True).start()

    @staticmethod
    def _tcp_echo(conn):
        try:
            while True:
                data = conn.recv(65536)
                if not data:
                    return
                conn.sendall(data)
        except OSError:
            pass
        finally:
            conn.close()

    def _udp_loop(self):
        while not self.closed:
            try:
                data, addr = self.udp.recvfrom(65535)
                self.udp.sendto(data, addr)
            except OSError:
                if self.closed:
                    return
                time.sleep(0.01)

    def close(self):
        self.closed = True
        for sock in (self.tcp, self.udp):
            try:
                sock.close()
            except OSError:
                pass

    def __enter__(self):
        return self

    def __exit__(self, *args):
        self.close()


def yaml_single_quoted(value):
    return "'" + str(value).replace("'", "''") + "'"


def free_port():
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    try:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]
    finally:
        sock.close()


def free_ports(count):
    ports = set()
    while len(ports) < count:
        ports.add(free_port())
    return sorted(ports)


def write_base_config(path, port):
    with open(path, "w") as f:
        f.write("main:\n"
                "  workers: 2\n"
                "  port: %d\n"
                "  listen-address: '127.0.0.1'\n"
                "misc:\n"
                "  log-file: 'stderr'\n"
                "  log-level: 'error'\n" % port)


def write_port_override(path, port):
    with open(path, "w") as f:
        f.write("main:\n  port: %d\n" % port)


def write_auth_override(path, username, password):
    with open(path, "w") as f:
        f.write("auth:\n"
                "  username: %s\n"
                "  password: %s\n" % (yaml_single_quoted(username),
                                      yaml_single_quoted(password)))


class ServerProcess:
    def __init__(self, binary, config_path, confd_path, port, workdir):
        self.log_path = os.path.join(workdir, "server-%d.log" % port)
        self._log_file = open(self.log_path, "wb")
        self.proc = subprocess.Popen(
            [binary, config_path, confd_path], stdin=subprocess.DEVNULL,
            stdout=self._log_file, stderr=subprocess.STDOUT)
        try:
            self.wait_listen(port)
        except BaseException:
            self.stop(check=False)
            raise

    def wait_listen(self, port, timeout=10.0):
        end = time.time() + timeout
        while time.time() < end:
            if self.proc.poll() is not None:
                raise RuntimeError("server exited with %s\n%s" %
                                   (self.proc.returncode, self.log()))
            try:
                sock = socket.create_connection(("127.0.0.1", port), 0.2)
                sock.close()
                return
            except OSError:
                time.sleep(0.03)
        raise RuntimeError("server did not listen on port %d\n%s" %
                           (port, self.log()))

    def log(self):
        try:
            with open(self.log_path, "r", errors="replace") as f:
                return f.read()
        except OSError:
            return ""

    def stop(self, check=True):
        if self.proc.poll() is None:
            if os.name == "nt":
                self.proc.terminate()
            else:
                self.proc.send_signal(signal.SIGINT)
            try:
                self.proc.wait(5)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
        self._log_file.close()
        if check and os.name != "nt" and self.proc.returncode != 0:
            raise RuntimeError("server did not stop cleanly (%s)\n%s" %
                               (self.proc.returncode, self.log()))

    def __enter__(self):
        return self

    def __exit__(self, *args):
        self.stop()


def probe_socks5_tcp(proxy, target_host, target_port, user=None, pw=None):
    sock = client.connect(proxy, target_host, target_port, user=user, pw=pw)
    try:
        if not client.tcp_echo(sock, 256):
            raise AssertionError("SOCKS5 TCP echo mismatch")
    finally:
        sock.close()


def probe_socks4_tcp(proxy, target_host, target_port):
    sock = client.socks4_connect(proxy, target_host, target_port)
    try:
        if not client.tcp_echo(sock, 256):
            raise AssertionError("SOCKS4 TCP echo mismatch")
    finally:
        sock.close()


def probe_udp(proxy, target_host, target_port, user=None, pw=None):
    payload = os.urandom(128)
    for mode in ("udp", "tcp"):
        with client.UdpSession(proxy, user=user, pw=pw, mode=mode,
                               timeout=5.0) as session:
            got, _ = client.udp_roundtrip(session, target_host, target_port,
                                          payload, timeout=5.0, retries=5)
            if got != payload:
                raise AssertionError("%s UDP echo mismatch" % mode)


def assert_rejected(func, *args, **kwargs):
    try:
        result = func(*args, **kwargs)
    except OSError:
        return
    if hasattr(result, "close"):
        result.close()
    raise AssertionError("request was accepted but should have been rejected")


def run_smoke(binary):
    binary = os.path.abspath(binary)
    if not os.path.exists(binary):
        raise RuntimeError("server binary not found: %s" % binary)

    version = subprocess.run([binary, "--version"], stdin=subprocess.DEVNULL,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True, timeout=5)
    if version.returncode != 0 or "Version:" not in version.stdout:
        raise RuntimeError("--version failed: %s" % version.stdout)

    username = "smoke user"
    password = "p@ss:word #1'x"

    with tempfile.TemporaryDirectory(prefix="hev-smoke-") as workdir:
        with EchoEndpoint() as echo:
            base_port, first_override_port, proxy_port = free_ports(3)
            config_path = os.path.join(workdir, "smoke.yml")
            confd_path = os.path.join(workdir, "smoke.d")
            os.makedirs(confd_path)

            write_base_config(config_path, base_port)
            write_port_override(os.path.join(confd_path, "00-port.yml"),
                                first_override_port)
            write_port_override(os.path.join(confd_path, "01-port.yml"),
                                proxy_port)

            proxy = ("127.0.0.1", proxy_port)
            with ServerProcess(binary, config_path, confd_path, proxy_port,
                               workdir):
                probe_socks5_tcp(proxy, "127.0.0.1", echo.tcp_port)
                probe_socks4_tcp(proxy, "127.0.0.1", echo.tcp_port)
                probe_udp(proxy, "127.0.0.1", echo.udp_port)

            write_auth_override(os.path.join(confd_path, "02-auth.yml"),
                                username, password)
            with ServerProcess(binary, config_path, confd_path, proxy_port,
                               workdir):
                probe_socks5_tcp(proxy, "127.0.0.1", echo.tcp_port,
                                 username, password)
                probe_udp(proxy, "127.0.0.1", echo.udp_port,
                          username, password)
                assert_rejected(probe_socks5_tcp, proxy, "127.0.0.1",
                                echo.tcp_port)
                assert_rejected(probe_socks5_tcp, proxy, "127.0.0.1",
                                echo.tcp_port, username, "wrong")
                assert_rejected(probe_socks4_tcp, proxy, "127.0.0.1",
                                echo.tcp_port)

    return proxy_port


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="run a loopback SOCKS4/SOCKS5 smoke test")
    parser.add_argument("binary", help="hev-socks5-server executable")
    args = parser.parse_args(argv)

    try:
        port = run_smoke(args.binary)
    except Exception as exc:
        print("smoke test FAILED: %s" % exc, file=sys.stderr)
        return 1

    print("smoke test passed (proxy port %d)" % port)
    return 0


if __name__ == "__main__":
    sys.exit(main())
