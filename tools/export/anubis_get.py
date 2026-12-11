#!/usr/bin/env python3
# Fetch a Dryad file_stream URL by doing the Anubis proof-of-work a browser would do.
import sys, json, hashlib, time, urllib.parse, http.cookiejar, urllib.request
url, out = sys.argv[1], sys.argv[2]
UA='Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120 Safari/537.36'
def attempt():
    cj=http.cookiejar.CookieJar(); op=urllib.request.build_opener(urllib.request.HTTPCookieProcessor(cj))
    get=lambda u: op.open(urllib.request.Request(u, headers={'User-Agent':UA,'Accept':'text/html,*/*'}), timeout=300)
    r=get(url)
    if r.headers.get('content-type','').startswith('text/html'):
        body=r.read(); i=body.index(b'id="anubis_challenge"'); i=body.index(b'>',i)+1; j=body.index(b'</script>',i)
        ch=json.loads(body[i:j]); print('challenge json', json.dumps(ch)[:300], file=sys.stderr)
        c=ch['challenge']; rules=ch.get('rules') or {}
        if isinstance(c,str): rd=c; cid=None
        else: rd=c['randomData']; cid=c.get('id')
        d=rules.get('difficulty', (c.get('difficulty') if isinstance(c,dict) else 2) or 2)
        n=0; t0=time.time()
        while True:
            h=hashlib.sha256((rd+str(n)).encode()).hexdigest()
            if h.startswith('0'*d): break
            n+=1
        b=urllib.parse.urlsplit(url); q={'response':h,'nonce':n,'redir':url,'elapsedTime':int((time.time()-t0)*1000)+500}
        if cid: q['id']=cid
        r=get(f'{b.scheme}://{b.netloc}/.within.website/x/cmd/anubis/api/pass-challenge?'+urllib.parse.urlencode(q))
        print('solved', n, r.status, r.headers.get('content-type'), file=sys.stderr)
        if r.headers.get('content-type','').startswith('text/html'): raise RuntimeError('still html')
    tot=0
    with open(out,'wb') as f:
        while True:
            blk=r.read(1<<20)
            if not blk: break
            f.write(blk); tot+=len(blk)
    print('bytes',tot,file=sys.stderr)
for k in range(6):
    try: attempt(); break
    except Exception as e: print('attempt',k,'failed',repr(e),file=sys.stderr); time.sleep(5)
