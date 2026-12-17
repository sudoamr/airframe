"""python3 server/page_cli_test.py /path/to/airside [separate CLI build]."""

import http.server
import json
import os
from pathlib import Path
import re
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
          <input type=file multiple accept="image/*" id=files>
          <label for=hidden>Add photo</label><input id=hidden type=file hidden>
          <div id=zone ondragover="event.preventDefault()" ondrop="event.preventDefault();
            this.textContent='Dropped '+event.isTrusted+' '+Array.from(event.dataTransfer.files,
            f => f.name+':'+f.type+':'+f.size).join(',')">Drop photos</div>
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

    first, second = [Path(home) / name for name in ('a b.png', 'two.jpg')]
    first.write_bytes(b'abc')
    second.write_bytes(b'1234')
    assert 'not a readable file' in page('upload', 'css=#files', home, error=True)
    assert not json.loads(page('prompts', '--json'))
    page('upload', 'css=#files', first, second)
    snapshot = page('read')
    assert 'image/*' in snapshot and 'a b.png, two.jpg' in snapshot, snapshot
    photo = re.search(r'\[(\d+) file: Add photo', snapshot)
    assert photo, snapshot
    page('upload', '@' + photo[1], first)
    assert 'a b.png' in page('eval', 'document.querySelector("#hidden").files[0].name')
    zone = re.search(r'\[(\d+) drop\]', snapshot)
    assert zone, snapshot
    page('drop', '@' + zone[1], first, second)
    assert 'Dropped true a b.png:image/png:3,two.jpg:image/jpeg:4' in page('read')
    assert 'did not accept' in page('drop', 'css=#ask', first, error=True)


if __name__ == '__main__':
    with http.server.HTTPServer(('127.0.0.1', 0), Page) as web:
        threading.Thread(target=web.serve_forever, daemon=True).start()
        with tempfile.TemporaryDirectory(dir='/tmp') as home, server(home) as rpc:
            check(home, rpc, f'http://127.0.0.1:{web.server_port}/')
        web.shutdown()
    print('Page CLI tests passed')
