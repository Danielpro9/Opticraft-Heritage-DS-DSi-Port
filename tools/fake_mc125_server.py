#!/usr/bin/env python3
"""A fake Minecraft 1.2.5 (protocol 29) server for testing the DSi's network path.

Run it on a PC on the same Wi-Fi/LAN as the console:

    python3 fake_mc125_server.py            # listens on port 25565
    python3 fake_mc125_server.py 25570      # another port

In the game add the server as <PC's LAN IP>:<port> (ipconfig / ifconfig / ip a shows
the IP). The script prints every byte the console sends, in hex, and answers:

  * 0xFE (list ping)      -> a kick packet "Fake 1.2.5 server§0§20"
  * 0x02 (handshake)      -> 0x02 "-" (an offline-mode server, like a real one)
  * 0x01 (login)          -> a kick packet "DS login received OK" (shown on the DS)

If the PC's window shows the bytes and the DS shows that message, both directions of
the DSi's Wi-Fi work, and a failing public server is that server's doing.
"""
import socket
import struct
import sys
import threading


def read_exact(conn, n):
    data = b""
    while len(data) < n:
        chunk = conn.recv(n - len(data))
        if not chunk:
            raise EOFError
        data += chunk
    return data


def read_string(conn):
    (length,) = struct.unpack(">H", read_exact(conn, 2))
    raw = read_exact(conn, length * 2)
    return raw.decode("utf-16-be", "replace"), struct.pack(">H", length) + raw


def pack_string(text):
    return struct.pack(">H", len(text)) + text.encode("utf-16-be")


def kick(conn, text):
    conn.sendall(b"\xff" + pack_string(text))


def serve(conn, addr):
    print(f"[{addr[0]}] connected")
    try:
        while True:
            packet_id = read_exact(conn, 1)[0]
            print(f"[{addr[0]}] packet id 0x{packet_id:02x}")
            if packet_id == 0xFE:
                try:
                    conn.settimeout(0.3)
                    extra = conn.recv(8)
                    if extra:
                        print(f"[{addr[0]}]   extra bytes after the ping: {extra.hex(' ')}")
                except socket.timeout:
                    pass
                conn.settimeout(None)
                kick(conn, "Fake 1.2.5 server§0§20")
                print(f"[{addr[0]}]   answered the ping")
                return
            if packet_id == 0x02:
                name, _ = read_string(conn)
                print(f"[{addr[0]}]   handshake: {name!r} (the DS sends the player name only)")
                conn.sendall(b"\x02" + pack_string("-"))
                print(f"[{addr[0]}]   replied 0x02 '-'")
            elif packet_id == 0x01:
                (protocol,) = struct.unpack(">i", read_exact(conn, 4))
                name, _ = read_string(conn)
                level_type, _ = read_string(conn)
                mode, dimension = struct.unpack(">ii", read_exact(conn, 8))
                difficulty, height, max_players = read_exact(conn, 3)
                print(
                    f"[{addr[0]}]   LOGIN protocol={protocol} name={name!r} levelType={level_type!r} "
                    f"mode={mode} dimension={dimension} difficulty={difficulty} height={height} max={max_players}"
                )
                kick(conn, "DS login received OK")
                print(f"[{addr[0]}]   sent a kick with the text 'DS login received OK' -- it should show on the DS")
                return
            else:
                rest = conn.recv(64)
                print(f"[{addr[0]}]   unknown packet, next bytes: {rest.hex(' ')}")
                return
    except EOFError:
        print(f"[{addr[0]}] closed by the client")
    finally:
        conn.close()


def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 25565
    server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    server.bind(("0.0.0.0", port))
    server.listen(5)
    print(f"fake 1.2.5 server on port {port} -- add <this PC's LAN IP>:{port} in the game")
    while True:
        conn, addr = server.accept()
        threading.Thread(target=serve, args=(conn, addr), daemon=True).start()


if __name__ == "__main__":
    main()
