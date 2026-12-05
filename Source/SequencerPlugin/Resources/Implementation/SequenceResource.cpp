#include <SequencerPlugin/SequencerPluginPCH.h>

#include <Foundation/Utilities/AssetFileHeader.h>
#include <SequencerPlugin/Resources/SequenceResource.h>

// clang-format off
PL_BEGIN_STATIC_REFLECTED_ENUM(plSequenceClipKind, 1)
  PL_ENUM_CONSTANT(plSequenceClipKind::AudioTrigger),
  PL_ENUM_CONSTANT(plSequenceClipKind::AnimationClip),
  PL_ENUM_CONSTANT(plSequenceClipKind::SubSequence),
  PL_ENUM_CONSTANT(plSequenceClipKind::DialogueLine),
  PL_ENUM_CONSTANT(plSequenceClipKind::Activation),
PL_END_STATIC_REFLECTED_ENUM;

PL_BEGIN_STATIC_REFLECTED_ENUM(plSequenceGlobalTrackKind, 1)
  PL_ENUM_CONSTANT(plSequenceGlobalTrackKind::Fade),
  PL_ENUM_CONSTANT(plSequenceGlobalTrackKind::TimeDilation),
  PL_ENUM_CONSTANT(plSequenceGlobalTrackKind::ConsoleVariable),
PL_END_STATIC_REFLECTED_ENUM;

PL_BEGIN_STATIC_REFLECTED_ENUM(plSequenceBlendCurve, 1)
  PL_ENUM_CONSTANT(plSequenceBlendCurve::Linear),
  PL_ENUM_CONSTANT(plSequenceBlendCurve::EaseInOut),
  PL_ENUM_CONSTANT(plSequenceBlendCurve::EaseOut),
PL_END_STATIC_REFLECTED_ENUM;

PL_BEGIN_STATIC_REFLECTED_ENUM(plSequenceTransitionType, 1)
  PL_ENUM_CONSTANT(plSequenceTransitionType::Cut),
  PL_ENUM_CONSTANT(plSequenceTransitionType::CameraBlend),
  PL_ENUM_CONSTANT(plSequenceTransitionType::Dissolve),
  PL_ENUM_CONSTANT(plSequenceTransitionType::DipToColor),
  PL_ENUM_CONSTANT(plSequenceTransitionType::Wipe),
  PL_ENUM_CONSTANT(plSequenceTransitionType::Push),
PL_END_STATIC_REFLECTED_ENUM;

PL_BEGIN_STATIC_REFLECTED_ENUM(plSequenceTransitionDirection, 1)
  PL_ENUM_CONSTANT(plSequenceTransitionDirection::Left),
  PL_ENUM_CONSTANT(plSequenceTransitionDirection::Right),
  PL_ENUM_CONSTANT(plSequenceTransitionDirection::Up),
  PL_ENUM_CONSTANT(plSequenceTransitionDirection::Down),
PL_END_STATIC_REFLECTED_ENUM;

PL_BEGIN_DYNAMIC_REFLECTED_TYPE(plSequenceResource, 1, plRTTIDefaultAllocator<plSequenceResource>)
PL_END_DYNAMIC_REFLECTED_TYPE;

PL_RESOURCE_IMPLEMENT_COMMON_CODE(plSequenceResource);
// clang-format on

void plSequenceEventDesc::ParseEventString(plStringView sEvent, plStringBuilder& out_sName, plStringBuilder& out_sParameter, bool& out_bFireIfSkipped)
{
  plStringBuilder s = sEvent;
  s.Trim(" \t");

  out_bFireIfSkipped = s.StartsWith("!");
  if (out_bFireIfSkipped)
    s.Shrink(1, 0);

  out_sName.Clear();
  out_sParameter.Clear();

  if (const char* szColon = s.FindSubString(":"))
  {
    out_sName.SetSubString_FromTo(s.GetData(), szColon);
    out_sParameter = szColon + 1;
  }
  else
  {
    out_sName = s;
  }

  out_sName.Trim(" \t");
  out_sParameter.Trim(" \t");
}

void plSequenceEventDesc::MakeEventString(plStringView sName, plStringView sParameter, bool bFireIfSkipped, plStringBuilder& out_sEvent)
{
  out_sEvent.Clear();

  if (bFireIfSkipped)
    out_sEvent.Append("!");

  out_sEvent.Append(sName);

  if (!sParameter.IsEmpty())
    out_sEvent.Append(":", sParameter);
}

float plSequenceBlendCurve::Apply(Enum curve, float fLerp)
{
  const float x = plMath::Clamp(fLerp, 0.0f, 1.0f);

  switch (curve)
  {
    case Linear:
      return x;
    case EaseOut:
      return 1.0f - (1.0f - x) * (1.0f - x);
    case EaseInOut:
    default:
      // smoothstep: a linear camera move starts and stops with a visible jerk
      return x * x * (3.0f - 2.0f * x);
  }
}

namespace
{
  void SaveEvents(plStreamWriter& inout_stream, const plDynamicArray<plSequenceEventDesc>& events)
  {
    inout_stream << events.GetCount();
    for (const plSequenceEventDesc& e : events)
    {
      inout_stream << e.m_sName;
      inout_stream << e.m_sParameter;
      inout_stream << e.m_uiTick;
      inout_stream << e.m_bFireIfSkipped;
    }
  }

  void LoadEvents(plStreamReader& inout_stream, plDynamicArray<plSequenceEventDesc>& out_events)
  {
    plUInt32 uiCount = 0;
    inout_stream >> uiCount;
    out_events.SetCount(uiCount);
    for (plSequenceEventDesc& e : out_events)
    {
      inout_stream >> e.m_sName;
      inout_stream >> e.m_sParameter;
      inout_stream >> e.m_uiTick;
      inout_stream >> e.m_bFireIfSkipped;
    }
  }

  /// Resources before version 6 kept sequence events in a serialized plEventTrack. Its control
  /// points are not reachable through its interface, so its stream format (version 1: the event
  /// names, then time and name index per control point) is read here directly. Each name is parsed
  /// like an editor event string, so a key that already used `Name:Parameter` keeps its parameter.
  plResult LoadLegacyEventTrack(plStreamReader& inout_stream, plDynamicArray<plSequenceEventDesc>& out_events)
  {
    out_events.Clear();

    plUInt8 uiVersion = 0;
    inout_stream >> uiVersion;
    if (uiVersion != 1)
    {
      plLog::Error("Sequence resource: unsupported legacy event track version {0}", uiVersion);
      return PL_FAILURE;
    }

    plUInt32 uiNameCount = 0;
    inout_stream >> uiNameCount;

    plDynamicArray<plString> names;
    names.SetCount(uiNameCount);
    for (plString& sName : names)
      inout_stream >> sName;

    plUInt32 uiPointCount = 0;
    inout_stream >> uiPointCount;

    for (plUInt32 i = 0; i < uiPointCount; ++i)
    {
      plTime time;
      plUInt32 uiEvent = 0;
      inout_stream >> time;
      inout_stream >> uiEvent;

      if (uiEvent >= names.GetCount())
        continue;

      plStringBuilder sName, sParameter;
      bool bFireIfSkipped = false;
      plSequenceEventDesc::ParseEventString(names[uiEvent], sName, sParameter, bFireIfSkipped);

      plSequenceEventDesc& e = out_events.ExpandAndGetRef();
      e.m_sName.Assign(sName);
      e.m_sParameter = sParameter;
      e.m_bFireIfSkipped = bFireIfSkipped;
      e.m_uiTick = (plUInt64)plMath::Max(0.0, time.GetSeconds() * (double)plSequenceTicksPerSecond + 0.5);
    }

    out_events.Sort([](const plSequenceEventDesc& lhs, const plSequenceEventDesc& rhs) -> bool
      { return lhs.m_uiTick < rhs.m_uiTick; });

    return PL_SUCCESS;
  }

  void SaveClipExtras(plStreamWriter& inout_stream, const plDynamicArray<plSequenceClipDesc>& clips)
  {
    for (const plSequenceClipDesc& clip : clips)
    {
      inout_stream << clip.m_uiTrimStartTicks;
      inout_stream << clip.m_sSpeaker;
      inout_stream << clip.m_sText;
      inout_stream << clip.m_sVoice;
    }
  }

  void LoadClipExtras(plStreamReader& inout_stream, plDynamicArray<plSequenceClipDesc>& inout_clips)
  {
    for (plSequenceClipDesc& clip : inout_clips)
    {
      inout_stream >> clip.m_uiTrimStartTicks;
      inout_stream >> clip.m_sSpeaker;
      inout_stream >> clip.m_sText;
      inout_stream >> clip.m_sVoice;
    }
  }
  void SaveClipExtras7(plStreamWriter& inout_stream, const plDynamicArray<plSequenceClipDesc>& clips)
  {
    for (const plSequenceClipDesc& clip : clips)
    {
      inout_stream << clip.m_bLoop;
      inout_stream << clip.m_bHoldLastFrame;
    }
  }

  void LoadClipExtras7(plStreamReader& inout_stream, plDynamicArray<plSequenceClipDesc>& inout_clips)
  {
    for (plSequenceClipDesc& clip : inout_clips)
    {
      inout_stream >> clip.m_bLoop;
      inout_stream >> clip.m_bHoldLastFrame;
    }
  }
} // namespace

void plSequenceResourceDescriptor::Save(plStreamWriter& inout_stream) const
{
  constexpr plUInt8 uiVersion = 8;
  inout_stream << uiVersion;

  inout_stream << m_uiFramesPerSecond;
  inout_stream << m_uiDurationTicks;

  // Version 2: bindings with float/color tracks + the sequence event track.
  // Version 3+: camera cuts, clip tracks (see Documentation/Sequencer/Plan.html §4).
  // Version 5: camera cut blend-in.
  // Version 6: typed events (sequence and per binding) replace the event track, clip trim and
  // dialogue fields, gameplay camera blend. Appended after the version 5 data.
  // Version 7: clip loop and hold, spawnable bindings, sequence-level tracks. Appended after the version 6 data.
  // Version 8: camera cut transitions. Appended after the version 7 data.
  inout_stream << m_Bindings.GetCount();
  for (const plSequenceBindingDesc& binding : m_Bindings)
  {
    inout_stream << binding.m_sName;
    inout_stream << binding.m_sObjectSearchSequence;

    inout_stream << binding.m_Tracks.GetCount();
    for (const plSequenceTrackDesc& track : binding.m_Tracks)
    {
      inout_stream << track.m_sComponentType;
      inout_stream << track.m_sPropertyPath;
      inout_stream << track.m_Target;
      track.m_FloatCurve.Save(inout_stream);
      track.m_ColorGradient.Save(inout_stream);
    }
  }

  // version 3: camera cuts
  inout_stream << m_CameraCuts.GetCount();
  for (const plSequenceCameraCutDesc& cut : m_CameraCuts)
  {
    inout_stream << cut.m_sCameraObjectPath;
    inout_stream << cut.m_uiStartTick;
    inout_stream << cut.m_uiBlendInTicks; // version 5
  }

  // version 4: clips, per binding and sequence-level
  auto saveClips = [&inout_stream](const plDynamicArray<plSequenceClipDesc>& clips)
  {
    inout_stream << clips.GetCount();
    for (const plSequenceClipDesc& clip : clips)
    {
      inout_stream << clip.m_Kind;
      inout_stream << clip.m_sPayload;
      inout_stream << clip.m_sStopPayload;
      inout_stream << clip.m_uiStartTick;
      inout_stream << clip.m_uiDurationTicks;
      inout_stream << clip.m_fSpeed;
      inout_stream << clip.m_uiBlendInTicks;
      inout_stream << clip.m_uiBlendOutTicks;
    }
  };

  for (const plSequenceBindingDesc& binding : m_Bindings)
  {
    saveClips(binding.m_Clips);
  }

  saveClips(m_Clips);

  // version 6
  for (const plSequenceBindingDesc& binding : m_Bindings)
  {
    SaveClipExtras(inout_stream, binding.m_Clips);
    SaveEvents(inout_stream, binding.m_Events);
  }

  SaveClipExtras(inout_stream, m_Clips);
  SaveEvents(inout_stream, m_Events);

  inout_stream << m_uiGameplayBlendInTicks;
  inout_stream << m_uiGameplayBlendOutTicks;
  inout_stream << m_GameplayBlendCurve;

  // version 7
  for (const plSequenceBindingDesc& binding : m_Bindings)
  {
    SaveClipExtras7(inout_stream, binding.m_Clips);
    inout_stream << binding.m_sSpawnPrefab;
    inout_stream << binding.m_vSpawnPosition;
    inout_stream << binding.m_qSpawnRotation;
  }

  SaveClipExtras7(inout_stream, m_Clips);

  inout_stream << m_GlobalTracks.GetCount();
  for (const plSequenceGlobalTrackDesc& track : m_GlobalTracks)
  {
    inout_stream << track.m_Kind;
    inout_stream << track.m_sName;
    track.m_Curve.Save(inout_stream);
    inout_stream << track.m_Color;
  }

  // version 8: camera cut transitions
  for (const plSequenceCameraCutDesc& cut : m_CameraCuts)
  {
    inout_stream << cut.m_Transition;
    inout_stream << cut.m_TransitionEase;
    inout_stream << cut.m_TransitionDirection;
    inout_stream << cut.m_TransitionColor;
    inout_stream << cut.m_fTransitionSoftness;
  }
}

plResult plSequenceResourceDescriptor::Load(plStreamReader& inout_stream)
{
  plUInt8 uiVersion = 0;
  inout_stream >> uiVersion;

  if (uiVersion < 1 || uiVersion > 8)
  {
    plLog::Error("Unsupported plSequenceResourceDescriptor version {0}", uiVersion);
    return PL_FAILURE;
  }

  inout_stream >> m_uiFramesPerSecond;
  inout_stream >> m_uiDurationTicks;

  m_Bindings.Clear();
  m_Clips.Clear();
  m_CameraCuts.Clear();
  m_Events.Clear();
  m_uiGameplayBlendInTicks = 0;
  m_uiGameplayBlendOutTicks = 0;
  m_GameplayBlendCurve = plSequenceBlendCurve::Default;
  m_GlobalTracks.Clear();

  if (uiVersion >= 2)
  {
    plUInt32 uiNumBindings = 0;
    inout_stream >> uiNumBindings;
    m_Bindings.Reserve(uiNumBindings);

    for (plUInt32 b = 0; b < uiNumBindings; ++b)
    {
      plSequenceBindingDesc& binding = m_Bindings.ExpandAndGetRef();
      inout_stream >> binding.m_sName;
      inout_stream >> binding.m_sObjectSearchSequence;

      plUInt32 uiNumTracks = 0;
      inout_stream >> uiNumTracks;
      binding.m_Tracks.Reserve(uiNumTracks);

      for (plUInt32 t = 0; t < uiNumTracks; ++t)
      {
        plSequenceTrackDesc& track = binding.m_Tracks.ExpandAndGetRef();
        inout_stream >> track.m_sComponentType;
        inout_stream >> track.m_sPropertyPath;
        inout_stream >> track.m_Target;
        track.m_FloatCurve.Load(inout_stream);
        track.m_ColorGradient.Load(inout_stream);

        // Evaluate reads the approximation, not the control points: without it every curve evaluates to nothing.
        track.m_FloatCurve.SortControlPoints();
        track.m_FloatCurve.CreateLinearApproximation();
      }
    }

    if (uiVersion < 6)
    {
      PL_SUCCEED_OR_RETURN(LoadLegacyEventTrack(inout_stream, m_Events));
    }
  }

  if (uiVersion >= 3)
  {
    plUInt32 uiNumCuts = 0;
    inout_stream >> uiNumCuts;
    m_CameraCuts.Reserve(uiNumCuts);

    for (plUInt32 c = 0; c < uiNumCuts; ++c)
    {
      plSequenceCameraCutDesc& cut = m_CameraCuts.ExpandAndGetRef();
      inout_stream >> cut.m_sCameraObjectPath;
      inout_stream >> cut.m_uiStartTick;

      if (uiVersion >= 5)
        inout_stream >> cut.m_uiBlendInTicks; // older cuts are hard cuts, which is the default
    }
  }

  if (uiVersion >= 4)
  {
    auto loadClips = [&inout_stream](plDynamicArray<plSequenceClipDesc>& clips)
    {
      plUInt32 uiNumClips = 0;
      inout_stream >> uiNumClips;
      clips.Reserve(uiNumClips);

      for (plUInt32 c = 0; c < uiNumClips; ++c)
      {
        plSequenceClipDesc& clip = clips.ExpandAndGetRef();
        inout_stream >> clip.m_Kind;
        inout_stream >> clip.m_sPayload;
        inout_stream >> clip.m_sStopPayload;
        inout_stream >> clip.m_uiStartTick;
        inout_stream >> clip.m_uiDurationTicks;
        inout_stream >> clip.m_fSpeed;
        inout_stream >> clip.m_uiBlendInTicks;
        inout_stream >> clip.m_uiBlendOutTicks;
      }
    };

    for (plSequenceBindingDesc& binding : m_Bindings)
    {
      loadClips(binding.m_Clips);
    }

    loadClips(m_Clips);
  }

  if (uiVersion >= 6)
  {
    for (plSequenceBindingDesc& binding : m_Bindings)
    {
      LoadClipExtras(inout_stream, binding.m_Clips);
      LoadEvents(inout_stream, binding.m_Events);
    }

    LoadClipExtras(inout_stream, m_Clips);
    LoadEvents(inout_stream, m_Events);

    inout_stream >> m_uiGameplayBlendInTicks;
    inout_stream >> m_uiGameplayBlendOutTicks;
    inout_stream >> m_GameplayBlendCurve;
  }

  if (uiVersion >= 7)
  {
    for (plSequenceBindingDesc& binding : m_Bindings)
    {
      LoadClipExtras7(inout_stream, binding.m_Clips);
      inout_stream >> binding.m_sSpawnPrefab;
      inout_stream >> binding.m_vSpawnPosition;
      inout_stream >> binding.m_qSpawnRotation;
    }

    LoadClipExtras7(inout_stream, m_Clips);

    plUInt32 uiNumGlobalTracks = 0;
    inout_stream >> uiNumGlobalTracks;
    m_GlobalTracks.SetCount(uiNumGlobalTracks);

    for (plSequenceGlobalTrackDesc& track : m_GlobalTracks)
    {
      inout_stream >> track.m_Kind;
      inout_stream >> track.m_sName;
      track.m_Curve.Load(inout_stream);
      track.m_Curve.SortControlPoints();
      track.m_Curve.CreateLinearApproximation();
      inout_stream >> track.m_Color;
    }
  }

  if (uiVersion >= 8)
  {
    for (plSequenceCameraCutDesc& cut : m_CameraCuts)
    {
      inout_stream >> cut.m_Transition;
      inout_stream >> cut.m_TransitionEase;
      inout_stream >> cut.m_TransitionDirection;
      inout_stream >> cut.m_TransitionColor;
      inout_stream >> cut.m_fTransitionSoftness;
    }
  }
  else
  {
    // before transitions a blend length could only mean a camera blend, so nothing that exists changes
    for (plSequenceCameraCutDesc& cut : m_CameraCuts)
    {
      cut.m_Transition = cut.m_uiBlendInTicks > 0 ? plSequenceTransitionType::CameraBlend : plSequenceTransitionType::Cut;
    }
  }

  return PL_SUCCESS;
}

plSequenceResource::plSequenceResource()
  : plResource(DoUpdate::OnAnyThread, 1)
{
}

PL_RESOURCE_IMPLEMENT_CREATEABLE(plSequenceResource, plSequenceResourceDescriptor)
{
  m_Descriptor = descriptor;

  plResourceLoadDesc result;
  result.m_uiQualityLevelsDiscardable = 0;
  result.m_uiQualityLevelsLoadable = 0;
  result.m_State = plResourceState::Loaded;
  return result;
}

plResourceLoadDesc plSequenceResource::UnloadData(Unload WhatToUnload)
{
  PL_IGNORE_UNUSED(WhatToUnload);
  m_Descriptor = plSequenceResourceDescriptor();

  plResourceLoadDesc result;
  result.m_uiQualityLevelsDiscardable = 0;
  result.m_uiQualityLevelsLoadable = 0;
  result.m_State = plResourceState::Unloaded;
  return result;
}

plResourceLoadDesc plSequenceResource::UpdateContent(plStreamReader* pStream)
{
  PL_LOG_BLOCK("plSequenceResource::UpdateContent", GetResourceIdOrDescription());

  plResourceLoadDesc result;
  result.m_uiQualityLevelsDiscardable = 0;
  result.m_uiQualityLevelsLoadable = 0;

  if (pStream == nullptr)
  {
    result.m_State = plResourceState::LoadedResourceMissing;
    return result;
  }

  // The file-based loader prepends the absolute path, then the asset header, then the payload.
  plStringBuilder absolutePath;
  (*pStream) >> absolutePath;

  plAssetFileHeader assetHeader;
  assetHeader.Read(*pStream).IgnoreResult();

  if (m_Descriptor.Load(*pStream).Failed())
  {
    result.m_State = plResourceState::LoadedResourceMissing;
    return result;
  }

  result.m_State = plResourceState::Loaded;
  return result;
}

void plSequenceResource::UpdateMemoryUsage(MemoryUsage& out_memoryUsage)
{
  out_memoryUsage.m_uiMemoryCPU = sizeof(plSequenceResource) + sizeof(plSequenceResourceDescriptor);
  out_memoryUsage.m_uiMemoryGPU = 0;
}

PL_STATICLINK_FILE(SequencerPlugin, SequencerPlugin_Resources_Implementation_SequenceResource);
