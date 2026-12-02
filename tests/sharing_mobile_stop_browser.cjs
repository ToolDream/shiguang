// Launch inside a network namespace with only lo. No browser mocks or disabled sandbox.
const {chromium}=require(process.env.PLAYWRIGHT||"playwright");
const {spawn}=require("node:child_process"),{once}=require("node:events");
const {createInterface}=require("node:readline"),fs=require("node:fs/promises");
const os=require("node:os"),path=require("node:path"),assert=require("node:assert/strict");
(async()=>{
 const tmp=await fs.mkdtemp(path.join(os.tmpdir(),"sg-mobile-off-")),root=path.join(tmp,"phone");
 let browser,host,lines,ended;
 async function open(){
  host=spawn("python3",["-u","-c",`
import ctypes as C,os,sys
lib=C.CDLL(sys.argv[1]);lib.SGMobilePanel.restype=C.c_void_p;lib.SGFree.argtypes=[C.c_void_p]
p=lib.SGMobilePanel(os.fsencode(sys.argv[2]));assert p
lib.SGResume();print(C.string_at(p).decode());lib.SGFree(p)
for line in sys.stdin:
 if line.strip()=="cycle":lib.SGSuspend();lib.SGResume();print(lib.SGActive())
lib.SGClose()
`,process.argv[2],root],{stdio:["pipe","pipe","inherit"]});
  ended=once(host,"exit");lines=createInterface({input:host.stdout})[Symbol.asyncIterator]();return (await lines.next()).value;
 }
 async function close(abrupt=false){if(!host)return;if(abrupt)host.kill("SIGKILL");else host.stdin.end();await ended;host=null;}
 try{
  browser=await chromium.launch({executablePath:process.env.CHROMIUM,chromiumSandbox:true});
  const p=await browser.newPage({viewport:{width:390,height:844}});p.setDefaultTimeout(6000);
  const button=n=>p.getByRole("button",{name:n,exact:true});
  const on=button("开启共享"),off=button("关闭共享"),retry=button("重试保存关闭");
  await p.goto(await open());await on.click();await off.waitFor();await fs.rename(root,root+".away");
  await off.click();await retry.waitFor();assert.match(await p.locator("#status").innerText(),/网络已停止/);
  const response=p.waitForResponse(r=>r.url().endsWith("/control"));await retry.click();assert.equal((await response).status(),400);
  host.stdin.write("cycle\n");assert.equal((await lines.next()).value,"0");
  await p.reload();await retry.waitFor();assert.equal(await on.count(),0);
  if(process.argv[3])await p.screenshot({path:process.argv[3]});
  // Kill without a clean Close after storage failure. The old enabled config
  // must not restart transfer; the new process must offer OFF, not ON.
  await close(true);await fs.rename(root+".away",root);await p.goto(await open());await retry.waitFor();
  await retry.click();await on.waitFor();assert.match(await p.locator("#status").innerText(),/已关闭/);
  await close();await p.goto(await open());await on.waitFor();
  // Normal enable, clean exit and resume still restore enabled status.
  await on.click();await off.waitFor();await close();await p.goto(await open());await off.waitFor();
  await off.click();await on.waitFor();
  console.log("Chromium + SGMobilePanel: failed off and retry stay stopped, pause/resume, reload, abrupt process death, cold direct retry and confirmed off, normal ON recovery passed.");
 }finally{await close();if(browser)await browser.close();await fs.rm(tmp,{recursive:true,force:true});}
})().catch(e=>{console.error(String(e).replace(/http:\/\/127\.0\.0\.1:[0-9]+\/[0-9a-f]+/g,"[local panel]"));process.exitCode=1});
