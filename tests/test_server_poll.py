"""G9 loopback integration tests; Python standard library only.

Each test uses its own server, ephemeral TCP port and temporary runtime folder.
No fixed sleeps, external services or changes to the protocol are needed.
"""

import concurrent.futures
import pathlib
import selectors
import socket
import struct
import subprocess
import tempfile
import threading
import time
import unittest


SERVER = pathlib.Path(__file__).resolve().parents[1] / "server"
HEADER = struct.Struct("!HBBIII")
PUSH_TYPES = {0x10, 0x11, 0x13, 0x17}


def frame(kind, request_id, payload=""):
    data = payload.encode("ascii")
    return HEADER.pack(0x4155, 1, kind, request_id, len(data), 0) + data


class Peer:
    def __init__(self, port, receive_buffer=None):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.settimeout(6)
        if receive_buffer is not None:
            self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, receive_buffer)
        try:
            self.sock.connect(("127.0.0.1", port))
        except BaseException:
            self.sock.close()
            raise
        self.room = None
        self.session = None
        self.notifications = []

    def close(self):
        self.sock.close()

    def exact(self, length, deadline):
        data = bytearray()
        while len(data) < length:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError("frame receive deadline exceeded")
            self.sock.settimeout(remaining)
            chunk = self.sock.recv(length - len(data))
            if not chunk:
                raise EOFError("server closed the connection")
            data.extend(chunk)
        return bytes(data)

    def receive(self, timeout=6):
        deadline = time.monotonic() + timeout
        magic, version, kind, request_id, length, reserved = HEADER.unpack(
            self.exact(HEADER.size, deadline)
        )
        assert (magic, version, reserved) == (0x4155, 1, 0)
        assert length <= 4096
        payload = self.exact(length, deadline).decode("ascii") if length else ""
        if request_id == 0:
            assert kind in PUSH_TYPES, (kind, payload)
            assert self.room and payload.startswith(self.room + "|"), (
                "broadcast escaped room membership", self.room, payload
            )
            self.notifications.append((kind, payload))
        return kind, request_id, payload

    def response(self, request_id, expected_type):
        for _ in range(128):
            kind, actual_id, payload = self.receive()
            if actual_id == 0:
                continue
            assert (kind, actual_id) == (expected_type, request_id), (
                kind, actual_id, payload
            )
            return payload
        raise AssertionError("response hidden by too many notifications")

    def request(self, kind, request_id, payload, expected_type):
        self.sock.sendall(frame(kind, request_id, payload))
        return self.response(request_id, expected_type)

    def connect_session(self, name):
        response = self.request(0x01, 1, name, 0x02)
        assert response.startswith("OK|")
        self.session = response[3:]
        return self

    def join(self, room):
        assert self.request(0x09, 2, room, 0x0A) == "OK|" + room
        self.room = room
        assert self.response(2, 0x0E).startswith(room + "|")
        return self

    def event(self, expected_type, expected_payload):
        for _ in range(128):
            if (expected_type, expected_payload) in self.notifications:
                return
            kind, request_id, _ = self.receive()
            assert request_id == 0, (kind, request_id)
        raise AssertionError("expected event was not received")

    def snapshot(self, request_id=90):
        return self.request(0x1A, request_id, self.room, 0x1B).split("|")

    def wait_closed(self):
        for _ in range(128):
            try:
                _, request_id, payload = self.receive()
            except EOFError:
                return
            assert request_id == 0, (request_id, payload)
        raise AssertionError("expected EOF")


class RunningServer:
    def __init__(self, duration=30000):
        self.runtime = tempfile.TemporaryDirectory(prefix="auction-g9-")
        self.peers = []
        self.lock = threading.Lock()
        self.process = subprocess.Popen(
            [str(SERVER), "0", str(duration)], cwd=self.runtime.name,
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, text=True
        )
        try:
            with selectors.DefaultSelector() as ready:
                ready.register(self.process.stdout, selectors.EVENT_READ)
                assert ready.select(6), "server startup timed out"
            line = self.process.stdout.readline()
            assert "port " in line, "server did not start: " + line
            self.port = int(line.split("port ")[1].split(".")[0])
        except BaseException:
            self.close()
            raise

    def peer(self, name=None, receive_buffer=None):
        peer = Peer(self.port, receive_buffer)
        with self.lock:
            self.peers.append(peer)
        if name is not None:
            peer.connect_session(name)
        return peer

    def close(self):
        for peer in self.peers:
            peer.close()
        if self.process.poll() is None:
            self.process.terminate()
        try:
            self.process.wait(timeout=6)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.wait(timeout=6)
            raise AssertionError("server did not stop on SIGTERM")
        finally:
            self.process.stdout.close()
            errors = self.process.stderr.read()
            self.process.stderr.close()
            self.runtime.cleanup()
        assert self.process.returncode == 0, (self.process.returncode, errors)
        assert not errors, errors


class PollIntegrationTests(unittest.TestCase):
    def setUp(self):
        self.servers = []

    def tearDown(self):
        for server in self.servers:
            server.close()

    def start(self, duration=30000):
        server = RunningServer(duration)
        self.servers.append(server)
        return server

    def test_64_clients_two_full_rooms_and_slot_reuse(self):
        server = self.start()
        with concurrent.futures.ThreadPoolExecutor(max_workers=16) as pool:
            peers = list(pool.map(lambda i: server.peer("Participant%02d" % i),
                                  range(64)))
            self.assertEqual(len({peer.session.split("|")[0] for peer in peers}), 64)
            list(pool.map(lambda item: item[1].join("R001" if item[0] < 32 else "R002"),
                          enumerate(peers)))
        for peer in (peers[0], peers[32]):
            room_state = peer.request(0x0D, 3, peer.room, 0x0E)
            self.assertEqual(room_state.split("|")[-1], "32")
        excess = server.peer()
        try:
            self.assertEqual(excess.sock.recv(1), b"")
        except ConnectionResetError:
            pass
        old = peers[17]
        old.sock.shutdown(socket.SHUT_WR)
        old.wait_closed()
        old.close()
        replacement = server.peer()
        replacement.room = "R001"
        self.assertEqual(replacement.request(0x03, 5, old.session, 0x04),
                         "OK|" + old.session)
        self.assertEqual(replacement.request(0x18, 6, "", 0x19), "OK|R001")
        self.assertEqual(replacement.snapshot()[-1], "0")

    def test_4096_pipelined_requests_and_half_close(self):
        server = self.start()
        peer = server.peer("Pipeline")
        request_ids = range(100, 4196)
        peer.sock.sendall(b"".join(frame(0x05, request_id) for request_id in request_ids))
        peer.sock.shutdown(socket.SHUT_WR)
        for request_id in request_ids:
            self.assertIn("R001|Demo Room", peer.response(request_id, 0x06))
        self.assertEqual(peer.sock.recv(1), b"")

    def test_partial_and_invalid_frames_do_not_block_other_clients(self):
        server = self.start()
        stalled = server.peer()
        invalid = bytearray(frame(0x01, 1))
        invalid[0] = 0
        stalled.sock.sendall(invalid[:1])
        healthy = server.peer("Healthy")
        self.assertIn("R002|Practice Room", healthy.request(0x05, 10, "", 0x06))
        stalled.sock.sendall(invalid[1:])
        self.assertEqual(stalled.sock.recv(1), b"")
        fragmented = server.peer()
        valid = frame(0x01, 11, "Fragmented")
        fragmented.sock.sendall(valid[:7])
        self.assertEqual(healthy.request(0x18, 12, "", 0x19), "OK|-1")
        fragmented.sock.sendall(valid[7:])
        self.assertTrue(fragmented.response(11, 0x02).startswith("OK|"))

    def test_simultaneous_equal_bids_have_one_winner_per_room(self):
        server = self.start()
        peers = [server.peer("Bidder%02d" % index).join(
            "R001" if index < 6 else "R002") for index in range(12)]
        barrier = threading.Barrier(12)

        def bid(peer):
            barrier.wait(timeout=6)
            return peer.request(0x15, 20, peer.room + "|A001|100000", 0x16)

        with concurrent.futures.ThreadPoolExecutor(max_workers=12) as pool:
            responses = list(pool.map(bid, peers))
        for begin in (0, 6):
            group = responses[begin:begin + 6]
            winners = [offset for offset, response in enumerate(group)
                       if response.startswith("OK|")]
            self.assertEqual(len(winners), 1)
            self.assertEqual(group.count("FAIL|PRICE_TOO_LOW|110000"), 5)
            leader = peers[begin + winners[0]].session.split("|")[0]
            for peer in peers[begin:begin + 6]:
                snapshot = peer.snapshot()
                self.assertEqual((snapshot[3], snapshot[4], snapshot[-1]),
                                 ("100000", leader, "1"))

    def test_slow_reader_does_not_stop_other_rooms_or_timer(self):
        server = self.start(2000)
        slow = server.peer("SlowReader", receive_buffer=1024).join("R001")
        bidder = server.peer("Bidder").join("R001")
        observer = server.peer("Observer").join("R002")
        self.assertEqual(bidder.request(0x15, 20, "R001|A001|100000", 0x16),
                         "OK|R001|100000")
        # More responses than the app output queue, and a deliberately tiny
        # peer receive window. Never read responses from this peer afterwards.
        slow.sock.sendall(b"".join(frame(0x05, request_id)
                                   for request_id in range(100, 65636)))
        self.assertEqual(observer.request(0x18, 21, "", 0x19), "OK|R002")
        self.assertEqual(observer.snapshot()[2], "RUNNING")
        leader = bidder.session.split("|")[0]
        bidder.event(0x13, "R001|A001|SOLD|" + leader + "|100000")
        observer.event(0x13, "R002|A001|NO_BID")
        self.assertEqual(bidder.request(0x15, 22, "R001|A001|110000", 0x16),
                         "FAIL|AUCTION_NOT_ACTIVE")

    def test_leader_disconnect_keep_bid_or_allow_higher_bid(self):
        server = self.start(2000)
        alice = server.peer("Alice").join("R001")
        bob = server.peer("Bob").join("R001")
        carol = server.peer("Carol").join("R002")
        dave = server.peer("Dave").join("R002")
        self.assertEqual(alice.request(0x15, 20, "R001|A001|100000", 0x16),
                         "OK|R001|100000")
        self.assertEqual(carol.request(0x15, 21, "R002|A001|100000", 0x16),
                         "OK|R002|100000")
        alice.close()
        carol.close()
        self.assertEqual(bob.request(0x15, 22, "R001|A001|110000", 0x16),
                         "OK|R001|110000")
        bob_id = bob.session.split("|")[0]
        carol_id = carol.session.split("|")[0]
        bob.event(0x13, "R001|A001|SOLD|" + bob_id + "|110000")
        dave.event(0x13, "R002|A001|SOLD|" + carol_id + "|100000")
        replacement = server.peer()
        replacement.room = "R002"
        self.assertEqual(replacement.request(0x03, 30, carol.session, 0x04),
                         "OK|" + carol.session)
        snapshot = replacement.snapshot()
        self.assertEqual((snapshot[2], snapshot[3], snapshot[4], snapshot[5]),
                         ("ENDED", "100000", carol_id, "0"))

    def test_takeover_and_connection_churn_keep_socket_identity(self):
        server = self.start()
        original = server.peer("Original").join("R001")
        other = server.peer("Other").join("R002")
        for index in range(32):
            transient = server.peer()
            transient.sock.sendall(b"bad")
            transient.close()
            self.assertEqual(other.request(0x18, 100 + index, "", 0x19), "OK|R002")
        replacement = server.peer()
        replacement.room = "R001"
        self.assertEqual(replacement.request(0x03, 200, original.session, 0x04),
                         "OK|" + original.session)
        self.assertEqual(replacement.request(0x18, 201, "", 0x19), "OK|R001")
        # A notification already delivered to the old socket before takeover
        # may precede EOF; it must not be mistaken for an active new session.
        original.wait_closed()
        original.close()
        self.assertEqual(replacement.request(0x18, 202, "", 0x19), "OK|R001")
        self.assertEqual(other.request(0x18, 203, "", 0x19), "OK|R002")


if __name__ == "__main__":
    unittest.main(verbosity=2)
