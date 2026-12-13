"""One rolling release, with a recoverable, non-atomic asset switch."""
from update_release import FIXED, require

STAGED = "shiguang-windows-x64-staged.zip"
BACKUP = "shiguang-windows-x64-previous.zip"


def match(asset, release):
    return asset == release["digest"]


def linux(release):
    return release.get("linux", {}) if release else {}


def adding_linux(current, candidate):
    return (current and candidate and not current.get("legacy") and not linux(current)
            and linux(candidate) and current["commit"] == candidate["commit"]
            and current["order"] == candidate["order"])


def newer(previous, candidate):
    return (candidate["order"] > previous["order"] or
            (previous.get("legacy") and candidate["commit"] == previous["commit"]
             and candidate["order"] == previous["order"]))


def validate(r):
    current, pending = r.current, r.pending
    names = r.assets
    require(not (pending and r.retired), "overlapping rolling transactions")
    if r.retired:
        require(current and newer(r.retired, current), "invalid retired source order")
    allowed = {FIXED, STAGED, BACKUP}
    for release in (current, pending, r.retired):
        for name, sha in linux(release).items():
            require(name not in allowed, "overlapping Linux package names")
            allowed.add(name)
            if release is current or (release is pending and r.ref == pending["commit"]
                                      and not adding_linux(current, pending)):
                require(names.get(name) == sha, "missing published Linux package")
            if name in names:
                require(names[name] == sha or (release is pending and names[name] is None),
                        "Linux package differs from signed inventory")
    require(set(names) <= allowed, "unknown rolling release asset")
    legacy = bool(current and current.get("legacy"))
    allowed_refs = {x["commit"] for x in (current, pending) if x and not x.get("legacy")}
    require(r.ref in allowed_refs or (r.ref is None and (current is None or legacy)),
            "unknown rolling machine tag owner")
    if pending:
        require(not current or newer(current, pending) or
                (adding_linux(current, pending) and match(current["digest"], pending)),
                "out-of-order pending transaction")
        if r.ref == pending["commit"]:
            require(names.get(FIXED) == pending["digest"], "tag advanced before Windows switch")
        if current and names.get(FIXED) != current["digest"]:
            require(BACKUP in names, "missing previous Windows asset")
    if STAGED in names:
        require(pending and not adding_linux(current, pending) and
                (names[STAGED] is None or match(names[STAGED], pending)), "unknown staged asset")
    if BACKUP in names:
        require((pending and current and match(names[BACKUP], current)) or
                (not pending and FIXED in names and r.retired and match(names[BACKUP], r.retired)),
                "unknown backup asset")
    if FIXED in names:
        require(any(match(names[FIXED], a) for a in (current, pending) if a),
                "unknown fixed asset")
    if not pending and current:
        require(FIXED in names and match(names[FIXED], current) and (r.ref is None if legacy else r.ref == current["commit"]),
                "published development release is inconsistent")


def commit(r, recovering=False):
    pending = r.pending
    require(FIXED in r.assets and match(r.assets[FIXED], pending), "new fixed asset is missing")
    require(all(r.assets.get(n) == sha for n, sha in linux(pending).items()),
            "incomplete Linux release")
    r.verify_assets()
    if not recovering:
        require(pending["commit"] == r.main_head(), "main changed before committing release")
    # Persist the verified predecessor alongside the new stable notes until cleanup.
    r.set_notes(pending, None, r.current if BACKUP in r.assets else None)
    if not r.retired:
        r.confirm_current()
    collect(r)


def collect(r):
    if r.retired:
        r.confirm_current()
        if BACKUP in r.assets:
            require(match(r.assets[BACKUP], r.retired), "backup differs from signed previous release")
            r.delete(BACKUP)
        for name in linux(r.retired):
            if name in r.assets:
                r.delete(name)
        r.verify_assets()
        r.set_notes(r.current, None)


def abort(r, replacement):
    """Restore the old fixed name before removing any candidate asset."""
    if not adding_linux(r.current, r.pending) and FIXED in r.assets and match(r.assets[FIXED], r.pending):
        require(STAGED not in r.assets, "cannot safely undo candidate asset name")
        r.verify_assets()
        r.rename(FIXED, STAGED)
    if BACKUP in r.assets:
        r.verify_assets()
        r.rename(BACKUP, FIXED)
    if STAGED in r.assets:
        r.delete(STAGED)
    for name in linux(r.pending):
        if name in r.assets:
            r.delete(name)
    r.set_notes(r.current, replacement)


def publish(r, new):
    validate(r)
    pending = r.pending
    if adding_linux(r.current, new):
        # Keep the already signed fixed ZIP and machine tag; only add Linux.
        new = dict(new, digest=r.current["digest"], note=r.current.get("note"))
    elif r.current and new["commit"] == r.current["commit"] and not pending and not r.current.get("legacy"):
        if r.retired and new["commit"] == r.main_head(): collect(r)
        return  # Readback and payload equivalence were checked by the caller.
    require(new["commit"] == r.main_head(), "obsolete build is not current main")
    if pending:
        require((pending["commit"], pending["order"]) == (new["commit"], new["order"])
                or newer(pending, new), "obsolete pending build sequence")
    if pending and (pending["commit"] != new["commit"] or
                    (linux(pending) and linux(pending) != linux(new))):
        if r.ref == pending["commit"] and not adding_linux(r.current, pending):
            # The ref is already advanced; finish this interrupted switch,
            # rather than moving it backwards. New builds still go forward.
            commit(r, recovering=True)
            if r.current["commit"] == new["commit"]:
                return
        else:
            abort(r, new)
        pending = r.pending
    collect(r)
    if r.current:
        require(adding_linux(r.current, new) or newer(r.current, new), "obsolete development build sequence")
    if pending and not r.assets.get(STAGED) and r.assets.get(FIXED) != pending["digest"]:
        # Signed state existed before upload. No candidate bytes were visible,
        # so another attempt for the same identity can replace its signature.
        require(BACKUP not in r.assets, "cannot recover a missing staged asset")
        r.set_notes(r.current, new)
        pending = new
    elif not pending:
        r.set_notes(r.current, new)
        pending = new
    for name, sha in linux(pending).items():
        if not r.assets.get(name):
            r.upload(name, dict(new, path=new["linux_dir"] / name, digest=sha))
            require(r.assets.get(name) == sha, "Linux upload failed digest readback")
    if not r.assets.get(STAGED) and r.assets.get(FIXED) != pending["digest"]:
        r.upload(STAGED, new)
        require(match(r.assets[STAGED], pending), "staged upload differs from signed metadata")
    if r.assets.get(FIXED) != pending["digest"]:
        if FIXED in r.assets:
            r.verify_assets()
            require(pending["commit"] == r.main_head(), "main changed before asset switch")
            r.rename(FIXED, BACKUP)
        r.verify_assets()
        require(pending["commit"] == r.main_head(), "main changed during asset switch")
        r.rename(STAGED, FIXED)
    if r.ref != pending["commit"]:
        r.verify_assets()
        require(pending["commit"] == r.main_head(), "main changed before tag advance")
        r.move_ref(pending["commit"])
    commit(r)
    if adding_linux(r.current, new):
        publish(r, new)  # Finish an interrupted Windows-only switch before attaching Linux.
