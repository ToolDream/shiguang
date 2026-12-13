## Leaf owns the ten accessible buttons, keyboard focus and click dispatch.
## The GTK host paints their shared Windows glyphs in place of visible labels.
import leaf

type Action = proc(id: int) {.closure.}
const
  keys = ["shape","arrow","pen","text","palette","undo","redo","save","cancel","copy"]
  tips = ["形状","箭头","自由画笔","文字","颜色","撤销（Ctrl+Z）","重做","保存 PNG（Ctrl+S）",
          "取消（Esc）","复制并完成（Enter）"]

proc toolbarApp*(dispatch: Action, cell = 40, cols = 10): Application =
  let width = cols * cell
  let height = ((keys.len + cols - 1) div cols) * cell
  let line = style({"gap":"0", "height": $cell, "width": $width})
  let toolbar = defineComponent[tuple[], tuple[]]("Toolbar",
    proc(ctx: MountContext, props: tuple[]): tuple[] = (),
    proc(ctx: ComponentContext, props, state: tuple[]): UiDescription =
      proc item(id: int): Node =
        let click = proc(e: Event) = dispatch(id)
        button(tips[id], key = keys[id], onClick = click, variant = "secondary",
          styles = style({"width": $cell,"height": $cell}))
      var rows: seq[Node]
      for start in countup(0, keys.high, cols):
        var items: seq[Node]
        for i in start..<min(start+cols, keys.len): items.add(item(i))
        rows.add(row(items, key = (if cols == keys.len: "toolbar" else: "line-" & $start), styles = line))
      if rows.len == 1: host(rows[0])
      else: host(column(rows, key = "toolbar", styles = style({"gap":"0","width": $width,"height": $height}))))
  app(toolbar, title = "拾光 · 区域截图", width = width, height = height)

when isMainModule:
  import std/os
  const header = currentSourcePath.parentDir / "screenshot_linux.h"
  proc start(output: cstring, labels: cstringArray, cols: ptr cint): cint {.importc: "sg_start", header: header.}
  proc action(id: cint) {.importc: "sg_action", header: header.}
  proc finish() {.importc: "sg_finish", header: header.}

  let args = commandLineParams()
  var output = ""
  if args.len == 2 and args[0] == "--output" and args[1].len > 0:
    output = args[1]
  elif args.len > 0 and args != @["--annotate"]:
    quit("用法：shiguang [--output 显示器接口名 | --annotate]", QuitFailure)
  let labels = allocCStringArray(tips)
  var cols: cint
  let cell = start(output.cstring, labels, addr cols)
  if cell < 0:
    quit("拾光：当前会话不支持 Wayland 截图覆盖层（zwlr_layer_shell_v1）。", QuitFailure)
  if cell == 0:
    quit("拾光：无法冻结屏幕，请检查 Wayland 会话、显示器名称及合成器截屏权限。", QuitFailure)
  let code = run(toolbarApp(proc(id: int) = action(id.cint), cell.int, cols.int), @[])
  finish()
  deallocCStringArray(labels)
  quit(code)
