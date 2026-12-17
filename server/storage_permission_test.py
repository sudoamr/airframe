"""python3 server/storage_permission_test.py /path/to/airside (fresh home)."""

import http.server
import tempfile
import threading

from session_test import server


class Page(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.send_response(200)
        self.send_header('Content-Type', 'text/html')
        self.end_headers()
        self.wfile.write(b'<!doctype html><title>Storage permissions</title>')

    def log_message(self, format, *args):
        pass


def check(rpc, port):
    profile = rpc(
        'profile.create', name='Storage', install={'timezone': 'Asia/Tokyo', 'locale': 'en-US'}
    )
    tab = rpc(
        'tab.new', profile=profile['id'], url=f'http://127.0.0.1:{port}/', wait='load'
    )['id']

    def evaluate(js):
        return rpc('tab.eval', tab=tab, js=js)

    # Persistent storage has no browser prompt. Neither grant it nor save a
    # denial; a repeated request should also resolve and leave the tab usable.
    for _ in range(2):
        assert evaluate('navigator.storage.persist()') is False
        assert evaluate('navigator.storage.persisted()') is False
        assert evaluate('navigator.permissions.query({name:"persistent-storage"})'
                        '.then(p => p.state)') == 'prompt'
    (state,) = rpc('tab.list', id=tab)
    assert not state.get('permission_prompt')
    assert rpc('tab.read', tab=tab)['title'] == 'Storage permissions'


if __name__ == '__main__':
    with http.server.HTTPServer(('127.0.0.1', 0), Page) as web:
        threading.Thread(target=web.serve_forever, daemon=True).start()
        with tempfile.TemporaryDirectory(dir='/tmp') as home, server(home) as rpc:
            check(rpc, web.server_port)
        web.shutdown()
    print('Persistent storage permission tests passed')
