"""
visor_wifi.py - Visor en vivo para el stream TCP de vstream (BM Pro 2 V821)

Uso:
  python pruebas/wifi_stream/visor_wifi.py 192.168.x.x [puerto]
"""

import io
import socket
import struct
import sys
import threading
import time
import tkinter as tk
from tkinter import messagebox
import numpy as np
from PIL import Image, ImageTk

HDR_FMT = "<IIIII"
HDR_SIZE = struct.calcsize(HDR_FMT)
MAGIC = 0x52545356  # 'VSTR'


def recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError("Conexion cerrada")
        buf.extend(chunk)
    return bytes(buf)


def decode_frame(w: int, h: int, fourcc: bytes, data: bytes) -> Image.Image:
    if fourcc == b"JPEG":
        img = Image.open(io.BytesIO(data))
        img.load()
        return img.convert("RGB")

    if fourcc == b"GREY":
        y = np.frombuffer(data, dtype=np.uint8, count=w * h).reshape((h, w))
        return Image.fromarray(y, mode="L").convert("RGB")

    if fourcc in (b"NV21", b"NV12"):
        y = np.frombuffer(data, dtype=np.uint8, count=w * h).reshape((h, w)).astype(np.float32)
        uv = np.frombuffer(data, dtype=np.uint8, offset=w * h, count=w * h // 2).reshape((h // 2, w // 2, 2))
        if fourcc == b"NV21":
            v = uv[:, :, 0].repeat(2, axis=0).repeat(2, axis=1).astype(np.float32) - 128.0
            u = uv[:, :, 1].repeat(2, axis=0).repeat(2, axis=1).astype(np.float32) - 128.0
        else:
            u = uv[:, :, 0].repeat(2, axis=0).repeat(2, axis=1).astype(np.float32) - 128.0
            v = uv[:, :, 1].repeat(2, axis=0).repeat(2, axis=1).astype(np.float32) - 128.0
        r = np.clip(y + 1.402 * v, 0, 255).astype(np.uint8)
        g = np.clip(y - 0.344136 * u - 0.714136 * v, 0, 255).astype(np.uint8)
        b = np.clip(y + 1.772 * u, 0, 255).astype(np.uint8)
        rgb = np.stack([r, g, b], axis=2)
        return Image.fromarray(rgb, mode="RGB")

    if fourcc == b"YUYV":
        arr = np.frombuffer(data, dtype=np.uint8, count=w * h * 2).reshape((h, w // 2, 4)).astype(np.float32)
        y = np.empty((h, w), dtype=np.float32)
        y[:, 0::2] = arr[:, :, 0]
        y[:, 1::2] = arr[:, :, 2]
        u = arr[:, :, 1].repeat(2, axis=1) - 128.0
        v = arr[:, :, 3].repeat(2, axis=1) - 128.0
        r = np.clip(y + 1.402 * v, 0, 255).astype(np.uint8)
        g = np.clip(y - 0.344136 * u - 0.714136 * v, 0, 255).astype(np.uint8)
        b = np.clip(y + 1.772 * u, 0, 255).astype(np.uint8)
        rgb = np.stack([r, g, b], axis=2)
        return Image.fromarray(rgb, mode="RGB")

    raise ValueError(f"Formato no soportado: {fourcc!r}")


class StreamViewer:
    def __init__(self, root: tk.Tk, host: str, port: int):
        self.root = root
        self.root.title("BM Pro 2 - Visor WiFi (Prueba)")
        self.root.configure(bg="#18181b")

        self.host_var = tk.StringVar(value=host)
        self.port_var = tk.StringVar(value=str(port))
        self.status_var = tk.StringVar(value="Desconectado")

        top = tk.Frame(root, bg="#27272a", padx=8, pady=6)
        top.pack(fill="x")

        tk.Label(top, text="IP Cámara:", bg="#27272a", fg="#e4e4e7").pack(side="left")
        tk.Entry(top, textvariable=self.host_var, width=16).pack(side="left", padx=(4, 8))
        tk.Label(top, text="Puerto:", bg="#27272a", fg="#e4e4e7").pack(side="left")
        tk.Entry(top, textvariable=self.port_var, width=6).pack(side="left", padx=(4, 8))

        self.btn_conn = tk.Button(top, text="Conectar", command=self.toggle_connect, bg="#2563eb", fg="white", relief="flat", padx=10)
        self.btn_conn.pack(side="left", padx=4)

        self.btn_snap = tk.Button(top, text="Foto", command=self.save_snapshot, bg="#3f3f46", fg="white", relief="flat", padx=10)
        self.btn_snap.pack(side="left", padx=4)

        tk.Label(top, textvariable=self.status_var, bg="#27272a", fg="#a1a1aa").pack(side="right", padx=6)

        self.video_label = tk.Label(root, bg="#09090b", text="Esperando conexión...", fg="#71717a", width=90, height=30)
        self.video_label.pack(fill="both", expand=True, padx=8, pady=8)

        self.running = False
        self.sock = None
        self.last_image = None
        self.photo = None
        # Solo se guarda el ultimo cuadro: si la pantalla se atrasa, se saltan cuadros en vez de acumular lag
        self.frame_lock = threading.Lock()
        self.pending = None
        self.update_scheduled = False
        self.root.protocol("WM_DELETE_WINDOW", self.on_close)

        if host:
            self.root.after(200, self.start_stream)

    def toggle_connect(self):
        if self.running:
            self.stop_stream()
        else:
            self.start_stream()

    def start_stream(self):
        host = self.host_var.get().strip()
        if not host:
            messagebox.showwarning("IP faltante", "Ingresá la IP WiFi de la cámara.")
            return
        try:
            port = int(self.port_var.get().strip())
        except ValueError:
            messagebox.showerror("Puerto inválido", "El puerto debe ser numérico.")
            return
        self.running = True
        self.btn_conn.config(text="Desconectar", bg="#dc2626")
        self.status_var.set(f"Conectando a {host}:{port}...")
        threading.Thread(target=self.stream_loop, args=(host, port), daemon=True).start()

    def stop_stream(self):
        self.running = False
        if self.sock:
            try:
                self.sock.close()
            except OSError:
                pass
            self.sock = None
        self.btn_conn.config(text="Conectar", bg="#2563eb")
        self.status_var.set("Desconectado")

    def stream_loop(self, host: str, port: int):
        try:
            s = socket.create_connection((host, port), timeout=5.0)
            s.settimeout(5.0)
            self.sock = s
            frames = 0
            bytes_acc = 0
            t0 = time.monotonic()

            while self.running:
                hdr_bytes = recv_exact(s, HDR_SIZE)
                magic, w, h, fourcc_u32, payload = struct.unpack(HDR_FMT, hdr_bytes)
                if magic != MAGIC or payload == 0 or payload > 10_000_000:
                    raise ValueError(f"Header inválido: magic=0x{magic:08x}, payload={payload}")
                data = recv_exact(s, payload)
                fourcc = struct.pack("<I", fourcc_u32)
                img = decode_frame(w, h, fourcc, data)

                frames += 1
                bytes_acc += payload + HDR_SIZE
                dt = time.monotonic() - t0
                status = None
                if dt >= 1.0:
                    fps = frames / dt
                    mbps = (bytes_acc * 8.0) / (dt * 1_000_000.0)
                    status = f"{fourcc.decode('ascii', '?')} {w}x{h} | {fps:.1f} fps | {mbps:.2f} Mbps"
                    frames = 0
                    bytes_acc = 0
                    t0 = time.monotonic()

                with self.frame_lock:
                    prev_status = self.pending[1] if self.pending else None
                    self.pending = (img, status or prev_status)
                    schedule = not self.update_scheduled
                    self.update_scheduled = True
                if schedule:
                    self.root.after(0, self.show_pending)
        except Exception as e:
            if self.running:
                self.root.after(0, self.on_error, str(e))

    def show_pending(self):
        with self.frame_lock:
            item = self.pending
            self.pending = None
            self.update_scheduled = False
        if item:
            self.update_frame(*item)

    def update_frame(self, img: Image.Image, status: str | None):
        if not self.running:
            return
        self.last_image = img
        disp = img
        if img.width < 640:
            disp = img.resize((img.width * 2, img.height * 2), Image.Resampling.BILINEAR)
        self.photo = ImageTk.PhotoImage(disp)
        self.video_label.config(image=self.photo, text="", width=disp.width, height=disp.height)
        if status:
            self.status_var.set(status)

    def on_error(self, msg: str):
        self.stop_stream()
        self.status_var.set(f"Error: {msg}")

    def save_snapshot(self):
        if self.last_image is None:
            return
        fname = f"captura_{int(time.time())}.png"
        self.last_image.save(fname)
        self.status_var.set(f"Guardado: {fname}")

    def on_close(self):
        self.stop_stream()
        self.root.destroy()


def main():
    host = sys.argv[1] if len(sys.argv) > 1 else ""
    port = int(sys.argv[2]) if len(sys.argv) > 2 else 5000
    root = tk.Tk()
    StreamViewer(root, host, port)
    root.mainloop()


if __name__ == "__main__":
    main()
