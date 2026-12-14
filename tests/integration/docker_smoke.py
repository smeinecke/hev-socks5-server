#!/usr/bin/env python3
"""Run black-box smoke tests against a hev-socks5-server Docker image."""
import argparse
import os
import socket
import subprocess
import sys
import time

TESTS_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, TESTS_ROOT)

import smoke


def docker(*args, check=True):
    result = subprocess.run(["docker"] + list(args), stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True)
    if check and result.returncode != 0:
        raise RuntimeError("docker %s failed (%d):\n%s" %
                           (" ".join(args), result.returncode, result.stdout))
    return result.stdout


class Container:
    def __init__(self, image, name, host_port, container_port, env=None):
        self.name = name
        cmd = [
            "run", "-d", "--name", name,
            "--add-host", "host.docker.internal:host-gateway",
            "-p", "127.0.0.1:%d:%d" % (host_port, container_port),
        ]
        for key, value in (env or {}).items():
            cmd += ["-e", "%s=%s" % (key, value)]
        cmd.append(image)
        docker(*cmd)
        self.host_port = host_port

    def running(self):
        out = docker("inspect", "-f", "{{.State.Running}}", self.name,
                     check=False)
        return out.strip() == "true"

    def logs(self):
        return docker("logs", self.name, check=False)

    def exec(self, *args):
        return docker("exec", self.name, *args)

    def wait_listen(self, timeout=10.0):
        end = time.time() + timeout
        while time.time() < end:
            if not self.running():
                raise RuntimeError("container exited:\n" + self.logs())
            try:
                sock = socket.create_connection(("127.0.0.1", self.host_port),
                                                0.2)
                sock.close()
                return
            except OSError:
                time.sleep(0.05)
        raise RuntimeError("container port did not open:\n" + self.logs())

    def remove(self):
        docker("rm", "-f", self.name, check=False)

    def __enter__(self):
        return self

    def __exit__(self, *args):
        self.remove()


def with_logs(container, func, description):
    try:
        func()
    except Exception as exc:
        raise RuntimeError("%s: %s\n--- container logs ---\n%s" %
                           (description, exc, container.logs()))


def check_default(image, echo, host_port):
    name = "hev-docker-default-%d" % os.getpid()
    with Container(image, name, host_port, 1080) as container:
        container.wait_listen()

        def checks():
            proxy = ("127.0.0.1", host_port)
            target = "host.docker.internal"
            smoke.probe_socks5_tcp(proxy, target, echo.tcp_port)
            smoke.probe_socks4_tcp(proxy, target, echo.tcp_port)

        with_logs(container, checks, "default container smoke failed")


def check_environment(image, echo, host_port):
    username = "smoke user"
    password = "p@ss:word #1'x"
    env = {
        "PORT": "1081",
        "LISTEN_ADDRESS": "0.0.0.0",
        "AUTH": username + ":" + password,
    }
    name = "hev-docker-env-%d" % os.getpid()
    with Container(image, name, host_port, 1081, env) as container:
        container.wait_listen()

        def checks():
            override = container.exec(
                "cat", "/tmp/hev-socks5-server.d/99-docker.yml")
            if "port: 1081" not in override:
                raise AssertionError("PORT override is missing:\n" + override)
            if "listen-address: '0.0.0.0'" not in override:
                raise AssertionError("LISTEN_ADDRESS override is missing:\n" +
                                     override)

            proxy = ("127.0.0.1", host_port)
            target = "host.docker.internal"
            smoke.probe_socks5_tcp(proxy, target, echo.tcp_port,
                                   username, password)
            smoke.assert_rejected(smoke.probe_socks5_tcp, proxy, target,
                                  echo.tcp_port)
            smoke.assert_rejected(smoke.probe_socks5_tcp, proxy, target,
                                  echo.tcp_port, username, "wrong")
            smoke.assert_rejected(smoke.probe_socks4_tcp, proxy, target,
                                  echo.tcp_port)
            if password in container.logs():
                raise AssertionError("container log discloses the password")

        with_logs(container, checks, "environment container smoke failed")


def check_invalid_environment(image):
    cases = (
        ({"PORT": "108x"}, "PORT must contain only digits"),
        ({"AUTH": "missing-colon"}, "AUTH must use the form"),
        ({"AUTH": "user:"}, "must not be empty"),
    )
    for index, (env, needle) in enumerate(cases):
        name = "hev-docker-invalid-%d-%d" % (os.getpid(), index)
        cmd = ["run", "-d", "--name", name]
        for key, value in env.items():
            cmd += ["-e", "%s=%s" % (key, value)]
        cmd.append(image)
        docker(*cmd)
        try:
            end = time.time() + 5.0
            while time.time() < end:
                out = docker("inspect", "-f", "{{.State.Running}}", name,
                             check=False)
                if out.strip() != "true":
                    break
                time.sleep(0.05)
            else:
                raise AssertionError("invalid environment was accepted: %r" %
                                     env)

            exit_code = docker("inspect", "-f", "{{.State.ExitCode}}",
                               name).strip()
            logs = docker("logs", name, check=False)
            if exit_code == "0" or needle not in logs:
                raise AssertionError(
                    "invalid environment %r was not diagnosed (exit %s):\n%s" %
                    (env, exit_code, logs))
        finally:
            docker("rm", "-f", name, check=False)


def docker_bridge_gateway():
    out = docker("network", "inspect", "bridge", "-f",
                 "{{(index .IPAM.Config 0).Gateway}}")
    gateway = out.strip()
    if not gateway:
        raise RuntimeError("could not determine Docker bridge gateway")
    return gateway


def run(image):
    gateway = docker_bridge_gateway()
    ports = smoke.free_ports(2)
    with smoke.EchoEndpoint(bind_host=gateway) as echo:
        check_default(image, echo, ports[0])
        check_environment(image, echo, ports[1])
        check_invalid_environment(image)


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="smoke test a hev-socks5-server Docker image")
    parser.add_argument("image", help="local Docker image name or ID")
    args = parser.parse_args(argv)

    try:
        run(args.image)
    except Exception as exc:
        print("docker smoke test FAILED: %s" % exc, file=sys.stderr)
        return 1

    print("docker smoke test passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
