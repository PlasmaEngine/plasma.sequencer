#include <SequencerPlugin/SequencerPluginPCH.h>

#include <SequencerPlugin/Playback/SequenceClipEval.h>

void plSequenceClipEval::ComputeAnimationSamples(plArrayPtr<const plSequenceClipDesc* const> clips, plUInt64 uiTick, plHybridArray<plSequenceAnimSample, 4>& out_samples)
{
  out_samples.Clear();

  const double fTicksPerSecond = static_cast<double>(plSequenceTicksPerSecond);

  bool bAnyInside = false;

  for (const plSequenceClipDesc* pClip : clips)
  {
    if (pClip->m_Kind == plSequenceClipKind::AnimationClip && !pClip->m_sPayload.IsEmpty() && pClip->m_uiStartTick <= uiTick && uiTick < pClip->GetEndTick())
      bAnyInside = true;
  }

  for (plUInt32 i = 0; i < clips.GetCount(); ++i)
  {
    const plSequenceClipDesc& clip = *clips[i];

    if (clip.m_Kind != plSequenceClipKind::AnimationClip || clip.m_sPayload.IsEmpty() || clip.m_uiDurationTicks == 0)
      continue;

    if (uiTick < clip.m_uiStartTick)
      continue;

    const plUInt64 uiEnd = clip.GetEndTick();
    float fWeight = 1.0f;
    plUInt64 uiInto = uiTick - clip.m_uiStartTick;

    if (uiTick >= uiEnd)
    {
      // Past its end a clip only counts while it holds its last frame, and only when nothing else has taken over.
      if (!clip.m_bHoldLastFrame || bAnyInside)
        continue;

      // of several held clips, only the one that ended last holds
      bool bLatest = true;
      for (const plSequenceClipDesc* pOther : clips)
      {
        if (pOther != &clip && pOther->m_Kind == plSequenceClipKind::AnimationClip && pOther->m_bHoldLastFrame && pOther->GetEndTick() <= uiTick &&
            pOther->GetEndTick() > uiEnd)
        {
          bLatest = false;
          break;
        }
      }

      if (!bLatest)
        continue;

      uiInto = clip.m_uiDurationTicks;
    }
    else
    {
      if (clip.m_uiBlendInTicks > 0)
      {
        fWeight = plMath::Min(fWeight, static_cast<float>(static_cast<double>(uiInto) / static_cast<double>(clip.m_uiBlendInTicks)));
      }
      else
      {
        // No blend in of its own: an earlier clip still running under this one makes the overlap the cross-fade.
        plUInt64 uiOverlapEnd = 0;
        for (const plSequenceClipDesc* pOther : clips)
        {
          if (pOther == &clip || pOther->m_Kind != plSequenceClipKind::AnimationClip)
            continue;

          const bool bEarlier = pOther->m_uiStartTick < clip.m_uiStartTick || (pOther->m_uiStartTick == clip.m_uiStartTick && pOther < &clip);
          if (bEarlier && pOther->GetEndTick() > clip.m_uiStartTick && pOther->GetEndTick() < uiEnd)
            uiOverlapEnd = plMath::Max(uiOverlapEnd, pOther->GetEndTick());
        }

        if (uiOverlapEnd > clip.m_uiStartTick && uiTick < uiOverlapEnd)
        {
          fWeight = static_cast<float>(static_cast<double>(uiInto) / static_cast<double>(uiOverlapEnd - clip.m_uiStartTick));
        }
      }

      if (clip.m_uiBlendOutTicks > 0)
      {
        const plUInt64 uiLeft = uiEnd - uiTick;
        fWeight = plMath::Min(fWeight, static_cast<float>(static_cast<double>(uiLeft) / static_cast<double>(clip.m_uiBlendOutTicks)));
      }
    }

    fWeight = plMath::Clamp(fWeight, 0.0f, 1.0f);

    plSequenceAnimSample& sample = out_samples.ExpandAndGetRef();
    sample.m_uiClip = i;
    sample.m_fWeight = fWeight;
    sample.m_fLocalSeconds = (static_cast<double>(uiInto) * static_cast<double>(clip.m_fSpeed) + static_cast<double>(clip.m_uiTrimStartTicks)) / fTicksPerSecond;
  }

  if (out_samples.GetCount() < 2)
    return;

  // In a cross-fade the incoming clip's ramp decides the split: the clips under it share what it leaves.
  // The incoming clip is the one that started last.
  plUInt32 uiIncoming = 0;
  for (plUInt32 i = 1; i < out_samples.GetCount(); ++i)
  {
    if (clips[out_samples[i].m_uiClip]->m_uiStartTick >= clips[out_samples[uiIncoming].m_uiClip]->m_uiStartTick)
      uiIncoming = i;
  }

  const float fIncoming = out_samples[uiIncoming].m_fWeight;
  float fOthers = 0.0f;
  for (plUInt32 i = 0; i < out_samples.GetCount(); ++i)
  {
    if (i != uiIncoming)
      fOthers += out_samples[i].m_fWeight;
  }

  const float fRoom = 1.0f - fIncoming;
  if (fOthers > fRoom && fOthers > 0.0f)
  {
    const float fScale = fRoom / fOthers;
    for (plUInt32 i = 0; i < out_samples.GetCount(); ++i)
    {
      if (i != uiIncoming)
        out_samples[i].m_fWeight *= fScale;
    }
  }
}

float plSequenceClipEval::NormalizedPosition(const plSequenceClipDesc& clip, double fLocalSeconds, plTime animationDuration)
{
  const double fDuration = animationDuration.GetSeconds();
  if (fDuration <= 0.0)
    return 0.0f;

  double fNorm = fLocalSeconds / fDuration;

  if (clip.m_bLoop)
  {
    fNorm = fNorm - plMath::Floor(fNorm);
  }

  return static_cast<float>(plMath::Clamp(fNorm, 0.0, 1.0));
}

bool plSequenceClipEval::IsActiveAt(plArrayPtr<const plSequenceClipDesc* const> clips, plUInt64 uiTick, bool& out_bHasActivation)
{
  out_bHasActivation = false;
  bool bActive = false;

  for (const plSequenceClipDesc* pClip : clips)
  {
    if (pClip->m_Kind != plSequenceClipKind::Activation)
      continue;

    out_bHasActivation = true;

    if (uiTick >= pClip->m_uiStartTick && uiTick < pClip->GetEndTick())
      bActive = true;
  }

  return bActive;
}

plUInt64 plSequenceClipEval::SubFrameOffset(plUInt64 uiTicksPerFrame, plUInt32 uiSample, plUInt32 uiSamplesPerFrame, float fShutter)
{
  if (uiSamplesPerFrame <= 1 || uiSample == 0)
    return 0;

  const double fOpen = static_cast<double>(uiTicksPerFrame) * static_cast<double>(plMath::Clamp(fShutter, 0.0f, 1.0f));
  return static_cast<plUInt64>(fOpen * static_cast<double>(uiSample) / static_cast<double>(uiSamplesPerFrame));
}

PL_STATICLINK_FILE(SequencerPlugin, SequencerPlugin_Playback_Implementation_SequenceClipEval);
