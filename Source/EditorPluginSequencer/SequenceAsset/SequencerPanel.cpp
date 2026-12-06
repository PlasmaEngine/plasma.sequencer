#include <EditorPluginSequencer/EditorPluginSequencerPCH.h>

#include <Core/World/Component.h>
#include <Core/World/GameObject.h>
#include <EditorPluginSequencer/SequenceAsset/SequenceRenderEngineDlg.h>
#include <EditorPluginSequencer/SequenceAsset/SequenceTrackTypes.h>
#include <EditorPluginSequencer/SequenceAsset/SequencerPanel.h>
#include <EditorUi/Surface.h>
#include <GuiFoundation/EngineUi/EngineColorDialog.h>
#include <GuiFoundation/EngineUi/EnginePrompt.h>
#include <GuiFoundation/EngineUi/EngineUiControlStrip.h>
#include <GuiFoundation/UIServices/DynamicStringEnum.h>
#include <GuiFoundation/UIServices/UIServices.h>
#include <ToolsFoundation/Command/TreeCommands.h>
#include <ToolsFoundation/Object/DocumentObjectManager.h>
#include <ToolsFoundation/Selection/SelectionManager.h>

namespace
{
  // menu ids: the add-track menu, then the rows' menus. Scoped in a struct because the track view has its own menu
  // ids with the same names, and the two files can share a unity file.
  struct PanelMenuId
  {
    enum : plUInt32
    {
      AddPosition = 1,
      AddRotation,
      AddScale,
      AddProperty,
      AddLane = 10,         ///< + plSequenceClipKind: a clip lane on the binding
      AddSequenceLane = 20, ///< + plSequenceClipKind: a sequence-level clip lane
      AddEventLane = 30,    ///< the binding's Events lane
      AddFade = 40,         ///< sequence-level curve tracks
      AddTimeDilation,
      AddConsoleVariable,
      CutToCamera = 100,    ///< + camera index
      AddTrigger = 1000,    ///< + trigger index
      AddClipHere = 2000,
      RemoveLane,
      AddTrackMenu,
      Rebind,
      RemoveRow,
      GameplayBlendIn = 3000,
      GameplayBlendOut,
      GameplayBlendCurve,
      ToggleMute = 3100,
      ToggleSolo,
      ToggleLock,
      MoveToFolder,
      LeaveFolder,
      RenameFolder,
      DissolveFolder,
      FadeColour,
      RenameVariable,
      ShowProperties,
      ToggleCurve,
      IsolateRows,
      ShowAllRows,
      Issue = 5000, ///< + index into the validator's findings
    };
  };

  constexpr const char* s_BlendCurves[] = {"Linear", "Ease In-Out", "Ease Out"};

  constexpr const char* s_Snaps[] = {"Frame", "Half Frame", "Free"};

  /// "mm:ss.mmm"
  plString FormatTimecode(plUInt64 uiTicks)
  {
    const plUInt64 uiMilliseconds = (uiTicks * 1000 + plSequenceTicksPerSecond / 2) / plSequenceTicksPerSecond;
    const plUInt32 uiMinutes = static_cast<plUInt32>(uiMilliseconds / 60000);
    const plUInt32 uiSeconds = static_cast<plUInt32>((uiMilliseconds / 1000) % 60);
    const plUInt32 uiRest = static_cast<plUInt32>(uiMilliseconds % 1000);

    plStringBuilder s;
    s.SetFormat("{}:{}.{}", plArgU(uiMinutes, 2, true), plArgU(uiSeconds, 2, true), plArgU(uiRest, 3, true));
    return s;
  }
} // namespace

plSequencerPanel::plSequencerPanel(plSequenceAssetDocument* pDocument)
  : plEditorUiContent("SequencerPanel")
  , m_pDocument(pDocument)
{
  m_pModel = PL_DEFAULT_NEW(plSequenceModel, pDocument);

  // The transport is controls only; the track view's ruler is the single source of time, lined up with the lanes.
  CreateTransport();

  // the track view, whose head column is the binding outliner
  m_pTimeline = static_cast<plEditorUiTrackView*>(AddChild(plUniquePtr<plEditorUiContent>(PL_DEFAULT_NEW(plEditorUiTrackView, "SequencerTrackView"))));
  m_pTrackView = PL_DEFAULT_NEW(plSequenceTrackView, *m_pTimeline);
  m_pTrackView->SetModel(m_pModel.Borrow());
  ConnectTrackView();

  CreateStatusRow();
  CreateIsolateBar();

  m_pModel->m_Events.AddEventHandler(plMakeDelegate(&plSequencerPanel::OnModelEvent, this));
  m_pDocument->m_SequenceEvents.AddEventHandler(plMakeDelegate(&plSequencerPanel::SequenceEventHandler, this));

  UpdateTransportState();
}

plSequencerPanel::~plSequencerPanel()
{
  m_pTimeline->m_Events.RemoveEventHandler(plMakeDelegate(&plSequencerPanel::OnTrackViewEvent, this));
  m_pModel->m_Events.RemoveEventHandler(plMakeDelegate(&plSequencerPanel::OnModelEvent, this));
  m_pDocument->m_SequenceEvents.RemoveEventHandler(plMakeDelegate(&plSequencerPanel::SequenceEventHandler, this));
}

void plSequencerPanel::OnUiUpdate()
{
  if (!IsReady())
    return;

  // the transport, the isolate bar and the status row are as high as their rows, the timeline takes the rest
  const plVec2 vSize = GetSurface()->GetLogicalSize();
  const float fTransport = m_pTransport->GetHeight();
  const float fIsolate = m_pTrackView->IsIsolating() ? m_pIsolateBar->GetHeight() : 0.0f;
  const float fStatus = m_pStatus->GetHeight();
  const float fTimeline = plMath::Max(vSize.y - fTransport - fIsolate - fStatus, 0.0f);

  SetChildRect(m_pTransport, plRectFloat(0, 0, vSize.x, fTransport));
  SetChildRect(m_pIsolateBar, plRectFloat(0, fTransport, vSize.x, fIsolate)); // empty, so hidden, unless isolating
  SetChildRect(m_pTimeline, plRectFloat(0, fTransport + fIsolate, vSize.x, fTimeline));
  SetChildRect(m_pStatus, plRectFloat(0, fTransport + fIsolate + fTimeline, vSize.x, fStatus));

  // curves are also shown from the heads' C toggles and the C key
  if (m_pTransport->IsChecked(m_uiCurves) != m_pTrackView->IsAnyCurveShown())
    m_pTransport->SetChecked(m_uiCurves, m_pTrackView->IsAnyCurveShown());
}

void plSequencerPanel::ConnectTrackView()
{
  m_pTrackView->m_OnRowSelectionChanged = [this]()
  { ReportTrackSelection(); };
  m_pTrackView->m_OnKeySelected = [this](const plUuid& trackGuid, const plUuid& cpGuid)
  {
    if (m_OnKeyPicked)
      m_OnKeyPicked(trackGuid, cpGuid);
  };
  m_pTrackView->m_OnScrubRequested = [this](plUInt64 uiTick)
  { m_pDocument->SetScrubberPosition(uiTick); };
  m_pTrackView->m_OnRowContextMenuRequested = [this](const plVec2& vPosition)
  { ShowRowMenu(vPosition); };
  m_pTrackView->m_OnRowAddRequested = [this](const plVec2& vPosition)
  { ShowAddTrackMenu(vPosition); };
  m_pTrackView->m_OnRowDeleteRequested = [this]()
  { OnDeleteSelected(); };
  m_pTrackView->m_OnIsolationChanged = [this]()
  { UpdateIsolationState(); };
}

void plSequencerPanel::CreateIsolateBar()
{
  using plEditorUi::Icon;

  m_pIsolateBar = static_cast<plEditorUiControlStrip*>(AddChild(plUniquePtr<plEditorUiContent>(PL_DEFAULT_NEW(plEditorUiControlStrip))));
  m_uiIsolateCount = m_pIsolateBar->AddLabel("Isolated 0 of 0 rows", 200.0f);
  m_uiIsolateSolo = m_pIsolateBar->AddIconTextButton(Icon::Follow, "Solo these too", "Solo the isolated rows, so the preview plays only what is shown.");
  m_uiIsolateShowAll = m_pIsolateBar->AddIconTextButton(Icon::Visible, "Show all", "Show every row again. [Shift]+I");
  m_pIsolateBar->AddHint("Isolation is a view setting: the sequence and the game are unchanged.");

  m_pIsolateBar->m_OnChanged = [this](plUInt32 uiControl, plInt32)
  {
    if (uiControl == m_uiIsolateSolo)
      m_pTrackView->SoloIsolatedRows();
    else if (uiControl == m_uiIsolateShowAll)
      m_pTrackView->ShowAllRows();
  };
}

void plSequencerPanel::UpdateIsolationState()
{
  plUInt32 uiIsolated = 0, uiTotal = 0;
  m_pTrackView->GetIsolationCounts(uiIsolated, uiTotal);

  plStringBuilder s;
  s.SetFormat("Isolated {} of {} rows", uiIsolated, uiTotal);
  m_pIsolateBar->SetText(m_uiIsolateCount, s);
  m_pTransport->SetChecked(m_uiIsolate, m_pTrackView->IsIsolating());
}

void plSequencerPanel::ReportTrackSelection()
{
  if (m_OnTrackSelectionChanged)
    m_OnTrackSelectionChanged();
}

void plSequencerPanel::OnModelEvent(const plSequenceModelEvent& e)
{
  if (e.m_Type == plSequenceModelEvent::Type::ModelRebuilt)
    ReportTrackSelection();
}

void plSequencerPanel::ShowAddTrackMenu(const plVec2& vPosition)
{
  plEditorUiMenu menu;
  const plUuid bindingGuid = GetTargetBinding();
  BuildAddTrackMenu(menu, bindingGuid);
  m_pTimeline->ShowContextMenu(vPosition, std::move(menu), [this, bindingGuid, vPosition](plUInt32 uiId)
    { OnAddTrackPicked(uiId, bindingGuid, vPosition); });
}

//////////////////////////////////////////////////////////////////////////
// Transport

void plSequencerPanel::CreateTransport()
{
  using plEditorUi::Icon;

  m_pTransport = static_cast<plEditorUiControlStrip*>(AddChild(plUniquePtr<plEditorUiContent>(PL_DEFAULT_NEW(plEditorUiControlStrip))));

  // authoring first, then playback, recording and rendering, then time, snapping and length
  m_uiAddBinding = m_pTransport->AddIconTextButton(Icon::Add, "Binding", "Add a binding for the object selected in the Scenegraph panel.");
  m_uiAddTrack = m_pTransport->AddIconTextButton(Icon::Add, "Track", "Add a track to the selected binding.");
  m_pTransport->AddSeparator();

  // how the rows show: their curves in the lanes, and only some of them
  m_uiCurves = m_pTransport->AddIconTextButton(Icon::Curve, "Curves", "Show the curves of the selected rows in their lanes, or of every row when none is selected. [C]", true);
  m_uiIsolate = m_pTransport->AddIconTextButton(Icon::Filter, "Isolate", "Show only the selected rows, with their parents and children. [Shift]+I", true);
  m_pTransport->AddSeparator();

  m_uiToStart = m_pTransport->AddIconButton(Icon::ToStart, "Jump to start");
  m_uiPrevFrame = m_pTransport->AddIconButton(Icon::StepBack, "Previous frame");
  m_uiPlay = m_pTransport->AddIconButton(Icon::Play, "Play / Pause");
  m_uiNextFrame = m_pTransport->AddIconButton(Icon::StepForward, "Next frame");
  m_uiToEnd = m_pTransport->AddIconButton(Icon::ToEnd, "Jump to end");
  m_uiLoop = m_pTransport->AddIconButton(Icon::Repeat, "Loop playback", true);
  m_pTransport->AddSeparator();

  // With auto-key armed, moving an object with the gizmos (or editing it in the property grid) records a key at the
  // playhead instead of being discarded.
  m_uiAutoKey = m_pTransport->AddIconTextButton(Icon::Record, "AUTO-KEY", "Auto-key: record changes to the context scene as keys at the playhead. With this off, the scene cannot be edited from here.", true, plEditorUi::Danger());
  m_uiPilot = m_pTransport->AddIconButton(Icon::Camera, "Pilot: view through the camera of the active cut while scrubbing.", true);
  m_uiRender = m_pTransport->AddIconTextButton(Icon::Render, "Render...", "Render this sequence to an image sequence, and optionally a video.");
  m_uiValidate = m_pTransport->AddIconTextButton(Icon::Check, "Check", "Check the sequence for things that will not work in the game: bindings and cameras that find no object, clips with nothing to play, lines too fast to read.");
  m_pTransport->AddSeparator();

  // The readout reads as one line, "00:03.200 f 96 / 00:12.000": each part is as wide as its longest text, so the
  // labels update without the strip being rebuilt while playing.
  auto codeWidth = [](plStringView sLongest)
  { return plMath::Ceil(plEditorUi::MeasureCodeText(sLongest, plEditorUi::FontSize - 1)) + 2.0f; };
  m_uiTime = m_pTransport->AddCodeLabel("00:00.000", codeWidth("00:00.000"));
  m_uiFrame = m_pTransport->AddCodeLabel("f 0", codeWidth("f 0000"));
  m_pTransport->SetColor(m_uiFrame, plEditorUi::Accent());
  m_uiTotal = m_pTransport->AddCodeLabel("/ 00:00.000", codeWidth("/ 00:00.000"));
  m_pTransport->SetColor(m_uiTotal, plEditorUi::Dim());
  m_uiFps = m_pTransport->AddCodeLabel("30 fps", codeWidth("120 fps"));
  m_pTransport->SetColor(m_uiFps, plEditorUi::Dim());
  m_pTransport->AddSeparator();

  plHybridArray<plString, 3> snaps;
  for (const char* szSnap : s_Snaps)
    snaps.PushBack(szSnap);
  m_uiSnap = m_pTransport->AddDropdown(snaps, 0, "Snapping applied to scrubbing and key dragging.", 140.0f);
  m_pTransport->SetLead(m_uiSnap, "Snap");
  m_uiDuration = m_pTransport->AddNumberField("DUR", "s", "0.00", "Duration", 96.0f);
  m_pTransport->AddSpacer();

  m_pTransport->SetChecked(m_uiAutoKey, m_pDocument->GetAutoKey());
  m_pTransport->SetChecked(m_uiPilot, m_pDocument->GetPilotCamera());

  m_pTransport->m_OnChanged = [this](plUInt32 uiControl, plInt32 iValue)
  { OnTransport(uiControl, iValue); };
}

void plSequencerPanel::OnTransport(plUInt32 uiControl, plInt32 iValue)
{
  if (uiControl == m_uiAddBinding)
  {
    OnAddBinding();
  }
  else if (uiControl == m_uiAddTrack)
  {
    plEditorUiMenu menu;
    const plUuid bindingGuid = GetTargetBinding();
    BuildAddTrackMenu(menu, bindingGuid);

    const plRectFloat rect = m_pTransport->GetControlRect(m_uiAddTrack);
    m_pTransport->ShowMenu(m_uiAddTrack, menu, [this, bindingGuid](plUInt32 uiId)
      { OnAddTrackPicked(uiId, bindingGuid, plVec2(plSequenceTrackView::HeadWidth * 0.5f, 0.0f)); });
    PL_IGNORE_UNUSED(rect);
  }
  else if (uiControl == m_uiValidate)
    ShowValidation();
  else if (uiControl == m_uiCurves)
  {
    plDynamicArray<plUInt32> rows;
    m_pTrackView->GetSelectedRows(rows);
    if (rows.IsEmpty())
      m_pTrackView->SetAllCurvesShown(!m_pTrackView->IsAnyCurveShown());
    else
      m_pTrackView->ToggleCurvesOfSelectedRows();

    m_pTransport->SetChecked(m_uiCurves, m_pTrackView->IsAnyCurveShown());
  }
  else if (uiControl == m_uiIsolate)
  {
    if (m_pTrackView->IsIsolating())
      m_pTrackView->ShowAllRows();
    else
      m_pTrackView->IsolateSelectedRows();

    UpdateIsolationState(); // nothing selected isolates nothing, so the button springs back
  }
  else if (uiControl == m_uiToStart)
    m_pDocument->SetScrubberPosition(m_pDocument->GetRangeStartTick());
  else if (uiControl == m_uiPrevFrame)
    OnStepFrame(-1);
  else if (uiControl == m_uiPlay)
    m_pDocument->SetPlayAnimation(!m_pDocument->GetPlayAnimation());
  else if (uiControl == m_uiNextFrame)
    OnStepFrame(+1);
  else if (uiControl == m_uiToEnd)
    m_pDocument->SetScrubberPosition(m_pDocument->GetRangeEndTick());
  else if (uiControl == m_uiLoop)
    m_pDocument->SetRepeatAnimation(iValue != 0);
  else if (uiControl == m_uiAutoKey)
    m_pDocument->SetAutoKey(iValue != 0);
  else if (uiControl == m_uiPilot)
    m_pDocument->SetPilotCamera(iValue != 0);
  else if (uiControl == m_uiRender)
  {
    // The dialog's modal loop draws through the UI runtime's tick, which does nothing while a frame is being rendered,
    // and a control event can arrive inside one. Opened from the timer, outside any frame, it always draws.
    m_Timers.Start(plTime::MakeZero(), [this]()
      { plSequenceRenderEngineDlg::Open(m_pDocument); });
  }
  else if (uiControl == m_uiSnap)
  {
    m_pTrackView->SetSnapMode(iValue == 1 ? plSequenceTrackView::SnapMode::HalfFrame : iValue == 2 ? plSequenceTrackView::SnapMode::Free
                                                                                                    : plSequenceTrackView::SnapMode::Frame);
  }
  else if (uiControl == m_uiDuration)
  {
    double fSeconds = 0.0;
    if (plConversionUtils::StringToFloat(m_pTransport->GetText(m_uiDuration), fSeconds).Succeeded())
      m_pDocument->SetDurationTicks(static_cast<plUInt64>(plMath::Clamp(fSeconds, 0.1, 3600.0) * static_cast<double>(plSequenceTicksPerSecond)));

    UpdateTransportState();
  }
}

void plSequencerPanel::UpdateTransportState()
{
  const plUInt64 uiTick = m_pDocument->GetScrubberPosition();
  const plUInt64 uiDuration = m_pDocument->GetDurationTicks();
  const plUInt16 uiFps = plMath::Max<plUInt16>(1, m_pDocument->GetProperties()->m_uiFramesPerSecond);
  const plUInt64 uiFrame = (uiTick * uiFps) / plSequenceTicksPerSecond;

  plStringBuilder s;
  m_pTransport->SetText(m_uiTime, FormatTimecode(uiTick));
  s.SetFormat("f {}", uiFrame);
  m_pTransport->SetText(m_uiFrame, s);
  s.Set("/ ", FormatTimecode(uiDuration));
  m_pTransport->SetText(m_uiTotal, s);
  s.SetFormat("{} fps", uiFps);
  m_pTransport->SetText(m_uiFps, s);

  m_pTransport->SetIcon(m_uiPlay, m_pDocument->GetPlayAnimation() ? plEditorUi::Icon::Pause : plEditorUi::Icon::Play);
  m_pTransport->SetChecked(m_uiLoop, m_pDocument->GetRepeatAnimation());

  s.SetFormat("{}", plArgF(static_cast<double>(uiDuration) / static_cast<double>(plSequenceTicksPerSecond), 2));
  m_pTransport->SetText(m_uiDuration, s);
}

//////////////////////////////////////////////////////////////////////////
// Status row

void plSequencerPanel::CreateStatusRow()
{
  m_pStatus = static_cast<plEditorUiControlStrip*>(AddChild(plUniquePtr<plEditorUiContent>(PL_DEFAULT_NEW(plEditorUiControlStrip))));

  m_uiSelection = m_pStatus->AddLabel("0 keys selected", 160.0f);
  m_pStatus->AddHint("Ruler: drag scrubs, wheel zooms, right-drag pans \xC2\xB7 double-click adds \xC2\xB7 [Del] \xC2\xB7 [Ctrl]+C / V / D \xC2\xB7 [S] splits a clip \xC2\xB7 [M] mutes \xC2\xB7 [I] / [O] range \xC2\xB7 [PgUp] / [PgDn] previous / next key \xC2\xB7 [C] curves \xC2\xB7 [Shift]+S solo \xC2\xB7 [Shift]+I isolate \xC2\xB7 [Ctrl] / [Shift]-click heads to pick rows");

  m_pTimeline->m_Events.AddEventHandler(plMakeDelegate(&plSequencerPanel::OnTrackViewEvent, this));
}

void plSequencerPanel::OnTrackViewEvent(const plEngineTrackViewEvent& e)
{
  if (e.m_Type == plEngineTrackViewEvent::Type::SelectionChanged)
    UpdateSelectionStatus();
}

void plSequencerPanel::UpdateSelectionStatus()
{
  const plEditorUiTrackView* pView = m_pTimeline;
  const plUInt32 uiKeys = pView->GetSelectedKeys().GetCount();

  plStringBuilder s;
  if (pView->GetSelectedClip() != 0)
    s = "1 clip selected";
  else if (pView->GetSelectedMarker() != 0)
    s = "1 marker selected";
  else
    s.SetFormat("{} {} selected", uiKeys, uiKeys == 1 ? "key" : "keys");

  m_pStatus->SetText(m_uiSelection, s);
}

void plSequencerPanel::SequenceEventHandler(const plSequenceAssetEvent& e)
{
  switch (e.m_Type)
  {
    case plSequenceAssetEvent::Type::DurationChanged:
    case plSequenceAssetEvent::Type::ScrubberPositionChanged:
      UpdateTransportState();
      m_pTrackView->Refresh();
      break;

    case plSequenceAssetEvent::Type::PlaybackChanged:
      UpdateTransportState();
      break;
  }
}

void plSequencerPanel::OnStepFrame(int iDirection)
{
  const plInt64 iStep = static_cast<plInt64>(m_pDocument->GetTicksPerFrame()) * iDirection;
  const plInt64 iNew = static_cast<plInt64>(m_pDocument->GetScrubberPosition()) + iStep;

  m_pDocument->SetScrubberPosition(static_cast<plUInt64>(plMath::Clamp<plInt64>(iNew, 0, static_cast<plInt64>(m_pDocument->GetDurationTicks()))));
}

//////////////////////////////////////////////////////////////////////////
// Rows

plUuid plSequencerPanel::GetSelectedTrack() const
{
  const plSequenceModel::FlatRow* pRow = m_pTrackView->GetSelectedRow();
  if (pRow == nullptr || pRow->IsBinding() || pRow->IsClipLane())
    return plUuid(); // nothing, or a binding or lane row

  return pRow->m_ObjectGuid;
}

void plSequencerPanel::GetSelectedAxisTracks(plHybridArray<plUuid, 4>& out_tracks) const
{
  out_tracks.Clear();

  if (const plSequenceModel::FlatRow* pRow = m_pTrackView->GetSelectedRow())
    out_tracks = pRow->m_AxisTracks;
}

plUuid plSequencerPanel::GetTargetBinding() const
{
  const plSequenceModel::FlatRow* pRow = m_pTrackView->GetSelectedRow();
  const auto& rows = m_pModel->GetFlatRows();

  if (pRow == nullptr)
  {
    // fall back to the first binding, so "add track" works right after "add binding"
    for (const auto& row : rows)
    {
      if (row.m_Kind == plSequenceModel::RowKind::Binding)
        return row.m_ObjectGuid;
    }
    return plUuid();
  }

  // the row's binding: itself, or the nearest binding above it
  for (plInt32 iNode = pRow->m_iNode; iNode >= 0; iNode = m_pModel->GetNode(iNode).m_iParent)
  {
    const plSequenceModel::Node& node = m_pModel->GetNode(iNode);
    if (node.m_Kind == plSequenceModel::RowKind::Binding)
      return node.m_ObjectGuid;
  }

  return plUuid();
}

void plSequencerPanel::ShowValidation()
{
  m_Issues.Clear();
  m_pDocument->Validate(m_Issues);

  if (m_Issues.IsEmpty())
  {
    plEditorUiServices::ShowAllDocumentsTemporaryStatusBarMessage(plFmt("Sequence check: no problems found."), plTime::MakeFromSeconds(4));
    return;
  }

  // errors first, each one an item that selects what it is about
  plEditorUiMenu menu;
  plUInt32 uiErrors = 0;
  for (const plSequenceIssue& issue : m_Issues)
  {
    if (issue.m_Severity == plSequenceIssue::Severity::Error)
      ++uiErrors;
  }

  plStringBuilder sHead;
  sHead.SetFormat("{} {}, {} {}", uiErrors, uiErrors == 1 ? "error" : "errors", m_Issues.GetCount() - uiErrors, m_Issues.GetCount() - uiErrors == 1 ? "warning" : "warnings");
  menu.AddAction(sHead, 0).m_bEnabled = false;
  menu.AddSeparator();

  for (plUInt32 uiPass = 0; uiPass < 2; ++uiPass)
  {
    const plSequenceIssue::Severity severity = uiPass == 0 ? plSequenceIssue::Severity::Error : plSequenceIssue::Severity::Warning;

    for (plUInt32 i = 0; i < m_Issues.GetCount(); ++i)
    {
      if (m_Issues[i].m_Severity != severity)
        continue;

      auto& item = menu.AddAction(m_Issues[i].m_sText, PanelMenuId::Issue + i);
      item.m_bDanger = severity == plSequenceIssue::Severity::Error;
      item.m_sIcon = plEditorUi::IconPath(severity == plSequenceIssue::Severity::Error ? plEditorUi::Icon::Clear : plEditorUi::Icon::Locate);
    }
  }

  m_pTransport->ShowMenu(m_uiValidate, menu, [this](plUInt32 uiId)
    {
    if (uiId < PanelMenuId::Issue || uiId - PanelMenuId::Issue >= m_Issues.GetCount())
      return;

    const plSequenceIssue& issue = m_Issues[uiId - PanelMenuId::Issue];
    const plDocumentObject* pObject = issue.m_Object.IsValid() ? m_pDocument->GetObjectManager()->GetObject(issue.m_Object) : nullptr;
    if (pObject == nullptr)
      return;

    // the row it is on, the object in the property grid, and the playhead where it starts
    m_pTrackView->SelectRowFor(pObject->GetType()->IsDerivedFrom<plSequenceClip>() && pObject->GetParent() != nullptr ? pObject->GetParent()->GetGuid() : issue.m_Object);
    m_pDocument->GetSelectionManager()->SetSelection(pObject);

    if (pObject->GetType()->FindPropertyByName("StartTick") != nullptr)
      m_pDocument->SetScrubberPosition(plMath::Min(pObject->GetTypeAccessor().GetValue("StartTick").ConvertTo<plUInt64>(), m_pDocument->GetDurationTicks())); });
}

void plSequencerPanel::SetBindingFolderByPrompt(const plUuid& bindingGuid)
{
  const plDocumentObject* pBindingObj = m_pDocument->GetObjectManager()->GetObject(bindingGuid);
  if (pBindingObj == nullptr)
    return;

  bool bOk = false;
  const plString sFolder = plEnginePrompt::GetText("Move to Folder", "Folder name. Bindings that name the same folder are shown together:",
    pBindingObj->GetTypeAccessor().GetValue("Folder").ConvertTo<plString>(), &bOk);
  if (bOk)
    m_pDocument->SetBindingFolder(bindingGuid, sFolder);
}

void plSequencerPanel::RenameFolder(plStringView sFolder, bool bDissolve)
{
  plString sNewName;
  if (!bDissolve)
  {
    bool bOk = false;
    sNewName = plEnginePrompt::GetText("Rename Folder", "Folder name:", sFolder, &bOk);
    if (!bOk || sNewName.IsEmpty() || sNewName == sFolder)
      return;
  }

  // one undo step for every binding in the folder
  plHybridArray<plUuid, 16> bindings;
  const plDocumentObject* pPropObj = m_pDocument->GetPropertyObject();
  for (plInt32 b = 0; b < pPropObj->GetTypeAccessor().GetCount("Bindings"); ++b)
  {
    const plVariant guid = pPropObj->GetTypeAccessor().GetValue("Bindings", b);
    const plDocumentObject* pBindingObj = guid.IsA<plUuid>() ? m_pDocument->GetObjectManager()->GetObject(guid.Get<plUuid>()) : nullptr;
    if (pBindingObj != nullptr && pBindingObj->GetTypeAccessor().GetValue("Folder").ConvertTo<plString>() == sFolder)
      bindings.PushBack(guid.Get<plUuid>());
  }

  plCommandHistory* pHistory = m_pDocument->GetCommandHistory();
  pHistory->StartTransaction(bDissolve ? "Dissolve Folder" : "Rename Folder");

  for (const plUuid& bindingGuid : bindings)
    m_pDocument->SetBindingFolder(bindingGuid, sNewName);

  pHistory->FinishTransaction();
}

void plSequencerPanel::EditGlobalTrack(const plUuid& trackGuid, plUInt32 uiWhat)
{
  const plSequenceTrack* pTrack = m_pDocument->GetTrack(trackGuid);
  if (pTrack == nullptr)
    return;

  plSetObjectPropertyCommand cmd;
  cmd.m_Object = trackGuid;

  if (uiWhat == PanelMenuId::FadeColour)
  {
    plColor color = pTrack->m_GlobalColor;
    if (!plEngineColorDialog::PickColor(color, false, false, "Fade Colour"))
      return;

    cmd.m_sProperty = "GlobalColor";
    cmd.m_NewValue = color;
  }
  else
  {
    bool bOk = false;
    const plString sName = plEnginePrompt::GetText("Console Variable", "Name of the numeric console variable this track drives:", pTrack->m_sGlobalName, &bOk);
    if (!bOk)
      return;

    cmd.m_sProperty = "GlobalName";
    cmd.m_NewValue = sName;
  }

  plCommandHistory* pHistory = m_pDocument->GetCommandHistory();
  pHistory->StartTransaction(uiWhat == PanelMenuId::FadeColour ? "Fade Colour" : "Console Variable");
  pHistory->AddCommand(cmd).AssertSuccess();
  pHistory->FinishTransaction();
}

void plSequencerPanel::OnDeleteSelected()
{
  const plSequenceModel::FlatRow* pRow = m_pTrackView->GetSelectedRow();
  if (pRow == nullptr || pRow->IsCameraCutLane() || pRow->IsEventLane() || pRow->IsClipLane() || pRow->IsFolder())
    return;

  if (m_pDocument->IsLocked(pRow->m_ObjectGuid))
  {
    plEditorUiServices::ShowAllDocumentsTemporaryStatusBarMessage(plFmt("This row is locked. Unlock it to remove it."), plTime::MakeFromSeconds(4));
    return;
  }

  // Removing the objects fires the structure events the document listens to, so the preview
  // mapping drops those tracks and restores the properties they were driving.
  const bool bIsBinding = pRow->m_Kind == plSequenceModel::RowKind::Binding;
  const plUuid guid = pRow->m_ObjectGuid;

  plCommandHistory* pHistory = m_pDocument->GetCommandHistory();
  pHistory->StartTransaction(bIsBinding ? "Remove Binding" : "Remove Track");

  plRemoveObjectCommand cmd;
  cmd.m_Object = guid;

  if (pHistory->AddCommand(cmd).Failed())
  {
    pHistory->CancelTransaction();
    return;
  }

  pHistory->FinishTransaction();
}

void plSequencerPanel::ShowRowMenu(const plVec2& vPosition)
{
  using plEditorUi::Icon;
  using plEditorUi::IconPath;

  const plSequenceModel::FlatRow* pRow = m_pTrackView->GetSelectedRow();
  if (pRow == nullptr)
    return;

  const plSequenceModel::FlatRow row = *pRow;
  const plSequenceModel::Node& node = m_pModel->GetNode(row.m_iNode);
  const plUInt64 uiTick = m_pDocument->GetScrubberPosition();

  plStringBuilder sAt;
  sAt.SetFormat(" at {}s", plArgF(static_cast<double>(uiTick) / static_cast<double>(plSequenceTicksPerSecond), 2));

  plEditorUiMenu menu;
  m_MenuCameras.Clear();
  m_MenuTriggers.Clear();

  auto addDanger = [&](plStringView sLabel, plUInt32 uiId)
  {
    auto& item = menu.AddAction(sLabel, uiId);
    item.m_sIcon = IconPath(Icon::Clear);
    item.m_bDanger = true;
  };

  auto addToggle = [&](plStringView sLabel, plUInt32 uiId, bool bOn, Icon icon)
  {
    auto& item = menu.AddAction(sLabel, uiId);
    item.m_sIcon = IconPath(icon);
    item.m_bCheckable = true;
    item.m_bChecked = bOn;
  };

  // The row's own flags: a vector group has one when all of its axes do, a folder when all of its bindings do.
  const bool bFlagMuted = m_pTrackView->GetRowFlag(row, "Muted");
  const bool bFlagSolo = m_pTrackView->GetRowFlag(row, "Solo");
  const bool bFlagLocked = m_pTrackView->GetRowFlag(row, "Locked");
  const plString sFolderName = row.IsFolder() ? node.m_sDisplay : plString();

  if (row.IsCameraCutLane())
  {
    BuildCameraCutMenu(menu);

    // The lane's two ends: easing in from the player's camera and back out to it. Drawn as the first
    // cut's blend-in wedge and the last cut's blend-out wedge.
    const plSequenceData* pData = m_pDocument->GetProperties();
    auto seconds = [](plUInt64 uiTicks)
    { return static_cast<double>(uiTicks) / static_cast<double>(plSequenceTicksPerSecond); };

    menu.AddSeparator();
    plStringBuilder sLabel;
    sLabel.SetFormat("Blend In from Gameplay: {}s...", plArgF(seconds(pData->m_uiGameplayBlendInTicks), 2));
    menu.AddAction(sLabel, PanelMenuId::GameplayBlendIn);
    sLabel.SetFormat("Blend Out to Gameplay: {}s...", plArgF(seconds(pData->m_uiGameplayBlendOutTicks), 2));
    menu.AddAction(sLabel, PanelMenuId::GameplayBlendOut);
    sLabel.SetFormat("Gameplay Blend Curve: {}...", s_BlendCurves[plMath::Min<plUInt32>(pData->m_GameplayBlendCurve.GetValue(), 2)]);
    menu.AddAction(sLabel, PanelMenuId::GameplayBlendCurve);
  }
  else if (row.IsClipLane())
  {
    if (row.m_ClipKind == plSequenceClipKind::AudioTrigger)
    {
      // Triggers are a dynamic string enum, the same list plAudioTriggerComponent offers - typing one by hand is how
      // you get a clip that silently plays nothing.
      for (const plString& sTrigger : plDynamicStringEnum::GetDynamicEnum("AudioSystem.Trigger").GetAllValidValues())
        m_MenuTriggers.PushBack(sTrigger);

      if (m_MenuTriggers.IsEmpty())
      {
        menu.AddAction("No audio triggers registered in this project", 0).m_bEnabled = false;
      }
      else
      {
        auto& triggers = menu.AddSubmenu(plStringBuilder("Add Trigger", sAt));
        for (plUInt32 i = 0; i < m_MenuTriggers.GetCount(); ++i)
        {
          // the stored value is an asset GUID, so the menu shows the resolved name
          auto& item = triggers.m_Children.ExpandAndGetRef();
          item.m_sLabel = plSequenceWaveformCache::PayloadDisplayName(m_MenuTriggers[i]);
          item.m_uiId = PanelMenuId::AddTrigger + i;
        }
      }
    }
    else
    {
      menu.AddAction(plStringBuilder("Add Clip", sAt), PanelMenuId::AddClipHere).m_sIcon = IconPath(Icon::Add);
    }

    menu.AddSeparator();
    addDanger("Remove Lane and its Clips", PanelMenuId::RemoveLane);
  }
  else if (row.m_Kind == plSequenceModel::RowKind::Binding)
  {
    if (node.m_bUnresolved)
    {
      // A binding that resolves to nothing cannot gain tracks, so the repair comes first and the rest is disabled
      // with a reason.
      menu.AddAction("This binding's object is not in the attached scene", 0).m_bEnabled = false;
      menu.AddAction("Rebind to Selected Object...", PanelMenuId::Rebind);
      menu.AddSeparator();
      auto& add = menu.AddAction("Add Track...", PanelMenuId::AddTrackMenu);
      add.m_bEnabled = false;
      add.m_sTooltip = "Rebind this to an object first.";
    }
    else
    {
      menu.AddAction("Add Track...", PanelMenuId::AddTrackMenu).m_sIcon = IconPath(Icon::Add);
      menu.AddSeparator();
      menu.AddAction("Rebind to Selected Object...", PanelMenuId::Rebind);
    }

    // Mute leaves the binding out of the preview and of the game; solo previews only the soloed bindings and never
    // changes the game; lock stops timeline edits.
    menu.AddSeparator();
    addToggle("Mute", PanelMenuId::ToggleMute, bFlagMuted, Icon::Hidden);
    addToggle("Solo", PanelMenuId::ToggleSolo, bFlagSolo, Icon::Follow);
    addToggle("Lock", PanelMenuId::ToggleLock, bFlagLocked, Icon::Locked);

    menu.AddSeparator();
    menu.AddAction("Move to Folder...", PanelMenuId::MoveToFolder).m_sIcon = IconPath(Icon::Folder);
    if (node.m_iParent >= 0)
      menu.AddAction("Take out of Folder", PanelMenuId::LeaveFolder);

    // where a spawnable binding's prefab and placement are set
    menu.AddAction("Show Binding Properties", PanelMenuId::ShowProperties);

    menu.AddSeparator();
    addDanger("Remove Binding and its Tracks", PanelMenuId::RemoveRow);
  }
  else if (row.IsFolder())
  {
    menu.AddAction("Rename Folder...", PanelMenuId::RenameFolder);
    menu.AddAction("Dissolve Folder", PanelMenuId::DissolveFolder).m_sTooltip = "Takes every binding out of the folder; the bindings stay.";
  }
  else if (!row.IsEventLane())
  {
    const plSequenceTrack* pTrack = m_pDocument->GetTrack(row.m_ObjectGuid);

    if (node.m_bGlobalTrack && pTrack != nullptr)
    {
      if (pTrack->m_GlobalKind == plSequenceGlobalTrackKind::Fade)
        menu.AddAction("Fade Colour...", PanelMenuId::FadeColour);
      else if (pTrack->m_GlobalKind == plSequenceGlobalTrackKind::ConsoleVariable)
        menu.AddAction("Console Variable...", PanelMenuId::RenameVariable);
    }

    // a vector group's flags stand for all of its axes
    addToggle("Mute", PanelMenuId::ToggleMute, bFlagMuted, Icon::Hidden);
    addToggle("Solo", PanelMenuId::ToggleSolo, bFlagSolo, Icon::Follow);
    addToggle("Lock", PanelMenuId::ToggleLock, bFlagLocked, Icon::Locked);
    menu.AddSeparator();
    addDanger("Remove Track", PanelMenuId::RemoveRow);
  }

  // Lanes and folders solo too: what plays is what is soloed, at any level. The binding and track menus have it above.
  if (row.IsClipLane() || row.IsEventLane() || row.IsFolder())
  {
    menu.AddSeparator();
    addToggle("Solo", PanelMenuId::ToggleSolo, bFlagSolo, Icon::Follow);
    if (row.IsFolder())
    {
      addToggle("Mute", PanelMenuId::ToggleMute, bFlagMuted, Icon::Hidden);
      addToggle("Lock", PanelMenuId::ToggleLock, bFlagLocked, Icon::Locked);
    }
  }

  // how the rows show, which is the view's and never the sequence's
  if (!row.IsCameraCutLane())
  {
    menu.AddSeparator();
    if (m_pTrackView->CanShowCurve(row))
      addToggle("Show Curve", PanelMenuId::ToggleCurve, m_pTrackView->IsCurveShown(row), Icon::Curve);

    if (m_pTrackView->IsIsolating())
      menu.AddAction("Show All Rows", PanelMenuId::ShowAllRows).m_sIcon = IconPath(Icon::Visible);
    else
      menu.AddAction("Isolate", PanelMenuId::IsolateRows).m_sIcon = IconPath(Icon::Filter);
  }

  if (menu.m_Items.IsEmpty())
    return;

  m_pTimeline->ShowContextMenu(vPosition, std::move(menu), [this, row, uiTick, vPosition, bFlagMuted, bFlagSolo, bFlagLocked, sFolderName](plUInt32 uiId)
    {
    if (uiId == PanelMenuId::ToggleMute || uiId == PanelMenuId::ToggleLock || uiId == PanelMenuId::ToggleSolo)
    {
      const char* szFlag = uiId == PanelMenuId::ToggleMute ? "Muted" : uiId == PanelMenuId::ToggleLock ? "Locked" : "Solo";
      const bool bValue = !(uiId == PanelMenuId::ToggleMute ? bFlagMuted : uiId == PanelMenuId::ToggleLock ? bFlagLocked : bFlagSolo);

      // every selected row in one undo step; the menu's row is always among them
      plDynamicArray<plUInt32> rows;
      m_pTrackView->GetSelectedRows(rows);
      m_pTrackView->SetRowsFlag(rows, szFlag, bValue);
    }
    else if (uiId == PanelMenuId::ToggleCurve)
      m_pTrackView->ToggleCurvesOfSelectedRows();
    else if (uiId == PanelMenuId::IsolateRows)
      m_pTrackView->IsolateSelectedRows();
    else if (uiId == PanelMenuId::ShowAllRows)
      m_pTrackView->ShowAllRows();
    else if (uiId == PanelMenuId::MoveToFolder)
      SetBindingFolderByPrompt(row.m_ObjectGuid);
    else if (uiId == PanelMenuId::LeaveFolder)
      m_pDocument->SetBindingFolder(row.m_ObjectGuid, {});
    else if (uiId == PanelMenuId::RenameFolder || uiId == PanelMenuId::DissolveFolder)
      RenameFolder(sFolderName, uiId == PanelMenuId::DissolveFolder);
    else if (uiId == PanelMenuId::FadeColour || uiId == PanelMenuId::RenameVariable)
      EditGlobalTrack(row.m_ObjectGuid, uiId);
    else if (uiId == PanelMenuId::ShowProperties)
      m_pDocument->GetSelectionManager()->SetSelection(m_pDocument->GetObjectManager()->GetObject(row.m_ObjectGuid));
    else if (uiId >= PanelMenuId::CutToCamera && uiId < PanelMenuId::AddTrigger)
    {
      const plUInt32 uiCamera = uiId - PanelMenuId::CutToCamera;
      if (uiCamera < m_MenuCameras.GetCount())
        m_pDocument->AddCameraCut(m_MenuCameras[uiCamera], uiTick);
    }
    else if (uiId >= PanelMenuId::AddTrigger && uiId < PanelMenuId::AddClipHere)
    {
      const plUInt32 uiTrigger = uiId - PanelMenuId::AddTrigger;
      if (uiTrigger < m_MenuTriggers.GetCount())
        m_pDocument->AddClip(row.m_ObjectGuid, plSequenceClipKind::AudioTrigger, uiTick, m_MenuTriggers[uiTrigger]);
    }
    else if (uiId == PanelMenuId::AddClipHere)
      m_pDocument->AddClip(row.m_ObjectGuid, row.m_ClipKind, uiTick, "");
    else if (uiId == PanelMenuId::RemoveLane)
      m_pDocument->RemoveClipLane(row.m_ObjectGuid, row.m_ClipKind);
    else if (uiId == PanelMenuId::Rebind)
      RebindToSelection(row.m_ObjectGuid);
    else if (uiId == PanelMenuId::RemoveRow)
      OnDeleteSelected();
    else if (uiId == PanelMenuId::GameplayBlendIn || uiId == PanelMenuId::GameplayBlendOut || uiId == PanelMenuId::GameplayBlendCurve)
      EditGameplayBlend(uiId);
    else if (uiId == PanelMenuId::AddTrackMenu)
    {
      plEditorUiMenu addMenu;
      BuildAddTrackMenu(addMenu, row.m_ObjectGuid);
      const plUuid bindingGuid = row.m_ObjectGuid;
      m_pTimeline->ShowContextMenu(vPosition, std::move(addMenu), [this, bindingGuid, vPosition](plUInt32 uiPicked)
        { OnAddTrackPicked(uiPicked, bindingGuid, vPosition); });
    } });
}

void plSequencerPanel::BuildCameraCutMenu(plEditorUiMenu& ref_menu)
{
  m_MenuCameras.Clear();
  plDynamicArray<const plDocumentObject*> cameras;
  m_pDocument->CollectContextCameras(cameras);

  if (cameras.IsEmpty())
  {
    ref_menu.AddAction("No cameras in the attached scene", 0).m_bEnabled = false;
    return;
  }

  const plUInt64 uiTick = m_pDocument->GetScrubberPosition();

  plStringBuilder sLabel;
  sLabel.SetFormat("Cut to camera at {}s", plArgF(static_cast<double>(uiTick) / static_cast<double>(plSequenceTicksPerSecond), 2));
  auto& cuts = ref_menu.AddSubmenu(sLabel);
  cuts.m_sIcon = plEditorUi::IconPath(plEditorUi::Icon::Camera);

  for (const plDocumentObject* pCamera : cameras)
  {
    plStringBuilder sName = pCamera->GetTypeAccessor().GetValue("Name").ConvertTo<plString>();
    if (sName.IsEmpty())
      sName = "<unnamed>";

    auto& item = cuts.m_Children.ExpandAndGetRef();
    item.m_sLabel = sName;
    item.m_uiId = PanelMenuId::CutToCamera + m_MenuCameras.GetCount();
    m_MenuCameras.PushBack(pCamera);
  }
}

void plSequencerPanel::BuildAddTrackMenu(plEditorUiMenu& ref_menu, const plUuid& bindingGuid)
{
  // Everything here comes from the track type list, grouped by where a type lives. A type that the
  // sequence or binding can only have one of, and already has, is shown disabled with the reason.
  auto hasLane = [&](const plDocumentObject* pOwner, plInt64 iLaneValue, plInt32 iClipKind) -> bool
  {
    if (pOwner == nullptr)
      return false;

    for (plInt32 i = 0; i < pOwner->GetTypeAccessor().GetCount("ClipLanes"); ++i)
    {
      if (pOwner->GetTypeAccessor().GetValue("ClipLanes", i).ConvertTo<plInt64>() == iLaneValue)
        return true;
    }

    if (iClipKind >= 0)
    {
      for (plInt32 i = 0; i < pOwner->GetTypeAccessor().GetCount("Clips"); ++i)
      {
        const plVariant guid = pOwner->GetTypeAccessor().GetValue("Clips", i);
        const plDocumentObject* pClip = guid.IsA<plUuid>() ? m_pDocument->GetObjectManager()->GetObject(guid.Get<plUuid>()) : nullptr;
        if (pClip != nullptr && pClip->GetTypeAccessor().GetValue("Kind").ConvertTo<plInt64>() == iClipKind)
          return true;
      }
    }

    return false;
  };

  auto addItem = [&](plEditorUiMenuItem& ref_parent, const plSequenceTrackType& type, plUInt32 uiId, bool bPresent, const char* szWhyNot)
  {
    auto& item = ref_parent.m_Children.ExpandAndGetRef();
    item.m_sLabel = type.m_sName;
    item.m_sIcon = type.m_sIcon;
    item.m_sTooltip = type.m_sDescription;
    item.m_uiId = uiId;
    if (bPresent)
    {
      item.m_bEnabled = false;
      item.m_sShortcut = szWhyNot;
    }
  };

  // sequence tracks: need nothing in the level
  {
    const plDocumentObject* pPropObj = m_pDocument->GetPropertyObject();
    auto& sequence = ref_menu.AddSubmenu("Sequence Track");
    sequence.m_sIcon = ":/AssetIcons/Sequence.svg";

    for (const plSequenceTrackType& type : plSequenceTrackTypes::GetAll())
    {
      if (!type.CanLiveOn(plSequenceTrackFamily::Sequence))
        continue;

      if (type.m_Lane == plSequenceTrackLane::Clips)
        addItem(sequence, type, PanelMenuId::AddSequenceLane + type.m_iClipKind, hasLane(pPropObj, type.m_iClipKind, type.m_iClipKind), "added");
      else if (type.m_Lane == plSequenceTrackLane::Fade)
        addItem(sequence, type, PanelMenuId::AddFade, false, "");
      else if (type.m_Lane == plSequenceTrackLane::TimeDilation)
        addItem(sequence, type, PanelMenuId::AddTimeDilation, m_pDocument->HasGlobalTrack(plSequenceGlobalTrackKind::TimeDilation), "added");
      else if (type.m_Lane == plSequenceTrackLane::ConsoleVariable)
        addItem(sequence, type, PanelMenuId::AddConsoleVariable, false, "");
      else
        addItem(sequence, type, 0, true, "always shown"); // camera cuts and events are pinned to the top
    }
  }

  if (!bindingGuid.IsValid())
  {
    ref_menu.AddSeparator();
    ref_menu.AddAction("Select a binding to add object tracks", 0).m_bEnabled = false;
    return;
  }

  ref_menu.AddSeparator();

  // object tracks of the selected binding
  const plDocumentObject* pBindingObj = m_pDocument->GetObjectManager()->GetObject(bindingGuid);

  for (const plSequenceTrackType& type : plSequenceTrackTypes::GetAll())
  {
    if (!type.CanLiveOn(plSequenceTrackFamily::Object))
      continue;

    switch (type.m_Lane)
    {
      case plSequenceTrackLane::Transform:
      {
        // Transform channels are authored as whole values: one Position row over its X/Y/Z tracks.
        auto& transform = ref_menu.AddSubmenu(type.m_sName);
        transform.m_sIcon = type.m_sIcon;

        const char* szChannels[] = {"Position", "Rotation", "Scale"};
        const plUInt32 uiIds[] = {PanelMenuId::AddPosition, PanelMenuId::AddRotation, PanelMenuId::AddScale};
        for (plUInt32 i = 0; i < 3; ++i)
        {
          auto& item = transform.m_Children.ExpandAndGetRef();
          item.m_sLabel = szChannels[i];
          item.m_uiId = uiIds[i];
        }
        break;
      }

      case plSequenceTrackLane::Property:
        // the reflection-driven picker: searchable, grouped by object and component, covering descendants; it lists
        // colour properties too, which become colour tracks
        ref_menu.AddAction("Property / Colour...", PanelMenuId::AddProperty).m_sIcon = plEditorUi::IconPath(plEditorUi::Icon::Search);
        break;

      case plSequenceTrackLane::Color:
        break; // reached through the property picker

      case plSequenceTrackLane::Events:
      {
        auto& item = ref_menu.AddAction(type.m_sName, PanelMenuId::AddEventLane);
        item.m_sIcon = type.m_sIcon;
        item.m_sTooltip = "Named keys sent to this object, so its own script handles them";
        const plDocumentObject* pEvents = m_pDocument->GetBindingEventTrackObject(bindingGuid);
        if (hasLane(pBindingObj, plSequenceEventLaneMarker, -1) || (pEvents != nullptr && pEvents->GetTypeAccessor().GetCount("ControlPoints") > 0))
        {
          item.m_bEnabled = false;
          item.m_sShortcut = "added";
        }
        break;
      }

      case plSequenceTrackLane::Clips:
      {
        auto& item = ref_menu.AddAction(type.m_sName, PanelMenuId::AddLane + type.m_iClipKind);
        item.m_sIcon = type.m_sIcon;
        item.m_sTooltip = type.m_sDescription;
        if (hasLane(pBindingObj, type.m_iClipKind, type.m_iClipKind))
        {
          item.m_bEnabled = false;
          item.m_sShortcut = "added";
        }
        break;
      }

      default:
        break;
    }
  }
}

void plSequencerPanel::EditGameplayBlend(plUInt32 uiWhat)
{
  const plSequenceData* pData = m_pDocument->GetProperties();

  plSetObjectPropertyCommand cmd;
  cmd.m_Object = m_pDocument->GetPropertyObject()->GetGuid();

  bool bOk = false;
  if (uiWhat == PanelMenuId::GameplayBlendCurve)
  {
    plHybridArray<plString, 3> curves;
    for (const char* szCurve : s_BlendCurves)
      curves.PushBack(szCurve);

    const plString sPicked = plEnginePrompt::GetItem("Gameplay Blend Curve", "How the blends with the gameplay camera ease:", curves,
      plMath::Min<plUInt32>(pData->m_GameplayBlendCurve.GetValue(), 2), false, &bOk);
    if (!bOk)
      return;

    plInt64 iCurve = plSequenceBlendCurve::Default;
    for (plUInt32 i = 0; i < curves.GetCount(); ++i)
    {
      if (curves[i] == sPicked)
        iCurve = i;
    }

    cmd.m_sProperty = "GameplayBlendCurve";
    cmd.m_NewValue = iCurve;
  }
  else
  {
    const bool bIn = uiWhat == PanelMenuId::GameplayBlendIn;
    const plUInt64 uiCurrent = bIn ? pData->m_uiGameplayBlendInTicks : pData->m_uiGameplayBlendOutTicks;
    const double fSeconds = plEnginePrompt::GetDouble(bIn ? "Blend In from Gameplay" : "Blend Out to Gameplay",
      bIn ? "Seconds to ease from the player's camera into the first cut (0 is a hard cut):"
          : "Seconds at the end of the sequence to ease from the last cut back to the player's camera:",
      static_cast<double>(uiCurrent) / static_cast<double>(plSequenceTicksPerSecond), 0.0, 30.0, 2, &bOk);
    if (!bOk)
      return;

    cmd.m_sProperty = bIn ? "GameplayBlendInTicks" : "GameplayBlendOutTicks";
    cmd.m_NewValue = static_cast<plUInt64>(plMath::Round(fSeconds * static_cast<double>(plSequenceTicksPerSecond)));
  }

  plCommandHistory* pHistory = m_pDocument->GetCommandHistory();
  pHistory->StartTransaction("Gameplay Blend");
  pHistory->AddCommand(cmd).AssertSuccess();
  pHistory->FinishTransaction();

  m_pTrackView->Refresh();
}

void plSequencerPanel::OnAddTrackPicked(plUInt32 uiId, const plUuid& bindingGuid, const plVec2& vPickerPosition)
{
  switch (uiId)
  {
    case PanelMenuId::AddPosition:
      m_pDocument->AddVectorTrack(bindingGuid, "", "LocalPosition", false);
      return;
    case PanelMenuId::AddRotation:
      m_pDocument->AddVectorTrack(bindingGuid, "", "LocalRotation", true);
      return;
    case PanelMenuId::AddScale:
      m_pDocument->AddVectorTrack(bindingGuid, "", "LocalScaling", false);
      return;
    case PanelMenuId::AddProperty:
      ShowPropertyPicker(bindingGuid, vPickerPosition);
      return;
    case PanelMenuId::AddFade:
      m_pTrackView->SelectRowFor(m_pDocument->AddGlobalTrack(plSequenceGlobalTrackKind::Fade, ""));
      return;
    case PanelMenuId::AddTimeDilation:
      m_pTrackView->SelectRowFor(m_pDocument->AddGlobalTrack(plSequenceGlobalTrackKind::TimeDilation, ""));
      return;
    case PanelMenuId::AddConsoleVariable:
    {
      bool bOk = false;
      const plString sName = plEnginePrompt::GetText("Console Variable Track", "Name of the numeric console variable to drive:", {}, &bOk);
      if (!bOk || sName.IsEmpty())
        return;

      if (m_pDocument->HasGlobalTrack(plSequenceGlobalTrackKind::ConsoleVariable, sName))
      {
        plEditorUiServices::ShowAllDocumentsTemporaryStatusBarMessage(plFmt("This sequence already has a track for '{}'.", sName), plTime::MakeFromSeconds(4));
        return;
      }

      m_pTrackView->SelectRowFor(m_pDocument->AddGlobalTrack(plSequenceGlobalTrackKind::ConsoleVariable, sName));
      return;
    }
    default:
      break;
  }

  if (uiId >= PanelMenuId::AddSequenceLane && uiId < PanelMenuId::AddSequenceLane + plSequenceClipKind::Count)
    m_pDocument->AddClipLane(m_pDocument->GetPropertyObject()->GetGuid(), static_cast<plSequenceClipKind::Enum>(uiId - PanelMenuId::AddSequenceLane));
  else if (uiId >= PanelMenuId::AddLane && uiId < PanelMenuId::AddLane + plSequenceClipKind::Count)
    m_pDocument->AddClipLane(bindingGuid, static_cast<plSequenceClipKind::Enum>(uiId - PanelMenuId::AddLane));
  else if (uiId == PanelMenuId::AddEventLane)
    m_pDocument->AddEventLane(bindingGuid);
}

void plSequencerPanel::CollectAnimatableProperties(const plDocumentObject* pObject, const plStringBuilder& sPathPrefix)
{
  if (pObject == nullptr)
    return;

  // Every entry carries the document object that owns the property plus the property name and the
  // target channel; the document turns that into the right binding and track.
  auto addProperty = [&](const plDocumentObject* pOwner, const plAbstractProperty* pProp, const plStringBuilder& sGroup, const char* szSuffix, plPropertyAnimTarget::Enum target)
  {
    plStringBuilder sDisplay = pProp->GetPropertyName();
    sDisplay.Append(szSuffix);

    plEditorUiSearchMenuItem& item = m_PickerItems.ExpandAndGetRef();
    item.m_sLabel = sDisplay;
    item.m_sCategory = sGroup;
    item.m_uiId = m_PickerItems.GetCount();

    m_PickerProperties.PushBack({pOwner->GetGuid(), pProp->GetPropertyName(), target});
  };

  auto addPropertiesOf = [&](const plDocumentObject* pOwner, const plStringBuilder& sGroup)
  {
    for (const plRTTI* pType = pOwner->GetType(); pType != nullptr; pType = pType->GetParentType())
    {
      for (const plAbstractProperty* pProp : pType->GetProperties())
      {
        if (pProp->GetCategory() != plPropertyCategory::Member)
          continue;
        if (pProp->GetFlags().IsAnySet(plPropertyFlags::ReadOnly | plPropertyFlags::Hidden))
          continue;

        const plVariantType::Enum varType = pProp->GetSpecificType()->GetVariantType();

        if (varType >= plVariantType::Int8 && varType <= plVariantType::Double)
        {
          addProperty(pOwner, pProp, sGroup, "", plPropertyAnimTarget::Number);
        }
        else if (varType >= plVariantType::Vector2 && varType <= plVariantType::Vector4)
        {
          const plUInt32 uiComponents = (varType == plVariantType::Vector2) ? 2 : (varType == plVariantType::Vector3 ? 3 : 4);
          const char* axis[4] = {".X", ".Y", ".Z", ".W"};

          for (plUInt32 a = 0; a < uiComponents; ++a)
            addProperty(pOwner, pProp, sGroup, axis[a], (plPropertyAnimTarget::Enum)(plPropertyAnimTarget::VectorX + a));
        }
        else if (varType == plVariantType::Quaternion)
        {
          const char* axis[3] = {".X", ".Y", ".Z"};
          for (plUInt32 a = 0; a < 3; ++a)
            addProperty(pOwner, pProp, sGroup, axis[a], (plPropertyAnimTarget::Enum)(plPropertyAnimTarget::RotationX + a));
        }
        else if (varType == plVariantType::Color || varType == plVariantType::ColorGamma)
        {
          addProperty(pOwner, pProp, sGroup, "", plPropertyAnimTarget::Color);
        }
      }
    }
  };

  // the object's own transform properties
  {
    plStringBuilder sGroup = sPathPrefix;
    sGroup.AppendPath("Transform");
    addPropertiesOf(pObject, sGroup);
  }

  for (const plDocumentObject* pChild : pObject->GetChildren())
  {
    if (pChild->GetType()->IsDerivedFrom<plComponent>())
    {
      plStringBuilder sName = pChild->GetType()->GetTypeName();
      sName.TrimWordStart("pl");
      sName.TrimWordEnd("Component");

      plStringBuilder sGroup = sPathPrefix;
      sGroup.AppendPath(sName);
      addPropertiesOf(pChild, sGroup);
    }
    else if (pChild->GetType() == plGetStaticRTTI<plGameObject>())
    {
      // Descendants matter: binding a group is natural, but its components usually sit on the
      // children, so those have to be reachable or the picker looks empty.
      plStringBuilder sChildName = pChild->GetTypeAccessor().GetValue("Name").ConvertTo<plString>();
      if (sChildName.IsEmpty())
        sChildName = "<unnamed>";

      plStringBuilder sChildPrefix = sPathPrefix;
      sChildPrefix.AppendPath(sChildName);

      CollectAnimatableProperties(pChild, sChildPrefix);
    }
  }
}

void plSequencerPanel::ShowPropertyPicker(const plUuid& bindingGuid, const plVec2& vPosition)
{
  const plDocumentObject* pBoundObj = m_pDocument->ResolveBindingObject(bindingGuid);
  if (pBoundObj == nullptr)
  {
    plEditorUiServices::MessageBoxInformation(
      plFmt("This binding does not resolve to an object in the attached scene, so its properties cannot be listed."));
    return;
  }

  m_PickerItems.Clear();
  m_PickerProperties.Clear();
  CollectAnimatableProperties(pBoundObj, plStringBuilder());

  plEditorUiSearchMenuView::Show(*m_pTimeline->GetSurface(), vPosition, m_PickerItems, "Search properties", [this](plUInt32 uiId)
    {
    if (uiId == 0 || uiId > m_PickerProperties.GetCount())
      return;

    const PickedProperty& picked = m_PickerProperties[uiId - 1];
    m_pDocument->AddTrackForContextProperty(picked.m_OwnerGuid, picked.m_sProperty, picked.m_Target); });
}

void plSequencerPanel::OnAddBinding()
{
  // The user points at scene objects through the scenegraph panel's selection.
  const plDocumentObject* pSelected = m_pDocument->GetSelectionManager()->GetCurrentObject();
  if (pSelected == nullptr)
  {
    plEditorUiServices::ShowAllDocumentsTemporaryStatusBarMessage(
      plFmt("Select an object of the context scene in the Scenegraph panel first."), plTime::MakeFromSeconds(4));
    return;
  }

  m_pDocument->AddBindingForContextObject(pSelected);
}

void plSequencerPanel::RebindToSelection(const plUuid& bindingGuid)
{
  const plDocumentObject* pSelected = m_pDocument->GetSelectionManager()->GetCurrentObject();

  if (pSelected == nullptr)
  {
    plEditorUiServices::MessageBoxInformation(plFmt("Select the object to bind to in the scenegraph first, then rebind."));
    return;
  }

  if (plStatus status = m_pDocument->RebindTo(bindingGuid, pSelected); status.Failed())
  {
    plEditorUiServices::MessageBoxInformation(plFmt("{}", status.m_sMessage));
  }
}

PL_STATICLINK_FILE(EditorPluginSequencer, EditorPluginSequencer_SequenceAsset_SequencerPanel);
