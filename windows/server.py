"""One hardware worker per transform on a host/guest-only TAP."""
import selectors
import socket
import subprocess
import sys
import time
from pathlib import Path

TAP = "n6media"
ADDRESS = ("169.254.42.1", 49161)
WORKER = Path(__file__).resolve().with_name("mf-worker")


def check_interfaces(text, ready=False):
    devices = {row.split(":")[0].strip() for row in text.splitlines()[2:]}
    if devices - {"lo", TAP} or (ready and TAP not in devices):
        raise SystemExit("expected a private network namespace and dedicated TAP")


def main(avc=False):
    address = (ADDRESS[0], 49162) if avc else ADDRESS
    worker = WORKER.with_name("avc-worker") if avc else WORKER
    interfaces = Path("/proc/net/dev")
    if not worker.is_file():
        raise SystemExit(f"missing {worker.name}")
    with socket.socket() as listener, selectors.DefaultSelector() as sel:
        listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        for _ in range(150):
            check_interfaces(interfaces.read_text())
            try:
                listener.bind(address)
                break
            except OSError:
                time.sleep(0.1)
        else:
            raise SystemExit("no private TAP address")
        check_interfaces(interfaces.read_text(), ready=True)
        listener.listen(4)
        listener.setblocking(False)
        sel.register(listener, selectors.EVENT_READ)
        print("ready", address, flush=True)
        active = []
        while True:
            active = [p for p in active if p.poll() is None]
            if not sel.select(1 if active else None):
                continue
            try:
                client, _ = listener.accept()
            except BlockingIOError:
                continue
            with client:
                check_interfaces(interfaces.read_text(), ready=True)
                if len(active) >= 4:
                    continue
                client.setblocking(True)
                client.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                active.append(subprocess.Popen([str(worker)], stdin=client, stdout=client))


if __name__ == "__main__":
    if sys.argv[1:] not in ([], ["--avc"]):
        raise SystemExit("usage: server.py [--avc]")
    main(avc=len(sys.argv) == 2)
