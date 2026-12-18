#!/usr/bin/env python3

# GIT Rev.: $Format:%cd %cn %h %D$

# sudo apt install python3-setproctitle

import argparse
import os
import re
import socket
import socketserver
import sys
import threading

import serial
from setproctitle import setproctitle


BASE_PORT = 5000
BAUDRATE = 115200
GIT_VERSION = '$Format:%cd %cn %h %D$'.replace('%', '%%')
version='GIT Rev.: ' + GIT_VERSION

IAC = 255
DONT, DO, WONT, WILL, SB, SE = 254, 253, 252, 251, 250, 240
BINARY, ECHO, SGA, NAWS, LINEMODE = 0, 1, 3, 31, 34
LM_MODE = 1


class Bridge:
    def __init__(self, port):
        self.port = port
        self.clients = set()
        self.clients_lock = threading.Lock()
        self.write_lock = threading.Lock()
        self.stop_event = threading.Event()

    def add_client(self, client):
        with self.clients_lock:
            self.clients.add(client)

    def remove_client(self, client):
        with self.clients_lock:
            self.clients.discard(client)

    def broadcast(self, data, exclude=None):
        with self.clients_lock:
            clients = tuple(c for c in self.clients if c is not exclude)

        for client in clients:
            try:
                client.send_data(data)
            except OSError:
                try:
                    client.request.shutdown(socket.SHUT_RDWR)
                except OSError:
                    pass
                client.request.close()

    def serial_reader(self):
        while not self.stop_event.is_set():
            try:
                data = self.port.read(4096)
                if data:
                    self.broadcast(data)
            except (serial.SerialException, OSError) as exc:
                print(f"Serial read error: {exc}", file=sys.stderr)
                self.stop_event.set()

    def client_data(self, client, data):
        try:
            with self.write_lock:
                count = self.port.write(data)
            if count:
                self.broadcast(data[:count], exclude=client)
        except (serial.SerialException, OSError) as exc:
            print(f"Serial write error: {exc}", file=sys.stderr)
            self.stop_event.set()


class Client:
    def __init__(self, request):
        self.request = request
        self.send_lock = threading.Lock()
        self.telnet = False
        self.negotiated = False
        self.state = 0
        self.command = None

    def send_raw(self, data):
        with self.send_lock:
            self.request.sendall(data)

    def send_data(self, data):
        if self.telnet:
            data = data.replace(b'\xff', b'\xff\xff')
        self.send_raw(data)

    def negotiate(self, command, option):
        if command == WILL:
            reply = DO if option in (BINARY, SGA, NAWS, LINEMODE) else DONT
        elif command == DO:
            reply = WILL if option in (BINARY, ECHO, SGA) else WONT
        elif command == DONT:
            if option in (BINARY, ECHO, SGA):
                reply = WONT
            else:
                return
        else:
            return

        self.send_raw(bytes((IAC, reply, option)))
        if command == WILL and option == LINEMODE:
            self.send_raw(bytes((IAC, SB, LINEMODE, LM_MODE, 0, IAC, SE)))

    def receive(self, data):
        result = bytearray()

        for byte in data:
            if self.state == 0:  # Data
                if byte == IAC:
                    self.telnet = True
                    if not self.negotiated:
                        self.negotiated = True
                        self.send_raw(bytes((
                            IAC, WILL, ECHO,
                            IAC, WILL, SGA,
                            IAC, WILL, BINARY,
                            IAC, DO, BINARY,
                            IAC, DO, NAWS,
                            IAC, DO, LINEMODE
                        )))
                    self.state = 1
                else:
                    result.append(byte)

            elif self.state == 1:  # IAC
                if byte == IAC:
                    result.append(IAC)
                    self.state = 0
                elif byte in (WILL, WONT, DO, DONT):
                    self.command = byte
                    self.state = 2
                elif byte == SB:
                    self.state = 3
                else:
                    self.state = 0

            elif self.state == 2:  # Negotiation option
                self.negotiate(self.command, byte)
                self.state = 0

            elif self.state == 3:  # Subnegotiation
                if byte == IAC:
                    self.state = 4

            elif self.state == 4:  # Subnegotiation IAC
                if byte == SE:
                    self.state = 0
                elif byte != IAC:
                    self.state = 3

        return bytes(result)


class TCPHandler(socketserver.BaseRequestHandler):
    def handle(self):
        bridge = self.server.bridge
        client = Client(self.request)
        self.request.settimeout(1.0)
        bridge.add_client(client)
        print(f"Client connected: {self.client_address[0]}:{self.client_address[1]}")

        try:
            while not bridge.stop_event.is_set():
                try:
                    data = self.request.recv(4096)
                except socket.timeout:
                    continue
                if not data:
                    break
                data = client.receive(data)
                if data:
                    bridge.client_data(client, data)
        except OSError:
            pass
        finally:
            bridge.remove_client(client)
            try:
                self.request.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            self.request.close()
            print(f"Client disconnected: {self.client_address[0]}:{self.client_address[1]}")


class TCPServer(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True
    block_on_close = False

    def __init__(self, address, bridge):
        self.bridge = bridge
        super().__init__(address, TCPHandler)


def default_port(serial_path):
    resolved = os.path.realpath(serial_path)
    match = re.fullmatch(r"ttyUSB([0-9]+)", os.path.basename(resolved))
    if not match:
        raise ValueError(
            f"Cannot derive TCP port: {serial_path!r} resolves to "
            f"{resolved!r}, not /dev/ttyUSB<N>; specify -p"
        )
    return BASE_PORT + int(match.group(1))


def main():
    parser = argparse.ArgumentParser(description="Share a serial port over TCP.")
    parser.add_argument("-s", metavar="SERIAL", required=True,
                        help="serial device path (e.g. /dev/ttyUSB0 or /dev/serial/enlin)")
    parser.add_argument("-p", metavar="PORT", type=int,
                        help="TCP listen port (default: 2000 + ttyUSB number)")
    parser.add_argument('-v', '--version', action='version',  version='%(prog)s GIT Rev.: ' + GIT_VERSION)
    args = parser.parse_args()
    setproctitle(f"sb@{os.path.basename(args.s)}")

    try:
        listen_port = args.p if args.p is not None else default_port(args.s)
        if not 1 <= listen_port <= 65535:
            raise ValueError(f"Invalid TCP port: {listen_port}")

        port = serial.Serial(args.s, BAUDRATE, timeout=0.1, write_timeout=1.0,
                             exclusive=True,
                             bytesize=serial.EIGHTBITS, parity=serial.PARITY_NONE,
                             stopbits=serial.STOPBITS_ONE, xonxoff=False,
                             rtscts=False, dsrdtr=False)
    except (ValueError, serial.SerialException, OSError) as exc:
        parser.error(str(exc))

    #print(version)
    bridge = Bridge(port)
    server = None
    reader = threading.Thread(target=bridge.serial_reader, daemon=True)
    try:
        # Bind to loopback: expose the serial console only to local clients.
        #server = TCPServer(("127.0.0.1", listen_port), bridge)
        server = TCPServer(("0.0.0.0", listen_port), bridge)
        reader.start()
        print(f"{args.s}: {BAUDRATE} 8N1 -> TCP 127.0.0.1:{listen_port}")
        server.serve_forever(poll_interval=0.5)
    except KeyboardInterrupt:
        pass
    except OSError as exc:
        print(f"Server error: {exc}", file=sys.stderr)
        return 1
    finally:
        bridge.stop_event.set()
        if server is not None:
            server.shutdown()
            server.server_close()
        port.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
