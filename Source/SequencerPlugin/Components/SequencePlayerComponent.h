#pragma once

#include <Core/Messages/CommonMessages.h>
#include <Core/Messages/EventMessage.h>
#include <Core/World/Component.h>
#include <Core/World/World.h>
#include <Foundation/Types/UniquePtr.h>
#include <SequencerPlugin/Playback/SequenceAnimPoser.h>
#include <SequencerPlugin/Resources/SequenceResource.h>
#include <SequencerPlugin/SequencerPluginDLL.h>

class plCameraComponent;

class plCVar;

/// \brief Sent by plSequencePlayerComponent when playback reaches the end of the sequence
/// (not sent when looping). The script hook for "resume gameplay after the cutscene".
///
/// With a gameplay blend-out the end of the sequence is the end of that blend, so this arrives once
/// the view is back on the gameplay camera.
struct PL_SEQUENCER_DLL plMsgSequenceFinished : public plEventMessage
{
  PL_DECLARE_MESSAGE_TYPE(plMsgSequenceFinished, plEventMessage);
};

/// \brief Sent when the playhead passes an event key.
///
/// Keys on the sequence's own Events lane are sent from the player's object. Keys on a binding's
/// Events lane are sent to that bound object, so a door's own script can open it on "Open".
struct PL_SEQUENCER_DLL plMsgSequenceEvent : public plEventMessage
{
  PL_DECLARE_MESSAGE_TYPE(plMsgSequenceEvent, plEventMessage);

  plHashedString m_sEvent;
  plString m_sParameter; ///< empty when the key has none
  plTime m_Time;         ///< sequence time of the key

  /// True when the key was jumped over by a seek or a skip and fired only because it is marked
  /// "fire even if skipped".
  bool m_bSkipped = false;

  const char* GetEvent() const { return m_sEvent.GetData(); }
  void SetEvent(const char* szEvent) { m_sEvent.Assign(szEvent); }
};

/// \brief Sent when a dialogue line starts and when it ends.
///
/// The player draws these itself unless its Show Subtitles option is off; a game with its own
/// subtitle UI turns that off and draws from this message instead.
struct PL_SEQUENCER_DLL plMsgSequenceSubtitle : public plEventMessage
{
  PL_DECLARE_MESSAGE_TYPE(plMsgSequenceSubtitle, plEventMessage);

  bool m_bShow = true;  ///< false when the line ends
  plString m_sSpeaker;
  plString m_sText;     ///< already translated, or the fallback text
  plString m_sTextKey;  ///< the line's text key, for UIs that translate themselves
  plTime m_Duration;    ///< how long the line stays up
};

/// \brief Sent whenever a fade track changes how much of the screen is covered.
///
/// The player draws the fade itself unless its Draw Fade option is off; a game with its own screen fade turns that
/// off and fades from this message instead.
struct PL_SEQUENCER_DLL plMsgSequenceFade : public plEventMessage
{
  PL_DECLARE_MESSAGE_TYPE(plMsgSequenceFade, plEventMessage);

  plColor m_Color = plColor::Black;
  float m_fAmount = 0.0f; ///< 0 is clear, 1 is fully covered
};

/// \brief Points one of a sequence's bindings at a different object than the one it was authored against.
///
/// This is how one sequence is reused on different actors: the binding keeps its tracks and clips and only its
/// target changes.
struct PL_SEQUENCER_DLL plSequenceBindingOverride
{
  plString m_sBinding;    ///< the binding's name, as the Sequencer's outliner shows it
  plString m_sObjectPath; ///< named-object path, resolved like an authored binding path
};

PL_DECLARE_REFLECTABLE_TYPE(PL_SEQUENCER_DLL, plSequenceBindingOverride);

using plSequencePlayerComponentManager =plComponentManagerSimple<class plSequencePlayerComponent, plComponentUpdateType::WhenSimulating>;

/// \brief Plays a Sequence asset at runtime: resolves the sequence's bindings to live scene
/// objects and drives their properties from the compiled tracks every frame.
///
/// Binding object paths are resolved when playback starts: below the explicit binding root if one
/// was set (from code), else below the owner object, else against the whole world's top-level
/// objects - which matches paths authored against the scene root in the editor. A shot (a
/// sub-sequence) resolves its paths the same way its parent does.
class PL_SEQUENCER_DLL plSequencePlayerComponent : public plComponent
{
  PL_DECLARE_COMPONENT_TYPE(plSequencePlayerComponent, plComponent, plSequencePlayerComponentManager);

  //////////////////////////////////////////////////////////////////////////
  // plComponent

public:
  virtual void SerializeComponent(plWorldWriter& inout_stream) const override;
  virtual void DeserializeComponent(plWorldReader& inout_stream) override;

protected:
  virtual void OnSimulationStarted() override;
  virtual void OnDeactivated() override;

  //////////////////////////////////////////////////////////////////////////
  // plSequencePlayerComponent

public:
  plSequencePlayerComponent();
  ~plSequencePlayerComponent();

  void SetSequenceFile(const char* szFile); // [ property ]
  const char* GetSequenceFile() const;      // [ property ]

  void SetSequence(const plSequenceResourceHandle& hResource);
  PL_ALWAYS_INLINE const plSequenceResourceHandle& GetSequence() const { return m_hSequence; }

  /// \brief Optional explicit object below which binding paths resolve. Code-only for now;
  /// unset means "owner, then world top-level".
  void SetBindingRoot(const plGameObjectHandle& hObject) { m_hBindingRoot = hObject; }

  bool m_bPlayOnStart = false; // [ property ]
  bool m_bLoop = false;        // [ property ]
  float m_fSpeed = 1.0f;       // [ property ]

  /// Draw dialogue lines at the bottom of the view. Off for games that draw their own subtitles
  /// from plMsgSequenceSubtitle.
  bool m_bShowSubtitles = true; // [ property ]

  /// Draw fade tracks over the view. Off for games that fade the screen themselves from plMsgSequenceFade.
  bool m_bDrawFade = true; // [ property ]

  /// Bindings pointed at other objects than the sequence was authored against. Read when playback starts.
  plDynamicArray<plSequenceBindingOverride> m_BindingOverrides; // [ property ]

  /// \brief Points a binding at an object by handle. Wins over m_BindingOverrides. An invalid handle removes it.
  /// Takes effect the next time playback starts from a stopped player.
  void SetBindingOverride(plStringView sBinding, const plGameObjectHandle& hObject);

  /// \brief The same by named-object path, for scripts. An empty path removes the override.
  void SetBindingOverridePath(plStringView sBinding, plStringView sObjectPath); // [ scriptable ]

  void Play();  // [ scriptable ]
  void Pause(); // [ scriptable ]
  void Stop();  // [ scriptable ]

  /// \brief Plays only the part of the sequence between two times, starting at \a start. Looping repeats that part.
  /// A negative speed plays it from \a end back to \a start.
  void PlayRange(plTime start, plTime end); // [ scriptable ]

  /// \brief Goes back to playing the whole sequence. Does not move the playhead.
  void ClearRange(); // [ scriptable ]

  bool IsPlaying() const { return m_bPlaying; } // [ scriptable ]
  plTime GetPlaybackTime() const { return m_PlaybackTime; } // [ scriptable ]

  /// \brief Length of the sequence, zero while it is not loaded.
  plTime GetDuration() const; // [ scriptable ]

  void SetSpeed(float fSpeed) { m_fSpeed = fSpeed; } // [ scriptable ]
  float GetSpeed() const { return m_fSpeed; }        // [ scriptable ]

  /// \brief How much of the screen the fade tracks cover right now, and in which colour.
  float GetFadeAmount() const { return m_fFadeAmount; }
  const plColor& GetFadeColor() const { return m_FadeColor; }

  /// \brief Seeks. Event keys between the old and the new time do not fire, except the ones marked
  /// "fire even if skipped" when seeking forwards - which is what lets a skipped cutscene still hand
  /// control back.
  void SetPlaybackTime(plTime time); // [ scriptable ]

  /// \brief Seeks to the end, as a "skip cutscene" button would.
  void Skip(); // [ scriptable ]

protected:
  void Update();

  // ---- cached property bindings (PropertyAnim pattern) ---------------------
  // Pointers reference m_pPlayingDesc, a copy taken when playback starts, so a resource reload
  // mid-playback cannot invalidate them.
  struct Binding
  {
    const plAbstractMemberProperty* m_pMemberProperty = nullptr;
    mutable void* m_pObject = nullptr; // refreshed each frame, objects/components relocate
  };

  struct FloatBinding : public Binding
  {
    const plSequenceTrackDesc* m_pTracks[4] = {nullptr, nullptr, nullptr, nullptr};
  };

  struct ComponentFloatBinding : public FloatBinding
  {
    plComponentHandle m_hComponent;
  };

  struct GameObjectBinding : public FloatBinding
  {
    plGameObjectHandle m_hObject;
  };

  struct ColorBinding : public Binding
  {
    plComponentHandle m_hComponent;
    const plSequenceTrackDesc* m_pTrack = nullptr;
  };

  struct ClipBinding
  {
    const plSequenceClipDesc* m_pClip = nullptr;
    plGameObjectHandle m_hObject; ///< the binding's object, which carries the trigger component

    /// Sub-sequence clips only: the object the shot's player lives on while the clip runs. A child
    /// of the player's owner, never the owner itself, so a shot can never find this player.
    plGameObjectHandle m_hShotObject;
    plComponentHandle m_hShotPlayer;
  };

  /// The events of one binding and the object they are sent to.
  struct EventBinding
  {
    const plDynamicArray<plSequenceEventDesc>* m_pEvents = nullptr;
    plGameObjectHandle m_hObject;
  };

  void CreateBindings();
  void ResolveBindingTargets(plStringView sObjectPath, const plRTTI* pComponentRtti, plHybridArray<plGameObject*, 8>& out_targets);
  void CreateGameObjectBinding(const plSequenceTrackDesc* pTrack, const plRTTI* pRtti, void* pObject, const plGameObjectHandle& hGameObject);
  void CreateComponentFloatBinding(const plSequenceTrackDesc* pTrack, const plRTTI* pRtti, void* pObject, const plComponentHandle& hComponent);
  void CreateColorBinding(const plSequenceTrackDesc* pTrack, const plRTTI* pRtti, void* pObject, const plComponentHandle& hComponent);
  void ApplyAnimations(plTime lookupTime);

  /// \brief Moves the playhead to \a newTime and applies everything at that time.
  ///
  /// \a bContinuous is true for normal playback (every event key passed fires) and false for a seek
  /// (only keys marked "fire even if skipped" fire, and only forwards).
  void AdvanceTo(plTime newTime, bool bContinuous);

  /// \brief Applies tracks, cuts, clips and blends at the current playback time.
  void Evaluate();

  /// Camera cuts are applied by promoting the cut camera's usage hint to MainView, which is how
  /// game states pick their camera - so nothing else has to know a cutscene is running. The
  /// previous hint of every camera we touch is restored when playback stops.
  void ResolveCameraCuts();
  void ApplyCameraCut(plTime lookupTime);
  void RestoreCameras();

  /// Clips are edge-triggered: entering one starts it, leaving one stops it. Seeking and looping
  /// both move the playhead discontinuously, so this compares the set of clips active now against
  /// the set active last frame rather than assuming the playhead advanced smoothly.
  void UpdateClips(plTime lookupTime);
  void StartClip(ClipBinding& ref_clip);
  void StopClip(ClipBinding& ref_clip);
  void StopAllRunningClips();
  void ApplyFloatAnimation(const FloatBinding& binding, plTime lookupTime);
  void ApplySingleFloatAnimation(const FloatBinding& binding, plTime lookupTime);
  void ApplyColorAnimation(const ColorBinding& binding, plTime lookupTime);

  /// \brief Sends the event keys in (startTime, endTime]. See AdvanceTo for \a bContinuous.
  void FireEvents(plTime startTime, plTime endTime, bool bContinuous);

  /// \brief Keeps every running shot at the time the clip maps the playhead to.
  void DriveShots(plTime lookupTime);

  /// \brief Whether a running shot has camera cuts of its own, in which case it owns the view.
  bool IsShotHoldingView() const;

  /// \brief True when this player, or any player above it, plays \a sSequence - starting it as a
  /// shot would then recurse forever.
  bool IsInParentChain(plStringView sSequence) const;

  bool HasCameraCuts() const { return !m_CameraCuts.IsEmpty(); }

  /// \brief The camera that was the main view when playback started, and its pose then.
  void CaptureGameplayCamera();

  /// \brief Eases the last cut's camera towards the gameplay camera over the end of the sequence.
  void UpdateGameplayBlendOut(plUInt64 uiTick);
  void EndGameplayBlendOut();

  void DrawSubtitle();

  // ---- animation clips, activation, spawnables, sequence-level tracks --------

  /// One object's animation clips. The player poses the object itself from the playhead, so the pose is right for
  /// any frame however the playhead got there.
  struct AnimTarget
  {
    plGameObjectHandle m_hObject;
    plHybridArray<const plSequenceClipDesc*, 4> m_Clips;
    plHybridArray<plAnimationClipResourceHandle, 4> m_hClips; ///< parallel to m_Clips
    plSequenceAnimPoser m_Poser;
  };

  /// One object whose active flag the sequence owns, and the flag it had before.
  struct ActivationTarget
  {
    plGameObjectHandle m_hObject;
    plHybridArray<const plSequenceClipDesc*, 4> m_Clips;
    bool m_bOriginalActive = true;
  };

  /// A console variable a track drives, and the value to put back.
  struct CVarState
  {
    const plSequenceGlobalTrackDesc* m_pTrack = nullptr;
    plCVar* m_pCVar = nullptr;
    double m_fOriginal = 0.0;
  };

  /// \brief Resolves a binding to its objects, honouring overrides. A shot asks the sequence it belongs to.
  void ResolveBinding(const plSequenceBindingDesc& binding, const plRTTI* pComponentRtti, plHybridArray<plGameObject*, 8>& out_targets);

  /// \brief Creates the prefab of every spawnable binding, below the owner of the outermost player.
  void SpawnBindings();

  /// \brief Registers the animation and activation clips among \a clips, which all act on \a pObject.
  void AddPosedAndActivatedClips(const plDynamicArray<plSequenceClipDesc>& clips, plGameObject* pObject);

  void UpdateAnimationPoses(plUInt64 uiTick);
  void UpdateActivation(plUInt64 uiTick);
  void ApplyGlobalTracks(plTime lookupTime);
  void DrawFade();

  /// \brief Undoes everything the sequence changed outside its own tracks: poses it took over, active flags, the
  /// clock speed, console variables, the fade, and the objects it spawned.
  void RestoreWorldState();

  plTime GetRangeStart() const;
  plTime GetRangeEnd() const;

  plEventMessageSender<plMsgSequenceFinished> m_SequenceFinishedMsgSender; // [ event ]
  plEventMessageSender<plMsgGenericEvent> m_EventTrackMsgSender;          // [ event ]
  plEventMessageSender<plMsgSequenceEvent> m_SequenceEventMsgSender;      // [ event ]
  plEventMessageSender<plMsgSequenceSubtitle> m_SubtitleMsgSender;        // [ event ]

  plSequenceResourceHandle m_hSequence;
  plGameObjectHandle m_hBindingRoot;
  plTime m_PlaybackTime;
  bool m_bPlaying = false;
  bool m_bBindingsCreated = false;

  /// The first evaluation after Play from the start also fires keys sitting exactly on tick 0,
  /// which the half-open (start, end] window would otherwise skip.
  bool m_bFireKeysAtStart = true;

  struct CameraCutBinding
  {
    plComponentHandle m_hCamera;
    plUInt64 m_uiStartTick = 0;
    plUInt64 m_uiBlendInTicks = 0;
    plUInt32 m_uiDescIndex = 0;                     ///< the cut in the compiled cut list
    plEnum<plSequenceTransitionType> m_Transition; ///< only a camera blend moves the camera
  };

  plUniquePtr<plSequenceResourceDescriptor> m_pPlayingDesc;
  plHybridArray<GameObjectBinding, 4> m_GoFloatBindings;
  plHybridArray<ComponentFloatBinding, 4> m_ComponentFloatBindings;
  plHybridArray<ColorBinding, 4> m_ColorBindings;

  plHybridArray<ClipBinding, 4> m_Clips;
  plHybridArray<plUInt32, 4> m_RunningClips; ///< indices into m_Clips that are currently playing

  plHybridArray<EventBinding, 4> m_EventBindings;

  plHybridArray<CameraCutBinding, 4> m_CameraCuts;
  plHashTable<plComponentHandle, plInt32> m_RestoreCameraHints; ///< original usage hints, by camera
  plInt32 m_iActiveCameraCut = -1;

  /// Drives the incoming camera from the outgoing pose during a blend window.
  void UpdateCameraBlend(plUInt64 uiTick);
  void EndCameraBlend();

  /// The authored global transform of the camera currently being blended into, cached when the
  /// blend starts and put back when it ends - the blend drives the object, so without this the
  /// camera would keep whatever pose the last blended frame left it in.
  plGameObjectHandle m_hBlendingCamera;
  plTransform m_BlendCameraRestore;
  plTransform m_BlendFromTransform; ///< where the outgoing camera was when the blend began
  plUInt64 m_uiBlendStartTick = 0;
  plUInt64 m_uiBlendTicks = 0;
  plEnum<plSequenceBlendCurve> m_BlendCurve;
  bool m_bBlendActive = false;

  /// The camera that was the main view when playback started. Demoted while the sequence plays and
  /// restored with the other hints, so the view is never shared between it and a cut.
  plComponentHandle m_hGameplayCamera;
  plTransform m_GameplayCameraStart;

  plGameObjectHandle m_hBlendOutCamera; ///< the cut camera being eased back to gameplay
  plTransform m_BlendOutRestore;        ///< its authored pose
  plTransform m_BlendOutFrom;           ///< its pose when the blend out started
  plInt32 m_iBlendOutCut = -1;

  /// Set on a shot's player: the player that drives it. A driven player never advances on its own.
  plComponentHandle m_hParentPlayer;
  bool m_bDrivenByParent = false;

  /// The dialogue line currently up, if any.
  const plSequenceClipDesc* m_pActiveLine = nullptr;
  plString m_sActiveLineText;
  plUInt64 m_uiSubtitleFrame = plMath::MaxValue<plUInt64>(); ///< render frame the line was last queued for

  plDynamicArray<plUniquePtr<AnimTarget>> m_AnimTargets;
  plHybridArray<ActivationTarget, 2> m_ActivationTargets;
  plHybridArray<CVarState, 2> m_CVars;
  plHybridArray<plGameObjectHandle, 2> m_SpawnedObjects;
  plHashTable<plString, plGameObjectHandle> m_HandleOverrides;

  plTime m_RangeStart;
  plTime m_RangeEnd; ///< zero plays to the end of the sequence

  float m_fFadeAmount = 0.0f;
  plColor m_FadeColor = plColor::Black;

  double m_fOriginalClockSpeed = 1.0;
  bool m_bClockSpeedTaken = false;

  /// The next Play starts the sequence rather than resuming it: it captures the gameplay camera and fires keys on
  /// the first tick.
  bool m_bFreshStart = true;

  plEventMessageSender<plMsgSequenceFade> m_FadeMsgSender; // [ event ]

  // ---- camera cut transitions (0.7.0) ----

  /// Dips, dissolves, wipes and pushes at the playhead. A dip covers the view through the fade cover; the others
  /// show the outgoing camera's picture over the view.
  void ApplyTransitions(plUInt64 uiTick);

  /// The fade cover shows the stronger of the fade tracks and a dip, and reports changes to it.
  void UpdateFadeCover(float fDip, const plColor& dipColor);

  /// The camera of the cut at an index of the compiled cut list, nullptr if it found none.
  const plCameraComponent* FindCutCamera(plInt32 iDescIndex) const;

  plUniquePtr<class plSequenceTransitionCompositor> m_pTransitionCompositor; ///< created with the first picture transition
  float m_fTrackFade = 0.0f;                                                  ///< what the fade tracks alone cover
  plColor m_TrackFadeColor = plColor::Black;
};
