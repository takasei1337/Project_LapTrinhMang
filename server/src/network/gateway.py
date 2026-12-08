#!/usr/bin/env python3
"""
Gateway HTTP chuyen tiep request tu trinh duyet den TCP Server co framing 4 byte.
Phu trach boi Tuan Anh.
"""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import base64
import hashlib
import json
import os
import socket
import struct
import sys
from urllib.parse import unquote

TCP_HOST = "127.0.0.1"
TCP_PORT = int(os.environ.get("QUIZ_TCP_PORT", "8080"))
HTTP_HOST = "127.0.0.1"
HTTP_PORT = int(os.environ.get("QUIZ_HTTP_PORT", "8081"))
MAX_MESSAGE_SIZE = 1024 * 1024
WEBSOCKET_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
CLIENT_DIR = os.path.abspath(os.path.join(os.path.dirname(__file__), "../../../client"))


class GatewayHandler(BaseHTTPRequestHandler):
    def _add_cors_headers(self):
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")
        self.send_header("Access-Control-Allow-Headers", "Content-Type")

    def do_OPTIONS(self):
        # Xu ly CORS preflight request
        self.send_response(204)
        self._add_cors_headers()
        self.end_headers()

    def do_GET(self):
        if self.headers.get("Upgrade", "").lower() == "websocket":
            self._handle_websocket()
            return

        # Xu ly GET request khi nguoi dung mo link tren trinh duyet
        # Neu truy cap /api bang GET
        if self.path == "/api" or self.path == "/api/":
            # Kiem tra ket noi den TCP Server
            tcp_online = False
            try:
                with socket.create_connection((TCP_HOST, TCP_PORT), timeout=2):
                    tcp_online = True
            except OSError:
                tcp_online = False

            info = {
                "status": "online",
                "service": "Quiz HTTP Gateway",
                "tcp_server": f"{TCP_HOST}:{TCP_PORT}",
                "tcp_server_status": "connected" if tcp_online else "disconnected (hay chay 'make run')",
                "endpoint": "POST /api",
                "message": "Gateway dang hoat dong. Trinh duyet gui request bang GET, trong khi API yeu cau phuong thuc POST voi JSON body."
            }
            self._send_json(200, info)
            return

        # Neu truy cap trang chu hoac file static trong client/
        req_path = unquote(self.path.split("?")[0]).lstrip("/")
        if not req_path:
            req_path = "index.html"
        client_root = os.path.realpath(CLIENT_DIR)
        file_path = os.path.realpath(os.path.join(client_root, req_path))

        if os.path.commonpath((client_root, file_path)) == client_root and os.path.isfile(file_path):
            try:
                with open(file_path, "rb") as f:
                    content = f.read()
                self.send_response(200)
                if req_path.endswith(".html"):
                    self.send_header("Content-Type", "text/html; charset=utf-8")
                elif req_path.endswith(".css"):
                    self.send_header("Content-Type", "text/css; charset=utf-8")
                elif req_path.endswith(".js"):
                    self.send_header("Content-Type", "application/javascript; charset=utf-8")
                self.send_header("Content-Length", str(len(content)))
                self._add_cors_headers()
                self.end_headers()
                self.wfile.write(content)
                return
            except OSError:
                pass

        # Mac dinh tra ve trang huong dan truc quan
        html = f"""<!DOCTYPE html>
<html lang="vi">
<head>
    <meta charset="UTF-8">
    <title>Quiz Gateway - Tuấn Anh</title>
    <style>
        body {{ font-family: -apple-system, BlinkMacSystemFont, 'Segoe UI', Roboto, sans-serif; padding: 40px; background: #f8fafc; color: #1e293b; }}
        .card {{ background: white; border-radius: 12px; padding: 24px; box-shadow: 0 4px 6px -1px rgb(0 0 0 / 0.1); max-width: 600px; margin: 0 auto; }}
        h1 {{ color: #2563eb; font-size: 20px; margin-top: 0; }}
        .badge {{ display: inline-block; padding: 4px 10px; border-radius: 9999px; font-weight: 600; font-size: 13px; background: #dcfce7; color: #15803d; }}
        code {{ background: #f1f5f9; padding: 2px 6px; border-radius: 4px; font-size: 14px; color: #d97706; }}
        pre {{ background: #0f172a; color: #f8fafc; padding: 12px; border-radius: 8px; overflow-x: auto; font-size: 13px; }}
    </style>
</head>
<body>
    <div class="card">
        <h1>Quiz HTTP &harr; TCP Gateway</h1>
        <p><span class="badge">&bull; Gateway Online</span> &nbsp; Cổng: <code>http://{HTTP_HOST}:{HTTP_PORT}/api</code></p>
        <p><strong>Lưu ý:</strong> Trình duyệt web khi dán link trực tiếp sẽ gửi request <code>GET</code>. Giao thức của ứng dụng yêu cầu JavaScript gửi request <code>POST</code> kèm dữ liệu JSON.</p>
        <p>Ví dụ gửi request từ JavaScript:</p>
        <pre>fetch("http://{HTTP_HOST}:{HTTP_PORT}/api", {{
  method: "POST",
  headers: {{ "Content-Type": "application/json" }},
  body: JSON.stringify({{
    type: "ROOM_LIST",
    request_id: "req_01",
    session_token: "...",
    payload: {{}}
  }})
}}).then(r =&gt; r.json()).then(console.log);</pre>
    </div>
</body>
</html>"""
        data = html.encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self._add_cors_headers()
        self.end_headers()
        self.wfile.write(data)

    def _handle_websocket(self):
        if self.path not in ("/", "/api", "/api/"):
            self.send_error(404, "WebSocket endpoint not found")
            return
        ws_key = self.headers.get("Sec-WebSocket-Key")
        connection_tokens = {
            value.strip().lower()
            for value in self.headers.get("Connection", "").split(",")
        }
        if (not ws_key or self.headers.get("Sec-WebSocket-Version") != "13" or
                "upgrade" not in connection_tokens):
            self.send_error(400, "Invalid WebSocket handshake")
            return

        accept = base64.b64encode(hashlib.sha1((ws_key + WEBSOCKET_GUID).encode("ascii")).digest()).decode("ascii")
        self.send_response(101, "Switching Protocols")
        self.send_header("Upgrade", "websocket")
        self.send_header("Connection", "Upgrade")
        self.send_header("Sec-WebSocket-Accept", accept)
        self.end_headers()
        self.close_connection = True
        self.connection.settimeout(60)

        try:
            client_ip = (self.headers.get("X-Forwarded-For", "").split(",")[0].strip()
                         or (self.client_address[0] if self.client_address else ""))
            while True:
                message = self._recv_websocket_message()
                if message is None:
                    return
                request = json.loads(message.decode("utf-8"))
                if not isinstance(request, dict):
                    raise ValueError("Body phai la JSON object")
                if client_ip and "client_ip" not in request:
                    request["client_ip"] = client_ip
                payload = json.dumps(request, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
                if not 1 <= len(payload) <= MAX_MESSAGE_SIZE:
                    raise ValueError("Request vuot qua gioi han kich thuoc")
                response = self._forward_to_tcp(payload)
                self._send_websocket_frame(0x1, response)
        except (ValueError, UnicodeDecodeError, json.JSONDecodeError):
            self._send_websocket_frame(0x1, json.dumps({
                "success": False, "data": None,
                "error": {"code": "INVALID_REQUEST", "message": "Request JSON khong hop le"}
            }).encode("utf-8"))
            self._send_websocket_frame(0x8, b"")
        except (OSError, TimeoutError):
            return

    def _recv_websocket_message(self):
        fragments = bytearray()
        fragment_opcode = None
        while True:
            header = self._read_from_client(2)
            if not header:
                return None
            fin = bool(header[0] & 0x80)
            opcode = header[0] & 0x0F
            if header[0] & 0x70:
                raise ValueError("WebSocket RSV bit khong duoc ho tro")
            masked = bool(header[1] & 0x80)
            length = header[1] & 0x7F
            if length == 126:
                length = struct.unpack("!H", self._read_from_client(2))[0]
            elif length == 127:
                length = struct.unpack("!Q", self._read_from_client(8))[0]
            if not masked or length > MAX_MESSAGE_SIZE or (opcode >= 0x8 and (not fin or length > 125)):
                raise ValueError("WebSocket frame khong hop le")
            mask = self._read_from_client(4)
            data = bytearray(self._read_from_client(length))
            for index in range(length):
                data[index] ^= mask[index % 4]

            if opcode == 0x8:
                self._send_websocket_frame(0x8, bytes(data[:125]))
                return None
            if opcode == 0x9:
                self._send_websocket_frame(0xA, bytes(data[:125]))
                continue
            if opcode == 0xA:
                continue
            if opcode in (0x1, 0x2):
                if fragment_opcode is not None:
                    raise ValueError("WebSocket frame long nhau khong hop le")
                if fin:
                    if opcode != 0x1:
                        raise ValueError("Chi ho tro WebSocket text frame")
                    return bytes(data)
                fragment_opcode = opcode
                fragments.extend(data)
            elif opcode == 0x0 and fragment_opcode is not None:
                fragments.extend(data)
                if len(fragments) > MAX_MESSAGE_SIZE:
                    raise ValueError("WebSocket message qua lon")
                if fin:
                    if fragment_opcode != 0x1:
                        raise ValueError("Chi ho tro WebSocket text message")
                    return bytes(fragments)
            else:
                raise ValueError("WebSocket opcode khong hop le")

    def _read_from_client(self, size):
        data = self.rfile.read(size)
        if len(data) != size:
            raise OSError("WebSocket client dong ket noi som")
        return data

    def _send_websocket_frame(self, opcode, data):
        length = len(data)
        if length < 126:
            header = bytes((0x80 | opcode, length))
        elif length <= 0xFFFF:
            header = bytes((0x80 | opcode, 126)) + struct.pack("!H", length)
        else:
            header = bytes((0x80 | opcode, 127)) + struct.pack("!Q", length)
        self.connection.sendall(header + data)

    def do_POST(self):
        if self.path != "/api":
            self.send_error(404, "Endpoint not found")
            return

        try:
            content_length = int(self.headers.get("Content-Length", "-1"))
            if content_length < 1 or content_length > MAX_MESSAGE_SIZE:
                raise ValueError("Content-Length khong hop le hoac qua lon")

            body = self.rfile.read(content_length)
            req_json = json.loads(body)
            if not isinstance(req_json, dict):
                raise ValueError("Body phai la JSON object")
            client_ip = (self.headers.get("X-Forwarded-For", "").split(",")[0].strip()
                         or (self.client_address[0] if self.client_address else ""))
            if client_ip and "client_ip" not in req_json:
                req_json["client_ip"] = client_ip

            # Chuyen sang UTF-8 bytes
            payload = json.dumps(req_json, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
            if len(payload) == 0 or len(payload) > MAX_MESSAGE_SIZE:
                raise ValueError("Payload rong hoac vuot qua 1 MiB")

            resp_data = self._forward_to_tcp(payload)

            # Tra ve cho trinh duyet
            self.send_response(200)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(resp_data)))
            self._add_cors_headers()
            self.end_headers()
            self.wfile.write(resp_data)

        except (ValueError, UnicodeDecodeError, json.JSONDecodeError) as e:
            err_resp = {
                "success": False,
                "data": None,
                "error": {
                    "code": "INVALID_REQUEST",
                    "message": "Request JSON khong hop le"
                }
            }
            self._send_json(400, err_resp)

        except (OSError, TimeoutError) as e:
            err_resp = {
                "success": False,
                "data": None,
                "error": {
                    "code": "GATEWAY_ERROR",
                    "message": "Khong the ket noi den TCP Server. Hay kiem tra xem 'make run' da duoc chay chua."
                }
            }
            self._send_json(502, err_resp)

    def _recv_exact(self, sock, num_bytes):
        # Doc chinh xac num_bytes tu socket TCP
        buf = bytearray()
        while len(buf) < num_bytes:
            chunk = sock.recv(num_bytes - len(buf))
            if not chunk:
                raise OSError("Socket dong ket noi som")
            buf.extend(chunk)
        return bytes(buf)

    def _forward_to_tcp(self, payload):
        with socket.create_connection((TCP_HOST, TCP_PORT), timeout=10) as tcp_sock:
            tcp_sock.sendall(struct.pack("!I", len(payload)) + payload)
            resp_header = self._recv_exact(tcp_sock, 4)
            resp_len = struct.unpack("!I", resp_header)[0]
            if not 1 <= resp_len <= MAX_MESSAGE_SIZE:
                raise ValueError("Do dai phan hoi TCP khong hop le")
            resp_data = self._recv_exact(tcp_sock, resp_len)
        json.loads(resp_data)
        return resp_data

    def _send_json(self, status_code, data_dict):
        body = json.dumps(data_dict, ensure_ascii=False).encode("utf-8")
        self.send_response(status_code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self._add_cors_headers()
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, fmt, *args):
        # Tat log console mac dinh de giu terminal sach se
        return


if __name__ == "__main__":
    server_addr = (HTTP_HOST, HTTP_PORT)
    print(f"HTTP Gateway dang chay tai http://{HTTP_HOST}:{HTTP_PORT}/api")
    httpd = ThreadingHTTPServer(server_addr, GatewayHandler)
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        print("\nGateway dang tat...")
        httpd.server_close()
