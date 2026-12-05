#pragma once

#include <Core/World/Declarations.h>
#include <Foundation/Containers/HybridArray.h>
#include <Foundation/Types/UniquePtr.h>
#include <RendererCore/AnimationSystem/AnimationClipResource.h>
#include <SequencerPlugin/SequencerPluginDLL.h>

class plAnimPoseGenerator;
class plGameObject;
class plWorld;

/// \brief Poses one animated mesh from animation clips sampled at explicit positions.
///
/// This is what makes a sequence's animation clips time-accurate: the pose for a frame depends only on the playhead,
/// so scrubbing, seeking, pausing and playing backwards all show the frame the timeline says. The player and the
/// editor preview both pose through this.
///
/// While it poses an object it switches off that object's own animation components, which would otherwise write a
/// competing pose in the same frame, and Release() switches them back on.
class PL_SEQUENCER_DLL plSequenceAnimPoser
{
  PL_DISALLOW_COPY_AND_ASSIGN(plSequenceAnimPoser);

public:
  plSequenceAnimPoser();
  ~plSequenceAnimPoser();

  /// \brief One clip at one position, with its share of the pose.
  struct Input
  {
    plAnimationClipResourceHandle m_hClip;
    float m_fNormalizedPosition = 0.0f;
    float m_fWeight = 1.0f;
  };

  /// \brief Poses \a pObject from \a inputs. Weights that sum to less than 1 leave the remainder to the rest pose.
  ///
  /// Returns false when the object has no skeleton to pose (no animated mesh on it or below it) or no clip could
  /// be sampled, in which case nothing was changed.
  bool Apply(plGameObject* pObject, plArrayPtr<const Input> inputs);

  /// \brief Hands the object back to its own animation components. Safe to call when nothing was taken.
  void Release(plWorld* pWorld);

  bool IsHoldingObject() const { return m_bHolding; }

private:
  void TakeOver(plGameObject* pObject);

  plUniquePtr<plAnimPoseGenerator> m_pGenerator;
  plHybridArray<plComponentHandle, 2> m_Suppressed; ///< animation components switched off while the sequence poses
  bool m_bHolding = false;
};
