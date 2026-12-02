"""Source contract only; not a Swift build, Apple picker, or device test."""
from pathlib import Path
root = Path(__file__).resolve().parents[1]
app = (root / "clients/apple/iOS/App.swift").read_text()

def method(name):
    start = app.index("func " + name + "(")
    end = app.find("\n    }\n", start)
    assert end != -1
    return app[start:end]

for entry in ("pasteFile", "documentPicker", "picker", "reviewDraft"):
    body = method(entry)
    assert "reviewPicked(" in body, entry + " bypasses recipient confirmation"
    if entry != "reviewDraft":
        assert body.index("reviewPicked(") < body.index("finish("), entry
    else:
        assert "frozen: m.ceiling" in body and "submitMobile(file, narrowed)" in body
assert "SGMobileChoose" in app and "confirmBtn.isEnabled" in app
assert "cancelPicked()" in method("background")
assert "narrowed" in method("confirmPicked")
for file in ("clients/apple/Share/ShareView.swift", "clients/apple/iOS/MobileImport.swift"):
    text = (root / file).read_text()
    assert not any(x in text for x in ("SGMobileChoose", "SGState(", "SGMobileSubmitFD", "SGControl("))
print("Swift source: four entry points review before submission; shared extension sources do not query main-app peers or submit")
