#pragma once

#include <Core/ResourceManager/Resource.h>
#include <Foundation/Time/Time.h>
#include <Foundation/Tracks/ColorGradient.h>
#include <Foundation/Tracks/Curve1D.h>
#include <Foundation/Tracks/EventTrack.h>
#include <GameEngine/Animation/PropertyAnimResource.h>
#include <SequencerPlugin/SequencerPluginDLL.h>

using plSequenceResourceHandle = plTypedResourceHandle<class plSequenceResource>;

/// \brief Fixed tick rate sequence timelines are stored at. Same rate PropertyAnim uses, so frame
/// rates of 24/25/30/60/90/120 fps all map to whole tick counts.
inline constexpr plUInt32 plSequenceTicksPerSecond = 4800;

/// \brief One compiled track: a property on the bound object (or one of its components), driven by
/// a float curve or a color gradient depending on the target.
struct PL_SEQUENCER_DLL plSequenceTrackDesc
{
  plString m_sComponentType; ///< Empty to animate game object properties (position etc.)
  plString m_sPropertyPath;
  plEnum<plPropertyAnimTarget> m_Target;

  plCurve1D m_FloatCurve;        ///< Used for all targets except Color.
  plColorGradient m_ColorGradient; ///< Used for the Color target.
};

/// \brief What a clip does when the playhead is inside it.
struct PL_SEQUENCER_DLL plSequenceClipKind
{
  using StorageType = plUInt8;

  enum Enum
  {
    AudioTrigger,  ///< fires an audio trigger by name on the bound object's plAudioTriggerComponent
    AnimationClip, ///< plays a skeletal animation on the bound object
    SubSequence,   ///< plays another sequence asset, driven by this sequence's clock
    DialogueLine,  ///< a spoken line: optional voice trigger plus a subtitle
    Activation,    ///< the bound object is active while the playhead is inside a clip of this kind, inactive otherwise

    Count,
    Default = AudioTrigger,
  };
};

PL_DECLARE_REFLECTABLE_TYPE(PL_SEQUENCER_DLL, plSequenceClipKind);

/// \brief A span on a clip track: something that starts, runs for a while, and stops.
///
/// The payload is deliberately a string rather than a typed reference, because what it names
/// depends on the kind - an audio trigger name, an animation clip asset, a nested sequence, the
/// text key of a dialogue line.
struct PL_SEQUENCER_DLL plSequenceClipDesc
{
  plEnum<plSequenceClipKind> m_Kind;
  plString m_sPayload;    ///< trigger name / asset reference / text key, per kind
  plString m_sStopPayload; ///< audio only: explicit stop trigger, empty to stop the play trigger
  plUInt64 m_uiStartTick = 0;
  plUInt64 m_uiDurationTicks = 0;
  float m_fSpeed = 1.0f;
  plUInt64 m_uiBlendInTicks = 0;
  plUInt64 m_uiBlendOutTicks = 0;

  // Version 6 additions, appended so the members above keep their layout.
  plUInt64 m_uiTrimStartTicks = 0; ///< sub-sequence: where in the child the clip starts playing
  plString m_sSpeaker;             ///< dialogue: who speaks the line
  plString m_sText;                ///< dialogue: fallback text, shown when the text key has no translation
  plString m_sVoice;               ///< dialogue: audio trigger of the voice line, may be empty

  // Version 7 additions.
  bool m_bLoop = false;          ///< animation: the animation repeats under the clip instead of stopping on its last frame
  bool m_bHoldLastFrame = false; ///< animation: after the clip ends its last pose stays until the next animation clip starts

  plUInt64 GetEndTick() const { return m_uiStartTick + m_uiDurationTicks; }
};

/// \brief One key on an event track: a name, an optional parameter and the tick it fires at.
///
/// The editor stores an event key as one string, which is also what this parses:
/// `Name`, `Name:Parameter`, and a leading `!` for keys that fire even when a seek jumps over them.
struct PL_SEQUENCER_DLL plSequenceEventDesc
{
  plHashedString m_sName;
  plString m_sParameter;
  plUInt64 m_uiTick = 0;
  bool m_bFireIfSkipped = false;

  /// \brief Splits the editor's event string into name, parameter and the fire-if-skipped flag.
  static void ParseEventString(plStringView sEvent, plStringBuilder& out_sName, plStringBuilder& out_sParameter, bool& out_bFireIfSkipped);

  /// \brief The inverse of ParseEventString.
  static void MakeEventString(plStringView sName, plStringView sParameter, bool bFireIfSkipped, plStringBuilder& out_sEvent);
};

/// \brief How a blend between two camera poses eases.
struct PL_SEQUENCER_DLL plSequenceBlendCurve
{
  using StorageType = plUInt8;

  enum Enum
  {
    Linear,
    EaseInOut,
    EaseOut,

    Default = EaseInOut,
  };

  /// \brief Maps a 0..1 blend fraction through the curve.
  static float Apply(Enum curve, float fLerp);
};

PL_DECLARE_REFLECTABLE_TYPE(PL_SEQUENCER_DLL, plSequenceBlendCurve);

/// \brief How a camera cut takes over from the shot before it.
struct PL_SEQUENCER_DLL plSequenceTransitionType
{
  using StorageType = plUInt8;

  enum Enum
  {
    Cut,         ///< the picture changes at once
    CameraBlend, ///< the incoming camera moves from the outgoing camera's pose to its own
    Dissolve,    ///< the outgoing picture fades into the incoming one
    DipToColor,  ///< the outgoing picture fades to a colour, then the incoming one fades in; centred on the cut
    Wipe,        ///< an edge sweeps across the screen, the incoming picture behind it
    Push,        ///< the incoming picture slides in and pushes the outgoing one out

    Default = Cut,
  };

  /// The transitions that mix the outgoing picture with the incoming one, which needs a second render.
  static bool NeedsOutgoingPicture(Enum type) { return type == Dissolve || type == Wipe || type == Push; }
};

PL_DECLARE_REFLECTABLE_TYPE(PL_SEQUENCER_DLL, plSequenceTransitionType);

/// \brief Which way a wipe's edge or a push travels across the screen.
struct PL_SEQUENCER_DLL plSequenceTransitionDirection
{
  using StorageType = plUInt8;

  enum Enum
  {
    Left,  ///< towards the left edge: the incoming picture enters from the right
    Right, ///< towards the right edge
    Up,    ///< towards the top edge
    Down,  ///< towards the bottom edge

    Default = Left,
  };
};

PL_DECLARE_REFLECTABLE_TYPE(PL_SEQUENCER_DLL, plSequenceTransitionDirection);

/// \brief One compiled binding: a scene object (found by named-object search from the player's
/// root) and the tracks and clips that drive it.
struct PL_SEQUENCER_DLL plSequenceBindingDesc
{
  plString m_sName;                 ///< Display name, kept for diagnostics.
  plString m_sObjectSearchSequence; ///< Sequence of named objects to search for the target.

  plDynamicArray<plSequenceTrackDesc> m_Tracks;
  plDynamicArray<plSequenceClipDesc> m_Clips; ///< sorted by start tick

  /// Events sent to the bound object itself, so the object's own script handles them. Sorted by tick.
  plDynamicArray<plSequenceEventDesc> m_Events;

  // Version 7 additions.

  /// Not empty for a spawnable binding: the prefab the player creates when the sequence starts and removes when it
  /// stops. The created object takes the first name of the search sequence, so the binding's tracks and clips find it.
  plString m_sSpawnPrefab;
  plVec3 m_vSpawnPosition = plVec3::MakeZero(); ///< local to the player's owner
  plQuat m_qSpawnRotation = plQuat::MakeIdentity();
};

/// \brief What a sequence-level track drives. These tracks belong to no scene object.
struct PL_SEQUENCER_DLL plSequenceGlobalTrackKind
{
  using StorageType = plUInt8;

  enum Enum
  {
    Fade,            ///< screen fade: the curve is the amount (0 clear, 1 fully covered), in the track's colour
    TimeDilation,    ///< world clock speed: 1 is normal, 0.5 half speed. The sequence itself keeps its own pace.
    ConsoleVariable, ///< a numeric cvar, named by the track, set to the curve's value and restored when playback stops

    Default = Fade,
  };
};

PL_DECLARE_REFLECTABLE_TYPE(PL_SEQUENCER_DLL, plSequenceGlobalTrackKind);

/// \brief One compiled sequence-level track.
struct PL_SEQUENCER_DLL plSequenceGlobalTrackDesc
{
  plEnum<plSequenceGlobalTrackKind> m_Kind;
  plString m_sName; ///< console variable: the cvar's name
  plCurve1D m_Curve;
  plColor m_Color = plColor::Black; ///< fade: the colour faded to
};

/// \brief One camera cut: from this tick until the next cut (or the end), this camera is the view.
struct PL_SEQUENCER_DLL plSequenceCameraCutDesc
{
  plString m_sCameraObjectPath; ///< Named-object search path of the camera object.
  plUInt64 m_uiStartTick = 0;

  /// How long the transition into this cut takes. Zero is a hard cut, which is the default - a transition is a
  /// deliberate choice, not something a cut should acquire by accident. A dip is centred on the start tick; every
  /// other transition starts there.
  plUInt64 m_uiBlendInTicks = 0;

  // Version 8 additions. Older resources load with a camera blend when the cut had a blend length, else a cut.

  plEnum<plSequenceTransitionType> m_Transition;
  plEnum<plSequenceBlendCurve> m_TransitionEase;
  plEnum<plSequenceTransitionDirection> m_TransitionDirection;
  plColor m_TransitionColor = plColor::Black; ///< the colour of a dip
  float m_fTransitionSoftness = 0.1f;          ///< a wipe's soft edge, as a fraction of the screen
};

/// \brief The compiled, runtime-consumable form of a Sequence asset.
struct PL_SEQUENCER_DLL plSequenceResourceDescriptor
{
  plUInt16 m_uiFramesPerSecond = 30; ///< Display / snapping rate. Storage is always ticks.
  plUInt64 m_uiDurationTicks = 5 * plSequenceTicksPerSecond;

  plDynamicArray<plSequenceBindingDesc> m_Bindings;

  /// Clips not attached to any scene object - music, VO, stingers, dialogue. They play on the
  /// player component's own object, so a cutscene can carry audio the level knows nothing about.
  plDynamicArray<plSequenceClipDesc> m_Clips;

  plDynamicArray<plSequenceCameraCutDesc> m_CameraCuts; ///< sorted by start tick

  /// Sequence-level events, sent from the player's own object. Sorted by tick. Resources older than
  /// version 6 stored a plEventTrack; Load converts it into these.
  plDynamicArray<plSequenceEventDesc> m_Events;

  /// Blend from the camera that was the main view when playback started into the first cut.
  plUInt64 m_uiGameplayBlendInTicks = 0;

  /// Blend from the last cut back to that camera's live pose, over the end of the sequence.
  plUInt64 m_uiGameplayBlendOutTicks = 0;
  plEnum<plSequenceBlendCurve> m_GameplayBlendCurve;

  /// Fade, time dilation and console variable tracks. Version 7.
  plDynamicArray<plSequenceGlobalTrackDesc> m_GlobalTracks;

  plTime GetDuration() const { return plTime::MakeFromSeconds((double)m_uiDurationTicks / (double)plSequenceTicksPerSecond); }

  void Save(plStreamWriter& inout_stream) const;
  plResult Load(plStreamReader& inout_stream);
};

/// \brief Loadable resource for Sequence assets, played back by plSequencePlayerComponent.
class PL_SEQUENCER_DLL plSequenceResource : public plResource
{
  PL_ADD_DYNAMIC_REFLECTION(plSequenceResource, plResource);
  PL_RESOURCE_DECLARE_COMMON_CODE(plSequenceResource);
  PL_RESOURCE_DECLARE_CREATEABLE(plSequenceResource, plSequenceResourceDescriptor);

public:
  plSequenceResource();

  const plSequenceResourceDescriptor& GetDescriptor() const { return m_Descriptor; }

private:
  virtual plResourceLoadDesc UnloadData(Unload WhatToUnload) override;
  virtual plResourceLoadDesc UpdateContent(plStreamReader* pStream) override;
  virtual void UpdateMemoryUsage(MemoryUsage& out_memoryUsage) override;

  plSequenceResourceDescriptor m_Descriptor;
};
