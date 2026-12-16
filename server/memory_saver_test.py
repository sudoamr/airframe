"""Run with python3 server/memory_saver_test.py /path/to/airside (fresh home)."""

import os
import tempfile
import time

from session_test import server


def check(rpc):
    profile = rpc(
        'profile.create',
        name='Test',
        install={'timezone': 'Asia/Tokyo', 'locale': 'ja'},
    )['id']
    rpc('server.set_settings', memory_saver='maximum')

    def page(name, script='', control='person'):
        return rpc(
            'tab.new',
            profile=profile,
            url=(
                f'data:text/html,<title>{name}</title><script>'
                'document.onvisibilitychange=()=>{if(document.hidden)'
                'document.documentElement.dataset.hidden="yes"};'
                f'{script}</script>'
            ),
            control=control,
            wait='load',
        )

    idle = page('Idle')
    warm = page('Warm')
    agent = page('Worker', control='agent')
    draft = page('Draft', 'window.onbeforeunload=()=>"draft"')
    changed = page('Inbox', 'setTimeout(()=>document.title="New mail",3000)')
    active = page('Active')

    def read(tab, js):
        return rpc('tab.eval', tab=tab['id'], js=js)

    # The first stage must stop painting without replacing the document.
    time.sleep(10)
    for page_info in (idle, warm):
        node = rpc('board.get', id=page_info['board'])['nodes'][0]
        assert node['shot'] and node['vector']
    assert read(warm, 'document.documentElement.dataset.hidden') == 'yes'
    assert read(warm, '[document.hidden, document.wasDiscarded]') == [
        False,
        False,
    ]
    assert read(active, 'document.title') == 'Active'
    assert not read(agent, 'document.hidden')
    deadline = time.monotonic() + 12
    while True:
        tabs = {tab['id']: tab for tab in rpc('tab.list')}
        if tabs[idle['id']].get('discarded'):
            break
        assert time.monotonic() < deadline, 'idle page did not sleep'
        time.sleep(0.5)
    for tab in (warm, agent, draft, changed, active):
        assert tabs[tab['id']]['loaded'], tab['title']
    assert tabs[changed['id']]['title'] == 'New mail'
    assert not tabs[idle['id']]['loaded']
    assert read(idle, '[document.title, document.wasDiscarded]') == [
        'Idle',
        True,
    ]
    detail = rpc('board.get', id=idle['board'])
    assert detail['open_tabs'] == [idle['id']]
    assert [node['id'] for node in detail['nodes']] == [idle['page']]
    rpc('server.set_settings', memory_saver='off')
    time.sleep(4)
    assert not read(warm, 'document.wasDiscarded')


if __name__ == '__main__':
    os.environ.pop('AIRSIDE_TEST_MEMORY_SAVER_S', None)
    with tempfile.TemporaryDirectory(
        prefix='airside-memory-', dir='/tmp'
    ) as home:
        with server(home) as rpc:
            check(rpc)
    print('Memory Saver tests passed')
