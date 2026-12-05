#include <SequencerPlugin/SequencerPluginPCH.h>

#include <Core/ActorSystem/Actor.h>
#include <Core/ActorSystem/ActorPluginWindow.h>
#include <Core/GameApplication/WindowOutputTargetBase.h>
#include <Core/ResourceManager/ResourceManager.h>
#include <Core/World/World.h>
#include <Foundation/Utilities/CommandLineUtils.h>
#include <GameEngine/GameState/GameState.h>
#include <RendererCore/RenderWorld/RenderWorld.h>
#include <SequencerPlugin/Capture/SequenceRenderHost.h>
#include <SequencerPlugin/Components/SequencePlayerComponent.h>
#include <SequencerPlugin/Resources/SequenceResource.h>
#include <Texture/Image/Image.h>
#include <Texture/Image/ImageUtils.h>

plUniquePtr<plSequenceRenderHost> plSequenceRenderHost::s_pInstance;

namespace
{
  /// Application frames a freshly loaded scene is left alone for before the first job poses anything.
  constexpr plUInt32 s_uiSceneSettleFrames = 8;

  plTime TickToTime(plUInt64 uiTick)
  {
    return plTime::MakeFromSeconds(static_cast<double>(uiTick) / static_cast<double>(plSequenceTicksPerSecond));
  }
} // namespace

void plSequenceRenderHost::InstallIfRequested()
{
  if (s_pInstance != nullptr)
    return;

  const plCommandLineUtils& cmd = *plCommandLineUtils::GetGlobalInstance();
  if (!plSequenceRenderQueue::IsRenderRequested(cmd))
    return;

  if (plGameApplicationBase::GetGameApplicationBaseInstance() == nullptr)
    return;

  plUniquePtr<plSequenceRenderHost> pHost(PL_DEFAULT_NEW(plSequenceRenderHost));

  plStringBuilder sError;
  if (plSequenceRenderQueue::JobsFromCommandLine(cmd, pHost->m_Jobs, sError).Failed())
  {
    plLog::Error("Sequence render: {0}", sError);
    pHost->m_State = State::Done;
    pHost->m_uiFailedJobs = 1;
  }
  else
  {
    plLog::Info("Sequence render: {0} job(s) from the command line.", pHost->m_Jobs.GetCount());
  }

  s_pInstance = std::move(pHost);
}

void plSequenceRenderHost::Uninstall()
{
  s_pInstance.Clear();
}

bool plSequenceRenderHost::IsActive()
{
  return s_pInstance != nullptr && s_pInstance->m_State != State::Done;
}

plSequenceRenderHost::plSequenceRenderHost()
{
  plGameApplicationBase::GetGameApplicationBaseInstance()->m_ExecutionEvents.AddEventHandler(plMakeDelegate(&plSequenceRenderHost::OnExecutionEvent, this));
}

plSequenceRenderHost::~plSequenceRenderHost()
{
  if (m_Capture.IsCapturing())
    m_Capture.Abort();

  m_CVars.Restore();

  if (plGameApplicationBase* pApp = plGameApplicationBase::GetGameApplicationBaseInstance())
    pApp->m_ExecutionEvents.RemoveEventHandler(plMakeDelegate(&plSequenceRenderHost::OnExecutionEvent, this));
}

void plSequenceRenderHost::OnExecutionEvent(const plGameApplicationExecutionEvent& e)
{
  if (e.m_Type == plGameApplicationExecutionEvent::Type::BeforeWorldUpdates)
    BeforeWorldUpdates();
  else if (e.m_Type == plGameApplicationExecutionEvent::Type::BeforePresent)
    BeforePresent();
}

plGameState* plSequenceRenderHost::GetGameState() const
{
  return plDynamicCast<plGameState*>(plGameApplicationBase::GetGameApplicationBaseInstance()->GetActiveGameState());
}

bool plSequenceRenderHost::IsSceneReady(plGameState* pState) const
{
  return pState->GetMainWorld() != nullptr && !pState->IsLoadingSceneInBackground() && !pState->IsInLoadingScreen();
}

void plSequenceRenderHost::BeforeWorldUpdates()
{
  plGameState* pState = GetGameState();
  if (pState == nullptr)
    return; // the game state is not up yet

  switch (m_State)
  {
    case State::NextJob:
    {
      while (m_uiJob < m_Jobs.GetCount() && !m_Jobs[m_uiJob].m_bEnabled)
        ++m_uiJob;

      if (m_uiJob >= m_Jobs.GetCount())
      {
        Quit();
        return;
      }

      m_bSceneRequested = false;
      m_State = State::WaitForScene;
      break;
    }

    case State::WaitForScene:
    {
      if (!IsSceneReady(pState))
        return;

      const plSequenceRenderJob& job = m_Jobs[m_uiJob];

      if (!job.m_sScene.IsEmpty() && !m_bSceneRequested)
      {
        plLog::Info("Sequence render: loading scene '{0}'.", job.m_sScene);
        pState->LoadScene(job.m_sScene, {}, {}, plTransform::MakeIdentity());
        m_bSceneRequested = true;
        return;
      }

      m_uiSettleFrames = s_uiSceneSettleFrames;
      m_State = State::Settle;
      break;
    }

    case State::Settle:
    {
      if (!IsSceneReady(pState))
      {
        // the scene load only started after it was asked for
        m_uiSettleFrames = s_uiSceneSettleFrames;
        return;
      }

      if (m_uiSettleFrames > 0)
      {
        --m_uiSettleFrames;
        return;
      }

      if (BeginJob(pState).Failed())
        return;

      m_State = State::Render;
      PoseFrame(m_pWorld);
      break;
    }

    case State::Render:
    {
      if (pState->GetMainWorld() != m_pWorld)
      {
        m_pWorld = nullptr;
        FailJob("the scene changed while the sequence was rendering");
        return;
      }

      if (m_uiHeld == 0)
        PoseFrame(m_pWorld);

      break;
    }

    case State::Done:
      break;
  }
}

plResult plSequenceRenderHost::BeginJob(plGameState* pState)
{
  const plSequenceRenderJob& job = m_Jobs[m_uiJob];

  plSequenceResourceHandle hSequence = plResourceManager::LoadResource<plSequenceResource>(job.m_sSequence);

  plUInt64 uiDurationTicks = 0;
  m_CutTicks.Clear();
  {
    plResourceLock<plSequenceResource> pSequence(hSequence, plResourceAcquireMode::BlockTillLoaded_NeverFail);
    if (pSequence.GetAcquireResult() != plResourceAcquireResult::Final)
    {
      plStringBuilder sReason;
      sReason.SetFormat("the sequence '{0}' could not be loaded", job.m_sSequence);
      FailJob(sReason);
      return PL_FAILURE;
    }

    const plSequenceResourceDescriptor& desc = pSequence->GetDescriptor();
    uiDurationTicks = desc.m_uiDurationTicks;

    for (const plSequenceCameraCutDesc& cut : desc.m_CameraCuts)
      m_CutTicks.PushBack(cut.m_uiStartTick);
  }

  m_CVars.Apply(job.m_CVars);

  if (m_Capture.Begin(job.m_Capture, uiDurationTicks).Failed())
  {
    FailJob("the output could not be prepared (folder or encoder)");
    return PL_FAILURE;
  }

  m_pWorld = pState->GetMainWorld();
  m_uiHoldFrames = plRenderWorld::GetUseMultithreadedRendering() ? 2 : 1;
  m_uiHeld = 0;
  m_uiNextCut = 0;
  m_bWarnedScale = false;

  const plUInt32 uiSamples = plMath::Max<plUInt32>(1, job.m_Capture.m_uiSamplesPerFrame);
  const plUInt32 uiStepsPerSecond = plMath::Max<plUInt32>(1, job.m_Capture.m_uiFramesPerSecond) * uiSamples * m_uiHoldFrames;

  {
    PL_LOCK(m_pWorld->GetWriteMarker());

    m_OriginalFixedStep = m_pWorld->GetClock().GetFixedTimeStep();
    m_pWorld->GetClock().SetFixedTimeStep(plTime::MakeFromSeconds(1.0 / static_cast<double>(uiStepsPerSecond)));

    plGameObjectDesc objectDesc;
    objectDesc.m_sName.Assign("SequenceRender");

    plGameObject* pObject = nullptr;
    m_hPlayerObject = m_pWorld->CreateObject(objectDesc, pObject);

    plSequencePlayerComponent* pPlayer = nullptr;
    plSequencePlayerComponent::CreateComponent(pObject, pPlayer);
    pPlayer->m_bPlayOnStart = false;
    pPlayer->m_bLoop = false;
    pPlayer->SetSequence(hSequence);

    // Play takes the view and creates the bindings; from then on the capture poses the player, not the clock.
    pPlayer->Play();
    pPlayer->Pause();
  }

  plLog::Info("Sequence render: '{0}' - {1} frames at {2}x{3}, {4} fps, into '{5}'.", job.m_sName, m_Capture.GetTotalFrames(),
    job.m_Capture.m_uiWidth, job.m_Capture.m_uiHeight, job.m_Capture.m_uiFramesPerSecond, job.m_Capture.m_sOutputFolder);

  return PL_SUCCESS;
}

void plSequenceRenderHost::PoseFrame(plWorld* pWorld)
{
  const plUInt64 uiTick = m_Capture.GetCurrentTick();

  // every cut the capture reaches gets its warm-up frames, so a shot does not open on the previous shot's history
  bool bCut = false;
  while (m_uiNextCut < m_CutTicks.GetCount() && m_CutTicks[m_uiNextCut] <= m_Capture.GetFrameTick())
  {
    bCut = true;
    ++m_uiNextCut;
  }

  if (bCut && m_Capture.GetSampleIndex() == 0 && !m_Capture.IsWarmUpFrame())
    m_Capture.NotifyCameraCut();

  PL_LOCK(pWorld->GetWriteMarker());

  plGameObject* pObject = nullptr;
  if (!pWorld->TryGetObject(m_hPlayerObject, pObject))
    return;

  plSequencePlayerComponent* pPlayer = nullptr;
  if (pObject->TryGetComponentOfBaseType(pPlayer))
    pPlayer->SetPlaybackTime(TickToTime(uiTick));
}

void plSequenceRenderHost::BeforePresent()
{
  if (m_State != State::Render)
    return;

  // the image of a pose reaches the window after it was held for the frames the renderer lags behind
  ++m_uiHeld;
  if (m_uiHeld < m_uiHoldFrames)
    return;

  m_uiHeld = 0;

  plGameState* pState = GetGameState();
  plActor* pActor = pState != nullptr ? pState->GetMainWindowActor() : nullptr;
  plActorPluginWindow* pWindow = pActor != nullptr ? pActor->GetPlugin<plActorPluginWindow>() : nullptr;
  plWindowOutputTargetBase* pOutput = pWindow != nullptr ? pWindow->GetOutputTarget() : nullptr;

  if (pOutput == nullptr)
  {
    FailJob("the application has no window image to read");
    return;
  }

  plImage image;
  if (pOutput->CaptureImage(image).Failed())
  {
    FailJob("the window image could not be read back");
    return;
  }

  const plSequenceCaptureDesc& desc = m_Jobs[m_uiJob].m_Capture;

  if (image.GetWidth() != desc.m_uiWidth || image.GetHeight() != desc.m_uiHeight)
  {
    if (!m_bWarnedScale)
    {
      plLog::Warning("Sequence render: the window is {0}x{1}, the job asks for {2}x{3}. Frames are scaled; start the application at the job's size for a sharp result.",
        image.GetWidth(), image.GetHeight(), desc.m_uiWidth, desc.m_uiHeight);
      m_bWarnedScale = true;
    }

    plImage scaled;
    if (plImageUtils::Scale(image, scaled, desc.m_uiWidth, desc.m_uiHeight).Failed())
    {
      FailJob("the window image could not be scaled to the job's size");
      return;
    }

    image.ResetAndMove(std::move(scaled));
  }

  if (m_Capture.SubmitFrame(image).Failed())
  {
    FailJob("a frame could not be written");
    return;
  }

  if (!m_Capture.IsCapturing())
    EndJob(true);
}

void plSequenceRenderHost::EndJob(bool bSucceeded)
{
  const plUInt32 uiWritten = m_Capture.GetFramesWritten();

  if (bSucceeded)
  {
    if (m_Capture.Finish().Failed())
    {
      plLog::Error("Sequence render: '{0}' - the video could not be finished. The frames are kept.", m_Jobs[m_uiJob].m_sName);
      ++m_uiFailedJobs;
    }
    else
    {
      plLog::Success("Sequence render: '{0}' done - {1} frames.", m_Jobs[m_uiJob].m_sName, uiWritten);
    }
  }
  else
  {
    if (m_Capture.IsCapturing())
      m_Capture.Abort();

    ++m_uiFailedJobs;
  }

  m_CVars.Restore();

  if (m_pWorld != nullptr)
  {
    PL_LOCK(m_pWorld->GetWriteMarker());

    m_pWorld->GetClock().SetFixedTimeStep(m_OriginalFixedStep);

    if (!m_hPlayerObject.IsInvalidated())
      m_pWorld->DeleteObjectDelayed(m_hPlayerObject);
  }

  m_pWorld = nullptr;
  m_hPlayerObject.Invalidate();

  ++m_uiJob;
  m_State = State::NextJob;
}

void plSequenceRenderHost::FailJob(plStringView sReason)
{
  plLog::Error("Sequence render: '{0}' failed - {1}.", m_Jobs[m_uiJob].m_sName, sReason);
  EndJob(false);
}

void plSequenceRenderHost::Quit()
{
  m_State = State::Done;

  if (m_uiFailedJobs > 0)
    plLog::Error("Sequence render: finished, {0} job(s) failed.", m_uiFailedJobs);
  else
    plLog::Success("Sequence render: finished.");

  if (plGameState* pState = GetGameState())
    pState->RequestQuit();
}

PL_STATICLINK_FILE(SequencerPlugin, SequencerPlugin_Capture_Implementation_SequenceRenderHost);
