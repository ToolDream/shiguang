// Optional integration test. Use an already installed Playwright and a local C ABI build.
const {chromium}=require(process.env.PLAYWRIGHT || "playwright");
const {spawn}=require("node:child_process"),{once}=require("node:events");
const {createInterface}=require("node:readline");
const assert=require("node:assert/strict");
const host=spawn("python3",["-u","-c",`
import ctypes as C,sys,tempfile,os
lib=C.CDLL(sys.argv[1]);lib.SGPanel.restype=C.c_void_p;lib.SGPanel.argtypes=[C.c_char_p];lib.SGFree.argtypes=[C.c_void_p]
with tempfile.TemporaryDirectory() as r:
 p=lib.SGPanel(os.fsencode(r));assert p
 print(C.string_at(p).decode(),flush=True);lib.SGFree(p)
 try:sys.stdin.read()
 finally:lib.SGClose()
`,process.argv[2]],{stdio:["pipe","pipe","inherit"]});
(async()=>{
 let browser;const ended=once(host,"exit");
 try{
 const [url]=await once(createInterface({input:host.stdout}),"line");
 browser=await chromium.launch({executablePath:process.env.CHROMIUM,chromiumSandbox:true});
 const p=await browser.newPage({viewport:{width:390,height:844}});p.setDefaultTimeout(5000);await p.goto(url);
 await p.getByRole("button",{name:"开启共享",exact:true}).click();
 await p.getByRole("button",{name:"批准此设备"}).click();assert.match(await p.locator("#error").textContent(),/核对/);
 await p.locator("#pin").fill("af".repeat(32));await p.locator("#addr").fill("127.0.0.1:9");
 await p.locator("#checked").check();await p.locator("#pin").fill("af".repeat(31)+"ab");
 assert.equal(await p.locator("#checked").isChecked(),false,"changed fingerprint must invalidate confirmation");
 assert.equal((await p.locator("#verifyPin").textContent()).replaceAll(" ",""),"af".repeat(31)+"ab");
 await p.locator("#checked").check();await p.locator("#addr").fill("127.0.0.1:19");
 assert.equal(await p.locator("#checked").isChecked(),false,"changed address must invalidate confirmation");
 await p.locator("#checked").check();
 await p.locator("#pin").evaluate(x=>{x.value="ac".repeat(32)}); // autofill/script without an input event
 await p.locator("#approve").click();assert.equal(await p.locator("#checked").isChecked(),false);
 assert.match(await p.locator("#error").textContent(),/核对/);
 if(process.argv[3])await p.screenshot({path:process.argv[3],fullPage:true});
 await p.locator("#mode").selectOption("direct");await p.locator("#checked").check();await p.locator("#approve").click();
 await p.waitForFunction(()=>document.querySelector("#error").textContent.includes("密钥"));
 await p.locator("#generate").click();assert.equal((await p.locator("#key").inputValue()).length,64);
 const raw=await p.locator("#key").inputValue();
 await p.locator("#mode").selectOption("relay");await p.locator("#derive").click();
 const expected=require("node:crypto").createHmac("sha256",Buffer.from(raw,"hex")).update("shiguang/relay/admission/v1").digest("hex");
 await p.waitForFunction(x=>document.querySelector("#permit").value===x,expected);
 await p.locator("#mode").selectOption("direct");await p.locator("#checked").check();
 await p.locator("#approve").click();await p.getByRole("button",{name:"撤销"}).waitFor();
 assert.equal(await p.locator("#key").inputValue(),"");assert.match(await p.locator("#peers").textContent(),/有密钥/);
 await p.getByRole("button",{name:"关闭共享",exact:true}).click();await p.getByRole("button",{name:"开启共享",exact:true}).waitFor();
 assert.equal(await p.getByRole("button",{name:"撤销"}).isVisible(),true,"must revoke without turning network on");
 await p.getByRole("button",{name:"撤销"}).click();await p.waitForFunction(()=>!document.querySelector("#peers button"));
 console.log("Chromium: enable, fingerprint confirmation, mandatory direct key, relay admission derivation, approve/revoke while off, disable passed");
 }finally{if(browser)await browser.close();host.stdin.end();await ended}
})().catch(e=>{console.error(String(e).replace(/http:\/\/127\.0\.0\.1:[0-9]+\/[0-9a-f]+/g,"[local panel]"));process.exitCode=1});
