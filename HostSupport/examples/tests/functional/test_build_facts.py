"""The two hosts were built with the same options, as they say themselves: the other tests learn them from hostDemo
only (the facts fixture), so a hostDemo and an ofxh module built differently must fail here, not make those tests
take the wrong branch (#449)."""

from hostdemo_helpers import learn_facts


def test_same_build_facts(hosts, facts, tmp_path):
    """hostDemo and python -m ofxhost.hostdemo render the same number of views, have the same GPU APIs and the same
    Nuke (--multiplane) and Natron (--strchoice) extensions, from their own output (hostdemo_helpers.learn_facts(),
    #449). A failure is a setup error: rebuild hostDemo and the ofxh module with the same options."""
    python = learn_facts(hosts.commands()[1][1], hosts.env(), tmp_path)
    assert python == facts, f"hostDemo: {facts}, python -m ofxhost.hostdemo: {python}"
