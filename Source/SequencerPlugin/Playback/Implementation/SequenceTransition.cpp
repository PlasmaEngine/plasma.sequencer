#include <SequencerPlugin/SequencerPluginPCH.h>

#include <SequencerPlugin/Playback/SequenceTransition.h>

void plSequenceTransitionEval::GetWindow(const plSequenceCameraCutDesc& cut, plUInt64& out_uiStart, plUInt64& out_uiEnd)
{
  out_uiStart = cut.m_uiStartTick;
  out_uiEnd = cut.m_uiStartTick;

  if (cut.m_uiBlendInTicks == 0 || cut.m_Transition == plSequenceTransitionType::Cut)
    return;

  if (cut.m_Transition == plSequenceTransitionType::DipToColor)
  {
    const plUInt64 uiHalf = cut.m_uiBlendInTicks / 2;
    out_uiStart = cut.m_uiStartTick > uiHalf ? cut.m_uiStartTick - uiHalf : 0;
    out_uiEnd = cut.m_uiStartTick + (cut.m_uiBlendInTicks - uiHalf);
    return;
  }

  out_uiEnd = cut.m_uiStartTick + cut.m_uiBlendInTicks;
}

void plSequenceTransitionEval::Evaluate(plArrayPtr<const plSequenceCameraCutDesc> cuts, plUInt64 uiTick, plSequenceTransitionState& out_state)
{
  out_state = plSequenceTransitionState();

  // the last cut that has started is the one on screen
  plInt32 iActive = -1;
  for (plUInt32 i = 0; i < cuts.GetCount(); ++i)
  {
    if (cuts[i].m_uiStartTick <= uiTick)
      iActive = static_cast<plInt32>(i);
    else
      break;
  }

  if (iActive > 0)
  {
    const plSequenceCameraCutDesc& cut = cuts[iActive];
    if (plSequenceTransitionType::NeedsOutgoingPicture(cut.m_Transition) && cut.m_uiBlendInTicks > 0 && uiTick < cut.m_uiStartTick + cut.m_uiBlendInTicks)
    {
      const float fLerp = static_cast<float>(static_cast<double>(uiTick - cut.m_uiStartTick) / static_cast<double>(cut.m_uiBlendInTicks));

      out_state.m_Type = cut.m_Transition;
      out_state.m_iOutgoingCut = iActive - 1;
      out_state.m_iIncomingCut = iActive;
      out_state.m_fProgress = plSequenceBlendCurve::Apply(cut.m_TransitionEase, fLerp);
      out_state.m_Direction = cut.m_TransitionDirection;
      out_state.m_fSoftness = plMath::Clamp(cut.m_fTransitionSoftness, 0.0f, 1.0f);
    }
  }

  // A dip reaches back before its cut, so the next cut's dip can already have begun. Of two the stronger wins.
  for (plInt32 i = plMath::Max(iActive, 0); i <= iActive + 1 && i < static_cast<plInt32>(cuts.GetCount()); ++i)
  {
    const plSequenceCameraCutDesc& cut = cuts[i];
    if (cut.m_Transition != plSequenceTransitionType::DipToColor || cut.m_uiBlendInTicks == 0)
      continue;

    plUInt64 uiStart = 0, uiEnd = 0;
    GetWindow(cut, uiStart, uiEnd);
    if (uiTick < uiStart || uiTick >= uiEnd)
      continue;

    // full cover on the cut itself, none at the window's ends
    const double fHalf = uiTick < cut.m_uiStartTick ? static_cast<double>(cut.m_uiStartTick - uiStart) : static_cast<double>(uiEnd - cut.m_uiStartTick);
    const double fDistance = uiTick < cut.m_uiStartTick ? static_cast<double>(cut.m_uiStartTick - uiTick) : static_cast<double>(uiTick - cut.m_uiStartTick);
    const float fLerp = fHalf > 0.0 ? static_cast<float>(1.0 - fDistance / fHalf) : 1.0f;
    const float fDip = plSequenceBlendCurve::Apply(cut.m_TransitionEase, fLerp);

    if (fDip > out_state.m_fDip)
    {
      out_state.m_fDip = fDip;
      out_state.m_DipColor = cut.m_TransitionColor;
    }
  }
}

PL_STATICLINK_FILE(SequencerPlugin, SequencerPlugin_Playback_Implementation_SequenceTransition);
