#!/usr/bin/env python3
"""announce.py - post a release's summary to Mastodon and Bluesky.

Run by .github/workflows/announce.yml when a release - not a pre-release,
so never a test or dev build - is published, and by hand to try it:

    python3 tools/announce.py --tag v2026.12.3 --dry-run

The post is the first paragraph of the release notes, the version in
front and the release's link after it. Where that is too long for a
network, the first sentence is used instead, and failing that the text is
cut at a word with an ellipsis. Write the first paragraph to fit 300
characters with the link and both networks get it whole.

X was planned too and left out in December 2026: its API no longer has
a free tier.

Each network is posted to only if its secrets are set, so they can be
switched on one at a time; one that fails does not stop the others, and
the script exits non-zero if any did. Standard library only.

    Mastodon  MASTODON_INSTANCE (https://...), MASTODON_TOKEN
              (an application with the write:statuses scope)
    Bluesky   BLUESKY_HANDLE, BLUESKY_APP_PASSWORD (an app password,
              never the account's own), BLUESKY_PDS (optional)

The release notes come from GitHub's API by tag unless --body-file or
RELEASE_BODY gives them. Nothing about anybody is sent anywhere: the
only data in a request is the post itself and the credentials it is
signed with.
"""

import argparse
import datetime
import json
import os
import re
import sys
import urllib.error
import urllib.parse
import urllib.request

REPO = 'MullionOS/mullion'
UA = 'Mullion-announce'
LINK_WEIGHT = 23          # what Mastodon counts any link as


# ---- the text ---------------------------------------------------------

def summary_of(body):
    """The release notes' first paragraph, as one line of plain text."""
    para = []
    for line in body.replace('\r', '').split('\n'):
        s = line.strip()
        if not s:
            if para:
                break
            continue
        if s.startswith('#') and not para:
            continue                        # a heading before the text
        para.append(s)
    text = ' '.join(para)
    text = re.sub(r'\[([^\]]*)\]\([^)]*\)', r'\1', text)   # [text](url)
    text = re.sub(r'[*_`]', '', text)
    return re.sub(r'\s+', ' ', text).strip()


def first_sentence(text):
    m = re.match(r'(.+?[.!?])(\s|$)', text)
    return m.group(1) if m else text


def compose(tag, summary, url, limit, link_weight):
    """The post for a network that allows LIMIT characters and counts a
    link as LINK_WEIGHT of them (None: as long as it is)."""
    version = tag[1:] if tag.startswith('v') else tag
    weight = len(url) if link_weight is None else link_weight
    # "Mullion 2026.12.3: Mullion now ..." says the name twice
    head = ('Release %s: ' if summary.lower().startswith('mullion')
            else 'Mullion %s: ') % version

    def fits(t):
        return len(t) - len(url) + weight <= limit

    for body in (summary, first_sentence(summary)):
        t = '%s%s\n\n%s' % (head, body, url)
        if fits(t):
            return t
    room = limit - weight - len(head) - len('…\n\n')
    cut = summary[:max(room, 0)].rsplit(' ', 1)[0].rstrip(',;:')
    return '%s%s…\n\n%s' % (head, cut, url)


# ---- HTTP -------------------------------------------------------------

def request(method, url, headers=None, data=None):
    req = urllib.request.Request(url, data=data, method=method,
                                 headers=dict(headers or {}))
    req.add_header('User-Agent', UA)
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            return r.status, r.read()
    except urllib.error.HTTPError as e:
        return e.code, e.read()


def release(tag):
    """(body, html_url) of the release with this tag, from GitHub."""
    h = {'Accept': 'application/vnd.github+json'}
    if os.environ.get('GITHUB_TOKEN'):
        h['Authorization'] = 'Bearer ' + os.environ['GITHUB_TOKEN']
    st, b = request('GET', 'https://api.github.com/repos/%s/releases/tags/%s'
                    % (REPO, urllib.parse.quote(tag)), h)
    if st != 200:
        raise SystemExit('announce: no release %s on GitHub (%d)' % (tag, st))
    j = json.loads(b)
    if j.get('prerelease') or j.get('draft'):
        raise SystemExit('announce: %s is a pre-release or a draft, which is '
                         'not announced' % tag)
    return j.get('body') or '', j['html_url']


# ---- Mastodon ---------------------------------------------------------

def post_mastodon(text, tag):
    env = os.environ
    base = env['MASTODON_INSTANCE'].rstrip('/')
    st, b = request('POST', base + '/api/v1/statuses', {
        'Authorization': 'Bearer ' + env['MASTODON_TOKEN'],
        'Content-Type': 'application/x-www-form-urlencoded',
        # the same release twice is one post, should the job be re-run
        'Idempotency-Key': 'mullion-release-' + tag,
    }, urllib.parse.urlencode({'status': text,
                               'visibility': 'public'}).encode())
    if st not in (200, 201):
        raise RuntimeError('Mastodon answered %d: %s' % (st, b[:300]))
    return json.loads(b).get('url', '')


# ---- Bluesky ----------------------------------------------------------

def card_of(url):
    """The link card a page offers: its Open Graph title, description and
    image, which is what Mastodon reads off the page by itself and what a
    Bluesky post has to carry. Missing tags are empty strings."""
    st, b = request('GET', url, {'Accept': 'text/html'})
    html = b.decode('utf-8', 'replace') if st == 200 else ''
    card = {}
    for key in ('title', 'description', 'image'):
        m = re.search(r'<meta[^>]+property=["\']og:%s["\'][^>]*>' % key,
                      html)
        c = re.search(r'content=["\']([^"\']*)["\']', m.group(0)) if m \
            else None
        card[key] = (c.group(1).replace('&amp;', '&').replace('&#39;', "'")
                     .replace('&quot;', '"') if c else '')
    return card


def fetch_image(url):
    """(bytes, content type) of an image, or None past Bluesky's limit."""
    req = urllib.request.Request(url, headers={'User-Agent': UA})
    with urllib.request.urlopen(req, timeout=30) as r:
        data = r.read(1000001)
        kind = r.headers.get('Content-Type', 'image/png').split(';')[0]
    return None if len(data) > 1000000 else (data, kind)


def post_bluesky(text, url):
    env = os.environ
    pds = env.get('BLUESKY_PDS', 'https://bsky.social').rstrip('/')
    st, b = request('POST', pds + '/xrpc/com.atproto.server.createSession',
                    {'Content-Type': 'application/json'},
                    json.dumps({'identifier': env['BLUESKY_HANDLE'],
                                'password': env['BLUESKY_APP_PASSWORD']})
                    .encode())
    if st != 200:
        raise RuntimeError('Bluesky sign-in answered %d: %s' % (st, b[:300]))
    s = json.loads(b)
    # A link is plain text on Bluesky unless a facet says where it is,
    # in BYTES of the UTF-8 text rather than in characters.
    raw = text.encode('utf-8')
    at = raw.rfind(url.encode('utf-8'))
    record = {
        '$type': 'app.bsky.feed.post',
        'text': text,
        'createdAt': datetime.datetime.now(datetime.timezone.utc)
        .strftime('%Y-%m-%dT%H:%M:%S.%f')[:-3] + 'Z',
        'langs': ['en'],
    }
    if at >= 0:
        record['facets'] = [{
            'index': {'byteStart': at, 'byteEnd': at + len(url.encode())},
            'features': [{'$type': 'app.bsky.richtext.facet#link',
                          'uri': url}],
        }]
    # And the card under the post, which Bluesky shows only when the post
    # brings it: the release page's own title, description and image. A
    # card that cannot be built leaves the post as it was, link and all.
    try:
        card = card_of(url)
        external = {'uri': url, 'title': card['title'] or url,
                    'description': card['description']}
        img = fetch_image(card['image']) if card['image'] else None
        if img:
            st, b = request('POST', pds + '/xrpc/com.atproto.repo.uploadBlob',
                            {'Authorization': 'Bearer ' + s['accessJwt'],
                             'Content-Type': img[1]}, img[0])
            if st == 200:
                external['thumb'] = json.loads(b)['blob']
        record['embed'] = {'$type': 'app.bsky.embed.external',
                           'external': external}
    except Exception as e:
        print('announce: no link card for Bluesky - %s' % e)
    st, b = request('POST', pds + '/xrpc/com.atproto.repo.createRecord', {
        'Authorization': 'Bearer ' + s['accessJwt'],
        'Content-Type': 'application/json',
    }, json.dumps({'repo': s['did'], 'collection': 'app.bsky.feed.post',
                   'record': record}).encode())
    if st != 200:
        raise RuntimeError('Bluesky answered %d: %s' % (st, b[:300]))
    rkey = json.loads(b)['uri'].rsplit('/', 1)[-1]
    return 'https://bsky.app/profile/%s/post/%s' % (env['BLUESKY_HANDLE'],
                                                     rkey)


# ---- the run ----------------------------------------------------------

NETWORKS = [
    # name, limit, link weight, secrets
    ('Mastodon', 500, LINK_WEIGHT, ('MASTODON_INSTANCE', 'MASTODON_TOKEN')),
    ('Bluesky', 300, None, ('BLUESKY_HANDLE', 'BLUESKY_APP_PASSWORD')),
]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--tag', required=True)
    ap.add_argument('--url', help="the release's page; from GitHub if absent")
    ap.add_argument('--body-file', help='the release notes, from a file')
    ap.add_argument('--dry-run', action='store_true',
                    help='print each post, send nothing')
    a = ap.parse_args()

    body = os.environ.get('RELEASE_BODY') or None
    url = a.url
    if a.body_file:
        body = open(a.body_file, encoding='utf-8').read()
    if body is None or not url:
        b, u = release(a.tag)
        body = b if body is None else body
        url = url or u
    summary = summary_of(body)
    if not summary:
        raise SystemExit('announce: the release notes have no first '
                         'paragraph to post')

    failed = 0
    for name, limit, weight, keys in NETWORKS:
        text = compose(a.tag, summary, url, limit, weight)
        if a.dry_run:
            print('--- %s (%d characters, the link counted as %s)\n%s\n'
                  % (name, len(text) - len(url)
                     + (len(url) if weight is None else weight),
                     'itself' if weight is None else weight, text))
            if name == 'Bluesky':
                card = card_of(url)
                print('    card: %s\n          %s\n          image %s\n'
                      % (card['title'] or url, card['description'],
                         card['image'] or 'none'))
            continue
        missing = [k for k in keys if not os.environ.get(k)]
        if missing:
            print('announce: %s skipped - %s not set' % (name,
                                                       ', '.join(missing)))
            continue
        try:
            where = (post_mastodon(text, a.tag) if name == 'Mastodon'
                     else post_bluesky(text, url))
            print('announce: posted to %s: %s' % (name, where))
        except Exception as e:                   # one network, not all
            print('announce: %s FAILED - %s' % (name, e))
            failed += 1
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
