"""Run with the freshly built -buildmode=c-shared library, no external packages."""
import ctypes as C
import json
import os
import sys
import tempfile
import urllib.request
from urllib.parse import urlsplit

lib = C.CDLL(sys.argv[1])
lib.SGPanel.argtypes = [C.c_char_p]
lib.SGPanel.restype = C.c_void_p
lib.SGNative.argtypes = [C.c_char_p]
lib.SGNative.restype = C.c_int
lib.SGState.argtypes = []
lib.SGState.restype = C.c_void_p
lib.SGControl.argtypes = [C.c_char_p]
lib.SGControl.restype = C.c_void_p
lib.SGFree.argtypes = [C.c_void_p]

def take_str(ptr):
    assert ptr
    try:
        return C.string_at(ptr).decode()
    finally:
        lib.SGFree(ptr)

with tempfile.TemporaryDirectory() as root:
    ptr = lib.SGPanel(os.fsencode(root))
    url = take_str(ptr)
    origin = "http://" + urlsplit(url).netloc
    assert lib.SGActive() == 0
    assert not json.load(urllib.request.urlopen(url + "state", timeout=2))["On"]
    req = urllib.request.Request(url + "control", b'{"Action":"on"}',
                                 {"Content-Type":"application/json", "Origin":origin})
    with urllib.request.urlopen(req, timeout=2) as response:
        assert response.status == 200
    assert lib.SGActive() == 1
    lib.SGSuspend()
    assert lib.SGActive() == 0
    lib.SGResume()
    assert lib.SGActive() == 1
    lib.SGClose()
    assert lib.SGActive() == 0

with tempfile.TemporaryDirectory() as root:
    assert lib.SGNative(os.fsencode(root)) == 1
    assert lib.SGActive() == 0
    st = json.loads(take_str(lib.SGState()))
    assert st["On"] is False and len(st["Pin"]) == 64
    res = json.loads(take_str(lib.SGControl(b'{"Action":"on"}')))
    assert res["ok"] is True
    assert lib.SGActive() == 1
    st = json.loads(take_str(lib.SGState()))
    assert st["On"] is True
    res = json.loads(take_str(lib.SGControl(b'{"Action":"off"}')))
    assert res["ok"] is True
    assert lib.SGActive() == 0
    lib.SGClose()
print("C ABI: legacy panel and native state/control bridge passed")
