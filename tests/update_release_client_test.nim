## Called by update_release_test.sh against real pack/sign output.
import std/[atomics, base64, json, monotimes, options, os, strutils, times]
import ../src/[update_install, update_package, update_service, updater]

doAssert paramCount() == 6
let note = readFile(paramStr(2)).splitWhitespace()
doAssert note.len == 5 and note[0] == "<!--" and note[1] == "shiguang-update-v2" and note[4] == "-->"
let signed = verifyManifest(paramStr(1), decode(note[2]), note[3])
doAssert signed.releaseTag == "dev-latest"
doAssert signed.build.version == "dev-0123456789ab"
stagePackage(signed, readFile(paramStr(3)), paramStr(4), paramStr(1))
doAssert readFile(paramStr(4) / "shiguang-updater.exe") == "fixture helper"
echo "release ZIP and signature verified and staged by client"
let catalog = installedInventory(paramStr(1), readFile(paramStr(4) / InventoryName),
  readFile(paramStr(4) / InventoryProof), signed.build)
doAssert catalog.len == 7

var downloads: Atomic[int]

proc fetch(url: string; limit, milliseconds: int): string {.gcsafe.} =
  if url == "https://api.github.com/repos/ToolDream/shiguang/releases?per_page=30":
    return $(%* [{"tag_name": DevTag, "draft": false, "prerelease": true,
      "body": readFile(paramStr(5)).strip(), "assets": [{"name": UpdateZip}]}])
  doAssert url == "https://github.com/ToolDream/shiguang/releases/download/dev-latest/" & UpdateZip
  discard downloads.fetchAdd(1)
  readFile(paramStr(6))

proc settle(service: UpdateService) =
  let until = getMonoTime() + initDuration(seconds = 10)
  while service.snapshot.phase notin {upReady, upDownloadFailed} and getMonoTime() < until:
    service.tick(100000)
    sleep(1)
  doAssert service.snapshot.phase in {upReady, upDownloadFailed}, service.snapshot.error

proc runRound(dir: string; valid: bool): StagedUpdate =
  let service = newUpdateService(dir.parentDir, signed.build, paramStr(1), fetch, dir)
  defer: service.close()
  doAssert service.checkNow(100000)
  service.settle()
  let state = service.snapshot
  if valid:
    doAssert state.installReady and state.phase == upReady, state.error
    result = service.beginRestart(true).get
  else:
    doAssert state.failure == ufInstalledInventory and not state.autoInstall, state.error
    doAssert service.beginRestart(true).isNone

let key = paramStr(1)
let src = paramStr(4)
for mask in 0..3:
  let dir = src & $mask
  copyDir(src, dir)
  if (mask and 1) != 0: removeFile(dir / InventoryName)
  if (mask and 2) != 0: removeFile(dir / InventoryProof)
  writeFile(dir / "settings.ini", "personal")
  let staged = runRound(dir, true)
  let next = verifyManifest(key, staged.manifestBody, staged.signature)
  let previous = installedInventory(key, staged.priorBody, staged.priorSignature, signed.build)
  doAssert previous.len == catalog.len - (mask and 1) - (mask shr 1)
  doAssert next.build.order == 43
  for commit in [false, true]:
    let tx = prepareInstall(dir, staged.directory, next, previous, staged.priorBody, staged.priorSignature)
    tx.apply()
    doAssert journalPrior(dir, key).build == signed.build
    if commit:
      tx.markConfirmed()
    else:
      let backup = dir / JournalName / "old" / HelperName
      writeFile(backup, "untrusted")
      doAssertRaises(ValueError): recoverInstall(dir, key, requirePrior = true)
      doAssert interrupted(dir) and readFile(dir / HelperName) == "next helper"
      copyFile(src / HelperName, backup)
    recoverInstall(dir, key, requirePrior = true)
    doAssert not interrupted(dir) and readFile(dir / "settings.ini") == "personal"
    for entry in next.managedFiles:
      let want = (if commit: staged.directory else: src) / entry.name
      if not commit and (entry.name == "new.dll" or
          (entry.name == InventoryName and (mask and 1) != 0) or
          (entry.name == InventoryProof and (mask and 2) != 0)):
        doAssert not fileExists(dir / entry.name)
      else:
        doAssert readFile(dir / entry.name) == readFile(want)
  echo "cold install, rollback and commit passed, missing mask ", mask

let other = src & "3"
for (name, data) in [(InventoryName, "changed"), (InventoryProof, repeat('0', 128)),
    (InventoryName, readFile(other / InventoryName)), (InventoryProof, readFile(other / InventoryProof)),
    (BuildManifest, readFile(src / BuildManifest) & " "), (BuildManifest, readFile(other / BuildManifest)),
    (BuildManifest, readFile(src / BuildManifest).replace("update_proof", "Update_proof")),
    (AppName, "other app"), (HelperName, "unknown"), ("new.dll", "personal"), ("runtime.dll", "personal")]:
  let dir = src & "-modified"
  copyDir(src, dir)
  removeFile(dir / InventoryName)
  removeFile(dir / InventoryProof)
  writeFile(dir / name, data)
  discard runRound(dir, false)
  doAssert readFile(dir / name) == data and not interrupted(dir)
  removeDir(dir)
echo "wrong build, tampering and unknown collisions refused"

proc setMask(dir: string; mask: int) =
  for (name, bit) in [(InventoryName, 1), (InventoryProof, 2)]:
    if (mask and bit) != 0: removeFile(dir / name)
    else: copyFile(src / name, dir / name)

proc cachedRound(manual: bool) =
  let root = src & "-cached-" & $manual
  let dir = root / "app"
  createDir(root)
  copyDir(src, dir)
  let count = downloads.load()
  let service = newUpdateService(root, signed.build, key, fetch, dir)
  defer: service.close()
  service.tick(100000)
  service.settle()
  doAssert service.snapshot.phase == upReady and not service.snapshot.autoInstall
  let original = service.beginRestart(true).get
  let oldLaunch = prepareHandoff(original.directory, original.manifestBody, original.signature,
    original.priorBody, original.priorSignature)
  service.restartFailed("fixture helper launch failure")
  for mask in [3, 1, 2, 0]:
    setMask(dir, mask)
    if not manual:
      doAssert service.checkNow(100000)
      service.settle()
      doAssert service.snapshot.installReady and not service.installDue(100)
      # The exact presence changes again during the visible wait.
      setMask(dir, mask xor 3)
      doAssert service.installDue(103)
    let actual = if manual: mask else: mask xor 3
    doAssert service.beginRestart(false).isNone
    let staged = service.beginRestart(true).get
    doAssert staged.directory == original.directory
    let work = prepareHandoff(staged.directory, staged.manifestBody, staged.signature,
      staged.priorBody, staged.priorSignature)
    doAssert work != oldLaunch and handoffPayload(work) == original.directory
    doAssert readFile(oldLaunch / PreparedPrior) == original.priorBody
    let prior = readFile(work / PreparedPrior)
    let proof = readFile(work / PreparedPriorSignature)
    let previous = installedInventory(key, prior, proof, signed.build)
    let next = verifyManifest(key, readFile(work / PreparedManifest), readFile(work / PreparedSignature))
    let tx = prepareInstall(dir, handoffPayload(work), next, previous, prior, proof)
    tx.apply()
    recoverInstall(dir, key, requirePrior = true)
    for (name, bit) in [(InventoryName, 1), (InventoryProof, 2)]:
      doAssert fileExists(dir / name) == ((actual and bit) == 0)
      if (actual and bit) == 0: doAssert readFile(dir / name) == readFile(src / name)
    service.restartFailed("retry with the same verified payload")

  setMask(dir, 3)
  writeFile(dir / InventoryName, "personal")
  doAssert service.checkNow(100000)
  service.settle()
  doAssert service.snapshot.result == rrCheckFailed and service.snapshot.failure == ufInstalledInventory
  doAssert not service.snapshot.autoInstall and not service.snapshot.installReady
  doAssert readFile(dir / InventoryName) == "personal"
  removeFile(dir / InventoryName)
  for name in ["new.dll", HelperName, InventoryProof, BuildManifest]:
    if not manual:
      doAssert service.checkNow(100000)
      service.settle()
      doAssert service.snapshot.installReady and not service.installDue(100)
    writeFile(dir / name, "changed")
    if not manual: doAssert service.installDue(103)
    doAssert service.beginRestart(true).isNone
    doAssert service.snapshot.result == rrInstallFailed and service.snapshot.failure == ufInstalledInventory
    doAssert not service.snapshot.autoInstall and not service.installDue(200)
    doAssert readFile(dir / name) == "changed" and not interrupted(dir)
    if name in [HelperName, BuildManifest]: copyFile(src / name, dir / name)
    else: removeFile(dir / name)
  doAssert service.beginRestart(true).get.directory == original.directory
  doAssert downloads.load() == count + 1
  echo "cached handoff, rollback, changed files and retry passed, manual=", manual, " downloads=1"

cachedRound(true)
cachedRound(false)
