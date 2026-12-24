"""--field-order Clip=none|lower|upper and --field-to-render none|both|lower|upper, the test hooks of the plug-ins that
handle fielded footage (https://github.com/NatronGitHub/openfx-misc/issues/693; "Fielded Clips" in
Documentation/sources/Guide/ofxDemoHosts.rst), in hostDemo and python -m ofxhost.hostdemo: the same files, report,
messages and errors in both.

--field-order sets an input's kOfxImageClipPropFieldOrder; the output's default fielding is the field order of the
first fielded connected input, by clip name ("if any of the input clips are fielded, so will the output clip",
ofxClipPreferences.rst). --field-to-render sets kOfxImageEffectPropFieldToRender of isIdentity and render. The images
of a fielded clip have kOfxImagePropField the field to render, none included, those of an unfielded clip none, so
that the Support library's debug check passes (checkBadRenderScaleOrField(): the image field is the field to
render). Tester's fieldTest param sends what the plug-in sees as messages; the Field sample (Support/Plugins/Field)
renders differently for each field. --setable-fielding sets the host's kOfxImageEffectPropSetableFielding to 1 (default
0), so that a plug-in may change the output fielding in getClipPreferences: Tester's outputFieldingTest, defined only
then, does it, as NoOp's Set Field Order; without it, HostSupport ignores the output fielding that a plug-in sets
anyway (forceOutputFieldingTest), with a warning. The hooks are core OFX: no extension needed.
"""

import pytest

from hostdemo_helpers import INVERT, Q, TESTER, both, compare, errors, normalized, output_files, read_json, read_ppm

FIELD = "net.sf.openfx.fieldPlugin"  # Support/Plugins/Field: its render depends on the field to render
OFX_FIELD = {"none": "OfxFieldNone", "both": "OfxFieldBoth", "lower": "OfxFieldLower", "upper": "OfxFieldUpper"}


def _messages(stdout: str) -> list:
    """The distinct plug-in messages of a run, in order (each view of a frame sends the same)."""
    out = []
    for line in stdout.replace("OfxMessageMessage ", "\n").splitlines():
        line = line.strip()
        # (debug builds of the Support library print the suite errors that it catches: here, at describe, the
        # kOfxStatErrUnknown of Tester's view params in a host without their types, which then gets the Int fallbacks)
        if line.startswith("Throwing suite exception! "):
            continue
        if line and line not in out:
            out.append(line)
    return out


@pytest.mark.parametrize("orders, inputs, field, source_image, output", [
    ([], [], "none", "none", "none"),
    (["Source=lower"], [], "lower", "lower", "lower"),
    (["Source=upper"], [], "both", "both", "upper"),
    # a fielded input rendered with the field to render none: its images have none too
    (["Source=lower"], [], "none", "none", "lower"),
    # the first fielded connected input by clip name: Extra before Source
    (["Source=upper", "Extra=lower"], [], "upper", "upper", "lower"),
    # a disconnected input doesn't make the output fielded
    (["Source=none", "Extra=upper"], ["-i", "Extra=none"], "none", "none", "none"),
], ids=["default", "lower", "both", "fielded-none", "extra-first", "extra-disconnected"])
def test_tester_sees_fields(tmp_path, hosts, orders, inputs, field, source_image, output):
    """Tester (fieldTest) gets the field to render in isIdentity and render, the field order of each clip (the
    Output's: the default fielding, which it doesn't change) and its Source image's field; the report has them too
    (inputs fieldOrder, clipPreferences outputFielding, renders fieldToRender); the same with both hosts."""
    args = [*Q, "-p", TESTER, "--frames", "0", "--report", "r.json", "-o", "out", "-s", "fieldTest=1", *inputs,
            "--field-to-render", field]
    for o in orders:
        args += ["--field-order", o]
    s, _, sd, _ = compare(tmp_path, hosts, args)
    assert s.returncode == 0, s.stderr
    order = dict(o.split("=") for o in orders)
    msgs = _messages(s.stdout)
    assert msgs[:2] == [f"isIdentity field: {field}",
                        f"render field: {field}; field order: Source {order.get('Source', 'none')}, "
                        f"Extra {order.get('Extra', 'none')}, Output {output}; Source image field: {source_image}"], \
        s.stdout
    r = read_json(sd / "r.json")
    assert {c: x["fieldOrder"] for c, x in r["inputs"].items()} == {
        "Source": OFX_FIELD[order.get("Source", "none")], "Extra": OFX_FIELD[order.get("Extra", "none")]}
    assert r["clipPreferences"]["outputFielding"] == OFX_FIELD[output]
    assert r["renders"] and all(x["fieldToRender"] == OFX_FIELD[field] for x in r["renders"])


@pytest.mark.parametrize("field, red, blue", [("none", 255 - 128, 255 - 128), ("lower", 255, 255 - 128),
                                              ("upper", 255 - 128, 255)])
def test_field_sample_renders_the_field(tmp_path, hosts, facts, field, red, blue):
    """The Field sample sets red to its maximum in the lower field's render, blue in the upper field's, and inverts
    otherwise: its Source fielded lower-first (none: unfielded), the field to render reaches its render, the output's
    default fielding is the Source's (the sample sets none, as NoOp without its Set Field Order), and both hosts
    write the same files and report."""
    order = [] if field == "none" else ["--field-order", "Source=lower"]
    s, _, sd, _ = compare(tmp_path, hosts, [*Q, "-p", FIELD, "--frames", "0", "-i", "Source=solid:0.5,0.5,0.5,1",
                                            "--report", "r.json", "-o", "out", *order, "--field-to-render", field])
    assert s.returncode == 0, s.stderr
    r = read_json(sd / "r.json")
    assert r["clipPreferences"]["outputFielding"] == OFX_FIELD["none" if field == "none" else "lower"]
    a = read_ppm(sd / f"{facts.stems('out')[0]}.ppm")
    assert (a[..., 0].min(), a[..., 0].max(), a[..., 2].min(), a[..., 2].max()) == (red, red, blue, blue)


@pytest.mark.parametrize("setable", [False, True], ids=["default", "setable"])
def test_output_fielding_param_needs_setable_fielding(tmp_path, hosts, setable):
    """Tester defines outputFieldingTest only in a host with kOfxImageEffectPropSetableFielding 1, as NoOp its Set Field
    Order: hostDemo and the Python host advertise 0, and 1 with --setable-fielding (also in the OFX 1.4 profile, which
    lists the property)."""
    flags = ["--setable-fielding"] if setable else []
    for profile in ([], ["--ofx14"]):
        d = tmp_path / ("ofx14" if profile else "full")
        (s, sd), (i, idir) = both(d, hosts, [*Q, *profile, *flags, "-p", TESTER, "--describe", "d.json"])
        assert s.returncode == i.returncode == 0, (s.stderr, i.stderr)
        for x in (sd, idir):
            p = [q["name"] for q in read_json(x / "d.json")["contexts"]["OfxImageEffectContextFilter"]["params"]]
            assert ("outputFieldingTest" in p) == setable, (x, p)


@pytest.mark.parametrize("value, source, field, output", [
    (2, "none", "none", "upper"),
    (1, "upper", "lower", "lower"),
    (2, "lower", "lower", "upper"),
    (0, "lower", "lower", "lower"),
], ids=["unfielded-input", "lower", "upper", "unset"])
def test_setable_fielding_output(tmp_path, hosts, value, source, field, output):
    """With --setable-fielding, Tester's outputFieldingTest sets the output fielding in getClipPreferences over the
    default, the Source's (0 leaves it): the report's outputFielding and the Output clip's field order that the
    render sees are the plug-in's, the same in both hosts."""
    s, _, sd, _ = compare(tmp_path, hosts, [*Q, "--setable-fielding", "-p", TESTER, "--frames", "0", "--report",
                                            "r.json", "-o", "out", "-s", "fieldTest=1", "-s",
                                            f"outputFieldingTest={value}", "--field-order", f"Source={source}",
                                            "--field-to-render", field])
    assert s.returncode == 0, s.stderr
    assert read_json(sd / "r.json")["clipPreferences"]["outputFielding"] == OFX_FIELD[output]
    assert any(f"Output {output};" in m for m in _messages(s.stdout) if m.startswith("render field")), s.stdout


SETABLE_WARNING = (f'OFX: warning: {TESTER} 1.0: kOfxImageEffectActionGetClipPreferences: the host\'s '
                   'kOfxImageEffectPropSetableFielding is 0, "the plugin may not change the fielding of the output '
                   'clip" (ofxImageEffect.h), ignored: kOfxImageClipPropFieldOrder OfxFieldUpper')


@pytest.mark.parametrize("setable, orders, output", [
    (False, [], "none"),
    (False, ["Source=lower"], "lower"),
    (True, ["Source=lower"], "upper"),
], ids=["ignored", "ignored-fielded", "setable"])
def test_output_fielding_needs_setable_fielding(tmp_path, hosts, setable, orders, output):
    """A plug-in that sets the output fielding in a host whose kOfxImageEffectPropSetableFielding is 0 ("the plugin
    may not change the fielding of the output clip", ofxImageEffect.h; Tester's forceOutputFieldingTest): HostSupport
    keeps the default fielding (the Source's) and prints one warning, the same in both hosts; with --setable-fielding,
    the plug-in's fielding, without a warning."""
    args = [*Q, "-p", TESTER, "--frames", "0", "--report", "r.json", "-o", "out", "-s", "fieldTest=1", "-s",
            "forceOutputFieldingTest=2", "--field-to-render", "lower" if orders else "none"]
    args += ["--setable-fielding"] if setable else []
    for o in orders:
        args += ["--field-order", o]
    s, i, sd, _ = compare(tmp_path, hosts, args)
    assert s.returncode == 0, s.stderr
    assert read_json(sd / "r.json")["clipPreferences"]["outputFielding"] == OFX_FIELD[output]
    assert any(f"Output {output};" in m for m in _messages(s.stdout) if m.startswith("render field")), s.stdout
    warnings = [[x for x in p.stderr.splitlines() if "kOfxImageEffectPropSetableFielding" in x] for p in (s, i)]
    assert warnings[0] == warnings[1] == ([] if setable else [SETABLE_WARNING]), (s.stderr, i.stderr)


def test_output_fielding_must_be_a_field_order(tmp_path, hosts):
    """With --setable-fielding, an output fielding that isn't a field order (Tester's forceOutputFieldingTest=3 sets
    both; kOfxImageClipPropFieldOrder "must be one of kOfxImageFieldNone, kOfxImageFieldLower, kOfxImageFieldUpper",
    ofxImageEffect.h): HostSupport keeps the default, the Source's, and prints one warning, the same in both hosts."""
    s, i, sd, _ = compare(tmp_path, hosts, [*Q, "--setable-fielding", "-p", TESTER, "--frames", "0", "--report",
                                            "r.json", "-o", "out", "-s", "fieldTest=1", "-s",
                                            "forceOutputFieldingTest=3", "--field-order", "Source=lower",
                                            "--field-to-render", "lower"])
    assert s.returncode == 0, s.stderr
    assert read_json(sd / "r.json")["clipPreferences"]["outputFielding"] == "OfxFieldLower"
    warning = (f"OFX: warning: {TESTER} 1.0: kOfxImageEffectActionGetClipPreferences: kOfxImageClipPropFieldOrder "
               '"must be one of kOfxImageFieldNone, kOfxImageFieldLower, kOfxImageFieldUpper" (ofxImageEffect.h), '
               "ignored: kOfxImageClipPropFieldOrder OfxFieldBoth")
    warnings = [[x for x in p.stderr.splitlines() if "kOfxImageClipPropFieldOrder" in x] for p in (s, i)]
    assert warnings[0] == warnings[1] == [warning], (s.stderr, i.stderr)


def test_unfielded_run_unchanged(tmp_path, hosts):
    """--field-order Source=none and --field-to-render none are the defaults: the same files and report (but the
    render times) as without them (Invert), in both hosts."""
    base = [*Q, "-p", INVERT, "--frames", "0", "--report", "r.json", "-o", "out"]
    s, _, sd, _ = compare(tmp_path / "default", hosts, base)
    t, _, td, _ = compare(tmp_path / "given", hosts, [*base, "--field-order", "Source=none", "--field-to-render",
                                                      "none"])
    assert s.returncode == t.returncode == 0, (s.stderr, t.stderr)
    assert output_files(sd) and output_files(sd) == output_files(td)
    assert normalized(read_json(sd / "r.json")) == normalized(read_json(td / "r.json"))  # (but the render times)
    assert read_json(sd / "r.json")["inputs"]["Source"]["fieldOrder"] == "OfxFieldNone"


@pytest.mark.parametrize("args, message", [
    (["--field-order", "Source=both"], 'Error: invalid field order "Source=both", expected Clip=none|lower|upper'),
    (["--field-order", "Source"], 'Error: invalid field order "Source", expected Clip=none|lower|upper'),
    (["--field-order", "=lower"], 'Error: invalid field order "=lower", expected Clip=none|lower|upper'),
    (["--field-order", "Source=OfxFieldLower"],
     'Error: invalid field order "Source=OfxFieldLower", expected Clip=none|lower|upper'),
    (["--field-order", "Source=lower", "--field-order", "Source=upper"],
     'Error: input clip "Source" given twice (--field-order)'),
    (["--field-to-render", "single"], 'Error: invalid field to render "single", expected none, both, lower or upper'),
    (["--field-to-render"], "Error: option --field-to-render requires an argument"),
    (["--field-order", "Nope=lower"],
     'Error: the plug-in has no input clip named "Nope" (--field-order). Its clips are: Output Source'),
    (["--field-order", "Output=upper"],
     'Error: the plug-in has no input clip named "Output" (--field-order). Its clips are: Output Source'),
], ids=["both", "no-value", "no-clip", "ofx-name", "twice", "bad-field", "no-argument", "unknown-clip", "output"])
def test_usage_errors(tmp_path, hosts, args, message):
    """An invalid value, a clip given twice, or a clip that isn't one of the plug-in's inputs: the same error and exit
    status 1 in both hosts."""
    (s, _), (i, _) = both(tmp_path, hosts, [*Q, "-p", INVERT, "--frames", "0", "--query", *args])
    assert s.returncode == i.returncode == 1, (s.stderr, i.stderr)
    assert errors(s)[:1] == errors(i)[:1] == [message], (s.stderr, i.stderr)
