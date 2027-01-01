import std/[atomics, base64, json, monotimes, options, os, strutils, tempfiles, times]
import update_install, update_package, update_policy, updater

type
  UpdateFetch* = proc(url: string; limit, milliseconds: int): string {.nimcall, gcsafe.}
  # One failure class per source of doubt, so the round's reason never depends on
  # matching an English diagnostic: the source, the remote signature or the
  # running install's own signed inventory.
  UpdateCheckError = object of CatchableError
  UpdateNetworkError = object of UpdateCheckError
  UpdateSignatureError = object of UpdateCheckError
  UpdateLocalInventoryError = object of UpdateCheckError
  UpdateLocalIoError = object of UpdateCheckError
  Release = object
    manifest: VerifiedManifest
    body, signature: string
  InventoryProofPair = tuple[body, signature: string]
  StagedUpdate* = object
    directory*: string
    manifestBody*, signature*, priorBody*, priorSignature*: string
    build*: UpdateBuild
  WorkerInput = object
    job: UpdateJob
    hasStage: bool
    installed: UpdateBuild
    release: Release
    key, root, installedDir: string
    fetch: UpdateFetch
  WorkerResult = object
    job: UpdateJob
    release: Option[Release]
    stage: Option[StagedUpdate]
    error: string
    failure: UpdateFailure
  WorkerMailbox = object
    input: Channel[WorkerInput]
    output: Channel[WorkerResult]
    done: Atomic[bool]           # worker stored release after its final send returned
  UpdateService* = ref object
    policy: Updater
    key, root, installedDir: string
    fetch: UpdateFetch
    release: Option[Release]
    staged: Option[StagedUpdate]
    mailbox: ptr WorkerMailbox
    worker: Thread[ptr WorkerMailbox]
    running, closed: bool
    retryAt: int64

const
  Api = "https://api.github.com/repos/" & UpdateRepo & "/releases"
  Marker = "<!-- shiguang-update-v2 "
  BudgetMs = 30000
  ListingLimit = 2 * 1024 * 1024
  # 单一分页常量：请求 URL、列表校验上限和截断判断必须始终一致。
  # 生成的 URL 必须与 update_http_win.c 白名单里的字面量逐字相同。
  ListingPage = 30

proc checkedGet(fetch: UpdateFetch; url: string; limit: int; deadline: MonoTime): string =
  let remaining = (deadline - getMonoTime()).inMilliseconds
  if remaining <= 0: raise newException(UpdateNetworkError, "update network deadline")
  try:
    result = fetch(url, limit, int(remaining))
  except UpdateCheckError: raise
  except CatchableError as e:
    raise newException(UpdateNetworkError, e.msg)
  if result.len > limit or getMonoTime() > deadline:
    raise newException(UpdateNetworkError, "update response exceeded its time or size limit")

proc parsed(body: string): JsonNode =
  ## A malformed answer is a source failure, not a verdict about this install.
  try: result = parseJson(body)
  except JsonParsingError as e:
    raise newException(UpdateNetworkError, e.msg)

proc signedRelease(key: string; entry: JsonNode): Option[Release] =
  if entry.kind != JObject or entry{"draft"}.getBool(true): return
  let tag = entry{"tag_name"}.getStr()
  let body = entry{"body"}.getStr()
  let assets = entry{"assets"}
  if assets.isNil or assets.kind != JArray: return
  var present = false
  for asset in assets:
    present = present or asset{"name"}.getStr() == UpdateZip
  if not present: return
  for line in body.splitLines():
    if not line.startsWith(Marker): continue
    if result.isSome or not line.endsWith(" -->") or line.len > MaxManifestBytes * 2:
      return none(Release)
    let fields = line[Marker.len ..< line.len - 4].split(' ')
    if fields.len != 2: return none(Release)
    try:
      let body = decode(fields[0])
      if encode(body) != fields[0]: return none(Release)
      let manifest = verifyManifest(key, body, fields[1])
      if not manifest.hasInventory or manifest.releaseTag != tag or
          (manifest.build.channel == ucTest) != entry{"prerelease"}.getBool():
        return none(Release)
      result = some(Release(manifest: manifest, body: body, signature: fields[1]))
    except ValueError:
      return none(Release)

proc routed(entry: JsonNode; installed: UpdateBuild; channel: UpdateChannel): bool =
  ## Release-level routing checks that precede signature verification. Used only to
  ## tell "nothing newer" apart from "the qualifying release failed verification".
  if entry.kind != JObject or entry{"draft"}.getBool(true): return false
  let tag = entry{"tag_name"}.getStr()
  let prerelease = entry{"prerelease"}.getBool()
  let assets = entry{"assets"}
  if assets.isNil or assets.kind != JArray: return false
  var present = false
  for asset in assets: present = present or asset{"name"}.getStr() == UpdateZip
  if not present: return false
  if prerelease: return channel == ucTest and tag == DevTag
  if stableVersion(tag).isNone: return false
  installed.channel != ucStable or stableUpdateAllowed(installed.version, tag)

proc discover(input: WorkerInput; deadline: MonoTime): Option[Release] =
  let listing = parsed(checkedGet(input.fetch, Api & "?per_page=" & $ListingPage,
    ListingLimit, deadline))
  if listing.kind != JArray or listing.len > ListingPage:
    raise newException(UpdateNetworkError, "invalid GitHub release listing")
  # GitHub returns the complete listing whenever it is shorter than the requested page,
  # so extra queries there cannot add a candidate and must not be repeated.
  let maybeTruncated = listing.len >= ListingPage
  var releases: seq[Release]
  var builds: seq[UpdateBuild]
  var hasStable, hasTest = false
  var refused = ""     # a routed release whose signed manifest was refused
  proc absorb(entry: JsonNode) =
    let release = signedRelease(input.key, entry)
    if release.isSome:
      releases.add(release.get)
      builds.add(release.get.manifest.build)
      hasStable = hasStable or release.get.manifest.build.channel == ucStable
      hasTest = hasTest or release.get.manifest.build.channel == ucTest
    elif routed(entry, input.installed, input.job.channel):
      refused = entry{"tag_name"}.getStr()
  for entry in listing: absorb(entry)
  if maybeTruncated and not hasStable:
    let latest = checkedGet(input.fetch, Api & "/latest", ListingLimit, deadline)
    if latest != "":       # WinHTTP uses empty body for API 404 (no formal release).
      absorb(parsed(latest))
  if maybeTruncated and input.job.channel == ucTest and not hasTest:
    let item = checkedGet(input.fetch, Api & "/tags/" & DevTag, ListingLimit, deadline)
    if item != "":
      absorb(parsed(item))
  let choice = selectUpdate(input.installed, input.job.channel, builds)
  if choice.isSome:
    for release in releases:
      if release.manifest.build == choice.get:
        if result.isSome and result.get.body != release.body:
          raise newException(UpdateSignatureError, "conflicting signed payloads for update build")
        result = some(release)
    return
  if refused.len != 0:
    # Signature, manifest or inventory proof failed for a release that routes to this
    # channel: that is an incomplete check, never "already up to date".
    raise newException(UpdateSignatureError,
      "a qualifying update release failed signature or manifest verification")

proc installedProof(dir, key: string; installed: UpdateBuild; candidate: VerifiedManifest): InventoryProofPair =
  ## Missing or invalid trust material and file access failures both block installation.
  try:
    let body = readBounded(dir / InventoryName, MaxManifestBytes, missing = true)
    let proof = readBounded(dir / InventoryProof, 128, missing = true)
    if body != "" and proof != "":
      if body.usesEmbeddedProof: raise newException(ValueError, "invalid inventory format")
      result = (body, proof)
    else:
      let json = readBounded(dir / BuildManifest, MaxPriorBytes, missing = true)
      result = embeddedPrior(json, body, proof)
    let previous = installedInventory(key, result.body, result.signature, installed)
    # Surface ownership failures while the old app is still running. The helper
    # repeats the check when it actually makes the backups.
    for entry in candidate.managedFiles:
      discard ownedBytes(dir, entry.name, previous)
  except OSError, IOError:
    raise newException(UpdateLocalIoError, getCurrentExceptionMsg())
  except ValueError as e:
    raise newException(UpdateLocalInventoryError, e.msg)

proc workerTurn(m: ptr WorkerMailbox) {.thread.} =
  let input = m.input.recv()
  var outcome = WorkerResult(job: input.job)
  try:
    let deadline = getMonoTime() + initDuration(milliseconds = BudgetMs)
    case input.job.kind
    of ujCheck:
      if input.key.len != 128 or input.installed.order == 0:
        raise newException(ValueError, "update trust is not configured")
      outcome.release = discover(input, deadline)
      if outcome.release.isSome and input.release.body.len != 0 and
          outcome.release.get.manifest.build == input.release.manifest.build:
        if outcome.release.get.body != input.release.body:
          raise newException(UpdateSignatureError, "signed update changed for the cached build")
        if input.hasStage:
          discard installedProof(input.installedDir, input.key, input.installed, input.release.manifest)
    of ujDownload:
      let release = input.release
      let manifest = release.manifest
      let bytes = checkedGet(input.fetch, manifest.packageUrl, manifest.packageSize, deadline)
      let dir = createTempDir("sg-update-", "", input.root)
      try:
        let stage = dir / "payload"
        stagePackage(manifest, bytes, stage, input.key)
        discard installedProof(input.installedDir, input.key, input.installed, input.release.manifest)
        outcome.stage = some(StagedUpdate(directory: stage, build: manifest.build,
          manifestBody: release.body, signature: release.signature))
      except CatchableError:
        removeDir(dir)
        raise
  except UpdateLocalInventoryError as e:
    outcome.failure = ufInstalledInventory
    outcome.error = e.msg
  except UpdateLocalIoError as e:
    outcome.failure = ufInstalledIo
    outcome.error = e.msg
  except UpdateSignatureError as e:
    outcome.failure = ufRemoteSignature
    outcome.error = e.msg
  except UpdateNetworkError as e:
    outcome.failure = ufNetwork
    outcome.error = e.msg
  except CatchableError as e:
    outcome.failure = ufInternal
    outcome.error = e.msg
  m.output.send(move outcome)   # the only message this worker ever sends
  m.done.store(true, moRelease)  # release: the queue now holds the final result

proc newUpdateService*(root: string; installed: UpdateBuild; key: string;
                       fetch: UpdateFetch; installedDir = ""): UpdateService =
  result = UpdateService(root: root, key: key, fetch: fetch, installedDir: installedDir,
    policy: openUpdater(root / "update.settings", installed))

func snapshot*(s: UpdateService): UpdateSnapshot = s.policy.snapshot

proc dropStage(s: UpdateService) =
  if s.staged.isSome:
    let path = s.staged.get.directory.parentDir
    s.staged = none(StagedUpdate)
    try: removeDir(path)
    except OSError: discard   # Unused private stage; never delete any install files here.

proc finish(s: UpdateService; r: WorkerResult) =
  let before = s.snapshot.candidate
  let build = if r.release.isSome: some(r.release.get.manifest.build) else: none(UpdateBuild)
  if s.policy.complete(r.job, build, r.error, r.failure):
    case r.job.kind
    of ujCheck:
      if before != s.snapshot.candidate:
        s.dropStage()
        s.release = r.release
    of ujDownload:
      if r.stage.isSome:
        s.dropStage()
        s.staged = r.stage
      elif r.error.len == 0:
        raise newException(ValueError, "updater returned no staged files")
  elif r.stage.isSome:
    try: removeDir(r.stage.get.directory.parentDir)
    except OSError: discard

proc freeMailbox(s: UpdateService) =
  s.mailbox.input.close()
  s.mailbox.output.close()
  deallocShared(s.mailbox)
  s.mailbox = nil
  s.running = false

proc collect(s: UpdateService) =
  # Poll the worker's own completion flag instead of Channel.tryRecv: tryRecv reads
  # queue state before taking the channel lock, which races with rawSend's first
  # write. The flag is stored only after the final send returned, so a true load
  # (acquire) guarantees exactly one message to collect on this thread.
  if not s.running or not s.mailbox.done.load(moAcquire): return
  joinThread(s.worker)         # Only thread teardown after it sent the final result.
  let outcome = s.mailbox.output.recv()   # exactly one message per worker
  s.freeMailbox()
  s.finish(outcome)

proc launch(s: UpdateService; job: UpdateJob) =
  # Nim 2.2 close() frees a queue without zeroing its internal data pointer.
  # Never reopen the same channel, and allocate its storage on the shared heap.
  s.mailbox = cast[ptr WorkerMailbox](allocShared0(sizeof(WorkerMailbox)))
  s.mailbox.done.store(false, moRelaxed)  # explicit, before the worker exists
  s.mailbox.input.open(1)
  s.mailbox.output.open(1)
  let input = WorkerInput(job: job, installed: s.snapshot.installed, hasStage: s.staged.isSome,
    key: s.key, root: s.root, fetch: s.fetch, installedDir: s.installedDir,
    release: (if s.release.isSome: s.release.get else: default(Release)))
  try:
    createThread(s.worker, workerTurn, s.mailbox)
  except CatchableError as e:
    s.freeMailbox()
    discard s.policy.complete(job, error = e.msg)
    return
  s.running = true
  s.mailbox.input.send(input)

proc tick*(s: UpdateService; now, monotonicSeconds: int64) =
  if s.closed: return
  s.collect()
  if monotonicSeconds < s.retryAt: return
  try:
    let job = s.policy.onTimer(now)
    if job.isSome: s.launch(job.get)
  except CatchableError as error:
    s.retryAt = monotonicSeconds + 60
    s.policy.checkPersistenceFailed(error.msg)
    s.dropStage()
    s.release = none(Release)

proc tick*(s: UpdateService; now: int64) =
  s.tick(now, getMonoTime().ticks div 1_000_000_000)

proc setChannel*(s: UpdateService; channel: UpdateChannel): bool =
  if s.closed: return false
  result = s.policy.setChannel(channel)
  if result and s.snapshot.candidate.isNone:
    s.dropStage()
    s.release = none(Release)

proc setAutoDownload*(s: UpdateService; enabled: bool): bool =
  not s.closed and s.policy.setAutoDownload(enabled)

proc download*(s: UpdateService): bool =
  if s.closed: return false
  let job = s.policy.requestDownload()
  if job.isNone: return false
  s.launch(job.get)
  true

proc checkNow*(s: UpdateService; now: int64): bool =
  ## One explicit "check and install" round from the settings action. Returns
  ## whether the round accepted the click — a click merged into a running check or
  ## queued behind a transfer is accepted without creating a second worker, so the
  ## UI must not report it as an unavailable check.
  if s.closed: return false
  try:
    let request = s.policy.requestCheck(now)
    if request.job.isSome: s.launch(request.job.get)
    request.accepted
  except CatchableError as error:
    s.policy.checkPersistenceFailed(error.msg)
    false

proc cancelAutoInstall*(s: UpdateService): bool =
  ## Drops the one-shot authorization; a transfer in flight is left running.
  not s.closed and s.policy.cancelAutoInstall()

proc installArmed*(s: UpdateService): bool =
  s != nil and not s.closed and s.snapshot.autoInstall

proc installDue*(s: UpdateService; monotonicSeconds: int64): bool =
  ## Once per timer turn: opens/advances the visible cancel window for this round.
  ## A ready phase without the verified stage of its candidate is never installable.
  if s.closed or s.snapshot.phase != upReady or not s.snapshot.installReady: return false
  if s.staged.isNone or s.snapshot.candidate.isNone or
      s.staged.get.build != s.snapshot.candidate.get:
    discard s.policy.cancelAutoInstall()
    return false
  s.policy.installDue(monotonicSeconds)

proc beginRestart*(s: UpdateService; safeToExit: bool): Option[StagedUpdate] =
  if s.closed or s.staged.isNone or s.release.isNone: return
  var stage = s.staged.get
  if not s.policy.requestRestart(safeToExit, some(stage.build)): return
  # Only after the one-shot restart gate, never during idle/cancel-window ticks.
  # This snapshot goes to the helper and must describe the files present now.
  try:
    let prior = installedProof(s.installedDir, s.key, s.snapshot.installed, s.release.get.manifest)
    stage.priorBody = prior.body
    stage.priorSignature = prior.signature
    return some(stage)
  except UpdateLocalInventoryError as e:
    s.policy.restartFailed(e.msg, ufInstalledInventory)
  except UpdateLocalIoError as e:
    s.policy.restartFailed(e.msg, ufInstalledIo)

proc restartFailed*(s: UpdateService; error: string) =
  s.policy.restartFailed(error)

proc close*(s: UpdateService) =
  if s.closed: return
  s.closed = true
  if s.running:
    joinThread(s.worker)       # Shutdown only, bounded by transfer deadline.
    let outcome = s.mailbox.output.recv()
    s.freeMailbox()
    s.finish(outcome)
  if s.snapshot.phase != upRestarting: s.dropStage()

proc closeIfIdle*(s: UpdateService) =
  ## Window shutdown must not wait for a transfer in progress.
  if not s.running: s.close()
