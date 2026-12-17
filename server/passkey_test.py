"""macOS: python3 server/passkey_test.py /path/to/airside [--interactive]

Use a fresh profile on localhost. Only --interactive asks for macOS approval
(twice, to create and then use a test passkey).
"""

import http.server
import sys
import tempfile
import threading
import time

from session_test import server


class Page(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.send_response(200)
        self.send_header('Content-Type', 'text/html')
        self.end_headers()
        self.wfile.write(b'<title>Passkey test</title>')

    def log_message(self, format, *args):
        pass


def wait_for(read, timeout=5):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if value := read():
            return value
        time.sleep(0.05)
    raise AssertionError('Timed out waiting for WebAuthn')


def check(rpc, port, interactive):
    profile = rpc(
        'profile.create',
        name='Test',
        install={
            'timezone': 'Asia/Tokyo',
            'locale': 'ja',
        },
    )['id']
    tab = rpc(
        'tab.new', profile=profile, wait='load', url=f'http://localhost:{port}/'
    )['id']

    def evaluate(script):
        return rpc('tab.eval', tab=tab, js=script)

    def current():
        return next(t for t in rpc('tab.list') if t['id'] == tab)['dialog']

    def request(operation):
        evaluate(
            '''
            window.result = null;
            const publicKey = {challenge: crypto.getRandomValues(new Uint8Array(32))};
            if ("OP" === "create") Object.assign(publicKey, {
                rp: {name: 'Local test'},
                user: {name: 'test', displayName: 'Test', id: new Uint8Array([1])},
                pubKeyCredParams: [{type: 'public-key', alg: -7}],
                authenticatorSelection: {authenticatorAttachment: 'platform',
                    residentKey: 'required', userVerification: 'required'}
            });
            window.abort = new AbortController();
            navigator.credentials.OP({publicKey, signal: abort.signal}).then(
                key => window.result = key.id,
                error => window.result = error.name);
            true
        '''.replace('OP', operation)
        )
        dialog = wait_for(lambda: current() or evaluate('window.result'))
        assert isinstance(dialog, dict) and dialog['kind'] == 'passkey', dialog
        assert (
            'localhost' in dialog['title']
            and 'Touch ID' not in dialog['message']
        )
        return dialog

    def answer(dialog, accept):
        rpc('tab.dialog', tab=tab, id=dialog['id'], accept=accept)
        return wait_for(
            lambda: evaluate('window.result'), 60 if interactive else 5
        )

    missing = request('get')
    assert 'passkey_qr' not in missing
    if missing.get('phone'):
        assert missing['phone'] in ('permission', 'qr', 'off', 'denied')
        assert missing['accept'] == 'Cancel'
        if missing['phone'] == 'qr':
            code = rpc('tab.passkey_qr', tab=tab, id=missing['id'])
            assert code.startswith('FIDO:/') and code[6:].isdigit()
    else:
        assert missing['accept'] == 'Close' and 'No matching' in missing['title']
    assert answer(missing, False) == 'NotAllowedError'
    rpc('tab.passkey_qr', tab=tab, id=missing['id'], expect_error=True)
    create = request('create')
    assert 'Continue' in create['accept'] and 'phone' not in create, create
    rpc('tab.passkey_qr', tab=tab, id=create['id'], expect_error=True)
    rpc('tab.dialog', tab=tab, id=missing['id'], accept=True, expect_error=True)
    assert current() == create
    assert answer(create, False) == 'NotAllowedError'
    request('create')
    evaluate('window.abort.abort(); true')
    wait_for(lambda: not current())
    assert evaluate('window.result') == 'AbortError'
    if interactive:
        credential = answer(request('create'), True)
        assert len(credential) > 24, credential
        assert answer(request('get'), True) == credential


if __name__ == '__main__':
    with http.server.ThreadingHTTPServer(('127.0.0.1', 0), Page) as httpd:
        threading.Thread(target=httpd.serve_forever, daemon=True).start()
        try:
            with (
                tempfile.TemporaryDirectory(dir='/tmp') as home,
                server(home) as rpc,
            ):
                check(rpc, httpd.server_port, '--interactive' in sys.argv)
        finally:
            httpd.shutdown()
    print('Passkey tests passed')
