"""python3 server/page_cli_test.py /path/to/airside [separate CLI build]."""

import http.server
import json
import os
from pathlib import Path
import re
import socket
import subprocess
import sys
import tempfile
import threading
import time

from session_test import server


class Page(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.send_response(200)
        self.send_header('Content-Type', 'text/html; charset=utf-8')
        self.end_headers()
        if self.path == '/storage':
            # Use different sites on loopback, both secure contexts.
            assert isinstance(self.server, http.server.HTTPServer)
            self.wfile.write(f"""<!doctype html><body style="margin:0">
              <iframe src="http://localhost:{self.server.server_port}/request"></iframe>
              <p id=result>Waiting</p>
              <script>onmessage = e => result.textContent = e.data</script>""".encode())
            return
        if self.path == '/request':
            self.wfile.write(b"""<!doctype html><button style="width:250px;height:110px"
              onclick="document.requestStorageAccess().then(
                () => parent.postMessage('Allowed', '*'),
                () => parent.postMessage('Blocked', '*'))">Ask</button>""")
            return
        self.wfile.write(b"""<!doctype html><title>Test tab</title>
          <a id=next href="/other" target="_blank">New tab</a>
          <button id=save onclick="setTimeout(() => this.textContent='Receipt 4074', 600)">Save</button>
          <button id=delay onclick="setTimeout(() => { this.id='done';
            this.textContent='Ready now' }, 350)">Start</button>
          <input id=search onkeydown="if(event.key==='Enter')document.title=this.value">
          <button id=ask onclick="this.textContent=prompt('Name?', 'Initial')">Ask</button>
          <button id=geo onclick="navigator.geolocation.getCurrentPosition(()=>{})">Location</button>
          <button id=camera onclick="navigator.mediaDevices.getUserMedia({video:true})
            .catch(e => this.textContent='Camera '+e.name)">Test camera</button>
          <input type=file multiple accept="image/*" id=files>
          <label for=hidden>Add photo</label><input id=hidden type=file hidden>
          <div id=zone ondragover="event.preventDefault()" ondrop="event.preventDefault();
            this.textContent='Dropped '+event.isTrusted+' '+Array.from(event.dataTransfer.files,
            f => f.name+':'+f.type+':'+f.size).join(',')">Drop photos</div>
          <div draggable=true style="width:110px;height:45px"
            ondragstart="event.dataTransfer.setData('text/plain','Card')">Move me</div>
          <div style="width:250px;height:75px" ondragover="event.preventDefault()"
            ondrop="event.preventDefault(); this.textContent='Moved '+event.isTrusted+' '+
              event.dataTransfer.getData('text/plain')">Move here</div>
          <select><option>Pear</option><option>Apple</option></select>
        """)

    def log_message(self, format, *args):
        pass


def viewer_input(home, tab, rpc):
    # A local /stream viewer: send just two short, masked WebSocket frames.
    with socket.socket(socket.AF_UNIX) as viewer:
        viewer.settimeout(3)
        viewer.connect(str(Path(home) / 'server.sock'))
        viewer.sendall((
            f'GET /stream/{tab} HTTP/1.1\r\nHost: localhost\r\n'
            'Connection: Upgrade\r\nUpgrade: websocket\r\n'
            'Sec-WebSocket-Version: 13\r\n'
            'Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n'
        ).encode())
        assert b'101' in viewer.recv(256)
        for event in [dict(t='hello'), dict(t='key', e='down', key='Tab')]:
            data = json.dumps(event).encode()
            mask = os.urandom(4)
            viewer.sendall(bytes([129, 128 + len(data)]) + mask + bytes(
                b ^ mask[i % 4] for i, b in enumerate(data)))
        for _ in range(50):
            state, = rpc('tab.list', id=tab)
            if state['paused'] and state.get('last_human', {}).get('action') == 'keyboard':
                return
            time.sleep(0.02)
        raise AssertionError("viewer input did not pause the agent")


def check(home, rpc, url):
    def cli(*args, error=False):
        result = subprocess.run(
            [sys.argv[-1], *args], env={**os.environ, 'AIRSIDE_HOME': home},
            capture_output=True, text=True, timeout=15,
        )
        assert bool(result.returncode) == error, (args, result)
        return result.stderr if error else result.stdout

    for command in set(re.findall(r'^  airside (\w+)', cli('help', 'pages'), re.M)):
        help_text = cli(command, '--help')
        assert 'airside ' + command + ' ' in help_text, help_text
        assert help_text == cli('help', command)
    assert '--until' in cli('help', 'click')
    assert '--id=' in cli('permission', '--help')
    assert not rpc('tab.list')
    profile = rpc('profile.create', name='Test', install={'timezone': 'Asia/Tokyo', 'locale': 'en-US'})
    opened = json.loads(cli('open', '--profile', profile['id'], url, '--read', '--json'))
    assert 'Start' in opened['text']
    tab = opened['tab']

    def page(*args, **kwargs):
        return cli('-t', tab, *args, **kwargs)

    child = json.loads(page('click', 'css=#next', '--until=Start', '--json'))
    assert child['tab'] != tab and child['url'].endswith('/other'), child
    viewer_input(home, tab, rpc)
    listing = cli('ls')
    assert 'last user activity: keyboard' in listing and 'paused by user' in listing
    assert 'airside take' in page('click', 'css=#ask', error=True)
    assert 'airside take' in page('go', url + 'wrong', error=True)
    assert 'airside take' in page('reload', error=True)
    state = json.loads(page('read', '--json'))
    assert state['paused'] and state['last_human']['since_action']
    assert set(state['last_human']) == {'action', 'at', 'since_action'}
    takeover = page('take')
    assert 'agent has control' in takeover and 'last user activity: keyboard' in takeover
    assert 'last user activity' not in page('read')
    assert 'last user activity: keyboard' in cli('ls')
    taken = json.loads(page('take', '--json'))
    assert taken['last_human']['action'] == 'keyboard' and not taken['last_human']['since_action']
    assert taken['control'] == 'agent' and not taken['paused']
    assert taken['url'] == url and not taken['prompts'] and 'Start' in taken['text']
    rpc('tab.control', tab=tab, paused=True)
    rpc('tab.control', tab=tab, paused=False)
    assert 'since last agent action' in page('read')
    handoff = rpc('tab.show', tab=tab, message='Test', wait=False)
    rpc('show.open', id=handoff['id'])
    assert 'handoff' in page('take', error=True)
    assert json.loads(page('read', '--json'))['handoff']
    rpc('show.done', id=handoff['id'])
    assert 'needs --until' in page('click', 'css=#delay', '--timeout', '0', error=True)
    assert 'Receipt 4074' in page('click', 'css=#save', '--read')
    assert 'Ready now' in page('click', 'css=#delay', '--until', 'Ready now')
    assert json.loads(page('read', '--until=css=#done', '--json'))['tab'] == tab
    assert 'timed out' in page('read', '--until=never', '--timeout=0.2', error=True)
    result = page('type', 'css=#search', 'Tulip', '--submit', '--read', '--json')
    assert json.loads(result)['title'] == 'Tulip', result
    assert 'Start' in page('reload', '--read')
    assert '--help' in page('type', 'css=#search', '--read', '--', '--help')
    assert '--help--read' in page('type', '--read', '--', '--read')
    check_prompts(page, tab)
    check_files_and_drag(page, home)
    check_storage(page, url)


def check_prompts(page, tab):
    assert 'interrupted' in page('click', 'css=#ask', '--until=never', error=True)
    assert 'Name?' in page('prompts')
    question = page('read')
    assert 'Initial' in question and 'pauses the page' in question
    assert f'airside dialog dismiss -t {tab} --id=' in question
    state = json.loads(page('read', '--json'))
    dialog = state['prompts']['dialog']
    assert state['blocked'] and dialog['kind'] == 'prompt', state
    assert 'no matching' in page('dialog', 'dismiss', '--id=9999', error=True)
    assert 'Orchid' in page('dialog', 'accept', 'Orchid', '--id', str(dialog['id']), '--read')
    assert json.loads(page('prompts', '--json')) == {}
    assert 'Permission:' in page('click', 'css=#geo')
    permission = json.loads(page('prompts', '--json'))['permission_prompt']
    question = page('read')
    assert permission['requests'] and permission['title'] in question
    for choice in ['allow', 'block', 'dismiss']:
        assert f'airside permission {choice} -t {tab} --id={permission["id"]} --read' in question
    page('permission', 'block', '--id=' + str(permission['id']))
    assert not json.loads(page('prompts', '--json'))
    camera = json.loads(page('click', 'css=#camera', '--read', '--json'))
    request = camera['prompts']['permission_prompt']
    assert 'camera' in str(request['requests']).lower(), request
    assert 'Camera NotAllowedError' in page('permission', 'block', '--until=Camera NotAllowedError')
    if sys.platform == 'darwin':
        assert 'Apple' in page('click', 'css=select')
        page('menu', 'Apple')
        assert 'Apple' in page('read')


def check_files_and_drag(page, home):
    first, second = [Path(home) / name for name in ('a b.png', 'two.jpg')]
    first.write_bytes(b'abc')
    second.write_bytes(b'1234')
    assert 'not a readable file' in page('upload', 'css=#files', home, error=True)
    assert not json.loads(page('prompts', '--json'))
    picker = json.loads(page('click', 'css=#files', '--read', '--json'))['prompts']['dialog']
    assert picker['kind'] == 'file' and picker['mode'] == 'open_multiple'
    assert 'a b.png' in page('dialog', 'accept', first, '--id', str(picker['id']), '--read')
    snapshot = page('upload', 'css=#files', first, second, '--read')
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
    source = re.search(r'\[(\d+) drag\] Move me', snapshot)
    destination = re.search(r'\[(\d+) drop\] Move here', snapshot)
    assert source and destination, snapshot
    assert 'Moved true Card' in page('drag', '@' + source[1], '@' + destination[1], '--read')


def check_storage(page, url):
    page('go', url + 'storage', '--wait=load')
    # Click the cross-site iframe's button in viewport coordinates.
    result = json.loads(page('click', '90,70', '--read', '--json'))
    request = result['prompts']['permission_prompt']
    assert request['types'] == ['StorageAccess'] and 'localhost' in request['title'], request
    assert 'Blocked' in page('permission', 'block', '--id', str(request['id']), '--until=Blocked')


if __name__ == '__main__':
    with http.server.ThreadingHTTPServer(('127.0.0.1', 0), Page) as web:
        threading.Thread(target=web.serve_forever, daemon=True).start()
        with tempfile.TemporaryDirectory(dir='/tmp') as home, server(
            home, '--use-fake-device-for-media-stream'
        ) as rpc:
            check(home, rpc, f'http://127.0.0.1:{web.server_port}/')
        web.shutdown()
    print('Page CLI tests passed')
