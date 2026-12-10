#!/usr/bin/env python3
"""OptiCraft test server: a small Minecraft Java 1.2.5 (protocol 29) server.

Made for the OptiCraft ports (DSi/DS, 3DS, Wii, PS2, PC): it speaks exactly the
pre-Netty 1.2.5 protocol they speak, generates terrain on the fly (hills, sea,
sand, a few trees), streams it to the players a couple of chunks at a time, and
lets them walk, build, break blocks and chat. Standard library only.

    python3 opticraft_server.py                # port 25565, creative, view radius 3
    python3 opticraft_server.py --port 25570 --radius 2 --survival --seed 42
    python3 opticraft_server.py --world mundo.json   # keep the edited blocks
    python3 opticraft_server.py --selftest           # runs a built-in client against it

On the console, in the game: Multiplayer -> Online -> add server -> the address this
script prints ("on the DSi use: 192.168.x.x:25565"). The console and the PC must be
on the same Wi-Fi/router. NOT 127.0.0.1/localhost (that is the console itself), and
NOT 172.x addresses of WSL/Docker/Hyper-V virtual adapters.

Commands typed in this window:  help, list, say <text>, time <ticks>, stop
"""
import argparse
import json
import math
import socket
import struct
import sys
import threading
import time
import zlib

PROTOCOL = 29
HEIGHT = 128
SEA = 62

# Items whose slot carries the trailing NBT length short (damageable: tools,
# swords, hoes, armour, bow, flint and steel, fishing rod, shears).
NBT_ITEMS = (
    set(range(256, 260)) | {261} | set(range(267, 280)) | set(range(283, 287)) |
    set(range(290, 295)) | set(range(298, 318)) | {346, 359}
)

AIR, STONE, GRASS, DIRT, BEDROCK, WATER, SAND, GRAVEL, LOG, LEAVES = 0, 1, 2, 3, 7, 9, 12, 13, 17, 18
NON_BLOCKING_LIGHT = {AIR, LEAVES}


# ----------------------------------------------------------------------------- terrain
def _hash(ix, iz, seed):
    h = (ix * 374761393 + iz * 668265263 + seed * 1442695040888963407) & 0xFFFFFFFFFFFFFFFF
    h = (h ^ (h >> 13)) * 1274126177 & 0xFFFFFFFFFFFFFFFF
    h ^= h >> 16
    return (h & 0xFFFFFF) / float(0x1000000)


def _vnoise(x, z, seed):
    ix, iz = math.floor(x), math.floor(z)
    fx, fz = x - ix, z - iz
    fx = fx * fx * (3 - 2 * fx)
    fz = fz * fz * (3 - 2 * fz)
    a = _hash(ix, iz, seed)
    b = _hash(ix + 1, iz, seed)
    c = _hash(ix, iz + 1, seed)
    d = _hash(ix + 1, iz + 1, seed)
    return (a * (1 - fx) + b * fx) * (1 - fz) + (c * (1 - fx) + d * fx) * fz


def surface_height(x, z, seed):
    big = _vnoise(x / 110.0, z / 110.0, seed) - 0.5
    mid = _vnoise(x / 40.0, z / 40.0, seed + 1) - 0.5
    small = _vnoise(x / 14.0, z / 14.0, seed + 2) - 0.5
    h = SEA + 3 + big * 46 + mid * 16 + small * 4
    return max(8, min(HEIGHT - 8, int(h)))


class World:
    def __init__(self, seed, path=None):
        self.seed = seed
        self.path = path
        self.chunks = {}      # (cx, cz) -> bytearray(16 * 128 * 16), index y << 8 | z << 4 | x
        self.edits = {}       # (cx, cz) -> {(lx, y, lz): block}
        self.lock = threading.RLock()
        if path:
            try:
                with open(path) as f:
                    data = json.load(f)
                self.seed = data.get("seed", seed)
                for key, blocks in data.get("edits", {}).items():
                    cx, cz = map(int, key.split(","))
                    self.edits[(cx, cz)] = {tuple(map(int, k.split(","))): v for k, v in blocks.items()}
                print(f"world loaded from {path}: {len(self.edits)} edited chunks")
            except FileNotFoundError:
                pass
            except Exception as exc:  # a broken file must not stop the server
                print(f"could not read {path}: {exc}")

    def save(self):
        if not self.path:
            return
        with self.lock:
            data = {"seed": self.seed, "edits": {
                f"{cx},{cz}": {f"{x},{y},{z}": b for (x, y, z), b in blocks.items()}
                for (cx, cz), blocks in self.edits.items()}}
        with open(self.path, "w") as f:
            json.dump(data, f)

    def _generate(self, cx, cz):
        blocks = bytearray(16 * HEIGHT * 16)
        seed = self.seed
        heights = [[surface_height(cx * 16 + x, cz * 16 + z, seed) for x in range(16)] for z in range(16)]
        for z in range(16):
            for x in range(16):
                h = heights[z][x]
                sandy = h <= SEA + 1
                for y in range(h + 1):
                    if y == 0:
                        b = BEDROCK
                    elif y < h - 3:
                        b = STONE
                    elif y < h:
                        b = SAND if sandy else DIRT
                    else:
                        b = SAND if sandy else GRASS
                    blocks[(y << 8) | (z << 4) | x] = b
                for y in range(h + 1, SEA + 1):
                    blocks[(y << 8) | (z << 4) | x] = WATER
        # a few trees on grass, away from the chunk edge so each one stays in its chunk
        for z in range(3, 13):
            for x in range(3, 13):
                h = heights[z][x]
                if h <= SEA + 1 or _hash(cx * 16 + x, cz * 16 + z, seed + 99) < 0.985:
                    continue
                trunk = 4 + int(_hash(cx * 16 + x, cz * 16 + z, seed + 7) * 3)
                top = h + trunk
                for y in range(h + 1, top + 1):
                    blocks[(y << 8) | (z << 4) | x] = LOG
                for ly in range(top - 2, top + 2):
                    radius = 2 if ly < top else 1
                    for dz in range(-radius, radius + 1):
                        for dx in range(-radius, radius + 1):
                            if abs(dx) == radius and abs(dz) == radius and ly < top and _hash(x + dx, z + dz, ly) < 0.5:
                                continue
                            idx = (ly << 8) | ((z + dz) << 4) | (x + dx)
                            if blocks[idx] == AIR:
                                blocks[idx] = LEAVES
        for (lx, y, lz), b in self.edits.get((cx, cz), {}).items():
            blocks[(y << 8) | (lz << 4) | lx] = b
        return blocks

    def chunk(self, cx, cz):
        with self.lock:
            blocks = self.chunks.get((cx, cz))
            if blocks is None:
                blocks = self.chunks[(cx, cz)] = self._generate(cx, cz)
            return blocks

    def get(self, x, y, z):
        if y < 0 or y >= HEIGHT:
            return AIR
        return self.chunk(x >> 4, z >> 4)[(y << 8) | ((z & 15) << 4) | (x & 15)]

    def set(self, x, y, z, block):
        if y < 0 or y >= HEIGHT:
            return False
        with self.lock:
            self.chunk(x >> 4, z >> 4)[(y << 8) | ((z & 15) << 4) | (x & 15)] = block
            self.edits.setdefault((x >> 4, z >> 4), {})[(x & 15, y, z & 15)] = block
        return True

    def spawn(self):
        # the nearest dry land to the origin, looking outwards in rings
        for ring in range(0, 60):
            r = ring * 8
            for dx in range(-r, r + 1, 8):
                for dz in range(-r, r + 1, 8):
                    if max(abs(dx), abs(dz)) != r:
                        continue
                    h = surface_height(8 + dx, 8 + dz, self.seed)
                    if h >= SEA + 3:
                        return 8 + dx, h + 1, 8 + dz
        return 8, max(SEA + 2, surface_height(8, 8, self.seed)) + 1, 8

    def chunk_packet(self, cx, cz):
        """The 0x33 payload: zlib of [blocks][meta][blocklight][skylight][biomes]."""
        blocks = self.chunk(cx, cz)
        top = 0
        for y in range(HEIGHT - 1, -1, -1):
            if any(blocks[(y << 8):((y + 1) << 8)]):
                top = y
                break
        sections = top // 16 + 1
        sky = bytearray(sections * 16 * 256 // 2)
        for z in range(16):
            for x in range(16):
                light = 15
                for y in range(sections * 16 - 1, -1, -1):
                    b = blocks[(y << 8) | (z << 4) | x]
                    if b == WATER:
                        light = max(0, light - 3)
                    elif b == LEAVES:
                        light = max(0, light - 1)
                    elif b != AIR:
                        light = 0
                    index = (y << 8) | (z << 4) | x
                    if index & 1:
                        sky[index >> 1] |= light << 4
                    else:
                        sky[index >> 1] |= light
        count = sections * 4096
        raw = (bytes(blocks[:count]) + bytes(sections * 2048) + bytes(sections * 2048) +
               bytes(sky) + bytes([1]) * 256)
        return struct.pack(">iiBHHii", cx, cz, 1, (1 << sections) - 1, 0, 0, 0), zlib.compress(raw, 6)


# ----------------------------------------------------------------------------- wire helpers
def pack_string(text):
    return struct.pack(">H", len(text)) + text.encode("utf-16-be")


def pack_chunk(world, cx, cz):
    head, body = world.chunk_packet(cx, cz)
    head = head[:13] + struct.pack(">ii", len(body), 0)
    return b"\x33" + head + body


class Reader:
    def __init__(self, conn):
        self.conn = conn

    def read(self, n):
        data = b""
        while len(data) < n:
            chunk = self.conn.recv(n - len(data))
            if not chunk:
                raise EOFError
            data += chunk
        return data

    def u8(self): return self.read(1)[0]
    def i8(self): return struct.unpack(">b", self.read(1))[0]
    def i16(self): return struct.unpack(">h", self.read(2))[0]
    def i32(self): return struct.unpack(">i", self.read(4))[0]
    def f32(self): return struct.unpack(">f", self.read(4))[0]
    def f64(self): return struct.unpack(">d", self.read(8))[0]

    def string(self):
        length = struct.unpack(">H", self.read(2))[0]
        return self.read(length * 2).decode("utf-16-be", "replace")

    def slot(self):
        item = self.i16()
        if item < 0:
            return None
        count = self.i8()
        damage = self.i16()
        if item in NBT_ITEMS:
            length = self.i16()
            if length >= 0:
                self.read(length)
        return item, count, damage


# ----------------------------------------------------------------------------- server
class Player:
    def __init__(self, server, conn, addr, eid):
        self.server, self.conn, self.addr, self.eid = server, conn, addr, eid
        self.name = "?"
        self.x = self.y = self.z = 0.0
        self.yaw = self.pitch = 0.0
        self.held = None
        self.sent = set()
        self.alive = True
        self.wlock = threading.Lock()

    def send(self, data):
        with self.wlock:
            try:
                self.conn.sendall(data)
            except OSError:
                self.alive = False

    def kick(self, text):
        self.send(b"\xff" + pack_string(text))
        self.alive = False


class Server:
    def __init__(self, args):
        self.args = args
        self.world = World(args.seed, args.world)
        self.players = []
        self.lock = threading.Lock()
        self.next_eid = 1
        self.world_time = 6000
        self.running = True

    # -- broadcasting
    def others(self, player):
        with self.lock:
            return [p for p in self.players if p is not player and p.name != "?"]

    def broadcast(self, data, skip=None):
        for p in list(self.players):
            if p is not skip and p.name != "?":
                p.send(data)

    def chat(self, text, skip=None):
        print(text)
        self.broadcast(b"\x03" + pack_string(text[:119]), skip)

    # -- one connection
    def handle(self, conn, addr):
        conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        with self.lock:
            player = Player(self, conn, addr, self.next_eid)
            self.next_eid += 1
            self.players.append(player)
        reader = Reader(conn)
        try:
            self.loop(player, reader)
        except (EOFError, ConnectionError, OSError, struct.error):
            pass
        finally:
            player.alive = False
            with self.lock:
                if player in self.players:
                    self.players.remove(player)
            if player.name != "?":
                self.broadcast(b"\x1d" + struct.pack(">i", player.eid))
                self.chat(f"{player.name} left the game")
            try:
                conn.close()
            except OSError:
                pass

    def loop(self, player, r):
        while True:
            packet = r.u8()
            if packet == 0xFE:                       # server list ping
                try:
                    player.conn.settimeout(0.2)
                    player.conn.recv(8)
                except (socket.timeout, OSError):
                    pass
                player.conn.settimeout(None)
                text = f"OptiCraft test server§{len(self.players) - 1}§{self.args.max_players}"
                player.kick(text)
                return
            if packet == 0x02:                       # handshake: "name" (or "name;host:port")
                name = r.string().split(";")[0][:16] or "Player"
                player.name = "?"
                player.pending_name = name
                player.send(b"\x02" + pack_string("-"))
            elif packet == 0x01:                     # login
                protocol = r.i32()
                name = r.string()
                r.string()
                r.i32(); r.i32(); r.read(3)
                if protocol != PROTOCOL:
                    player.kick(f"Outdated client: protocol {protocol}, this server speaks {PROTOCOL} (1.2.5)")
                    return
                player.name = name[:16] or getattr(player, "pending_name", "Player")
                self.join(player)
            elif packet == 0x00:
                r.i32()
            elif packet == 0x03:
                message = r.string()
                if message.startswith("/"):
                    self.command(player, message[1:])
                else:
                    self.chat(f"<{player.name}> {message}")
            elif packet == 0x07:
                r.i32(); r.i32(); r.i8()
            elif packet == 0x09:
                r.i32(); r.i8(); r.i8(); r.i16(); r.string()
            elif packet == 0x0A:
                r.u8()
            elif packet == 0x0B:
                x, y, stance, z = r.f64(), r.f64(), r.f64(), r.f64()
                r.u8()
                self.moved(player, x, y, z)
            elif packet == 0x0C:
                player.yaw, player.pitch = r.f32(), r.f32()
                r.u8()
            elif packet == 0x0D:
                x, y, stance, z = r.f64(), r.f64(), r.f64(), r.f64()
                player.yaw, player.pitch = r.f32(), r.f32()
                r.u8()
                self.moved(player, x, y, z)
            elif packet == 0x0E:
                status, x, y, z, face = r.u8(), r.i32(), r.u8(), r.i32(), r.u8()
                creative = not self.args.survival
                if (creative and status == 0) or status == 2:
                    if self.world.get(x, y, z) not in (AIR, BEDROCK):
                        self.world.set(x, y, z, AIR)
                        self.broadcast(b"\x35" + struct.pack(">iBiBB", x, y, z, 0, 0))
            elif packet == 0x0F:
                x, y, z, face = r.i32(), r.u8(), r.i32(), r.u8()
                stack = r.slot()
                if stack and 0 < stack[0] < 256 and face != 255 and not (x == -1 and y == 255):
                    dx, dy, dz = ((0, -1, 0), (0, 1, 0), (0, 0, -1), (0, 0, 1), (-1, 0, 0), (1, 0, 0))[min(face, 5)]
                    tx, ty, tz = x + dx, y + dy, z + dz
                    if self.world.get(tx, ty, tz) in (AIR, WATER):
                        self.world.set(tx, ty, tz, stack[0])
                        self.broadcast(b"\x35" + struct.pack(">iBiBB", tx, ty, tz, stack[0], stack[2] & 15))
            elif packet == 0x10:
                r.i16()
            elif packet == 0x12:
                eid, animation = r.i32(), r.i8()
                self.broadcast(b"\x12" + struct.pack(">ib", player.eid, animation), player)
            elif packet == 0x13:
                r.i32(); r.i8()
            elif packet == 0x65:
                r.i8()
            elif packet == 0x66:
                r.i8(); r.i16(); r.i8(); r.i16(); r.u8(); r.slot()
            elif packet == 0x6A:
                r.i8(); r.i16(); r.u8()
            elif packet == 0x6B:
                r.i16(); r.slot()
            elif packet == 0x6C:
                r.i8(); r.i8()
            elif packet == 0x82:
                r.i32(); r.i16(); r.i32()
                for _ in range(4):
                    r.string()
            elif packet == 0xCA:
                r.read(4)
            elif packet == 0xFA:
                r.string()
                length = r.i16()
                if length > 0:
                    r.read(length)
            elif packet == 0xFF:
                r.string()
                return
            else:
                print(f"[{player.addr[0]}] unknown packet 0x{packet:02x}: closing")
                player.kick(f"Unknown packet 0x{packet:02x}")
                return

    # -- game logic
    def join(self, player):
        sx, sy, sz = self.world.spawn()
        mode = 0 if self.args.survival else 1
        player.x, player.y, player.z = sx + 0.5, float(sy), sz + 0.5
        send = player.send
        send(b"\x01" + struct.pack(">i", player.eid) + pack_string("") + pack_string("DEFAULT") +
             struct.pack(">iibBB", mode, 0, 1, HEIGHT, self.args.max_players))
        send(b"\x06" + struct.pack(">iii", sx, sy, sz))
        send(b"\x04" + struct.pack(">q", self.world_time))
        send(b"\x08" + struct.pack(">hhf", 20, 20, 5.0))
        send(b"\x0d" + struct.pack(">ddddffB", player.x, player.y + 1.62, player.y, player.z, 0.0, 0.0, 0))
        self.chat(f"{player.name} joined the game ({player.addr[0]})")
        send(b"\x03" + pack_string("§aOptiCraft test server -- welcome!")[:])
        # the others, to the new player, and the new player, to the others
        for other in self.others(player):
            send(self.spawn_packet(other))
        self.broadcast(self.spawn_packet(player), player)
        threading.Thread(target=self.stream, args=(player,), daemon=True).start()

    @staticmethod
    def fixed(v):
        return int(v * 32)

    @staticmethod
    def angle(degrees):
        return ((int(degrees * 256 / 360) & 255) + 128) % 256 - 128

    def spawn_packet(self, p):
        return (b"\x14" + struct.pack(">i", p.eid) + pack_string(p.name) +
                struct.pack(">iiibbh", self.fixed(p.x), self.fixed(p.y), self.fixed(p.z),
                            self.angle(p.yaw), 0, 0))

    def moved(self, player, x, y, z):
        player.x, player.y, player.z = x, y, z
        yaw = self.angle(player.yaw)
        pitch = max(-64, min(63, int(player.pitch * 256 / 360)))
        for other in self.others(player):
            other.send(b"\x22" + struct.pack(">iiiibb", player.eid, self.fixed(x), self.fixed(y), self.fixed(z), yaw, pitch))
            other.send(b"\x23" + struct.pack(">ib", player.eid, yaw))

    def stream(self, player):
        """Sends the chunks around the player a couple at a time, and the keep-alives."""
        radius = self.args.radius
        last_keep = last_time = time.time()
        while player.alive and self.running:
            pcx, pcz = math.floor(player.x) >> 4, math.floor(player.z) >> 4
            wanted = sorted(((cx, cz) for cx in range(pcx - radius, pcx + radius + 1)
                             for cz in range(pcz - radius, pcz + radius + 1)
                             if (cx, cz) not in player.sent),
                            key=lambda c: (c[0] - pcx) ** 2 + (c[1] - pcz) ** 2)
            for cx, cz in wanted[:self.args.per_tick]:
                player.send(b"\x32" + struct.pack(">iiB", cx, cz, 1))
                player.send(pack_chunk(self.world, cx, cz))
                player.sent.add((cx, cz))
            for cx, cz in [c for c in player.sent if abs(c[0] - pcx) > radius + 1 or abs(c[1] - pcz) > radius + 1]:
                player.send(b"\x32" + struct.pack(">iiB", cx, cz, 0))
                player.sent.discard((cx, cz))
            now = time.time()
            if now - last_keep > 5:
                player.send(b"\x00" + struct.pack(">i", int(now) & 0x7FFFFFFF))
                last_keep = now
            if now - last_time > 10:
                self.world_time += 200
                player.send(b"\x04" + struct.pack(">q", self.world_time))
                last_time = now
            time.sleep(0.05 if wanted else 0.25)

    def command(self, player, text):
        word = text.split()[0] if text.split() else ""
        if word == "list":
            names = ", ".join(p.name for p in self.players if p.name != "?")
            player.send(b"\x03" + pack_string(f"Online: {names}"[:119]))
        elif word == "spawn":
            sx, sy, sz = self.world.spawn()
            player.send(b"\x0d" + struct.pack(">ddddffB", sx + 0.5, sy + 1.62, float(sy), sz + 0.5, 0.0, 0.0, 0))
        else:
            player.send(b"\x03" + pack_string("Commands: /list /spawn"))

    def console(self):
        try:
            for line in sys.stdin:
                line = line.strip()
                if line in ("stop", "exit", "quit"):
                    break
                if line == "list":
                    print("online:", [p.name for p in self.players if p.name != "?"])
                elif line.startswith("say "):
                    self.chat(f"[Server] {line[4:]}")
                elif line.startswith("time "):
                    try:
                        self.world_time = int(line[5:])
                        self.broadcast(b"\x04" + struct.pack(">q", self.world_time))
                    except ValueError:
                        print("time <number>")
                else:
                    print("commands: help, list, say <text>, time <ticks>, stop")
        except (EOFError, KeyboardInterrupt):
            pass
        self.running = False

    def serve(self):
        listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        listener.bind(("0.0.0.0", self.args.port))
        listener.listen(8)
        listener.settimeout(0.5)
        self.port = listener.getsockname()[1]
        print_addresses(self.port)
        threading.Thread(target=self.console, daemon=True).start()
        last_save = time.time()
        try:
            while self.running:
                try:
                    conn, addr = listener.accept()
                except socket.timeout:
                    if time.time() - last_save > 60:
                        self.world.save()
                        last_save = time.time()
                    continue
                print(f"connection from {addr[0]}")
                threading.Thread(target=self.handle, args=(conn, addr), daemon=True).start()
        except KeyboardInterrupt:
            pass
        finally:
            self.running = False
            self.world.save()
            for p in list(self.players):
                p.kick("Server closed")
            listener.close()
            print("server stopped")


def local_addresses():
    found = []
    try:
        for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
            ip = info[4][0]
            if ip not in found and not ip.startswith("127."):
                found.append(ip)
    except OSError:
        pass
    try:
        probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        probe.connect(("192.0.2.1", 9))  # no packet is sent: it only picks the route's interface
        ip = probe.getsockname()[0]
        probe.close()
        if ip not in found:
            found.insert(0, ip)
    except OSError:
        pass
    return found


def print_addresses(port):
    print(f"OptiCraft test server (Minecraft 1.2.5, protocol {PROTOCOL}) listening on port {port}")
    addresses = local_addresses()
    good = [a for a in addresses if a.startswith(("192.168.", "10."))]
    for ip in addresses:
        mark = "  <-- the one to try" if ip == (good[0] if good else addresses[0]) else ""
        virtual = "  (probably a virtual adapter: WSL/Docker/VM; the console cannot reach it)" if ip.startswith("172.") else ""
        print(f"  on the DSi use: {ip}:{port}{mark}{virtual}")
    print("  The DSi's own IP is shown top-left on its server list (green); the PC's must start with the")
    print("  same first three numbers. Allow Python in the firewall if Windows asks. Type 'stop' to quit.")


# ----------------------------------------------------------------------------- self test
def selftest():
    class Args:
        port, radius, per_tick, max_players, survival, seed, world = 0, 1, 4, 8, False, 7, None
    server = Server(Args)
    listener_thread = threading.Thread(target=lambda: None)
    ready = threading.Event()

    def run():
        listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        listener.bind(("127.0.0.1", 0))
        listener.listen(2)
        server.port = listener.getsockname()[1]
        ready.set()
        for _ in range(2):
            conn, addr = listener.accept()
            threading.Thread(target=server.handle, args=(conn, addr), daemon=True).start()
    threading.Thread(target=run, daemon=True).start()
    ready.wait()

    ok = True

    def check(cond, text):
        nonlocal ok
        print(("PASS " if cond else "FAIL ") + text)
        ok = ok and cond

    # ping
    c = socket.create_connection(("127.0.0.1", server.port))
    c.sendall(b"\xfe\x01")
    reply = c.recv(256)
    check(reply[:1] == b"\xff", "list ping answered with a kick packet")
    c.close()

    c = socket.create_connection(("127.0.0.1", server.port))
    c.settimeout(5)
    r = Reader(c)
    c.sendall(b"\x02" + pack_string("Daniel3ds017"))
    check(r.u8() == 0x02 and r.string() == "-", "handshake answered with the offline key")
    c.sendall(b"\x01" + struct.pack(">i", PROTOCOL) + pack_string("Daniel3ds017") + pack_string("") +
              struct.pack(">iibbb", 0, 0, 0, 0, 0))
    check(r.u8() == 0x01, "login answered with a login packet")
    eid = r.i32(); r.string(); level = r.string(); mode, dim = r.i32(), r.i32(); r.read(3)
    check(level == "DEFAULT" and mode == 1, f"login: level type {level!r}, mode {mode}")
    chunks, spawn, position = 0, None, None
    deadline = time.time() + 8
    while time.time() < deadline and chunks < 9:
        p = r.u8()
        if p == 0x06: spawn = (r.i32(), r.i32(), r.i32())
        elif p == 0x04: r.read(8)
        elif p == 0x08: r.read(8)
        elif p == 0x0D: position = struct.unpack(">ddddffB", r.read(8 * 4 + 9))
        elif p == 0x03: r.string()
        elif p == 0x32: r.read(9)
        elif p == 0x33:
            cx, cz, ground, primary, add, size, unused = struct.unpack(">iiBHHii", r.read(21))
            data = zlib.decompress(r.read(size))
            sections = bin(primary).count("1")
            expected = sections * (4096 + 2048 * 3) + 256
            if len(data) != expected:
                check(False, f"chunk {cx},{cz}: {len(data)} bytes, expected {expected}")
            chunks += 1
        elif p == 0x14: r.i32(); r.string(); r.read(12 + 2 + 2)
        elif p == 0x00: r.i32()
        else:
            check(False, f"unexpected packet 0x{p:02x}")
            break
    check(chunks == 9, f"9 chunks streamed and inflated with the right sizes ({chunks})")
    check(spawn is not None and position is not None, f"spawn {spawn}, position {position[:4] if position else None}")

    # a block dig and a place come back as block changes
    sx, sy, sz = spawn
    c.sendall(b"\x0e" + struct.pack(">BiBiB", 0, sx, sy - 1, sz, 1))
    deadline = time.time() + 3
    got = None
    while time.time() < deadline:
        p = r.u8()
        if p == 0x35:
            got = struct.unpack(">iBiBB", r.read(11)); break
        elif p == 0x00: r.i32()
        elif p in (0x32,): r.read(9)
        elif p == 0x33:
            cx, cz, ground, primary, add, size, unused = struct.unpack(">iiBHHii", r.read(21)); r.read(size)
        elif p == 0x04: r.read(8)
    check(got is not None and got[3] == 0, f"dig answered with a block change {got}")
    c.sendall(b"\x0f" + struct.pack(">iBiB", sx, sy - 2, sz, 1) + struct.pack(">hbh", 4, 1, 0))
    got = None
    deadline = time.time() + 3
    while time.time() < deadline:
        p = r.u8()
        if p == 0x35:
            got = struct.unpack(">iBiBB", r.read(11)); break
        elif p == 0x00: r.i32()
        elif p == 0x04: r.read(8)
        elif p == 0x32: r.read(9)
        elif p == 0x33:
            cx, cz, ground, primary, add, size, unused = struct.unpack(">iiBHHii", r.read(21)); r.read(size)
    check(got is not None and got[3] == 4, f"place (cobblestone) answered with a block change {got}")
    # a slot with the NBT short (iron pickaxe, no tag) must not desync the stream
    c.sendall(b"\x0f" + struct.pack(">iBiB", sx, sy - 2, sz, 1) + struct.pack(">hbhh", 257, 1, 0, -1) + b"\x03" + pack_string("hi"))
    got = None
    deadline = time.time() + 3
    while time.time() < deadline:
        p = r.u8()
        if p == 0x03:
            got = r.string(); break
        elif p == 0x00: r.i32()
        elif p == 0x04: r.read(8)
        elif p == 0x32: r.read(9)
        elif p == 0x35: r.read(11)
    check(got == "<Daniel3ds017> hi", f"chat after an NBT slot stayed in sync: {got!r}")
    c.close()
    server.running = False
    print("SELFTEST " + ("PASSED" if ok else "FAILED"))
    return 0 if ok else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", type=int, default=25565)
    parser.add_argument("--radius", type=int, default=3, help="chunks sent around each player (default 3)")
    parser.add_argument("--per-tick", type=int, default=2, dest="per_tick", help="chunks sent per 50 ms (default 2)")
    parser.add_argument("--max-players", type=int, default=8, dest="max_players")
    parser.add_argument("--survival", action="store_true", help="survival instead of creative")
    parser.add_argument("--seed", type=int, default=1234)
    parser.add_argument("--world", help="a .json file where the edited blocks are kept")
    parser.add_argument("--selftest", action="store_true", help="run a built-in client against the server and exit")
    args = parser.parse_args()
    if args.selftest:
        sys.exit(selftest())
    Server(args).serve()


if __name__ == "__main__":
    main()
