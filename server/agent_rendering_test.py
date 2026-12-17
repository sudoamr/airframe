"""Run: python3 server/agent_rendering_test.py /path/to/airside (fresh home).

Use ordinary, locally mapped site names: Chromium intentionally excludes IPs
and localhost from the default same-site main-frame reuse policy.
"""

import base64
import concurrent.futures
import http.client
import http.server
import os
import socket
import struct
import tempfile
import threading
import time

from session_test import server


class News(http.server.BaseHTTPRequestHandler):
    def log_message(self, format, *args):
        pass

    def do_GET(self):
        self.send_response(200)
        self.send_header('Content-Type', 'text/html; charset=utf-8')
        self.end_headers()
        self.wfile.write(b'''<!doctype html><title>News</title>
            <style>
            body {font:18px system-ui; background:white}
            article {height:210px; background:linear-gradient(white, skyblue)}
            </style>
            <button onclick="this.textContent='Saved'">Save</button>
            <main></main><script>
            document.onvisibilitychange=()=>document.body.dataset.changed='yes';
            for(let i=0; i<50; ++i) {
              const article=document.createElement('article');
              article.textContent='Headline '+i;
              document.querySelector('main').appendChild(article);
            }
            </script>''')


def screenshot(home, tab):
    conn = http.client.HTTPConnection('localhost')
    conn.sock = socket.socket(socket.AF_UNIX)
    conn.sock.settimeout(10)
    try:
        conn.sock.connect(home + '/server.sock')
        conn.request('GET', f'/tab/{tab}/shot?format=png&scale=css')
        response = conn.getresponse()
        image = response.read()
        assert response.status == 200, (response.status, image[:100])
        assert image.startswith(b'\x89PNG')
        assert struct.unpack('>II', image[16:24]) == (1000, 700)
        return image
    finally:
        conn.close()


def check(home, rpc, port):
    # Reserve the accelerated idle timeout for the final discard check.
    rpc('server.set_settings', memory_saver='off')

    def create(name):
        return rpc(
            'profile.create',
            name=name,
            install={'timezone': 'Asia/Tokyo', 'locale': 'ja'},
        )['id']

    def page(profile, domain='news'):
        return rpc(
            'tab.new',
            profile=profile,
            control='agent',
            wait='load',
            url=f'http://{domain}.test:{port}/',
            viewport={'width': 1000, 'height': 700},
        )['id']

    def evaluate(tab, script):
        return rpc('tab.eval', tab=tab, js=script)

    work = create('Work')
    first, second = page(work), page(work)
    other = page(create('Personal'))
    separate = page(work, 'separate')
    tabs = [first, second, other, separate]
    evaluate(first, 'localStorage.setItem("group","work"); true')
    assert evaluate(second, 'localStorage.group') == 'work'
    for tab in (other, separate):
        assert evaluate(tab, 'localStorage.getItem("group")') is None

    # Leave behind a large temporary heap and a small, live JS closure.
    # After both same-site tabs have been quiet through the reclaim window,
    # a timer and an animation frame must still reach the original document.
    # Don't assert a GC or a footprint: those are allocator decisions.
    assert (
        evaluate(
            first,
            '''
        const rows = Array.from({length: 6000000}, (_, i) => i + 0.5);
        const tail = rows.slice(-2);
        setTimeout(() => requestAnimationFrame(() => {
            document.body.dataset.tail = tail.join(',');
        }), 4700);
        rows.length;
        ''',
        )
        == 6000000
    )
    time.sleep(5.5)
    assert (
        evaluate(first, 'document.body.dataset.tail') == '5999998.5,5999999.5'
    )
    assert evaluate(second, 'document.body.dataset.tail || null') is None

    # DOM tools and a real click still work without a rasterized picture.
    rpc('input.click', tab=first, person='Reader', target='css=button')
    assert 'Saved' in rpc('tab.read', tab=first)['text']
    assert 'Saved' not in rpc('tab.read', tab=second)['text']
    before = screenshot(home, first)

    def scroll(tab):
        assert 'Headline 0' in rpc('tab.read', tab=tab)['text']
        return evaluate(
            tab,
            '''
            scrollTo(0,1800);
            await new Promise(done=>requestAnimationFrame(
                ()=>requestAnimationFrame(done)));
            return [scrollY,innerWidth,innerHeight,document.visibilityState];
        ''',
        )

    with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
        for state in pool.map(scroll, tabs):
            assert state == [1800, 1000, 700, 'visible'], state
        # Wait for the overlay scrollbar to fade before comparing pixels.
        time.sleep(2)
        frames = list(pool.map(lambda t: screenshot(home, t), tabs))
    assert before != frames[0]
    assert len(set(frames)) == 1, 'different screenshots at identical positions'
    time.sleep(1)
    assert screenshot(home, first) == frames[0], (
        'post-copy redraw changed pixels'
    )
    png = base64.b64decode(rpc('tab.screenshot', tab=second)['png'])
    scale = evaluate(second, 'devicePixelRatio')
    assert struct.unpack('>II', png[16:24]) == (1000 * scale, 700 * scale)

    # Request the same cold surface concurrently for a CSS and a device-pixel
    # request. Compare against the continuously rendered version of the same
    # document, not merely another cold page (both could be blank).
    time.sleep(2)
    visibility = evaluate(
        second,
        '''
        document.body.style.backgroundColor='navy';
        document.querySelectorAll('article')[9].textContent='Updated';
        await new Promise(done=>requestAnimationFrame(
            ()=>requestAnimationFrame(done)));
        return document.visibilityState;
        ''',
    )
    assert visibility == 'visible'
    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
        css = pool.submit(screenshot, home, second)
        native = base64.b64decode(rpc('tab.screenshot', tab=second)['png'])
        changed = css.result()
    assert changed != frames[1] and native != png
    rpc('tab.control', tab=second, paused=True)
    time.sleep(0.4)
    assert screenshot(home, second) == changed
    assert base64.b64decode(rpc('tab.screenshot', tab=second)['png']) == native
    rpc('tab.control', tab=second, paused=False)

    # Closing one tab during the redraw delay must not affect its sibling.
    rpc('tab.close', id=second)
    rpc('tab.control', tab=first, paused=True)
    rpc('tab.control', tab=first, paused=False)
    time.sleep(1)
    for tab in (first, other, separate):
        assert evaluate(
            tab,
            '''[scrollY,document.hidden,document.wasDiscarded,
            document.body.dataset.changed || null]''',
        ) == [1800, False, False, None]
    assert (
        evaluate(first, 'document.querySelector("button").textContent')
        == 'Saved'
    )

    # A discard must not fast-shutdown a renderer still serving another
    # page. Keep the first tab busy in a real tool call across two sweeps.
    sibling = page(work)
    assert evaluate(first, 'document.visibilityState') == 'visible'
    rpc('server.set_settings', memory_saver='balanced')
    result = evaluate(
        first,
        '''
        await new Promise(done=>setTimeout(done,4500));
        return [document.wasDiscarded,document.querySelector('button').textContent];
    ''',
    )
    assert result == [False, 'Saved']
    states = {tab['id']: tab for tab in rpc('tab.list')}
    assert states[first]['loaded'] and states[sibling].get('discarded')
    assert evaluate(sibling, 'document.wasDiscarded')
    assert evaluate(first, 'scrollY') == 1800


if __name__ == '__main__':
    os.environ['AIRSIDE_TEST_MEMORY_SAVER_S'] = '2'
    with http.server.ThreadingHTTPServer(('127.0.0.1', 0), News) as httpd:
        threading.Thread(target=httpd.serve_forever, daemon=True).start()
        try:
            with tempfile.TemporaryDirectory(dir='/tmp') as home:
                with server(
                    home, '--host-resolver-rules=MAP *.test 127.0.0.1'
                ) as rpc:
                    check(home, rpc, httpd.server_port)
        finally:
            httpd.shutdown()
    print('Agent rendering tests passed')
