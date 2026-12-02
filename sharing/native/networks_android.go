package main

import "C"
import "shiguang/sharing/engine"

//export SGAndroidNetworks
func SGAndroidNetworks(s *C.char) { engine.SetMobileNetworks(C.GoString(s)) }
