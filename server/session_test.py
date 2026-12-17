"""Run with python3 server/session_test.py /path/to/airside (uses a fresh home)."""

import contextlib
import http.client
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time


@contextlib.contextmanager
def server(home, *flags):
    process = subprocess.Popen(
        [sys.argv[1], 'server', 'run', *flags],
        env={**os.environ, 'AIRSIDE_HOME': home},
    )
    path = str(Path(home) / 'server.sock')

    def rpc(method, expect_error=False, **params):
        conn = http.client.HTTPConnection('localhost')
        conn.sock = socket.socket(socket.AF_UNIX)
        conn.sock.settimeout(15)
        try:
            conn.sock.connect(path)
            conn.request(
                'POST', '/rpc', json.dumps(dict(method=method, params=params))
            )
            reply = json.loads(conn.getresponse().read())
        finally:
            conn.close()
        assert ('error' in reply) == expect_error, (method, reply)
        return reply.get('result')

    try:
        for _ in range(200):
            if Path(path).is_socket():
                break
            assert process.poll() is None
            time.sleep(0.05)
        yield rpc
        rpc('server.quit')
    finally:
        try:
            process.wait(timeout=8)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


def test(home):
    with server(home) as rpc:
        assert not rpc('profile.list')
        rpc('tab.new', url='about:blank', expect_error=True)
        install = {
            'timezone': 'Asia/Tokyo',
            'locale': 'ja',
        }  # no external lookup
        work, personal = [
            rpc('profile.create', name=name, install=install)['id']
            for name in ('Work', 'Personal')
        ]
        first = rpc(
            'tab.new', profile=work, url='data:text/html,work', wait='load'
        )
        session = first['board']
        rpc('tab.new', board=session, url='about:blank', expect_error=True)
        second = rpc(
            'tab.new',
            profile=personal,
            board=session,
            url='data:text/html,personal',
            wait='load',
        )
        assert second['board'] == session and second['profile'] == personal
        detail = rpc('board.get', id=session)
        assert set(detail['containers']) == {work, personal}
        assert set(detail['open_tabs']) == {first['id'], second['id']}
        assert len(detail['nodes']) == 2
        assert len(rpc('board.list')) == 1
        rpc('board.rename', id=session, title='Shared session')
        rpc('tab.close', id=second['id'])
        rpc('tab.new', profile=work, page=second['page'], expect_error=True)
        # Wait for the new renderer before the fixture stops the server.
        reopened = rpc('tab.new', page=second['page'], wait='load')
        assert (
            rpc('tab.eval', tab=reopened['id'], js='document.body.innerText')
            == 'personal'
        )
        assert reopened['profile'] == personal and reopened['board'] == session
    # The group id is shared; the two page histories are not copied across.
    histories = list((Path(home) / 'Chrome').glob('*/Airside Boards.json'))
    assert len(histories) == 2
    for history in histories:
        contents = history.read_text()
        assert ('data:text/html,work' in contents) != (
            'data:text/html,personal' in contents
        )
    with server(home) as rpc:
        detail = rpc('board.get', id=session)
        assert detail['title'] == 'Shared session'
        assert len(detail['containers']) == 2
        assert len(detail['open_tabs']) == 2
        rpc('board.close', id=session)
        assert not rpc('board.get', id=session)['open_tabs']
        rpc('profile.delete', id=work)
        detail = rpc('board.get', id=session)
        assert detail['containers'] == [personal]
        assert all(page['profile'] == personal for page in detail['nodes'])
        assert detail['nodes']
    with server(home) as rpc:
        # No surviving part has the original private history ID.
        assert rpc('board.get', id=session)['containers'] == [personal]
        rpc('board.forget', id=session)
        assert not rpc('board.list')
        rpc('profile.delete', id=personal)
        assert not rpc('profile.list')
    with server(home) as rpc:
        assert not rpc('profile.list') and not rpc('board.list')


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(
        prefix='airside-test-', dir='/tmp'
    ) as folder:
        test(folder)
    print('Session container tests passed')
