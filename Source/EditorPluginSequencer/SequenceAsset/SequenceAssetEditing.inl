// Part of SequenceAsset.cpp: sequence-level tracks, clip editing, mute / lock / solo, the playback range, key
// navigation, the validator and the clip-state preview. Included at the end of that file.

#include <SequencerPlugin/Playback/SequenceClipEval.h>

namespace
{
  /// Copies every plain value of one clip object onto another of the same type.
  void CopyClipValues(plObjectAccessorBase& ref_acc, const plDocumentObject* pSource, const plDocumentObject* pTarget)
  {
    plDynamicArray<const plAbstractProperty*> properties;
    pSource->GetType()->GetAllProperties(properties);

    for (const plAbstractProperty* pProp : properties)
    {
      if (pProp->GetCategory() != plPropertyCategory::Member || pProp->GetFlags().IsSet(plPropertyFlags::ReadOnly))
        continue;

      PL_VERIFY(ref_acc.SetValueByName(pTarget, pProp->GetPropertyName(), pSource->GetTypeAccessor().GetValue(pProp->GetPropertyName())).Succeeded(), "");
    }
  }

  /// The property that says where in its animation or shot a clip starts; nullptr for kinds that have none.
  const char* TrimPropertyOf(plSequenceClipKind::Enum kind)
  {
    if (kind == plSequenceClipKind::AnimationClip)
      return "StartOffsetTicks";

    if (kind == plSequenceClipKind::SubSequence)
      return "TrimStartTicks";

    return nullptr;
  }

  const char* GlobalTrackLabel(const plSequenceTrack* pTrack)
  {
    switch (pTrack->m_GlobalKind)
    {
      case plSequenceGlobalTrackKind::TimeDilation:
        return "Time Dilation";
      case plSequenceGlobalTrackKind::ConsoleVariable:
        return "Console Variable";
      case plSequenceGlobalTrackKind::Fade:
      default:
        return "Fade";
    }
  }
} // namespace

// ---- sequence-level tracks ---------------------------------------------------

plUuid plSequenceAssetDocument::AddGlobalTrack(plSequenceGlobalTrackKind::Enum kind, const char* szName)
{
  plObjectCommandAccessor accessor(GetCommandHistory());
  plObjectAccessorBase& acc = accessor;
  acc.StartTransaction("Add Sequence Track");

  plUuid trackGuid;
  PL_VERIFY(acc.AddObjectByName(GetPropertyObject(), "GlobalTracks", -1, plGetStaticRTTI<plSequenceTrack>(), trackGuid).Succeeded(), "");
  const plDocumentObject* pTrackObj = accessor.GetObject(trackGuid);
  PL_VERIFY(acc.SetValueByName(pTrackObj, "GlobalKind", (plInt64)kind).Succeeded(), "");
  PL_VERIFY(acc.SetValueByName(pTrackObj, "GlobalName", szName).Succeeded(), "");

  // the neutral value, so adding the track changes nothing until a second key is set
  const double fNeutral = (kind == plSequenceGlobalTrackKind::TimeDilation) ? 1.0 : 0.0;
  InsertCurveCpAt(trackGuid, (plInt64)m_uiScrubberTickPos, fNeutral);

  acc.FinishTransaction();
  return trackGuid;
}

bool plSequenceAssetDocument::HasGlobalTrack(plSequenceGlobalTrackKind::Enum kind, plStringView sName) const
{
  for (const plSequenceTrack* pTrack : GetProperties()->m_GlobalTracks)
  {
    if (pTrack->m_GlobalKind != kind)
      continue;

    if (kind != plSequenceGlobalTrackKind::ConsoleVariable || pTrack->m_sGlobalName.IsEqual_NoCase(sName))
      return true;
  }

  return false;
}

// ---- clip editing ------------------------------------------------------------

plUuid plSequenceAssetDocument::SplitClip(const plUuid& clipGuid, plUInt64 uiTick)
{
  const plDocumentObject* pClipObj = GetObjectManager()->GetObject(clipGuid);
  const plSequenceClip* pClip = GetClip(clipGuid);
  if (pClipObj == nullptr || pClip == nullptr || pClipObj->GetParent() == nullptr)
    return plUuid();

  const plUInt64 uiStart = pClip->m_uiStartTick;
  const plUInt64 uiEnd = uiStart + pClip->m_uiDurationTicks;
  if (uiTick <= uiStart || uiTick >= uiEnd)
    return plUuid();

  const plSequenceClipKind::Enum kind = pClip->m_Kind;
  const plUInt64 uiTrim = pClip->m_uiTrimStartTicks;
  const float fSpeed = pClip->m_fSpeed;

  plObjectCommandAccessor accessor(GetCommandHistory());
  plObjectAccessorBase& acc = accessor;
  acc.StartTransaction("Split Clip");

  plUuid newGuid;
  PL_VERIFY(acc.AddObjectByName(pClipObj->GetParent(), "Clips", -1, pClipObj->GetType(), newGuid).Succeeded(), "");
  const plDocumentObject* pNewObj = accessor.GetObject(newGuid);
  CopyClipValues(acc, pClipObj, pNewObj);

  PL_VERIFY(acc.SetValueByName(pNewObj, "StartTick", uiTick).Succeeded(), "");
  PL_VERIFY(acc.SetValueByName(pNewObj, "DurationTicks", uiEnd - uiTick).Succeeded(), "");
  PL_VERIFY(acc.SetValueByName(pNewObj, "BlendInTicks", (plUInt64)0).Succeeded(), "");

  // the second half carries on from the point of the animation or shot the cut went through
  if (const char* szTrim = TrimPropertyOf(kind))
  {
    const plUInt64 uiAdvance = (plUInt64)plMath::Max(0.0, (double)(uiTick - uiStart) * (double)fSpeed);
    PL_VERIFY(acc.SetValueByName(pNewObj, szTrim, uiTrim + uiAdvance).Succeeded(), "");
  }

  PL_VERIFY(acc.SetValueByName(pClipObj, "DurationTicks", uiTick - uiStart).Succeeded(), "");
  PL_VERIFY(acc.SetValueByName(pClipObj, "BlendOutTicks", (plUInt64)0).Succeeded(), "");

  acc.FinishTransaction();
  return newGuid;
}

plUuid plSequenceAssetDocument::DuplicateClip(const plUuid& clipGuid)
{
  const plDocumentObject* pClipObj = GetObjectManager()->GetObject(clipGuid);
  const plSequenceClip* pClip = GetClip(clipGuid);
  if (pClipObj == nullptr || pClip == nullptr || pClipObj->GetParent() == nullptr)
    return plUuid();

  const plUInt64 uiNewStart = pClip->m_uiStartTick + pClip->m_uiDurationTicks;

  plObjectCommandAccessor accessor(GetCommandHistory());
  plObjectAccessorBase& acc = accessor;
  acc.StartTransaction("Duplicate Clip");

  plUuid newGuid;
  PL_VERIFY(acc.AddObjectByName(pClipObj->GetParent(), "Clips", -1, pClipObj->GetType(), newGuid).Succeeded(), "");
  const plDocumentObject* pNewObj = accessor.GetObject(newGuid);
  CopyClipValues(acc, pClipObj, pNewObj);
  PL_VERIFY(acc.SetValueByName(pNewObj, "StartTick", uiNewStart).Succeeded(), "");

  acc.FinishTransaction();
  return newGuid;
}

void plSequenceAssetDocument::RippleDeleteClip(const plUuid& clipGuid)
{
  const plDocumentObject* pClipObj = GetObjectManager()->GetObject(clipGuid);
  const plSequenceClip* pClip = GetClip(clipGuid);
  if (pClipObj == nullptr || pClip == nullptr || pClipObj->GetParent() == nullptr)
    return;

  const plDocumentObject* pOwnerObj = pClipObj->GetParent();
  const plSequenceClipKind::Enum kind = pClip->m_Kind;
  const plUInt64 uiStart = pClip->m_uiStartTick;
  const plUInt64 uiLength = pClip->m_uiDurationTicks;

  // the later clips of the same lane, found before anything is removed
  plHybridArray<plUuid, 16> later;
  plHybridArray<plUInt64, 16> laterStarts;

  const plInt32 iCount = pOwnerObj->GetTypeAccessor().GetCount("Clips");
  for (plInt32 i = 0; i < iCount; ++i)
  {
    const plVariant otherGuid = pOwnerObj->GetTypeAccessor().GetValue("Clips", i);
    if (!otherGuid.IsA<plUuid>() || otherGuid.Get<plUuid>() == clipGuid)
      continue;

    const plSequenceClip* pOther = GetClip(otherGuid.Get<plUuid>());
    if (pOther != nullptr && pOther->m_Kind == kind && pOther->m_uiStartTick >= uiStart)
    {
      later.PushBack(otherGuid.Get<plUuid>());
      laterStarts.PushBack(pOther->m_uiStartTick);
    }
  }

  plObjectCommandAccessor accessor(GetCommandHistory());
  plObjectAccessorBase& acc = accessor;
  acc.StartTransaction("Ripple Delete Clip");

  PL_VERIFY(acc.RemoveObject(pClipObj).Succeeded(), "");

  for (plUInt32 i = 0; i < later.GetCount(); ++i)
  {
    const plUInt64 uiNewStart = (laterStarts[i] > uiLength) ? plMath::Max(uiStart, laterStarts[i] - uiLength) : uiStart;
    PL_VERIFY(acc.SetValueByName(accessor.GetObject(later[i]), "StartTick", uiNewStart).Succeeded(), "");
  }

  acc.FinishTransaction();
}

void plSequenceAssetDocument::CopyClip(const plUuid& clipGuid)
{
  const plDocumentObject* pClipObj = GetObjectManager()->GetObject(clipGuid);
  if (pClipObj == nullptr || !pClipObj->GetType()->IsDerivedFrom<plSequenceClip>())
    return;

  m_ClipClipboard.m_pType = pClipObj->GetType();
  m_ClipClipboard.m_Properties.Clear();
  m_ClipClipboard.m_Values.Clear();

  plDynamicArray<const plAbstractProperty*> properties;
  pClipObj->GetType()->GetAllProperties(properties);

  for (const plAbstractProperty* pProp : properties)
  {
    if (pProp->GetCategory() != plPropertyCategory::Member || pProp->GetFlags().IsSet(plPropertyFlags::ReadOnly))
      continue;

    m_ClipClipboard.m_Properties.PushBack(pProp->GetPropertyName());
    m_ClipClipboard.m_Values.PushBack(pClipObj->GetTypeAccessor().GetValue(pProp->GetPropertyName()));
  }
}

plUuid plSequenceAssetDocument::PasteClip(const plUuid& ownerGuid, plUInt64 uiTick)
{
  const plDocumentObject* pOwnerObj = GetObjectManager()->GetObject(ownerGuid);
  if (pOwnerObj == nullptr || m_ClipClipboard.m_pType == nullptr)
    return plUuid();

  const bool bOwnerIsBinding = pOwnerObj->GetType() == plGetStaticRTTI<plSequenceBinding>();
  if (!bOwnerIsBinding && pOwnerObj != GetPropertyObject())
    return plUuid();

  // animation and activation clips act on an object, so the sequence itself cannot hold them
  const bool bNeedsObject =
    m_ClipClipboard.m_pType == plGetStaticRTTI<plSequenceAnimationClip>() || m_ClipClipboard.m_pType == plGetStaticRTTI<plSequenceActivationClip>();
  if (bNeedsObject && !bOwnerIsBinding)
    return plUuid();

  plObjectCommandAccessor accessor(GetCommandHistory());
  plObjectAccessorBase& acc = accessor;
  acc.StartTransaction("Paste Clip");

  plUuid newGuid;
  PL_VERIFY(acc.AddObjectByName(pOwnerObj, "Clips", -1, m_ClipClipboard.m_pType, newGuid).Succeeded(), "");
  const plDocumentObject* pNewObj = accessor.GetObject(newGuid);

  for (plUInt32 i = 0; i < m_ClipClipboard.m_Properties.GetCount(); ++i)
  {
    PL_VERIFY(acc.SetValueByName(pNewObj, m_ClipClipboard.m_Properties[i], m_ClipClipboard.m_Values[i]).Succeeded(), "");
  }

  PL_VERIFY(acc.SetValueByName(pNewObj, "StartTick", uiTick).Succeeded(), "");

  // the lane the clip is drawn on has to be showing
  const plInt64 iKind = pNewObj->GetTypeAccessor().GetValue("Kind").ConvertTo<plInt64>();
  AddClipLane(ownerGuid, static_cast<plSequenceClipKind::Enum>(iKind));

  acc.FinishTransaction();
  return newGuid;
}

// ---- mute, lock, solo, folders -------------------------------------------------

void plSequenceAssetDocument::SetRowFlag(const plUuid& objectGuid, const char* szFlag, bool bValue)
{
  const plDocumentObject* pObj = GetObjectManager()->GetObject(objectGuid);
  if (pObj == nullptr || pObj->GetType()->FindPropertyByName(szFlag) == nullptr)
    return;

  plStringBuilder sWhat;
  sWhat.Set("Set ", szFlag);

  plObjectCommandAccessor accessor(GetCommandHistory());
  plObjectAccessorBase& acc = accessor;
  acc.StartTransaction(sWhat);
  PL_VERIFY(acc.SetValueByName(pObj, szFlag, bValue).Succeeded(), "");
  acc.FinishTransaction();
}

bool plSequenceAssetDocument::GetRowFlag(const plUuid& objectGuid, const char* szFlag) const
{
  const plDocumentObject* pObj = GetObjectManager()->GetObject(objectGuid);
  if (pObj == nullptr || pObj->GetType()->FindPropertyByName(szFlag) == nullptr)
    return false;

  return pObj->GetTypeAccessor().GetValue(szFlag).ConvertTo<bool>();
}

bool plSequenceAssetDocument::IsAnythingSoloed() const
{
  const plSequenceData* pData = GetProperties();
  if (!pData->m_SoloLanes.IsEmpty())
    return true;

  for (const plSequenceTrack* pTrack : pData->m_GlobalTracks)
  {
    if (pTrack->m_bSolo)
      return true;
  }

  for (const plSequenceBinding* pBinding : pData->m_Bindings)
  {
    if (pBinding->m_bSolo || !pBinding->m_SoloLanes.IsEmpty())
      return true;

    for (const plSequenceTrack* pTrack : pBinding->m_Tracks)
    {
      if (pTrack->m_bSolo)
        return true;
    }
  }

  return false;
}

bool plSequenceAssetDocument::IsTrackPreviewed(const plSequenceBinding* pBinding, const plSequenceTrack* pTrack) const
{
  if (pTrack->m_bMuted || (pBinding != nullptr && pBinding->m_bMuted))
    return false;

  if (!IsAnythingSoloed())
    return true;

  return pTrack->m_bSolo || (pBinding != nullptr && pBinding->m_bSolo);
}

bool plSequenceAssetDocument::IsClipPreviewed(const plSequenceBinding* pBinding, const plSequenceClip* pClip) const
{
  if (pClip->m_bMuted || (pBinding != nullptr && pBinding->m_bMuted))
    return false;

  if (!IsAnythingSoloed())
    return true;

  if (pBinding != nullptr && pBinding->m_bSolo)
    return true;

  const plDynamicArray<plUInt8>& soloLanes = pBinding != nullptr ? pBinding->m_SoloLanes : GetProperties()->m_SoloLanes;
  return soloLanes.Contains(static_cast<plUInt8>(pClip->m_Kind.GetValue()));
}

void plSequenceAssetDocument::SetLaneSolo(const plUuid& ownerGuid, plUInt8 uiLaneKind, bool bSolo)
{
  const plDocumentObject* pOwnerObj = GetObjectManager()->GetObject(ownerGuid);
  if (pOwnerObj == nullptr || pOwnerObj->GetType()->FindPropertyByName("SoloLanes") == nullptr)
    return;

  plInt32 iIndex = -1;
  const plInt32 iCount = pOwnerObj->GetTypeAccessor().GetCount("SoloLanes");
  for (plInt32 i = 0; i < iCount; ++i)
  {
    if (pOwnerObj->GetTypeAccessor().GetValue("SoloLanes", i).ConvertTo<plInt64>() == (plInt64)uiLaneKind)
      iIndex = i;
  }

  if ((iIndex >= 0) == bSolo)
    return;

  plObjectCommandAccessor accessor(GetCommandHistory());
  plObjectAccessorBase& acc = accessor;
  acc.StartTransaction("Set Solo");
  if (bSolo)
    PL_VERIFY(acc.InsertValueByName(pOwnerObj, "SoloLanes", uiLaneKind, -1).Succeeded(), "");
  else
    PL_VERIFY(acc.RemoveValueByName(pOwnerObj, "SoloLanes", iIndex).Succeeded(), "");
  acc.FinishTransaction();
}

bool plSequenceAssetDocument::IsLaneSoloed(const plUuid& ownerGuid, plUInt8 uiLaneKind) const
{
  const plDocumentObject* pOwnerObj = GetObjectManager()->GetObject(ownerGuid);
  if (pOwnerObj == nullptr || pOwnerObj->GetType()->FindPropertyByName("SoloLanes") == nullptr)
    return false;

  const plInt32 iCount = pOwnerObj->GetTypeAccessor().GetCount("SoloLanes");
  for (plInt32 i = 0; i < iCount; ++i)
  {
    if (pOwnerObj->GetTypeAccessor().GetValue("SoloLanes", i).ConvertTo<plInt64>() == (plInt64)uiLaneKind)
      return true;
  }

  return false;
}

bool plSequenceAssetDocument::IsLocked(const plUuid& objectGuid) const
{
  // a key belongs to a curve, the curve to a track, the track to a binding: any of them may carry the lock
  for (const plDocumentObject* pObj = GetObjectManager()->GetObject(objectGuid); pObj != nullptr; pObj = pObj->GetParent())
  {
    if (pObj->GetType() == nullptr || pObj->GetType()->FindPropertyByName("Locked") == nullptr)
      continue;

    if (pObj->GetTypeAccessor().GetValue("Locked").ConvertTo<bool>())
      return true;
  }

  return false;
}

void plSequenceAssetDocument::SetBindingFolder(const plUuid& bindingGuid, plStringView sFolder)
{
  const plDocumentObject* pBindingObj = GetObjectManager()->GetObject(bindingGuid);
  if (pBindingObj == nullptr || pBindingObj->GetType() != plGetStaticRTTI<plSequenceBinding>())
    return;

  plStringBuilder sName = sFolder;
  sName.Trim(" \t");

  plObjectCommandAccessor accessor(GetCommandHistory());
  plObjectAccessorBase& acc = accessor;
  acc.StartTransaction("Move To Folder");
  PL_VERIFY(acc.SetValueByName(pBindingObj, "Folder", sName.GetData()).Succeeded(), "");
  acc.FinishTransaction();
}

// ---- playback range ------------------------------------------------------------

void plSequenceAssetDocument::SetPlaybackRange(plUInt64 uiStartTick, plUInt64 uiEndTick)
{
  const plUInt64 uiDuration = GetDurationTicks();
  uiStartTick = plMath::Min(uiStartTick, uiDuration);

  // an end at or before the start is no end at all
  if (uiEndTick != 0 && (uiEndTick <= uiStartTick || uiEndTick >= uiDuration))
    uiEndTick = 0;

  plObjectCommandAccessor accessor(GetCommandHistory());
  plObjectAccessorBase& acc = accessor;
  acc.StartTransaction("Set Playback Range");
  PL_VERIFY(acc.SetValueByName(GetPropertyObject(), "RangeStartTicks", uiStartTick).Succeeded(), "");
  PL_VERIFY(acc.SetValueByName(GetPropertyObject(), "RangeEndTicks", uiEndTick).Succeeded(), "");
  acc.FinishTransaction();
}

plUInt64 plSequenceAssetDocument::GetRangeStartTick() const
{
  const plUInt64 uiDuration = GetDurationTicks();
  const plUInt64 uiStart = GetProperties()->m_uiRangeStartTicks;
  return (uiStart < uiDuration) ? uiStart : 0;
}

plUInt64 plSequenceAssetDocument::GetRangeEndTick() const
{
  const plUInt64 uiDuration = GetDurationTicks();
  const plUInt64 uiEnd = GetProperties()->m_uiRangeEndTicks;

  if (uiEnd == 0 || uiEnd > uiDuration || uiEnd <= GetRangeStartTick())
    return uiDuration;

  return uiEnd;
}

bool plSequenceAssetDocument::HasPlaybackRange() const
{
  return GetRangeStartTick() != 0 || GetRangeEndTick() != GetDurationTicks();
}

// ---- navigation ------------------------------------------------------------------

bool plSequenceAssetDocument::FindNeighbourTick(plUInt64 uiTick, bool bForward, plArrayPtr<const plUuid> tracks, plUInt64& out_uiTick) const
{
  bool bFound = false;
  plUInt64 uiBest = 0;

  auto consider = [&](plInt64 iCandidate)
  {
    if (iCandidate < 0)
      return;

    const plUInt64 uiCandidate = (plUInt64)iCandidate;
    if (bForward ? (uiCandidate <= uiTick) : (uiCandidate >= uiTick))
      return;

    if (!bFound || (bForward ? (uiCandidate < uiBest) : (uiCandidate > uiBest)))
    {
      bFound = true;
      uiBest = uiCandidate;
    }
  };

  auto considerTrack = [&](const plSequenceTrack* pTrack)
  {
    for (const auto& cp : pTrack->m_FloatCurve.m_ControlPoints)
      consider(cp.m_iTick);

    for (const auto& cp : pTrack->m_ColorGradient.m_ColorCPs)
      consider(cp.m_iTick);
  };

  if (!tracks.IsEmpty())
  {
    for (const plUuid& trackGuid : tracks)
    {
      if (const plSequenceTrack* pTrack = GetTrack(trackGuid))
        considerTrack(pTrack);
    }
  }
  else
  {
    const plSequenceData* pData = GetProperties();

    auto considerClips = [&](const plDynamicArray<plSequenceClip*>& clips)
    {
      for (const plSequenceClip* pClip : clips)
      {
        consider((plInt64)pClip->m_uiStartTick);
        consider((plInt64)(pClip->m_uiStartTick + pClip->m_uiDurationTicks));
      }
    };

    for (const plSequenceBinding* pBinding : pData->m_Bindings)
    {
      for (const plSequenceTrack* pTrack : pBinding->m_Tracks)
        considerTrack(pTrack);

      considerClips(pBinding->m_Clips);

      for (const auto& cp : pBinding->m_EventTrack.m_ControlPoints)
        consider(cp.m_iTick);
    }

    for (const plSequenceTrack* pTrack : pData->m_GlobalTracks)
      considerTrack(pTrack);

    considerClips(pData->m_Clips);

    for (const plSequenceCameraCut* pCut : pData->m_CameraCuts)
      consider((plInt64)pCut->m_uiStartTick);

    for (const plSequenceMarker* pMarker : pData->m_Markers)
      consider((plInt64)pMarker->m_uiTick);

    for (const auto& cp : pData->m_EventTrack.m_ControlPoints)
      consider(cp.m_iTick);

    consider((plInt64)GetRangeStartTick());
    consider((plInt64)GetRangeEndTick());
    consider(0);
    consider((plInt64)GetDurationTicks());
  }

  if (bFound)
    out_uiTick = uiBest;

  return bFound;
}

// ---- validation --------------------------------------------------------------------

void plSequenceAssetDocument::Validate(plDynamicArray<plSequenceIssue>& out_issues) const
{
  out_issues.Clear();

  const plSequenceData* pData = GetProperties();
  const plUInt64 uiDuration = pData->m_uiDurationTicks;
  const bool bHasContext = GetContextObject() != nullptr;

  auto report = [&](plSequenceIssue::Severity severity, const plUuid& object, const plStringBuilder& sText)
  {
    plSequenceIssue& issue = out_issues.ExpandAndGetRef();
    issue.m_Severity = severity;
    issue.m_Object = object;
    issue.m_sText = sText;
  };

  plStringBuilder sText;

  if (uiDuration == 0)
  {
    sText = "The sequence has no length.";
    report(plSequenceIssue::Severity::Error, plUuid(), sText);
  }

  plStringBuilder sOwnGuid;
  plConversionUtils::ToString(GetGuid(), sOwnGuid);

  auto checkClips = [&](const plDocumentObject* pOwnerObj, plStringView sOwnerName)
  {
    const plInt32 iCount = pOwnerObj->GetTypeAccessor().GetCount("Clips");
    for (plInt32 c = 0; c < iCount; ++c)
    {
      const plVariant clipGuidVar = pOwnerObj->GetTypeAccessor().GetValue("Clips", c);
      if (!clipGuidVar.IsA<plUuid>())
        continue;

      const plUuid clipGuid = clipGuidVar.Get<plUuid>();
      const plSequenceClip* pClip = GetClip(clipGuid);
      if (pClip == nullptr || pClip->m_bMuted)
        continue;

      const double fSeconds = (double)pClip->m_uiDurationTicks / (double)plSequenceTicksPerSecond;
      const double fStartSeconds = (double)pClip->m_uiStartTick / (double)plSequenceTicksPerSecond;

      const char* szKind = "Clip";
      bool bNeedsPayload = false;
      switch (pClip->m_Kind)
      {
        case plSequenceClipKind::AudioTrigger:
          szKind = "Audio clip";
          bNeedsPayload = true;
          break;
        case plSequenceClipKind::AnimationClip:
          szKind = "Animation clip";
          bNeedsPayload = true;
          break;
        case plSequenceClipKind::SubSequence:
          szKind = "Shot";
          bNeedsPayload = true;
          break;
        case plSequenceClipKind::DialogueLine:
          szKind = "Dialogue line";
          break;
        case plSequenceClipKind::Activation:
          szKind = "Activation span";
          break;
        default:
          break;
      }

      if (bNeedsPayload && pClip->m_sPayload.IsEmpty())
      {
        sText.SetFormat("{} at {}s on '{}' has nothing to play.", szKind, plArgF(fStartSeconds, 2), sOwnerName);
        report(plSequenceIssue::Severity::Error, clipGuid, sText);
      }

      if (pClip->m_uiDurationTicks == 0)
      {
        sText.SetFormat("{} at {}s on '{}' has no length.", szKind, plArgF(fStartSeconds, 2), sOwnerName);
        report(plSequenceIssue::Severity::Error, clipGuid, sText);
      }

      if (pClip->m_uiStartTick >= uiDuration)
      {
        sText.SetFormat("{} at {}s on '{}' starts after the sequence ends and never plays.", szKind, plArgF(fStartSeconds, 2), sOwnerName);
        report(plSequenceIssue::Severity::Warning, clipGuid, sText);
      }
      else if (pClip->m_uiStartTick + pClip->m_uiDurationTicks > uiDuration)
      {
        sText.SetFormat("{} at {}s on '{}' runs past the end of the sequence and is cut short.", szKind, plArgF(fStartSeconds, 2), sOwnerName);
        report(plSequenceIssue::Severity::Warning, clipGuid, sText);
      }

      if (pClip->m_Kind == plSequenceClipKind::SubSequence && !pClip->m_sPayload.IsEmpty() && pClip->m_sPayload.IsEqual_NoCase(sOwnGuid))
      {
        sText.SetFormat("Shot at {}s plays this sequence itself.", plArgF(fStartSeconds, 2));
        report(plSequenceIssue::Severity::Error, clipGuid, sText);
      }

      if (pClip->m_Kind == plSequenceClipKind::DialogueLine)
      {
        if (pClip->m_sPayload.IsEmpty() && pClip->m_sText.IsEmpty())
        {
          sText.SetFormat("Dialogue line at {}s has neither a text key nor text.", plArgF(fStartSeconds, 2));
          report(plSequenceIssue::Severity::Warning, clipGuid, sText);
        }

        const plUInt32 uiChars = pClip->m_sText.GetCharacterCount();
        if (fSeconds > 0.0 && (double)uiChars / fSeconds > plSequenceMaxReadingSpeed)
        {
          sText.SetFormat("Dialogue line at {}s is too fast to read: {} characters in {}s.", plArgF(fStartSeconds, 2), uiChars, plArgF(fSeconds, 1));
          report(plSequenceIssue::Severity::Warning, clipGuid, sText);
        }
      }
    }
  };

  const plDocumentObject* pPropObj = const_cast<plSequenceAssetDocument*>(this)->GetPropertyObject();
  checkClips(pPropObj, "the sequence");

  const plInt32 iBindingCount = pPropObj->GetTypeAccessor().GetCount("Bindings");
  for (plInt32 b = 0; b < iBindingCount; ++b)
  {
    const plVariant bindingGuidVar = pPropObj->GetTypeAccessor().GetValue("Bindings", b);
    if (!bindingGuidVar.IsA<plUuid>())
      continue;

    const plUuid bindingGuid = bindingGuidVar.Get<plUuid>();
    const plDocumentObject* pBindingObj = GetObjectManager()->GetObject(bindingGuid);
    auto native = m_Context.GetObjectByGUID(bindingGuid);
    if (pBindingObj == nullptr || native.m_pObject == nullptr || native.m_pType != plGetStaticRTTI<plSequenceBinding>())
      continue;

    const plSequenceBinding* pBinding = static_cast<const plSequenceBinding*>(native.m_pObject);
    if (pBinding->m_bMuted)
      continue; // not part of the compiled sequence

    if (pBinding->m_sSpawnPrefab.IsEmpty())
    {
      if (pBinding->m_sObjectSearchSequence.IsEmpty())
      {
        sText.SetFormat("'{}' is bound to nothing.", pBinding->m_sName);
        report(plSequenceIssue::Severity::Error, bindingGuid, sText);
      }
      else if (bHasContext && ResolveBindingObject(bindingGuid) == nullptr)
      {
        sText.SetFormat("'{}' finds no object at '{}' in the scene.", pBinding->m_sName, pBinding->m_sObjectSearchSequence);
        report(plSequenceIssue::Severity::Error, bindingGuid, sText);
      }
    }

    if (pBinding->m_Tracks.IsEmpty() && pBinding->m_Clips.IsEmpty() && pBinding->m_EventTrack.m_ControlPoints.IsEmpty())
    {
      sText.SetFormat("'{}' has no tracks, clips or events.", pBinding->m_sName);
      report(plSequenceIssue::Severity::Warning, bindingGuid, sText);
    }

    const plInt32 iTrackCount = pBindingObj->GetTypeAccessor().GetCount("Tracks");
    for (plInt32 t = 0; t < iTrackCount; ++t)
    {
      const plVariant trackGuidVar = pBindingObj->GetTypeAccessor().GetValue("Tracks", t);
      if (!trackGuidVar.IsA<plUuid>())
        continue;

      const plSequenceTrack* pTrack = GetTrack(trackGuidVar.Get<plUuid>());
      if (pTrack == nullptr || pTrack->m_bMuted)
        continue;

      if (pTrack->m_FloatCurve.m_ControlPoints.IsEmpty() && pTrack->m_ColorGradient.m_ColorCPs.IsEmpty())
      {
        sText.SetFormat("Track '{}' on '{}' has no keys.", pTrack->m_sPropertyPath, pBinding->m_sName);
        report(plSequenceIssue::Severity::Warning, trackGuidVar.Get<plUuid>(), sText);
      }
    }

    checkClips(pBindingObj, pBinding->m_sName);
  }

  const plInt32 iGlobalCount = pPropObj->GetTypeAccessor().GetCount("GlobalTracks");
  for (plInt32 t = 0; t < iGlobalCount; ++t)
  {
    const plVariant trackGuidVar = pPropObj->GetTypeAccessor().GetValue("GlobalTracks", t);
    if (!trackGuidVar.IsA<plUuid>())
      continue;

    const plSequenceTrack* pTrack = GetTrack(trackGuidVar.Get<plUuid>());
    if (pTrack == nullptr || pTrack->m_bMuted)
      continue;

    if (pTrack->m_GlobalKind == plSequenceGlobalTrackKind::ConsoleVariable && pTrack->m_sGlobalName.IsEmpty())
    {
      sText = "A Console Variable track names no variable.";
      report(plSequenceIssue::Severity::Error, trackGuidVar.Get<plUuid>(), sText);
    }

    if (pTrack->m_FloatCurve.m_ControlPoints.IsEmpty())
    {
      sText.SetFormat("The {} track has no keys.", GlobalTrackLabel(pTrack));
      report(plSequenceIssue::Severity::Warning, trackGuidVar.Get<plUuid>(), sText);
    }
  }

  const plInt32 iCutCount = pPropObj->GetTypeAccessor().GetCount("CameraCuts");
  for (plInt32 c = 0; c < iCutCount; ++c)
  {
    const plVariant cutGuidVar = pPropObj->GetTypeAccessor().GetValue("CameraCuts", c);
    if (!cutGuidVar.IsA<plUuid>())
      continue;

    const plUuid cutGuid = cutGuidVar.Get<plUuid>();
    const plDocumentObject* pCutObj = GetObjectManager()->GetObject(cutGuid);
    if (pCutObj == nullptr)
      continue;

    const plString sCamera = pCutObj->GetTypeAccessor().GetValue("CameraName").ConvertTo<plString>();
    const plUInt64 uiStart = pCutObj->GetTypeAccessor().GetValue("StartTick").ConvertTo<plUInt64>();
    const double fStartSeconds = (double)uiStart / (double)plSequenceTicksPerSecond;

    if (bHasContext && !CanResolveCameraCut(cutGuid))
    {
      sText.SetFormat("Camera cut at {}s finds no camera '{}' in the scene.", plArgF(fStartSeconds, 2), sCamera);
      report(plSequenceIssue::Severity::Error, cutGuid, sText);
    }

    if (uiStart >= uiDuration)
    {
      sText.SetFormat("Camera cut at {}s starts after the sequence ends.", plArgF(fStartSeconds, 2));
      report(plSequenceIssue::Severity::Warning, cutGuid, sText);
    }
  }
}

// ---- clip-state preview ------------------------------------------------------------

void plSequenceAssetDocument::SendClipStatePreview()
{
  if (GetEditorEngineConnection() == nullptr)
    return;

  auto send = [this](const char* szWhat, plStringView sValue)
  {
    plDocumentConfigMsgToEngine msg;
    msg.m_DocumentGuid = GetGuid();
    msg.m_sWhatToDo = szWhat;
    msg.m_sValue = sValue;
    GetEditorEngineConnection()->SendMessage(&msg);
  };

  const plUInt64 uiTick = EffectiveTick();
  const plSequenceData* pData = GetProperties();

  plMap<plUuid, plString> animWanted;
  plMap<plUuid, bool> activationWanted;

  const plDocumentObject* pPropObj = GetPropertyObject();
  const plInt32 iBindingCount = (GetContextObject() != nullptr) ? pPropObj->GetTypeAccessor().GetCount("Bindings") : 0;

  for (plInt32 b = 0; b < iBindingCount; ++b)
  {
    const plVariant bindingGuidVar = pPropObj->GetTypeAccessor().GetValue("Bindings", b);
    if (!bindingGuidVar.IsA<plUuid>())
      continue;

    auto native = m_Context.GetObjectByGUID(bindingGuidVar.Get<plUuid>());
    if (native.m_pObject == nullptr || native.m_pType != plGetStaticRTTI<plSequenceBinding>())
      continue;

    const plSequenceBinding* pBinding = static_cast<const plSequenceBinding*>(native.m_pObject);
    if (pBinding->m_Clips.IsEmpty())
      continue;

    const plDocumentObject* pBoundObj = ResolveBindingObject(bindingGuidVar.Get<plUuid>());
    if (pBoundObj == nullptr)
      continue;

    // the same descriptors and the same time maths the runtime player uses, so the preview shows what the game will
    plHybridArray<plSequenceClipDesc, 8> descs;
    for (const plSequenceClip* pClip : pBinding->m_Clips)
    {
      if (IsClipPreviewed(pBinding, pClip))
        FillClipDesc(pClip, descs.ExpandAndGetRef());
    }

    plHybridArray<const plSequenceClipDesc*, 8> descPtrs;
    for (const plSequenceClipDesc& desc : descs)
      descPtrs.PushBack(&desc);

    plHybridArray<plSequenceAnimSample, 4> samples;
    plSequenceClipEval::ComputeAnimationSamples(descPtrs.GetArrayPtr(), uiTick, samples);

    if (!samples.IsEmpty())
    {
      plStringBuilder sPose;
      for (const plSequenceAnimSample& sample : samples)
      {
        const plSequenceClipDesc& desc = *descPtrs[sample.m_uiClip];
        sPose.AppendFormat(";{}|{}|{}|{}", desc.m_sPayload, plArgF(sample.m_fWeight, 4), plArgF(sample.m_fLocalSeconds, 5), desc.m_bLoop ? 1 : 0);
      }

      animWanted[pBoundObj->GetGuid()] = sPose;
    }

    bool bHasActivation = false;
    const bool bActive = plSequenceClipEval::IsActiveAt(descPtrs.GetArrayPtr(), uiTick, bHasActivation);
    if (bHasActivation)
      activationWanted[pBoundObj->GetGuid()] = bActive;
  }

  plStringBuilder sGuid, sValue;

  // animation: "<object>;clip|weight|seconds|loop;..." poses the object, "<object>" alone hands it back
  for (auto it = m_LastAnimPreview.GetIterator(); it.IsValid(); ++it)
  {
    if (!animWanted.Contains(it.Key()))
    {
      plConversionUtils::ToString(it.Key(), sGuid);
      send("SequenceAnimPreview", sGuid);
    }
  }

  for (auto it = animWanted.GetIterator(); it.IsValid(); ++it)
  {
    const plString* pLast = m_LastAnimPreview.GetValue(it.Key());
    if (pLast != nullptr && *pLast == it.Value())
      continue;

    plConversionUtils::ToString(it.Key(), sGuid);
    sValue.Set(sGuid, it.Value());
    send("SequenceAnimPreview", sValue);
  }

  m_LastAnimPreview.Swap(animWanted);

  // activation: "<object>|1", "<object>|0", and "<object>|restore" once no activation clip drives it any more
  for (auto it = m_LastActivationPreview.GetIterator(); it.IsValid(); ++it)
  {
    if (!activationWanted.Contains(it.Key()))
    {
      plConversionUtils::ToString(it.Key(), sGuid);
      sValue.Set(sGuid, "|restore");
      send("SequenceActivationPreview", sValue);
    }
  }

  for (auto it = activationWanted.GetIterator(); it.IsValid(); ++it)
  {
    const bool* pLast = m_LastActivationPreview.GetValue(it.Key());
    if (pLast != nullptr && *pLast == it.Value())
      continue;

    plConversionUtils::ToString(it.Key(), sGuid);
    sValue.Set(sGuid, it.Value() ? "|1" : "|0");
    send("SequenceActivationPreview", sValue);
  }

  m_LastActivationPreview.Swap(activationWanted);

  // fade: "amount|r|g|b", empty for none. Where two fade tracks overlap, the stronger one shows.
  float fFade = 0.0f;
  plColor fadeColor = plColor::Black;
  for (const plSequenceTrack* pTrack : pData->m_GlobalTracks)
  {
    if (!IsTrackPreviewed(nullptr, pTrack) || pTrack->m_GlobalKind != plSequenceGlobalTrackKind::Fade || pTrack->m_FloatCurve.m_ControlPoints.IsEmpty())
      continue;

    const float fAmount = plMath::Clamp((float)pTrack->m_FloatCurve.Evaluate((plInt64)uiTick), 0.0f, 1.0f);
    if (fAmount > fFade)
    {
      fFade = fAmount;
      fadeColor = pTrack->m_GlobalColor;
    }
  }

  // camera cut transitions: a dip joins the fade cover, a dissolve, wipe or push is drawn by the engine process from
  // the two cuts' cameras
  plHybridArray<plSequenceCameraCutDesc, 8> cuts;
  plHybridArray<const plSequenceCameraCut*, 8> cutSources;
  CompileCameraCuts(pData, cuts, &cutSources);

  plSequenceTransitionState transition;
  plSequenceTransitionEval::Evaluate(cuts, uiTick, transition);

  if (transition.m_fDip > fFade)
  {
    fFade = transition.m_fDip;
    fadeColor = transition.m_DipColor;
  }

  plStringBuilder sTransition;
  if (transition.HasPicture())
  {
    // the context objects of the two cuts' cameras, which is what the engine process knows them by
    auto cameraGuid = [&](plInt32 iCut) -> plUuid
    {
      if (iCut < 0 || iCut >= (plInt32)cutSources.GetCount())
        return plUuid();

      const plDocumentObject* pCutObj = GetObjectManager()->GetObject(m_Context.GetObjectGUID(plGetStaticRTTI<plSequenceCameraCut>(), cutSources[iCut]));
      const plDocumentObject* pCamera = pCutObj != nullptr ? ResolveCutCameraObject(pCutObj) : nullptr;
      return pCamera != nullptr ? pCamera->GetGuid() : plUuid();
    };

    const plUuid outgoing = cameraGuid(transition.m_iOutgoingCut);
    const plUuid incoming = cameraGuid(transition.m_iIncomingCut);

    if (outgoing.IsValid())
    {
      plStringBuilder sOutgoing, sIncoming;
      plConversionUtils::ToString(outgoing, sOutgoing);
      if (incoming.IsValid())
        plConversionUtils::ToString(incoming, sIncoming);

      sTransition.SetFormat("{}|{}|{}|{}|{}|{}|{}", m_bPilotCamera ? 1 : 0, (plInt32)transition.m_Type, plArgF(transition.m_fProgress, 5),
        (plInt32)transition.m_Direction, plArgF(transition.m_fSoftness, 4), sOutgoing, sIncoming);
    }
  }

  if (sTransition != m_sLastTransitionPreview)
  {
    m_sLastTransitionPreview = sTransition;
    send("SequenceTransitionPreview", sTransition);
  }

  plStringBuilder sFade;
  if (fFade > 0.0f)
    sFade.SetFormat("{}|{}|{}|{}", plArgF(fFade, 4), plArgF(fadeColor.r, 4), plArgF(fadeColor.g, 4), plArgF(fadeColor.b, 4));

  if (sFade != m_sLastFadePreview)
  {
    m_sLastFadePreview = sFade;
    send("SequenceFadePreview", sFade);
  }
}
