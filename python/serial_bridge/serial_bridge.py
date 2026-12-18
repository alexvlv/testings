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
BINARY, ECHO, SGA, LINEMODE = 0, 1, 3, 34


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
        # DSR query the console shell emits after each prompt. A terminal
        # answering it with a cursor position report followed by CRLF makes
        # the shell run an empty command and print a new prompt, which
        # triggers another query: an endless loop. The bridge swallows the
        # query so the terminal never sees it.
        dsr_query = b'\x1b[6n'
        pending = b''  # tail of the previous read that may start a query
        while not self.stop_event.is_set():
            try:
                data = self.port.read(4096)
                if not data:
                    continue
                buf = (pending + data).replace(dsr_query, b'')
                # Hold back a trailing partial query (the sequence could be
                # split across reads); it is completed by the next read.
                pending = b''
                for n in (3, 2, 1):
                    if len(buf) >= n and dsr_query.startswith(buf[-n:]):
                        pending = buf[-n:]
                        buf = buf[:-n]
                        break
                if buf:
                    self.broadcast(buf)
            except (serial.SerialException, OSError) as exc:
                print(f"Serial read error: {exc}", file=sys.stderr)
                self.stop_event.set()

    def client_data(self, client, data):
        # Telnet clients send Enter as CR LF (NVT ASCII, RFC 854). The
        # console's line discipline maps CR to NL (ICRNL), so the pair would
        # reach the shell as two line terminators: the command runs, then an
        # extra empty command prints a second prompt. Clients that send CR
        # only (e.g. GNU telnet) are unaffected. Chunks are converted
        # independently - a CR/LF pair split across two segments would slip
        # through, but terminals send each line in a single segment.
        data = data.replace(b'\r\n', b'\r')
        try:
            with self.write_lock:
                count = self.port.write(data)
            if count:
                self.broadcast(data[:count], exclude=client)
        except (serial.SerialException, OSError) as exc:
            print(f"Serial write error: {exc}", file=sys.stderr)
            self.stop_event.set()


class Client:
    # Telnet options accepted from the client. ECHO is accepted as WILL
    # (the remote console does the echoing): answering WONT would re-enable
    # the client's local echo and double every displayed character.
    # LINEMODE is accepted so the client stops buffering whole lines locally
    # and sends characters one at a time to the console.
    WILL_ACCEPT = (BINARY, SGA, LINEMODE)
    DO_ACCEPT = (BINARY, SGA, ECHO, LINEMODE)

    def __init__(self, request):
        self.request = request
        self.send_lock = threading.Lock()
        self.state = 0
        self.command = None
        self.opt_state = {}  # option -> last reply sent ('do'/'dont'/'will'/'wont')
        # Subnegotiation being received (option byte + un-escaped data).
        self.subneg_opt = None
        self.subneg_data = bytearray()
        # Our LINEMODE mode. 0 = EDIT bit clear => char-at-a-time; the
        # console does the line editing and echoing.
        self.lm_mode = 0

    def send_raw(self, data):
        with self.send_lock:
            self.request.sendall(data)

    def send_cmd(self, command, option):
        self.opt_state[option] = {DO: 'do', DONT: 'dont',
                                  WILL: 'will', WONT: 'wont'}[command]
        self.send_raw(bytes((IAC, command, option)))

    def send_subneg(self, option, data):
        # IAC SB <option> <data> IAC SE; escape IAC bytes inside data
        payload = (bytes((IAC, SB, option)) + data.replace(b'\xff', b'\xff\xff')
                   + bytes((IAC, SE)))
        self.send_raw(payload)

    def send_data(self, data):
        # Telnet connection: escape IAC bytes in the data stream
        self.send_raw(data.replace(b'\xff', b'\xff\xff'))

    def greet(self):
        # Announce the bridge's options on connect. Passive telnet clients
        # (e.g. GNU inetutils) never initiate negotiation themselves, so the
        # server must do it:
        # - WILL ECHO: the remote console echoes the data back, so the client
        #   must disable its local echo, otherwise every character is
        #   displayed twice.
        # - DO BINARY: 8-bit transparent data transfer.
        # - DO LINEMODE: the client must stop doing local line editing and
        #   send characters one at a time, so the console sees and echoes
        #   each keystroke immediately.
        # Clients that refuse LINEMODE with WONT (e.g. SecureCRT) keep
        # buffering whole lines; negotiate() then retracts WILL ECHO so the
        # client does local echo instead and typing is still visible.
        for command, option in ((WILL, ECHO), (DO, BINARY), (DO, LINEMODE)):
            self.send_cmd(command, option)

    def negotiate(self, command, option):
        if command == WILL:
            accept = option in self.WILL_ACCEPT
            reply, done = (DO, 'do') if accept else (DONT, 'dont')
            if accept and option == LINEMODE:
                # Client agreed to linemode. Send MODE 0 (EDIT bit off) so
                # the client stops doing local line editing and sends
                # characters one at a time; the console does the editing and
                # echoing. MODE subcommand is 1, mask 0 is the RFC 1184
                # section 3 default for a newly negotiated LINEMODE.
                self.send_subneg(LINEMODE, bytes((1, 0)))
        elif command == DO:
            accept = option in self.DO_ACCEPT
            reply, done = (WILL, 'will') if accept else (WONT, 'wont')
        elif command == DONT:
            # "stop doing X": comply only if the bridge was doing X
            if self.opt_state.get(option) != 'will':
                return
            reply, done = WONT, 'wont'
        elif command == WONT:
            # "I won't do X": comply only if the bridge had asked for X
            if self.opt_state.get(option) != 'do':
                return
            if option == LINEMODE and self.opt_state.get(ECHO) == 'will':
                # The client refuses LINEMODE, so it will keep doing local
                # line editing and send only complete lines. The bridge
                # cannot turn this into char-at-a-time, but it can at least
                # give the user immediate feedback: retract the earlier
                # WILL ECHO. Per RFC 1184, when the server has negotiated
                # WONT ECHO the client is responsible for echoing, so the
                # client re-enables its local echo and the user sees
                # keystrokes while typing.
                self.send_cmd(WONT, ECHO)
            reply, done = DONT, 'dont'
        else:
            return

        if self.opt_state.get(option) == done:
            return  # already in that state, do not repeat
        self.send_cmd(reply, option)

    # LINEMODE MODE subcommand code and MODE_ACK bit (RFC 1184 sec. 1).
    LM_MODE_SUBCMD = 1
    LM_MODE_ACK = 4

    def handle_subneg(self, option, data):
        # Dispatch a completed subnegotiation. data holds the bytes between
        # IAC SB <option> and IAC SE, with escaped 0xFF already un-escaped.
        if (option == LINEMODE and len(data) >= 2
                and data[0] == self.LM_MODE_SUBCMD):
            self.handle_linemode_mode(data[1])

    def handle_linemode_mode(self, mask):
        # RFC 1184 sec. 2.2: the server initiates mode changes and the
        # client confirms them. We want MODE 0 (EDIT bit clear =>
        # char-at-a-time; the console does the editing and echoing). A MODE
        # carrying MODE_ACK is a confirmation and gets no reply. A MODE
        # without MODE_ACK that differs from our mode is a request: answer
        # it by asserting our mode with MODE_ACK, so the client cannot sit
        # in EDIT-set line-editing mode (which buffers whole lines and is
        # what SecureCRT does when our MODE 0 is not answered).
        if mask & self.LM_MODE_ACK:
            return
        if mask != self.lm_mode:
            self.send_subneg(LINEMODE, bytes((self.LM_MODE_SUBCMD,
                                              self.lm_mode | self.LM_MODE_ACK)))

    def receive(self, data):
        result = bytearray()

        for byte in data:
            if self.state == 0:  # Data
                if byte == IAC:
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
                    self.subneg_opt = None
                    self.subneg_data = bytearray()
                    self.state = 3
                else:
                    self.state = 0

            elif self.state == 2:  # Negotiation option
                self.negotiate(self.command, byte)
                self.state = 0

            elif self.state == 3:  # Subnegotiation: option byte
                self.subneg_opt = byte
                self.state = 5

            elif self.state == 5:  # Subnegotiation: data
                if byte == IAC:
                    self.state = 4
                else:
                    self.subneg_data.append(byte)

            elif self.state == 4:  # Subnegotiation IAC
                if byte == SE:
                    self.handle_subneg(self.subneg_opt, bytes(self.subneg_data))
                    self.state = 0
                else:
                    # IAC here is an escaped 0xFF data byte inside the
                    # subnegotiation (IAC IAC); a non-SE byte is treated
                    # the same way so a malformed subneg cannot desync us.
                    self.subneg_data.append(IAC)
                    self.state = 5

        return bytes(result)


class TCPHandler(socketserver.BaseRequestHandler):
    def handle(self):
        bridge = self.server.bridge
        client = Client(self.request)
        self.request.settimeout(1.0)
        bridge.add_client(client)
        print(f"Client connected: {self.client_address[0]}:{self.client_address[1]}")

        try:
            client.greet()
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

# https://www.ietf.org/rfc/rfc1184.txt

