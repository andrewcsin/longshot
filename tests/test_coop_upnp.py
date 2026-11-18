"""UPnP IGD port mapping (host/coop_upnp.c, and its place beside PCP/NAT-PMP in host/coop_portmap.c) against an authored fake
router on loopback. No router access and no game: a fake IGD (SSDP on UDP, the device XML and the control URL over TCP, GetExternalIPAddress,
AddPortMapping with leases, DeletePortMapping, the faults a router sends: 725 only permanent leases, 718 port taken, 714 nothing there, 606,
402) that keeps the mapping table and every request it was sent, and the mapper under test on a clock the test sets.

  * the pure parts, fed bytes: the URL rule (numeric IPv4, http, no userinfo), SSDP answers, HTTP replies (length, chunked, truncated), the
    XML scanner (a document type is refused, a service of another host is ignored, WANIPConnection:2 before :1 before WANPPPConnection),
    the faults;
  * the mapper: the happy path with its exact requests, renewal at half the lease, removal; the permanent lease after 725; another port
    after 718; a router behind CGNAT is asked nothing; locations on another host, a redirect, an oversized or hostile description; a router
    that never answers (no step ever waits); a release while an answer is outstanding; answers that only count from the gateway;
  * the mapper as host/coop_portmap.c has it (tests/coop_portmap_test.c): the fallback only when the gateway speaks neither PCP nor
    NAT-PMP, never after a refusal or a success, the words of the Co-op tab and of the direct paths, a hosted game's relay thread mapping and
    removing, the test override that can never reach a real router.

    python -I -B tests/test_coop_upnp.py [--cc gcc] [--source-root DIR]        (--source-root: the tree whose coop_portmap.c is used)
    python -I -B tests/test_coop_upnp.py --serve [--bind IP] [--ssdp-port N] [--http-port N] ...      (the fake IGD alone, for the netns proof)
"""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import queue
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
PUBLIC = "8.8.4.4"
WORKING, MAPPED, FAILED, DONE = range(4)
OK, NO_GATEWAY, NO_SERVICE, TIMEOUT, REFUSED, NOT_PUBLIC, NO_ADDRESS, ERROR = range(8)
IP1 = "urn:schemas-upnp-org:service:WANIPConnection:1"
IP2 = "urn:schemas-upnp-org:service:WANIPConnection:2"
PPP1 = "urn:schemas-upnp-org:service:WANPPPConnection:1"
TARGETS = ["urn:schemas-upnp-org:device:InternetGatewayDevice:1", IP1, PPP1]


class FakeIgd:
    """A router, not a second client: it answers what it is sent as the specification says and keeps everything it saw."""

    def __init__(self, host="127.0.0.1", ssdp_port=0, http_port=0, group=None, **opts):
        self.host = host
        self.external = PUBLIC
        self.services = [(IP1, "/ctl/IPConn")]      # (service type, controlURL text) of the WAN connection device
        self.desc_path = "/rootDesc.xml"
        self.urlbase = None
        self.location = None                        # LOCATION text (default: this router's description)
        self.answer_unicast = True
        self.answer_multicast = True
        self.answer_from = None                     # an address the SSDP answer is sent from instead (a host that is not the gateway)
        self.permanent_only = False                 # 725 for a lease
        self.conflicts = set()                      # external ports that answer 718; "all" for every port
        self.same_ports = False                     # 724
        self.secure = True                          # 606 for an internal client that is not the requester
        self.refuse = None                          # an UPnP error code (int) every AddPortMapping answers, or "500" for a bare HTTP 500
        self.desc_mode = "normal"                   # normal | redirect | big | doctype | garbage
        self.framing = "length"                     # length | chunked | close
        self.redirect_to = "http://127.0.0.1:9/"
        self.stall = set()                          # actions, "desc" or "ssdp": never answered
        self.delay = 0.0
        self.pcp_port = 0                           # a port where PCP and NAT-PMP are answered "unsupported" (a router that speaks neither and says so)
        self.__dict__.update(opts)
        self.table, self.requests, self.searches, self.connections = {}, [], [], 0
        self.lock = threading.Lock()
        self.stop = threading.Event()
        self.uni = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.uni.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.uni.bind((host, ssdp_port))
        self.uni.settimeout(.05)
        self.ssdp_port = self.uni.getsockname()[1]
        self.multi = None
        if group:   # the multicast group, joined on the interface with this address (the netns proof)
            self.multi = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            self.multi.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            self.multi.bind(("239.255.255.250", ssdp_port))
            self.multi.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, socket.inet_aton("239.255.255.250") + socket.inet_aton(group))
            self.multi.settimeout(.05)
        self.spoof = None
        if self.answer_from:
            self.spoof = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            self.spoof.bind((self.answer_from, 0))
        self.pcp = None
        if self.pcp_port:
            self.pcp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            self.pcp.bind((host, self.pcp_port))
            self.pcp.settimeout(.05)
        self.http = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.http.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.http.bind((host, http_port))
        self.http.listen(16)
        self.http.settimeout(.05)
        self.http_port = self.http.getsockname()[1]
        self.threads = [threading.Thread(target=self.ssdp_loop, args=(self.uni, True), daemon=True),
                        threading.Thread(target=self.accept_loop, daemon=True)]
        if self.multi:
            self.threads.append(threading.Thread(target=self.ssdp_loop, args=(self.multi, False), daemon=True))
        if self.pcp:
            self.threads.append(threading.Thread(target=self.pcp_loop, daemon=True))
        for t in self.threads:
            t.start()

    # ---- what the mapper is given

    @property
    def ssdp_endpoint(self):
        return "%s:%d" % (self.host, self.ssdp_port)

    @property
    def actions(self):
        return [r["action"] for r in self.requests if r.get("action")]

    @property
    def adds(self):
        return [r["args"] for r in self.requests if r.get("action") == "AddPortMapping"]

    @property
    def deletes(self):
        return [r["args"] for r in self.requests if r.get("action") == "DeletePortMapping"]

    def location_text(self):
        return self.location if self.location is not None else "http://%s:%d%s" % (self.host, self.http_port, self.desc_path)

    def description(self):
        services = "".join("<service><serviceType>%s</serviceType><serviceId>urn:upnp-org:serviceId:WANIPConn1</serviceId>"
                           "<controlURL>%s</controlURL><eventSubURL>/evt/IPConn</eventSubURL><SCPDURL>/WANIPCn.xml</SCPDURL></service>" % s
                           for s in self.services)
        base = "<URLBase>%s</URLBase>" % self.urlbase if self.urlbase else ""
        text = ('<?xml version="1.0"?>\r\n<root xmlns="urn:schemas-upnp-org:device-1-0"><specVersion><major>1</major><minor>0</minor></specVersion>'
                '%s<device><deviceType>urn:schemas-upnp-org:device:InternetGatewayDevice:1</deviceType><friendlyName>Fake IGD</friendlyName>'
                '<serviceList><service><serviceType>urn:schemas-upnp-org:service:Layer3Forwarding:1</serviceType><controlURL>/ctl/L3F</controlURL>'
                '</service></serviceList><deviceList><device><deviceType>urn:schemas-upnp-org:device:WANDevice:1</deviceType>'
                '<serviceList><service><serviceType>urn:schemas-upnp-org:service:WANCommonInterfaceConfig:1</serviceType>'
                '<controlURL>/ctl/CmnIfCfg</controlURL></service></serviceList><deviceList><device>'
                '<deviceType>urn:schemas-upnp-org:device:WANConnectionDevice:1</deviceType><serviceList>%s</serviceList>'
                '</device></deviceList></device></deviceList></device></root>' % (base, services))
        if self.desc_mode == "doctype":
            text = '<?xml version="1.0"?><!DOCTYPE root [<!ENTITY a "aaaaaaaaaa"><!ENTITY b "&a;&a;&a;&a;">]>' + text.split("?>", 1)[1]
        if self.desc_mode == "garbage":
            text = "<root><service><serviceType>%s</serviceType><controlURL>/c" % IP1
        return text.encode()

    # ---- SSDP

    def ssdp_loop(self, sock, unicast):
        while not self.stop.is_set():
            try:
                data, source = sock.recvfrom(2048)
            except socket.timeout:
                continue
            except OSError:
                return
            text = data.decode("latin-1")
            m = re.search(r"^ST:\s*(.+?)\s*$", text, re.M)
            if not text.startswith("M-SEARCH * HTTP/1.1\r\n") or not m:
                continue
            with self.lock:
                self.searches.append((unicast, text))
            if "ssdp" in self.stall or not (self.answer_unicast if unicast else self.answer_multicast):
                continue
            answer = ("HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age=120\r\nEXT:\r\nLOCATION: %s\r\nSERVER: fake/1.0 UPnP/1.0 IGD/1.0\r\n"
                      "ST: %s\r\nUSN: uuid:fake::%s\r\n\r\n" % (self.location_text(), m.group(1), m.group(1)))
            try:
                (self.spoof or sock).sendto(answer.encode(), source)
            except OSError:
                pass

    def pcp_loop(self):
        while not self.stop.is_set():
            try:
                data, source = self.pcp.recvfrom(2048)
            except socket.timeout:
                continue
            except OSError:
                return
            if len(data) == 60 and data[:2] == b"\x02\x01":
                answer = struct.pack("!BBHI", 0, 129, 1, 123)
            elif data == b"\0\0":
                answer = struct.pack("!BBHI4s", 0, 128, 1, 123, socket.inet_aton(self.external if re.fullmatch(r"[\d.]+", self.external) else PUBLIC))
            else:
                continue
            try:
                self.pcp.sendto(answer, source)
            except OSError:
                pass

    # ---- HTTP

    def accept_loop(self):
        while not self.stop.is_set():
            try:
                conn, peer = self.http.accept()
            except socket.timeout:
                continue
            except OSError:
                return
            with self.lock:
                self.connections += 1
            threading.Thread(target=self.serve, args=(conn, peer), daemon=True).start()

    def serve(self, conn, peer):
        try:
            conn.settimeout(8)
            data = b""
            while b"\r\n\r\n" not in data:
                chunk = conn.recv(4096)
                if not chunk:
                    return
                data += chunk
            head, _, rest = data.partition(b"\r\n\r\n")
            lines = head.decode("latin-1").split("\r\n")
            method, path, _ = lines[0].split(" ", 2)
            headers = {}
            for line in lines[1:]:
                k, _, v = line.partition(":")
                headers[k.strip().lower()] = v.strip()
            n = int(headers.get("content-length", "0"))
            while len(rest) < n:
                chunk = conn.recv(4096)
                if not chunk:
                    return
                rest += chunk
            body = rest[:n].decode("utf-8", "replace")
            request = dict(method=method, path=path, headers=headers, body=body, peer=peer[0], action=None, args=None)
            with self.lock:
                self.requests.append(request)
            self.respond(conn, request)
        except (OSError, ValueError):
            pass
        finally:
            try:
                conn.close()
            except OSError:
                pass

    def send(self, conn, status, body=b"", ctype="text/xml", extra=""):
        reason = {200: "OK", 302: "Found", 404: "Not Found", 500: "Internal Server Error"}.get(status, "X")
        head = "HTTP/1.1 %d %s\r\nSERVER: fake/1.0\r\nContent-Type: %s\r\n%sConnection: close\r\n" % (status, reason, ctype, extra)
        if self.framing == "chunked":
            half = len(body) // 2
            parts = [body[:half], body[half:]]
            payload = b"".join(b"%x\r\n%s\r\n" % (len(p), p) for p in parts if p) + b"0\r\n\r\n"
            conn.sendall((head + "Transfer-Encoding: chunked\r\n\r\n").encode() + payload)
        elif self.framing == "close":
            conn.sendall((head + "\r\n").encode() + body)
        else:
            conn.sendall((head + "Content-Length: %d\r\n\r\n" % len(body)).encode() + body)

    def fault(self, conn, code, text=""):
        body = ('<?xml version="1.0"?><s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/" '
                's:encodingStyle="http://schemas.xmlsoap.org/soap/encoding/"><s:Body><s:Fault><faultcode>s:Client</faultcode>'
                '<faultstring>UPnPError</faultstring><detail><UPnPError xmlns="urn:schemas-upnp-org:control-1-0"><errorCode>%d</errorCode>'
                '<errorDescription>%s</errorDescription></UPnPError></detail></s:Fault></s:Body></s:Envelope>' % (code, text))
        self.send(conn, 500, body.encode())

    def respond(self, conn, request):
        if self.delay:
            time.sleep(self.delay)
        if request["method"] == "GET":
            if "desc" in self.stall:
                self.stop.wait(20)
                return
            if request["path"] != self.desc_path:
                return self.send(conn, 404, b"no", "text/plain")
            if self.desc_mode == "redirect":
                return self.send(conn, 302, b"", "text/plain", "Location: %s\r\n" % self.redirect_to)
            if self.desc_mode == "big":
                return self.send(conn, 200, b"<a>" + b"x" * 70000 + b"</a>")
            return self.send(conn, 200, self.description())
        controls = {c for _, c in self.services}
        controls = {c if c.startswith("/") else str(Path(self.desc_path).parent / c).replace("\\", "/") for c in controls}
        wanted = {t for t, c in self.services}
        action = request["headers"].get("soapaction", "").strip('"')
        service, _, name = action.partition("#")
        request["action"] = name
        request["args"] = dict(re.findall(r"<(New\w+)>([^<]*)</\1>", request["body"]))
        if request["path"] not in controls or service not in wanted:
            return self.fault(conn, 401, "Invalid Action")
        if name in self.stall:
            self.stop.wait(20)
            return
        ns = 'xmlns:u="%s"' % service
        env = ('<?xml version="1.0"?>\r\n<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/" '
               's:encodingStyle="http://schemas.xmlsoap.org/soap/encoding/"><s:Body>%s</s:Body></s:Envelope>\r\n')
        args = request["args"]
        if name == "GetExternalIPAddress":
            return self.send(conn, 200, (env % ("<u:GetExternalIPAddressResponse %s><NewExternalIPAddress>%s</NewExternalIPAddress>"
                                                "</u:GetExternalIPAddressResponse>" % (ns, self.external))).encode())
        if name == "AddPortMapping":
            ext, proto, lease = int(args["NewExternalPort"]), args["NewProtocol"], int(args["NewLeaseDuration"])
            if self.refuse == "500":
                return self.send(conn, 500, b"", "text/plain")
            if self.refuse:
                return self.fault(conn, self.refuse)
            if self.secure and args["NewInternalClient"] != request["peer"]:
                return self.fault(conn, 606, "Action not authorized")
            if proto not in ("TCP", "UDP") or args["NewEnabled"] not in ("0", "1"):
                return self.fault(conn, 402, "Invalid Args")
            if self.permanent_only and lease != 0:
                return self.fault(conn, 725, "OnlyPermanentLeasesSupported")
            if self.same_ports and ext != int(args["NewInternalPort"]):
                return self.fault(conn, 724, "SamePortValuesRequired")
            taken = self.table.get((ext, proto))
            if self.conflicts == "all" or ext in self.conflicts or (taken and taken["client"] != args["NewInternalClient"]):
                return self.fault(conn, 718, "ConflictInMappingEntry")
            with self.lock:
                self.table[(ext, proto)] = dict(client=args["NewInternalClient"], internal=int(args["NewInternalPort"]), lease=lease,
                                                description=args["NewPortMappingDescription"], remote=args["NewRemoteHost"])
            return self.send(conn, 200, (env % ("<u:AddPortMappingResponse %s/>" % ns)).encode())
        if name == "DeletePortMapping":
            key = (int(args["NewExternalPort"]), args["NewProtocol"])
            if key not in self.table:
                return self.fault(conn, 714, "NoSuchEntryInArray")
            with self.lock:
                del self.table[key]
            return self.send(conn, 200, (env % ("<u:DeletePortMappingResponse %s/>" % ns)).encode())
        return self.fault(conn, 401, "Invalid Action")

    def close(self):
        self.stop.set()
        for t in self.threads:
            t.join(2)
        for s in (self.uni, self.multi, self.spoof, self.pcp, self.http):
            if s:
                s.close()


class Sink:
    """A listener that must never be reached: it counts the connections it is given."""

    def __init__(self, host="127.0.0.2"):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.bind((host, 0))
        self.sock.listen(8)
        self.sock.settimeout(.05)
        self.port = self.sock.getsockname()[1]
        self.host = host
        self.connections = 0
        self.stop = threading.Event()
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def run(self):
        while not self.stop.is_set():
            try:
                conn, _ = self.sock.accept()
                self.connections += 1
                conn.close()
            except socket.timeout:
                continue
            except OSError:
                return

    def close(self):
        self.stop.set()
        self.thread.join(2)
        self.sock.close()


STATE = re.compile(r"STATE (\d+) GEN (\d+) EXT ([\d.]+):(\d+) LEASE (\d+) FAIL (\d+) (-?\d+) ([\d.]+) DONE (\d+) REMOVED (\d+) ELAPSED_US (\d+)")


class State:
    def __init__(self, m):
        (self.state, self.gen, self.ip, self.port, self.lease, self.fail, self.code, self.fail_ip, self.done, self.removed,
         self.elapsed_us) = [int(x) if x.isdigit() or x.lstrip("-").isdigit() else x for x in m.groups()]
        self.port, self.lease = int(self.port), int(self.lease)

    def __repr__(self):
        return "State(%s)" % ", ".join("%s=%r" % kv for kv in sorted(vars(self).items()))


class Mapper:
    """The C fixture: pure parts on stdin, or the mapper stepped on the clock the test sets."""

    def __init__(self, exe, ssdp_port=0, port=24680, multicast=False):
        argv = [str(exe), str(ssdp_port), str(port)] + (["multicast"] if multicast else [])
        self.proc = subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, bufsize=1)
        self.lines = queue.Queue()
        self.reader = threading.Thread(target=self.read, daemon=True)
        self.reader.start()
        self.logs, self.s, self.steps, self.idle = [], None, [], None

    def read(self):
        for line in self.proc.stdout:
            self.lines.put(line.rstrip("\n"))
        self.lines.put(None)

    def send(self, text):
        self.proc.stdin.write(text + "\n")
        self.proc.stdin.flush()
        out = []
        while True:
            line = self.lines.get(timeout=10)
            if line is None:
                raise AssertionError("fixture exited: " + self.proc.stderr.read())
            if line == "DONE":
                return out
            if line.startswith("LOG "):
                self.logs.append(line[4:])
                continue
            m = STATE.match(line)
            if m:
                self.s = State(m)
                self.steps.append(self.s.elapsed_us)
                continue
            out.append(line)

    def one(self, text):
        out = self.send(text)
        assert len(out) == 1, out
        return out[0]

    def step(self, now):
        self.send("step %d" % now)
        return self.s

    def until(self, predicate, now=0, advance=0, timeout=8.0):
        """Step until predicate(state). The clock is the test's: with advance it moves that far only once the router has made no progress
        (idle() is unchanged) for 50 ms of real time, so a loaded PC cannot time an exchange out before the router has answered it."""
        end = time.monotonic() + timeout
        seen, moved = self.idle() if self.idle else None, time.monotonic()
        while time.monotonic() < end:
            s = self.step(now)
            if predicate(s):
                return s
            current = self.idle() if self.idle else None
            if current != seen:
                seen, moved = current, time.monotonic()
            elif advance and time.monotonic() - moved > .05:
                now += advance
                moved = time.monotonic()
            time.sleep(.01)
        raise AssertionError("never reached: %r after %r" % (self.s, self.logs))

    def close(self):
        if self.proc.poll() is None:
            self.proc.stdin.write("quit\n")
            self.proc.stdin.flush()
            self.proc.stdin.close()
        rc = self.proc.wait(timeout=10)
        self.reader.join(2)
        err = self.proc.stderr.read()
        self.proc.stdout.close()
        self.proc.stderr.close()
        assert rc == 0, err
        return err


def hexs(text):
    return (text if isinstance(text, bytes) else text.encode("latin-1")).hex()


class PureTests(unittest.TestCase):
    exe = None

    def setUp(self):
        self.m = Mapper(self.exe)
        self.addCleanup(self.m.close)

    def test_url_accepts_a_numeric_http_host_only(self):
        one = self.m.one
        self.assertEqual(one("url http://192.168.1.1:5000/rootDesc.xml"), "URL 192.168.1.1 5000 /rootDesc.xml")
        self.assertEqual(one("url http://10.0.0.1"), "URL 10.0.0.1 80 /")
        self.assertEqual(one("url   HTTP://1.2.3.4:80/x?y=1&z=2  "), "URL 1.2.3.4 80 /x?y=1&z=2")
        for bad in ("https://1.2.3.4/", "ftp://1.2.3.4/", "http://example.com/", "http://localhost/", "http://[::1]:80/", "http://1.2.3.4:0/",
                    "http://1.2.3.4:65536/", "http://1.2.3.4:/x", "http://1.2.3.4:80a/", "http://01.2.3.4/", "http://1.2.3/", "http://1.2.3.4.5/",
                    "http://256.1.1.1/", "http://user@1.2.3.4/", "http://1.2.3.4:80@5.6.7.8/", "http://1.2.3.4/a#b", "http://1.2.3.4/a b",
                    "http://1.2.3.4/" + "a" * 256, "http:///x", "http://", "1.2.3.4/x", "//1.2.3.4/x", "http://1.2.3.4:1234567/"):
            self.assertEqual(one("url " + bad), "URL bad", bad)

    def test_ipv4_is_dotted_decimal_and_nothing_else(self):
        self.assertEqual(self.m.one("ipv4 81.2.3.4"), "IPV4 81.2.3.4")
        for bad in ("1.2.3", "1.2.3.4.5", "1.2.3.256", "1.2.3.04", "a.b.c.d", " 1.2.3.4", "1.2.3.4 ", "1..3.4", "0x1.2.3.4", ""):
            self.assertEqual(self.m.one("ipv4 " + bad), "IPV4 bad", bad)

    def test_ssdp_location_is_a_200_with_a_visible_header(self):
        def loc(text):
            return self.m.one("location " + hexs(text))
        self.assertEqual(loc("HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age=120\r\nlocation: http://192.168.1.1:5000/rootDesc.xml\r\nST: x\r\n\r\n"),
                         "LOCATION http://192.168.1.1:5000/rootDesc.xml")
        self.assertEqual(loc("HTTP/1.0 200 OK\r\nLocation:   http://1.2.3.4/d.xml   \r\n\r\n"), "LOCATION http://1.2.3.4/d.xml")
        for bad in ("HTTP/1.1 404 Not Found\r\nLOCATION: http://1.2.3.4/d.xml\r\n\r\n", "NOTIFY * HTTP/1.1\r\nLOCATION: http://1.2.3.4/d.xml\r\n\r\n",
                    "HTTP/1.1 200 OK\r\nST: x\r\n\r\n", "HTTP/1.1 200 OK\r\nLOCATION: \r\n\r\n", "HTTP/1.1 200 OK\r\nLOCATION: http://1.2.3.4/a b\r\n\r\n",
                    "HTTP/1.1 200 OK\r\nLOCATION: http://1.2.3.4/" + "a" * 300 + "\r\n\r\n", "HTTP/1.1 200 OK\r\nLOCATION: http://1.2.3.4/\x01\r\n\r\n"):
            self.assertEqual(loc(bad), "LOCATION none", bad[:60])

    def reply(self, eof, data):
        out = self.m.one("reply %d %s" % (eof, hexs(data))).split(" ")
        return int(out[1]), int(out[2]), bytes.fromhex(out[3]) if len(out) > 3 else b""

    def test_reply_by_length_by_chunks_and_by_closing(self):
        self.assertEqual(self.reply(0, b"HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello"), (1, 200, b"hello"))
        self.assertEqual(self.reply(0, b"HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhellothere"), (1, 200, b"hello"))   # (what follows is not the body)
        self.assertEqual(self.reply(0, b"HTTP/1.1 200 OK\r\ncontent-length: 5\r\n\r\nhel")[0], 0)                              # (more is needed)
        self.assertEqual(self.reply(1, b"HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhel")[0], -1)                             # (it was cut short)
        chunked = b"HTTP/1.1 500 X\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n6;ext=1\r\n world\r\n0\r\nX-Trailer: 1\r\n\r\n"
        self.assertEqual(self.reply(0, chunked), (1, 500, b"hello world"))
        self.assertEqual(self.reply(0, chunked[:-9])[0], 0)
        self.assertEqual(self.reply(1, chunked[:-9])[0], -1)
        self.assertEqual(self.reply(0, b"HTTP/1.1 200 OK\r\n\r\nbody")[0], 0)                                                 # (until it closes)
        self.assertEqual(self.reply(1, b"HTTP/1.1 200 OK\r\n\r\nbody"), (1, 200, b"body"))
        for bad in (b"SSH-2.0-x\r\n\r\n", b"HTTP/2 200\r\n\r\n", b"HTTP/1.1 2x0 OK\r\n\r\n", b"HTTP/1.1 200 OK\r\nContent-Length: 70000\r\n\r\n",
                    b"HTTP/1.1 200 OK\r\nContent-Length: x\r\n\r\n", b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\n"):
            self.assertEqual(self.reply(0, bad)[0], -1, bad)

    def service(self, xml, gateway="192.168.1.1", port=5000, base="/dir/rootDesc.xml"):
        out = self.m.one("service %s %d %s %s" % (gateway, port, base, hexs(xml)))
        return None if out == "SERVICE none" else out.split(" ")[1:]

    @staticmethod
    def doc(*services, extra=""):
        return ("<?xml version=\"1.0\"?><root xmlns=\"urn:schemas-upnp-org:device-1-0\">%s<device><deviceList><device><serviceList>%s"
                "</serviceList></device></deviceList></device></root>" % (extra, "".join(
                    "<service><serviceType>%s</serviceType><controlURL>%s</controlURL></service>" % s for s in services)))

    def test_service_preference_and_control_url(self):
        ppp, ip1, ip2 = (PPP1, "/ctl/ppp"), (IP1, "/ctl/ip1"), (IP2, "/ctl/ip2")
        self.assertEqual(self.service(self.doc(ppp, ip1, ip2))[:4], ["3", "192.168.1.1", "5000", "/ctl/ip2"])
        self.assertEqual(self.service(self.doc(ppp, ip1))[:4], ["2", "192.168.1.1", "5000", "/ctl/ip1"])
        self.assertEqual(self.service(self.doc(ppp))[:4], ["1", "192.168.1.1", "5000", "/ctl/ppp"])
        self.assertEqual(self.service(self.doc(ppp))[4], PPP1)
        self.assertIsNone(self.service(self.doc(("urn:schemas-upnp-org:service:WANIPConnection:3", "/x"), ("urn:evil:service:WANIPConnection:1", "/y"))))
        self.assertIsNone(self.service(self.doc((IP1, ""))))
        # a path relative to the description's directory, one with a host of the gateway, and URLBase is not used
        self.assertEqual(self.service(self.doc((IP1, "ctl/IPConn")))[3], "/dir/ctl/IPConn")
        self.assertEqual(self.service(self.doc((IP1, "ctl/IPConn")), base="/rootDesc.xml")[3], "/ctl/IPConn")
        self.assertEqual(self.service(self.doc((IP1, "http://192.168.1.1:6000/ctl")))[2:4], ["6000", "/ctl"])
        self.assertEqual(self.service(self.doc((IP1, "http://192.168.1.1/ctl")))[2:4], ["80", "/ctl"])
        self.assertIsNone(self.service(self.doc((IP1, "http://192.168.1.2:5000/ctl"))))   # (another host of the LAN)
        self.assertIsNone(self.service(self.doc((IP1, "http://example.com/ctl"))))
        self.assertIsNone(self.service(self.doc((IP1, "/a b"))))
        self.assertEqual(self.service(self.doc((IP1, "/ctl")), gateway="10.0.0.1", port=80)[:4], ["2", "10.0.0.1", "80", "/ctl"])
        self.assertEqual(self.service(self.doc((IP1, "/ctl"), extra="<URLBase>http://6.6.6.6:80/</URLBase>"))[1:4], ["192.168.1.1", "5000", "/ctl"])
        # namespaces, comments, CDATA, entities and attributes with '>' in them
        odd = ('<!-- x --><r:root xmlns:r="u"><r:service a=">"><r:serviceType><![CDATA[%s]]></r:serviceType><r:controlURL>/a&amp;b</r:controlURL>'
               '</r:service></r:root>' % IP1)
        self.assertEqual(self.service(odd)[3], "/a&b")

    def test_hostile_xml_is_refused(self):
        good = self.doc((IP1, "/ctl"))
        self.assertIsNotNone(self.service(good))
        self.assertIsNone(self.service('<!DOCTYPE r [<!ENTITY a "x">]>' + good))
        self.assertIsNone(self.service(good.replace("<root", "<!ENTITY a 'x'><root", 1)))
        self.assertIsNone(self.service(good[:-20]))                                    # (cut: an element never closed)
        self.assertIsNone(self.service("<a>" * 40 + good + "</a>" * 40))                 # (nested deeper than any description)
        self.assertIsNone(self.service("<service><serviceType>" + IP1 + "</serviceType><controlURL>/" + "a" * 300 + "</controlURL></service>"))
        self.assertIsNone(self.service("<service><serviceType>" + "u" * 200 + "</serviceType><controlURL>/c</controlURL></service>"))
        self.assertIsNone(self.service("<" * 50))
        self.assertIsNone(self.service("<a " + "x=1 " * 800 + ">"))
        self.assertIsNone(self.service(""))

    def test_text_and_faults(self):
        text = lambda name, xml: self.m.one("text %s %s" % (name, hexs(xml)))   # noqa: E731
        reply = '<u:R xmlns:u="x"><NewExternalIPAddress> 1.2.3.4 </NewExternalIPAddress></u:R>'
        self.assertEqual(text("NewExternalIPAddress", reply), "TEXT 7 1.2.3.4")
        self.assertEqual(text("NewExternalIPAddress", "<a><b:NewExternalIPAddress>5.6.7.8</b:NewExternalIPAddress></a>"), "TEXT 7 5.6.7.8")
        self.assertEqual(text("NewExternalIPAddress", "<a><NewExternalIPAddress/></a>"), "TEXT 0 ")
        self.assertEqual(text("NewExternalIPAddress", "<a></a>"), "TEXT none")
        self.assertEqual(text("NewExternalIPAddress", "<a><NewExternalIPAddress>" + "9" * 200 + "</NewExternalIPAddress></a>"), "TEXT none")
        fault = ("<s:Envelope><s:Body><s:Fault><detail><UPnPError><errorCode>725</errorCode><errorDescription>OnlyPermanentLeasesSupported"
                 "</errorDescription></UPnPError></detail></s:Fault></s:Body></s:Envelope>")
        self.assertEqual(self.m.one("fault " + hexs(fault)), "FAULT 725")
        for none in ("<ok/>", "<errorCode>x</errorCode>", "<errorCode>12345678</errorCode>", "<errorCode></errorCode>", ""):
            self.assertEqual(self.m.one("fault " + hexs(none)), "FAULT 0", none)


class MapperTests(unittest.TestCase):
    exe = None

    def igd(self, **opts):
        g = FakeIgd(**opts)
        self.addCleanup(g.close)
        return g

    def sink(self, host="127.0.0.2"):
        s = Sink(host)
        self.addCleanup(s.close)
        return s

    def mapper(self, g, **kw):
        m = Mapper(self.exe, g.ssdp_port, **kw)
        m.idle = lambda: (len(g.requests), len(g.searches), g.connections, len(g.table))
        self.addCleanup(m.close)
        self.assertEqual(m.one("new"), "NEW 1")
        return m

    def mapped(self, g, m, now=0):
        return m.until(lambda s: s.state == MAPPED, now=now)

    def release(self, m, now):
        m.send("release %d" % now)
        return m.until(lambda s: s.done, now=now)

    EXPECTED = {"NewRemoteHost": "", "NewExternalPort": "24680", "NewProtocol": "UDP", "NewInternalPort": "24680",
                "NewInternalClient": "127.0.0.1", "NewEnabled": "1", "NewPortMappingDescription": "Longshot co-op", "NewLeaseDuration": "600"}

    def test_map_renew_and_remove(self):
        g = self.igd()
        m = self.mapper(g)
        s = self.mapped(g, m)
        self.assertEqual((s.ip, s.port, s.lease, s.gen), (PUBLIC, 24680, 600, 1))
        self.assertEqual(g.actions, ["GetExternalIPAddress", "AddPortMapping"])
        self.assertEqual(g.adds, [self.EXPECTED])
        self.assertEqual(g.table, {(24680, "UDP"): dict(client="127.0.0.1", internal=24680, lease=600, description="Longshot co-op", remote="")})
        self.assertEqual([t for _, t in g.searches][:3], [
            "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\nST: %s\r\n\r\n" % t for t in TARGETS])
        request = [r for r in g.requests if r["action"] == "AddPortMapping"][0]
        self.assertEqual(request["headers"]["soapaction"], '"%s#AddPortMapping"' % IP1)
        self.assertEqual(request["headers"]["host"], "127.0.0.1:%d" % g.http_port)
        self.assertEqual(request["headers"]["content-type"], 'text/xml; charset="utf-8"')
        self.assertEqual(request["headers"]["connection"], "close")
        self.assertEqual(g.requests[0]["method"], "GET")
        # half the lease later the router is asked for its address and the same mapping again, once
        for now in (1000, 299999):
            self.assertEqual(m.step(now).gen, 1)
        self.assertEqual(len(g.requests), 3)
        s = m.until(lambda s: s.gen == 2, now=300000)
        self.assertEqual(g.actions, ["GetExternalIPAddress", "AddPortMapping"] * 2)
        self.assertEqual(g.adds, [self.EXPECTED] * 2)
        self.assertEqual((s.state, s.ip, s.port, s.lease), (MAPPED, PUBLIC, 24680, 600))
        # removal
        s = self.release(m, 301000)
        self.assertEqual(g.table, {})
        self.assertEqual(g.deletes, [{"NewRemoteHost": "", "NewExternalPort": "24680", "NewProtocol": "UDP"}])
        self.assertEqual((s.state, s.removed), (DONE, 1))

    def test_a_router_that_keeps_only_permanent_mappings_gets_one(self):
        g = self.igd(permanent_only=True)
        m = self.mapper(g)
        s = self.mapped(g, m)
        self.assertEqual([a["NewLeaseDuration"] for a in g.adds], ["600", "0"])
        self.assertEqual((s.lease, s.port), (0, 24680))
        self.assertTrue(any("only keeps mappings until they are removed" in l for l in m.logs), m.logs)
        before = len(g.requests)
        for now in (300000, 600000, 5000000):   # (a permanent mapping is not renewed)
            m.step(now)
        self.assertEqual(len(g.requests), before)
        self.assertEqual(g.table[(24680, "UDP")]["lease"], 0)
        s = self.release(m, 5000000)
        self.assertEqual(g.table, {})
        self.assertEqual(s.removed, 1)

    def test_a_port_that_is_taken_is_asked_for_another(self):
        g = self.igd(conflicts={24680})
        m = self.mapper(g)
        s = self.mapped(g, m)
        self.assertNotEqual(s.port, 24680)
        self.assertTrue(49152 <= s.port <= 65535, s.port)
        self.assertEqual([a["NewExternalPort"] for a in g.adds], ["24680", str(s.port)])
        self.assertEqual({a["NewInternalPort"] for a in g.adds}, {"24680"})
        self.assertEqual(list(g.table), [(s.port, "UDP")])
        self.release(m, 1000)
        self.assertEqual(g.table, {})
        self.assertEqual([d["NewExternalPort"] for d in g.deletes], [str(s.port)])   # (the refused one was never made: not asked removed)

    def test_every_port_taken_and_other_refusals_stop_it_and_ask_nothing_to_remove(self):
        for refuse, opts, code in (("all", dict(conflicts="all"), 718), ("402", dict(refuse=402), 402), ("606", dict(secure=True, refuse=606), 606),
                                   ("500", dict(refuse="500"), 500)):
            with self.subTest(refuse):
                g = self.igd(**opts)
                m = self.mapper(g)
                s = m.until(lambda s: s.state == FAILED)
                self.assertEqual((s.fail, s.code, s.gen), (REFUSED, code, 0))
                self.assertEqual(g.table, {})
                if refuse == "all":
                    self.assertEqual(len(g.adds), 4)   # (the first and three other ports)
                s = self.release(m, 100)
                self.assertEqual(g.deletes, [])
                self.assertEqual((s.state, s.removed), (DONE, 1))

    def test_port_values_that_must_match_are_not_changed(self):
        g = self.igd(same_ports=True, conflicts={24680})   # 718 asks another external port, which this router refuses (724)
        m = self.mapper(g)
        s = m.until(lambda s: s.state == FAILED)
        self.assertEqual((s.fail, s.code), (REFUSED, 724))

    def test_a_router_behind_another_router_is_asked_to_map_nothing(self):
        for address, reason in (("100.64.3.4", NOT_PUBLIC), ("192.168.1.50", NOT_PUBLIC), ("10.1.2.3", NOT_PUBLIC), ("172.20.0.9", NOT_PUBLIC),
                                ("0.0.0.0", NO_ADDRESS), ("", NO_ADDRESS), ("not an address", NO_ADDRESS)):
            with self.subTest(address):
                g = self.igd(external=address)
                m = self.mapper(g)
                s = m.until(lambda s: s.state == FAILED)
                self.assertEqual(s.fail, reason)
                self.assertEqual(g.actions, ["GetExternalIPAddress"])
                if reason == NOT_PUBLIC:
                    self.assertEqual(s.fail_ip, address)
                self.assertEqual(self.release(m, 10).removed, 1)
                self.assertEqual(g.deletes, [])

    def test_a_location_on_another_host_is_never_contacted(self):
        sink = self.sink()
        for location in ("http://127.0.0.2:%d/rootDesc.xml", "http://localhost:%d/rootDesc.xml", "http://[::1]:%d/rootDesc.xml",
                         "https://127.0.0.1:%d/rootDesc.xml", "http://user@127.0.0.1:%d/rootDesc.xml", "http://127.0.0.1:%d@127.0.0.2/x",
                         "http://127.0.0.1:%d/a b", "ftp://127.0.0.1:%d/x", "127.0.0.1:%d/x"):
            with self.subTest(location):
                g = self.igd(location=location % sink.port)
                m = self.mapper(g)
                s = m.until(lambda s: s.state == FAILED, now=0, advance=1000)
                self.assertEqual(s.fail, NO_GATEWAY)
                self.assertEqual((g.connections, sink.connections), (0, 0))
                self.assertEqual(g.requests, [])

    def test_answers_that_are_not_the_gateways_do_not_count(self):
        g = self.igd(answer_from="127.0.0.2")
        m = self.mapper(g)
        s = m.until(lambda s: s.state == FAILED, now=0, advance=1000)
        self.assertEqual(s.fail, NO_GATEWAY)
        self.assertEqual(g.connections, 0)
        self.assertEqual(len(g.searches) // 3, 2)   # (two rounds of three searches, all unicast; the multicast group is not used)
        self.assertTrue(all(unicast for unicast, _ in g.searches))

    def test_a_redirect_is_not_followed(self):
        other = self.sink("127.0.0.1")
        g = self.igd(desc_mode="redirect", redirect_to="http://127.0.0.1:%d/rootDesc.xml" % other.port)
        m = self.mapper(g)
        s = m.until(lambda s: s.state == FAILED, advance=500)
        self.assertEqual(s.fail, NO_SERVICE)
        self.assertEqual(other.connections, 0)
        self.assertEqual(g.actions, [])

    def test_hostile_descriptions_map_nothing(self):
        sink = self.sink()
        for name, opts, reason in (
                ("too big", dict(desc_mode="big"), TIMEOUT),
                ("a document type", dict(desc_mode="doctype"), NO_SERVICE),
                ("cut off", dict(desc_mode="garbage"), NO_SERVICE),
                ("a control url on another host", dict(services=[(IP1, "http://127.0.0.2:%d/ctl" % sink.port)]), NO_SERVICE),
                ("a control url on a name", dict(services=[(IP1, "http://localhost:%d/ctl" % sink.port)]), NO_SERVICE),
                ("no WAN service", dict(services=[("urn:schemas-upnp-org:service:Layer3Forwarding:1", "/ctl")]), NO_SERVICE)):
            with self.subTest(name):
                g = self.igd(**opts)
                m = self.mapper(g)
                s = m.until(lambda s: s.state == FAILED, advance=1000)
                self.assertEqual(s.fail, reason, s)
                self.assertEqual((g.actions, sink.connections), ([], 0))

    def test_url_base_is_not_trusted(self):
        sink = self.sink()
        g = self.igd(urlbase="http://127.0.0.2:%d/" % sink.port, services=[(IP1, "/ctl/IPConn")])
        m = self.mapper(g)
        self.mapped(g, m)
        self.assertEqual(sink.connections, 0)
        self.assertEqual(g.actions, ["GetExternalIPAddress", "AddPortMapping"])

    def test_a_control_url_relative_to_the_description(self):
        g = self.igd(desc_path="/dir/rootDesc.xml", services=[(IP2, "ctl/IPConn")])
        m = self.mapper(g)
        self.mapped(g, m)
        control = [r for r in g.requests if r["action"] == "AddPortMapping"][0]
        self.assertEqual((control["path"], control["headers"]["soapaction"]), ("/dir/ctl/IPConn", '"%s#AddPortMapping"' % IP2))

    def test_the_best_service_is_used_and_each_kind_works(self):
        for services, used in (([(PPP1, "/ctl/ppp"), (IP1, "/ctl/ip1"), (IP2, "/ctl/ip2")], IP2), ([(PPP1, "/ctl/ppp")], PPP1)):
            with self.subTest(used):
                g = self.igd(services=services)
                m = self.mapper(g)
                self.mapped(g, m)
                self.assertEqual({r["headers"]["soapaction"].split("#")[0] for r in g.requests if r["action"]}, {'"%s' % used})

    def test_chunked_and_close_delimited_replies(self):
        for framing in ("chunked", "close"):
            with self.subTest(framing):
                g = self.igd(framing=framing)
                m = self.mapper(g)
                self.assertEqual(self.mapped(g, m).ip, PUBLIC)
                self.assertEqual(len(g.table), 1)

    def test_no_step_waits_for_a_router_and_no_thread_is_made(self):
        for stalled in ("AddPortMapping", "GetExternalIPAddress", "desc"):
            with self.subTest(stalled):
                g = self.igd(stall={stalled})
                m = self.mapper(g)
                s = m.until(lambda s: s.state == FAILED, now=0, advance=5000, timeout=20)
                self.assertEqual(s.fail, TIMEOUT if stalled != "desc" else TIMEOUT)
                self.assertLess(max(m.steps), 400000, "a step took %d us" % max(m.steps))
                if sys.platform.startswith("linux"):
                    status = Path("/proc/%d/status" % m.proc.pid).read_text()
                    self.assertIn("Threads:\t1\n", status)
                # an Add whose answer never came may have made the mapping: the removal asks for it
                if stalled == "AddPortMapping":
                    g.stall = set()
                    self.release(m, 100000)
                    self.assertEqual([d["NewExternalPort"] for d in g.deletes], ["24680"])

    def test_a_router_that_does_not_answer_the_search(self):
        g = self.igd(stall={"ssdp"})
        m = self.mapper(g)
        m.step(0)
        self.assertEqual(m.step(1000).state, WORKING)
        self.assertEqual(m.step(2499).state, WORKING)
        s = m.step(2500)
        self.assertEqual((s.state, s.fail), (FAILED, NO_GATEWAY))
        self.assertEqual([unicast for unicast, _ in g.searches], [True] * 6)

    def test_release_before_anything_was_asked_asks_nothing(self):
        g = self.igd()
        m = self.mapper(g)
        s = self.release(m, 5)
        self.assertEqual((s.state, s.removed), (DONE, 1))
        time.sleep(.2)
        self.assertEqual((g.searches, g.requests, g.connections), ([], [], 0))

    def test_release_while_an_answer_is_outstanding_still_removes(self):
        g = self.igd(stall={"AddPortMapping"})
        m = self.mapper(g)
        m.until(lambda s: "AddPortMapping" in g.actions, now=0)
        g.stall = set()
        m.send("release 10")
        s = m.until(lambda s: s.done, now=10)
        self.assertEqual([d["NewExternalPort"] for d in g.deletes], ["24680"])
        self.assertEqual(s.removed, 1)   # (714: nothing was there to remove; that is an answer)

    def test_a_removal_the_router_refuses_to_take_is_not_confirmed(self):
        g = self.igd()
        m = self.mapper(g)
        self.mapped(g, m)
        g.http.close()   # (nothing listens any more: the connection is refused)
        s = self.release(m, 1000)
        self.assertEqual((s.state, s.removed), (DONE, 0))
        self.assertEqual(len(g.table), 1)

    def test_a_renewal_that_gets_no_answer_ends_the_mapping_and_removal_still_asks(self):
        g = self.igd()
        m = self.mapper(g)
        self.mapped(g, m)
        g.stall = {"GetExternalIPAddress"}
        s = m.until(lambda s: s.state == FAILED, now=300000, advance=5000, timeout=20)
        self.assertEqual((s.fail, s.gen), (TIMEOUT, 1))
        g.stall = set()
        s = self.release(m, 400000)
        self.assertEqual(g.table, {})
        self.assertEqual(s.removed, 1)

    def test_a_renewal_is_taken_for_another_port_when_the_old_one_is_gone(self):
        g = self.igd()
        m = self.mapper(g)
        self.mapped(g, m)
        g.conflicts = {24680}
        s = m.until(lambda s: s.gen == 2, now=300000)
        self.assertNotEqual(s.port, 24680)
        self.release(m, 301000)
        # (the old port is somebody else's now: only the one this PC was granted last is asked removed)
        self.assertEqual([d["NewExternalPort"] for d in g.deletes], [str(s.port)])

    def test_a_renewal_the_router_refuses_leaves_the_granted_mapping_to_be_removed(self):
        g = self.igd()
        m = self.mapper(g)
        self.mapped(g, m)
        g.refuse = 402
        s = m.until(lambda s: s.state == FAILED, now=300000)
        self.assertEqual((s.fail, s.code, s.gen), (REFUSED, 402, 1))
        g.refuse = None
        s = self.release(m, 400000)
        self.assertEqual(g.table, {})                     # (the grant of the first ask is still the router's: removal asks for it)
        self.assertEqual(([d["NewExternalPort"] for d in g.deletes], s.removed), (["24680"], 1))

    def test_answers_that_are_not_what_was_asked(self):
        g = self.igd(framing="close")
        g.external = ""
        m = self.mapper(g)
        self.assertEqual(m.until(lambda s: s.state == FAILED).fail, NO_ADDRESS)

    def test_finish_waits_a_bounded_time_on_its_own_clock(self):
        g = self.igd()
        m = self.mapper(g)
        self.mapped(g, m)
        m.send("finish 1000")
        self.assertEqual(g.table, {})
        self.assertEqual((m.s.state, m.s.removed), (DONE, 1))
        self.assertLess(m.s.elapsed_us, 1000000)
        # a router that never answers holds finish for its budget and no longer
        g2 = self.igd(stall={"DeletePortMapping"})
        m2 = self.mapper(g2)
        self.mapped(g2, m2)
        began = time.monotonic()
        m2.send("finish 150")
        self.assertLess(time.monotonic() - began, 1.0)
        self.assertEqual((m2.s.state, m2.s.removed), (DONE, 0))

    def test_logs_carry_no_address_and_no_router_text(self):
        g = self.igd(permanent_only=True, conflicts={24680})
        m = self.mapper(g)
        self.mapped(g, m)
        text = "\n".join(m.logs)
        self.assertNotRegex(text, r"\d+\.\d+\.\d+\.\d+")
        self.assertNotIn("Fake IGD", text)


# ---- the mapper as coop_portmap.c has it

def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


portmap = load("upnp_portmap_gateway", ROOT / "tests" / "test_coop_portmap.py")   # Gateway: the authored PCP / NAT-PMP responder

class NoneGateway(portmap.Gateway):
    """A gateway that answers PCP and NAT-PMP with "unsupported version": it speaks neither (and says so), where "silent" never answers."""

    def response(self, data):
        if len(data) == 60 and data[:2] == b"\x02\x01":
            return struct.pack("!BBHI", 0, 129, 1, 123)
        if data == b"\0\0":
            return struct.pack("!BBHI4s", 0, 128, 1, 123, socket.inet_aton(self.address))
        raise AssertionError("unexpected request: " + data.hex())


class PortmapFixture(portmap.Fixture):
    """tests/coop_portmap_test.c with the loopback IGD named beside the loopback gateway (HOS_COOP_PORTMAP_TEST_UPNP)."""

    def __init__(self, exe, gateway, igd=None, upnp=None, host=False, setting="1", ini="0", override=None, join=False, ice=False, prefix=()):
        """gateway None: no test override at all (the netns proof: the default gateway is read from the route table); prefix: a command
        that runs the fixture in another namespace."""
        env = {k: v for k, v in os.environ.items() if not k.startswith("HOS_COOP")}
        if gateway is not None and override != "":
            env["HOS_COOP_PORTMAP_TEST_GATEWAY"] = gateway.endpoint if override is None else override
        if igd is not None or upnp is not None:
            env["HOS_COOP_PORTMAP_TEST_UPNP"] = igd.ssdp_endpoint if upnp is None else upnp
        if setting is not None:
            env["HOS_COOP_PORTMAP"] = setting
        self.proc = subprocess.Popen([*prefix, str(exe), "join" if join else "host" if host else "ice" if ice else "direct", ini], env=env,
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, bufsize=1)
        self.lines = queue.Queue()
        self.reader = threading.Thread(target=self.read, daemon=True)
        self.reader.start()
        self.status, self.state = "", None
        self.external, self.released, self.elapsed = None, None, None
        self.logs = ""
        self.closed = False

    def advance(self, text, start, stop=None, step=1000, timeout=10):
        """Step on a clock that moves (a real gateway's seconds are the test's milliseconds) until the status says text."""
        end = time.monotonic() + timeout
        now = start
        while time.monotonic() < end:
            if text in self.command("step %d" % now):
                return self.status
            now += step if stop is None or now + step <= stop else 0
            time.sleep(.01)
        raise AssertionError("status never contained %r: %r" % (text, self.status))


class PortmapUpnpTests(unittest.TestCase):
    exe = None

    def pair(self, mode="none", igd_opts=None, upnp=True, **kwargs):
        g = NoneGateway() if mode == "none" else portmap.Gateway(mode=mode)
        self.addCleanup(g.close)
        igd = FakeIgd(**(igd_opts or {}))
        self.addCleanup(igd.close)
        f = PortmapFixture(self.exe, g, igd=igd if upnp else None, **kwargs)
        self.addCleanup(f.close)
        return g, igd, f

    def untouched(self, igd):
        time.sleep(.15)
        self.assertEqual((igd.searches, igd.requests, igd.connections), ([], [], 0))

    def test_upnp_maps_when_the_gateway_speaks_neither_and_is_removed_with_the_rest(self):
        g, igd, f = self.pair()
        self.assertEqual(f.until("internet can try"), "hosting: players on the internet can try 8.8.4.4:24680")
        self.assertEqual(f.external, "8.8.4.4:24680")
        self.assertEqual([len(b) for b, _ in g.packets], [60, 2])           # (PCP asked, then the NAT-PMP address: both said "unsupported")
        self.assertEqual(igd.actions, ["GetExternalIPAddress", "AddPortMapping"])
        self.assertEqual(igd.table, {(24680, "UDP"): dict(client="127.0.0.1", internal=24680, lease=600, description="Longshot co-op", remote="")})
        # the renewal, half the lease on
        f.until("internet can try", now=299000)
        end = time.monotonic() + 5
        while len(igd.adds) < 2 and time.monotonic() < end:
            f.command("step 301000")
            time.sleep(.01)
        self.assertEqual(len(igd.adds), 2)
        time.sleep(.2)   # (the answer is read by a later step)
        f.command("step 301000")
        self.assertEqual(f.external, "8.8.4.4:24680")
        # the release is asked at once and read as the router answers
        f.command("release 302000")
        self.assertLess(f.elapsed, 400)
        end = time.monotonic() + 5
        while not f.released and time.monotonic() < end:
            f.command("step 302000")
            time.sleep(.01)
        self.assertEqual((f.released, f.external, igd.table), (1, None, {}))
        logs = f.close()
        self.assertIn("coop: hosting: PCP and NAT-PMP are not available; trying UPnP on the same gateway", logs)
        self.assertEqual(logs.count("coop: hosting: UPnP UDP mapping, lease 600 seconds; renewed while hosting"), 2)
        self.assertIn("coop: hosting: UDP mapping removal confirmed by the gateway", logs)
        self.assertNotIn("8.8.4.4", logs)   # (the maker's status row says the address; the log says only that one was granted)
        self.assertEqual(logs.count("coop: hosting: a public address was granted; the Co-op tab shows it (HOS_COOP_TRACE=1 logs it)"), 1, logs)

    def test_the_finish_of_the_relay_thread_asks_the_removal_and_waits_for_it(self):
        g, igd, f = self.pair()
        f.until("internet can try")
        logs = f.close()
        self.assertEqual((igd.table, len(igd.deletes)), ({}, 1))
        self.assertIn("removal confirmed by the gateway", logs)

    def test_a_late_unsupported_answer_starts_upnp_and_nothing_more_goes_to_the_gateway(self):
        g, igd, f = self.pair()
        sent = threading.Event()

        def late(data, reply):   # (the NAT-PMP address answer comes late)
            if data == b"\0\0":
                time.sleep(.3)
                sent.set()
            return [reply]
        g.reply_hook = late
        f.command("step 0")                      # PCP asked and answered "unsupported"
        end = time.monotonic() + 5
        while len(g.packets) < 2 and time.monotonic() < end:
            f.command("step 0")                  # the NAT-PMP address asked: its answer is on its way
            time.sleep(.01)
        self.assertEqual([len(b) for b, _ in g.packets], [60, 2])
        self.assertTrue(sent.wait(10))
        time.sleep(.15)                          # (the answer is in the socket; the step that reads it is long past the time the next try was due)
        f.command("step 100000")
        self.assertIn("UPnP", f.status)
        time.sleep(.2)
        f.command("step 100000")
        self.assertEqual([len(b) for b, _ in g.packets], [60, 2])   # (no NAT-PMP mapping request after "unsupported")
        f.until("internet can try", now=100000)

    def test_a_silent_gateway_is_given_its_time_and_then_upnp_is_tried(self):
        g, igd, f = self.pair(mode="silent")
        for now in (0, 4000, 12000, 30000, 31000, 33000, 36000):
            f.command("step %d" % now)
            time.sleep(.02)
        self.assertEqual(len(g.packets), 6)   # (three of PCP, three of NAT-PMP's address: nothing answered)
        self.assertIn("UPnP", f.status)
        f.until("internet can try", now=36000)
        self.assertEqual(igd.actions, ["GetExternalIPAddress", "AddPortMapping"])

    def test_a_gateway_that_answered_and_said_no_is_not_asked_again_in_another_protocol(self):
        for mode in ("refuse", "pmp-refuse", "pmp-address-refuse"):
            with self.subTest(mode):
                g, igd, f = self.pair(mode=mode)
                f.until("refused")
                f.command("step 1000000")
                self.untouched(igd)
                f.close()

    def test_a_gateway_that_mapped_is_not_asked_in_another_protocol(self):
        for mode in ("pcp", "pmp"):
            with self.subTest(mode):
                g, igd, f = self.pair(mode=mode)
                f.until("internet can try")
                f.command("step 200000")
                self.untouched(igd)
                f.close()

    def test_a_renewal_that_gets_no_answer_after_pcp_mapped_does_not_start_upnp(self):
        g, igd, f = self.pair(mode="pcp")
        f.until("internet can try")
        g.mode = "silent"
        for now in (200000, 210000, 230000, 260000):   # (the renewal's three tries, then the end of them)
            f.command("step %d" % now)
            time.sleep(.02)
        self.assertIn("timed out", f.status)
        self.untouched(igd)
        f.close()

    def test_without_the_upnp_test_address_nothing_is_tried(self):
        g, igd, f = self.pair(upnp=False)
        f.until("refused")
        self.untouched(igd)
        self.assertEqual(f.status, "hosting: gateway refused automatic mapping; use manual forwarding or a mesh VPN")
        self.assertNotIn("UPnP", f.close())

    def test_an_invalid_upnp_test_address_never_reaches_anything(self):
        for address in ("", "192.168.1.1:1900", "localhost:1900", "127.0.0.1:0", "127.0.0.1:65536", "127.0.0.1:9x", "127.0.0.2:1900"):
            with self.subTest(address=address):
                igd = FakeIgd()
                self.addCleanup(igd.close)
                g = NoneGateway()
                self.addCleanup(g.close)
                f = PortmapFixture(self.exe, g, upnp=address)
                self.addCleanup(f.close)
                f.until("refused")
                self.assertIn("invalid loopback UPnP test gateway; UPnP not tried", f.close())
                self.untouched(igd)
        # a UPnP test address without a gateway one is an invalid override: not one packet goes anywhere
        g, igd, f = self.pair(override="")
        self.assertIn("no mapping packets sent", f.command())
        f.close()
        self.assertFalse(g.packets)
        self.untouched(igd)

    def test_a_router_behind_another_router_is_asked_to_map_nothing(self):
        g, igd, f = self.pair(igd_opts=dict(external="100.64.3.4"))
        self.assertEqual(f.until("non-public"), "hosting: 100.64.3.4 is private/shared/non-public; internet forwarding will not work")
        self.assertEqual((f.external, igd.actions), (None, ["GetExternalIPAddress"]))
        f.close()
        self.assertEqual(igd.deletes, [])
        g, igd, f = self.pair(igd_opts=dict(external="100.64.3.4"), ice=True)
        self.assertEqual(f.until("non-public"), "direct paths: the router's answer is private/shared/non-public; not offered")
        self.assertNotIn("100.64.3.4", f.status + f.close())

    def test_the_direct_paths_words_carry_the_port_and_no_address_and_the_release_does_not_wait(self):
        g, igd, f = self.pair(ice=True)
        status = f.until("is mapped to this game")
        self.assertEqual(status, "direct paths: router UDP port 24690 is mapped to this game; offered to accepted members")
        self.assertEqual(f.external, "8.8.4.4:24690")
        f.command("release 100")
        self.assertLess(f.elapsed, 400)
        end = time.monotonic() + 5
        while not f.released and time.monotonic() < end:
            f.command("step 100")
            time.sleep(.01)
        self.assertEqual((f.released, igd.table), (1, {}))
        logs = f.close()
        self.assertIn("coop: direct paths: UPnP UDP mapping, lease 600 seconds; renewed while the direct paths are open", logs)
        self.assertNotIn("8.8.4.4", logs + status)

    def test_a_router_that_keeps_only_permanent_mappings_says_so_and_is_still_removed(self):
        g, igd, f = self.pair(igd_opts=dict(permanent_only=True))
        f.until("internet can try")
        self.assertEqual(f.external, "8.8.4.4:24680")
        f.command("step 5000000")
        self.assertEqual(f.external, "8.8.4.4:24680")   # (no lease: it does not run out)
        logs = f.close()
        self.assertIn("coop: hosting: UPnP UDP mapping with no lease; it stays until it is removed", logs)
        self.assertEqual((igd.table, len(igd.deletes)), ({}, 1))

    def test_a_removal_the_router_does_not_answer_says_so_and_a_permanent_one_says_where_to_look(self):
        g, igd, f = self.pair(igd_opts=dict(permanent_only=True))
        f.until("internet can try")
        igd.stall = {"DeletePortMapping"}
        logs = f.close()
        self.assertIn("removal requested; no confirmation, the gateway lease may remain until it expires", logs)
        self.assertIn("that mapping has no lease: remove it in the router's page", logs)
        self.assertEqual(len(igd.table), 1)

    def test_a_renewal_that_gets_no_answer_ends_the_mapping_with_the_old_words(self):
        g, igd, f = self.pair()
        f.until("internet can try")
        igd.stall = {"GetExternalIPAddress"}
        end = time.monotonic() + 5
        while igd.actions.count("GetExternalIPAddress") < 2 and time.monotonic() < end:
            f.command("step 300000")
            time.sleep(.01)
        self.assertIn("timed out", f.advance("timed out", 310000, step=5000, timeout=20))
        self.assertEqual(f.external, None)
        igd.stall = set()
        f.close()
        self.assertEqual(igd.table, {})   # (the removal still asks: the first mapping may be there)

    def test_off_sends_nothing_even_with_the_upnp_address(self):
        g, igd, f = self.pair(setting="0")
        self.assertEqual(f.command(), "")
        f.close()
        self.assertFalse(g.packets)
        self.untouched(igd)

    def test_a_hosted_game_maps_with_its_relay_thread_and_unmaps_on_leave_off_and_exit(self):
        g, igd, f = self.pair(host=True)
        f.until("internet can try")
        port = int(igd.adds[0]["NewInternalPort"])
        self.assertEqual(list(igd.table), [(port, "UDP")])
        f.command("leave")
        f.until("you left")
        self.assertEqual((igd.table, len(igd.deletes)), ({}, 1))
        f.command("make")
        f.until("internet can try")
        f.command("off")
        self.assertEqual(f.command(), "")
        self.assertEqual((igd.table, len(igd.deletes)), ({}, 2))
        f.command("on")
        f.command("make")
        f.until("internet can try")
        self.assertIn("removal confirmed", f.close())
        self.assertEqual((igd.table, len(igd.deletes)), ({}, 3))

    def test_a_join_never_asks_a_router_for_anything(self):
        g, igd, f = self.pair(join=True)
        time.sleep(1)
        self.assertNotIn("UDP mapping", f.close())
        self.assertFalse(g.packets)
        self.untouched(igd)

    def test_only_the_threads_of_the_relay_and_of_the_session_step_a_mapper(self):
        """Every caller of the mapper is the relay's thread (coop_relay.c) or the session's thread (coop.c): none is the game's."""
        callers = {}
        for path in sorted((ROOT / "host").glob("*.c")):
            text = path.read_text(encoding="utf-8", errors="replace")
            for name in ("coop_portmap_step", "coop_upnp_step", "coop_upnp_new", "coop_upnp_finish"):
                if re.search(r"\b%s\(" % name, text):
                    callers.setdefault(name, set()).add(path.name)
        self.assertTrue(callers["coop_portmap_step"] <= {"coop.c", "coop_portmap.c", "coop_relay.c"}, callers)
        for name in ("coop_upnp_step", "coop_upnp_new", "coop_upnp_finish"):
            self.assertTrue(callers[name] <= {"coop_portmap.c", "coop_upnp.c"}, (name, callers[name]))



def compile_fixtures(cc, folder, source=ROOT):
    flags = ["-D_CRT_SECURE_NO_WARNINGS"] if os.name == "nt" else ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"]
    libs = ["-lws2_32", "-lbcrypt", "-liphlpapi"] if os.name == "nt" else ["-pthread"]
    common = ["-std=c11", "-D_GNU_SOURCE", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT / "host")]
    unit = folder / "upnp.exe"
    subprocess.run([cc, *common, str(ROOT / "tests/coop_upnp_test.c"), str(ROOT / "host/coop_upnp.c"), str(ROOT / "host/coop_net.c"), "-o", str(unit)]
                   + flags + libs, check=True, timeout=180)
    return unit


def compile_portmap(cc, folder, source=ROOT):
    """tests/coop_portmap_test.c with coop_upnp.c beside coop_portmap.c; source: the tree whose coop_portmap.c is compiled."""
    flags = ["-D_CRT_SECURE_NO_WARNINGS"] if os.name == "nt" else ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"]
    libs = ["-lws2_32", "-lbcrypt", "-liphlpapi"] if os.name == "nt" else ["-pthread"]
    mono = folder / "mono.o"
    exe = folder / "portmap.exe"
    subprocess.run([cc, "-std=c99", "-O2", "-w", "-c", str(source / "third_party/monocypher/monocypher.c"), "-o", str(mono)] + flags, check=True, timeout=180)
    sources = [source / "host/coop.c", source / "host/coop_net.c", source / "host/coop_portmap.c", source / "host/coop_relay.c",
               source / "host/coop_menu.c", source / "host/coop_proto.c"]
    if (source / "host/coop_upnp.c").exists() and "coop_upnp.h" in (source / "host/coop_portmap.c").read_text():
        sources.append(source / "host/coop_upnp.c")
    subprocess.run([cc, "-std=c11", "-D_GNU_SOURCE", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I" + str(source / "host"),
                    str(ROOT / "tests/coop_portmap_test.c"), *map(str, sources), str(mono), "-o", str(exe)] + flags + libs, check=True, timeout=240)
    return exe


def serve(args):
    """The fake IGD alone (the netns proof runs it in the router's namespace): it prints READY, then a line for every action it is asked,
    and on `table` a line with its mapping table as JSON."""
    g = FakeIgd(host=args.bind, ssdp_port=args.ssdp_port, http_port=args.http_port, group=args.group, pcp_port=args.pcp_port,
                answer_unicast=not args.multicast_only, permanent_only=args.permanent_only)
    print("READY %d %d" % (g.ssdp_port, g.http_port), flush=True)
    seen = 0
    try:
        for line in sys.stdin:
            if line.strip() == "table":
                with g.lock:
                    print("TABLE " + json.dumps({"%d/%s" % k: v for k, v in g.table.items()}), flush=True)
            elif line.strip() == "log":
                with g.lock:
                    items = list(g.requests)
                for r in items[seen:]:
                    print("REQUEST %s %s" % (r["method"], r["action"] or r["path"]), flush=True)
                seen = len(items)
                print("SEARCHES %d %d" % (sum(1 for u, _ in g.searches if u), sum(1 for u, _ in g.searches if not u)), flush=True)
            elif line.strip() == "quit":
                break
            print("DONE", flush=True)
    finally:
        g.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or "clang")
    parser.add_argument("--source-root", type=Path, default=ROOT)
    parser.add_argument("--serve", action="store_true")
    parser.add_argument("--bind", default="127.0.0.1")
    parser.add_argument("--ssdp-port", type=int, default=0)
    parser.add_argument("--http-port", type=int, default=0)
    parser.add_argument("--group", default=None)
    parser.add_argument("--pcp-port", type=int, default=0)
    parser.add_argument("--multicast-only", action="store_true")
    parser.add_argument("--permanent-only", action="store_true")
    parser.add_argument("--only", choices=("pure", "mapper", "portmap"))
    args = parser.parse_args()
    if args.serve:
        serve(args)
        return 0
    with tempfile.TemporaryDirectory(prefix="longshot-upnp-") as tmp:
        folder = Path(tmp)
        suites = []
        unit = compile_fixtures(args.cc, folder, args.source_root)
        PureTests.exe = MapperTests.exe = unit
        if args.only in (None, "pure"):
            suites.append(unittest.defaultTestLoader.loadTestsFromTestCase(PureTests))
        if args.only in (None, "mapper"):
            suites.append(unittest.defaultTestLoader.loadTestsFromTestCase(MapperTests))
        if args.only in (None, "portmap"):
            PortmapUpnpTests.exe = compile_portmap(args.cc, folder, args.source_root)
            suites.append(unittest.defaultTestLoader.loadTestsFromTestCase(PortmapUpnpTests))
        result = unittest.TextTestRunner(verbosity=2).run(unittest.TestSuite(suites))
        return not result.wasSuccessful()


if __name__ == "__main__":
    sys.exit(main())
