#pragma once

#include <Core/ResourceManager/ResourceHandle.h>
#include <Foundation/Threading/Mutex.h>
#include <RendererCore/Pipeline/Extractor.h>
#include <RendererCore/Pipeline/RenderData.h>
#include <RendererCore/Pipeline/Renderer.h>
#include <RendererCore/Pipeline/ViewData.h>
#include <RendererCore/Shader/ConstantBufferStorage.h>
#include <SequencerPlugin/Playback/SequenceTransition.h>

class plCameraComponent;
class plWorld;
using plRenderToTexture2DResourceHandle = plTypedResourceHandle<class plRenderToTexture2DResource>;
using plShaderResourceHandle = plTypedResourceHandle<class plShaderResource>;

/// \brief Shows a dissolve, wipe or push between two camera cuts.
///
/// The view keeps rendering the incoming camera. While a transition runs, the outgoing camera renders into an
/// offscreen picture of the view's size, and that picture is drawn over the view after tonemapping, in the GUI pass,
/// so subtitles, fades and the game's UI draw once, on top. A push also renders the incoming camera offscreen, since
/// both pictures move. Nothing extra renders outside a transition.
class PL_SEQUENCER_DLL plSequenceTransitionCompositor : public plVisibleObjectsCustomSource
{
  PL_DISALLOW_COPY_AND_ASSIGN(plSequenceTransitionCompositor);

public:
  plSequenceTransitionCompositor();
  ~plSequenceTransitionCompositor();

  /// \brief Shows the picture transition of \a state this frame, over the views of \a pWorld.
  ///
  /// \a pIncoming is only needed for a push. Does nothing more than Hide when \a state has no picture transition.
  void Show(plWorld* pWorld, const plCameraComponent* pOutgoing, const plCameraComponent* pIncoming, const plSequenceTransitionState& state);

  /// Stops drawing the transition and lets its views go.
  void Hide();

  bool IsShowing() const { return m_bShowing; }

  /// \brief The views the transition is drawn over. Empty, the default, means every main view of the world; the
  /// editor names its viewports so a free-flying editor camera never gets the cut's picture laid over it.
  void SetTargetViews(plArrayPtr<const plViewHandle> views);

private:
  virtual void ExtractCustom(const plView& view, plExtractedRenderData& ref_extractedRenderData) const override;

  /// One offscreen camera picture.
  struct Picture
  {
    plViewHandle m_hView;
    plCamera m_Camera;
    plRenderToTexture2DResourceHandle m_hTarget;
    plUInt32 m_uiWidth = 0;
    plUInt32 m_uiHeight = 0;
    plComponentHandle m_hCamera; ///< which camera it last rendered, so switching cameras resets its history
  };

  bool IsTargetView(const plView& view) const;
  const plView* FindReferenceView() const;
  bool UpdatePicture(Picture& ref_picture, const plCameraComponent* pCamera, const plView& referenceView, const char* szName);
  void ReleasePicture(Picture& ref_picture);
  void Register(plWorld* pWorld);

  mutable plMutex m_Mutex;
  plWorld* m_pWorld = nullptr;
  Picture m_Outgoing;
  Picture m_Incoming;
  plSequenceTransitionState m_State;
  bool m_bShowing = false;
  plHybridArray<plViewHandle, 2> m_TargetViews;
  plUInt32 m_uiTargetSerial = 0; ///< makes every offscreen target's resource id unique
};

/// \brief Draws one transition picture over a view. See plSequenceTransitionCompositor.
class PL_SEQUENCER_DLL plSequenceTransitionRenderData : public plRenderData
{
  PL_ADD_DYNAMIC_REFLECTION(plSequenceTransitionRenderData, plRenderData);

public:
  plGALTextureHandle m_hOutgoing;
  plGALTextureHandle m_hIncoming; ///< a push only
  float m_fProgress = 0.0f;
  float m_fSoftness = 0.0f;
  plUInt8 m_uiMode = 0; ///< 0 dissolve, 1 wipe, 2 push
  plUInt8 m_uiDirection = 0;
};

class PL_SEQUENCER_DLL plSequenceTransitionRenderer : public plRenderer
{
  PL_ADD_DYNAMIC_REFLECTION(plSequenceTransitionRenderer, plRenderer);
  PL_DISALLOW_COPY_AND_ASSIGN(plSequenceTransitionRenderer);

public:
  plSequenceTransitionRenderer();
  ~plSequenceTransitionRenderer();

  virtual void GetSupportedRenderDataTypes(plHybridArray<const plRTTI*, 8>& ref_types) const override;
  virtual void GetSupportedRenderDataCategories(plHybridArray<plRenderData::Category, 8>& ref_categories) const override;
  virtual void RenderBatch(const plRenderViewContext& renderViewContext, const plRenderPipelinePass* pPass, const plRenderDataBatch& batch) const override;

private:
  plShaderResourceHandle m_hShader;
  plConstantBufferStorageHandle m_hConstantBuffer;
};
