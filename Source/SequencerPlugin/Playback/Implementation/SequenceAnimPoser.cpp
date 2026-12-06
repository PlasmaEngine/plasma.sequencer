#include <SequencerPlugin/SequencerPluginPCH.h>

#include <Core/World/GameObject.h>
#include <Core/World/World.h>
#include <GameEngine/Animation/Skeletal/AnimationControllerComponent.h>
#include <GameEngine/Animation/Skeletal/SimpleAnimationComponent.h>
#include <RendererCore/AnimationSystem/AnimPoseGenerator.h>
#include <RendererCore/AnimationSystem/Declarations.h>
#include <RendererCore/AnimationSystem/SkeletonResource.h>
#include <SequencerPlugin/Playback/SequenceAnimPoser.h>

plSequenceAnimPoser::plSequenceAnimPoser() = default;
plSequenceAnimPoser::~plSequenceAnimPoser() = default;

void plSequenceAnimPoser::TakeOver(plGameObject* pObject)
{
  if (m_bHolding)
    return;

  m_bHolding = true;

  // Both of these write a pose for the object every frame. Left running, whichever updates last wins and the
  // character flickers between the sequence's pose and its own.
  plSimpleAnimationComponent* pSimple = nullptr;
  if (pObject->TryGetComponentOfBaseType(pSimple) && pSimple->GetActiveFlag())
  {
    pSimple->SetActiveFlag(false);
    m_Suppressed.PushBack(pSimple->GetHandle());
  }

  plAnimationControllerComponent* pController = nullptr;
  if (pObject->TryGetComponentOfBaseType(pController) && pController->GetActiveFlag())
  {
    pController->SetActiveFlag(false);
    m_Suppressed.PushBack(pController->GetHandle());
  }
}

void plSequenceAnimPoser::Release(plWorld* pWorld)
{
  if (!m_bHolding)
    return;

  m_bHolding = false;

  for (const plComponentHandle& hComponent : m_Suppressed)
  {
    plComponent* pComponent = nullptr;
    if (pWorld->TryGetComponent(hComponent, pComponent))
    {
      pComponent->SetActiveFlag(true);
    }
  }

  m_Suppressed.Clear();
}

bool plSequenceAnimPoser::Apply(plGameObject* pObject, plArrayPtr<const Input> inputs)
{
  if (pObject == nullptr || inputs.IsEmpty())
    return false;

  // the animated mesh answers with the skeleton it renders with
  plMsgQueryAnimationSkeleton query;
  pObject->SendMessage(query);

  if (!query.m_hSkeleton.IsValid())
    return false;

  plResourceLock<plSkeletonResource> pSkeleton(query.m_hSkeleton, plResourceAcquireMode::BlockTillLoaded_NeverFail);
  if (pSkeleton.GetAcquireResult() != plResourceAcquireResult::Final)
    return false;

  if (m_pGenerator == nullptr)
  {
    // one generator for the poser's lifetime, so its sampling caches survive between frames
    m_pGenerator = PL_DEFAULT_NEW(plAnimPoseGenerator);
  }

  plAnimPoseGenerator& poseGen = *m_pGenerator;
  poseGen.Reset(pSkeleton.GetPointer(), pObject);

  auto& cmdCombine = poseGen.AllocCommandCombinePoses();

  float fTotalWeight = 0.0f;

  for (plUInt32 i = 0; i < inputs.GetCount(); ++i)
  {
    const Input& input = inputs[i];

    if (!input.m_hClip.IsValid() || input.m_fWeight <= 0.0f)
      continue;

    auto& cmdSample = poseGen.AllocCommandSampleTrack(i);
    cmdSample.m_hAnimationClip = input.m_hClip;
    cmdSample.m_fNormalizedSamplePos = input.m_fNormalizedPosition;
    cmdSample.m_fPreviousNormalizedSamplePos = input.m_fNormalizedPosition;
    cmdSample.m_EventSampling = plAnimPoseEventTrackSampleMode::None;

    cmdCombine.m_Inputs.PushBack(cmdSample.GetCommandID());
    cmdCombine.m_InputWeights.PushBack(input.m_fWeight);
    fTotalWeight += input.m_fWeight;
  }

  if (cmdCombine.m_Inputs.IsEmpty())
    return false;

  if (fTotalWeight < 0.999f)
  {
    // a clip blending in from nothing, or out to nothing, blends with the rest pose
    auto& cmdRest = poseGen.AllocCommandRestPose();
    cmdCombine.m_Inputs.PushBack(cmdRest.GetCommandID());
    cmdCombine.m_InputWeights.PushBack(1.0f - fTotalWeight);
  }

  auto& cmdL2M = poseGen.AllocCommandLocalToModelPose();
  cmdL2M.m_pSendLocalPoseMsgTo = pObject;
  cmdL2M.m_Inputs.PushBack(cmdCombine.GetCommandID());

  poseGen.SetFinalCommand(cmdL2M.GetCommandID());
  poseGen.UpdatePose(false);

  if (poseGen.GetCurrentPose().IsEmpty())
    return false;

  TakeOver(pObject);

  plMsgAnimationPoseUpdated msg;
  msg.m_pRootTransform = &pSkeleton->GetDescriptor().m_RootTransform;
  msg.m_pSkeleton = &pSkeleton->GetDescriptor().m_Skeleton;
  msg.m_ModelTransforms = poseGen.GetCurrentPose();

  // recursive, so bone attachments below the mesh follow the pose
  pObject->SendMessageRecursive(msg);

  return true;
}

PL_STATICLINK_FILE(SequencerPlugin, SequencerPlugin_Playback_Implementation_SequenceAnimPoser);
