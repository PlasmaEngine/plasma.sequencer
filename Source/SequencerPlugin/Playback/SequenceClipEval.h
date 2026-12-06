#pragma once

#include <SequencerPlugin/Resources/SequenceResource.h>
#include <SequencerPlugin/SequencerPluginDLL.h>

/// \brief One animation clip's contribution to a pose at a point in time.
struct PL_SEQUENCER_DLL plSequenceAnimSample
{
  plUInt32 m_uiClip = 0;       ///< index into the clip list that was evaluated
  float m_fWeight = 0.0f;      ///< 0..1, the samples of one evaluation sum to at most 1
  double m_fLocalSeconds = 0.0; ///< how far into the animation the clip is, speed and trim applied
};

/// \brief The time maths of clips, kept free of the world so the player, the editor preview and the tests share it.
struct PL_SEQUENCER_DLL plSequenceClipEval
{
  /// \brief Which animation clips of one object contribute at \a uiTick, and how much.
  ///
  /// \a clips are the clips of one binding, in any order; other kinds are ignored. A clip contributes while the
  /// playhead is inside it. Its weight ramps over its blend in and blend out. Where two clips overlap and the later
  /// one has no blend in of its own, the overlap is the cross-fade. A clip that holds its last frame keeps
  /// contributing after its end until the next animation clip starts. Weights are scaled down to sum to 1 when they
  /// exceed it; a sum below 1 leaves the remainder to the rest pose.
  static void ComputeAnimationSamples(plArrayPtr<const plSequenceClipDesc* const> clips, plUInt64 uiTick, plHybridArray<plSequenceAnimSample, 4>& out_samples);

  /// \brief Maps time into an animation to the 0..1 position the pose generator samples at.
  ///
  /// A looping clip wraps, any other clamps to the last frame.
  static float NormalizedPosition(const plSequenceClipDesc& clip, double fLocalSeconds, plTime animationDuration);

  /// \brief Whether an activation clip covers \a uiTick. False when \a clips has no activation clip at all, which
  /// \a out_bHasActivation reports, so the caller can leave such objects alone.
  static bool IsActiveAt(plArrayPtr<const plSequenceClipDesc* const> clips, plUInt64 uiTick, bool& out_bHasActivation);

  /// \brief Where the sample at index \a uiSample of \a uiSamplesPerFrame sits inside one output frame.
  ///
  /// The samples are spread evenly over the shutter, the part of the frame the virtual shutter is open for
  /// (0.5 is a 180 degree shutter). The first sample is on the frame's own tick.
  static plUInt64 SubFrameOffset(plUInt64 uiTicksPerFrame, plUInt32 uiSample, plUInt32 uiSamplesPerFrame, float fShutter);
};
