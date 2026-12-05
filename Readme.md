# plasma.sequencer

Cinematic timeline tool for PlasmaEngine: a `Sequence` asset type for building in-game
cutscenes — multi-object property/transform tracks, camera cuts, events, animation clips
and audio — with editor preview and a runtime player component.

Manual: `Documentation/Manual.md`. Design plan and UI mockups: `PlasmaEngine2/Documentation/Sequencer/` (index.html).

## Status

A working sequencer: the Sequence asset opens in its own window with a viewport, a track
outliner, a timeline and a curve view. Tracks cover transforms, properties, colours,
animation clips, audio, dialogue, events, shots (sub-sequences), camera cuts, activation,
fades, time dilation and console variables. `plSequencePlayerComponent` plays the compiled
`plBinSequence` at runtime and is scriptable (play, pause, seek, play a range, speed,
binding overrides). `plSequenceCapture` renders a sequence to numbered frames or video at a
fixed time step; `plSequenceRenderQueue` describes renders as a saved list or a command line,
and `plSequenceRenderHost` renders them inside the Player (`-renderSequence`, `-renderQueue`).

## Tests

`Tests/SequencerTest` is a console program without a window. It checks the compiled format,
the time maths of clips, the player in a world without a renderer, the render stepper and
the render queue's command line. Build it like the plugins and run it with the SDK's
`Binaries/<platform>_<config>` directory on `PATH`; it prints one line per check and returns
the number of failures.

## Layout

- `Source/SequencerPlugin/` — runtime: `plSequenceResource`, `plSequencePlayerComponent`,
  `Playback/` (clip time maths, animation poser), `Capture/` (offline render, render queue).
- `Tests/SequencerTest/` — headless checks.
- `Source/EnginePluginSequencer/` — editor-engine-process side: `plSequenceContext`, a
  `plSceneContext` subclass registered for document type "Sequence" (the same mechanism
  PropertyAnim uses, which plSceneContext serves under "Scene;Prefab;PropertyAnim").
- `Source/EditorPluginSequencer/` — editor UI: document, manager, window.
- `EditorIcons/` — editor icons by icon id (`:/AssetIcons/Sequence.svg` is `AssetIcons/Sequence.svg`).
## Building

Out of tree, against a **built** engine SDK:

```bash
PLASMA_SDK_ROOT=E:/PlasmaTech/PlasmaEngine2 plasmabuild build SequencerPlugin
PLASMA_SDK_ROOT=E:/PlasmaTech/PlasmaEngine2 plasmabuild build EnginePluginSequencer
PLASMA_SDK_ROOT=E:/PlasmaTech/PlasmaEngine2 plasmabuild build EditorPluginSequencer
```

Output lands in `Bin/Windows_x64_Development/`. Remember: the editor loads the *installed*
copy under `<project>/Plugins/plasma.sequencer/<version>/`, not this build output — copy the
binaries plus `Sequencer.plPluginBundle` there to test.

Packaging procedure: `LocalPackages/PackagingProcess.md`.
