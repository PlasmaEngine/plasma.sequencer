# Sequencer manual

Plasma › Packages › Sequencer

The Sequencer builds in-game cutscenes on a timeline. A **Sequence** asset holds tracks that animate objects of a
scene, cut between cameras, play animation clips and sounds, show dialogue and send events. The editor previews the
sequence in its own viewport; `plSequencePlayerComponent` plays the compiled sequence in the game.

## Concepts

| Term | Meaning |
| --- | --- |
| Sequence | The asset. Time is stored in ticks (4800 per second); the frame rate only sets display and snapping. |
| Binding | A scene object the sequence animates, found by its path. A binding can also spawn its object from a prefab. |
| Track | One animated thing below a binding: a transform, a property, a colour, clips, events. |
| Sequence track | A track that belongs to the sequence, not to an object: Camera Cuts, Fade, Time Dilation, Console Variable, Audio, Dialogue, Shots, Events. |
| Clip | A bar on a clip lane: an animation, a sound, a dialogue line, a shot, an activation span. |
| Folder | A group row that holds bindings. It only organises the outliner. |
| Playback range | The IN and OUT markers on the ruler. Play, the transport's start and end buttons and Render use it. |

## Setting up a sequence

1. Create a **Sequence** asset and open it.
2. Pick the scene the sequence plays in as its context.
3. Select an object in the scene and choose **Add Binding** in the Sequencer panel.
4. Click **+** on the binding's row and add a track.
5. Move the playhead, change the object in the viewport and key it, or double-click a lane to add a key.
6. Add a **Camera Cuts** track and one cut per shot.
7. Press **Check** in the transport. It lists what would not play: bindings without an object, clips without a
   resource, cuts without a camera, clips that overlap on one lane. Picking a finding selects the row and moves the
   playhead there.
8. Put a **Sequence Player** component into the scene, give it the sequence and turn on **Play On Start**, or start it
   from a script.

## Track types

| Track | On | What it does |
| --- | --- | --- |
| Camera Cuts | sequence | Which camera is the view, with optional blends between cuts and from and back to the gameplay camera. |
| Transform | object | Position, rotation and scale curves. |
| Property | object | A number property of a component. |
| Colour | object | A colour property, keyed on a gradient. |
| Animation | object | Animation clips, posed from the playhead: start offset, speed, loop, hold last frame, blend in and out. Overlapping clips cross-fade. |
| Activation | object | The object is active inside the track's clips and inactive outside. The state from before is restored when the sequence stops. |
| Audio | sequence or object | Sounds that start with their clip. |
| Dialogue | sequence | Subtitled lines with a voice clip. |
| Shots | sequence | Other sequences, played on this sequence's clock. |
| Events | sequence or object | Named events with a parameter, sent to scripts and components. |
| Fade | sequence | A fade to a colour over the picture. The curve is the amount, 0 to 1. |
| Time Dilation | sequence | The speed of the world clock. The sequence keeps its own pace. |
| Console Variable | sequence | Sets a console variable from a curve. The value from before is restored when the sequence stops. |

Time Dilation, Console Variable and Shots are not previewed in the editor; they play in the game.

## Editing the timeline

### Rows

Right-click a row's head for its menu.

| Command | Effect |
| --- | --- |
| Mute | The row is left out of the preview and out of the compiled sequence. Muting a binding mutes its tracks. |
| Solo | Only solo rows are previewed. Solo never changes the compiled sequence. |
| Lock | Keys of the row cannot be selected and clips cannot be moved, resized, split or deleted in the timeline. The curve view still edits a locked track. |
| Move to Folder | Puts the binding into a folder, new or existing. |
| Rename Folder | On a folder row. |
| Show Binding Properties | Shows the binding's properties, including its spawn prefab. |

Muted, locked and solo rows carry a tag after their name.

### Clips

| Command | Shortcut | Effect |
| --- | --- | --- |
| Split at Playhead | S | Cuts the selected clip in two. The second half keeps playing where the first stops. |
| Duplicate | Ctrl+D | Puts a copy directly after the clip. |
| Copy / Paste | Ctrl+C / Ctrl+V | Pastes at the playhead onto the selected clip lane, or onto the lane the clip came from. |
| Mute Clip | M | The clip is left out of the preview and the compiled sequence. |
| Ripple Delete | | Deletes the clip and moves the later clips of the lane up by its length. |
| Delete | Del | Deletes the clip. |

Each command is one undo step.

### Keys and navigation

| Action | Shortcut |
| --- | --- |
| Select all keys | Ctrl+A |
| Copy / paste keys at the playhead | Ctrl+C / Ctrl+V |
| Previous / next key | Page Up / Page Down |
| Set range start / end at the playhead | I / O |

With a track row selected, Page Up and Page Down stop at that track's keys only; otherwise at every key, clip edge,
cut and marker. Right-click an empty lane to set or clear the playback range.

## Spawned bindings

A binding with a **Spawn Prefab** creates its object when the sequence starts, at the binding's spawn position and
rotation relative to the player's object, and removes it when the sequence stops. The outliner shows such a binding as
"spawned" and does not report it as unresolved.

## Playing a sequence in the game

`plSequencePlayerComponent` properties:

| Property | Default | Description |
| --- | --- | --- |
| Sequence | | The sequence to play. |
| Play On Start | off | Starts when the simulation starts. |
| Loop | off | Starts over at the end. |
| Speed | 1 | Playback speed. Negative plays backwards. |
| Show Subtitles | on | Draws dialogue lines. |
| Draw Fade | on | Draws the Fade track. |

Script functions: `Play`, `Pause`, `Stop`, `Skip`, `PlayRange(start, end)`, `ClearRange`, `SetPlaybackTime`,
`GetPlaybackTime`, `GetDuration`, `IsPlaying`, `SetSpeed`, `SetBindingOverridePath(binding, objectPath)`.

`SetBindingOverridePath` points a binding at another object before the sequence plays, so one sequence serves several
characters.

## Rendering to disk

### From the editor

**Render to Disk** takes the output folder, resolution, frame rate, the frame format (PNG, EXR, JPG), samples per
frame, warm-up frames and the video encoder. It renders the playback range when one is set. Several samples per frame
are posed at slightly later times and averaged, which gives motion blur and smoother edges.

**Add to Queue** saves the settings as a job in `RenderQueue.plRenderQueue` in the project folder and shows the command
line that renders it.

### From the command line

The Player renders without the editor when the Sequencer plugin is loaded:

```
Player.exe -project <project> -scene <scene> -renderSequence <sequence> -out D:/Renders -format exr -samples 8
Player.exe -project <project> -renderQueue RenderQueue.plRenderQueue -out D:/Renders
```

| Option | Meaning |
| --- | --- |
| `-out <folder>` | Output folder. A queue puts each job into a sub-folder named after the job. |
| `-res <W>x<H>` | Size of the frames. |
| `-fps <n>` | Frame rate. |
| `-range <a>-<b>` | First and last frame. |
| `-format <f>` | `png`, `exr`, `jpg`; `mp4` or `mov` for a video next to the frames. |
| `-samples <n>` | Renders averaged per frame. |
| `-shutter <0..1>` | Part of the frame the samples are spread over. Default 0.5. |
| `-warmup <n>` | Frames rendered and thrown away before the first frame. |
| `-cutWarmup <n>` | Frames rendered and thrown away after each camera cut. |
| `-cvars "A=1;B=2"` | Console variables for the length of the render. |
| `-noFrames` | With a video format: keep only the video. |

The world runs at a fixed time step, so the result is frame-exact however long a frame takes. The Player quits when
the last job is done.

> **Note:** The frames are read from the Player's window. Start the Player at the job's resolution; when the sizes
> differ the frames are scaled. A command-line render has no audio.

## Troubleshooting

| Symptom | Cause |
| --- | --- |
| A track previews in the editor but does nothing in the game | The asset was not transformed after the edit, or the binding's object path does not exist in the game's scene. |
| A track does nothing anywhere | The track, its binding or the clip is muted. |
| Nothing previews | Another row is solo. |
| A clip cannot be moved | Its row, binding or folder is locked. |
| The first frames of a shot smear | Raise the warm-up after cuts (`-cutWarmup`). |
| The command-line render is soft | The window is smaller than the job's resolution. |
