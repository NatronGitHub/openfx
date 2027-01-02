.. SPDX-License-Identifier: CC-BY-4.0
.. _hostSupportGuide:

===========================================
Writing a Host with the HostSupport Library
===========================================

A host can implement OFX directly on the C API, but most of the work is
the same in every host: finding and describing plug-ins, keeping the
property sets of descriptors and instances, answering the suite calls,
and running the actions in the right order with the right arguments.
The C++ HostSupport library (``HostSupport/``, the ``ofxh*`` files,
namespace ``OFX::Host``) does that work. Natron is built on it.

A host using HostSupport:

-  derives a few classes and implements their pure virtual functions,
   which connect OFX to the host's own data (images, parameter values,
   the project, the user interface);
-  sets the host properties that describe what it supports;
-  calls the action methods of the effect instances, in the order the
   OFX specification gives.

This chapter describes these steps. The example host ``hostDemo``
(``HostSupport/examples/hostDemo*.cpp``) is a complete, small
implementation, and the excerpts below come from it (see
:ref:`demoHostsGuide`). The headers in ``HostSupport/include`` document
each class and function.

You still need to know what the API does: HostSupport implements its
mechanics, not the host's policy. The :ref:`reference guide<ImageEffectActions>`
describes each action.

Discovering and Loading Plug-ins
================================

Plug-ins are found and described by two caches:

-  ``OFX::Host::PluginCache`` (``ofxhPluginCache.h``), a singleton
   returned by ``PluginCache::getPluginCache()``, knows the plug-in
   binaries. It scans the plug-in path for bundles
   (``NAME.ofx.bundle/Contents/ARCHITECTURE/NAME.ofx``; the architecture
   directories are in ``ofxhArchDirs.h``), and keeps one
   ``OFX::Host::PluginBinary`` per binary file and one
   ``OFX::Host::Plugin`` per plug-in in it.
-  ``OFX::Host::ImageEffect::PluginCache`` (``ofxhImageEffectAPI.h``)
   handles the plug-ins of the image effect API. It makes an
   ``ImageEffect::ImageEffectPlugin`` for each one, which holds its
   descriptor and its contexts. Its constructor takes the host object
   (see below), which becomes the host of all image effects.

The Plug-in Path
----------------

The ``PluginCache`` constructor reads the ``OFX_PLUGIN_PATH``
environment variable (a list of directories, separated by ``;`` on
Windows, and by ``:`` or ``;`` on Linux, FreeBSD and macOS) and then
appends the standard location of the system, as given in
:ref:`ArchitectureInstallingLocation`:
``/usr/OFX/Plugins`` on Linux and FreeBSD, ``/Library/OFX/Plugins`` on
macOS, and ``Common Files\OFX\Plugins`` on Windows.

The host can change the path:

-  ``PluginCache::useStdOFXPluginsLocation(false)``, before the first
   call to ``getPluginCache()``, leaves out the standard location;
-  ``addFileToPath()`` and ``prependFileToPath()`` add a directory
   (``recurse=false`` to scan it without its sub-directories);
-  ``setPluginHostPath(hostId)`` adds the host's own directory, for
   example ``/usr/OFX/MyHost`` (also after
   ``useStdOFXPluginsLocation(false)``).

The XML Plug-in Cache
---------------------

Describing a plug-in means loading its binary and running its load and
describe actions, which is slow for a large plug-in set. The
``PluginCache`` can save what it learnt in an XML file, and read it back
at the next launch. It then loads a binary only when it is new or has
changed (it compares the file's modification time and size), and the
other plug-ins only when they are used. The XML is parsed with the
expat library.

The usual sequence is: set the cache version, register the image
effect cache, read the old cache, scan, and write the cache back. In
``hostDemo.cpp``:

.. literalinclude:: ../../../HostSupport/examples/hostDemo.cpp
   :language: c++
   :start-at: OFX::Host::PluginCache::useStdOFXPluginsLocation(useStdPaths);
   :end-before: // get the plugin (by default

-  ``setCacheVersion()`` labels the cache. A cache with another label is
   ignored, so change it when what the plug-ins see changes (hostDemo
   uses another version when it presents itself as an OFX 1.4 host,
   because plug-ins may describe themselves differently).
-  ``registerInCache()`` tells the ``PluginCache`` which API cache
   handles plug-ins of the ``OfxImageEffectPluginAPI`` API.
-  ``scanPluginFiles()`` walks the plug-in path. ``dirty()`` says
   whether the cache changed and should be written. A binary reached
   through two paths (the same directory under two spellings, or a
   symbolic link) is the same file, so it is scanned once, under the
   first path that reaches it, and a later scan keeps that path.
-  ``PluginCache::clearPluginCache()``, before the host exits, unloads
   the plug-ins and deletes the cache. Call it after every instance is
   deleted, while the ``Host`` object and the image effect cache still
   exist.

The plug-in descriptions are cached, so the host properties they depend
on must be set before the scan, and must not change between launches
without a new cache version.

The plug-ins are then available from the image effect cache, by
identifier (``getPluginById()``, which by default picks the highest
version) or as a list (``getPlugins()``).

``OFX::Host::Host::supportsOfxSetHost()`` and
``keepPluginsLoadedAfterScan()`` change two details of the scan: whether
the optional ``OfxSetHost`` entry point of OFX 1.5 is called, and whether
the scanned plug-ins stay loaded. Their documentation in ``ofxhHost.h``
explains the effects on the cache.

HostSupport's own messages (scan and cache problems, Load and Describe
failures, plug-in mistakes such as a write to a read-only property) go to
``std::cerr``, unless the host installs a process-wide hook with
``OFX::Host::setLogHook()`` (``ofxhUtilities.h``), for example to show them
in its log window. Install it before the scan (earlier messages go to
``std::cerr``); ``setLogHook(nullptr, nullptr)`` may be called at any
time, and once it returns the old hook is never called again. The hook may
be called from render threads: it must be thread-safe, and must not wait for
another thread or take a host lock that a thread calling HostSupport may
hold. The GPU components have their own ``Hooks::log``. The Python
bindings give the messages to a Python function: ``ofxh.set_log_hook()``.

The Classes a Host Derives From
===============================

HostSupport implements the OFX objects as C++ classes whose pure
virtual functions the host fills in. Some functions are pure virtual
only when a configuration macro is set (for example the multi-thread
functions with ``OFX_SUPPORTS_MULTITHREAD``, the view functions with
``OFX_EXTENSIONS_NUKE``); the headers mark them with ``#ifdef``.
The sections below give the purpose of each class. The headers list
the functions to implement, and hostDemo implements those of the
default configuration (except the overlay classes: it draws no
overlays).

The Host: ``ImageEffect::Host``
-------------------------------

``OFX::Host::ImageEffect::Host`` (``ofxhImageEffect.h``, derived from
``OFX::Host::Host`` in ``ofxhHost.h``) describes the host application to
the plug-ins and is the factory of the objects HostSupport creates. One
object of it exists in the host. Its pure virtual functions make the
host's own objects (the effect instance, the descriptors) and answer the
message suite calls made with the host as handle. The multi-thread and
dialog suite functions are added with their configuration macros, and so
is ``flushOpenGLResources()``, with ``OFX_SUPPORTS_OPENGLRENDER`` (on by
default with CMake).

Its constructor sets the host properties: name, version, supported
contexts, pixel depths and components, and the capabilities of the
host (tiles, multi-resolution, overlays, parameter features). The
HostSupport base class gives them default values; set each one to what
the host really does, since plug-ins read them to decide what they
describe. ``hostDemoHostDescriptor.cpp`` shows a complete list.
HostSupport's defaults claim support for tiles
(:c:macro:`kOfxImageEffectPropSupportsTiles`), multi-resolution
(:c:macro:`kOfxImageEffectPropSupportsMultiResolution`), temporal clip
access (:c:macro:`kOfxImageEffectPropTemporalClipAccess`) and overlays
(:c:macro:`kOfxImageEffectPropSupportsOverlays`): set them to 0 if the
host doesn't do them. The factory functions are as short as they can
be:

.. literalinclude:: ../../../HostSupport/examples/hostDemoHostDescriptor.cpp
   :language: c++
   :start-at: OFX::Host::ImageEffect::Instance* Host::newInstance
   :end-before: /// message

Other virtual functions have defaults the host may override, for
example ``pluginSupported()`` to reject plug-ins, ``loadingStatus()`` to
show progress during the scan, and ``fetchSuite()`` to add suites (call
the base class for the others).

The Effect Instance: ``ImageEffect::Instance``
----------------------------------------------

``OFX::Host::ImageEffect::Instance`` (``ofxhImageEffect.h``) is one
instance of a plug-in in a context. It owns the instance's clips and
parameters and implements the action methods (``createInstanceAction()``,
``renderAction()``, ...). Its pure virtual functions make the host's
clip and parameter objects (``newClipInstance()``, ``newParam()``), give
the project and time information plug-ins read from the instance (project
size, frame rate, effect duration, ...), and implement the message,
progress and time line suites for the instance, and the parameter edit
calls (``editBegin()`` and ``editEnd()``, which group the plug-in's
changes, for example for undo).

Two virtual functions have defaults that a real host usually overrides:

-  ``paramChangedByPlugin()``, called when the plug-in sets a parameter,
   sends the begin, instance changed and end actions at once, on the
   calling thread, which may be a render thread;
-  ``abort()`` never aborts: override it so that a cancelled render
   stops.

The lifetime of an instance is: ``ImageEffectPlugin::createInstance()``
(which calls the host's ``newInstance()`` and makes the clips and
parameters), ``createInstanceAction()``, the other actions, then
``destroyInstanceAction()``, and only then delete the instance. Call
``destroyInstanceAction()`` yourself: a plug-in may call the host during
that action, and when the destructor of ``Instance`` sends it as a
fallback the host's derived classes are already destroyed.

Before the create instance action, ``createInstanceAction()`` sets
default clip preferences from the connected inputs
(``setDefaultClipPreferences()``), since many plug-ins read the clip
depth and components there. A host that overrides
``createInstanceAction()`` must do the same.

The default output components of ``setDefaultClipPreferences()`` are
the most chromatic components of the connected inputs (RGBA if they mix
Alpha and colour, RGBA without a connected input), as the output clip
supports them. This differs from the list in ``ofxClipPreferences.rst``
("RGBA if any of the inputs is RGBA, otherwise A if the effect has any
inputs"): disconnected inputs don't count, and RGB inputs can give an RGB
output. The other contexts have their own rules
(``ofxImageEffectContexts.rst``), whatever their optional inputs; each
clip gets these components as it supports them:

- filter: the output has the *Source*'s components ("a plugin cannot
  change the component type of the *Output* clip, it will always be the
  same as the *Source* clip");
- paint and retimer: the same ("the component type of *Source* and
  *Output* will always be the same"); the paint context's *Brush* stays
  Alpha;
- transition: *SourceFrom*, *SourceTo* and the output get the union of
  the two sources' components ("the component types of the "SourceFrom",
  "SourceTo" and *Output* clips will always be the same").

In all these contexts, the clips get the same default pixel depth.

``getClipPreferences()`` applies the components that the plug-in
requests, and its depths when the host and the plug-in both support
multiple clip depths, with these exceptions, which follow the contexts'
rules (``ofxImageEffectContexts.rst``, ``ofxClipPreferences.rst``):

- in the paint, retimer and transition contexts, it ignores the
  components and the depth that the plug-in requests on the output and
  on the mandated inputs, and the output pixel aspect ratio: there, "a
  plugin cannot change any of the pixel preferences of any of the
  clips", and "the pixel depths of" these clips "will always be the
  same". ``ofxClipPreferences.rst`` lists these per-clip preferences:
  "the depth of a clip's pixels, input or output clip", "the components
  of a clip's pixels, input or output clip", "the pixel aspect ratio of
  a clip, input or output clip" (HostSupport applies only the output's
  pixel aspect ratio, in any context). The depth properties of these
  clips are read-only for the plug-in;
- in the filter and generator contexts, it ignores the components that
  the plug-in requests on the output and, in the filter context, on the
  *Source*: "a plugin cannot change the component type of the *Output*
  clip" (``ofxImageEffectContexts.rst``), and "In all contexts, except
  for the general context, mandated input clips cannot have their
  component types remapped, nor can the output"
  (``ofxClipPreferences.rst``). The depths and the output pixel aspect
  ratio stay the plug-in's to set, as in the general context.

Each time, it logs a warning that quotes the rule and names each ignored
property, once per plug-in (identifier and version), context and set of
ignored requests. The optional inputs keep the plug-in's requests
("optional input clips do not have any context specific restrictions on
plugin set preferences", ``ofxClipPreferences.rst``), and the other clip
preferences (frame rate, fielding, premultiplication, frame varying,
continuous samples) are unchanged. A plug-in that must choose the
components of its output declares the general context, which has "no
constraints".

Natron has its own clip preferences code, which follows the same rules.
A host that must ignore more requests, such as a test host, overrides
``Host::keepClipComponents()`` (hostDemo's ``--keep-components``).

Clips and Images: ``ClipInstance`` and ``Image``
------------------------------------------------

``OFX::Host::ImageEffect::ClipInstance`` (``ofxhClip.h``) connects a
clip of the effect to the host's image source. Its pure virtual
functions report the unmapped clip's properties (depth, components,
premultiplication, frame rate and range, ...), its region of definition,
and return images (``getImage()``). HostSupport answers the plug-in's
property reads on a clip by calling these functions, so the values are
always current.

The plug-in's ``clipGetRegionOfDefinition`` gets the region from
``getRegionOfDefinitionStatus()``, which also returns a status. The
spec gives that function "kOfxStatFailed - the region could not be
determined" (``ofxImageEffect.h``). The default calls
``getRegionOfDefinition()`` and fails only for a rectangle that isn't
valid (x2 < x1, y2 < y1 or a NaN coordinate): the empty rectangle is
the valid RoD of a disconnected clip, so ``getRegionOfDefinition()``
alone can't report a failure. A host that knows when the region can't
be determined, for example because the RoD action of the effect
upstream failed, overrides ``getRegionOfDefinitionStatus()`` and
returns ``kOfxStatFailed``. The plug-in then gets that status and the
empty rectangle. With the Nuke extensions there are two overloads, with
and without a view. Override both, as for ``getRegionOfDefinition()``:
overriding only one hides the other (clang's ``-Woverloaded-virtual``).

``getImage()`` returns an ``OFX::Host::ImageEffect::Image``, usually of
a derived class that owns the pixels. Its constructor from the clip
instance takes the render scale, the pixel data pointer, the bounds,
the region of definition, the row bytes, the field and a unique
identifier, and sets the image properties from them. ``getImage()``
returns a new heap object with one reference; the plug-in releases it
with ``clipReleaseImage``, which calls ``releaseReference()``, and the
image deletes itself when no reference is left. The derived image must
keep its pixels alive until it is destroyed.

When the host renders, each input image must cover the region of
interest the plug-in asked for (see below), clipped to the region of
definition of the input. ``clipGetImage`` in ``ofxImageEffect.h`` says:

    If the region parameter is not set, then the region fetched will be
    at least the Region of Interest the effect has previously
    specified, clipped the clip's Region of Definition.

HostSupport converts no pixels: an image must already have the pixel
depth and components that the clip preferences set on its clip.

Parameters: the ``Param::*Instance`` Classes
--------------------------------------------

``ofxhParam.h`` has one class per parameter type
(``Param::DoubleInstance``, ``ChoiceInstance``, ``StringInstance``,
...). The host derives the ones it supports and makes them in
``newParam()``, from the descriptor's type:

.. literalinclude:: ../../../HostSupport/examples/hostDemoEffectInstance.cpp
   :language: c++
   :start-at: OFX::Host::Param::Instance* MyEffectInstance::newParam
   :end-before: // undo/redo blocks

The valued classes read and write the host's value, and its animation
curve if any, through pure virtual ``get()`` and ``set()`` functions.
The key frame functions (``getNumKeys()``, ``getKeyTime()``, ...) have
defaults that report no keys; override them if the host animates the
parameter. A host that supports the string
choice or the bytes parameters says so with
``kOfxParamHostPropSupportsStrChoice`` and
``kOfxHostSupportHostPropSupportsBytes``.

Overlays
--------

A host that draws plug-in overlays derives
``OFX::Host::ImageEffect::OverlayInteract`` (``ofxhImageEffect.h``) and
implements the viewport functions of ``Interact::Instance``
(``ofxhInteract.h``): ``getViewportSize()``, ``getPixelScale()``,
``getScreenPixelRatio()``, ``getBackgroundColour()``,
``getSuggestedColour()``, ``swapBuffers()`` and ``redraw()``. It then
sends the interact actions (draw, pen and key events) through the
methods of that class.

The Property Suite and the Other Suites
=======================================

HostSupport implements the property suite on its ``Property::Set``
class (``ofxhPropertySuite.h``). Every descriptor, instance, clip,
image and parameter is a property set, and the host reads and writes
its properties with ``getIntProperty()``, ``setStringProperty()`` and
the like. A property can also be computed on demand by a
``Property::GetHook``, or report its changes to a
``Property::NotifyHook``: that is how clip and parameter properties
reach the host's functions above.

The suites are returned by ``fetchSuite()``. HostSupport supplies:

-  in ``OFX::Host::Host``: the property suite and the memory suite;
-  in ``ImageEffect::Host``: the image effect suite, the parameter
   suite, the message suite (versions 1 and 2), the interact suite, the
   progress suite (versions 1 and 2), the time line suite, the
   multi-thread suite, and, depending on the configuration and on the
   host, the dialog suite, the OpenGL render suite, the OpenCL program
   suite, the draw suite, and the extension suites (Nuke image planes,
   Vegas stereoscopic images).

The parametric parameter suite is the exception: with
``OFX_SUPPORTS_PARAMETRIC``, ``fetchSuite()`` returns the host's own
implementation, from ``ofxhParametricParam.h`` and its source file, which
the host provides (Natron has them in ``libs/OpenFX_extensions``).

HostSupport has an example of it, for hosts that have no curves of
their own: ``HostSupport/src/curves`` (``ofxhParametricParamExample.h``),
with the CMake option ``OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE``, which adds it
to the library and turns ``OFX_SUPPORTS_PARAMETRIC`` on. The option exists
when the example hosts or the Python bindings are built, and is then on by
default, unless the host sets ``OFX_SUPPORTS_PARAMETRIC`` or
``OFX_SUPPORTS_PARAMETRIC_V2`` itself. hostDemo (its CMake build, with
``--parametric``; the Makefile build has no suite) and the Python host use
it. It implements version 1 of the suite on descriptors and instances:
each curve is a list of control points, smooth between them (Natron's
smooth curves: Catmull-Rom slopes, horizontal at a local extremum as
``kOfxHostParametricInterpolationSmooth`` of this fork's version 2
extension says, and shortened so that the curve never overshoots the
control points; the line between two control points when there are only
two), constant
outside them, and the identity without any (the default the specification
gives); an instance starts with its descriptor's curves.
It leaves out animation (``kOfxParamHostPropSupportsParametricAnimation``
stays 0), version 2 of the suite (interpolation modes), undo and change
notifications. A host that uses it calls
``ParametricParamExample::enableSuite()`` before loading plug-ins (until
then, the host offers no suite, and defining a parametric parameter fails
with ``kOfxStatErrUnsupported``, or ``kOfxStatErrUnknown`` on a host from
before the type, without ``kOfxParamHostPropSupportsParametricAnimation``),
makes a
``Param::Instance`` for the parametric parameters in ``newParam()``, and
reads and sets the curves with ``getControlPoints()`` and
``setControlPoints()``.

The curve math of the example, in the header-only ``ofxhCurveExample.h``
of the same directory, is also the sample implementation of animated
parameters: hostDemo's and the Python host's parameters use it for their
keys (linear, rounded for integers, held for booleans and choices;
only the parametric curves are smooth),
derivatives and integrals, also when the option is off. A host with its
own implementation leaves the option off and the directory out: no other
file of the HostSupport library uses it.

Most suite functions are implemented in HostSupport; those that need the
host's data call the virtual functions of the previous section. Without
``OFX_SUPPORTS_MULTITHREAD``, the multi-thread suite is HostSupport's own:
``multiThread()`` runs the plug-in's function on as many threads as
``ImageEffect::setNumThreads()`` says (1 by default: the calling thread
only), and its mutexes are recursive and counted. The
suites that need host features are only returned when the host says it
has them (for example ``supportsDrawSuite()`` and
``supportsOpenCLProgramSuite()``).

What HostSupport does not supply is the host itself: the pixels and
their conversions, the parameter values and their animation, the
project and time line, the user interface, threads, and the order in
which actions are called.

The Render Action Sequence
==========================

The specification describes the order of the actions for each frame
rendered in :doc:`../Reference/ofxRendering`, and when the clip
preferences are run in :ref:`ImageEffectClipPreferences`. In
particular:

    All calls to the :c:macro:`kOfxImageEffectActionRender` are
    bracketed by a pair of
    :c:macro:`kOfxImageEffectActionBeginSequenceRender` and
    :c:macro:`kOfxImageEffectActionEndSequenceRender` actions.

With HostSupport, a host that renders a sequence of frames calls:

#. ``ImageEffectPlugin::createInstance(context, clientData)``, then set
   the parameters from a saved project if there is one, then
   ``createInstanceAction()``;
#. ``getClipPreferences()`` once the clips are connected. HostSupport
   doesn't run it again by itself: ``clipInstanceChangedAction()``, and
   ``paramInstanceChangedAction()`` for a parameter listed in
   ``kOfxImageEffectPropClipPreferencesSlaveParam``, only mark the clip
   preferences out of date. Before the next render, call
   ``runGetClipPrefsConditionally()``, which runs the action if they are
   (hostDemo tests ``areClipPrefsDirty()`` and calls
   ``getClipPreferences()``);
#. optionally ``getTimeDomainAction()``, to know the frame range of the
   effect;
#. ``beginRenderAction()`` with the frame range;
#. for each frame:

   #. ``getRegionOfDefinitionAction()``, and clip the render window to
      the result;
   #. optionally ``isIdentityAction()``: if the effect is an identity,
      use the named input at the returned time instead of rendering;
   #. ``getFrameNeededAction()`` for effects that read other frames;
   #. ``getRegionOfInterestAction()`` for the clipped window, which
      gives a region per input clip (HostSupport fills in the default
      when the plug-in doesn't trap the action, or doesn't support
      tiles);
   #. produce the input images for those regions (rendering the
      upstream effects), so that ``ClipInstance::getImage()`` can return
      them;
   #. ``renderAction()`` with the render window;

#. ``endRenderAction()`` with the same arguments as
   ``beginRenderAction()``;
#. finally ``destroyInstanceAction()`` and delete the instance.

The host's duties during a render:

-  without tiles (:c:macro:`kOfxImageEffectPropSupportsTiles` 0), render
   the whole region of definition if the effect or its output clip lacks
   them, and give full-RoD images from any input clip that lacks them:
   "the host should supply full RoD images to the effect whenever it
   fetches one";
-  an effect that needs its frames in order
   (:c:macro:`kOfxImageEffectInstancePropSequentialRender`, read with
   ``requiresSequentialRender()`` and ``prefersSequentialRender()``)
   gets them from first to last for a final render. The
   ``sequentialRender`` argument of ``beginRenderAction()`` and
   ``renderAction()`` says whether the render is sequential
   (:c:macro:`kOfxImageEffectPropSequentialRenderStatus`).

When the user changes a parameter, call ``beginInstanceChangedAction()``,
``paramInstanceChangedAction()`` and ``endInstanceChangedAction()``,
then check the clip preferences as above.

HostSupport doesn't know the host's node graph. When an effect's output
preferences change (its depth, components, premultiplication or frame
rate), run the clip preferences of the effects downstream too, in
order. Don't run an instance's clip preferences while another action of
that instance is running.

hostDemo follows this sequence: ``renderFrame()`` in ``hostDemo.cpp``
calls the region of definition, identity, frames needed, regions of
interest and render actions for each frame, between the begin and end
sequence render calls of ``run()``.

Threads
-------

hostDemo renders on one thread. HostSupport's own multi-thread suite
(without ``OFX_SUPPORTS_MULTITHREAD``) runs the plug-in's thread functions
on ``ImageEffect::setNumThreads(n)`` threads: the calling thread, as index 0,
and ``n - 1`` new threads, at most as many as the plug-in asks for;
``multiThreadNumCPUs()`` reports ``n``. During a GPU render on the calling
thread (a ``GPURenderScope`` other than CPU, or the render actions,
BeginSequenceRender, Render and EndSequenceRender, with OpenGL), it reports 1
and runs the function on that thread only, where the context is. The new
threads have the stack size of Natron's render threads: 8 MB, or the
platform's default for new threads if it is larger (on Linux, ``ulimit
-s``); plug-ins written for Natron may keep large buffers on the stack.
Thread 0, and every action, runs on the calling thread's stack. A host's
main thread needs as much: on Windows, link the host with an 8 MB stack
reserve, as Natron.exe is (``/STACK:8388608`` with MSVC,
``-Wl,--stack,8388608`` with MinGW); hostDemo and the check programs of
HostSupport and Support are. macOS gives the main thread 8 MB, and Linux
``ulimit -s``. A link flag can't change the stack of ``python.exe``: with
the ``ofxh`` Python module, the actions run on the stack of the Python
thread that calls it, about 2 MB on the main thread of the python.org
builds. The ``ofxhost`` command lines and worker processes run their work
on a thread with 8 MB (on macOS, where Python's threads have 16 MB, on the
caller's thread); a script that calls ``ofxh`` itself does the same by
calling it from one thread started after
``threading.stack_size(8 << 20)``
(``HostSupport/examples/python/README.md``).
The thread functions call the suites as the render's thread does: the host's
virtual functions they reach (``ClipInstance::getImage()``, the parameter
values, the messages) must then be thread-safe. A host with its own thread
pool builds HostSupport with ``OFX_SUPPORTS_MULTITHREAD`` and implements the
multi-thread suite functions it adds to ``ImageEffect::Host``.

A host that calls plug-ins from several threads must:

-  honour the effect's render thread safety
   (:c:macro:`kOfxImageEffectPluginRenderThreadSafety`, read with
   ``getRenderThreadSafety()``): an unsafe effect gets one render call at
   a time in all its instances, an instance-safe effect one render call
   at a time per instance;
-  render one frame as several render windows at once only if the effect
   allows it (:c:macro:`kOfxImageEffectPluginPropHostFrameThreading`,
   ``getHostFrameThreading()``, 1 by default); with 0, the plug-in
   threads each frame itself;
-  keep the render state of each thread apart: ``ClipInstance::getImage()``
   gets no render scale, and the view of ``getImage()`` and
   ``getRegionOfDefinition(time)`` is the one ``setView()`` stored on the
   clip, so they must use the scale and view of the render on the
   calling thread (Natron uses thread-local storage);
-  not call ``ImageEffectPlugin::getPluginHandle()`` or
   ``createInstance()`` from several threads at once: they aren't
   thread-safe.

OpenGL Rendering
----------------

HostSupport implements the OpenGL render suite
(``OfxImageEffectOpenGLRenderSuiteV1``) and sends
:c:macro:`kOfxActionOpenGLContextAttached` and
:c:macro:`kOfxActionOpenGLContextDetached`, but the contexts and the
textures are the host's: ``ClipInstance::loadTexture()`` is pure
virtual. The optional library ``openfx::HostSupportOpenGL`` (CMake option
``OFX_HOSTSUPPORT_OPENGL``, off by default) provides them for hosts that
don't have their own:

-  ``ofxhOpenGLContext.h``: offscreen contexts, with backends chosen at
   run time (EGL devices, EGL surfaceless, then GLX on Linux and BSD;
   CGL on macOS; WGL on Windows), the renderers they offer, each
   selectable by its id (EGL devices, CGL renderers, and GPUs through
   ``WGL_NV_gpu_affinity`` or ``WGL_AMD_gpu_association``; the default
   EGL device is the first that works, hardware ones first; a context
   on the default EGL device or CGL renderer reports the id of the one
   it is on), a context
   pool (one context per render tree) and ``CurrentContext``, which
   makes a context current on the calling thread. The contexts are offscreen and need no
   window system: under Wayland, without ``DISPLAY``, the context comes
   from an EGL device or from EGL surfaceless (GLX needs an X server).
   The host may give its own OpenGL loader, a logger, and a wrapper for
   driver calls (for example to mask floating-point exceptions), and may
   refuse the software renderers (``Hooks::acceptSoftware = false``,
   for example for a GUI's choice of GPU rendering; by default they are
   accepted, as headless hosts and CI use them; ``listRenderers()``
   lists them, flagged ``software``). Without a hardware renderer there
   is then no context, so the host doesn't set
   :c:macro:`kOfxImageEffectPropOpenGLRenderSupported` to ``"true"``: a
   plug-in with a CPU path renders on the CPU, and one that needs OpenGL
   fails :c:macro:`kOfxActionDescribe` with
   :c:macro:`kOfxStatErrMissingHostFeature` ("Effects that cannot run
   without OpenGL support should examine this in kOfxActionDescribe
   action and return a kOfxStatErrMissingHostFeature status flag if it
   is not set to "true""). Nothing is cached: each ``createContext()``
   (each pool ``acquire()`` that creates a context) makes and refuses
   the software contexts again, with a warning, so a host decides once,
   at startup, whether it has OpenGL. With GLX, a host that uses Xlib
   from several threads with libX11 older than 1.8 (for example EL9's
   1.7) calls ``XInitThreads()`` first, before any other Xlib call: the
   library serializes its own Xlib calls but doesn't call it;
-  ``ofxhOpenGLTexture.h``: textures of OFX image rectangles (RGBA, RGB
   and Alpha, in each depth), with upload, readback and the render
   target. Each context keeps the textures that a render's session
   disposes of for the next renders (``Hooks::bufferPoolBytes``, 512 MiB
   by default, at most 64 textures; 0 keeps none): the output's, and the
   inputs' that the plug-in didn't free. The bound is per context, so a
   pool of N contexts may keep N times it. The input textures that it frees
   are deleted: ``clipFreeTexture``'s postcondition is that "the OpenGL
   texture it referred to has been deleted (for source clips)". A texture
   given back takes its sampling state back to a new one's (the filters,
   wrap modes, swizzle, levels, LOD, border colour, comparison mode and
   anisotropy that a plug-in may set on a colour texture) and is unbound
   from the texture units, as ``glDeleteTextures`` would leave it, and the
   next texture of the same size and depth takes it. One that the plug-in
   re-specified, gave mipmap levels, or left attached to a framebuffer
   bound at the time is deleted instead. A framebuffer of the plug-in that
   isn't bound, and the image units, keep a texture given back, where
   ``glDeleteTextures`` would have detached it: a plug-in that draws
   through such a stale binding writes into a later render's texture;
-  ``ofxhOpenGLRender.h``: ``chooseRenderMode()`` (OpenGL, CPU, or
   neither, from :c:macro:`kOfxImageEffectPropOpenGLRenderSupported` and
   :c:macro:`kOfxImageEffectPropCPURenderSupported`), ``Attachment``
   (the context an instance is attached to, and its context data), and
   ``RenderSession``, which attaches the instance, loads the textures of
   the clips of a render, frees the textures the plug-in did not free,
   and reads the output back. The host still overrides
   ``ClipInstance::loadTexture()``: its override forwards to
   ``RenderSession::loadTexture()`` of the render running on the
   calling thread. ``clipLoadTexture`` with an explicit format gives a
   texture of that depth ("When a specific format is requested, the host
   ensures it gives the requested format"), and a format that isn't
   :c:macro:`kOfxBitDepthByte`, ``Short``, ``Half`` or ``Float`` fails
   the input instead of falling back to another depth.

``flushResources`` ("request the host to flush its GPU resources if it
holds any") calls the host's ``flushOpenGLResources()``. A host with a
``ContextPool`` returns ``OpenGL::flushResources(pool)``, which deletes
the idle textures of the context the calling thread holds, asks the pool's
other contexts to delete theirs (``ContextPool::trimTexturePools()``:
they do when they are next made current, since OpenGL deletes a texture
in the context current on the calling thread, and the plug-in's context
stays current), destroys the idle contexts no instance is attached to and
no ``GPUImage`` is on (see below),
and returns :c:macro:`kOfxStatOK` if it deleted or destroyed one,
:c:macro:`kOfxStatReplyDefault` otherwise. ``Context::trimTexturePool()``
does the same for one context.

A host's own trims (clearing its caches, under memory pressure, after
it turns OpenGL off or drops a GPU) run on threads that hold no
context, where ``trimTexturePools()`` would only ask each context to
delete its textures when it is next made current: a context that is
never current again keeps up to ``Hooks::bufferPoolBytes`` of textures
until it is destroyed. ``ContextPool::trimUnclaimedTexturePools()``
deletes them now. It takes each context that is lent to no render and
that no thread holds or reserves, one at a time, so that no other
thread can acquire or claim it meanwhile, makes it current on the
calling thread, deletes its idle textures, makes the thread's previous
context current again (also on an exception), and gives the context
back to the pool. This includes the contexts that instances are
attached to: a host such as Natron keeps an instance attached to its
last context until the instance is deleted, and the idle textures
belong to the pool, not to the instance. The instance stays attached,
with no :c:macro:`kOfxActionOpenGLContextDetached`. No object that the
plug-in created is deleted and no binding is changed: the textures
deleted are the ones that the host's ``Texture`` objects gave back,
unbound from the texture units and attached to no framebuffer bound at
that time. A reference that the plug-in still keeps to such a texture
(on an image unit, or in a framebuffer of its own that wasn't bound) was
already invalid: after ``clipFreeTexture``, "all operations on
textureHandle will be invalid". The OFX specification only requires the
host to make the context current during the render, sequence and
context actions, and "a plug-in should not expect the OpenGL context to
be current for other OFX calls". While a context is being
trimmed it counts as lent: a render that acquires a context meanwhile
may wait for it briefly or get another one, a ``tryAcquire()`` may get
none, a ``detach()`` that sends Detached on it waits until the trim has
released it, and the pool's other contexts stay available. It asks the
other contexts (lent, held or reserved) to delete theirs when they are
next current, as ``trimTexturePools()`` does, and on a thread that
holds a context it is ``trimTexturePools()``.

The previous context that the trim saves and restores is the one of the
pool's own API (EGL or GLX on Linux), or none. On Linux, call it from a
thread where no context of another API is current, such as a thread
with no current context: on a thread where the GUI toolkit's GLX
context is current while the pool's contexts are EGL, making the pool's
context current fails under libglvnd (``EGL_BAD_ACCESS``), so that the
trim only asks it to delete its textures later, and without libglvnd
the toolkit's context may be replaced and not made current again.

``OpenGL::flushResources()`` doesn't call the trim: the plug-in calls
``flushResources`` on a thread that holds its context, where the trim
would only be ``trimTexturePools()``.

The host still decides when to render with OpenGL: it sets
:c:macro:`kOfxImageEffectPropOpenGLRenderSupported` to ``"true"`` on its
descriptor and passes ``openGLRender`` to the render actions inside a
``RenderSession``. After an action, ``gpuFailed()`` says whether OpenGL
failed:

- the plug-in returned :c:macro:`kOfxStatGPURenderFailed`
  (:c:macro:`kOfxStatGLRenderFailed`: "the host should retry the render
  with OpenGL rendering disabled");
- it returned :c:macro:`kOfxStatGPUOutOfMemory`
  (:c:macro:`kOfxStatGLOutOfMemory`: "the host may choose to free resources
  on the GPU and retry the OpenGL render, rather than immediately falling
  back to CPU rendering"; a host with a ``ContextPool`` may first call
  ``OpenGL::flushResources(pool)`` and render with OpenGL again, after it
  dropped the ``GPUImage``\ s that it can do without);
- it returned :c:macro:`kOfxStatErrMemory` after ``clipLoadTexture`` did
  ("after which the host can decide to retry the operation with CPU based
  processing"), as ``clipLoadTexture`` does when OpenGL is out of memory or
  the input is larger than the context's ``GL_MAX_TEXTURE_SIZE``;
- or ``RenderSession::inputFailed()``: an input couldn't be given as a
  texture (also after that :c:macro:`kOfxStatErrMemory`, for a plug-in that
  renders anyway).

Then ``cpuRetryAllowed()`` says whether the host may render again on the
CPU: the plug-in can (``ImageEffect::canRenderOnCPU()``, the rule of
"needed" below).

A context serves one render action at a time: effects "can use the
graphics context as they see fit", with render passes "interleaved with
passes performed on the CPU" (``ofxGPURender.h``), so its OpenGL state must
last for the whole action of the plug-in. While ``RenderSession::loadTexture()`` calls
``ClipInstance::getImage()``, the context is suspended (current nowhere) but
reserved to the render. A render that the fetch starts on another thread
and waits for (for example the tiles of an input rendered on demand) runs
inside an ``OpenGL::FetchRenderScope``, which the host opens on that thread,
and gets its context
with ``ContextPool::tryAcquire()`` and a key of its own, which never waits:
with no context available, it renders on the CPU if the plug-in can, and
fails otherwise. A render nested on the same thread may use the reserved
context. A host whose own ``ClipInstance::getImage()`` may render during an
OpenGL render (a plug-in fetching a CPU image in OpenGL mode) does the
same: ``suspend()`` the session's ``CurrentContext`` before rendering, and
``resume()`` it after. The header
of ``ofxhOpenGLRender.h`` shows the sequence, and
``HostSupport/tests/functional/openglRenderChecks.cpp`` runs it.

Contexts can't deadlock among themselves: a thread that holds or reserves
a context never waits for another context. This needs one rule from the
host as well. A thread that holds or reserves a context must not wait for
anything that may itself wait for a context, whether it is inside a render
action, inside a ``getImage()`` fetch, or in
:c:macro:`kOfxActionOpenGLContextAttached` or
:c:macro:`kOfxActionOpenGLContextDetached`. That rules out waiting for host
locks, for pixels rendered on another thread, and for another render or
attachment switch of the same instance. While an attachment switches
contexts, the thread holds its pool lease and the instance, so the
instance's other renders and switches wait, but it holds no context. One
exception: a fetch may wait for renders on other threads that run inside a
``FetchRenderScope``, take their context with ``tryAcquire()``, and wait
for nothing that may wait for the fetching render: no host lock the
fetching thread holds, and no pixels or locks of unmarked renders, which
may wait for the reserved context. The fetching thread holds no other
context while it waits for them: a context it takes inside the fetch is
released (or suspended, by a render of its own that fetches) before it
waits. The scope is a named local on the tile thread (a pool whose threads
steal tasks opens it inside each task); a tile rendered nested on the
fetching thread needs none.

Such a marked render doesn't wait for the fetching render. Its
``RenderSession`` fails at once when it would switch its instance away from
a context that another thread reserves, and while another thread's
unmarked switch of the instance, or ``Attachment::detach()``, is detaching
it (that may wait for the reserved context). The instance then stays
attached where it was. A marked render still waits for the instance's
renders on other contexts, for another marked switch, for a first attach
or an Attached action on another thread, and for a context that another
thread holds without reserving it, none of which waits for the fetch: the
tiles of one instance on several marked threads take turns. After a
failure, the host renders that tile on the CPU if the plug-in can
(``"true"``). If it can't (``"needed"``), returning no image from the fetch
is not enough: the plug-in's ``clipLoadTexture`` then returns
:c:macro:`kOfxStatFailed`, after which "the plug-in should continue
operation, but assume the image was black and transparent", so the
fetching render would succeed with wrong pixels. The host either renders
that tile nested on the fetching thread, where it uses the reserved context
and the instance doesn't switch, or fails the fetching render itself and
discards its output, whatever its render action returns. A host must mark
these renders: unmarked, a tile render waits for the reserved context, or
for a switch of its instance that waits for that context, while the fetch
waits for the tile.

Every other render waits, as does ``Attachment::detach()``. A render of
another render tree on another thread, whose instance is attached to a
context that a fetch has reserved, waits until the fetching render ends,
then switches the instance. So a fetch must not wait for such a render. A
host that marks no render and never waits in a fetch for renders on other
threads behaves as before.

A chain of OpenGL effects can keep its images on the GPU
(``ofxhGPUImage.h``). When the next effect renders on the same context, the
host calls ``RenderSession::keepOutput()`` instead of ``readOutput()``,
in the same case (the render succeeded, and ``inputFailed()`` is false),
without waiting for OpenGL, and gets a ``GPUImage``, an image that outlives
the session. To give it to the next effect, its ``ClipInstance::getImage()``
returns an image on which it called ``setGPUImage()``, with no pixels in
host memory if it has none, and ``RenderSession::loadTexture()`` uploads
nothing:

-  ``clipFreeTexture`` deletes the texture of an input ("For input clips,
   this also deletes the texture from OpenGL"), so only the last reader
   gets the texture itself (``GPUImageUse::Last``), and the image is then no
   longer ``available()``. The other readers get a copy made on the GPU
   (``GPUImageUse::Shared``). A reader that needs a part of the image or
   another depth gets a copy too, and the image stays;
-  an output can be kept when the render window is all of its image and its
   texture has the image's depth: ``canKeepOutput()``. If ``keepOutput()``
   fails, the render failed, and ``RenderSession::failure()`` says why;
-  ``readBack()`` copies all or part of the image to host memory, for an
   effect that renders on the CPU or for the host's own use. An OpenGL
   render may also read an input on the CPU, with ``clipGetImage``: its
   ``getImage()`` isn't called by ``loadTexture()``, and needs the pixels in
   host memory, or ``clipGetImage`` fails;
-  a texture belongs to its context. The host finds it with
   ``contextOf()`` and gets it for the next render with
   ``ContextPool::acquireContext()``. ``ContextPool::acquire()`` prefers the
   contexts that hold no such image, and ``releaseIdle()`` keeps the ones
   that do. An input whose image is on another context is uploaded from host
   memory, and without any, the input fails: read it back first;
-  an image can be destroyed on any thread, also after its context. If the
   context isn't current there, the texture is deleted when it next is, or
   by ``trimUnclaimedTexturePools()``; ``pendingDeletionBytes()`` counts
   these textures for the host's budget, as ``GPUImage::bytes()`` does the
   images;
-  after a failed make-current, the context's images aren't
   ``available()`` until one works. So the host asks ``available()`` before
   each use, and renders the image again if it is false.

OpenCL Rendering
----------------

With OpenCL ("OpenCL Acceleration of Rendering", ``ofxGPURender.h``), the
host passes the images of a render as OpenCL buffers
(:c:macro:`kOfxImageEffectPropOpenCLRenderSupported`, the ``cl_mem`` in
:c:macro:`kOfxImagePropData`) or OpenCL images
(:c:macro:`kOfxImageEffectPropOpenCLSupported`, the ``cl_mem`` in
:c:macro:`kOfxImageEffectPropOpenCLImage`), and sets
:c:macro:`kOfxImageEffectPropOpenCLEnabled` and
:c:macro:`kOfxImageEffectPropOpenCLCommandQueue` in the arguments of the
BeginSequenceRender, Render and EndSequenceRender actions. HostSupport sets
those two while an ``ImageEffect::GPURenderScope`` is alive on the calling
thread for the instance (``ofxhImageEffect.h``); without one, they are 0 and
NULL.

The optional library ``openfx::HostSupportOpenCL`` (CMake option
``OFX_HOSTSUPPORT_OPENCL``, off by default) does the rest for hosts that
don't have their own OpenCL code. It needs no OpenCL SDK: the OpenCL ICD
loader (the OpenCL framework on macOS) is loaded at run time, unless the
host gives its own loader.

-  ``ofxhOpenCLDevice.h``: the devices of the OpenCL platforms, a context
   on one of them (``createDevice()``, by default on the first GPU device,
   else the first device), and ``Queue``, which lends a render one of the
   device's in-order command queues. A plug-in's faulty kernel can break
   OpenCL for the whole process: when a ``clFinish`` fails and a small
   write on a new queue then fails too (other than for lack of memory), the
   device is no longer ``usable()``, and the host renders on the CPU. The
   host may refuse the devices that aren't GPUs (``Hooks::acceptSoftware =
   false``, as for OpenGL's software renderers: CPU, accelerator or custom
   devices, e.g. PoCL's CPU device; by default they are accepted, as
   headless hosts and CI use them; ``listDevices()`` lists them, ``gpu``
   false). Without a GPU device there
   is then no device, so the host doesn't set
   :c:macro:`kOfxImageEffectPropOpenCLRenderSupported` and
   :c:macro:`kOfxImageEffectPropOpenCLSupported` to ``"true"``: a plug-in
   with a CPU path renders on the CPU, and one that needs OpenCL (its
   :c:macro:`kOfxImageEffectPropCPURenderSupported` is ``"false"``) fails
   :c:macro:`kOfxActionDescribe` with
   :c:macro:`kOfxStatErrMissingHostFeature` ("Effects that cannot run
   without OpenCL support should examine this in kOfxActionDescribe action
   and return a kOfxStatErrMissingHostFeature status flag if it is not set
   to "true""). ``createDevice()`` decides once per call and nothing is
   cached, so a host creates its device once, at startup. Metal and CUDA
   devices are GPUs: their components have no such option;
-  ``ofxhOpenCLRender.h``: ``chooseRenderMode()`` (OpenCL buffers, OpenCL
   images, the CPU, or none of them) and ``RenderSession``, which opens the
   ``GPURenderScope`` (only if both the plug-in and the host descriptor
   support the mode, as the spec requires before
   :c:macro:`kOfxImageEffectPropOpenCLEnabled` is set) and copies the images
   of a render: the host's
   ``ClipInstance::getImage()`` override returns
   ``RenderSession::getImage()`` during the render, with the CPU image it
   would return, and ``readOutput()`` copies the output back to the host's
   image.

The images keep the bounds, depth and components of the CPU images, with
no conversion: buffers are packed, and OpenCL images are ``CL_RGBA``. OFX
does not say how other components map to OpenCL images, so
``chooseRenderMode()`` uses OpenCL images only when the clips are RGBA, and
OpenCL buffers or the CPU otherwise.

The device keeps the buffers and images of its renders between them: a
session takes an idle one of the size (and, for an image, the format) it
needs from the device's pool, else it makes one, and gives them back when
it ends, after ``clFinish`` on its queue, so that a sequence of frames of
one size allocates its device memory once. ``Hooks::bufferPoolBytes``
bounds the bytes kept idle (512 MiB by default; beyond it, or beyond 64
idle buffers, the oldest go first, and 0 keeps none). The rows that a copy
can't read or write in place, top-down rows (negative ``rowBytes``) and, for
OpenCL images, rows that aren't a whole number of pixels apart, go through
host staging buffers, which the OpenCL and CUDA devices keep for the next
copies too (``Device::stagingPoolStats()``), within a bound of their own of
``Hooks::bufferPoolBytes`` bytes, so a device may keep that many bytes of
device memory and as many of host memory, and ``trimBufferPool()`` frees
with the rest. The idle memory stays
held until ``Device::trimBufferPool()`` releases it (for example when the
host is short of device memory, or clears its caches) or the device is
destroyed; a render whose buffer can't be made releases the idle ones and
tries once more. ``Device::bufferPoolStats()`` counts what was made and
reused. A session keeps each buffer until it ends, also after the plug-in
releases its image, so its peak device memory is that of all the images it
fetched. A reused buffer holds an earlier render's pixels (of any effect)
outside what the session copies to it: an input's bounds are copied whole,
and the output's render window only. The contents of a new OpenCL buffer
are undefined there too; a new Metal buffer is zero ("Creates a buffer the
method clears with zero values", Apple's ``newBufferWithLength:options:``).
The plug-in sees the same properties either way. For Metal textures the
spec says that a plug-in "MUST NOT assume that the same textures are passed
in the next render", and it promises nothing about it for the other APIs
either.

A chain of OpenCL effects can keep its images on the device
(``ofxhGPUImage.h``), when the host renders them on one ``Queue``, as CUDA
effects on one ``Stream`` ("CUDA Rendering", below, has the rules for the
waits, the errors, the images of another queue and the host images of the
uploads; they are the same). ``keepOutput()`` calls ``clFlush``, so that the
device starts without a wait. What differs:

-  an image is a buffer or an OpenCL image, as its session's mode, and only
   a session of the same mode gets it: nothing converts one to the other. A
   host that renders a chain chooses one mode for it, if the effects allow;
-  a reader that needs a part of an image gets a copy of that part, made on
   the device, since a ``cl_mem`` doesn't say where in it an image starts;
-  ``clFinish`` doesn't say that a command failed. HostSupport checks its own
   uploads, fills and copies (their events), and a plug-in must report the
   failures of its kernels itself.

A chain of Metal effects on one ``Queue`` works as the OpenCL one: an image
is a buffer or a texture, as its session's mode, a reader that needs a part
of it gets a copy made on the device, and a plug-in must report the failures
of its own command buffers. What differs:

-  nothing has to be started: a command buffer runs once it is committed.
   Metal runs a command after the earlier ones of the queue that write what
   it reads ("Metal automatically delays write operations until previous read
   operations finish, and prevents subsequent commands from running until
   write operations complete", Apple's ``MTLHazardTrackingMode``), and the
   order of the chain relies on it. Apple doesn't say explicitly that this
   holds from one command buffer to the next; ``metalRenderChecks`` checks
   that it does;
-  a plug-in of the chain must leave the buffers to the GPU: on the CPU
   (``[buffer contents]``), an input may not be rendered yet;
-  a node's inputs are rendered before its session. A render nested in it,
   from its ``clipGetImage``, needs a ``Queue`` of its own, since the plug-in
   may have reserved a place in the queue (``enqueue``), before which nothing
   committed later runs (see ``Queue`` in ``ofxhMetalDevice.h``);
-  Metal can't wait for a queue. A wait commits a small copy that reads and
   writes every buffer and texture that the chain used, and waits for that;
-  a reader on another ``Queue`` gets a copy made on the device, which its
   session waits for, since Apple documents no order between two queues.

After a failure, the host
may render on the CPU ("If a call using OpenCL rendering fails, the host may
re-attempt using CPU buffers instead"): ``cpuRetryAllowed()`` says when the
plug-in can, after ``gpuFailed()`` (the same names in each GPU component's
namespace, so that a host calls them unqualified for all of them). The rule
is the OpenGL one, ``ImageEffect::gpuRenderFailed()``
and ``ImageEffect::canRenderOnCPU()`` in ``ofxhImageEffect.h``.

``"needed"`` is a value of
:c:macro:`kOfxImageEffectPropOpenGLRenderSupported` only: "only for
plug-ins, this means that an plug-in has to have OpenGL support, without
which it cannot work". The CUDA, CUDA stream, Metal buffer and OpenCL
Buffers properties have no ``"needed"``: "A host treats a plug-in's
"needed" as "true"". HostSupport does, with a warning in the HostSupport
log, once per plug-in (at the plug-in scan, or at the first render that
reads it).

With OpenGL ``"needed"`` or :c:macro:`kOfxImageEffectPropCPURenderSupported`
``"false"``, the plug-in can't render on the CPU: "In the render actions
[...], a host SHOULD render a plug-in that sets this property to "false"
only with a GPU API that the plug-in supports, never with images in CPU
memory". So ``chooseRenderMode()`` gives the GPU mode or ``None``, and
``cpuRetryAllowed()`` is false. "The other actions are not restricted":
outside a ``GPURenderScope``, for example in
:c:macro:`kOfxActionInstanceChanged`, ``clipGetImage`` gives CPU images.
HostSupport departs from the spec in one case, where the two properties
contradict each other: a plug-in whose OpenGL is ``"needed"`` and that also
set :c:macro:`kOfxImageEffectPropCPURenderSupported` to ``"true"`` itself
(not the default ``"true"``: HostSupport records the plug-in's own writes,
``Property::isSetByPlugin()``) may render on the CPU, and a warning goes to
the HostSupport log once per plug-in. A host that writes
:c:macro:`kOfxImageEffectPropCPURenderSupported` itself (for example from
its own cache of the descriptors) clears the plug-in's ``"true"``, and the
exception no longer applies. The flag is not synchronised, like the
property values: hosts read it after the actions in which the plug-in may
write it (Describe, DescribeInContext, InstanceChanged), as they read the
other properties. With ``"true"``,
:c:macro:`kOfxImageEffectPropCPURenderSupported` (default ``"true"``)
decides the CPU fallback.

"A host SHOULD NOT offer a plug-in that sets this property to "false" if
none of these GPU APIs is supported by both the host (on its descriptor)
and the plug-in": the plug-in scan ignores such a plug-in, with a warning
(``ImageEffect::canRenderOnHost()``, which ``PluginCache::pluginSupported()``
checks before the host's ``Host::pluginSupported()``). The scan also
ignores a plug-in whose OpenGL is ``"needed"`` when the host's
:c:macro:`kOfxImageEffectPropOpenGLRenderSupported` isn't ``"true"``,
whatever its :c:macro:`kOfxImageEffectPropCPURenderSupported` says: it
"cannot work" without OpenGL, and a plug-in that leaves the CPU at the
default ``"true"`` may simply not have set it. The exception above for the
plug-in's own CPU ``"true"`` doesn't apply at the scan: the plug-in cache
doesn't keep ``Property::isSetByPlugin()``, and a scan that reads the
descriptor from the cache must decide as one that describes the plug-in.
A host therefore sets the GPU properties of its descriptor before the scan.
A new scan (``PluginCache::scanPluginFiles()``) applies this rule again to
every plug-in, the cached ones included, but describes again only the
plug-ins whose binary changed. As said above, the host properties that the
descriptions depend on must not change between launches without a new
cache version: a host whose GPU properties change keeps a cache per
configuration, as hostDemo and Natron do. A plug-in that sets
:c:macro:`kOfxImageEffectPropCPURenderSupported` to ``"false"`` on an
instance only is refused at render time (``None``).
``HostSupport/tests/functional/openclRenderChecks.cpp`` runs a render
with the GPUGain sample.

``Device::compileProgram()`` implements the OpenCL program suite
(``OfxOpenCLProgramSuiteV1``): it builds the program with the host's
options (``Hooks::buildOptions``, for example ``-cl-denorms-are-zero``)
and keeps the binaries, in memory and in ``Hooks::programCacheDirectory``,
keyed on the source, the options and the platform, device and driver
("if the source of the program or the OpenCL environment changes, the host
must recompile"). A cache file is checked whole before its binary reaches the
driver. The directory must be private to the user, since a binary may carry
native code: on POSIX, a directory not owned by the user or writable by
others is not used (memory cache only), and the files are created with mode
0600. The host owns the directory (nothing evicts its files). ``compileProgram`` has no context argument: the program
is built for the context of the render's command queue, which
``OpenCL::currentQueue()`` finds from the ``GPURenderScope`` of the calling
thread. A host that runs the plug-in's multi-thread functions on other
threads passes the scope on to them (``ofxhImageEffect.h``). Outside an
OpenCL render, a call with ``fOptional`` set returns
:c:macro:`kOfxStatReplyDefault` and no program ("host may skip compiling on
this call"), and other calls fail. The host returns ``true`` from
``Host::supportsOpenCLProgramSuite()`` and forwards
``Host::compileOpenCLProgram()``; hostDemo (``--gpu=opencl``) and the
Python host (``ofxh.init(opencl=True)``) do.

Metal Rendering
---------------

With Metal ("Apple Metal Rendering", ``ofxGPURender.h``), the host passes
the images of a render as Metal buffers
(:c:macro:`kOfxImageEffectPropMetalRenderSupported`, the ``id<MTLBuffer>`` in
:c:macro:`kOfxImagePropData`) or Metal textures
(:c:macro:`kOfxImageEffectPropMetalTextureSupported`, the ``id<MTLTexture>``
in :c:macro:`kOfxImagePropData`), and sets
:c:macro:`kOfxImageEffectPropMetalEnabled` (buffers) or
:c:macro:`kOfxImageEffectPropMetalTextureEnabled` (textures), never both, and
:c:macro:`kOfxImageEffectPropMetalCommandQueue` in the arguments of the
BeginSequenceRender, Render and EndSequenceRender actions, while an
``ImageEffect::GPURenderScope`` of API ``Metal`` or ``MetalTextures`` is
alive, as for OpenCL.

The optional library ``openfx::HostSupportMetal`` (CMake option
``OFX_HOSTSUPPORT_METAL``, off by default, macOS only) is the Metal
counterpart of ``openfx::HostSupportOpenCL``. It is written in
Objective-C++ with ARC, but its headers are plain C++: the Metal objects
are given as ``void *``.

-  ``ofxhMetalDevice.h``: the Metal devices, one of them (``createDevice()``,
   by default the system default device, or ``createDeviceWithRegistryID()``),
   ``Queue``, which lends a render one of the device's command queues, and
   ``AutoreleasePool``, for the host's render threads;
-  ``ofxhMetalRender.h``: ``chooseRenderMode()`` (Metal buffers, Metal
   textures, the CPU, or none; buffers when the plug-in has both, unless the
   host prefers textures; textures only for RGBA and Alpha clips, as the spec
   forbids RGB textures) and ``RenderSession``, which opens the
   ``GPURenderScope`` only if both the plug-in and the host descriptor
   support its mode, and copies the images of a render to packed Metal
   buffers in shared storage, or to private textures of the spec's pixel
   formats, through blits from shared staging buffers (which the device
   keeps for the next renders, within a bound of their own of
   ``Hooks::bufferPoolBytes`` bytes, next to the buffers and textures:
   copying straight into shared textures was slower), and the render window
   of the output back. A
   texture's texel (i, j) is the pixel (x1 + i, y1 + j): the spec's bottom
   left origin. The session keeps every buffer and texture until it ends, and
   waits for the plug-in's work on them with a blit that reads and writes
   each one: Metal's hazard tracking runs it after the plug-in's commands that
   use them; then it gives them back to the device's pool, as OpenCL does
   (``Hooks::bufferPoolBytes``; a texture is reused for the same size, pixel
   format and usage). A failed command buffer of the plug-in goes undetected
   (Metal has no queue-wide error).

On macOS, Metal and Apple's OpenCL and OpenGL drivers, which run on Metal,
autorelease objects on the calling thread, and those objects leak on a
thread that has no autorelease pool (the Objective-C runtime says so:
"autoreleased with no pool in place - just leaking"). HostSupport has no
thread of its own to put a pool on: a host keeps one around each render on
its render threads, for its OpenCL and OpenGL renders too. A host that links
HostSupport's Metal component (``openfx::HostSupportMetal``) can use
``OFX::Host::Metal::AutoreleasePool`` (``ofxhMetalDevice.h``) for all three,
since it needs no Metal device; another one calls
``objc_autoreleasePoolPush()`` and ``objc_autoreleasePoolPop()`` from C++,
or uses ``@autoreleasepool`` from Objective-C.

The CPU retry is the OpenCL one (``cpuRetryAllowed()``).
``HostSupport/tests/functional/metalRenderChecks.cpp`` runs a render with the
GPUGain sample (buffers), and checks the textures with its own kernels
(GPUGain has no texture path).

CUDA Rendering
--------------

With CUDA ("CUDA Rendering", ``ofxGPURender.h``), the host passes the images
of a render in CUDA device memory
(:c:macro:`kOfxImageEffectPropCudaRenderSupported`, a CUDA device pointer in
:c:macro:`kOfxImagePropData`), and sets
:c:macro:`kOfxImageEffectPropCudaEnabled` in the arguments of the
BeginSequenceRender, Render and EndSequenceRender actions, while an
``ImageEffect::GPURenderScope`` of API ``CUDA`` is alive.
:c:macro:`kOfxImageEffectPropCudaStream` "will only be set if the host and
plug-in both support CUDA streams": HostSupport adds it to those arguments
only in a scope of API ``CUDA`` with a stream, when the host descriptor and
the plug-in both support streams (``ImageEffect::cudaStreamsSupported()``);
otherwise the arguments don't have it.

The optional library ``openfx::HostSupportCUDA`` (CMake option
``OFX_HOSTSUPPORT_CUDA``, off by default) is the CUDA counterpart of
``openfx::HostSupportOpenCL``. It needs no CUDA toolkit: the CUDA driver API
(``libcuda.so.1``, ``nvcuda.dll``; there is none on macOS) is loaded at run
time, unless the host gives its own loader.

-  ``ofxhCUDADevice.h``: the CUDA devices (with their UUID, the identity a
   host saves: the indices change with ``CUDA_VISIBLE_DEVICES``), one of
   them (``createDevice()``, by default the first, or
   ``createDeviceWithUUID()``), its primary context (the CUDA runtime API's,
   so that a plug-in built with the runtime API works on the host's
   memory), ``ContextScope``, which makes it current on a thread, and
   ``Stream``, which lends a render one of the device's non-blocking
   streams (a host may keep one for a whole frame, for the sessions of all
   its nodes). After a sticky CUDA error the device is no longer
   ``usable()``, and the host renders on the CPU;
-  ``ofxhCUDARender.h``: ``chooseRenderMode()`` (CUDA, the CPU, or neither)
   and ``RenderSession``, which opens the ``GPURenderScope`` only if both
   the plug-in and the host descriptor support CUDA, makes the primary
   context current during the actions, passes a stream if both support
   streams, and copies the images of a render to packed device memory, and
   the render window of the output back. With a stream, the plug-in "SHOULD
   NOT wait for final asynchronous operations to complete before returning
   from the render action", so the session waits for the stream before it
   reads the output back and before it frees the memory, which it keeps
   until it ends (the plug-in releases its images before its work is done).
   With a stream, the memory is allocated and freed on it
   (``cuMemAllocAsync``, ``cuMemFreeAsync``) when the driver and the device
   support it (``Device::streamOrderedMemory()``): ``cuMemFree`` would wait
   for the work of every stream of the device, and serialize renders that
   run in parallel on separate streams. The memory then comes from a pool of
   the device's own (``cuMemPoolCreate``, ``Device::memoryPool()``,
   ``cuMemAllocFromPoolAsync``) whose release threshold
   (``CU_MEMPOOL_ATTR_RELEASE_THRESHOLD``) is ``Hooks::bufferPoolBytes``
   (512 MiB by default): it keeps that much reserved when a stream is
   synchronized, so the next renders reuse it, where a threshold of 0 (the
   default pool's) gives all the unused memory back to the driver at every
   synchronization. ``Device::trimBufferPool()`` gives it back
   (``cuMemPoolTrimTo``), and the pool goes with the device. The reserved
   memory serves only the host's sessions, not the plug-in's own
   allocations, so a host calls ``trimBufferPool()`` when device memory runs
   short. With
   ``bufferPoolBytes`` 0, or if the pool can't be made (a warning), the
   session uses ``cuMemAllocAsync``. Without a stream, on drivers without
   the stream-ordered allocator (before CUDA 11.2), or on devices without
   memory pools, the session uses ``cuMemAlloc`` and ``cuMemFree``, so its
   free waits for the device's other streams. The line HostSupport logs at
   Info level when it creates the device says whether the device supports
   it: ``stream-ordered memory: yes, in a pool that keeps 512 MiB``,
   ``yes`` (no pool of its own) or ``no``.

A chain of CUDA effects can keep its images on the device
(``ofxhGPUImage.h``), when the host renders them on one ``Stream``. As in
OpenGL, it calls ``RenderSession::keepOutput()`` instead of
``readOutput()``, and the next effect's ``ClipInstance::getImage()`` returns
an image on which it called ``setGPUImage()``. Nothing waits for the device
between the two renders:

-  every reader gets the image's own memory, without a copy, also for a part
   of it (``GPUImageUse`` makes no difference). When the image is destroyed,
   on any thread, the next render on the stream can use its memory at once,
   since it runs after the ones before. A reader that needs another depth or
   other components gets the pixels in host memory, as without the chain
   (``readBack()`` first): nothing converts them on the device;
-  the errors of the work show only at a wait: ``Stream::wait()``,
   ``readOutput()`` or ``readBack()``, which copies an image to host memory.
   They tell the first error since the host was last told, which may come
   from any of the renders in between, and the images kept since may all be
   wrong. If another wait finds the error, such as the end of a session that
   failed, the stream keeps it until one of them tells it, and the sessions
   don't give its images meanwhile;
-  what the work reads, such as the host images of the uploads, stays in
   memory until the stream's next wait;
-  an image kept on another stream is given too, after a wait for that
   stream (``transferCounts()`` counts it). If a session is open there, the
   session fails instead, and ``refused()`` is true: waiting for a stream
   that a render action uses isn't safe with every API. ``wait()`` and
   ``readBack()`` return ``GPUWaitResult::Refused`` in that case;
-  the work of a plug-in without streams isn't ordered after the stream's,
   so the session waits for that first;
-  the images must be destroyed before their ``Device``.

The CPU retry is the OpenCL one (``cpuRetryAllowed()``), also after a stream
or a copy failed. ``HostSupport/tests/functional/cudaRenderChecks.cpp`` checks the
library on a fake CUDA driver, on any machine, and on a CUDA device with the
GPUGain sample built with CUDA, if there is one.

Building a Host with HostSupport
================================

HostSupport is a static library. It needs the OFX headers in
``include/`` and the expat XML library, used as a system library (the
repository doesn't contain a copy of it). Install expat with your
system's package manager (for example ``libexpat1-dev``, MacPorts
``expat``, MSYS2 ``mingw-w64-ucrt-x86_64-expat``, or vcpkg or conan
``expat``).

With CMake, the ``OFX_BUILD_HOSTSUPPORT`` option builds it. It is on by
default when openfx is the top-level project, and off when a project
includes openfx with ``add_subdirectory()`` (most of those are plug-ins,
which don't need it). The library target is ``openfx::HostSupport``,
which brings the include directories, expat and the configuration
definitions with it:

.. code-block:: cmake

    set(OFX_BUILD_HOSTSUPPORT ON)
    add_subdirectory(openfx)
    target_link_libraries(myhost PRIVATE openfx::HostSupport)

An openfx installed with ``cmake --install``, after a build with
HostSupport, provides the same target to ``find_package(openfx)``. If
CMake does not find expat, set ``EXPAT_INCLUDE_DIR`` and
``EXPAT_LIBRARY``.

The Makefile in ``HostSupport/`` builds ``libofxHost.a`` with
``make -C HostSupport``. It takes the expat flags from ``pkg-config``,
or from ``EXPAT_INCLUDE=<dir>``; ``HostSupport/BUILDING`` gives the
details. Unlike the CMake defaults, it defines none of the
``OFX_EXTENSIONS_*`` and ``OFX_SUPPORTS_*`` macros: pass them in
``OPTIMISE`` (which replaces the default optimisation flags), the same
as for the host's own sources (see below).

Configuration Macros
--------------------

The ``OFX_EXTENSIONS_*`` and ``OFX_SUPPORTS_*`` macros select the
extensions and optional features compiled into HostSupport. They change
class layouts and add pure virtual functions, so every source file of
the host, and the HostSupport sources compiled into it, must use the
same set. With CMake, choose them only through openfx's options, which
``openfx::HostSupport`` passes on to the targets that link it; a build
that compiles the HostSupport sources itself must give them the same
definitions. A mismatch is not detected at build time. The plug-ins are
separate binaries and need not use the same set as the host: the
extensions are negotiated at run time through properties and suites.
The `README <https://github.com/NatronGitHub/openfx/blob/master/README.md>`_
lists the options and their defaults.

``OFX_SUPPORTS_MULTITHREAD``, ``OFX_SUPPORTS_DIALOG`` and the
parametric parameter options are off by default: turn them on only if
the host implements the functions they make pure virtual (and, for the
parametric options, provides ``ofxhParametricParam.h`` and its
implementation). With the example hosts or the Python bindings,
``OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE`` (on by default there) turns
``OFX_SUPPORTS_PARAMETRIC`` on with HostSupport's example suite.
