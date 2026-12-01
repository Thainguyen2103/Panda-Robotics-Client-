"""Display the latest Google-grounded answer and its original Search Suggestions."""

import html
import secrets
import threading
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


class GroundingView:
    def __init__(self):
        self.server = None
        self.path = '/' + secrets.token_urlsafe(16)
        self.nonce = secrets.token_urlsafe(16)
        self.current = (0, '')

    def update(self, result):
        version = self.current[0] + 1
        self.current = (version, self.render(result, version))
        if result and self.server is None:
            try:
                self.start()
            except OSError:
                return
            self.open()

    def start(self):
        view = self

        class Handler(BaseHTTPRequestHandler):
            def do_GET(self):
                version, page = view.current
                if self.path == view.path:
                    content, mime = page, 'text/html; charset=utf-8'
                elif self.path == view.path + '/version':
                    content, mime = str(version), 'text/plain; charset=utf-8'
                else:
                    self.send_error(404)
                    return
                body = content.encode('utf-8')
                self.send_response(200)
                self.send_header('Content-Type', mime)
                self.send_header('Content-Length', str(len(body)))
                self.send_header('Cache-Control', 'no-store')
                self.send_header('Referrer-Policy', 'no-referrer')
                self.send_header('Content-Security-Policy',
                                 "default-src 'none'; style-src 'unsafe-inline'; img-src data: https:; "
                                 f"script-src 'nonce-{view.nonce}'; connect-src 'self'; base-uri 'none'; frame-ancestors 'none'")
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, *_args):
                pass

        self.server = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def render(self, result, version):
        if result:
            links = ''.join(
                f'<li><a href="{html.escape(source.url, quote=True)}" target="_blank" rel="noopener noreferrer">'
                f'{html.escape(source.title)}</a></li>' for source in result.sources
            )
            content = f'<p class="answer">{html.escape(result.grounded_text)}</p>{result.suggestions_html}<ol>{links}</ol>'
        else:
            content = '<p>Đang chờ lượt tra cứu bằng Google Search.</p>'
        return f'''<!doctype html>
<html lang="vi"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Moon • Kết quả Google Search</title>
<style>
body {{ margin: 2rem auto; max-width: 56rem; padding: 0 1rem; font: 1rem/1.55 system-ui, sans-serif; }}
.answer {{ white-space: pre-wrap; }}
</style>
<h1>Kết quả Google Search của Moon</h1>
{content}
<script nonce="{self.nonce}">
setInterval(async () => {{
  try {{
    const version = await (await fetch('{self.path}/version', {{cache:'no-store'}})).text();
    if (version !== '{version}') location.reload();
  }} catch (error) {{
    // The dashboard may have closed.
  }}
}}, 1500);
</script>
</html>'''

    def open(self):
        if self.server:
            try:
                webbrowser.open_new_tab(f'http://127.0.0.1:{self.server.server_port}{self.path}')
            except (OSError, webbrowser.Error):
                pass

    def close(self):
        if self.server:
            self.server.shutdown()
            self.server.server_close()
            self.server = None
