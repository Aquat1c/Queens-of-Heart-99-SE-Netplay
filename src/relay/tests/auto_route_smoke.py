"""Process-level direct-failure -> AutoPunch/relay route smoke.

The diagnostic validates the real supported game and matched built DLL before
networking, then stops safely after authenticated UDP route commitment without
creating either game process.

The rendezvous/relay service is the caster's own `relay` verb, not a separate
program. The positional arity is unchanged so existing callers keep working;
CMake passes the caster path in both the caster and the relay slot.
"""

from __future__ import annotations

import os
import socket
import subprocess
import sys
import threading
import time


def wait_for_tcp_port(
    host: str,
    port: int,
    proc: subprocess.Popen,
    timeout_s: float = 15.0,
) -> None:
    deadline = time.monotonic() + timeout_s
    while True:
        if proc.poll() is not None:
            err = proc.stderr.read() if proc.stderr is not None else ""
            raise AssertionError(
                f"`qoh99caster relay` exited early "
                f"(exit {proc.returncode}): {err}"
            )
        try:
            with socket.create_connection((host, port), timeout=0.1):
                return
        except OSError:
            if time.monotonic() >= deadline:
                raise AssertionError(
                    f"timed out waiting for {host}:{port} after {timeout_s}s"
                )
            time.sleep(0.02)


def reserve_relay_port() -> int:
    # bind udp first: tcp ephemeral ports can land inside windows hyper-v udp-excluded ranges
    for _ in range(100):
        udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            udp.bind(("127.0.0.1", 0))
            port = udp.getsockname()[1]
        except OSError:
            udp.close()
            continue
        tcp = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            tcp.bind(("127.0.0.1", port))
        except OSError:
            tcp.close()
            udp.close()
            continue
        tcp.close()
        udp.close()
        return port
    for port in range(44000, 45999):
        udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        tcp = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            udp.bind(("127.0.0.1", port))
            tcp.bind(("127.0.0.1", port))
            return port
        except OSError:
            continue
        finally:
            tcp.close()
            udp.close()
    raise RuntimeError("could not reserve a TCP+UDP relay test port")


def reserve_game_port() -> int:
    for port in range(46000, 46998):
        first = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        second = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            first.bind(("127.0.0.1", port))
            second.bind(("127.0.0.1", port + 1))
        except OSError:
            first.close()
            second.close()
            continue
        first.close()
        second.close()
        return port
    raise RuntimeError("could not reserve adjacent UDP game test ports")


def run_pair(
    caster: str,
    relay_port: int,
    game: str,
    netplay_dll: str,
    force_client: bool,
) -> None:
    game_port = reserve_game_port()
    env = os.environ.copy()
    env["QOH99_PUBLIC_IP_OVERRIDE"] = "127.0.0.1"
    env["QOH99_RELAY_OVERRIDE"] = f"127.0.0.1:{relay_port}"
    host_args = [
        caster,
        "host",
        str(game_port),
        "--force-relay",
        "--delay",
        "1",
        "--rollback",
        "4",
        "--rendezvous-only",
        "--game",
        game,
        "--dll",
        netplay_dll,
    ]
    client_args = [
        caster,
        "join",
        f"127.0.0.1:{game_port}",
        "--delay",
        "2",
        "--rollback",
        "5",
        "--rendezvous-only",
        "--game",
        game,
        "--dll",
        netplay_dll,
    ]
    if force_client:
        client_args.insert(3, "--force-relay")

    host = subprocess.Popen(
        host_args, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        text=True, env=env
    )
    host_lines: list[str] = []
    host_ready = threading.Event()

    def _drain_host_stdout() -> None:
        assert host.stdout is not None
        for line in host.stdout:
            host_lines.append(line)
            if line.startswith("Share: "):
                host_ready.set()

    host_reader = threading.Thread(target=_drain_host_stdout, daemon=True)
    host_reader.start()
    host_out = ""
    host_err = ""
    client_out = ""
    client_err = ""
    try:
        deadline = time.monotonic() + 30.0
        while not host_ready.is_set():
            if host.poll() is not None:
                break
            if time.monotonic() >= deadline:
                break
            host_ready.wait(0.05)
        if not host_ready.is_set():
            if host.poll() is None:
                host.kill()
            host.wait(timeout=5)
            host_reader.join(timeout=2)
            host_out = "".join(host_lines)
            host_err = host.stderr.read() if host.stderr is not None else ""
            raise AssertionError(
                f"host did not finish startup within 30s (exit={host.returncode})\n"
                f"host stdout:\n{host_out}\nhost stderr:\n{host_err}"
            )
        client = subprocess.Popen(
            client_args, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, env=env
        )
        try:
            # Sized for the UDP control dial, not TCP's instant refusal. A
            # client whose host forces relay must wait out the full direct
            # budget before falling back, because silence is the only signal a
            # datagram dial gets.
            client_out, client_err = client.communicate(timeout=75)
            host_err = host.stderr.read() if host.stderr is not None else ""
            host.wait(timeout=75)
            host_reader.join(timeout=5)
            host_out = "".join(host_lines)
        finally:
            if client.poll() is None:
                client.kill()
                client.communicate()
    finally:
        if host.poll() is None:
            host.kill()
            host.wait(timeout=5)
        host_reader.join(timeout=2)
        if not host_out:
            host_out = "".join(host_lines)

    if host.returncode != 0 or client.returncode != 0:
        raise AssertionError(
            f"unexpected exits host={host.returncode} client={client.returncode}\n"
            f"host stdout:\n{host_out}\nhost stderr:\n{host_err}\n"
            f"client stdout:\n{client_out}\nclient stderr:\n{client_err}"
        )
    expected = "relay" if force_client else "punched-direct"
    if f"UDP path validated ({expected})" not in host_out:
        raise AssertionError(f"host did not commit {expected}:\n{host_out}")
    if f"Session route={expected}" not in client_out:
        raise AssertionError(f"client did not commit {expected}:\n{client_out}")
    if not force_client:
        required = (
            "Direct connection failed; switching to "
            "AutoPunch/relay automatically"
        )
        if required not in client_out:
            raise AssertionError(
                f"automatic TCP fallback was not observed:\n{client_out}"
            )


def relay_service_command(relay_caster: str, port: int) -> list[str]:
    """Build the service-mode command line for the relay.

    `qoh99caster relay [--bind IP] [--port N]` replaced the standalone
    qoh99relay.exe: the options are identical, they are just reached through
    a caster verb. A Linux orchestrator prefixes this list with `wine`; the
    argument vector itself is platform-neutral.
    """
    return [relay_caster, "relay", "--bind", "127.0.0.1", "--port", str(port)]


def main() -> int:
    if len(sys.argv) != 5:
        print(
            "usage: auto_route_smoke.py <qoh99caster> "
            "<qoh99caster-for-relay> <qoh99.exe> <qoh99_netplay.dll>\n"
            "       the second path is launched as `<exe> relay --bind ...`; "
            "it is normally the same caster",
              file=sys.stderr)
        return 2
    caster = os.path.abspath(sys.argv[1])
    relay_caster = os.path.abspath(sys.argv[2])
    game = os.path.abspath(sys.argv[3])
    netplay_dll = os.path.abspath(sys.argv[4])
    if not os.path.isfile(game):
        raise AssertionError(
            "required complete November qoh99.exe fixture is unavailable: "
            "configure QOH99_AUTO_ROUTE_GAME_EXE to a full, content-attested "
            "installation; the executable-only evidence root is insufficient"
        )
    if not os.path.isfile(netplay_dll):
        raise AssertionError(f"required netplay DLL is unavailable: {netplay_dll}")
    relay_port = reserve_relay_port()
    relay = subprocess.Popen(
        relay_service_command(relay_caster, relay_port),
        stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True
    )
    try:
        wait_for_tcp_port("127.0.0.1", relay_port, relay, timeout_s=15.0)
        run_pair(caster, relay_port, game, netplay_dll,
                 force_client=False)
        run_pair(caster, relay_port, game, netplay_dll,
                 force_client=True)
    finally:
        if relay.poll() is None:
            relay.terminate()
            try:
                relay.wait(timeout=3)
            except subprocess.TimeoutExpired:
                relay.kill()
                relay.wait(timeout=3)
    print("automatic direct-failure, punched-direct, and forced-relay smoke passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
