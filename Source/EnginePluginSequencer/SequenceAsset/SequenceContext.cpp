#include <EnginePluginSequencer/EnginePluginSequencerPCH.h>

#include <EditorEngineProcessFramework/EngineProcess/EngineProcessMessages.h>
#include <EnginePluginSequencer/SequenceAsset/SequenceContext.h>
#include <EnginePluginSequencer/SequenceAsset/SequenceView.h>
#include <Core/Messages/CommonMessages.h>
#include <Foundation/Time/Clock.h>
#include <Foundation/Utilities/ConversionUtils.h>
#include <AudioSystem/Components/AudioTriggerComponent.h>
#include <RendererCore/Components/CameraComponent.h>
#include <RendererCore/Debug/DebugRenderer.h>
#include <RendererCore/Pipeline/View.h>
#include <RendererCore/RenderWorld/RenderWorld.h>
#include <Core/ResourceManager/ResourceManager.h>
#include <Foundation/Math/Rect.h>
#include <SequencerPlugin/Playback/SequenceClipEval.h>

// clang-format off
PL_BEGIN_DYNAMIC_REFLECTED_TYPE(plSequenceContext, 1, plRTTIDefaultAllocator<plSequenceContext>)
{
  PL_BEGIN_PROPERTIES
  {
    PL_CONSTANT_PROPERTY("DocumentType", (const char*) "Sequence"),
  }
  PL_END_PROPERTIES;
}
PL_END_DYNAMIC_REFLECTED_TYPE;
// clang-format on

plSequenceContext::plSequenceContext()
  : plEngineProcessDocumentContext(plEngineProcessDocumentContextFlags::CreateWorld)
{
}

void plSequenceContext::HandleMessage(const plEditorEngineDocumentMsg* pMsg)
{
  if (const auto* pConfig = plDynamicCast<const plDocumentConfigMsgToEngine*>(pMsg))
  {
    // The editor nominates the camera by document-object guid rather than sending a transform:
    // the same objects are mirrored into this process, so reading the transform here is both
    // simpler and guaranteed to match what the editor is showing.
    // "px|py|pz|rx|ry|rz|rw|fov". A transform rather than an object to look through, because during
    // a camera-cut blend the view sits between two cameras and is at no object's transform at all.
    if (pConfig->m_sWhatToDo == "SequenceThumbnailCamera")
    {
      plHybridArray<plStringView, 10> parts;
      plStringView(pConfig->m_sValue).Split(false, parts, "|");

      if (parts.GetCount() != 8)
      {
        plLog::Warning("Sequence thumbnail: malformed camera transform '{}'.", pConfig->m_sValue);
        m_bThumbnailCameraValid = false;
        return;
      }

      double v[8] = {};
      for (plUInt32 i = 0; i < 8; ++i)
      {
        plStringBuilder sPart = parts[i];
        if (plConversionUtils::StringToFloat(sPart, v[i]).Failed())
        {
          m_bThumbnailCameraValid = false;
          return;
        }
      }

      m_ThumbnailCameraTransform.SetIdentity();
      m_ThumbnailCameraTransform.m_vPosition.Set((float)v[0], (float)v[1], (float)v[2]);
      m_ThumbnailCameraTransform.m_qRotation = plQuat((float)v[3], (float)v[4], (float)v[5], (float)v[6]);
      m_fThumbnailCameraFov = (float)v[7];
      m_bThumbnailCameraValid = true;
      return;
    }

    // "<0|1>|<fps>". Sent once when a render to disk starts and once when it ends.
    if (pConfig->m_sWhatToDo == "SequenceRenderMode")
    {
      plHybridArray<plStringView, 4> parts;
      plStringView(pConfig->m_sValue).Split(false, parts, "|");

      const bool bEnable = parts.GetCount() > 0 && parts[0] == plStringView("1");

      double fFps = 60.0;
      if (parts.GetCount() > 1)
      {
        plStringBuilder sFps = parts[1];
        plConversionUtils::StringToFloat(sFps, fFps).IgnoreResult();
      }

      SetRenderMode(bEnable, (float)fFps);
      return;
    }

    // "<seconds>": the sequence time the preview viewport should be showing.
    if (pConfig->m_sWhatToDo == "SequencePreviewTime")
    {
      double fSeconds = 0.0;
      plStringBuilder sValue = pConfig->m_sValue;
      if (plConversionUtils::StringToFloat(sValue, fSeconds).Succeeded())
        AdvancePreviewTo(fSeconds);

      return;
    }

    // "<verb>|<object guid>|<trigger>": the editor sends only the edges, because it is the one that
    // knows where the playhead is, and this process is the one that owns the audio system.
    if (pConfig->m_sWhatToDo == "SequenceAudioPreview")
    {
      plHybridArray<plStringView, 4> parts;
      plStringView(pConfig->m_sValue).Split(true, parts, "|");

      const plStringView sVerb = parts.GetCount() > 0 ? parts[0] : plStringView();
      const plStringView sObject = parts.GetCount() > 1 ? parts[1] : plStringView();
      const plStringView sTrigger = parts.GetCount() > 2 ? parts[2] : plStringView();

      if (sVerb == "stopall")
        StopAllPreviewAudio();
      else if (sVerb == "start")
        StartPreviewAudio(sObject, sTrigger);
      else if (sVerb == "stop")
        StopPreviewAudio(sObject);

      return;
    }

    // "Speaker: line" of the dialogue at the playhead, or empty. Drawn every frame until it changes,
    // in the same place the player's default subtitle goes.
    if (pConfig->m_sWhatToDo == "SequenceSubtitlePreview")
    {
      m_sSubtitlePreview = pConfig->m_sValue;
      return;
    }

    // "<object guid>;clip|weight|seconds|loop;...": the animation clips under the playhead, already resolved to
    // weights and times by the editor. The guid alone hands the object back to its own animation.
    if (pConfig->m_sWhatToDo == "SequenceAnimPreview")
    {
      PreviewAnimation(pConfig->m_sValue);
      return;
    }

    // "<object guid>|1", "|0" or "|restore"
    if (pConfig->m_sWhatToDo == "SequenceActivationPreview")
    {
      PreviewActivation(pConfig->m_sValue);
      return;
    }

    // "amount|r|g|b", or empty for no fade. Drawn every frame until it changes.
    if (pConfig->m_sWhatToDo == "SequenceFadePreview")
    {
      plHybridArray<plStringView, 4> parts;
      plStringView(pConfig->m_sValue).Split(false, parts, "|");

      m_fFadePreview = 0.0f;
      if (parts.GetCount() == 4)
      {
        double v[4] = {};
        bool bValid = true;
        for (plUInt32 i = 0; i < 4; ++i)
        {
          plStringBuilder sPart = parts[i];
          bValid &= plConversionUtils::StringToFloat(sPart, v[i]).Succeeded();
        }

        if (bValid)
        {
          m_fFadePreview = plMath::Clamp((float)v[0], 0.0f, 1.0f);
          m_FadePreviewColor = plColor((float)v[1], (float)v[2], (float)v[3], 1.0f);
        }
      }

      return;
    }

    // "<pilot 0|1>|<type>|<progress>|<direction>|<softness>|<outgoing camera guid>|<incoming camera guid>", or empty
    // when no dissolve, wipe or push is running. Shown every frame until it changes.
    if (pConfig->m_sWhatToDo == "SequenceTransitionPreview")
    {
      plHybridArray<plStringView, 8> parts;
      plStringView(pConfig->m_sValue).Split(true, parts, "|");

      m_TransitionPreview = plSequenceTransitionState();
      m_TransitionOutgoing = plUuid();
      m_TransitionIncoming = plUuid();

      if (parts.GetCount() == 7)
      {
        double v[4] = {};
        bool bValid = true;
        for (plUInt32 i = 0; i < 4; ++i)
        {
          plStringBuilder sPart = parts[i + 1];
          bValid &= plConversionUtils::StringToFloat(sPart, v[i]).Succeeded();
        }

        if (bValid)
        {
          m_bTransitionOverViewports = parts[0] == plStringView("1");
          m_TransitionPreview.m_Type = static_cast<plSequenceTransitionType::Enum>(static_cast<plInt32>(v[0]));
          m_TransitionPreview.m_fProgress = plMath::Clamp(static_cast<float>(v[1]), 0.0f, 1.0f);
          m_TransitionPreview.m_Direction = static_cast<plSequenceTransitionDirection::Enum>(static_cast<plInt32>(v[2]));
          m_TransitionPreview.m_fSoftness = static_cast<float>(v[3]);
          m_TransitionPreview.m_iOutgoingCut = 0;
          m_TransitionPreview.m_iIncomingCut = 1;
          m_TransitionOutgoing = plConversionUtils::ConvertStringToUuid(parts[5]);
          m_TransitionIncoming = plConversionUtils::ConvertStringToUuid(parts[6]);
        }
      }

      return;
    }
  }

  plEngineProcessDocumentContext::HandleMessage(pMsg);
}

void plSequenceContext::SetRenderMode(bool bEnabled, float fFramesPerSecond)
{
  plWorld* pWorld = GetWorld();
  if (pWorld == nullptr)
    return;

  m_bRenderMode = bEnabled;
  m_bCaptureInProgress = false;
  m_bSteppedThisCapture = false;

  PL_LOCK(pWorld->GetWriteMarker());

  if (bEnabled)
  {
    const double fStep = 1.0 / plMath::Max(1.0f, fFramesPerSecond);

    // Fixed rather than wall-clock: the output must not depend on how long a frame took to render,
    // and a frame here can take a second.
    pWorld->GetClock().SetFixedTimeStep(plTime::MakeFromSeconds(fStep));
    pWorld->GetClock().SetPaused(false);

    plLog::Info("Sequence render: simulating the world at a fixed {0} s step, so effects, physics and animation are captured.",
      plArgF(fStep, 4));
  }
  else
  {
    // Back to wall-clock time and frozen, which is what the editor preview expects.
    pWorld->GetClock().SetFixedTimeStep(plTime::MakeZero());
    pWorld->SetWorldSimulationEnabled(false);
  }
}

void plSequenceContext::OnInitialize()
{
  plEngineProcessDocumentContext::OnInitialize();

  if (plWorld* pWorld = GetWorld())
  {
    // plWorld starts simulating. For a sequence that is wrong from the first frame: effects would
    // run on wall-clock time regardless of the playhead, so the viewport would show a moment that
    // exists nowhere in the sequence and would differ every time it was looked at.
    PL_LOCK(pWorld->GetWriteMarker());
    pWorld->SetWorldSimulationEnabled(false);
  }
}

void plSequenceContext::RestartEffects()
{
  plWorld* pWorld = GetWorld();
  if (pWorld == nullptr)
    return;

  PL_LOCK(pWorld->GetWriteMarker());

  // Interrupt first so nothing is left mid-flight, then start, which builds a fresh effect instance
  // - that pair is what "back to time zero" means for anything playing.
  //
  // Sent to every object rather than to a known list: these are plain Core messages, so any
  // component that plays something answers them, and the sequencer needs no knowledge of the
  // particle package or of what else might be running.
  plMsgInterruptPlaying interrupt;
  plMsgSetPlaying play;
  play.m_bPlay = true;

  for (auto it = pWorld->GetObjects(); it.IsValid(); ++it)
  {
    it->SendMessage(interrupt);
    it->SendMessage(play);
  }
}

void plSequenceContext::AdvancePreviewTo(double fTargetSeconds)
{
  plWorld* pWorld = GetWorld();

  // A render owns the clock while it runs; its own one-step-per-frame scheme is what keeps the
  // output deterministic, and preview stepping on top of it would corrupt that.
  if (pWorld == nullptr || m_bRenderMode)
    return;

  double fDelta = fTargetSeconds - m_fPreviewTimeSeconds;

  // Going backwards. A simulation cannot run in reverse, so the only way to show the earlier moment
  // is to restart the effects and replay forwards into it.
  if (fDelta < 0.0)
  {
    RestartEffects();
    m_fPreviewTimeSeconds = 0.0;
    fDelta = fTargetSeconds;
  }

  if (fDelta <= 0.0)
  {
    m_fPreviewTimeSeconds = fTargetSeconds;
    return;
  }

  // Replaying a long span one step at a time would stall the editor for as long as the span, so
  // beyond this only the tail is replayed. The result is right for anything with a finite lifetime
  // - which is most of what a cinematic uses - and approximate for an effect older than the window.
  if (fDelta > MaxReplaySeconds)
  {
    m_fPreviewTimeSeconds = fTargetSeconds - MaxReplaySeconds;
    fDelta = MaxReplaySeconds;
  }

  // Subdivided so a slow editor frame does not hand physics one enormous step, which is how a
  // stable simulation turns into an explosion.
  plUInt32 uiSteps = (plUInt32)plMath::Ceil(fDelta / MaxStepSeconds);
  uiSteps = plMath::Clamp(uiSteps, 1u, MaxStepsPerMove);
  const double fStep = fDelta / (double)uiSteps;

  {
    PL_LOCK(pWorld->GetWriteMarker());

    const plTime previousStep = pWorld->GetClock().GetFixedTimeStep();
    pWorld->GetClock().SetFixedTimeStep(plTime::MakeFromSeconds(fStep));
    pWorld->GetClock().SetPaused(false);
    pWorld->SetWorldSimulationEnabled(true);

    for (plUInt32 i = 0; i < uiSteps; ++i)
    {
      pWorld->Update();
    }

    // Back to frozen, so the world advances only when the playhead does. plWorld pauses its clock
    // whenever simulation is off, so the main loop's own updates now cost zero time.
    pWorld->SetWorldSimulationEnabled(false);
    pWorld->GetClock().SetFixedTimeStep(previousStep);
  }

  m_fPreviewTimeSeconds = fTargetSeconds;
}

void plSequenceContext::OnThumbnailViewContextRequested()
{
  // A new captured frame begins. The base has just switched simulation off for the capture; the
  // world gets its single step from UpdateDocumentContext below.
  m_bCaptureInProgress = m_bRenderMode;
  m_bSteppedThisCapture = false;
}

void plSequenceContext::OnDestroyThumbnailViewContext()
{
  m_bCaptureInProgress = false;
  m_pThumbnailView = nullptr;

  plEngineProcessDocumentContext::OnDestroyThumbnailViewContext();
}

void plSequenceContext::UpdateDocumentContext()
{
  if (m_bCaptureInProgress)
  {
    plWorld* pWorld = GetWorld();
    if (pWorld != nullptr)
    {
      // Exactly one simulating frame per capture. The convergence frames that follow still render
      // and still let resources stream in, but with the clock paused they advance nothing, so the
      // simulation stays locked to the output frame rate.
      const bool bStepNow = !m_bSteppedThisCapture;
      m_bSteppedThisCapture = true;

      PL_LOCK(pWorld->GetWriteMarker());
      pWorld->SetWorldSimulationEnabled(bStepNow);
    }
  }

  // Info text collects until the next frame is extracted, and this runs several times per rendered
  // frame, so the line is queued once per render frame or it stacks up on screen. Only the editor's
  // viewports get it: the cut thumbnails share this world and must show the shot, not the subtitle.
  if (!m_sSubtitlePreview.IsEmpty() && m_uiSubtitleFrame != plRenderWorld::GetFrameCounter())
  {
    m_uiSubtitleFrame = plRenderWorld::GetFrameCounter();

    for (const plEngineProcessViewContext* pEditorView : m_ViewContexts)
    {
      if (pEditorView != nullptr)
        plDebugRenderer::DrawInfoText(plDebugRendererContext(pEditorView->GetViewHandle()), plDebugTextPlacement::BottomCenter, "Subtitles", plFmt("{}", m_sSubtitlePreview), plColor::White);
    }
  }

  // The fade and dip cover, queued once per render frame for the same reason. Over the editor's viewports, and over
  // the frames of a render to disk, but not over a cut thumbnail: one of a faded moment would be a blank tile.
  if (m_fFadePreview > 0.0f && m_uiFadeFrame != plRenderWorld::GetFrameCounter())
  {
    m_uiFadeFrame = plRenderWorld::GetFrameCounter();

    plColor color = m_FadePreviewColor;
    color.a = m_fFadePreview;

    plHybridArray<plViewHandle, 4> views;
    GetPreviewTargetViews(true, views);
    for (const plViewHandle& hView : views)
      plDebugRenderer::Draw2DRectangle(plDebugRendererContext(hView), plRectFloat(0.0f, 0.0f, 16384.0f, 16384.0f), 0.0f, color);
  }

  UpdateTransitionPreview();

  plEngineProcessDocumentContext::UpdateDocumentContext();
}

void plSequenceContext::GetPreviewTargetViews(bool bViewports, plHybridArray<plViewHandle, 4>& out_views) const
{
  out_views.Clear();

  if (bViewports)
  {
    for (const plEngineProcessViewContext* pEditorView : m_ViewContexts)
    {
      if (pEditorView != nullptr)
        out_views.PushBack(pEditorView->GetViewHandle());
    }
  }

  if (m_bRenderMode && m_pThumbnailView != nullptr)
    out_views.PushBack(m_pThumbnailView->GetViewHandle());
}

void plSequenceContext::UpdateTransitionPreview()
{
  plWorld* pWorld = GetWorld();

  // A free-flying editor camera must not get a cut's picture laid over it, so the viewports only show the
  // transition while they look through the cut cameras.
  plHybridArray<plViewHandle, 4> views;
  GetPreviewTargetViews(m_bTransitionOverViewports, views);

  if (pWorld == nullptr || !m_TransitionPreview.HasPicture() || views.IsEmpty())
  {
    if (m_pTransitionCompositor != nullptr)
      m_pTransitionCompositor->Hide();
    return;
  }

  auto findCamera = [&](const plUuid& objectGuid) -> const plCameraComponent*
  {
    plGameObject* pObject = nullptr;
    const plCameraComponent* pCamera = nullptr;
    if (objectGuid.IsValid() && pWorld->TryGetObject(GetContext().m_GameObjectMap.GetHandle(objectGuid), pObject))
      pObject->TryGetComponentOfBaseType(pCamera);
    return pCamera;
  };

  if (m_pTransitionCompositor == nullptr)
    m_pTransitionCompositor = PL_DEFAULT_NEW(plSequenceTransitionCompositor);

  PL_LOCK(pWorld->GetReadMarker());

  m_pTransitionCompositor->SetTargetViews(views);
  m_pTransitionCompositor->Show(pWorld, findCamera(m_TransitionOutgoing), findCamera(m_TransitionIncoming), m_TransitionPreview);
}

void plSequenceContext::PreviewAnimation(plStringView sValue)
{
  plWorld* pWorld = GetWorld();
  if (pWorld == nullptr)
    return;

  plHybridArray<plStringView, 8> parts;
  sValue.Split(false, parts, ";");
  if (parts.IsEmpty())
    return;

  const plUuid guid = plConversionUtils::ConvertStringToUuid(parts[0]);

  PL_LOCK(pWorld->GetWriteMarker());

  plUInt32 uiPoser = plInvalidIndex;
  for (plUInt32 i = 0; i < m_AnimPreviews.GetCount(); ++i)
  {
    if (m_AnimPreviews[i].m_Object == guid)
    {
      uiPoser = i;
      break;
    }
  }

  plGameObject* pObject = nullptr;
  const bool bHasObject = pWorld->TryGetObject(GetContext().m_GameObjectMap.GetHandle(guid), pObject);

  // no clip under the playhead any more, or the object is gone: its own animation components take over again
  if (parts.GetCount() == 1 || !bHasObject)
  {
    if (uiPoser != plInvalidIndex)
    {
      m_AnimPreviews[uiPoser].m_pPoser->Release(pWorld);
      m_AnimPreviews.RemoveAtAndSwap(uiPoser);
    }

    return;
  }

  plHybridArray<plSequenceAnimPoser::Input, 4> inputs;
  for (plUInt32 p = 1; p < parts.GetCount(); ++p)
  {
    plHybridArray<plStringView, 4> fields;
    parts[p].Split(true, fields, "|");
    if (fields.GetCount() != 4 || fields[0].IsEmpty())
      continue;

    double fWeight = 0.0, fSeconds = 0.0;
    plStringBuilder sField = fields[1];
    if (plConversionUtils::StringToFloat(sField, fWeight).Failed())
      continue;

    sField = fields[2];
    if (plConversionUtils::StringToFloat(sField, fSeconds).Failed())
      continue;

    const plAnimationClipResourceHandle hClip = plResourceManager::LoadResource<plAnimationClipResource>(fields[0]);
    plResourceLock<plAnimationClipResource> pClip(hClip, plResourceAcquireMode::BlockTillLoaded_NeverFail);
    if (pClip.GetAcquireResult() != plResourceAcquireResult::Final)
      continue;

    // only the two fields the position maths reads
    plSequenceClipDesc desc;
    desc.m_bLoop = fields[3] == plStringView("1");

    plSequenceAnimPoser::Input& input = inputs.ExpandAndGetRef();
    input.m_hClip = hClip;
    input.m_fWeight = (float)fWeight;
    input.m_fNormalizedPosition = plSequenceClipEval::NormalizedPosition(desc, fSeconds, pClip->GetDescriptor().GetDuration());
  }

  if (inputs.IsEmpty())
    return;

  if (uiPoser == plInvalidIndex)
  {
    uiPoser = m_AnimPreviews.GetCount();
    AnimPreview& preview = m_AnimPreviews.ExpandAndGetRef();
    preview.m_Object = guid;
    preview.m_pPoser = PL_DEFAULT_NEW(plSequenceAnimPoser);
  }

  m_AnimPreviews[uiPoser].m_pPoser->Apply(pObject, inputs);
}

void plSequenceContext::PreviewActivation(plStringView sValue)
{
  plWorld* pWorld = GetWorld();
  if (pWorld == nullptr)
    return;

  plHybridArray<plStringView, 2> parts;
  sValue.Split(false, parts, "|");
  if (parts.GetCount() != 2)
    return;

  const plUuid guid = plConversionUtils::ConvertStringToUuid(parts[0]);

  PL_LOCK(pWorld->GetWriteMarker());

  plGameObject* pObject = nullptr;
  if (!pWorld->TryGetObject(GetContext().m_GameObjectMap.GetHandle(guid), pObject))
  {
    m_OriginalActive.Remove(guid);
    return;
  }

  if (parts[1] == plStringView("restore"))
  {
    bool bOriginal = true;
    if (m_OriginalActive.Remove(guid, &bOriginal))
      pObject->SetActiveFlag(bOriginal);

    return;
  }

  // what the scene had, kept so removing the activation track puts it back
  if (!m_OriginalActive.Contains(guid))
    m_OriginalActive.Insert(guid, pObject->GetActiveFlag());

  pObject->SetActiveFlag(parts[1] == plStringView("1"));
}

plGameObject* plSequenceContext::ResolvePreviewAudioObject(plStringView sObjectGuid)
{
  plWorld* pWorld = GetWorld();
  if (pWorld == nullptr)
    return nullptr;

  // A sequence-level clip has no bound object, so it plays on a single object of our own - it is
  // still positional audio, just parked at the origin where the listener can always hear it.
  if (sObjectGuid.IsEmpty())
  {
    plGameObject* pObject = nullptr;
    if (!m_hPreviewAudioObject.IsInvalidated() && pWorld->TryGetObject(m_hPreviewAudioObject, pObject))
      return pObject;

    plGameObjectDesc desc;
    desc.m_sName.Assign("SequenceAudioPreview");
    m_hPreviewAudioObject = pWorld->CreateObject(desc, pObject);
    return pObject;
  }

  const plUuid guid = plConversionUtils::ConvertStringToUuid(sObjectGuid);
  const plGameObjectHandle hObject = GetContext().m_GameObjectMap.GetHandle(guid);

  plGameObject* pObject = nullptr;
  return pWorld->TryGetObject(hObject, pObject) ? pObject : nullptr;
}

void plSequenceContext::StartPreviewAudio(plStringView sObjectGuid, plStringView sTrigger)
{
  plWorld* pWorld = GetWorld();
  if (pWorld == nullptr || sTrigger.IsEmpty())
    return;

  PL_LOCK(pWorld->GetWriteMarker());

  plGameObject* pObject = ResolvePreviewAudioObject(sObjectGuid);
  if (pObject == nullptr)
  {
    plLog::Warning("Sequence audio preview: object '{}' is not in the engine process.", sObjectGuid);
    return;
  }

  plAudioTriggerComponent* pTrigger = nullptr;
  if (!pObject->TryGetComponentOfBaseType(pTrigger))
  {
    plAudioTriggerComponentManager* pManager = pWorld->GetOrCreateComponentManager<plAudioTriggerComponentManager>();
    pManager->CreateComponent(pObject, pTrigger);
  }

  if (pTrigger == nullptr)
    return;

  pTrigger->SetPlayTrigger(sTrigger);
  pTrigger->Play();
}

void plSequenceContext::StopPreviewAudio(plStringView sObjectGuid)
{
  plWorld* pWorld = GetWorld();
  if (pWorld == nullptr)
    return;

  PL_LOCK(pWorld->GetWriteMarker());

  plGameObject* pObject = ResolvePreviewAudioObject(sObjectGuid);
  if (pObject == nullptr)
    return;

  plAudioTriggerComponent* pTrigger = nullptr;
  if (pObject->TryGetComponentOfBaseType(pTrigger))
    pTrigger->Stop();
}

void plSequenceContext::StopAllPreviewAudio()
{
  plWorld* pWorld = GetWorld();
  if (pWorld == nullptr)
    return;

  PL_LOCK(pWorld->GetWriteMarker());

  // Everything the preview could have started carries a trigger component, so stopping them all is
  // the reliable way back to silence - the editor does not tell us which ones were sounding.
  if (plAudioTriggerComponentManager* pManager = pWorld->GetOrCreateComponentManager<plAudioTriggerComponentManager>())
  {
    for (auto it = pManager->GetComponents(); it.IsValid(); ++it)
    {
      it->Stop();
    }
  }
}

plEngineProcessViewContext* plSequenceContext::CreateViewContext()
{
  return PL_DEFAULT_NEW(plSequenceViewContext, this);
}

void plSequenceContext::DestroyViewContext(plEngineProcessViewContext* pContext)
{
  PL_DEFAULT_DELETE(pContext);
}

bool plSequenceContext::UpdateThumbnailViewContext(plEngineProcessViewContext* pThumbnailViewContext)
{
  m_pThumbnailView = pThumbnailViewContext;

  if (!m_bThumbnailCameraValid)
  {
    plLog::Warning("Sequence thumbnail: no camera transform was sent before the request.");
    return false;
  }

  const plVec3 vPosition = m_ThumbnailCameraTransform.m_vPosition;
  const plQuat qRotation = m_ThumbnailCameraTransform.m_qRotation;

  auto* pViewContext = static_cast<plSequenceViewContext*>(pThumbnailViewContext);

  plCamera& camera = pViewContext->GetCamera();
  camera.SetCameraMode(plCameraMode::PerspectiveFixedFovY, m_fThumbnailCameraFov, 0.1f, 1000.0f);
  // Plasma game objects look down +X with +Z up
  camera.LookAt(vPosition, vPosition + (qRotation * plVec3(1, 0, 0)), qRotation * plVec3(0, 0, 1));

  // One shared view renders every cut's thumbnail in a handful of frames. When it jumps to another
  // camera, history from the previous shot (anti-aliasing, accumulated lighting) is still in its
  // passes and the first images come out washed out. Each jump is a camera cut for the view, and the
  // capture waits a few frames for the history to rebuild from the new camera. A render to disk is one
  // continuous shot driven frame by frame, so it is left alone.
  if (!m_bRenderMode && !m_ThumbnailCameraTransform.IsEqual(m_LastThumbnailCameraTransform, 0.001f))
  {
    m_LastThumbnailCameraTransform = m_ThumbnailCameraTransform;
    m_uiThumbnailSettleFrames = ThumbnailSettleFrames;

    plView* pView = nullptr;
    if (plRenderWorld::TryGetView(pViewContext->GetViewHandle(), pView))
      pView->NotifyCameraCut();
  }

  // The thumbnail view has no exposure of its own: it renders at the camera's default exposure while
  // the editor's viewport meters the scene, which left every cut thumbnail white against a bright sky.
  // It takes the viewport's exposure settings instead. For filmstrip images adaptation snaps, since
  // each image is a few frames of a different shot; a render to disk is one continuous shot and keeps
  // the viewport's adaptation speed.
  plView* pThumbnailView = nullptr;
  if (plRenderWorld::TryGetView(pViewContext->GetViewHandle(), pThumbnailView))
  {
    for (const plEngineProcessViewContext* pEditorView : m_ViewContexts)
    {
      plView* pSource = nullptr;
      if (pEditorView == nullptr || !plRenderWorld::TryGetView(pEditorView->GetViewHandle(), pSource) || !pSource->GetData().m_bHasExposureSettings)
        continue;

      plViewExposureSettings exposure = pSource->GetExposureSettings();
      if (!m_bRenderMode)
      {
        exposure.m_fSpeedUpEVPerSec = 0.0f;
        exposure.m_fSpeedDownEVPerSec = 0.0f;
      }

      pThumbnailView->SetExposureSettings(exposure);
      break;
    }
  }

  if (m_uiThumbnailSettleFrames > 0)
  {
    --m_uiThumbnailSettleFrames;
    return false; // holds the convergence counter back
  }

  return true;
}

PL_STATICLINK_FILE(EnginePluginSequencer, EnginePluginSequencer_SequenceAsset_SequenceContext);
