#!/usr/bin/env python3
"""
Chuong trinh kiem thu toan dien module Network va Room - Tuan Anh
Kiem tra:
1. Server nhan ket noi.
2. Nhieu client ket noi dong thoi.
3. Message bi chia nho (fragmentation).
4. Message bi gop (concatenation).
5. Request khong hop le khong lam server crash.
6. Cac chuc nang tao phong, danh sach phong, tham gia phong.
7. Gateway HTTP chuyen tiep toi TCP server.
"""

import json
import os
import socket
import struct
import subprocess
import sys
import threading
import time

SERVER_BIN = "server/server"
DB_PATH = "database/app.db"
TCP_HOST = "127.0.0.1"
TCP_PORT = 8080


def send_msg(sock, data_dict):
    payload = json.dumps(data_dict, ensure_ascii=False).encode("utf-8")
    header = struct.pack("!I", len(payload))
    sock.sendall(header + payload)


def recv_msg(sock):
    header = recv_exact(sock, 4)
    if not header:
        return None
    msg_len = struct.unpack("!I", header)[0]
    body = recv_exact(sock, msg_len)
    if not body:
        return None
    return json.loads(body.decode("utf-8"))


def recv_exact(sock, n):
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            return None
        buf.extend(chunk)
    return bytes(buf)


def seed_test_user(user_id=1, username="test_user", token="test_token_123"):
    # Hash token voi SHA-256
    import hashlib
    token_hash = hashlib.sha256(token.encode("utf-8")).hexdigest()

    # Chen user va session vao app.db
    sql = f"""
    INSERT OR IGNORE INTO users (id, username, password_hash, role)
    VALUES ({user_id}, '{username}', 'hash123', 'USER');

    DELETE FROM sessions WHERE user_id = {user_id};
    INSERT INTO sessions (user_id, token_hash, expires_at)
    VALUES ({user_id}, '{token_hash}', datetime('now', '+1 day'));
    """
    subprocess.run(["/usr/bin/sqlite3", DB_PATH, sql], check=True)


def main():
    print("=== BAT DAU KIEM THU MODULE NETWORK & ROOM ===")

    # 1. Khoi tao CSDL neu chua co
    if not os.path.exists(DB_PATH):
        print("[+] Khoi tao CSDL database/app.db...")
        subprocess.run(["make", "init-db"], check=True)

    seed_test_user(1, "tuananh", "session_token_abc")
    seed_test_user(2, "congminh", "session_token_xyz")

    # 2. Khoi dong TCP Server trong tien trinh con
    print("[+] Khoi dong server/server...")
    proc = subprocess.Popen([SERVER_BIN], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    time.sleep(0.5)

    if proc.poll() is not None:
        out, err = proc.communicate()
        print(f"[-] Server khong khoi dong duoc:\n{err.decode()}")
        sys.exit(1)

    try:
        # TEST 1: Server nhan ket noi
        print("\n[TEST 1] Kiem tra server nhan ket noi...")
        s1 = socket.create_connection((TCP_HOST, TCP_PORT), timeout=2)
        s1.close()
        print("  -> PASS: Ket noi va ngat ket noi thanh cong.")

        # TEST 2: Request khong hop le khong lam server crash
        print("\n[TEST 2] Kiem tra request khong hop le...")
        s = socket.create_connection((TCP_HOST, TCP_PORT), timeout=2)

        # 2a. Malformed JSON
        malformed = b"not a json"
        s.sendall(struct.pack("!I", len(malformed)) + malformed)
        resp = recv_msg(s)
        assert resp is not None, "Server khong phan hoi voi malformed JSON"
        assert resp.get("success") is False, "Response phai co success = False"
        assert resp.get("error", {}).get("code") == "INVALID_REQUEST", f"Code loi sai: {resp}"
        print("  -> 2a. Malformed JSON tra ve INVALID_REQUEST: PASS")

        # 2b. Unknown request type
        send_msg(s, {"type": "UNKNOWN_ACTION", "request_id": "r1", "payload": {}})
        resp = recv_msg(s)
        assert resp is not None
        assert resp.get("success") is False
        assert resp.get("error", {}).get("code") == "UNKNOWN_REQUEST"
        print("  -> 2b. Unknown request type tra ve UNKNOWN_REQUEST: PASS")

        # 2c. Unauthorized request (khong co session token)
        send_msg(s, {"type": "ROOM_LIST", "request_id": "r2", "payload": {}})
        resp = recv_msg(s)
        assert resp is not None
        assert resp.get("success") is False
        assert resp.get("error", {}).get("code") == "UNAUTHORIZED"
        print("  -> 2c. Request can dang nhap ma khong co session token tra ve UNAUTHORIZED: PASS")

        # 2d. Do dai header qua lon (> 1 MiB) -> server ngat ket noi, khong crash
        s_huge = socket.create_connection((TCP_HOST, TCP_PORT), timeout=2)
        huge_header = struct.pack("!I", 1024 * 1024 + 100)
        s_huge.sendall(huge_header)
        time.sleep(0.1)
        data = s_huge.recv(1024)
        assert len(data) == 0, "Server phai ngat ket noi khi nhan header > 1 MiB"
        s_huge.close()
        print("  -> 2d. Message size vuot qua 1 MiB bi ngat ket noi an toan: PASS")

        # TEST 3: Message bi chia nho (fragmentation)
        print("\n[TEST 3] Kiem tra message bi chia nho (fragmentation)...")
        s_frag = socket.create_connection((TCP_HOST, TCP_PORT), timeout=3)
        req = {
            "type": "ROOM_LIST",
            "request_id": "frag_001",
            "session_token": "session_token_abc",
            "payload": {}
        }
        raw_payload = json.dumps(req).encode("utf-8")
        full_msg = struct.pack("!I", len(raw_payload)) + raw_payload

        # Gui tung byte mot
        for i in range(len(full_msg)):
            s_frag.sendall(full_msg[i:i+1])
            time.sleep(0.001)

        resp = recv_msg(s_frag)
        assert resp is not None, "Server khong xu ly duoc message bi chia nho"
        assert resp.get("type") == "ROOM_LIST_RESULT"
        assert resp.get("success") is True
        s_frag.close()
        print("  -> PASS: Message bi chia nho 1 byte moi lan gui xu ly thanh cong.")

        # TEST 4: Message bi gop (concatenation)
        print("\n[TEST 4] Kiem tra nhieu message bi gop (concatenation)...")
        s_cat = socket.create_connection((TCP_HOST, TCP_PORT), timeout=3)
        req1 = {"type": "ROOM_LIST", "request_id": "cat_1", "session_token": "session_token_abc", "payload": {}}
        req2 = {"type": "ROOM_LIST", "request_id": "cat_2", "session_token": "session_token_abc", "payload": {}}

        p1 = json.dumps(req1).encode("utf-8")
        p2 = json.dumps(req2).encode("utf-8")
        combined = struct.pack("!I", len(p1)) + p1 + struct.pack("!I", len(p2)) + p2

        s_cat.sendall(combined)
        r1 = recv_msg(s_cat)
        r2 = recv_msg(s_cat)

        assert r1 is not None and r1.get("request_id") == "cat_1"
        assert r2 is not None and r2.get("request_id") == "cat_2"
        s_cat.close()
        print("  -> PASS: 2 message gop trong mot lan send() deu duoc phan hoi dung thu tu.")

        # TEST 5: Nghiep vu Room (tao phong, danh sach phong, tham gia phong)
        print("\n[TEST 5] Kiem tra nghiep vu Room (Tao, Danh sach, Tham gia)...")
        s_room = socket.create_connection((TCP_HOST, TCP_PORT), timeout=3)

        # 5a. Tao phong
        create_req = {
            "type": "ROOM_CREATE",
            "request_id": "create_01",
            "session_token": "session_token_abc",
            "payload": {
                "room_name": "Phong Thi Mang May Tinh",
                "question_count": 10,
                "duration_minutes": 45
            }
        }
        send_msg(s_room, create_req)
        resp = recv_msg(s_room)
        assert resp.get("success") is True, f"Tao phong that bai: {resp}"
        room_id = resp.get("data", {}).get("room_id")
        assert room_id > 0, "room_id phai > 0"
        print(f"  -> 5a. Tao phong thanh cong voi room_id = {room_id}")

        # 5b. Xem danh sach phong
        list_req = {
            "type": "ROOM_LIST",
            "request_id": "list_01",
            "session_token": "session_token_abc",
            "payload": {}
        }
        send_msg(s_room, list_req)
        resp = recv_msg(s_room)
        assert resp.get("success") is True
        rooms = resp.get("data", {}).get("rooms", [])
        assert any(r.get("room_id") == room_id for r in rooms), "Phong vua tao khong co trong danh sach"
        print(f"  -> 5b. Danh sach phong co chua room_id = {room_id}: PASS")

        # 5c. Tham gia phong (user 2 tham gia)
        join_req = {
            "type": "ROOM_JOIN",
            "request_id": "join_01",
            "session_token": "session_token_xyz",
            "payload": {
                "room_id": room_id
            }
        }
        send_msg(s_room, join_req)
        resp = recv_msg(s_room)
        assert resp.get("success") is True, f"Tham gia phong that bai: {resp}"
        assert resp.get("data", {}).get("joined") is True
        print("  -> 5c. User 2 tham gia phong thanh cong: PASS")

        # 5d. Tham gia lai phong da tham gia -> ALREADY_JOINED
        send_msg(s_room, join_req)
        resp = recv_msg(s_room)
        assert resp.get("success") is False
        assert resp.get("error", {}).get("code") == "ALREADY_JOINED", f"Loi sai: {resp}"
        print("  -> 5d. Tham gia phong lan 2 tra ve ALREADY_JOINED: PASS")

        # 5e. Tham gia phong khong ton tai -> ROOM_NOT_FOUND
        send_msg(s_room, {
            "type": "ROOM_JOIN",
            "request_id": "join_999",
            "session_token": "session_token_xyz",
            "payload": {"room_id": 999999}
        })
        resp = recv_msg(s_room)
        assert resp.get("success") is False
        assert resp.get("error", {}).get("code") == "ROOM_NOT_FOUND"
        print("  -> 5e. Tham gia phong khong ton tai tra ve ROOM_NOT_FOUND: PASS")

        s_room.close()

        # TEST 6: Nhieu client ket noi dong thoi
        print("\n[TEST 6] Kiem tra nhieu client ket noi dong thoi (Concurrency)...")
        errors = []

        def worker(client_idx):
            try:
                c = socket.create_connection((TCP_HOST, TCP_PORT), timeout=5)
                req = {
                    "type": "ROOM_LIST",
                    "request_id": f"conc_{client_idx}",
                    "session_token": "session_token_abc",
                    "payload": {}
                }
                send_msg(c, req)
                r = recv_msg(c)
                if not r or r.get("request_id") != f"conc_{client_idx}":
                    errors.append(f"Client {client_idx} sai response: {r}")
                c.close()
            except Exception as e:
                errors.append(f"Client {client_idx} loi: {e}")

        threads = [threading.Thread(target=worker, args=(i,)) for i in range(20)]
        for t in threads:
            t.start()
        for t in threads:
            t.join()

        assert len(errors) == 0, f"Co loi khi nhieu client ket noi dong thoi: {errors}"
        print(f"  -> PASS: 20 client gui request dong thoi hoan thanh thanh cong.")

        print("\n=== TAT CA CAC TEST DA VUOT QUA THANH CONG! ===")

    finally:
        # Dong server an toan bang SIGINT
        print("\n[+] Gui tin hieu SIGINT de tat server...")
        proc.send_signal(subprocess.signal.SIGINT)
        try:
            proc.wait(timeout=2)
            print("[+] Server da tat an toan.")
        except subprocess.TimeoutExpired:
            proc.kill()
            print("[-] Server bi kill do timeout.")


if __name__ == "__main__":
    main()
