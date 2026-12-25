"""Temporary private player. Only the selected movie is accessible on loopback."""

from collections import deque
import io
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import secrets, subprocess, threading, re, time, html, sys
from pathlib import Path
from solo import Reader
from bisect import bisect_right
from concurrent.futures import ThreadPoolExecutor


def window(value, total):
    if not value:
        return 0, total
    match = re.fullmatch(r"bytes=(\d{0,18})-(\d{0,18})", value.strip())
    if not match:
        raise ValueError
    a, b = match.groups()
    if not a:
        if not b or int(b) == 0:
            raise ValueError
        return max(0, total - int(b)), total
    start = int(a)
    stop = min(total, int(b) + 1) if b else total
    if start >= stop:
        raise ValueError
    return start, stop


def page(title, mode):
    return (
        """<!doctype html><html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Solo · """
        + html.escape(title)
        + """</title>
    <style>*{box-sizing:border-box}body{color:#f7f8f7;background:#101419;font:15px system-ui;margin:0 auto;max-width:1180px;padding:3vh 4vw}header,footer{display:flex;justify-content:space-between;align-items:center;gap:1em}b{letter-spacing:-.04em;font-size:23px}span{color:#98eed1;font-size:13px}video{display:block;width:100%;height:73vh;object-fit:contain;border-radius:12px;background:#060708;margin:2.5vh 0}h1{font-weight:500;font-size:clamp(18px,2.6vw,28px);letter-spacing:-.02em;margin:0;overflow-wrap:anywhere}p{color:#adbac4;font-size:14px;line-height:1.5}a{color:inherit}</style>
    <header><b>DirectDrive Solo</b><span>● &nbsp;Local preview</span></header>
    <video playsinline controls preload="metadata" src="movie.mp4"></video>
    <footer><h1>"""
        + html.escape(title)
        + """</h1><span>"""
        + html.escape(mode)
        + """</span></footer>
    <p>Reading directly from the archive. Keep the Terminal window open while viewing. Press Control-C there to stop.</p></html>"""
    ).encode()


def server(path, *, buffered=False):
    r = Reader(path)
    token = "/" + secrets.token_urlsafe(24) + "/"
    size = r.meta["size"]
    snapshot = None
    if buffered:
        if size > 128 * 1024**2:
            raise ValueError("Buffered preview supports up to 128 MiB. Choose Preview to stream.")
        print("Decoding and verifying the movie in memory. This can take several minutes.", flush=True)
        buf = io.BytesIO()
        r.verify(buf)
        snapshot = buf.getvalue()
        buf.close()
        print("Verified. Ready for playback.", flush=True)
    data = page(path.stem, r.meta["mode"].title() + (" · verified in RAM" if buffered else ""))
    if buffered:
        data = data.replace(b"Reading directly from the archive.", b"Playing the verified movie from memory.")

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_GET(self):
            self.serve(False)

        def do_HEAD(self):
            self.serve(True)

        def headers_for(self, status, kind, n):
            self.send_response(status)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(n))
            self.send_header("Cache-Control", "private, no-store")
            self.send_header(
                "Content-Security-Policy",
                "default-src 'none'; media-src 'self'; style-src 'unsafe-inline'; frame-ancestors 'none'",
            )
            self.send_header("Referrer-Policy", "no-referrer")
            self.send_header("X-Content-Type-Options", "nosniff")

        def serve(self, head):
            self.connection.settimeout(30)
            if self.headers.get("Host") != self.server.host or self.path not in (
                token,
                token + "movie.mp4",
            ):
                self.send_error(404)
                return
            if self.path == token:
                self.headers_for(200, "text/html; charset=utf-8", len(data))
                self.end_headers()
                if not head:
                    self.wfile.write(data)
                return
            q = self.headers.get("Range")
            try:
                begin, end = window(q, size)
            except ValueError:
                self.headers_for(416, "video/mp4", 0)
                self.send_header("Content-Range", f"bytes */{size}")
                self.end_headers()
                return
            self.headers_for(206 if q else 200, "video/mp4", end - begin)
            self.send_header("Accept-Ranges", "bytes")
            if q:
                self.send_header("Content-Range", f"bytes {begin}-{end-1}/{size}")
            self.end_headers()
            if head:
                return
            with self.server.slots:
                if snapshot is not None:
                    try:
                        self.wfile.write(memoryview(snapshot)[begin:end])
                    except (ConnectionError, TimeoutError):
                        pass
                    return
                idx = bisect_right(r.starts, begin) - 1
                # Keep three independent Quick groups in flight. Dense groups
                # can be much larger, so only fetch one at a time there.
                depth = 3 if r.meta["mode"] == "quick" else 1
                pending = deque()
                try:
                    while True:
                        while len(pending) < depth and idx < len(r.parts) and r.starts[idx] < end:
                            base = r.starts[idx]
                            job = self.server.prefetch.submit(r.block, idx, end - base)
                            pending.append((base, job))
                            idx += 1
                        if not pending:
                            break
                        base, job = pending.popleft()
                        result = job.result()
                        self.wfile.write(result[max(0, begin - base) : end - base])
                except (ConnectionError, TimeoutError):
                    pass
                except Exception as exc:
                    print("Preview stopped.", exc, file=sys.stderr, flush=True)
                finally:
                    for _, job in pending:
                        job.cancel()

    class Server(ThreadingHTTPServer):
        def server_close(self):
            super().server_close()
            if hasattr(self, "prefetch"):
                self.prefetch.shutdown(wait=True, cancel_futures=True)

    http = Server(("127.0.0.1", 0), Handler)
    http.prefetch = ThreadPoolExecutor(3)
    http.slots = threading.BoundedSemaphore(2)
    http.host = "127.0.0.1:" + str(http.server_port)
    return http, "http://" + http.host + token


def play(path, *, buffered=False):
    http, url = server(path, buffered=buffered)
    with http:
        print(
            "Preview is local to this Mac. Press Control-C in Terminal to stop.",
            flush=True,
        )
        if subprocess.run(["/usr/bin/open", url]).returncode:
            print("Open this local address in your browser", url)
        try:
            http.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    play(Path(sys.argv[1]))
