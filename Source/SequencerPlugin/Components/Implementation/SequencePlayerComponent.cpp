#include <SequencerPlugin/SequencerPluginPCH.h>

#include <AudioSystem/Components/AudioTriggerComponent.h>
#include <Core/Prefabs/PrefabResource.h>
#include <Core/WorldSerializer/WorldReader.h>
#include <Core/WorldSerializer/WorldWriter.h>
#include <Foundation/Configuration/CVar.h>
#include <Foundation/Math/Rect.h>
#include <Foundation/Reflection/ReflectionUtils.h>
#include <Foundation/Strings/TranslationLookup.h>
#include <RendererCore/Components/CameraComponent.h>
#include <RendererCore/Debug/DebugRenderer.h>
#include <RendererCore/RenderWorld/RenderWorld.h>
#include <SequencerPlugin/Components/SequencePlayerComponent.h>
#include <SequencerPlugin/Playback/SequenceClipEval.h>
#include <SequencerPlugin/Playback/SequenceTransitionCompositor.h>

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

PL_IMPLEMENT_MESSAGE_TYPE(plMsgSequenceFade);
PL_BEGIN_DYNAMIC_REFLECTED_TYPE(plMsgSequenceFade, 1, plRTTIDefaultAllocator<plMsgSequenceFade>)
{
  PL_BEGIN_PROPERTIES
  {
    PL_MEMBER_PROPERTY("Color", m_Color),
    PL_MEMBER_PROPERTY("Amount", m_fAmount),
  }
  PL_END_PROPERTIES;
}
PL_END_DYNAMIC_REFLECTED_TYPE;

PL_BEGIN_STATIC_REFLECTED_TYPE(plSequenceBindingOverride, plNoBase, 1, plRTTIDefaultAllocator<plSequenceBindingOverride>)
{
  PL_BEGIN_PROPERTIES
  {
    PL_MEMBER_PROPERTY("Binding", m_sBinding),
    PL_MEMBER_PROPERTY("ObjectPath", m_sObjectPath),
  }
  PL_END_PROPERTIES;
}
PL_END_STATIC_REFLECTED_TYPE;

PL_BEGIN_COMPONENT_TYPE(plSequencePlayerComponent, 4, plComponentMode::Static)
{
  PL_BEGIN_PROPERTIES
  {
    PL_ACCESSOR_PROPERTY("Sequence", GetSequenceFile, SetSequenceFile)->AddAttributes(new plAssetBrowserAttribute("CompatibleAsset_Sequence")),
    PL_MEMBER_PROPERTY("PlayOnStart", m_bPlayOnStart),
    PL_MEMBER_PROPERTY("Loop", m_bLoop),
    PL_MEMBER_PROPERTY("Speed", m_fSpeed)->AddAttributes(new plDefaultValueAttribute(1.0f)),
    PL_MEMBER_PROPERTY("ShowSubtitles", m_bShowSubtitles)->AddAttributes(new plDefaultValueAttribute(true)),
    PL_MEMBER_PROPERTY("DrawFade", m_bDrawFade)->AddAttributes(new plDefaultValueAttribute(true)),
    PL_ARRAY_MEMBER_PROPERTY("BindingOverrides", m_BindingOverrides),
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
    PL_MESSAGE_SENDER(m_FadeMsgSender),
  }
  PL_END_MESSAGESENDERS;
  PL_BEGIN_FUNCTIONS
  {
    PL_SCRIPT_FUNCTION_PROPERTY(Play),
    PL_SCRIPT_FUNCTION_PROPERTY(Pause),
    PL_SCRIPT_FUNCTION_PROPERTY(Stop),
    PL_SCRIPT_FUNCTION_PROPERTY(Skip),
    PL_SCRIPT_FUNCTION_PROPERTY(PlayRange, In, "Start", In, "End"),
    PL_SCRIPT_FUNCTION_PROPERTY(ClearRange),
    PL_SCRIPT_FUNCTION_PROPERTY(SetPlaybackTime, In, "Time"),
    PL_SCRIPT_FUNCTION_PROPERTY(GetPlaybackTime),
    PL_SCRIPT_FUNCTION_PROPERTY(GetDuration),
    PL_SCRIPT_FUNCTION_PROPERTY(IsPlaying),
    PL_SCRIPT_FUNCTION_PROPERTY(SetSpeed, In, "Speed"),
    PL_SCRIPT_FUNCTION_PROPERTY(GetSpeed),
    PL_SCRIPT_FUNCTION_PROPERTY(SetBindingOverridePath, In, "Binding", In, "ObjectPath"),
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

  // version 4
  s << m_bDrawFade;
  s << m_BindingOverrides.GetCount();
  for (const plSequenceBindingOverride& entry : m_BindingOverrides)
  {
    s << entry.m_sBinding;
    s << entry.m_sObjectPath;
  }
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

  if (uiVersion >= 4)
  {
    s >> m_bDrawFade;

    plUInt32 uiOverrides = 0;
    s >> uiOverrides;
    m_BindingOverrides.SetCount(uiOverrides);
    for (plSequenceBindingOverride& entry : m_BindingOverrides)
    {
      s >> entry.m_sBinding;
      s >> entry.m_sObjectPath;
    }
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
    RestoreWorldState();
  }

  m_bPlaying = false;
  m_bFreshStart = true;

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
  if (m_bFreshStart && !m_bPlaying)
  {
    if (!m_bDrivenByParent)
    {
      CaptureGameplayCamera();

      // A stopped player sits at the start. Playing backwards from there would end at once, so it starts at the end.
      if (m_fSpeed < 0.0f && m_PlaybackTime <= GetRangeStart())
        m_PlaybackTime = GetRangeEnd();
      else if (m_PlaybackTime < GetRangeStart())
        m_PlaybackTime = GetRangeStart();
    }

    m_bFireKeysAtStart = true;
  }

  m_bFreshStart = false;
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
  m_bFreshStart = true;

  // stopping mid-cutscene must not leave a sound, animation or shot running
  StopAllRunningClips();
  RestoreCameras();
  RestoreWorldState();
}

void plSequencePlayerComponent::PlayRange(plTime start, plTime end)
{
  m_RangeStart = plMath::Max(start, plTime::MakeZero());
  m_RangeEnd = plMath::Max(end, plTime::MakeZero());

  if (m_RangeEnd.IsPositive() && m_RangeEnd <= m_RangeStart)
  {
    // an empty range would finish in the frame it starts; play to the end of the sequence instead
    m_RangeEnd = plTime::MakeZero();
  }

  if (!m_bBindingsCreated)
    CreateBindings();

  SetPlaybackTime(m_fSpeed < 0.0f ? GetRangeEnd() : GetRangeStart());
  Play();
}

void plSequencePlayerComponent::ClearRange()
{
  m_RangeStart = plTime::MakeZero();
  m_RangeEnd = plTime::MakeZero();
}

plTime plSequencePlayerComponent::GetDuration() const
{
  if (m_pPlayingDesc != nullptr)
    return m_pPlayingDesc->GetDuration();

  if (!m_hSequence.IsValid())
    return plTime::MakeZero();

  plResourceLock<plSequenceResource> pSequence(m_hSequence, plResourceAcquireMode::BlockTillLoaded);
  if (!pSequence || pSequence.GetAcquireResult() == plResourceAcquireResult::MissingFallback)
    return plTime::MakeZero();

  return pSequence->GetDescriptor().GetDuration();
}

plTime plSequencePlayerComponent::GetRangeStart() const
{
  if (m_pPlayingDesc == nullptr)
    return m_RangeStart;

  return plMath::Min(m_RangeStart, m_pPlayingDesc->GetDuration());
}

plTime plSequencePlayerComponent::GetRangeEnd() const
{
  if (m_pPlayingDesc == nullptr)
    return m_RangeEnd;

  const plTime duration = m_pPlayingDesc->GetDuration();
  return m_RangeEnd.IsPositive() ? plMath::Min(m_RangeEnd, duration) : duration;
}

void plSequencePlayerComponent::SetBindingOverride(plStringView sBinding, const plGameObjectHandle& hObject)
{
  if (hObject.IsInvalidated())
    m_HandleOverrides.Remove(sBinding);
  else
    m_HandleOverrides[sBinding] = hObject;
}

void plSequencePlayerComponent::SetBindingOverridePath(plStringView sBinding, plStringView sObjectPath)
{
  for (plUInt32 i = 0; i < m_BindingOverrides.GetCount(); ++i)
  {
    if (m_BindingOverrides[i].m_sBinding == sBinding)
    {
      if (sObjectPath.IsEmpty())
        m_BindingOverrides.RemoveAtAndCopy(i);
      else
        m_BindingOverrides[i].m_sObjectPath = sObjectPath;

      return;
    }
  }

  if (sObjectPath.IsEmpty())
    return;

  plSequenceBindingOverride& entry = m_BindingOverrides.ExpandAndGetRef();
  entry.m_sBinding = sBinding;
  entry.m_sObjectPath = sObjectPath;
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
  SetPlaybackTime(m_fSpeed < 0.0f ? GetRangeStart() : GetRangeEnd());
  m_bFreshStart = false;
  m_bPlaying = true;
}

// ---- binding resolve -------------------------------------------------------

void plSequencePlayerComponent::ResolveBinding(const plSequenceBindingDesc& binding, const plRTTI* pComponentRtti, plHybridArray<plGameObject*, 8>& out_targets)
{
  out_targets.Clear();

  // a shot resolves exactly as the sequence it belongs to, overrides included
  plSequencePlayerComponent* pParent = nullptr;
  if (!m_hParentPlayer.IsInvalidated() && GetWorld()->TryGetComponent(m_hParentPlayer, pParent))
  {
    pParent->ResolveBinding(binding, pComponentRtti, out_targets);
    return;
  }

  plGameObjectHandle hOverride;
  if (m_HandleOverrides.TryGetValue(binding.m_sName, hOverride))
  {
    plGameObject* pObject = nullptr;
    if (GetWorld()->TryGetObject(hOverride, pObject))
    {
      plComponent* pComponent = nullptr;
      if (pComponentRtti == nullptr || pObject->TryGetComponentOfBaseType(pComponentRtti, pComponent))
        out_targets.PushBack(pObject);

      return;
    }
  }

  for (const plSequenceBindingOverride& entry : m_BindingOverrides)
  {
    if (!entry.m_sObjectPath.IsEmpty() && entry.m_sBinding == binding.m_sName)
    {
      ResolveBindingTargets(entry.m_sObjectPath, pComponentRtti, out_targets);
      return;
    }
  }

  ResolveBindingTargets(binding.m_sObjectSearchSequence, pComponentRtti, out_targets);
}

void plSequencePlayerComponent::AddPosedAndActivatedClips(const plDynamicArray<plSequenceClipDesc>& clips, plGameObject* pObject)
{
  AnimTarget* pAnim = nullptr;
  ActivationTarget* pActivation = nullptr;

  for (const plSequenceClipDesc& clip : clips)
  {
    if (clip.m_Kind == plSequenceClipKind::AnimationClip && !clip.m_sPayload.IsEmpty())
    {
      if (pAnim == nullptr)
      {
        m_AnimTargets.PushBack(PL_DEFAULT_NEW(AnimTarget));
        pAnim = m_AnimTargets.PeekBack().Borrow();
        pAnim->m_hObject = pObject->GetHandle();
      }

      pAnim->m_Clips.PushBack(&clip);
      pAnim->m_hClips.PushBack(plResourceManager::LoadResource<plAnimationClipResource>(clip.m_sPayload));
    }
    else if (clip.m_Kind == plSequenceClipKind::Activation)
    {
      if (pActivation == nullptr)
      {
        pActivation = &m_ActivationTargets.ExpandAndGetRef();
        pActivation->m_hObject = pObject->GetHandle();
        pActivation->m_bOriginalActive = pObject->GetActiveFlag();
      }

      pActivation->m_Clips.PushBack(&clip);
    }
  }
}

void plSequencePlayerComponent::SpawnBindings()
{
  if (m_pPlayingDesc == nullptr)
    return;

  // Spawned objects live below the outermost player's owner: that is where binding paths resolve first, for this
  // sequence and for every shot inside it.
  plSequencePlayerComponent* pOutermost = this;
  while (!pOutermost->m_hParentPlayer.IsInvalidated())
  {
    plSequencePlayerComponent* pParent = nullptr;
    if (!GetWorld()->TryGetComponent(pOutermost->m_hParentPlayer, pParent))
      break;

    pOutermost = pParent;
  }

  plGameObject* pRoot = pOutermost->GetOwner();

  for (const plSequenceBindingDesc& binding : m_pPlayingDesc->m_Bindings)
  {
    if (binding.m_sSpawnPrefab.IsEmpty())
      continue;

    const plPrefabResourceHandle hPrefab = plResourceManager::LoadResource<plPrefabResource>(binding.m_sSpawnPrefab);

    plTransform local;
    local.m_vPosition = binding.m_vSpawnPosition;
    local.m_qRotation = binding.m_qSpawnRotation;
    local.m_vScale.Set(1.0f);

    plHybridArray<plGameObject*, 4> roots;

    plPrefabInstantiationOptions options;
    options.m_hParent = pRoot->GetHandle();
    options.m_pCreatedRootObjectsOut = &roots;
    options.m_bForceDynamic = true; // its tracks move it

    const plPrefabResource::InstantiateResult result =
      plPrefabResource::InstantiatePrefab(hPrefab, true, *GetWorld(), plTransform::MakeGlobalTransform(pRoot->GetGlobalTransform(), local), options);

    if (result != plPrefabResource::InstantiateResult::Success || roots.IsEmpty())
    {
      plLog::Warning("Sequence binding '{0}': the prefab '{1}' could not be spawned.", binding.m_sName, binding.m_sSpawnPrefab);
      continue;
    }

    // The binding finds its object by name, so the spawned root takes the first name of the binding's path.
    plStringView sName = binding.m_sObjectSearchSequence;
    if (const char* szSeparator = sName.FindSubString("/"))
      sName = plStringView(sName.GetStartPointer(), szSeparator);

    roots[0]->SetName(sName);

    for (plGameObject* pSpawned : roots)
    {
      m_SpawnedObjects.PushBack(pSpawned->GetHandle());
    }
  }
}

void plSequencePlayerComponent::CreateBindings()
{
  // a previous playback's spawned objects and borrowed state go before anything new is made
  RestoreWorldState();

  m_AnimTargets.Clear();
  m_ActivationTargets.Clear();
  m_CVars.Clear();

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

  // before anything resolves, so the tracks and clips of a spawnable binding find the object made for them
  SpawnBindings();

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
      ResolveBinding(bindingDesc, pComponentRtti, targets);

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
    ResolveBinding(bindingDesc, nullptr, targets);

    if (targets.IsEmpty())
      continue;

    for (const plSequenceClipDesc& clipDesc : bindingDesc.m_Clips)
    {
      ClipBinding& binding = m_Clips.ExpandAndGetRef();
      binding.m_pClip = &clipDesc;
      binding.m_hObject = targets[0]->GetHandle();
    }

    AddPosedAndActivatedClips(bindingDesc.m_Clips, targets[0]);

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

  AddPosedAndActivatedClips(m_pPlayingDesc->m_Clips, GetOwner());

  // console variable tracks: found once, with the value to put back when playback stops
  for (const plSequenceGlobalTrackDesc& track : m_pPlayingDesc->m_GlobalTracks)
  {
    if (track.m_Kind != plSequenceGlobalTrackKind::ConsoleVariable)
      continue;

    plCVar* pCVar = plCVar::FindCVarByName(track.m_sName);
    if (pCVar == nullptr || pCVar->GetType() == plCVarType::String)
    {
      plLog::Warning("Sequence console variable track: '{0}' is not a numeric console variable, so that track does nothing.", track.m_sName);
      continue;
    }

    CVarState& state = m_CVars.ExpandAndGetRef();
    state.m_pTrack = &track;
    state.m_pCVar = pCVar;

    switch (pCVar->GetType())
    {
      case plCVarType::Float:
        state.m_fOriginal = static_cast<plCVarFloat*>(pCVar)->GetValue();
        break;
      case plCVarType::Int:
        state.m_fOriginal = static_cast<plCVarInt*>(pCVar)->GetValue();
        break;
      case plCVarType::Bool:
        state.m_fOriginal = static_cast<plCVarBool*>(pCVar)->GetValue() ? 1.0 : 0.0;
        break;
      default:
        break;
    }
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
        binding.m_uiDescIndex = static_cast<plUInt32>(&cutDesc - m_pPlayingDesc->m_CameraCuts.GetData());
        binding.m_Transition = cutDesc.m_Transition;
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
    DrawSubtitle(); // a paused line stays up, and so does a paused fade
    DrawFade();
    return;
  }

  const plTime rangeStart = GetRangeStart();
  const plTime rangeEnd = GetRangeEnd();
  const plTime span = rangeEnd - rangeStart;

  // A time dilation track changes the world clock's speed. The sequence keeps its own pace through that, or the
  // track would slow the playhead that is reading it.
  const plClock& clock = GetWorld()->GetClock();
  plTime diff = clock.GetTimeDiff();
  if (m_bClockSpeedTaken && clock.GetSpeed() > 0.0)
    diff = diff * (m_fOriginalClockSpeed / clock.GetSpeed());

  plTime tNew = m_PlaybackTime + diff * (double)m_fSpeed;

  bool bFinished = false;
  if (m_fSpeed >= 0.0f && tNew >= rangeEnd)
  {
    if (m_bLoop && span.IsPositive())
    {
      // play out to the end, then carry on from the start: both halves are continuous playback
      AdvanceTo(rangeEnd, true);

      while (tNew >= rangeEnd)
      {
        tNew -= span;
      }

      m_PlaybackTime = rangeStart;
      m_bFireKeysAtStart = rangeStart.IsZero();
      AdvanceTo(tNew, true);
    }
    else
    {
      bFinished = true;
      AdvanceTo(rangeEnd, true);
    }
  }
  else if (m_fSpeed < 0.0f && tNew <= rangeStart)
  {
    if (m_bLoop && span.IsPositive())
    {
      AdvanceTo(rangeStart, true);

      while (tNew <= rangeStart)
      {
        tNew += span;
      }

      m_PlaybackTime = rangeEnd;
      AdvanceTo(tNew, true);
    }
    else
    {
      bFinished = true;
      AdvanceTo(rangeStart, true);
    }
  }
  else
  {
    AdvanceTo(tNew, true);
  }

  if (bFinished)
  {
    m_bPlaying = false;

    // anything still sounding would outlive the cutscene otherwise
    StopAllRunningClips();

    // hand the view back to whatever owned it before the cutscene
    RestoreCameras();
    RestoreWorldState();

    m_PlaybackTime = plTime::MakeZero();
    m_bFireKeysAtStart = true;
    m_bFreshStart = true;

    plMsgSequenceFinished msg;
    m_SequenceFinishedMsgSender.SendEventMessage(msg, this, GetOwner());
  }
  else
  {
    DrawSubtitle();
    DrawFade();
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
  const plUInt64 uiTick = ToTicks(m_PlaybackTime);

  // activation first: a track cannot pose or move an object the same frame it comes back otherwise
  UpdateActivation(uiTick);
  ApplyAnimations(m_PlaybackTime);
  UpdateClips(m_PlaybackTime);
  UpdateAnimationPoses(uiTick);
  ApplyGlobalTracks(m_PlaybackTime);

  // This sequence's cut first, then the shots: a shot with cameras of its own makes this sequence step
  // aside, and when both use the same camera the shot's promotion has to be the one that lands last.
  ApplyCameraCut(m_PlaybackTime);
  DriveShots(m_PlaybackTime);
  UpdateGameplayBlendOut(ToTicks(m_PlaybackTime));
  ApplyTransitions(uiTick);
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

    // Animation and activation clips are not started and stopped: what they do is worked out from the playhead
    // every frame, see UpdateAnimationPoses and UpdateActivation.
    if (clip.m_Kind == plSequenceClipKind::AnimationClip || clip.m_Kind == plSequenceClipKind::Activation)
      continue;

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

    default:
      break;
  }
}

// ---- animation clips, activation, sequence-level tracks ------------------------

void plSequencePlayerComponent::UpdateAnimationPoses(plUInt64 uiTick)
{
  for (const plUniquePtr<AnimTarget>& pTarget : m_AnimTargets)
  {
    plGameObject* pObject = nullptr;
    if (!GetWorld()->TryGetObject(pTarget->m_hObject, pObject))
      continue;

    plHybridArray<plSequenceAnimSample, 4> samples;
    plSequenceClipEval::ComputeAnimationSamples(pTarget->m_Clips.GetArrayPtr(), uiTick, samples);

    if (samples.IsEmpty())
    {
      // between clips the object's own animation runs again
      pTarget->m_Poser.Release(GetWorld());
      continue;
    }

    plHybridArray<plSequenceAnimPoser::Input, 4> inputs;

    for (const plSequenceAnimSample& sample : samples)
    {
      const plAnimationClipResourceHandle& hClip = pTarget->m_hClips[sample.m_uiClip];

      plResourceLock<plAnimationClipResource> pClip(hClip, plResourceAcquireMode::BlockTillLoaded_NeverFail);
      if (pClip.GetAcquireResult() != plResourceAcquireResult::Final)
        continue;

      plSequenceAnimPoser::Input& input = inputs.ExpandAndGetRef();
      input.m_hClip = hClip;
      input.m_fWeight = sample.m_fWeight;
      input.m_fNormalizedPosition = plSequenceClipEval::NormalizedPosition(*pTarget->m_Clips[sample.m_uiClip], sample.m_fLocalSeconds, pClip->GetDescriptor().GetDuration());
    }

    pTarget->m_Poser.Apply(pObject, inputs);
  }
}

void plSequencePlayerComponent::UpdateActivation(plUInt64 uiTick)
{
  for (const ActivationTarget& target : m_ActivationTargets)
  {
    plGameObject* pObject = nullptr;
    if (!GetWorld()->TryGetObject(target.m_hObject, pObject))
      continue;

    bool bHasActivation = false;
    const bool bActive = plSequenceClipEval::IsActiveAt(target.m_Clips.GetArrayPtr(), uiTick, bHasActivation);

    if (bHasActivation && pObject->GetActiveFlag() != bActive)
      pObject->SetActiveFlag(bActive);
  }
}

void plSequencePlayerComponent::ApplyGlobalTracks(plTime lookupTime)
{
  m_fTrackFade = 0.0f;

  if (m_pPlayingDesc == nullptr || m_pPlayingDesc->m_GlobalTracks.IsEmpty())
    return;

  const double fTime = lookupTime.GetSeconds();

  float fFade = 0.0f;
  plColor fadeColor = m_FadeColor;
  bool bHasFade = false;

  for (const plSequenceGlobalTrackDesc& track : m_pPlayingDesc->m_GlobalTracks)
  {
    if (track.m_Curve.IsEmpty())
      continue;

    const double fValue = track.m_Curve.Evaluate(fTime);

    switch (track.m_Kind)
    {
      case plSequenceGlobalTrackKind::Fade:
      {
        // of several fade tracks the one covering most wins, in its colour
        const float fAmount = plMath::Clamp(static_cast<float>(fValue), 0.0f, 1.0f);
        if (!bHasFade || fAmount > fFade)
        {
          fFade = fAmount;
          fadeColor = track.m_Color;
        }
        bHasFade = true;
        break;
      }

      case plSequenceGlobalTrackKind::TimeDilation:
      {
        plClock& clock = GetWorld()->GetClock();

        if (!m_bClockSpeedTaken)
        {
          m_bClockSpeedTaken = true;
          m_fOriginalClockSpeed = clock.GetSpeed();
        }

        // never fully stopped: the player reads the clock, so a stopped clock would hold the playhead on this key
        clock.SetSpeed(m_fOriginalClockSpeed * plMath::Max(fValue, 0.01));
        break;
      }

      default:
        break;
    }
  }

  for (const CVarState& state : m_CVars)
  {
    if (state.m_pTrack->m_Curve.IsEmpty())
      continue;

    const double fValue = state.m_pTrack->m_Curve.Evaluate(fTime);

    switch (state.m_pCVar->GetType())
    {
      case plCVarType::Float:
        *static_cast<plCVarFloat*>(state.m_pCVar) = static_cast<float>(fValue);
        break;
      case plCVarType::Int:
        *static_cast<plCVarInt*>(state.m_pCVar) = static_cast<int>(plMath::Round(fValue));
        break;
      case plCVarType::Bool:
        *static_cast<plCVarBool*>(state.m_pCVar) = fValue >= 0.5;
        break;
      default:
        break;
    }
  }

  // the cover itself is updated with the transitions, since a dip covers the view too
  if (bHasFade)
  {
    m_fTrackFade = fFade;
    m_TrackFadeColor = fadeColor;
  }
}

void plSequencePlayerComponent::UpdateFadeCover(float fDip, const plColor& dipColor)
{
  const bool bDip = fDip > m_fTrackFade;
  const float fAmount = bDip ? fDip : m_fTrackFade;
  const plColor color = bDip ? dipColor : (m_fTrackFade > 0.0f ? m_TrackFadeColor : m_FadeColor);

  if (fAmount == m_fFadeAmount && color == m_FadeColor)
    return;

  m_fFadeAmount = fAmount;
  m_FadeColor = color;

  plMsgSequenceFade msg;
  msg.m_Color = m_FadeColor;
  msg.m_fAmount = m_fFadeAmount;
  m_FadeMsgSender.SendEventMessage(msg, this, GetOwner());
}

const plCameraComponent* plSequencePlayerComponent::FindCutCamera(plInt32 iDescIndex) const
{
  if (iDescIndex < 0)
    return nullptr;

  for (const CameraCutBinding& cut : m_CameraCuts)
  {
    const plCameraComponent* pCamera = nullptr;
    if (cut.m_uiDescIndex == static_cast<plUInt32>(iDescIndex) && GetWorld()->TryGetComponent(cut.m_hCamera, pCamera))
      return pCamera;
  }

  return nullptr;
}

void plSequencePlayerComponent::ApplyTransitions(plUInt64 uiTick)
{
  // While a shot holds the view, its own transitions are the ones on screen.
  plSequenceTransitionState state;
  if (m_pPlayingDesc != nullptr && !m_CameraCuts.IsEmpty() && !IsShotHoldingView())
    plSequenceTransitionEval::Evaluate(m_pPlayingDesc->m_CameraCuts, uiTick, state);

  UpdateFadeCover(state.m_fDip, state.m_DipColor);

  const plCameraComponent* pOutgoing = FindCutCamera(state.m_iOutgoingCut);
  if (state.HasPicture() && pOutgoing != nullptr)
  {
    if (m_pTransitionCompositor == nullptr)
      m_pTransitionCompositor = PL_DEFAULT_NEW(plSequenceTransitionCompositor);

    m_pTransitionCompositor->Show(GetWorld(), pOutgoing, FindCutCamera(state.m_iIncomingCut), state);
  }
  else if (m_pTransitionCompositor != nullptr)
  {
    m_pTransitionCompositor->Hide();
  }
}

void plSequencePlayerComponent::DrawFade()
{
  if (!m_bDrawFade || m_fFadeAmount <= 0.0f)
    return;

  // larger than any view, so the rectangle covers it whatever its resolution
  plColor color = m_FadeColor;
  color.a = m_fFadeAmount;
  plDebugRenderer::Draw2DRectangle(plDebugRendererContext(GetWorld()), plRectFloat(0.0f, 0.0f, 16384.0f, 16384.0f), 0.0f, color);
}

void plSequencePlayerComponent::RestoreWorldState()
{
  plWorld* pWorld = GetWorld();

  for (const plUniquePtr<AnimTarget>& pTarget : m_AnimTargets)
  {
    pTarget->m_Poser.Release(pWorld);
  }

  for (const ActivationTarget& target : m_ActivationTargets)
  {
    plGameObject* pObject = nullptr;
    if (pWorld->TryGetObject(target.m_hObject, pObject) && pObject->GetActiveFlag() != target.m_bOriginalActive)
      pObject->SetActiveFlag(target.m_bOriginalActive);
  }

  if (m_bClockSpeedTaken)
  {
    m_bClockSpeedTaken = false;
    pWorld->GetClock().SetSpeed(m_fOriginalClockSpeed);
  }

  for (const CVarState& state : m_CVars)
  {
    switch (state.m_pCVar->GetType())
    {
      case plCVarType::Float:
        *static_cast<plCVarFloat*>(state.m_pCVar) = static_cast<float>(state.m_fOriginal);
        break;
      case plCVarType::Int:
        *static_cast<plCVarInt*>(state.m_pCVar) = static_cast<int>(state.m_fOriginal);
        break;
      case plCVarType::Bool:
        *static_cast<plCVarBool*>(state.m_pCVar) = state.m_fOriginal >= 0.5;
        break;
      default:
        break;
    }
  }

  m_fTrackFade = 0.0f;

  if (m_fFadeAmount != 0.0f)
  {
    m_fFadeAmount = 0.0f;

    plMsgSequenceFade msg;
    msg.m_Color = m_FadeColor;
    msg.m_fAmount = 0.0f;
    m_FadeMsgSender.SendEventMessage(msg, this, GetOwner());
  }

  if (!m_SpawnedObjects.IsEmpty())
  {
    for (const plGameObjectHandle& hObject : m_SpawnedObjects)
    {
      pWorld->DeleteObjectDelayed(hObject, false);
    }

    m_SpawnedObjects.Clear();

    // every binding into the spawned objects is gone with them, so the next Play resolves afresh and spawns again
    m_bBindingsCreated = false;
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
    pShot->DrawFade();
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

  if (m_CameraCuts[iActive].m_Transition == plSequenceTransitionType::CameraBlend && m_CameraCuts[iActive].m_uiBlendInTicks > 0 && iPrevious >= 0)
  {
    plCameraComponent* pPrevCamera = nullptr;

    if (GetWorld()->TryGetComponent(m_CameraCuts[iPrevious].m_hCamera, pPrevCamera) && pIncoming != nullptr)
    {
      m_hBlendingCamera = pIncoming->GetHandle();
      m_BlendCameraRestore = pIncoming->GetGlobalTransform();
      m_BlendFromTransform = pPrevCamera->GetOwner()->GetGlobalTransform();
      m_uiBlendStartTick = m_CameraCuts[iActive].m_uiStartTick;
      m_uiBlendTicks = m_CameraCuts[iActive].m_uiBlendInTicks;
      m_BlendCurve = m_pPlayingDesc != nullptr && m_CameraCuts[iActive].m_uiDescIndex < m_pPlayingDesc->m_CameraCuts.GetCount()
                       ? m_pPlayingDesc->m_CameraCuts[m_CameraCuts[iActive].m_uiDescIndex].m_TransitionEase
                       : plEnum<plSequenceBlendCurve>(plSequenceBlendCurve::EaseInOut);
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

  if (m_pTransitionCompositor != nullptr)
    m_pTransitionCompositor->Hide();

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
