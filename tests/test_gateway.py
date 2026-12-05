#!/usr/bin/env python3
"""
Kiem thu Gateway HTTP - Tuan Anh
"""
import json
import subprocess
import time
import urllib.request
import urllib.error

SERVER_BIN = "server/server"
GATEWAY_SCRIPT = "server/src/network/gateway.py"

def main():
    print("=== KIEM THU GATEWAY HTTP ===")
    p_server = subprocess.Popen([SERVER_BIN], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    time.sleep(0.5)

    p_gateway = subprocess.Popen(["python3", GATEWAY_SCRIPT], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    time.sleep(0.5)

    try:
        # Test OPTIONS preflight
        req = urllib.request.Request("http://127.0.0.1:8081/api", method="OPTIONS")
        with urllib.request.urlopen(req, timeout=3) as res:
            assert res.status == 204
            assert res.headers.get("Access-Control-Allow-Origin") == "*"
            print("[+] Test CORS OPTIONS: PASS")

        # Test POST ROOM_LIST
        body = json.dumps({
            "type": "ROOM_LIST",
            "request_id": "gw_01",
            "session_token": "session_token_abc",
            "payload": {}
        }).encode("utf-8")
        req = urllib.request.Request("http://127.0.0.1:8081/api", data=body, headers={"Content-Type": "application/json"}, method="POST")
        with urllib.request.urlopen(req, timeout=3) as res:
            assert res.status == 200
            data = json.loads(res.read().decode("utf-8"))
            assert data.get("type") == "ROOM_LIST_RESULT"
            assert data.get("success") is True
            print("[+] Test POST /api chuyen tiep toi TCP Server thanh cong: PASS")

        print("=== GATEWAY TEST THANH CONG! ===")
    finally:
        p_gateway.terminate()
        p_server.terminate()
        p_gateway.wait()
        p_server.wait()

if __name__ == "__main__":
    main()
