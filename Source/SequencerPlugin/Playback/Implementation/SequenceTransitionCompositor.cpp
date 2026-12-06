#include <SequencerPlugin/SequencerPluginPCH.h>

#include <Core/World/World.h>
#include <RendererCore/Components/CameraComponent.h>
#include <RendererCore/Pipeline/ExtractedRenderData.h>
#include <RendererCore/Pipeline/RenderDataBatch.h>
#include <RendererCore/Pipeline/RenderDataManager.h>
#include <RendererCore/Pipeline/View.h>
#include <RendererCore/RenderContext/RenderContext.h>
#include <RendererCore/RenderWorld/RenderWorld.h>
#include <RendererCore/Shader/ShaderResource.h>
#include <RendererCore/Textures/Texture2DResource.h>
#include <SequencerPlugin/Playback/SequenceTransitionCompositor.h>

#include <Shaders/Sequencer/SequenceTransitionConstants.h>

// clang-format off
PL_BEGIN_DYNAMIC_REFLECTED_TYPE(plSequenceTransitionRenderData, 1, plRTTINoAllocator)
PL_END_DYNAMIC_REFLECTED_TYPE;

PL_BEGIN_DYNAMIC_REFLECTED_TYPE(plSequenceTransitionRenderer, 1, plRTTIDefaultAllocator<plSequenceTransitionRenderer>)
PL_END_DYNAMIC_REFLECTED_TYPE;
// clang-format on

plSequenceTransitionCompositor::plSequenceTransitionCompositor() = default;

plSequenceTransitionCompositor::~plSequenceTransitionCompositor()
{
  Hide();
}

void plSequenceTransitionCompositor::SetTargetViews(plArrayPtr<const plViewHandle> views)
{
  PL_LOCK(m_Mutex);
  m_TargetViews = views;
}

void plSequenceTransitionCompositor::Register(plWorld* pWorld)
{
  if (m_pWorld == pWorld)
    return;

  if (m_pWorld != nullptr)
    plVisibleObjectsCustomSource::Unregister(m_pWorld, this);

  m_pWorld = pWorld;

  if (m_pWorld != nullptr)
    plVisibleObjectsCustomSource::Register(m_pWorld, this);
}

bool plSequenceTransitionCompositor::IsTargetView(const plView& view) const
{
  const plViewHandle hView = view.GetHandle();
  if (hView == m_Outgoing.m_hView || hView == m_Incoming.m_hView)
    return false;

  if (!m_TargetViews.IsEmpty())
    return m_TargetViews.Contains(hView);

  return view.GetCameraUsageHint() == plCameraUsageHint::MainView;
}

const plView* plSequenceTransitionCompositor::FindReferenceView() const
{
  for (const plViewHandle& hView : m_TargetViews)
  {
    plView* pView = nullptr;
    if (plRenderWorld::TryGetView(hView, pView))
      return pView;
  }

  return plRenderWorld::GetViewByUsageHint(plCameraUsageHint::MainView, plCameraUsageHint::None, m_pWorld);
}

bool plSequenceTransitionCompositor::UpdatePicture(Picture& ref_picture, const plCameraComponent* pCamera, const plView& referenceView, const char* szName)
{
  if (pCamera == nullptr)
    return false;

  const plRectFloat viewport = referenceView.GetViewport();
  const plUInt32 uiWidth = static_cast<plUInt32>(plMath::Max(1.0f, viewport.width));
  const plUInt32 uiHeight = static_cast<plUInt32>(plMath::Max(1.0f, viewport.height));

  // the picture matches the view it is drawn over, so it lands pixel for pixel
  if (!ref_picture.m_hTarget.IsValid() || ref_picture.m_uiWidth != uiWidth || ref_picture.m_uiHeight != uiHeight)
  {
    ReleasePicture(ref_picture);

    plRenderToTexture2DResourceDescriptor desc;
    desc.m_uiWidth = uiWidth;
    desc.m_uiHeight = uiHeight;
    desc.m_Format = plGALResourceFormat::RGBAUByteNormalizedsRGB;

    plStringBuilder sId;
    sId.SetFormat("SequenceTransition_{}_{}", szName, ++m_uiTargetSerial);
    ref_picture.m_hTarget = plResourceManager::CreateResource<plRenderToTexture2DResource>(sId, std::move(desc));
    ref_picture.m_uiWidth = uiWidth;
    ref_picture.m_uiHeight = uiHeight;
  }

  plResourceLock<plRenderToTexture2DResource> pTarget(ref_picture.m_hTarget, plResourceAcquireMode::BlockTillLoaded_NeverFail);
  if (pTarget.GetAcquireResult() != plResourceAcquireResult::Final)
    return false;

  plView* pView = nullptr;
  if (ref_picture.m_hView.IsInvalidated() || !plRenderWorld::TryGetView(ref_picture.m_hView, pView))
  {
    plStringBuilder sName;
    sName.SetFormat("Sequence Transition: {}", szName);
    ref_picture.m_hView = plRenderWorld::CreateView(sName, pView);

    // not a main view, so it is never drawn over itself
    pView->SetCameraUsageHint(plCameraUsageHint::RenderTarget);
    pView->SetCamera(&ref_picture.m_Camera);

    plGALRenderTargets renderTargets;
    renderTargets.m_hRTs[0] = pTarget->GetGALTexture();
    pView->SetRenderTargets(renderTargets);
    ref_picture.m_hCamera.Invalidate();
  }

  pView->SetWorld(m_pWorld);
  pView->SetViewport(plRectFloat(0.0f, 0.0f, static_cast<float>(uiWidth), static_cast<float>(uiHeight)));

  // the same pipeline as the view, so both pictures are graded alike
  if (pView->GetRenderPipelineResource() != referenceView.GetRenderPipelineResource())
    pView->SetRenderPipelineResource(referenceView.GetRenderPipelineResource());

  // a camera the picture has not shown before has no history for temporal effects to blend with
  if (ref_picture.m_hCamera != pCamera->GetHandle())
  {
    ref_picture.m_hCamera = pCamera->GetHandle();
    pView->NotifyCameraCut();
  }

  // As plCameraComponent sets up a camera that renders to a texture. A cut camera that is not on screen has usually
  // given up its usage hint, so the lens and exposure are taken directly rather than through ApplySettingsToView.
  plCamera& camera = ref_picture.m_Camera;
  const plEnum<plCameraMode> mode = pCamera->GetEffectiveCameraMode();
  const bool bPerspective = mode == plCameraMode::PerspectiveFixedFovX || mode == plCameraMode::PerspectiveFixedFovY;
  camera.SetCameraMode(mode, bPerspective ? pCamera->GetEffectiveFieldOfView() : pCamera->GetOrthoDimension(), pCamera->GetNearPlane(),
    plMath::Max(pCamera->GetNearPlane() + 0.00001f, pCamera->GetFarPlane()));
  camera.SetExposure(pCamera->GetExposure());

  const plGameObject* pOwner = pCamera->GetOwner();
  camera.LookAt(pOwner->GetGlobalPosition(), pOwner->GetGlobalPosition() + pOwner->GetGlobalDirForwards(), pOwner->GetGlobalDirUp());

  return true;
}

void plSequenceTransitionCompositor::ReleasePicture(Picture& ref_picture)
{
  if (!ref_picture.m_hView.IsInvalidated())
  {
    plRenderWorld::DeleteView(ref_picture.m_hView);
    ref_picture.m_hView.Invalidate();
  }

  ref_picture.m_hTarget.Invalidate();
  ref_picture.m_uiWidth = 0;
  ref_picture.m_uiHeight = 0;
  ref_picture.m_hCamera.Invalidate();
}

void plSequenceTransitionCompositor::Show(plWorld* pWorld, const plCameraComponent* pOutgoing, const plCameraComponent* pIncoming, const plSequenceTransitionState& state)
{
  if (!state.HasPicture() || pWorld == nullptr || pOutgoing == nullptr)
  {
    Hide();
    return;
  }

  PL_LOCK(m_Mutex);

  Register(pWorld);

  const plView* pReference = FindReferenceView();
  if (pReference == nullptr)
  {
    m_bShowing = false;
    return;
  }

  bool bReady = UpdatePicture(m_Outgoing, pOutgoing, *pReference, "Outgoing");

  if (state.m_Type == plSequenceTransitionType::Push)
    bReady = UpdatePicture(m_Incoming, pIncoming, *pReference, "Incoming") && bReady;
  else
    ReleasePicture(m_Incoming);

  m_State = state;
  m_bShowing = bReady;
}

void plSequenceTransitionCompositor::Hide()
{
  PL_LOCK(m_Mutex);

  m_bShowing = false;
  ReleasePicture(m_Outgoing);
  ReleasePicture(m_Incoming);
  Register(nullptr);
}

void plSequenceTransitionCompositor::ExtractCustom(const plView& view, plExtractedRenderData& ref_extractedRenderData) const
{
  PL_LOCK(m_Mutex);

  if (!m_bShowing || !IsTargetView(view))
    return;

  const plRenderDataManager* pRenderDataManager = m_pWorld->GetModuleReadOnly<plRenderDataManager>();
  if (pRenderDataManager == nullptr)
    return;

  const bool bPush = m_State.m_Type == plSequenceTransitionType::Push;

  plGALTextureHandle hOutgoing;
  plGALTextureHandle hIncoming;
  {
    plResourceLock<plRenderToTexture2DResource> pTarget(m_Outgoing.m_hTarget, plResourceAcquireMode::PointerOnly);
    hOutgoing = pTarget->GetGALTexture();
  }

  if (bPush)
  {
    plResourceLock<plRenderToTexture2DResource> pTarget(m_Incoming.m_hTarget, plResourceAcquireMode::PointerOnly);
    hIncoming = pTarget->GetGALTexture();
  }
  else
  {
    hIncoming = hOutgoing;
  }

  // the pictures render before the view that shows them, and are read by its pixel shader
  plRenderWorld::AddViewToRender(m_Outgoing.m_hView);
  plRenderWorld::AddViewDependency(view, hOutgoing, plGALResourceState::ShaderRead, plGALShaderStageFlags::PixelShader);

  if (bPush)
  {
    plRenderWorld::AddViewToRender(m_Incoming.m_hView);
    plRenderWorld::AddViewDependency(view, hIncoming, plGALResourceState::ShaderRead, plGALShaderStageFlags::PixelShader);
  }

  plSequenceTransitionRenderData* pRenderData = pRenderDataManager->CreateRenderDataForThisFrame<plSequenceTransitionRenderData>(nullptr);
  pRenderData->m_hOutgoing = hOutgoing;
  pRenderData->m_hIncoming = hIncoming;
  pRenderData->m_fProgress = m_State.m_fProgress;
  pRenderData->m_fSoftness = m_State.m_fSoftness;
  pRenderData->m_uiMode = bPush ? 2 : (m_State.m_Type == plSequenceTransitionType::Wipe ? 1 : 0);
  pRenderData->m_uiDirection = static_cast<plUInt8>(m_State.m_Direction.GetValue());

  // Back to front: placed far behind the camera's view, so it draws before any other GUI and the game's UI stays on top.
  if (const plCamera* pCamera = view.GetCamera())
    pRenderData->m_vGlobalPosition = pCamera->GetCenterPosition() + pCamera->GetCenterDirForwards() * 1.0e6f;

  ref_extractedRenderData.AddRenderData(pRenderData, plDefaultRenderDataCategories::GUI);
}

//////////////////////////////////////////////////////////////////////////

plSequenceTransitionRenderer::plSequenceTransitionRenderer()
{
  m_hShader = plResourceManager::LoadResource<plShaderResource>("Shaders/Sequencer/SequenceTransition.plShader");
  m_hConstantBuffer = plRenderContext::CreateConstantBufferStorage<plSequenceTransitionConstants>();
}

plSequenceTransitionRenderer::~plSequenceTransitionRenderer()
{
  plRenderContext::DeleteConstantBufferStorage(m_hConstantBuffer);
}

void plSequenceTransitionRenderer::GetSupportedRenderDataTypes(plHybridArray<const plRTTI*, 8>& ref_types) const
{
  ref_types.PushBack(plGetStaticRTTI<plSequenceTransitionRenderData>());
}

void plSequenceTransitionRenderer::GetSupportedRenderDataCategories(plHybridArray<plRenderData::Category, 8>& ref_categories) const
{
  ref_categories.PushBack(plDefaultRenderDataCategories::GUI);
}

void plSequenceTransitionRenderer::RenderBatch(const plRenderViewContext& renderViewContext, const plRenderPipelinePass* pPass, const plRenderDataBatch& batch) const
{
  plRenderContext* pRenderContext = renderViewContext.m_pRenderContext;

  pRenderContext->BindShader(m_hShader);
  plBindGroupBuilder& bindGroup = pRenderContext->GetBindGroup();
  bindGroup.BindBuffer("plSequenceTransitionConstants", m_hConstantBuffer);
  pRenderContext->BindNullMeshBuffer(plGALPrimitiveTopology::TriangleStrip, 2);

  for (auto it = batch.GetIterator<plSequenceTransitionRenderData>(); it.IsValid(); ++it)
  {
    const plSequenceTransitionRenderData* pRenderData = it;

    plSequenceTransitionConstants* pConstants = pRenderContext->GetConstantBufferData<plSequenceTransitionConstants>(m_hConstantBuffer);
    pConstants->Progress = pRenderData->m_fProgress;
    pConstants->Softness = pRenderData->m_fSoftness;
    pConstants->Mode = pRenderData->m_uiMode;
    pConstants->Direction = pRenderData->m_uiDirection;

    bindGroup.BindTexture("OutgoingTexture", pRenderData->m_hOutgoing);
    bindGroup.BindTexture("IncomingTexture", pRenderData->m_hIncoming);

    pRenderContext->DrawMeshBuffer().IgnoreResult();
  }
}

PL_STATICLINK_FILE(SequencerPlugin, SequencerPlugin_Playback_Implementation_SequenceTransitionCompositor);
