"""HostSupport's own multi-thread suite in ofxh (#451): ofxh.set_num_threads(n) gives the plug-ins n threads
(OfxMultiThreadSuiteV1, ofxMultiThread.h). Support/Plugins/MultiThread (MultiThreadTest) checks the suite's contract
from the plug-in (multiThread()'s calls, indices and threadMax, multiThreadIndex(), multiThreadIsSpawnedThread(), the
recursion rule, a mutex's lockCount: see its source); its render fails if one doesn't hold, and logs "MultiThreadTest:
<n> threads". Its thread functions call back into Python: a Python parameter's get(), and with fetchInThreads the clips'
get_image(). The actions run without the GIL and each callback takes it, so the plug-in's threads take turns and don't
deadlock. The output doesn't depend on the thread count."""

import threading

import numpy as np
import pytest

ofxh = pytest.importorskip("ofxh")

MULTITHREAD = "net.sf.openfx.MultiThreadTestPlugin"
INVERT = "net.sf.openfx.invertPlugin"
OK = (ofxh.Stat.OK, ofxh.Stat.ReplyDefault)
GAIN = 0.5


@pytest.fixture(autouse=True)
def _one_thread():
    """Each test starts and ends with the default thread count (it is process-wide)."""
    ofxh.set_num_threads(1)
    yield
    ofxh.set_num_threads(1)


class Gain(ofxh.Param):
    """A Python parameter: the plug-in's thread functions read it (paramGetValue), with the GIL."""

    def __init__(self, threads):
        super().__init__()
        self.threads = threads

    def get(self, time):
        self.threads.add(threading.get_ident())
        return GAIN

    def set(self, value, time=None):
        pass


class Clip(ofxh.ClipInstance):
    """A clip: the input gives the image, the output the default; get_image() records its threads, and calls
    on_fetch() first if given."""

    connected = True
    unmapped_bit_depth = "float"
    unmapped_components = "rgba"

    def __init__(self, image=None, threads=None, on_fetch=None):
        super().__init__()
        self.image = image
        self.threads = threads
        self.on_fetch = on_fetch

    def get_image(self, time, view, bounds, plane="Colour"):
        self.threads.add(threading.get_ident())
        if self.on_fetch is not None:
            self.on_fetch()
        if self.is_output:
            return super().get_image(time, view, bounds, plane)
        h, w = self.image.shape[:2]
        return ofxh.ImageData(self.image, (0, 0, w, h))


class Instance(ofxh.ImageEffectInstance):
    """An instance on one image (the project): its clips, its "gain" parameter in Python if python_gain, and the
    plug-in's messages; the threads of the callbacks are in gain_threads and fetch_threads."""

    def __init__(self, image, python_gain=False, on_fetch=None):
        super().__init__()
        self.image = image
        self.python_gain = python_gain
        self.on_fetch = on_fetch
        self.gain_threads, self.fetch_threads = set(), set()
        h, w = image.shape[:2]
        self.project_size = self.project_extent = (w, h)
        self.project_pixel_aspect_ratio = 1.
        self.messages = []

    def new_clip_instance(self, desc, index):
        if desc.is_output:
            return Clip(threads=self.fetch_threads, on_fetch=self.on_fetch)
        return Clip(self.image, self.fetch_threads, self.on_fetch)

    def new_param(self, desc):
        return Gain(self.gain_threads) if self.python_gain and desc.name == "gain" else None

    def message(self, message_type, message_id, text):
        self.messages.append((message_type, text))


def _render(inst):
    assert inst.create_instance_action() == ofxh.Stat.OK
    assert inst.get_clip_preferences_action() in OK
    h, w = inst.image.shape[:2]
    assert inst.begin_sequence_render_action(0., 0.) in OK
    stat, outputs = inst.render_action(0., (0, 0, w, h))
    assert inst.end_sequence_render_action(0., 0.) in OK
    return stat, outputs


def _image(seed=0):
    return np.random.default_rng(seed).random((37, 53, 4), dtype=np.float32)


def test_num_threads():
    """set_num_threads(n) gives min(n, 1024), what multiThreadNumCPUs() reports, 1 by default; n is any integer (a
    NumPy one too), n < 1 or above UINT_MAX is a ValueError, and a non-integer a TypeError. (From 2**63 on:
    regression/test_num_threads_range.py.)"""
    assert ofxh.num_threads() == 1
    ofxh.set_num_threads(4)
    assert ofxh.num_threads() == 4
    for bad in (0, -1, 2**32):
        with pytest.raises(ValueError, match="between 1 and 4294967295"):
            ofxh.set_num_threads(bad)
    with pytest.raises(TypeError):
        ofxh.set_num_threads(2.5)
    ofxh.set_num_threads(np.int64(3))  # (a NumPy integer)
    assert ofxh.num_threads() == 3
    ofxh.set_num_threads(4)
    assert ofxh.num_threads() == 4


def test_num_threads_clamped():
    """A count above 1024 (HostSupport's kMaxNumThreads) gives 1024: multiThread() allocates per thread before it
    starts any, and with 4294967295 it allocated until the machine swapped."""
    for n, expected in ((1024, 1024), (1025, 1024), (2**32 - 1, 1024)):
        ofxh.set_num_threads(n)
        assert ofxh.num_threads() == expected


@pytest.mark.parametrize("threads", [1, 4])
@pytest.mark.parametrize("fetch_in_threads", [False, True], ids=["fetch-in-render", "fetch-in-threads"])
@pytest.mark.parametrize("python_gain", [False, True], ids=["cpp-param", "python-param"])
def test_multithread_plugin(plugin_dir, threads, fetch_in_threads, python_gain):
    """MultiThreadTest's checks of the suite pass with 1 and 4 threads, its output is gain * source whatever the
    count, and the Python callbacks of its thread functions run (on the plug-in's threads: more than one with 4)."""
    ofxh.set_num_threads(threads)
    image = _image()
    ofxh.init(ofxh.Host(), [plugin_dir], use_env_path=False)
    with ofxh.create_instance(ofxh.get_plugin(MULTITHREAD), "filter", Instance(image, python_gain)) as inst:
        assert inst.set_param("fetchInThreads", fetch_in_threads) in OK
        stat, outputs = _render(inst)
        assert stat == ofxh.Stat.OK, inst.messages
        assert ("log", f"MultiThreadTest: {threads} threads") in inst.messages
        out = outputs["Colour"].pixels
        np.testing.assert_array_equal(out[..., :3], (GAIN * image[..., :3].astype(np.float64)).astype(np.float32))
        np.testing.assert_array_equal(out[..., 3], image[..., 3])
        callbacks = inst.gain_threads if python_gain else set()
        if fetch_in_threads:
            callbacks |= inst.fetch_threads
        if python_gain or fetch_in_threads:
            assert len(callbacks) == threads


def test_support_processor(plugin_dir):
    """Through the Support library's OFX::MultiThread::Processor (what most plug-ins use), MultiThreadTest runs on 4
    threads (its log says how many launched, on distinct threads), and a Processor nested in a thread function runs
    once, as (0, 1), on that thread: multiThreadIsSpawnedThread() is 1 there, on the render's thread too (else its
    multiThread() would be kOfxStatErrExists). The output, and the Support Invert's, are the same with 1 and 4
    threads."""
    image = _image(1)
    for plugin, params in ((MULTITHREAD, {"supportProcessor": True}), (INVERT, {})):
        results = []
        for threads in (1, 4):
            ofxh.set_num_threads(threads)
            ofxh.init(ofxh.Host(), [plugin_dir], use_env_path=False)
            with ofxh.create_instance(ofxh.get_plugin(plugin), "filter", Instance(image)) as inst:
                for name, value in params.items():
                    assert inst.set_param(name, value) in OK
                stat, outputs = _render(inst)
                assert stat == ofxh.Stat.OK, inst.messages
                if plugin == MULTITHREAD:
                    assert ("log", f"MultiThreadTest: {threads} threads") in inst.messages
                results.append(outputs["Colour"].pixels.copy())
            ofxh.shutdown()
        np.testing.assert_array_equal(results[0], results[1])
        if plugin == INVERT:
            np.testing.assert_array_equal(results[0][..., :3], 1. - image[..., :3])


def test_set_num_threads_not_in_a_callback(plugin_dir):
    """set_num_threads() is refused (RuntimeError) in an action's callback, on the action's thread or a plug-in's."""
    errors = []

    def fetched():
        try:
            ofxh.set_num_threads(2)
        except RuntimeError as e:
            errors.append(str(e))

    ofxh.set_num_threads(4)
    ofxh.init(ofxh.Host(), [plugin_dir], use_env_path=False)
    with ofxh.create_instance(ofxh.get_plugin(MULTITHREAD), "filter", Instance(_image(), on_fetch=fetched)) as inst:
        assert inst.set_param("fetchInThreads", True) in OK
        stat, _ = _render(inst)
        assert stat == ofxh.Stat.OK, inst.messages
    assert errors and all("can't be called in an action" in e for e in errors)
    assert ofxh.num_threads() == 4
