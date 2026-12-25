#!/usr/bin/env python3
import argparse, base64, json, os, re, subprocess, sys, time, urllib.request, urllib.error, shlex
from pathlib import Path
BASE=Path(__file__).resolve().parent; STATE=BASE/'state'; STATE.mkdir(exist_ok=True)
TOKEN_FILE=Path.home()/'.bashrc'; TYPE='g6-standard-6'; REGION='ap-southeast'; IMAGE='linode/ubuntu24.04'; PRICE_HOUR=0.144
NAME='v422bench'
def token():
    if os.environ.get('LINODE_CLI_TOKEN'): return os.environ['LINODE_CLI_TOKEN'].strip()
    lines=[l for l in TOKEN_FILE.read_text().splitlines() if re.match(r'\s*(?:export\s+)?LINODE_CLI_TOKEN=',l)]
    if len(lines)!=1: raise SystemExit('expected one LINODE_CLI_TOKEN')
    v=lines[0].split('=',1)[1].strip().strip('"').strip("'")
    if not re.fullmatch(r'[0-9a-f]{64}',v): raise SystemExit('invalid token')
    return v
def api(method,path,body=None):
    data=json.dumps(body).encode() if body is not None else None
    req=urllib.request.Request('https://api.linode.com/v4'+path,method=method,data=data,headers={'Authorization':'Bearer '+token(),'Content-Type':'application/json'})
    try:
        with urllib.request.urlopen(req,timeout=60) as r:
            raw=r.read(); return r.status, json.loads(raw) if raw else {}
    except urllib.error.HTTPError as e:
        raw=e.read()
        try: p=json.loads(raw) if raw else {}
        except Exception: p={'raw':raw[:300].decode(errors='replace')}
        return e.code,p
def sf(n=NAME): return STATE/f'{n}.json'
def load_state(n=NAME): return json.loads(sf(n).read_text())
def save_state(n,d): sf(n).write_text(json.dumps(d,indent=2)+'\n')
def ensure_key():
    k=STATE/'id_ed25519'
    if not k.exists(): subprocess.run(['ssh-keygen','-q','-t','ed25519','-N','','-f',str(k),'-C','nift-v422-campaign'],check=True)
    return k
def create():
    if sf().exists(): print('exists',load_state()['id']); return
    key=ensure_key(); pub=key.with_suffix('.pub').read_text().strip(); hk=STATE/'hostkey'
    if not hk.exists(): subprocess.run(['ssh-keygen','-q','-t','ed25519','-N','','-f',str(hk),'-C','nift-v422-campaign-host'],check=True)
    hkdata=hk.read_text(); hp=hk.with_suffix('.pub').read_text().strip()
    ud=f'''#cloud-config
ssh_deletekeys: true
ssh_genkeytypes: []
ssh_keys:
  ed25519_private: |
{chr(10).join('    '+l for l in hkdata.splitlines())}
  ed25519_public: {hp}
disable_root: false
ssh_pwauth: false
users:
  - name: root
    ssh_authorized_keys:
      - {pub}
write_files:
  - path: /etc/ssh/sshd_config.d/10-campaign.conf
    content: |
      Port 22
      Port 443
      PasswordAuthentication no
      PermitRootLogin prohibit-password
runcmd:
  - systemctl disable --now ssh.socket || true
  - systemctl enable ssh.service
  - systemctl restart ssh.service
'''
    pw=base64.urlsafe_b64encode(os.urandom(30)).decode().rstrip('=')+'Aa1!'
    now=time.time(); label='nift-v422-campaign-'+time.strftime('%m%d%H%M',time.gmtime(now))
    body={'type':TYPE,'region':REGION,'image':IMAGE,'label':label,'tags':['nift-v422-campaign',f'ttl-{int(now+6*3600)}'],'root_pass':pw,'booted':True,'metadata':{'user_data':base64.b64encode(ud.encode()).decode()}}
    code,resp=api('POST','/linode/instances',body)
    if code!=200: raise SystemExit(f'create failed {code}: {resp}')
    ip=next(x for x in resp['ipv4'] if ':' not in x)
    st={'id':resp['id'],'label':label,'type':resp['type'],'region':resp['region'],'ip':ip,'created':now,'key':str(key),'known_hosts':str(STATE/'known'),'hostkey':str(hk),'port':22,'status':'created'}
    (STATE/'known').write_text(f'[{ip}]:22 {hp}\n[{ip}]:443 {hp}\n')
    save_state(NAME,st); print(json.dumps({'id':resp['id'],'ip':ip,'label':label,'region':resp['region'],'type':resp['type']}))
def ssh_opts(st):
    return ['-i',st['key'],'-o',f"UserKnownHostsFile={st['known_hosts']}",'-o','StrictHostKeyChecking=yes','-o','BatchMode=yes','-o','ConnectTimeout=15','-o','ServerAliveInterval=30','-p',str(st.get('port',22))]
def ssh(script,timeout=7200,check=True):
    st=load_state()
    cmd=['ssh',*ssh_opts(st),f"root@{st['ip']}",'bash -lc '+shlex.quote(script)]
    p=subprocess.run(cmd,capture_output=True,text=True,timeout=timeout)
    if check and p.returncode!=0: raise RuntimeError(f'ssh rc={p.returncode}\nSTDOUT:{p.stdout[-3000:]}\nSTDERR:{p.stderr[-3000:]}')
    return p
def scp(local,remote='',timeout=3600,get=False):
    st=load_state()
    args=['scp','-i',st['key'],'-o',f"UserKnownHostsFile={st['known_hosts']}",'-o','StrictHostKeyChecking=yes','-o','BatchMode=yes','-P',str(st.get('port',22))]
    cmd=args+([f"root@{st['ip']}:{remote}",str(local)] if get else [str(local),f"root@{st['ip']}:{remote}"])
    p=subprocess.run(cmd,capture_output=True,text=True,timeout=timeout)
    if p.returncode!=0: raise RuntimeError(f'scp failed {p.stderr[-1000:]}')
def wait(timeout=900):
    st=load_state(); end=time.time()+timeout; last=''
    while time.time()<end:
        for port in (22,443):
            st['port']=port; save_state(NAME,st)
            try:
                p=ssh('true',timeout=15,check=False)
                if p.returncode==0: print('ssh ready',port,st['ip']); return
                last=p.stderr[-200:]
            except Exception as e: last=str(e)[-200:]
        time.sleep(5)
    raise SystemExit('wait timeout '+last)
def delete():
    st=load_state(); code,resp=api('DELETE',f"/linode/instances/{st['id']}")
    for _ in range(36):
        c,_=api('GET',f"/linode/instances/{st['id']}")
        if c==404:
            st['deleted']=time.time(); st['status']='deleted'; save_state(NAME,st); print('deleted',st['id'],'HTTP404'); return
        time.sleep(5)
    raise SystemExit(f'delete timeout {code} {resp}')
def cost():
    st=load_state(); end=st.get('deleted',time.time()); h=max(0,(end-st['created'])/3600); print(f"{st['id']} {h:.2f}h ${h*PRICE_HOUR:.2f} {'deleted' if st.get('deleted') else 'active'}")
def listall():
    c,d=api('GET','/linode/instances?page_size=500'); print(c,[(i['id'],i['label'],i['type'],i.get('region'),i['status']) for i in d.get('data',[])])
if __name__=='__main__':
    ap=argparse.ArgumentParser(); ap.add_argument('cmd'); a=ap.parse_args()
    if a.cmd=='create': create()
    elif a.cmd=='wait': wait()
    elif a.cmd=='delete': delete()
    elif a.cmd=='list': listall()
    elif a.cmd=='cost': cost()
    elif a.cmd=='ssh':
        p=ssh(sys.stdin.read(),check=False); print(p.stdout); print(p.stderr,file=sys.stderr); raise SystemExit(p.returncode)
