#pragma once

#include <SequencerPlugin/Resources/SequenceResource.h>
#include <SequencerPlugin/SequencerPluginDLL.h>

/// \brief What the camera cut transitions show at one tick.
///
/// A picture transition (dissolve, wipe, push) mixes the outgoing cut's picture over the incoming one. A dip covers
/// the view with a colour, which the fade cover draws. Both can be up at once when a dip starts while a dissolve is
/// still running.
struct PL_SEQUENCER_DLL plSequenceTransitionState
{
  plEnum<plSequenceTransitionType> m_Type; ///< the picture transition; Cut when none is running
  plInt32 m_iOutgoingCut = -1;             ///< index of the cut being left, -1 when no picture transition runs
  plInt32 m_iIncomingCut = -1;             ///< index of the cut being entered
  float m_fProgress = 0.0f;                ///< eased, 0 shows only the outgoing picture and 1 only the incoming one
  plEnum<plSequenceTransitionDirection> m_Direction;
  float m_fSoftness = 0.0f;

  float m_fDip = 0.0f; ///< how much a dip covers the view, 0..1
  plColor m_DipColor = plColor::Black;

  bool HasPicture() const { return m_iOutgoingCut >= 0; }
};

/// \brief The time maths of camera cut transitions, kept free of the world so the player, the editor preview and
/// the tests share it.
struct PL_SEQUENCER_DLL plSequenceTransitionEval
{
  /// \brief The transitions at \a uiTick. \a cuts are sorted by start tick.
  ///
  /// A dissolve, wipe or push into a cut starts at the cut's start and lasts its length; the first cut has no picture
  /// before it, so its picture transition is dropped. A dip is centred on the cut's start: the outgoing picture fades
  /// to the colour over the first half and the incoming one fades in over the second. Cuts and camera blends show
  /// nothing here; the player moves the camera for a blend.
  static void Evaluate(plArrayPtr<const plSequenceCameraCutDesc> cuts, plUInt64 uiTick, plSequenceTransitionState& out_state);

  /// \brief The tick range the transition into a cut covers, for drawing it on the timeline. Empty for a cut.
  static void GetWindow(const plSequenceCameraCutDesc& cut, plUInt64& out_uiStart, plUInt64& out_uiEnd);
};
