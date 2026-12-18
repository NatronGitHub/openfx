"""-s @begin-edit, -s @end-edit and -s @dump-params: the instance edit test hook of hostDemo and python -m
ofxhost.hostdemo ("Instance Edits" in Documentation/sources/Guide/ofxDemoHosts.rst). @begin-edit and @end-edit send
kOfxActionBeginInstanceEdit and kOfxActionEndInstanceEdit at their place in the -s sequence, an edit left open is
closed at the end of the run, and @dump-params adds the params' enabled and secret states to the report's
paramCheckpoints. Tester shows its editTest param while an edit is open (and its editTest value 1 or 2 makes the begin
or the end action fail); its enableTest param disables enableDbl. Both hosts give the same exit status, files, report
and stdout (compare()). The actions are core OFX: no extension is needed.
"""

import pytest

from hostdemo_helpers import Q, TESTER, both, compare, errors, set_lines, strict_json

QUERY = [*Q, "-p", TESTER, "--frames", "0", "--query", "--report", "r.json"]
EDIT_ACTIONS = ("beginInstanceEdit", "endInstanceEdit")


def _report(directory):
    return strict_json((directory / "r.json").read_text())


def _edit_actions(report, also=()):
    """The names of the report's instance edit actions (and of the actions in also), in order."""
    return [a["action"] for a in report["actions"] if a["action"] in EDIT_ACTIONS + tuple(also)]


def _states(checkpoint, name):
    """(enabled, secret) of param name in a paramCheckpoints item."""
    p = checkpoint["params"][name]
    return p["enabled"], p["secret"]


@pytest.mark.parametrize("profile", [[], ["--ofx14"], ["--ofx11"]], ids=["default", "ofx14", "ofx11"])
def test_in_order(tmp_path, hosts, profile):
    """The actions and checkpoints come at their place in the -s sequence: params set before @begin-edit, during the
    edit and after @end-edit, and a checkpoint after each step, with its position in the sequence (from 0). The
    actions are core OFX: also in the OFX 1.4 and 1.1 hosts."""
    s, _, sd, _ = compare(tmp_path, hosts, [*QUERY, *profile, "-s", "enableTest=1", "-s", "@dump-params",
                                            "-s", "@begin-edit", "-s", "@dump-params", "-s", "enableTest=0",
                                            "-s", "@dump-params", "-s", "@end-edit", "-s", "@dump-params",
                                            "-s", "enableTest=1"])
    assert s.returncode == 0, s.stderr
    r = _report(sd)
    assert [(a["action"], a.get("param")) for a in r["actions"]
            if a["action"] in EDIT_ACTIONS or a["action"] == "instanceChanged"] == [
        ("instanceChanged", "enableTest"), ("beginInstanceEdit", None), ("instanceChanged", "enableTest"),
        ("endInstanceEdit", None), ("instanceChanged", "enableTest")]
    assert all(a["ok"] for a in r["actions"] if a["action"] in EDIT_ACTIONS)
    cps = r["paramCheckpoints"]
    assert [c["position"] for c in cps] == [1, 3, 5, 7]
    # editTest: shown during the edit; enableDbl: disabled by enableTest=1
    assert [_states(c, "editTest") for c in cps] == [(True, True), (True, False), (True, False), (True, True)]
    assert [_states(c, "enableDbl") for c in cps] == [(False, False), (False, False), (True, False), (True, False)]
    # kOfxPropIsInteractive: 1 while the edit is open
    assert [c["interactive"] for c in cps] == [False, True, True, False]
    # every param, in the final report's format
    assert sorted(cps[0]["params"]) == sorted(r["params"])
    assert all(sorted(p) == ["enabled", "secret"] for p in cps[0]["params"].values())
    assert r["params"]["enableDbl"]["enabled"] is False and r["params"]["editTest"]["secret"] is True


def test_edit_left_open(tmp_path, hosts):
    """An edit still open at the end of the run gets kOfxActionEndInstanceEdit after the renders, before the final
    report (editTest is hidden again)."""
    s, _, sd, _ = compare(tmp_path, hosts, [*Q, "-p", TESTER, "--frames", "0", "--format", "pfm", "-o", "out",
                                            "--report", "r.json", "-s", "@begin-edit", "-s", "@dump-params"])
    assert s.returncode == 0, s.stderr
    r = _report(sd)
    assert _edit_actions(r, ("endSequenceRender",)) == ["beginInstanceEdit", "endSequenceRender", "endInstanceEdit"]
    assert _states(r["paramCheckpoints"][0], "editTest") == (True, False)
    assert r["paramCheckpoints"][0]["interactive"] is True
    assert r["params"]["editTest"]["secret"] is True


def test_without_tokens(tmp_path, hosts):
    """Without the tokens: no instance edit action, and an empty paramCheckpoints."""
    s, _, sd, _ = compare(tmp_path, hosts, [*QUERY, "-s", "enableTest=1"])
    assert s.returncode == 0, s.stderr
    r = _report(sd)
    assert _edit_actions(r) == [] and r["paramCheckpoints"] == []


@pytest.mark.parametrize("args, message, checkpoints", [
    # a failed begin stops the run (no later checkpoint); the end follows it (the begin "has been called")
    (["-s", "editTest=1", "-s", "@begin-edit", "-s", "@dump-params"],
     "Error: begin instance edit action failed (status 1)", 0),
    # a failed end stops the run and closes the edit: no second end
    (["-s", "editTest=2", "-s", "@begin-edit", "-s", "@end-edit", "-s", "@dump-params"],
     "Error: end instance edit action failed (status 1)", 0),
    # the end of an edit left open fails
    (["-s", "editTest=2", "-s", "@begin-edit", "-s", "@dump-params"],
     "Error: end instance edit action failed (status 1)", 1),
], ids=["begin", "end", "end-left-open"])
def test_failed_action(tmp_path, hosts, args, message, checkpoints):
    """A failed instance edit action (kOfxStatFailed) fails the run, with the same Error line and report in both
    hosts; the report gives its status, and each begin gets one end."""
    s, i, sd, _ = compare(tmp_path, hosts, [*QUERY, *args])
    assert s.returncode == 1
    assert errors(s) == errors(i) == [message], (s.stderr, i.stderr)
    r = _report(sd)
    assert _edit_actions(r) == list(EDIT_ACTIONS)
    failed = [a for a in r["actions"] if a["action"] in EDIT_ACTIONS and not a["ok"]]
    assert [a["status"] for a in failed] == ["kOfxStatFailed"]
    assert len(r["paramCheckpoints"]) == checkpoints


def test_edit_left_open_after_a_failure(tmp_path, hosts):
    """An edit still open when another step stops the run (here a parameter that the plug-in doesn't have) gets
    kOfxActionEndInstanceEdit too, before the final report."""
    s, i, sd, _ = compare(tmp_path, hosts, [*QUERY, "-s", "@begin-edit", "-s", "noSuchParam=1"])
    assert s.returncode == 1
    assert errors(s) == errors(i) == ['Error: the plug-in has no parameter named "noSuchParam"'], (s.stderr, i.stderr)
    r = _report(sd)
    assert _edit_actions(r) == list(EDIT_ACTIONS)
    assert all(a["ok"] for a in r["actions"] if a["action"] in EDIT_ACTIONS)
    assert r["params"]["editTest"]["secret"] is True


@pytest.mark.parametrize("args, message", [
    (["-s", "@end-edit"], "Error: -s @end-edit: no instance edit is open (-s @begin-edit opens one)"),
    (["-s", "@begin-edit", "-s", "@end-edit", "-s", "@end-edit"],
     "Error: -s @end-edit: no instance edit is open (-s @begin-edit opens one)"),
    (["-s", "@begin-edit", "-s", "@begin-edit"],
     "Error: -s @begin-edit: an instance edit is already open (hostDemo has one editor)"),
    (["-s", "@bogus"], 'Error: unknown -s token "@bogus", expected @begin-edit, @end-edit or @dump-params'),
    (["@x=1"], 'Error: unknown -s token "@x=1", expected @begin-edit, @end-edit or @dump-params'),
], ids=["end-without-begin", "end-twice", "begin-twice", "unknown", "unknown-positional"])
def test_usage_errors(tmp_path, hosts, args, message):
    """The token errors are usage errors: exit status 1, the same message from both hosts, before any plug-in runs
    (no report)."""
    (s, sd), (i, idir) = both(tmp_path, hosts, [*QUERY, *args])
    assert s.returncode == i.returncode == 1
    assert errors(s) == errors(i) == [message], (s.stderr, i.stderr)
    assert not (sd / "r.json").exists() and not (idir / "r.json").exists()


def test_set_lines(tmp_path, hosts):
    """Without --quiet, the tokens log nothing, and the params' "Set ..." lines are as without them."""
    args = ["--no-std-paths", "--no-cache", "-p", TESTER, "--frames", "0", "--query"]
    tokens = ["-s", "@begin-edit", "-s", "@dump-params", "-s", "enableTest=1", "-s", "@end-edit"]
    (s, _), (i, _) = both(tmp_path, hosts, [*args, *tokens])
    assert s.returncode == i.returncode == 0, (s.stderr, i.stderr)
    assert set_lines(s.stderr) == set_lines(i.stderr) == ["Set parameter enableTest = 1"]
