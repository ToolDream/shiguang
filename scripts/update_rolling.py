"""One rolling release, with a recoverable, non-atomic asset switch."""
from linux_assets import FIXED_LINUX
from update_release import FIXED, require

STAGED = "shiguang-windows-x64-staged.zip"
BACKUP = "shiguang-windows-x64-previous.zip"


def linux(release):
    return release.get("linux", {}) if release else {}


def files(release):
    # Promote the Windows updater ZIP last. An unchanged asset stays in place.
    return {**linux(release), FIXED: release["digest"]} if release else {}


def staged(name):
    if name == FIXED:
        return STAGED
    return name + ".staged" if name in FIXED_LINUX else name


def previous(name):
    if name == FIXED:
        return BACKUP
    # Historical v1 Linux names were already unique per version.
    return name + ".previous" if name in FIXED_LINUX else name


def retired_files(old, new):
    active = files(new)
    return {previous(n): sha for n, sha in files(old).items() if active.get(n) != sha}


def adding_linux(current, candidate):
    old_names, new_names = set(linux(current)), set(linux(candidate))
    return (current and candidate and not current.get("legacy") and new_names
            and (not old_names or (old_names.isdisjoint(FIXED_LINUX) and new_names == set(FIXED_LINUX)))
            and current["commit"] == candidate["commit"] and current["order"] == candidate["order"])


def newer(previous, candidate):
    return (candidate["order"] > previous["order"] or
            (previous.get("legacy") and candidate["commit"] == previous["commit"]
             and candidate["order"] == previous["order"]))


def transition(old, new):
    return newer(old, new) or (adding_linux(old, new) and old["digest"] == new["digest"])


def validate(r):
    current, pending = r.current, r.pending
    names = r.assets
    require(not (pending and r.retired), "overlapping rolling transactions")
    if r.retired:
        require(current and transition(r.retired, current), "invalid retired source order")
    legacy = bool(current and current.get("legacy"))
    allowed_refs = {x["commit"] for x in (current, pending) if x and not x.get("legacy")}
    require(r.ref in allowed_refs or (r.ref is None and (current is None or legacy)),
            "unknown rolling machine tag owner")
    if pending:
        require(not current or transition(current, pending), "out-of-order pending transaction")

    # A changed slot goes old -> backup + staged -> backup + new. Backups may
    # disappear only after the new notes are committed, never mid-switch.
    active, candidate = files(current), files(pending)
    owned = set()
    for name, sha in active.items():
        old = previous(name)
        if name in candidate and candidate[name] != sha and old in names:
            require(names.get(old) == sha and
                    (name in names or names.get(staged(name)) == candidate[name]),
                    "invalid backup or missing staged asset")
            owned.add(old)
        else:
            require(names.get(name) == sha, "missing or changed current asset")
            owned.add(name)
    for name, sha in candidate.items():
        if active.get(name) == sha:
            continue
        stage = staged(name)
        if name not in owned and name in names and name != stage:
            require(names[name] == sha, "unknown promoted asset")
            owned.add(name)
        elif stage in names:
            require(names[stage] in (None, sha), "unknown staged asset")
            owned.add(stage)
    for name, sha in retired_files(r.retired, current).items():
        if name in names:
            require(names[name] == sha, "unknown retired asset")
            owned.add(name)
    require(set(names) == owned, "unknown rolling release asset")
    if pending and r.ref == pending["commit"] and not adding_linux(current, pending):
        require(all(names.get(n) == h for n, h in candidate.items()), "tag advanced before asset switch")


def commit(r, recovering=False):
    pending = r.pending
    require(all(r.assets.get(n) == h for n, h in files(pending).items()), "incomplete release")
    r.verify_assets()
    if not recovering:
        require(pending["commit"] == r.main_head(), "main changed before committing release")
    retired = r.current if retired_files(r.current, pending) else None
    r.set_notes(pending, None, retired)
    if not retired:
        r.confirm_current()
    collect(r)


def collect(r):
    if r.retired:
        r.confirm_current()
        for name, sha in retired_files(r.retired, r.current).items():
            if name in r.assets:
                require(r.assets[name] == sha, "backup differs from signed previous release")
                r.delete(name)
        r.verify_assets()
        r.set_notes(r.current, None)
        r.confirm_current()


def abort(r, replacement):
    """Restore all old names before deleting any staged candidate."""
    active, candidate = files(r.current), files(r.pending)
    for name, sha in reversed(candidate.items()):
        if active.get(name) == sha or staged(name) == name:
            continue
        if r.assets.get(name) == sha:
            r.verify_assets()
            r.rename(name, staged(name))
        if previous(name) in r.assets:
            r.verify_assets()
            r.rename(previous(name), name)
    for name in candidate:
        if staged(name) in r.assets:
            r.delete(staged(name))
    r.set_notes(r.current, replacement)


def publish(r, new):
    validate(r)
    pending = r.pending
    if adding_linux(r.current, new):
        # A same-source Linux migration must not replace the signed Windows ZIP.
        new = dict(new, digest=r.current["digest"], note=r.current.get("note"), run=r.current.get("run"))
    elif r.current and new["commit"] == r.current["commit"] and not pending and not r.current.get("legacy"):
        if r.retired and new["commit"] == r.main_head():
            collect(r)
        return
    require(new["commit"] == r.main_head(), "obsolete build is not current main")
    if pending:
        require((pending["commit"], pending["order"]) == (new["commit"], new["order"])
                or newer(pending, new), "obsolete pending build sequence")
    if pending and (pending["commit"] != new["commit"] or
                    (linux(pending) and linux(pending) != linux(new))):
        if r.ref == pending["commit"] and not adding_linux(r.current, pending):
            # Finish an already advanced tag before considering a newer build.
            commit(r, recovering=True)
            return publish(r, new)
        abort(r, new)
        pending = r.pending
    collect(r)
    if r.current:
        require(transition(r.current, new), "obsolete development build sequence")
    if pending and not r.assets.get(STAGED) and r.assets.get(FIXED) != pending["digest"]:
        # No ZIP to read back yet. Only identical verified bytes can supply the pending run.
        require(BACKUP not in r.assets, "cannot recover a missing staged asset")
        if pending["digest"] == new["digest"]:
            pending["run"] = new.get("run")
        else:
            pending = None
    if not pending:
        r.set_notes(r.current, new)
        pending = new

    candidate = files(pending)
    for name, sha in candidate.items():
        stage = staged(name)
        if r.assets.get(name) == sha or r.assets.get(stage) == sha:
            continue
        asset = new if name == FIXED else dict(new, path=new["linux_dir"] / name, digest=sha)
        r.upload(stage, asset)
        require(r.assets.get(stage) == sha, "staged upload differs from signed metadata")

    def switch(old, target):
        r.verify_assets()
        require(pending["commit"] == r.main_head(), "main changed during asset switch")
        r.rename(old, target)

    for name, sha in candidate.items():
        if r.assets.get(name) != sha:
            if name in r.assets:
                switch(name, previous(name))
            switch(staged(name), name)
    if r.ref != pending["commit"]:
        r.verify_assets()
        require(pending["commit"] == r.main_head(), "main changed before tag advance")
        r.move_ref(pending["commit"])
    commit(r)
    if adding_linux(r.current, new):
        publish(r, new)  # An interrupted Windows-only switch was completed first.
