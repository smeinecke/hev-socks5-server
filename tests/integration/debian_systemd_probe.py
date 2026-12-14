#!/usr/bin/env python3
"""Debian package and systemd integration probe.

Runs inside the disposable systemd container created by
``test-debian-systemd.sh``.
"""
import os
import socket
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import smoke

SERVICE = "hev-socks5-server.service"
INSTANCE = "hev-socks5-server@smoke.service"
MAIN_PORT = 11080
INSTANCE_PORT = 11081
INSTANCE_EFFECTIVE_PORT = 11082


def run(args, check=True):
    result = subprocess.run(args, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True)
    if check and result.returncode != 0:
        raise RuntimeError("%s failed (%d):\n%s" %
                           (" ".join(args), result.returncode,
                            result.stdout))
    return result.stdout


def systemctl(*args, check=True):
    return run(["systemctl"] + list(args), check)


def wait_active(unit, timeout=10.0):
    end = time.time() + timeout
    while time.time() < end:
        result = subprocess.run(["systemctl", "is-active", "--quiet", unit])
        if result.returncode == 0:
            return
        time.sleep(0.1)
    raise RuntimeError("%s did not become active\n%s" %
                       (unit, systemctl("status", unit, check=False)))


def unit_path(name):
    for directory in ("/lib/systemd/system", "/usr/lib/systemd/system"):
        path = os.path.join(directory, name)
        if os.path.exists(path):
            return path
    raise AssertionError("systemd unit not installed: " + name)


def assert_package_installed():
    for path in ("/usr/bin/hev-socks5-server",
                 "/etc/hev-socks5-server.yml",
                 "/etc/hev-socks5-server.d"):
        if not os.path.exists(path):
            raise AssertionError("package path is missing: " + path)

    status = run(["dpkg-query", "-W", "-f=${Status}", "hev-socks5-server"])
    if "install ok installed" not in status:
        raise AssertionError("package is not installed: " + status)

    version = run(["/usr/bin/hev-socks5-server", "--version"])
    if "Version:" not in version:
        raise AssertionError("packaged binary --version failed: " + version)


def verify_units():
    main_unit = unit_path(SERVICE)
    template_unit = unit_path("hev-socks5-server@.service")
    run(["systemd-analyze", "verify", main_unit, template_unit])

    enabled = systemctl("is-enabled", SERVICE).strip()
    if enabled != "enabled":
        raise AssertionError("main service is not enabled: " + enabled)

    with open(main_unit) as f:
        text = f.read()
    if "/etc/hev-socks5-server.d" not in text:
        raise AssertionError("main service does not use the conf.d directory")
    with open(template_unit) as f:
        text = f.read()
    if "/etc/hev-socks5-server/%i.yml" not in text:
        raise AssertionError("instance service does not use the instance path")


def write_main_override():
    path = "/etc/hev-socks5-server.d/99-smoke.yml"
    with open(path, "w") as f:
        f.write("main:\n"
                "  port: %d\n"
                "  listen-address: '127.0.0.1'\n"
                "misc:\n"
                "  log-file: 'stderr'\n"
                "  log-level: 'error'\n" % MAIN_PORT)


def write_instance_config():
    os.makedirs("/etc/hev-socks5-server/smoke.d", exist_ok=True)
    with open("/etc/hev-socks5-server/smoke.yml", "w") as f:
        f.write("main:\n"
                "  workers: 1\n"
                "  port: %d\n"
                "  listen-address: '127.0.0.1'\n"
                "misc:\n"
                "  log-file: 'stderr'\n"
                "  log-level: 'error'\n" % INSTANCE_PORT)
    with open("/etc/hev-socks5-server/smoke.d/00-port.yml", "w") as f:
        f.write("main:\n  port: %d\n" % INSTANCE_EFFECTIVE_PORT)


def wait_tcp_port(port, timeout=5.0):
    end = time.time() + timeout
    while time.time() < end:
        try:
            sock = socket.create_connection(("127.0.0.1", port), 0.2)
            sock.close()
            return
        except OSError:
            time.sleep(0.05)
    raise RuntimeError("port %d did not open" % port)


def assert_closed(port):
    try:
        sock = socket.create_connection(("127.0.0.1", port), 0.2)
    except OSError:
        return
    sock.close()
    raise AssertionError("port %d is unexpectedly open" % port)


def probe_port(echo, port):
    proxy = ("127.0.0.1", port)
    wait_tcp_port(port)
    smoke.probe_socks5_tcp(proxy, "127.0.0.1", echo.tcp_port)
    smoke.probe_socks4_tcp(proxy, "127.0.0.1", echo.tcp_port)
    smoke.probe_udp(proxy, "127.0.0.1", echo.udp_port)


def print_diagnostics():
    for unit in (SERVICE, INSTANCE):
        print("--- systemctl status %s ---" % unit, file=sys.stderr)
        print(systemctl("status", unit, check=False), file=sys.stderr)
        print("--- journal %s ---" % unit, file=sys.stderr)
        print(run(["journalctl", "-u", unit, "-n", "100", "--no-pager"],
                  check=False), file=sys.stderr)


def probe():
    assert_package_installed()
    verify_units()

    with smoke.EchoEndpoint() as echo:
        write_main_override()
        systemctl("restart", SERVICE)
        wait_active(SERVICE)
        probe_port(echo, MAIN_PORT)

        write_instance_config()
        systemctl("start", INSTANCE)
        wait_active(INSTANCE)
        probe_port(echo, INSTANCE_EFFECTIVE_PORT)
        assert_closed(INSTANCE_PORT)


def main():
    try:
        probe()
    except Exception as exc:
        print("debian systemd probe FAILED: %s" % exc, file=sys.stderr)
        print_diagnostics()
        return 1
    finally:
        systemctl("stop", INSTANCE, check=False)
        systemctl("stop", SERVICE, check=False)

    print("debian systemd probe passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
