# STITCH - tests the SEND page from outside: python3 test/send-test.py ./sendtest (in an empty folder; needs numpy and OpenCV)
import subprocess,os,hashlib,re,socket,time,threading,urllib.request,urllib.error,sys
import numpy as np,cv2
B=sys.argv[1]
for u in ["http://192.168.1.23:8080/ab2cd","http://10.0.0.5:8081/zzz99","http://255.255.255.255:65535/abcde","x"]:
    o=subprocess.run([B,"qr",u],capture_output=True,text=True).stdout.split()
    m=np.array([[int(c) for c in r] for r in o],np.uint8)
    im=np.pad(255*(1-m),4,constant_values=255).astype(np.uint8); im=cv2.resize(im,None,fx=10,fy=10,interpolation=cv2.INTER_NEAREST)
    g=cv2.QRCodeDetector().detectAndDecode(im)[0]; print("qr",g==u,repr(g))
os.makedirs("c",exist_ok=True)
names=["c/st_001.mp4","c/o'dd & <b> \"q\" é 100%.mp4","c/drone.wav"]
for n,s in zip(names,[30_000_000,1_234_567,2_000_001]):
    open(n,"wb").write(os.urandom(s))
p=subprocess.Popen([B]+names,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=open("err.txt","w"),text=True)
url=p.stdout.readline().strip(); print(url)
host,port=url[7:].split("/")[0].split(":"); port=int(port)
base=f"http://{host}:{port}"
op=urllib.request.build_opener(urllib.request.ProxyHandler({}))
def get(path,**h):
    try:
        r=op.open(urllib.request.Request(base+path,headers={k.replace("_","-"):v for k,v in h.items()})); return r.status,r.headers,r.read()
    except urllib.error.HTTPError as e: return e.code,e.headers,e.read()
def cmd(c): p.stdin.write(c+"\n"); p.stdin.flush(); return p.stdout.readline().strip()
code="/"+url.rsplit("/",1)[1]
s,h,pg=get(code); pg=pg.decode(); open("page.html","w").write(pg); print("page",s,len(pg),"<b> \"" not in pg)
dl=re.findall(r"download href='([^']+)'",pg); pl=re.findall(r"data-p='([^']+)'",pg); th=re.findall(r"data-s='([^']+)'",pg)
print(len(dl),len(pl),len(th))
def check(i):
    s,h,d=get(dl[i]); print("download",i,s,d==open(names[i],"rb").read(),h["Content-Disposition"][:70],h["Content-Type"])
ts=[threading.Thread(target=check,args=(i%3,)) for i in range(9)]; [t.start() for t in ts]; [t.join() for t in ts]
print(cmd("st" if 0 else "again"))
f=open(names[0],"rb").read()
for r,e in [("bytes=0-1",f[:2]),("bytes=5000-",f[5000:]),("bytes=-7",f[-7:]),("bytes=29999999-99999999999",f[-1:]),("bytes=30000000-",None),("bytes=99999999999999999999999-",None),("bytes=-0",None),("bytes=9-3",f),("junk",f)]:
    s,h,d=get(pl[0],Range=r); print(r,s,h["Content-Range"],d==e if e is not None else len(d))
tag=get(pl[0],Range="bytes=0-0")[1]["ETag"]
print("if-range",get(pl[0],Range="bytes=0-0",If_Range=tag)[0],get(pl[0],Range="bytes=0-0",If_Range='"x"')[0])
s,h,d=get(th[0]); open("t.bmp","wb").write(d); print("thumb",s,cv2.imread("t.bmp").shape,cv2.imread("t.bmp")[0,0],cv2.imread("t.bmp")[-1,-1])
for q in ["/","/favicon.ico","/wrong/d/1",code+"x",code+"/d/../../etc/passwd",code+"/d/0000000000000000/x",code+"/z"]:
    t=time.time(); print("bad",q,get(q)[0],round(time.time()-t,1))
def raw(b,wait=1):
    k=socket.create_connection((host,port)); k.settimeout(5)
    try: k.sendall(b); return k.recv(60)
    except OSError as e: return e
    finally: k.close()
print(raw(b"POST "+code.encode()+b" HTTP/1.1\r\n\r\n"),raw(b"\x00\xff\r\n\r\n"),raw(b"GET /"+b"a"*9000))
r=subprocess.run(["curl","--noproxy","*","-sI",base+dl[0]],capture_output=True,text=True).stdout; print(r.splitlines()[:3])
# stop in the middle of downloads, and with idle and flooded connections
ks=[]
for i in range(20):
    k=socket.create_connection((host,port)); ks.append(k)
    if i%2: k.sendall(f"GET {dl[0]} HTTP/1.1\r\n\r\n".encode())
time.sleep(.5); print(cmd("again")); t=time.time(); print("off",cmd("off"),round(time.time()-t,2))
try: socket.create_connection((host,port),1); print("STILL OPEN")
except OSError: print("closed ok")
[k.close() for k in ks]
print(cmd("on")); check(2); os.remove(names[2]); print("gone",get(dl[2])[0])
time.sleep(.3); p.stdin.write("q\n"); p.stdin.close(); print("exit",p.wait())
