#include <SequencerPlugin/SequencerPluginPCH.h>

#include <AudioSystem/Components/AudioTriggerComponent.h>
#include <Core/WorldSerializer/WorldReader.h>
#include <Core/WorldSerializer/WorldWriter.h>
#include <Foundation/Reflection/ReflectionUtils.h>
#include <Foundation/Strings/TranslationLookup.h>
#include <GameEngine/Animation/Skeletal/SimpleAnimationComponent.h>
#include <RendererCore/Components/CameraComponent.h>
#include <RendererCore/Debug/DebugRenderer.h>
#include <RendererCore/RenderWorld/RenderWorld.h>
#include <SequencerPlugin/Components/SequencePlayerComponent.h>

// clang-format off
PL_IMPLEMENT_MESSAGE_TYPE(plMsgSequenceFinished);
PL_BEGIN_DYNAMIC_REFLECTED_TYPE(plMsgSequenceFinished, 1, plRTTIDefaultAllocator<plMsgSequenceFinished>)
PL_END_DYNAMIC_REFLECTED_TYPE;

PL_IMPLEMENT_MESSAGE_TYPE(plMsgSequenceEvent);
PL_BEGIN_DYNAMIC_REFLECTED_TYPE(plMsgSequenceEvent, 1, plRTTIDefaultAllocator<plMsgSequenceEvent>)
{
  PL_BEGIN_PROPERTIES
  {
    PL_ACCESSOR_PROPERTY("Event", GetEvent, SetEvent),
    PL_MEMBER_PROPERTY("Parameter", m_sParameter),
    PL_MEMBER_PROPERTY("Time", m_Time),
    PL_MEMBER_PROPERTY("Skipped", m_bSkipped),
  }
  PL_END_PROPERTIES;
}
PL_END_DYNAMIC_REFLECTED_TYPE;

PL_IMPLEMENT_MESSAGE_TYPE(plMsgSequenceSubtitle);
PL_BEGIN_DYNAMIC_REFLECTED_TYPE(plMsgSequenceSubtitle, 1, plRTTIDefaultAllocator<plMsgSequenceSubtitle>)
{
  PL_BEGIN_PROPERTIES
  {
    PL_MEMBER_PROPERTY("Show", m_bShow),
    PL_MEMBER_PROPERTY("Speaker", m_sSpeaker),
    PL_MEMBER_PROPERTY("Text", m_sText),
    PL_MEMBER_PROPERTY("TextKey", m_sTextKey),
    PL_MEMBER_PROPERTY("Duration", m_Duration),
  }
  PL_END_PROPERTIES;
}
PL_END_DYNAMIC_REFLECTED_TYPE;

PL_BEGIN_COMPONENT_TYPE(plSequencePlayerComponent, 3, plComponentMode::Static)
{
  PL_BEGIN_PROPERTIES
  {
    PL_ACCESSOR_PROPERTY("Sequence", GetSequenceFile, SetSequenceFile)->AddAttributes(new plAssetBrowserAttribute("CompatibleAsset_Sequence")),
    PL_MEMBER_PROPERTY("PlayOnStart", m_bPlayOnStart),
    PL_MEMBER_PROPERTY("Loop", m_bLoop),
    PL_MEMBER_PROPERTY("Speed", m_fSpeed)->AddAttributes(new plDefaultValueAttribute(1.0f)),
    PL_MEMBER_PROPERTY("ShowSubtitles", m_bShowSubtitles)->AddAttributes(new plDefaultValueAttribute(true)),
  }
  PL_END_PROPERTIES;
  PL_BEGIN_ATTRIBUTES
  {
    new plCategoryAttribute("Animation"),
  }
  PL_END_ATTRIBUTES;
  PL_BEGIN_MESSAGESENDERS
  {
    PL_MESSAGE_SENDER(m_SequenceFinishedMsgSender),
    PL_MESSAGE_SENDER(m_EventTrackMsgSender),
    PL_MESSAGE_SENDER(m_SequenceEventMsgSender),
    PL_MESSAGE_SENDER(m_SubtitleMsgSender),
  }
  PL_END_MESSAGESENDERS;
  PL_BEGIN_FUNCTIONS
  {
    PL_SCRIPT_FUNCTION_PROPERTY(Play),
    PL_SCRIPT_FUNCTION_PROPERTY(Pause),
    PL_SCRIPT_FUNCTION_PROPERTY(Stop),
    PL_SCRIPT_FUNCTION_PROPERTY(Skip),
  }
  PL_END_FUNCTIONS;
}
PL_END_COMPONENT_TYPE;
// clang-format on

namespace
{
  plUInt64 ToTicks(plTime time)
  {
    const double fTicks = time.GetSeconds() * (double)plSequenceTicksPerSecond;
    return fTicks <= 0.0 ? 0 : (plUInt64)(fTicks + 0.5);
  }

  plTime ToTime(plUInt64 uiTicks)
  {
    return plTime::MakeFromSeconds((double)uiTicks / (double)plSequenceTicksPerSecond);
  }

  plTransform BlendTransform(const plTransform& from, const plTransform& to, float fWeight)
  {
    plTransform blended;
    blended.m_vPosition = plMath::Lerp(from.m_vPosition, to.m_vPosition, fWeight);
    blended.m_qRotation = plQuat::MakeSlerp(from.m_qRotation, to.m_qRotation, fWeight);
    blended.m_vScale = to.m_vScale;
    return blended;
  }
} // namespace

plSequencePlayerComponent::plSequencePlayerComponent() = default;
plSequencePlayerComponent::~plSequencePlayerComponent() = default;

void plSequencePlayerComponent::SerializeComponent(plWorldWriter& inout_stream) const
{
  SUPER::SerializeComponent(inout_stream);
  auto& s = inout_stream.GetStream();

  s << m_hSequence;
  s << m_bPlayOnStart;
  s << m_bLoop;
  s << m_fSpeed;

  // version 3
  s << m_bShowSubtitles;
}

void plSequencePlayerComponent::DeserializeComponent(plWorldReader& inout_stream)
{
  SUPER::DeserializeComponent(inout_stream);
  const plUInt32 uiVersion = inout_stream.GetComponentTypeVersion(GetStaticRTTI());
  auto& s = inout_stream.GetStream();

  s >> m_hSequence;
  s >> m_bPlayOnStart;
  s >> m_bLoop;
  s >> m_fSpeed;

  if (uiVersion >= 3)
  {
    s >> m_bShowSubtitles;
  }
}

void plSequencePlayerComponent::OnSimulationStarted()
{
  SUPER::OnSimulationStarted();

  if (m_bPlayOnStart)
  {
    Play();
  }
}

void plSequencePlayerComponent::OnDeactivated()
{
  // a deactivated player must not leave sounds, shots or a borrowed camera behind
  if (m_bBindingsCreated)
  {
    StopAllRunningClips();
    RestoreCameras();
  }

  m_bPlaying = false;

  SUPER::OnDeactivated();
}

void plSequencePlayerComponent::SetSequenceFile(const char* szFile)
{
  plSequenceResourceHandle hResource;

  if (!plStringUtils::IsNullOrEmpty(szFile))
  {
    hResource = plResourceManager::LoadResource<plSequenceResource>(szFile);
  }

  SetSequence(hResource);
}

const char* plSequencePlayerComponent::GetSequenceFile() const
{
  if (!m_hSequence.IsValid())
    return "";

  return m_hSequence.GetResourceID();
}

void plSequencePlayerComponent::SetSequence(const plSequenceResourceHandle& hResource)
{
  if (m_hSequence == hResource)
    return;

  m_hSequence = hResource;

  // next Play resolves against the new sequence
  m_bBindingsCreated = false;
  m_pPlayingDesc.Clear();
}

void plSequencePlayerComponent::Play()
{
  if (!m_hSequence.IsValid())
    return;

  if (!m_bBindingsCreated)
  {
    CreateBindings();
  }

  // Only a fresh start takes the view from gameplay; resuming after a pause keeps what it had.
  if (!m_bDrivenByParent && m_PlaybackTime.IsZero() && !m_bPlaying)
  {
    CaptureGameplayCamera();
    m_bFireKeysAtStart = true;
  }

  m_bPlaying = true;
}

void plSequencePlayerComponent::Pause()
{
  m_bPlaying = false;
}

void plSequencePlayerComponent::Stop()
{
  m_bPlaying = false;
  m_PlaybackTime = plTime::MakeZero();
  m_bFireKeysAtStart = true;

  // stopping mid-cutscene must not leave a sound, animation or shot running
  StopAllRunningClips();
  RestoreCameras();
}

void plSequencePlayerComponent::SetPlaybackTime(plTime time)
{
  time = plMath::Max(time, plTime::MakeZero());

  if (!m_bBindingsCreated || m_pPlayingDesc == nullptr)
  {
    m_PlaybackTime = time;
    return;
  }

  AdvanceTo(plMath::Min(time, m_pPlayingDesc->GetDuration()), false);
}

void plSequencePlayerComponent::Skip()
{
  if (!m_bBindingsCreated)
    CreateBindings();

  if (m_pPlayingDesc == nullptr)
    return;

  // A skip is a seek to the end: keys marked "fire even if skipped" still fire, so a cutscene that
  // hands control back on its last key does so here too. The next Update then finishes normally.
  SetPlaybackTime(m_pPlayingDesc->GetDuration());
  m_bPlaying = true;
}

// ---- binding resolve -------------------------------------------------------

void plSequencePlayerComponent::CreateBindings()
{
  m_GoFloatBindings.Clear();
  m_ComponentFloatBindings.Clear();
  m_ColorBindings.Clear();
  m_EventBindings.Clear();
  m_pPlayingDesc.Clear();
  m_bBindingsCreated = true;

  if (!m_hSequence.IsValid())
    return;

  plResourceLock<plSequenceResource> pSequence(m_hSequence, plResourceAcquireMode::BlockTillLoaded);
  if (!pSequence || pSequence.GetAcquireResult() == plResourceAcquireResult::MissingFallback)
    return;

  // Copy the descriptor: bindings store pointers into it, and a resource reload mid-playback must
  // not invalidate them (same rationale as PropertyAnim's shared descriptor).
  m_pPlayingDesc = PL_DEFAULT_NEW(plSequenceResourceDescriptor);
  *m_pPlayingDesc = pSequence->GetDescriptor();

  plUInt32 uiResolved = 0;

  for (const plSequenceBindingDesc& bindingDesc : m_pPlayingDesc->m_Bindings)
  {
    for (const plSequenceTrackDesc& trackDesc : bindingDesc.m_Tracks)
    {
      const plRTTI* pComponentRtti = nullptr;
      if (!trackDesc.m_sComponentType.IsEmpty())
      {
        pComponentRtti = plRTTI::FindTypeByName(trackDesc.m_sComponentType);
        if (pComponentRtti == nullptr)
        {
          plLog::Warning("Sequence track: component type '{0}' is unknown.", trackDesc.m_sComponentType);
          continue;
        }
      }

      plHybridArray<plGameObject*, 8> targets;
      ResolveBindingTargets(bindingDesc.m_sObjectSearchSequence, pComponentRtti, targets);

      for (plGameObject* pTargetObject : targets)
      {
        if (pComponentRtti == nullptr)
        {
          CreateGameObjectBinding(&trackDesc, plGetStaticRTTI<plGameObject>(), pTargetObject, pTargetObject->GetHandle());
          ++uiResolved;
        }
        else
        {
          plComponent* pComp;
          if (pTargetObject->TryGetComponentOfBaseType(pComponentRtti, pComp))
          {
            if (trackDesc.m_Target == plPropertyAnimTarget::Color)
              CreateColorBinding(&trackDesc, pComp->GetDynamicRTTI(), pComp, pComp->GetHandle());
            else
              CreateComponentFloatBinding(&trackDesc, pComp->GetDynamicRTTI(), pComp, pComp->GetHandle());
            ++uiResolved;
          }
        }
      }

      if (targets.IsEmpty())
      {
        plLog::Warning("Sequence binding '{0}': object path '{1}' resolved to nothing.", bindingDesc.m_sName, bindingDesc.m_sObjectSearchSequence);
      }
    }
  }

  // clips and events resolve to their binding's object; the component that acts on a clip is looked
  // up when the clip actually fires, so an object gaining a trigger component later still works
  m_Clips.Clear();
  m_RunningClips.Clear();

  for (const plSequenceBindingDesc& bindingDesc : m_pPlayingDesc->m_Bindings)
  {
    if (bindingDesc.m_Clips.IsEmpty() && bindingDesc.m_Events.IsEmpty())
      continue;

    plHybridArray<plGameObject*, 8> targets;
    ResolveBindingTargets(bindingDesc.m_sObjectSearchSequence, nullptr, targets);

    if (targets.IsEmpty())
      continue;

    for (const plSequenceClipDesc& clipDesc : bindingDesc.m_Clips)
    {
      ClipBinding& binding = m_Clips.ExpandAndGetRef();
      binding.m_pClip = &clipDesc;
      binding.m_hObject = targets[0]->GetHandle();
    }

    if (!bindingDesc.m_Events.IsEmpty())
    {
      EventBinding& events = m_EventBindings.ExpandAndGetRef();
      events.m_pEvents = &bindingDesc.m_Events;
      events.m_hObject = targets[0]->GetHandle();
    }
  }

  // sequence-level clips are not attached to anything in the scene, so they play on the player's
  // own object - which is what lets a cutscene carry its own music and VO. A shot never plays on
  // this object: StartClip gives it an object of its own.
  for (const plSequenceClipDesc& clipDesc : m_pPlayingDesc->m_Clips)
  {
    ClipBinding& binding = m_Clips.ExpandAndGetRef();
    binding.m_pClip = &clipDesc;
    binding.m_hObject = GetOwner()->GetHandle();
  }

  ResolveCameraCuts();

  plLog::Debug("Sequence player: {0} track bindings, {1} camera cuts resolved.", uiResolved, m_CameraCuts.GetCount());
}

void plSequencePlayerComponent::ResolveCameraCuts()
{
  m_CameraCuts.Clear();
  m_iActiveCameraCut = -1;

  if (m_pPlayingDesc == nullptr)
    return;

  for (const plSequenceCameraCutDesc& cutDesc : m_pPlayingDesc->m_CameraCuts)
  {
    plHybridArray<plGameObject*, 8> targets;
    ResolveBindingTargets(cutDesc.m_sCameraObjectPath, plGetStaticRTTI<plCameraComponent>(), targets);

    bool bFound = false;
    for (plGameObject* pTarget : targets)
    {
      plCameraComponent* pCamera = nullptr;
      if (pTarget->TryGetComponentOfBaseType(pCamera))
      {
        CameraCutBinding& binding = m_CameraCuts.ExpandAndGetRef();
        binding.m_hCamera = pCamera->GetHandle();
        binding.m_uiStartTick = cutDesc.m_uiStartTick;
        binding.m_uiBlendInTicks = cutDesc.m_uiBlendInTicks;
        bFound = true;
        break;
      }
    }

    if (!bFound)
    {
      plLog::Warning("Sequence camera cut: '{0}' did not resolve to an object with a camera component.", cutDesc.m_sCameraObjectPath);
    }
  }

  m_CameraCuts.Sort([](const CameraCutBinding& lhs, const CameraCutBinding& rhs) -> bool { return lhs.m_uiStartTick < rhs.m_uiStartTick; });
}

void plSequencePlayerComponent::CaptureGameplayCamera()
{
  m_hGameplayCamera.Invalidate();

  if (m_pPlayingDesc == nullptr || m_CameraCuts.IsEmpty())
    return;

  const plCameraComponentManager* pManager = GetWorld()->GetComponentManager<plCameraComponentManager>();
  if (pManager == nullptr)
    return;

  // The camera the player is looking through: an active main-view camera that is not one of ours.
  for (auto it = pManager->GetComponents(); it.IsValid(); ++it)
  {
    const plCameraComponent* pCamera = &(*it);
    if (!pCamera->IsActiveAndInitialized() || pCamera->GetUsageHint() != plCameraUsageHint::MainView)
      continue;

    bool bOurs = false;
    for (const CameraCutBinding& cut : m_CameraCuts)
    {
      if (cut.m_hCamera == pCamera->GetHandle())
      {
        bOurs = true;
        break;
      }
    }

    if (bOurs)
      continue;

    m_hGameplayCamera = pCamera->GetHandle();
    m_GameplayCameraStart = pCamera->GetOwner()->GetGlobalTransform();
    break;
  }
}

// ---- playback ---------------------------------------------------------------

void plSequencePlayerComponent::Update()
{
  // A shot is driven by the sequence it belongs to, never by the clock.
  if (m_bDrivenByParent)
    return;

  if (!m_bPlaying || m_pPlayingDesc == nullptr)
  {
    DrawSubtitle(); // a paused line stays up
    return;
  }

  const plTime tStart = m_PlaybackTime;
  const plTime duration = m_pPlayingDesc->GetDuration();
  plTime tNew = m_PlaybackTime + GetWorld()->GetClock().GetTimeDiff() * (double)m_fSpeed;

  bool bFinished = false;
  if (tNew >= duration)
  {
    if (m_bLoop && duration.IsPositive())
    {
      // play out to the end, then carry on from the start: both halves are continuous playback
      AdvanceTo(duration, true);

      while (tNew >= duration)
      {
        tNew -= duration;
      }

      m_PlaybackTime = plTime::MakeZero();
      m_bFireKeysAtStart = true;
      AdvanceTo(tNew, true);
    }
    else
    {
      bFinished = true;
      AdvanceTo(duration, true);
    }
  }
  else
  {
    AdvanceTo(tNew, true);
  }

  PL_IGNORE_UNUSED(tStart);

  if (bFinished)
  {
    m_bPlaying = false;

    // anything still sounding would outlive the cutscene otherwise
    StopAllRunningClips();

    // hand the view back to whatever owned it before the cutscene
    RestoreCameras();

    m_PlaybackTime = plTime::MakeZero();
    m_bFireKeysAtStart = true;

    plMsgSequenceFinished msg;
    m_SequenceFinishedMsgSender.SendEventMessage(msg, this, GetOwner());
  }
  else
  {
    DrawSubtitle();
  }
}

void plSequencePlayerComponent::AdvanceTo(plTime newTime, bool bContinuous)
{
  if (m_pPlayingDesc == nullptr)
  {
    m_PlaybackTime = newTime;
    return;
  }

  FireEvents(m_PlaybackTime, newTime, bContinuous);
  m_PlaybackTime = newTime;

  Evaluate();
}

void plSequencePlayerComponent::Evaluate()
{
  ApplyAnimations(m_PlaybackTime);
  UpdateClips(m_PlaybackTime);

  // This sequence's cut first, then the shots: a shot with cameras of its own makes this sequence step
  // aside, and when both use the same camera the shot's promotion has to be the one that lands last.
  ApplyCameraCut(m_PlaybackTime);
  DriveShots(m_PlaybackTime);
  UpdateGameplayBlendOut(ToTicks(m_PlaybackTime));
}

void plSequencePlayerComponent::FireEvents(plTime startTime, plTime endTime, bool bContinuous)
{
  const bool bForward = endTime >= startTime;
  if (!bForward)
  {
    // backwards: nothing fires, but the start of the sequence is crossed again
    m_bFireKeysAtStart = endTime.IsZero();
    return;
  }

  const plUInt64 uiStart = ToTicks(startTime);
  const plUInt64 uiEnd = ToTicks(endTime);
  const bool bIncludeStart = m_bFireKeysAtStart && uiStart == 0;
  m_bFireKeysAtStart = false;

  auto inWindow = [&](plUInt64 uiTick)
  { return (uiTick > uiStart || (bIncludeStart && uiTick == 0)) && uiTick <= uiEnd; };

  auto fire = [&](const plSequenceEventDesc& e, plGameObject* pTarget)
  {
    if (!bContinuous && !e.m_bFireIfSkipped)
      return;

    plMsgSequenceEvent msg;
    msg.m_sEvent = e.m_sName;
    msg.m_sParameter = e.m_sParameter;
    msg.m_Time = ToTime(e.m_uiTick);
    msg.m_bSkipped = !bContinuous;

    // The generic message is what scripts listened for before events had parameters. It is still
    // sent so those keep working; new scripts handle plMsgSequenceEvent.
    plMsgGenericEvent generic;
    generic.m_sMessage = e.m_sName;

    if (pTarget == nullptr)
    {
      m_SequenceEventMsgSender.SendEventMessage(msg, this, GetOwner());
      m_EventTrackMsgSender.SendEventMessage(generic, this, GetOwner());
    }
    else
    {
      pTarget->SendEventMessage(msg, this);
      pTarget->SendEventMessage(generic, this);
    }
  };

  for (const plSequenceEventDesc& e : m_pPlayingDesc->m_Events)
  {
    if (inWindow(e.m_uiTick))
      fire(e, nullptr);
  }

  for (const EventBinding& binding : m_EventBindings)
  {
    plGameObject* pTarget = nullptr;
    if (!GetWorld()->TryGetObject(binding.m_hObject, pTarget))
      continue;

    for (const plSequenceEventDesc& e : *binding.m_pEvents)
    {
      if (inWindow(e.m_uiTick))
        fire(e, pTarget);
    }
  }
}

// ---- clips ------------------------------------------------------------------

void plSequencePlayerComponent::UpdateClips(plTime lookupTime)
{
  if (m_Clips.IsEmpty())
    return;

  const plUInt64 uiTick = ToTicks(lookupTime);

  for (plUInt32 i = 0; i < m_Clips.GetCount(); ++i)
  {
    const plSequenceClipDesc& clip = *m_Clips[i].m_pClip;

    const bool bShouldRun = uiTick >= clip.m_uiStartTick && uiTick < clip.GetEndTick();
    const bool bIsRunning = m_RunningClips.Contains(i);

    if (bShouldRun == bIsRunning)
      continue;

    if (bShouldRun)
    {
      StartClip(m_Clips[i]);
      m_RunningClips.PushBack(i);
    }
    else
    {
      StopClip(m_Clips[i]);
      m_RunningClips.RemoveAndCopy(i);
    }
  }
}

void plSequencePlayerComponent::StartClip(ClipBinding& ref_clip)
{
  const plSequenceClipDesc& clip = *ref_clip.m_pClip;

  plGameObject* pObject = nullptr;
  if (!GetWorld()->TryGetObject(ref_clip.m_hObject, pObject))
    return;

  auto playTrigger = [&](plStringView sPlay, plStringView sStop)
  {
    plAudioTriggerComponent* pTrigger = nullptr;
    if (!pObject->TryGetComponentOfBaseType(pTrigger))
    {
      // A cutscene should be able to play music, VO or a stinger without the level having been
      // prepared for it, so the trigger component is created on demand rather than required to
      // exist. Its audio proxy is created for it by plAudioSystemProxyDependentComponent.
      GetWorld()->GetOrCreateComponentManager<plAudioTriggerComponentManager>()->CreateComponent(pObject, pTrigger);

      if (pTrigger == nullptr)
      {
        plLog::Warning("Sequence clip: could not create an audio trigger to play '{0}'.", sPlay);
        return;
      }
    }

    // The clip names the trigger, so one component can serve every audio clip on this object
    // rather than needing one component per sound.
    if (!sPlay.IsEmpty())
      pTrigger->SetPlayTrigger(sPlay);

    if (!sStop.IsEmpty())
      pTrigger->SetStopTrigger(sStop);

    pTrigger->Play();
  };

  switch (clip.m_Kind)
  {
    case plSequenceClipKind::AudioTrigger:
      playTrigger(clip.m_sPayload, clip.m_sStopPayload);
      break;

    case plSequenceClipKind::AnimationClip:
    {
      if (clip.m_sPayload.IsEmpty())
        break;

      plSimpleAnimationComponent* pAnim = nullptr;
      if (!pObject->TryGetComponentOfBaseType(pAnim))
      {
        // Created on demand for the same reason the audio trigger is: a cutscene should not
        // require the level to have been prepared for it.
        GetWorld()->GetOrCreateComponentManager<plSimpleAnimationComponentManager>()->CreateComponent(pObject, pAnim);

        if (pAnim == nullptr)
        {
          plLog::Warning("Sequence clip: could not create an animation player for '{0}'.", clip.m_sPayload);
          break;
        }
      }

      pAnim->SetAnimationClipFile(clip.m_sPayload);
      pAnim->m_fSpeed = clip.m_fSpeed;
      // The clip's own length on the timeline is what decides when it stops, so the animation runs
      // once from the start rather than looping under it.
      pAnim->m_AnimationMode = plPropertyAnimMode::Once;
      pAnim->SetNormalizedPlaybackPosition(0.0f);
      pAnim->SetActiveFlag(true);
      break;
    }

    case plSequenceClipKind::SubSequence:
    {
      if (clip.m_sPayload.IsEmpty())
        break;

      // The check walks every player above this one, so a shot that contains its own grandparent
      // is caught as well as one that contains itself.
      if (IsInParentChain(clip.m_sPayload))
      {
        plLog::Error("Sequence shot: '{0}' already plays further up, so playing it here would recurse forever.", clip.m_sPayload);
        break;
      }

      // The shot gets an object of its own below the player's owner. Starting it on the owner - the
      // object sequence-level clips play on - would find this player instead of creating one.
      plGameObjectDesc desc;
      desc.m_hParent = GetOwner()->GetHandle();
      desc.m_sName.Assign("SequenceShot");

      plGameObject* pShotObject = nullptr;
      ref_clip.m_hShotObject = GetWorld()->CreateObject(desc, pShotObject);

      plSequencePlayerComponent* pShot = nullptr;
      ref_clip.m_hShotPlayer = GetWorld()->GetOrCreateComponentManager<plSequencePlayerComponentManager>()->CreateComponent(pShotObject, pShot);

      if (pShot == nullptr)
      {
        plLog::Warning("Sequence shot: could not create a player for '{0}'.", clip.m_sPayload);
        break;
      }

      pShot->m_hParentPlayer = GetHandle();
      pShot->m_bDrivenByParent = true;
      pShot->m_bShowSubtitles = m_bShowSubtitles;
      pShot->m_bLoop = false;
      pShot->SetSequenceFile(clip.m_sPayload);
      pShot->Play();
      break;
    }

    case plSequenceClipKind::DialogueLine:
    {
      if (!clip.m_sVoice.IsEmpty())
        playTrigger(clip.m_sVoice, {});

      // The text key wins when the project has a translation for it, else the fallback text.
      plStringView sText = clip.m_sText;
      if (!clip.m_sPayload.IsEmpty())
      {
        const plStringView sTranslated = plTranslationLookup::Translate(clip.m_sPayload, plHashingUtils::StringHash(clip.m_sPayload), plTranslationUsage::Default);
        if (!sTranslated.IsEmpty() && sTranslated != clip.m_sPayload.GetView())
          sText = sTranslated;
        else if (clip.m_sText.IsEmpty())
          sText = clip.m_sPayload;
      }

      m_pActiveLine = &clip;
      m_sActiveLineText = sText;

      plMsgSequenceSubtitle msg;
      msg.m_bShow = true;
      msg.m_sSpeaker = clip.m_sSpeaker;
      msg.m_sText = m_sActiveLineText;
      msg.m_sTextKey = clip.m_sPayload;
      msg.m_Duration = ToTime(clip.m_uiDurationTicks);
      m_SubtitleMsgSender.SendEventMessage(msg, this, GetOwner());
      break;
    }

    default:
      break;
  }
}

void plSequencePlayerComponent::StopClip(ClipBinding& ref_clip)
{
  const plSequenceClipDesc& clip = *ref_clip.m_pClip;

  // A shot is torn down even when the object its clip was bound to has gone.
  if (clip.m_Kind == plSequenceClipKind::SubSequence)
  {
    plSequencePlayerComponent* pShot = nullptr;
    if (GetWorld()->TryGetComponent(ref_clip.m_hShotPlayer, pShot))
    {
      pShot->Stop();
    }

    if (!ref_clip.m_hShotObject.IsInvalidated())
    {
      GetWorld()->DeleteObjectDelayed(ref_clip.m_hShotObject, false);
    }

    ref_clip.m_hShotObject.Invalidate();
    ref_clip.m_hShotPlayer.Invalidate();
    return;
  }

  if (clip.m_Kind == plSequenceClipKind::DialogueLine)
  {
    if (m_pActiveLine == &clip)
    {
      m_pActiveLine = nullptr;
      m_sActiveLineText.Clear();
    }

    plMsgSequenceSubtitle msg;
    msg.m_bShow = false;
    msg.m_sSpeaker = clip.m_sSpeaker;
    msg.m_sTextKey = clip.m_sPayload;
    m_SubtitleMsgSender.SendEventMessage(msg, this, GetOwner());
  }

  plGameObject* pObject = nullptr;
  if (!GetWorld()->TryGetObject(ref_clip.m_hObject, pObject))
    return;

  switch (clip.m_Kind)
  {
    case plSequenceClipKind::AudioTrigger:
    case plSequenceClipKind::DialogueLine:
    {
      if (clip.m_Kind == plSequenceClipKind::DialogueLine && clip.m_sVoice.IsEmpty())
        break;

      plAudioTriggerComponent* pTrigger = nullptr;
      if (pObject->TryGetComponentOfBaseType(pTrigger))
      {
        pTrigger->Stop();
      }
      break;
    }

    case plSequenceClipKind::AnimationClip:
    {
      // Deactivated rather than left at its last pose: the clip's length on the timeline is what
      // owns the animation's lifetime.
      plSimpleAnimationComponent* pAnim = nullptr;
      if (pObject->TryGetComponentOfBaseType(pAnim))
      {
        pAnim->SetActiveFlag(false);
      }
      break;
    }

    default:
      break;
  }
}

void plSequencePlayerComponent::StopAllRunningClips()
{
  for (plUInt32 uiIndex : m_RunningClips)
  {
    if (uiIndex < m_Clips.GetCount())
      StopClip(m_Clips[uiIndex]);
  }

  m_RunningClips.Clear();
}

// ---- shots ------------------------------------------------------------------

void plSequencePlayerComponent::DriveShots(plTime lookupTime)
{
  const plUInt64 uiTick = ToTicks(lookupTime);

  for (plUInt32 uiIndex : m_RunningClips)
  {
    ClipBinding& binding = m_Clips[uiIndex];
    if (binding.m_pClip->m_Kind != plSequenceClipKind::SubSequence)
      continue;

    plSequencePlayerComponent* pShot = nullptr;
    if (!GetWorld()->TryGetComponent(binding.m_hShotPlayer, pShot) || !pShot->m_bBindingsCreated || pShot->m_pPlayingDesc == nullptr)
      continue;

    // shot time = (time into the clip) x speed + trim
    const plUInt64 uiInto = uiTick > binding.m_pClip->m_uiStartTick ? uiTick - binding.m_pClip->m_uiStartTick : 0;
    const double fShotTicks = (double)uiInto * (double)binding.m_pClip->m_fSpeed + (double)binding.m_pClip->m_uiTrimStartTicks;
    const plTime shotTime = plMath::Min(ToTime((plUInt64)plMath::Max(0.0, fShotTicks)), pShot->m_pPlayingDesc->GetDuration());

    // Small forward steps are playback; anything else - a scrub, a loop, a jump - is a seek, so the
    // shot's own keys follow the same skip rules as the parent's.
    const plTime delta = shotTime - pShot->m_PlaybackTime;
    const bool bContinuous = delta >= plTime::MakeZero() && delta < plTime::MakeFromMilliseconds(250);

    pShot->AdvanceTo(shotTime, bContinuous);
    pShot->DrawSubtitle();
  }
}

bool plSequencePlayerComponent::IsShotHoldingView() const
{
  for (plUInt32 uiIndex : m_RunningClips)
  {
    const ClipBinding& binding = m_Clips[uiIndex];
    if (binding.m_pClip->m_Kind != plSequenceClipKind::SubSequence)
      continue;

    const plSequencePlayerComponent* pShot = nullptr;
    if (GetWorld()->TryGetComponent(binding.m_hShotPlayer, pShot) && pShot->HasCameraCuts())
      return true;
  }

  return false;
}

bool plSequencePlayerComponent::IsInParentChain(plStringView sSequence) const
{
  const plSequencePlayerComponent* pPlayer = this;

  while (pPlayer != nullptr)
  {
    if (pPlayer->m_hSequence.IsValid() && sSequence.IsEqual_NoCase(pPlayer->m_hSequence.GetResourceID()))
      return true;

    const plSequencePlayerComponent* pParent = nullptr;
    if (pPlayer->m_hParentPlayer.IsInvalidated() || !GetWorld()->TryGetComponent(pPlayer->m_hParentPlayer, pParent))
      break;

    pPlayer = pParent;
  }

  return false;
}

// ---- cameras ----------------------------------------------------------------

void plSequencePlayerComponent::ApplyCameraCut(plTime lookupTime)
{
  if (m_CameraCuts.IsEmpty())
    return;

  const plUInt64 uiTick = ToTicks(lookupTime);

  // While a shot with its own cameras runs, the shot owns the view: this sequence's cut steps aside
  // and takes the view back when the shot ends.
  if (IsShotHoldingView())
  {
    if (m_iActiveCameraCut >= 0)
    {
      EndCameraBlend();
      EndGameplayBlendOut();

      plCameraComponent* pPrev = nullptr;
      if (GetWorld()->TryGetComponent(m_CameraCuts[m_iActiveCameraCut].m_hCamera, pPrev))
      {
        if (const plInt32* pOriginal = m_RestoreCameraHints.GetValue(m_CameraCuts[m_iActiveCameraCut].m_hCamera))
          pPrev->SetUsageHint(static_cast<plCameraUsageHint::Enum>(*pOriginal));
      }

      m_iActiveCameraCut = -1;
    }
    return;
  }

  // the last cut that has started is the active one
  plInt32 iActive = -1;
  for (plUInt32 i = 0; i < m_CameraCuts.GetCount(); ++i)
  {
    if (m_CameraCuts[i].m_uiStartTick <= uiTick)
      iActive = (plInt32)i;
    else
      break;
  }

  if (iActive == m_iActiveCameraCut)
  {
    // The cut has not changed, but a blend in progress advances every frame.
    UpdateCameraBlend(uiTick);
    return;
  }

  const plInt32 iPrevious = m_iActiveCameraCut;

  // the blend out belongs to one cut; a different cut starts from its own pose
  EndGameplayBlendOut();

  // demote the outgoing camera before promoting the incoming one, or a frame could see two
  if (m_iActiveCameraCut >= 0 && m_iActiveCameraCut < (plInt32)m_CameraCuts.GetCount())
  {
    plCameraComponent* pPrev = nullptr;
    if (GetWorld()->TryGetComponent(m_CameraCuts[m_iActiveCameraCut].m_hCamera, pPrev))
    {
      plInt32* pOriginal = m_RestoreCameraHints.GetValue(m_CameraCuts[m_iActiveCameraCut].m_hCamera);
      if (pOriginal != nullptr)
        pPrev->SetUsageHint(static_cast<plCameraUsageHint::Enum>(*pOriginal));
    }
  }

  m_iActiveCameraCut = iActive;

  if (iActive < 0)
    return;

  plCameraComponent* pCamera = nullptr;
  if (!GetWorld()->TryGetComponent(m_CameraCuts[iActive].m_hCamera, pCamera))
    return;

  // The gameplay camera steps down while the sequence holds the view, so the two never compete
  // for it. RestoreCameras gives it back.
  plCameraComponent* pGameplay = nullptr;
  if (GetWorld()->TryGetComponent(m_hGameplayCamera, pGameplay) && !m_RestoreCameraHints.Contains(m_hGameplayCamera))
  {
    m_RestoreCameraHints.Insert(m_hGameplayCamera, (plInt32)pGameplay->GetUsageHint());
    pGameplay->SetUsageHint(plCameraUsageHint::None);
  }

  if (!m_RestoreCameraHints.Contains(m_CameraCuts[iActive].m_hCamera))
    m_RestoreCameraHints.Insert(m_CameraCuts[iActive].m_hCamera, (plInt32)pCamera->GetUsageHint());

  pCamera->SetUsageHint(plCameraUsageHint::MainView);

  // A blend needs the pose the shot is coming FROM, which only exists at the moment of the switch -
  // the outgoing camera may itself be animated, so it has to be sampled now, not looked up later.
  EndCameraBlend();

  plGameObject* pIncoming = pCamera->GetOwner();

  if (m_CameraCuts[iActive].m_uiBlendInTicks > 0 && iPrevious >= 0)
  {
    plCameraComponent* pPrevCamera = nullptr;

    if (GetWorld()->TryGetComponent(m_CameraCuts[iPrevious].m_hCamera, pPrevCamera) && pIncoming != nullptr)
    {
      m_hBlendingCamera = pIncoming->GetHandle();
      m_BlendCameraRestore = pIncoming->GetGlobalTransform();
      m_BlendFromTransform = pPrevCamera->GetOwner()->GetGlobalTransform();
      m_uiBlendStartTick = m_CameraCuts[iActive].m_uiStartTick;
      m_uiBlendTicks = m_CameraCuts[iActive].m_uiBlendInTicks;
      m_BlendCurve = plSequenceBlendCurve::EaseInOut;
      m_bBlendActive = true;
    }
  }
  else if (iPrevious < 0 && iActive == 0 && m_pPlayingDesc != nullptr && m_pPlayingDesc->m_uiGameplayBlendInTicks > 0 &&
           uiTick < m_CameraCuts[0].m_uiStartTick + m_pPlayingDesc->m_uiGameplayBlendInTicks && !m_hGameplayCamera.IsInvalidated() &&
           pIncoming != nullptr)
  {
    // The first cut eases in from where the player's camera was when the cutscene started. Only
    // inside the blend window: a cut taking the view back from a shot later on must not replay it.
    m_hBlendingCamera = pIncoming->GetHandle();
    m_BlendCameraRestore = pIncoming->GetGlobalTransform();
    m_BlendFromTransform = m_GameplayCameraStart;
    m_uiBlendStartTick = m_CameraCuts[iActive].m_uiStartTick;
    m_uiBlendTicks = m_pPlayingDesc->m_uiGameplayBlendInTicks;
    m_BlendCurve = m_pPlayingDesc->m_GameplayBlendCurve;
    m_bBlendActive = true;
  }

  UpdateCameraBlend(uiTick);
}

void plSequencePlayerComponent::UpdateCameraBlend(plUInt64 uiTick)
{
  if (!m_bBlendActive)
    return;

  plGameObject* pCameraObject = nullptr;
  if (!GetWorld()->TryGetObject(m_hBlendingCamera, pCameraObject))
  {
    m_bBlendActive = false;
    return;
  }

  const plUInt64 uiElapsed = uiTick > m_uiBlendStartTick ? uiTick - m_uiBlendStartTick : 0;

  if (uiElapsed >= m_uiBlendTicks)
  {
    EndCameraBlend();
    return;
  }

  const float fLerp = (float)((double)uiElapsed / (double)m_uiBlendTicks);
  const float fWeight = plSequenceBlendCurve::Apply(m_BlendCurve, fLerp);

  pCameraObject->SetGlobalTransform(BlendTransform(m_BlendFromTransform, m_BlendCameraRestore, fWeight));
}

void plSequencePlayerComponent::EndCameraBlend()
{
  if (!m_bBlendActive)
    return;

  m_bBlendActive = false;

  // Put the camera back where it was authored: the blend drove the object, and leaving it at the
  // last blended pose would silently move a level camera.
  plGameObject* pCameraObject = nullptr;
  if (GetWorld()->TryGetObject(m_hBlendingCamera, pCameraObject))
  {
    pCameraObject->SetGlobalTransform(m_BlendCameraRestore);
  }

  m_hBlendingCamera.Invalidate();
}

void plSequencePlayerComponent::UpdateGameplayBlendOut(plUInt64 uiTick)
{
  if (m_pPlayingDesc == nullptr || m_bLoop || m_bDrivenByParent)
    return;

  const plUInt64 uiBlendTicks = m_pPlayingDesc->m_uiGameplayBlendOutTicks;
  const plUInt64 uiDuration = m_pPlayingDesc->m_uiDurationTicks;

  plCameraComponent* pGameplay = nullptr;
  if (uiBlendTicks == 0 || m_iActiveCameraCut < 0 || !GetWorld()->TryGetComponent(m_hGameplayCamera, pGameplay))
  {
    EndGameplayBlendOut();
    return;
  }

  const plUInt64 uiWindowStart = uiDuration > uiBlendTicks ? uiDuration - uiBlendTicks : 0;
  if (uiTick < uiWindowStart)
  {
    // scrubbed back out of the window
    EndGameplayBlendOut();
    return;
  }

  plCameraComponent* pCut = nullptr;
  if (!GetWorld()->TryGetComponent(m_CameraCuts[m_iActiveCameraCut].m_hCamera, pCut))
    return;

  if (m_iBlendOutCut != m_iActiveCameraCut)
  {
    // a cut-to-cut blend still running into this camera finishes first, so its pose is final
    EndCameraBlend();
    EndGameplayBlendOut();

    m_iBlendOutCut = m_iActiveCameraCut;
    m_hBlendOutCamera = pCut->GetOwner()->GetHandle();
    m_BlendOutRestore = pCut->GetOwner()->GetGlobalTransform();
    m_BlendOutFrom = m_BlendOutRestore;
  }

  // Towards the live pose: the player may have moved since the cutscene started, and the blend has
  // to land where the gameplay camera is now, not where it was.
  const float fLerp = (float)((double)(uiTick - uiWindowStart) / (double)plMath::Max<plUInt64>(1, uiBlendTicks));
  const float fWeight = plSequenceBlendCurve::Apply(m_pPlayingDesc->m_GameplayBlendCurve, fLerp);

  pCut->GetOwner()->SetGlobalTransform(BlendTransform(m_BlendOutFrom, pGameplay->GetOwner()->GetGlobalTransform(), fWeight));
}

void plSequencePlayerComponent::EndGameplayBlendOut()
{
  if (m_iBlendOutCut < 0)
    return;

  plGameObject* pCameraObject = nullptr;
  if (GetWorld()->TryGetObject(m_hBlendOutCamera, pCameraObject))
  {
    pCameraObject->SetGlobalTransform(m_BlendOutRestore);
  }

  m_hBlendOutCamera.Invalidate();
  m_iBlendOutCut = -1;
}

void plSequencePlayerComponent::RestoreCameras()
{
  // before the hints, so a camera stopped mid-blend goes back to its authored pose
  EndCameraBlend();
  EndGameplayBlendOut();

  for (auto it = m_RestoreCameraHints.GetIterator(); it.IsValid(); ++it)
  {
    plCameraComponent* pCamera = nullptr;
    if (GetWorld()->TryGetComponent(it.Key(), pCamera))
    {
      pCamera->SetUsageHint(static_cast<plCameraUsageHint::Enum>(it.Value()));
    }
  }

  m_RestoreCameraHints.Clear();
  m_iActiveCameraCut = -1;
}

// ---- subtitles --------------------------------------------------------------

void plSequencePlayerComponent::DrawSubtitle()
{
  if (!m_bShowSubtitles || m_pActiveLine == nullptr || m_sActiveLineText.IsEmpty())
    return;

  // Info text collects until the next frame is extracted; queue the line once per render frame, or
  // extra world updates in a frame stack copies of it on screen.
  if (m_uiSubtitleFrame == plRenderWorld::GetFrameCounter())
    return;

  m_uiSubtitleFrame = plRenderWorld::GetFrameCounter();

  plStringBuilder sLine;
  if (m_pActiveLine->m_sSpeaker.IsEmpty())
    sLine = m_sActiveLineText;
  else
    sLine.Set(m_pActiveLine->m_sSpeaker, ": ", m_sActiveLineText);

  plDebugRenderer::DrawInfoText(plDebugRendererContext(GetWorld()), plDebugTextPlacement::BottomCenter, "Subtitles", plFmt("{}", sLine), plColor::White);
}

// ---- binding resolve helpers --------------------------------------------------

void plSequencePlayerComponent::ResolveBindingTargets(plStringView sObjectPath, const plRTTI* pComponentRtti, plHybridArray<plGameObject*, 8>& out_targets)
{
  out_targets.Clear();

  // a shot resolves exactly as the sequence it belongs to
  plSequencePlayerComponent* pParent = nullptr;
  if (!m_hParentPlayer.IsInvalidated() && GetWorld()->TryGetComponent(m_hParentPlayer, pParent))
  {
    pParent->ResolveBindingTargets(sObjectPath, pComponentRtti, out_targets);
    return;
  }

  // explicit root wins
  plGameObject* pRoot = nullptr;
  if (!m_hBindingRoot.IsInvalidated() && GetWorld()->TryGetObject(m_hBindingRoot, pRoot))
  {
    pRoot->SearchForChildrenByNameSequence(sObjectPath, pComponentRtti, out_targets);
    return;
  }

  // then below the owner
  GetOwner()->SearchForChildrenByNameSequence(sObjectPath, pComponentRtti, out_targets);
  if (!out_targets.IsEmpty())
    return;

  // else the world's top-level objects: paths were authored against the scene root, so the first
  // segment names a top-level object and the rest resolves below it
  plStringView sFirst = sObjectPath;
  plStringView sRest;
  if (const char* szSep = sObjectPath.FindSubString("/"))
  {
    sFirst = plStringView(sObjectPath.GetStartPointer(), szSep);
    sRest = plStringView(szSep + 1, sObjectPath.GetEndPointer());
  }

  for (auto it = GetWorld()->GetObjects(); it.IsValid(); ++it)
  {
    plGameObject* pObject = &(*it);
    if (pObject->GetParent() != nullptr)
      continue;
    if (pObject->GetName() != sFirst)
      continue;

    if (sRest.IsEmpty())
    {
      if (pComponentRtti != nullptr)
      {
        plComponent* pComp;
        if (!pObject->TryGetComponentOfBaseType(pComponentRtti, pComp))
          continue;
      }
      out_targets.PushBack(pObject);
    }
    else
    {
      pObject->SearchForChildrenByNameSequence(sRest, pComponentRtti, out_targets);
    }
  }
}

void plSequencePlayerComponent::CreateGameObjectBinding(const plSequenceTrackDesc* pTrack, const plRTTI* pRtti, void* pObject, const plGameObjectHandle& hGameObject)
{
  if (pTrack->m_Target < plPropertyAnimTarget::Number || pTrack->m_Target > plPropertyAnimTarget::RotationZ)
    return;

  // Every rejection below drops a track the author can see in the timeline, so each one says why.
  // Silently binding nothing is how "the camera does not move" turns into a hunt with no evidence.
  const plAbstractProperty* pAbstract = pRtti->FindPropertyByName(pTrack->m_sPropertyPath);
  if (pAbstract == nullptr || pAbstract->GetCategory() != plPropertyCategory::Member)
  {
    plLog::Warning("Sequence player: '{0}' has no member property '{1}', so that track does nothing.", pRtti->GetTypeName(),
      pTrack->m_sPropertyPath);
    return;
  }

  auto pMember = static_cast<const plAbstractMemberProperty*>(pAbstract);
  const plRTTI* pPropRtti = pMember->GetSpecificType();

  if (pTrack->m_Target == plPropertyAnimTarget::Number)
  {
    if (pPropRtti != plGetStaticRTTI<float>() && pPropRtti != plGetStaticRTTI<bool>())
    {
      plLog::Warning("Sequence player: '{0}' is a {1}, which a number track cannot drive.", pTrack->m_sPropertyPath,
        pPropRtti->GetTypeName());
      return;
    }
  }
  else if (pTrack->m_Target >= plPropertyAnimTarget::RotationX && pTrack->m_Target <= plPropertyAnimTarget::RotationZ)
  {
    if (pPropRtti != plGetStaticRTTI<plQuat>())
    {
      plLog::Warning("Sequence player: rotation track targets '{0}', which is a {1} rather than a quaternion.",
        pTrack->m_sPropertyPath, pPropRtti->GetTypeName());
      return;
    }
  }
  else
  {
    if (pPropRtti != plGetStaticRTTI<plVec2>() && pPropRtti != plGetStaticRTTI<plVec3>() && pPropRtti != plGetStaticRTTI<plVec4>())
    {
      plLog::Warning("Sequence player: vector track targets '{0}', which is a {1} rather than a vector.", pTrack->m_sPropertyPath,
        pPropRtti->GetTypeName());
      return;
    }
  }

  GameObjectBinding* pBinding = nullptr;
  for (auto& b : m_GoFloatBindings)
  {
    if (b.m_hObject == hGameObject && b.m_pMemberProperty == pMember && b.m_pObject == pObject)
    {
      pBinding = &b;
      break;
    }
  }

  if (pBinding == nullptr)
  {
    pBinding = &m_GoFloatBindings.ExpandAndGetRef();
  }

  pBinding->m_hObject = hGameObject;
  pBinding->m_pObject = pObject;
  pBinding->m_pMemberProperty = pMember;

  if (pTrack->m_Target >= plPropertyAnimTarget::VectorX && pTrack->m_Target <= plPropertyAnimTarget::VectorW)
    pBinding->m_pTracks[(int)pTrack->m_Target - (int)plPropertyAnimTarget::VectorX] = pTrack;
  else if (pTrack->m_Target >= plPropertyAnimTarget::RotationX && pTrack->m_Target <= plPropertyAnimTarget::RotationZ)
    pBinding->m_pTracks[(int)pTrack->m_Target - (int)plPropertyAnimTarget::RotationX] = pTrack;
  else
    pBinding->m_pTracks[0] = pTrack;
}

void plSequencePlayerComponent::CreateComponentFloatBinding(const plSequenceTrackDesc* pTrack, const plRTTI* pRtti, void* pObject, const plComponentHandle& hComponent)
{
  if (pTrack->m_Target < plPropertyAnimTarget::Number || pTrack->m_Target > plPropertyAnimTarget::VectorW)
    return;

  const plAbstractProperty* pAbstract = pRtti->FindPropertyByName(pTrack->m_sPropertyPath);
  if (pAbstract == nullptr || pAbstract->GetCategory() != plPropertyCategory::Member)
    return;

  auto pMember = static_cast<const plAbstractMemberProperty*>(pAbstract);
  const plRTTI* pPropRtti = pMember->GetSpecificType();

  if (pTrack->m_Target == plPropertyAnimTarget::Number)
  {
    if (pPropRtti != plGetStaticRTTI<float>() && pPropRtti != plGetStaticRTTI<double>() && pPropRtti != plGetStaticRTTI<bool>() &&
        pPropRtti != plGetStaticRTTI<plInt64>() && pPropRtti != plGetStaticRTTI<plInt32>() && pPropRtti != plGetStaticRTTI<plInt16>() &&
        pPropRtti != plGetStaticRTTI<plInt8>() && pPropRtti != plGetStaticRTTI<plUInt64>() && pPropRtti != plGetStaticRTTI<plUInt32>() &&
        pPropRtti != plGetStaticRTTI<plUInt16>() && pPropRtti != plGetStaticRTTI<plUInt8>() && pPropRtti != plGetStaticRTTI<plAngle>() &&
        pPropRtti != plGetStaticRTTI<plTime>())
      return;
  }
  else
  {
    if (pPropRtti != plGetStaticRTTI<plVec2>() && pPropRtti != plGetStaticRTTI<plVec3>() && pPropRtti != plGetStaticRTTI<plVec4>())
      return;
  }

  ComponentFloatBinding* pBinding = nullptr;
  for (auto& b : m_ComponentFloatBindings)
  {
    if (b.m_hComponent == hComponent && b.m_pMemberProperty == pMember && b.m_pObject == pObject)
    {
      pBinding = &b;
      break;
    }
  }

  if (pBinding == nullptr)
  {
    pBinding = &m_ComponentFloatBindings.ExpandAndGetRef();
  }

  pBinding->m_hComponent = hComponent;
  pBinding->m_pObject = pObject;
  pBinding->m_pMemberProperty = pMember;

  if (pTrack->m_Target >= plPropertyAnimTarget::VectorX && pTrack->m_Target <= plPropertyAnimTarget::VectorW)
    pBinding->m_pTracks[(int)pTrack->m_Target - (int)plPropertyAnimTarget::VectorX] = pTrack;
  else
    pBinding->m_pTracks[0] = pTrack;
}

void plSequencePlayerComponent::CreateColorBinding(const plSequenceTrackDesc* pTrack, const plRTTI* pRtti, void* pObject, const plComponentHandle& hComponent)
{
  const plAbstractProperty* pAbstract = pRtti->FindPropertyByName(pTrack->m_sPropertyPath);
  if (pAbstract == nullptr || pAbstract->GetCategory() != plPropertyCategory::Member)
    return;

  auto pMember = static_cast<const plAbstractMemberProperty*>(pAbstract);
  const plRTTI* pPropRtti = pMember->GetSpecificType();

  if (pPropRtti != plGetStaticRTTI<plColor>() && pPropRtti != plGetStaticRTTI<plColorGammaUB>())
    return;

  ColorBinding& binding = m_ColorBindings.ExpandAndGetRef();
  binding.m_hComponent = hComponent;
  binding.m_pObject = pObject;
  binding.m_pMemberProperty = pMember;
  binding.m_pTrack = pTrack;
}

// ---- evaluation ------------------------------------------------------------

void plSequencePlayerComponent::ApplyAnimations(plTime lookupTime)
{
  for (plUInt32 i = 0; i < m_ComponentFloatBindings.GetCount();)
  {
    auto& binding = m_ComponentFloatBindings[i];

    plComponent* pComp;
    if (!GetWorld()->TryGetComponent(binding.m_hComponent, pComp))
    {
      m_ComponentFloatBindings.RemoveAtAndSwap(i);
      continue;
    }

    binding.m_pObject = pComp;
    ApplyFloatAnimation(binding, lookupTime);
    ++i;
  }

  for (plUInt32 i = 0; i < m_ColorBindings.GetCount();)
  {
    auto& binding = m_ColorBindings[i];

    plComponent* pComp;
    if (!GetWorld()->TryGetComponent(binding.m_hComponent, pComp))
    {
      m_ColorBindings.RemoveAtAndSwap(i);
      continue;
    }

    binding.m_pObject = pComp;
    ApplyColorAnimation(binding, lookupTime);
    ++i;
  }

  for (plUInt32 i = 0; i < m_GoFloatBindings.GetCount();)
  {
    auto& binding = m_GoFloatBindings[i];

    plGameObject* pObj;
    if (!GetWorld()->TryGetObject(binding.m_hObject, pObj))
    {
      m_GoFloatBindings.RemoveAtAndSwap(i);
      continue;
    }

    binding.m_pObject = pObj;
    ApplyFloatAnimation(binding, lookupTime);
    ++i;
  }
}

void plSequencePlayerComponent::ApplySingleFloatAnimation(const FloatBinding& binding, plTime lookupTime)
{
  const plRTTI* pRtti = binding.m_pMemberProperty->GetSpecificType();

  double fFinalValue = 0;
  {
    const plCurve1D& curve = binding.m_pTracks[0]->m_FloatCurve;

    if (curve.IsEmpty())
      return;

    fFinalValue = curve.Evaluate(lookupTime.GetSeconds());
  }

  if (pRtti == plGetStaticRTTI<bool>())
  {
    auto pTyped = static_cast<const plTypedMemberProperty<bool>*>(binding.m_pMemberProperty);
    pTyped->SetValue(binding.m_pObject, fFinalValue > 0.99);
    return;
  }
  else if (pRtti == plGetStaticRTTI<plAngle>())
  {
    auto pTyped = static_cast<const plTypedMemberProperty<plAngle>*>(binding.m_pMemberProperty);
    pTyped->SetValue(binding.m_pObject, plAngle::MakeFromDegree((float)fFinalValue));
    return;
  }
  else if (pRtti == plGetStaticRTTI<plTime>())
  {
    auto pTyped = static_cast<const plTypedMemberProperty<plTime>*>(binding.m_pMemberProperty);
    pTyped->SetValue(binding.m_pObject, plTime::MakeFromSeconds(fFinalValue));
    return;
  }

  // this handles float, double, all int types, etc.
  plVariant value = fFinalValue;
  if (pRtti->GetVariantType() != plVariantType::Invalid && value.CanConvertTo(pRtti->GetVariantType()))
  {
    plReflectionUtils::SetMemberPropertyValue(binding.m_pMemberProperty, binding.m_pObject, value);
  }
}

void plSequencePlayerComponent::ApplyFloatAnimation(const FloatBinding& binding, plTime lookupTime)
{
  if (binding.m_pTracks[0] != nullptr && binding.m_pTracks[0]->m_Target == plPropertyAnimTarget::Number)
  {
    ApplySingleFloatAnimation(binding, lookupTime);
    return;
  }

  const plRTTI* pRtti = binding.m_pMemberProperty->GetSpecificType();

  float fCurValue[4] = {0, 0, 0, 0};

  if (pRtti == plGetStaticRTTI<plVec2>())
  {
    auto pTyped = static_cast<const plTypedMemberProperty<plVec2>*>(binding.m_pMemberProperty);
    const plVec2 value = pTyped->GetValue(binding.m_pObject);
    fCurValue[0] = value.x;
    fCurValue[1] = value.y;
  }
  else if (pRtti == plGetStaticRTTI<plVec3>())
  {
    auto pTyped = static_cast<const plTypedMemberProperty<plVec3>*>(binding.m_pMemberProperty);
    const plVec3 value = pTyped->GetValue(binding.m_pObject);
    fCurValue[0] = value.x;
    fCurValue[1] = value.y;
    fCurValue[2] = value.z;
  }
  else if (pRtti == plGetStaticRTTI<plVec4>())
  {
    auto pTyped = static_cast<const plTypedMemberProperty<plVec4>*>(binding.m_pMemberProperty);
    const plVec4 value = pTyped->GetValue(binding.m_pObject);
    fCurValue[0] = value.x;
    fCurValue[1] = value.y;
    fCurValue[2] = value.z;
    fCurValue[3] = value.w;
  }
  else if (pRtti == plGetStaticRTTI<plQuat>())
  {
    auto pTyped = static_cast<const plTypedMemberProperty<plQuat>*>(binding.m_pMemberProperty);
    const plQuat value = pTyped->GetValue(binding.m_pObject);

    plAngle euler[3];
    value.GetAsEulerAngles(euler[0], euler[1], euler[2]);
    fCurValue[0] = euler[0].GetDegree();
    fCurValue[1] = euler[1].GetDegree();
    fCurValue[2] = euler[2].GetDegree();
  }

  for (plUInt32 i = 0; i < 4; ++i)
  {
    if (binding.m_pTracks[i] != nullptr)
    {
      const plCurve1D& curve = binding.m_pTracks[i]->m_FloatCurve;

      if (!curve.IsEmpty())
      {
        fCurValue[i] = (float)curve.Evaluate(lookupTime.GetSeconds());
      }
    }
  }

  if (pRtti == plGetStaticRTTI<plVec2>())
  {
    auto pTyped = static_cast<const plTypedMemberProperty<plVec2>*>(binding.m_pMemberProperty);
    pTyped->SetValue(binding.m_pObject, plVec2(fCurValue[0], fCurValue[1]));
  }
  else if (pRtti == plGetStaticRTTI<plVec3>())
  {
    auto pTyped = static_cast<const plTypedMemberProperty<plVec3>*>(binding.m_pMemberProperty);
    pTyped->SetValue(binding.m_pObject, plVec3(fCurValue[0], fCurValue[1], fCurValue[2]));
  }
  else if (pRtti == plGetStaticRTTI<plVec4>())
  {
    auto pTyped = static_cast<const plTypedMemberProperty<plVec4>*>(binding.m_pMemberProperty);
    pTyped->SetValue(binding.m_pObject, plVec4(fCurValue[0], fCurValue[1], fCurValue[2], fCurValue[3]));
  }
  else if (pRtti == plGetStaticRTTI<plQuat>())
  {
    auto pTyped = static_cast<const plTypedMemberProperty<plQuat>*>(binding.m_pMemberProperty);

    plQuat rot = plQuat::MakeFromEulerAngles(
      plAngle::MakeFromDegree(fCurValue[0]), plAngle::MakeFromDegree(fCurValue[1]), plAngle::MakeFromDegree(fCurValue[2]));
    pTyped->SetValue(binding.m_pObject, rot);
  }
}

void plSequencePlayerComponent::ApplyColorAnimation(const ColorBinding& binding, plTime lookupTime)
{
  const plRTTI* pRtti = binding.m_pMemberProperty->GetSpecificType();

  if (pRtti == plGetStaticRTTI<plColorGammaUB>())
  {
    plColorGammaUB gamma;
    float fIntensity;
    binding.m_pTrack->m_ColorGradient.Evaluate(lookupTime.AsFloatInSeconds(), gamma, fIntensity);
    binding.m_pMemberProperty->SetValuePtr(binding.m_pObject, &gamma);
    return;
  }

  if (pRtti == plGetStaticRTTI<plColor>())
  {
    plColorGammaUB gamma;
    float fIntensity;
    binding.m_pTrack->m_ColorGradient.Evaluate(lookupTime.AsFloatInSeconds(), gamma, fIntensity);

    plColor finalColor = gamma;
    finalColor.ScaleRGB(fIntensity);
    binding.m_pMemberProperty->SetValuePtr(binding.m_pObject, &finalColor);
    return;
  }
}

PL_STATICLINK_FILE(SequencerPlugin, SequencerPlugin_Components_Implementation_SequencePlayerComponent);
