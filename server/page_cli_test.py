"""python3 server/page_cli_test.py /path/to/airside [separate CLI build]."""

import http.server
import json
import os
import subprocess
import sys
import tempfile
import threading

from session_test import server


class Page(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.send_response(200)
        self.send_header('Content-Type', 'text/html; charset=utf-8')
        self.end_headers()
        self.wfile.write(b"""<!doctype html><title>Test tab</title>
          <button id=ask onclick="this.textContent=prompt('Name?', 'Initial')">Ask</button>
          <button id=geo onclick="navigator.geolocation.getCurrentPosition(()=>{})">Location</button>
          <select><option>Pear</option><option>Apple</option></select>
        """)

    def log_message(self, format, *args):
        pass


def check(home, rpc, url):
    def cli(*args, error=False):
        result = subprocess.run(
            [sys.argv[-1], *args], env={**os.environ, 'AIRSIDE_HOME': home},
            capture_output=True, text=True, timeout=15,
        )
        assert bool(result.returncode) == error, (args, result)
        return result.stderr if error else result.stdout

    profile = rpc('profile.create', name='Test', install={'timezone': 'Asia/Tokyo', 'locale': 'en-US'})
    tab = cli('open', '--profile', profile['id'], url).splitlines()[0]

    def page(*args, **kwargs):
        return cli('-t', tab, *args, **kwargs)

    assert 'Name?' in page('click', 'css=#ask')
    assert 'Initial' in page('read')
    state = json.loads(page('read', '--json'))
    dialog = state['prompts']['dialog']
    assert state['blocked'] and dialog['kind'] == 'prompt', state
    assert 'no matching' in page('dialog', 'dismiss', '--id=9999', error=True)
    page('dialog', 'accept', 'Orchid', '--id', str(dialog['id']))
    assert 'Orchid' in page('read')
    assert json.loads(page('prompts', '--json')) == {}
    assert 'Permission:' in page('click', 'css=#geo')
    permission = json.loads(page('prompts', '--json'))['permission_prompt']
    assert permission['requests'] and permission['title'] in page('read')
    page('permission', 'block', '--id=' + str(permission['id']))
    assert not json.loads(page('prompts', '--json'))
    if sys.platform == 'darwin':
        assert 'Apple' in page('click', 'css=select')
        page('menu', 'Apple')
        assert 'Apple' in page('read')


if __name__ == '__main__':
    with http.server.HTTPServer(('127.0.0.1', 0), Page) as web:
        threading.Thread(target=web.serve_forever, daemon=True).start()
        with tempfile.TemporaryDirectory(dir='/tmp') as home, server(home) as rpc:
            check(home, rpc, f'http://127.0.0.1:{web.server_port}/')
        web.shutdown()
    print('Page CLI tests passed')
