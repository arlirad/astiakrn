#!/usr/bin/env sh
set -eu

qemu=${1:?usage: run-qemu-load.sh <qemu> <iso> <serial-log>}
iso=${2:?}
log=${3:?}
python=${PYTHON:-python3}

"$python" - "$qemu" "$iso" "$log" <<'PY'
import json
import os
import socket
import subprocess
import sys
import tempfile
import time

qemu, iso, log = sys.argv[1:4]
qmp_dir = "/tmp/opencode"
if not os.path.isdir(qmp_dir):
    qmp_dir = tempfile.gettempdir()
# The QMP socket lives in a short path: a unix socket address is limited to
# 108 bytes and build trees can nest deeper than that.
qmp_path = os.path.join(qmp_dir, "astia-ps2-qmp-%d.sock" % os.getpid())
timeout = float(os.environ.get("ASTIA_PS2_TIMEOUT", "60"))

for path in (log, qmp_path):
    try:
        os.unlink(path)
    except FileNotFoundError:
        pass

command = [
    qemu,
    "-machine", "q35",
    "-m", "256M",
    "-cdrom", iso,
    "-vga", "std",
    "-display", "none",
    "-serial", "file:" + log,
    "-qmp", "unix:%s,server=on,wait=off" % qmp_path,
    "-no-reboot",
    "-no-shutdown",
]
process = subprocess.Popen(command, stdout=subprocess.DEVNULL,
                           stderr=subprocess.STDOUT)
deadline = time.monotonic() + timeout


def serial_data():
    try:
        with open(log, "rb") as stream:
            return stream.read()
    except FileNotFoundError:
        return b""


def wait_serial(needle, description):
    while time.monotonic() < deadline:
        data = serial_data()
        if needle in data:
            return data
        if process.poll() is not None:
            raise RuntimeError("QEMU exited while waiting for %s" % description)
        time.sleep(0.05)
    raise RuntimeError("timed out waiting for %s" % description)


def connect_qmp():
    while time.monotonic() < deadline:
        try:
            connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            connection.connect(qmp_path)
            connection.settimeout(5)
            connection.recv(4096)
            connection.sendall((json.dumps({"execute": "qmp_capabilities"}) + "\r\n").encode())
            connection.recv(4096)
            return connection
        except OSError:
            time.sleep(0.05)
    raise RuntimeError("QMP did not become available")


def qmp(connection, payload):
    connection.sendall((json.dumps(payload) + "\r\n").encode())
    response = b""
    while b"\r\n" not in response:
        part = connection.recv(4096)
        if not part:
            break
        response += part
    return response


try:
    wait_serial(b"ps2: resident module loaded", "the module load marker")
    wait_serial(b"ps2: ready irq=1", "the PS/2 ready/IRQ marker")
    wait_serial(b"ps2: mouse ready packets=4", "the IntelliMouse packet mode")
    wait_serial(b"PS2_READY", "the ttv0 probe readiness marker")
    wait_serial(b"framebuffer: ready", "the GRUB framebuffer marker")

    qmp_connection = connect_qmp()
    for key in ("a", "b", "c", "ret"):
        response = qmp(qmp_connection, {
            "execute": "send-key",
            "arguments": {"keys": [{"type": "qcode", "data": key}]},
        })
        if b'"error"' in response:
            raise RuntimeError("QMP send-key failed: %r" % response)

    wait_serial(b"PS2_KEYS:abc", "the QMP-injected ttv0 marker")
    wait_serial(b"PS2_INPUT_READY", "the input event probe marker")
    for marker in (b"INPUT:1:1", b"INPUT:2:1", b"INPUT:3:1"):
        wait_serial(marker, "the input event %s" % marker.decode())

    # The PS/2 mouse shares the 8042 with the keyboard. HMP mouse commands
    # inject through QEMU's input layer, so the whole AUX path (IRQ12,
    # packet assembly, input core, /dev/input0) is exercised.
    def monitor(command):
        response = qmp(qmp_connection, {
            "execute": "human-monitor-command",
            "arguments": {"command-line": command},
        })
        if b'"error"' in response:
            raise RuntimeError("QMP %s failed: %r" % (command, response))

    # The probe waits for six groups: motion, press, motion while held,
    # motion while held, release, motion after release. A client that exits
    # on the first button would hide lost post-button delivery.
    for command, marker in (
            ("mouse_move 20 10", b"POINTER:20:10:0:0"),
            ("mouse_button 1", b"POINTER:0:0:0:1"),
            ("mouse_move 5 5", b"POINTER:5:5:0:1"),
            ("mouse_move -3 2", b"POINTER:-3:2:0:1"),
            ("mouse_button 0", b"POINTER:0:0:0:0"),
            ("mouse_move 7 -4", b"POINTER:7:-4:0:0")):
        monitor(command)
        wait_serial(marker, "the injected pointer record %s" % marker.decode())
    wait_serial(b"PS2_POINTER_DONE", "the pointer probe completion marker")
    try:
        qmp(qmp_connection, {"execute": "quit"})
    except OSError:
        pass
    qmp_connection.close()
    try:
        process.wait(timeout=5)
    except subprocess.TimeoutExpired:
        process.terminate()
        process.wait(timeout=5)
    sys.stdout.buffer.write(serial_data())
    raise SystemExit(0)
except Exception as error:
    sys.stdout.buffer.write(serial_data())
    print("run-qemu-load: %s" % error, file=sys.stderr)
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
    raise SystemExit(1)
PY
