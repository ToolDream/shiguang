import leaf
import ../src/screenshot_linux

let keys = ["shape","arrow","pen","text","palette","undo","redo","save","cancel","copy"]
let tips = ["形状","箭头","自由画笔","文字","颜色","撤销（Ctrl+Z）","重做","保存 PNG（Ctrl+S）",
            "取消（Esc）","复制并完成（Enter）"]
var calls: seq[int]
let rt = newRuntime(toolbarApp(proc(action: int) = calls.add(action)))
try:
  for i,key in keys:
    doAssert rt.find(key).node.text == tips[i]
    discard rt.dispatch(key, Event(kind: click))
    doAssert calls[^1] == i
    # Popup actions do not replace the toolbar.
    doAssert rt.find("copy").node.text == tips[9]
  doAssert rt.find("toolbar").children.len == keys.len
  echo "Leaf toolbar: 10 stable accessible buttons, Windows order, callbacks OK"
finally:
  rt.closeRuntime()

let narrow = newRuntime(toolbarApp(proc(action: int) = calls.add(action), 36, 8))
try:
  doAssert narrow.find("toolbar").children.len == 2
  discard narrow.dispatch("copy", Event(kind: click))
  doAssert calls[^1] == 9
finally:
  narrow.closeRuntime()
