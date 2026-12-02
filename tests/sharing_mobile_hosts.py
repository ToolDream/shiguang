"""Offline integration: python3 tests/sharing_mobile_hosts.py /absolute/libsg.so (Linux).
No mobile UI emulation. The same C exports used by the mobile and desktop apps
run in distinct processes/network namespaces; only temporary synthetic files.
"""
import base64
import ctypes as C
import json
import hashlib
import shutil
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile
import time

PNG = base64.b64decode("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8j0HwAFBwICQ13JXAAAAABJRU5ErkJggg==")
TEXT = "字节 not a URL\0".encode()


LARGE = os.getenv("SG_TEST_LARGE") == "1"
def blocks(side):
    if LARGE:
        chunk = (side.encode()+b"\0"*65536)[:65536]
        for _ in range(257*16+1): yield chunk
    else: yield TEXT
def expected(side):
    h=hashlib.sha256()
    for block in blocks(side): h.update(block)
    return h.hexdigest()

def host(libfile, root, side):
    lib = C.CDLL(libfile)
    for name, args in {
        "SGState": [], "SGControl": [C.c_char_p], "SGExport": [C.c_char_p],
        "SGMobileCapture": [], "SGMobileChoose": [C.c_char_p, C.c_char_p],
        "SGMobileSubmitFD": [C.c_char_p, C.c_char_p, C.c_int],
        "SGMobileMirror": [C.c_char_p]
    }.items():
        f = getattr(lib, name)
        f.argtypes, f.restype = args, C.c_void_p
    lib.SGFree.argtypes = [C.c_void_p]
    lib.SGPNG.argtypes = [C.c_void_p, C.c_size_t]
    lib.SGFile.argtypes = [C.c_char_p]

    def string(ptr):
        if ptr:
            try:
                return C.string_at(ptr).decode()
            finally:
                lib.SGFree(ptr)
    mobile = side == "phone"
    start = lib.SGMobileNative if mobile else lib.SGNative
    start.argtypes, start.restype = [C.c_char_p], C.c_int
    assert start(os.fsencode(root)) and not lib.SGActive()
    if mobile:
        assert not string(lib.SGMobileMirror(os.fsencode(Path(root)/"group-mirror")))
        lib.SGResume()
    def state():
        return json.loads(string(lib.SGState()))
    print(json.dumps(state()), flush=True)
    for line in sys.stdin:
        cmd, *args = json.loads(line)
        value = None
        if cmd in ("on", "off", "approve"):
            body = {"Action":cmd}
            if args:
                body["Peer"] = {"Pin":args[0],"Mode":"lan","Address":args[1]+":43751"}
            assert json.loads(string(lib.SGControl(json.dumps(body).encode())))["ok"]
        elif cmd == "state":
            value = state()
        elif cmd == "capture":
            value = string(lib.SGMobileCapture())
        elif cmd == "choose":
            value = string(lib.SGMobileChoose(args[0].encode(),args[1].encode()))
        elif cmd == "mirror":
            value = (Path(root)/"group-mirror").read_text()
        elif cmd == "send":
            src = Path(root)/"input.bin"
            if not src.exists():
                with src.open("wb") as f:
                    for block in blocks(side):f.write(block)
            if mobile:
                s = args[0].encode()
                png=Path(root)/"input.png";png.write_bytes(PNG)
                value=[string(lib.SGMobileSubmitFD(s,name,os.open(p,os.O_RDONLY))) for name,p in [(b"phone.png",png),(b"phone.bin",src)]]
            else:
                lib.SGPNG(PNG,len(PNG));lib.SGFile(os.fsencode(src))
        elif cmd == "bytes":
            value = {}
            for item in state()["Items"]:
                path = string(lib.SGExport(item["ID"].encode()))
                dest=Path(root)/("export-"+item["ID"])
                if mobile and os.getenv("SG_DOCUMENT_TEST_CLASSES"):
                    sp.run(["java","-Xmx24m","-cp",os.environ["SG_DOCUMENT_TEST_CLASSES"],"org.shiguang.share.DocumentCopyTest",path,str(dest)],check=True,timeout=20)
                else:
                    with open(path,"rb") as src, dest.open("wb") as saved: shutil.copyfileobj(src,saved,length=65536)
                with dest.open("rb") as f: value[item["Name"]]=hashlib.file_digest(f,"sha256").hexdigest()
                dest.unlink()
        elif cmd == "suspend":
            lib.SGSuspend()
        elif cmd == "resume":
            lib.SGResume()
        elif cmd == "close":
            lib.SGClose()
            return
        else:
            raise ValueError(cmd)
        print(json.dumps(value),flush=True)


def isolated(lib, tmp):
    # ip and nsenter affect only namespaces created by this test.
    with sp.Popen(["unshare","-n","sh","-c",'touch "$1"; exec sleep 55',"sh",tmp+"/ready"]) as ns:
        hosts = {}
        def run(*cmd):
            sp.run(cmd,check=True,timeout=4)
        def call(side,*args):
            p = hosts[side]
            p.stdin.write(json.dumps(args)+"\n");p.stdin.flush()
            return json.loads(p.stdout.readline())
        prefix = ["nsenter","-t",str(ns.pid),"-n"]
        def launch(side):
            p = sp.Popen((prefix if side=="desktop" else [])+
                         [sys.executable,__file__,"host",lib,tmp+"/"+side,side],
                         stdin=sp.PIPE,stdout=sp.PIPE,text=True)
            hosts[side]=p
            return json.loads(p.stdout.readline())
        def close(side):
            p=hosts.pop(side);p.stdin.write('["close"]\n');p.stdin.flush();p.stdin.close()
            assert p.wait(timeout=5)==0;p.stdout.close()
        def wait(side,check):
            end=time.monotonic()+12
            while time.monotonic()<end:
                if check(call(side,"state")):return
                time.sleep(.08)
            raise AssertionError("timeout waiting for "+side)
        try:
            for _ in range(100):
                if Path(tmp+"/ready").exists():break
                time.sleep(.02)
            run("ip","link","add","sgm","type","veth","peer","name","sgd")
            run("ip","link","set","sgd","netns",str(ns.pid))
            for pre,link,addr in [([],"sgm","192.168.83.1"),(prefix,"sgd","192.168.83.2")]:
                run(*pre,"ip","link","set","lo","up");run(*pre,"ip","link","set",link,"up")
                run(*pre,"ip","addr","add",addr+"/24","dev",link)
            m,d = launch("phone"),launch("desktop")
            assert not m["On"] and not d["On"]
            assert not call("phone","capture").startswith("{")
            call("phone","on");assert not call("phone","capture").startswith("{")
            call("desktop","on")
            call("phone","approve",d["Pin"],"192.168.83.2");call("desktop","approve",m["Pin"],"192.168.83.1")
            for side in hosts:wait(side,lambda s:"上次同步" in s["Peers"][0]["Status"])
            close("desktop")
            snap=call("phone","capture")
            assert json.loads(call("phone","mirror"))==json.loads(snap)
            assert call("phone","state")["Out"]==0  # selection canceled: capture is read-only
            [target] = json.loads(call("phone","choose",snap,""))
            assert d["Pin"][:12] in target["Label"]
            assert not call("phone","choose",snap,"[]").startswith("{")
            selected = call("phone","choose",snap,json.dumps([target["ID"]]))
            for _ in range(2):assert call("phone","send",selected)==[None,None]
            assert call("phone","state")["Out"]==2
            call("phone","suspend");assert not call("phone","state")["On"]
            assert all(call("phone","send",selected))
            close("phone")
            assert not launch("desktop")["On"];call("desktop","on");call("desktop","send")
            wait("desktop",lambda s:s["Out"]==2);assert not call("desktop","bytes");close("desktop")
            assert launch("phone")["On"];assert not call("phone","bytes")
            assert all(call("phone","send",selected))  # confirmed in a previous foreground run
            assert not launch("desktop")["On"];call("desktop","on")
            for side in hosts:wait(side,lambda s:len(s["Items"])==2)
            assert call("phone","bytes")=={"拾光截图.png":hashlib.sha256(PNG).hexdigest(),"input.bin":expected("desktop")}
            assert call("desktop","bytes")=={"phone.png":hashlib.sha256(PNG).hexdigest(),"phone.bin":expected("phone")}
            call("phone","off");close("phone");assert not launch("phone")["On"]
            call("phone","on");assert all(call("phone","send",snap))
            print("Exported file SHA-256 desktop",expected("desktop"),"phone",expected("phone"),"large:", LARGE,flush=True)
            print("Actual C hosts: mobile/desktop processes exited and reopened; both offline directions, PNG/file bytes, dedup, cancel-without-submit, suspend, persisted on/off, stale handoff rejected.")
        finally:
            for side in list(hosts):close(side)
            ns.terminate()


if __name__=="__main__":
    if sys.argv[1]=="host":host(*sys.argv[2:])
    elif sys.argv[1]=="isolated":isolated(*sys.argv[2:])
    else:
        with tempfile.TemporaryDirectory() as tmp:
            if LARGE and shutil.disk_usage(tmp).free < 3<<30:raise RuntimeError("need 3 GiB available")
            sp.run(["unshare","-Urn","timeout","50",sys.executable,__file__,"isolated",os.path.abspath(sys.argv[1]),tmp],check=True,timeout=55)
