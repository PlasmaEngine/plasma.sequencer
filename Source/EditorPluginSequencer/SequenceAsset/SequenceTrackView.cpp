#include <EditorPluginSequencer/EditorPluginSequencerPCH.h>

#include <EditorFramework/Assets/AssetCurator.h>
#include <EditorFramework/EditorApp/EditorApp.h>
#include <EditorPluginSequencer/SequenceAsset/SequenceTrackView.h>
#include <EditorUi/Surface.h>
#include <EditorUi/Widgets.h>
#include <Foundation/Algorithm/HashingUtils.h>
#include <GuiFoundation/EngineUi/EngineColorDialog.h>
#include <GuiFoundation/EngineUi/EnginePrompt.h>
#include <GuiFoundation/UIServices/UIServices.h>
#include <ToolsFoundation/Command/TreeCommands.h>
#include <ToolsFoundation/Selection/SelectionManager.h>

namespace
{
  plColorGammaUB Mix(plColorGammaUB a, plColorGammaUB b, float t)
  {
    return plColorGammaUB(static_cast<plUInt8>(a.r + (b.r - a.r) * t), static_cast<plUInt8>(a.g + (b.g - a.g) * t), static_cast<plUInt8>(a.b + (b.b - a.b) * t), 255);
  }

  plColorGammaUB Category(const char* szCategory)
  {
    return plColorScheme::GetCategoryColor(szCategory, plColorScheme::CategoryColorUsage::OverlayIcon);
  }

  /// "Open = fast", with a marker for keys that also fire when a seek jumps over them.
  plString EventKeyLabel(plStringView sEvent)
  {
    plStringBuilder sName, sParameter;
    bool bFireIfSkipped = false;
    plSequenceEventDesc::ParseEventString(sEvent, sName, sParameter, bFireIfSkipped);

    plStringBuilder sLabel = sName;
    if (!sParameter.IsEmpty())
      sLabel.Append(" = ", sParameter);
    if (bFireIfSkipped)
      sLabel.Append("  (fires on skip)");

    return sLabel;
  }

  constexpr const char* s_szEventPromptLabel = "Event name. Add :value for a parameter, and start with ! to fire it even when a seek skips over it:";

  // menu ids of the key, clip, cut, marker and empty-lane menus
  enum MenuId : plUInt32
  {
    RenameEvent = 1,
    EaseAuto,
    EaseLinear,
    EaseIn,
    EaseOut,
    EaseInOut,
    DeleteKeys,
    CopyKeys,
    FitToTrigger,
    DeleteClip,
    DeleteCut,
    DeleteMarker,
    RenameMarkerItem,
    PasteKeys,
    SelectAll,
    AddMarker,
    SplitClip,
    DuplicateClip,
    RippleDeleteClip,
    MuteClip,
    CopyClipItem,
    PasteClipItem,
    RangeStartHere,
    RangeEndHere,
    ClearRange,
    TransitionLength,
    TransitionSoftness,
    TransitionColor,
    TransitionType = 100,      ///< + plSequenceTransitionType
    TransitionDirection = 120, ///< + plSequenceTransitionDirection
    TransitionEase = 140,      ///< + plSequenceBlendCurve
  };

  constexpr const char* s_szTransitionNames[] = {"Cut", "Camera Blend", "Dissolve", "Dip to Colour", "Wipe", "Push"};
  constexpr const char* s_szTransitionDirections[] = {"Left", "Right", "Up", "Down"};
  constexpr const char* s_szTransitionEases[] = {"Linear", "Ease In-Out", "Ease Out"};

  // the buttons on a row's head, in the order they show
  enum ToggleId : plUInt32
  {
    ToggleMute = 1,
    ToggleSolo,
    ToggleLock,
    ToggleCurve,
  };

  constexpr const char* s_szToggleFlags[] = {"Muted", "Solo", "Locked"};

  constexpr float s_fMinCurveLaneHeight = 60.0f;
  constexpr float s_fMaxCurveLaneHeight = 320.0f;

  // The playback range's two ruler markers. They are not marker objects, so they answer to ids of their own.
  constexpr plUInt64 s_uiRangeInMarker = 0x52414E4745494E01ull;
  constexpr plUInt64 s_uiRangeOutMarker = 0x52414E474F555401ull;
} // namespace

plSequenceTrackView::plSequenceTrackView(plEditorUiTrackView& ref_view)
  : m_pView(&ref_view)
{
  m_pView->SetHeaderWidth(HeadWidth);
  m_pView->SetHeaderTitle("BINDINGS / TRACKS");
  m_pView->SetPersistKey("Sequencer/TimeUnit");
  m_pView->SetEmptyText("Add a binding for an object selected in the Scenegraph panel");
  m_pView->m_GetThumbnail = [this](double fTime)
  { return GetThumbnail(fTime); };
  m_pView->m_Events.AddEventHandler(plMakeDelegate(&plSequenceTrackView::OnViewEvent, this));

  SetSnapMode(SnapMode::Frame);
}

plSequenceTrackView::~plSequenceTrackView()
{
  m_Timers.StopAll();

  m_pView->m_GetThumbnail = nullptr;
  m_pView->m_Events.RemoveEventHandler(plMakeDelegate(&plSequenceTrackView::OnViewEvent, this));

  SetModel(nullptr);
}

void plSequenceTrackView::SetModel(plSequenceModel* pModel)
{
  if (m_pModel != nullptr)
  {
    m_pModel->m_Events.RemoveEventHandler(plMakeDelegate(&plSequenceTrackView::OnModelEvent, this));
    m_pModel->GetDocument()->GetObjectManager()->m_PropertyEvents.RemoveEventHandler(plMakeDelegate(&plSequenceTrackView::DocumentPropertyEventHandler, this));
  }

  m_pModel = pModel;

  if (m_pModel == nullptr)
    return;

  m_pModel->m_Events.AddEventHandler(plMakeDelegate(&plSequenceTrackView::OnModelEvent, this));

  if (m_pThumbnails == nullptr)
  {
    m_pThumbnails = PL_DEFAULT_NEW(plSequenceThumbnailCache, m_pModel->GetDocument());
    m_pThumbnails->m_OnThumbnailReady = [this]()
    { Refresh(); };
  }

  m_pModel->GetDocument()->GetObjectManager()->m_PropertyEvents.AddEventHandler(plMakeDelegate(&plSequenceTrackView::DocumentPropertyEventHandler, this));

  Refresh();
}

void plSequenceTrackView::OnModelEvent(const plSequenceModelEvent& e)
{
  // A rebuild means bindings or cuts changed - a cut may now point at a different camera, so
  // its cached image no longer describes it.
  if (e.m_Type == plSequenceModelEvent::Type::ModelRebuilt && m_pThumbnails != nullptr)
    m_pThumbnails->InvalidateAll();

  Refresh();
}

void plSequenceTrackView::SetSnapMode(SnapMode mode)
{
  m_SnapMode = mode;
  m_pView->SetSnapStep(GetSnapStep());
}

double plSequenceTrackView::GetSnapStep() const
{
  const plSequenceAssetDocument* pDoc = GetDocument();
  if (pDoc == nullptr || m_SnapMode == SnapMode::Free)
    return 0.0;

  const double fFrame = ToSeconds(static_cast<plInt64>(pDoc->GetTicksPerFrame()));
  return m_SnapMode == SnapMode::HalfFrame ? fFrame * 0.5 : fFrame;
}

plInt64 plSequenceTrackView::SnapTick(plInt64 iTick) const
{
  const plSequenceAssetDocument* pDoc = GetDocument();
  const plInt64 iMax = pDoc != nullptr ? static_cast<plInt64>(pDoc->GetDurationTicks()) : iTick;
  return plMath::Clamp<plInt64>(ToTicks(m_pView->Snap(ToSeconds(iTick))), 0, iMax);
}

plUInt64 plSequenceTrackView::IdOf(const plUuid& guid)
{
  return plHashingUtils::xxHash64(&guid, sizeof(plUuid)) | 1; // never 0, which means none
}

void plSequenceTrackView::DocumentPropertyEventHandler(const plDocumentObjectPropertyEvent& e)
{
  if (e.m_EventType != plDocumentObjectPropertyEvent::Type::PropertySet || e.m_pObject == nullptr)
    return;

  // markers, event keys and the playback range are not part of the model, so they are redrawn from here
  if (e.m_pObject->GetType() == plGetStaticRTTI<plSequenceMarker>() || e.m_pObject->GetType() == plGetStaticRTTI<plEventTrackControlPointData>() ||
      e.m_pObject->GetType() == plGetStaticRTTI<plSequenceData>())
  {
    Refresh();
    return;
  }

  // A dialogue line holding for its voice takes the voice line's length whenever either changes.
  if (e.m_pObject->GetType() == plGetStaticRTTI<plSequenceDialogueClip>() && (e.m_sProperty == "Voice" || e.m_sProperty == "HoldForVoice"))
  {
    const bool bHold = e.m_pObject->GetTypeAccessor().GetValue("HoldForVoice").ConvertTo<bool>();
    const plString sVoice = e.m_pObject->GetTypeAccessor().GetValue("Voice").ConvertTo<plString>();
    if (!bHold || sVoice.IsEmpty())
      return;

    const plUuid clipGuid = e.m_pObject->GetGuid();
    m_Timers.Start(plTime::MakeZero(), [this, clipGuid]()
      { FitClipToTrigger(clipGuid); });
    return;
  }

  if (e.m_pObject->GetType() != plGetStaticRTTI<plSequenceAudioClip>() || e.m_sProperty != "PlayTrigger")
    return;

  const plString sTrigger = e.m_NewValue.ConvertTo<plString>();
  if (sTrigger.IsEmpty())
    return;

  // Only while the clip is still its default length: once a length has been dialled in by hand,
  // changing the trigger must not silently throw that away.
  const plInt64 iCurrentDuration = e.m_pObject->GetTypeAccessor().GetValue("DurationTicks").ConvertTo<plInt64>();
  if (iCurrentDuration != (plInt64)plSequenceTicksPerSecond)
    return;

  const auto* pPeaks = m_Waveforms.GetPeaks(sTrigger);
  if (pPeaks == nullptr || pPeaks->m_fDurationSeconds <= 0.0)
    return;

  const plUuid clipGuid = e.m_pObject->GetGuid();

  // Queued: this fires from inside the transaction that set the trigger, and starting another one
  // there would nest the resize into the edit that caused it.
  m_Timers.Start(plTime::MakeZero(), [this, clipGuid]()
    { FitClipToTrigger(clipGuid); });
}

//////////////////////////////////////////////////////////////////////////
// Rows and content

plSequenceTrackView::RowKey plSequenceTrackView::KeyOf(const plSequenceModel::FlatRow& row)
{
  RowKey key;
  key.m_Guid = row.m_ObjectGuid;
  key.m_Kind = row.m_Kind;
  key.m_uiClipKind = row.m_Kind == plSequenceModel::RowKind::ClipLane ? static_cast<plUInt8>(row.m_ClipKind.GetValue()) : 0;
  return key;
}

bool plSequenceTrackView::IsPrimarySelected(const plSequenceModel::FlatRow& row) const
{
  return m_SelectedRow.IsValid() && row.m_ObjectGuid == m_SelectedRow && row.m_Kind == m_SelectedKind && (row.m_Kind != plSequenceModel::RowKind::ClipLane || row.m_ClipKind.GetValue() == m_uiSelectedClipKind);
}

bool plSequenceTrackView::IsSelected(const plSequenceModel::FlatRow& row) const
{
  return IsPrimarySelected(row) || m_ExtraSelectedRows.Contains(KeyOf(row));
}

const plSequenceModel::FlatRow* plSequenceTrackView::GetSelectedRow() const
{
  if (m_pModel == nullptr)
    return nullptr;

  for (const auto& row : m_pModel->GetFlatRows())
  {
    if (IsPrimarySelected(row))
      return &row;
  }

  return nullptr;
}

void plSequenceTrackView::GetSelectedRows(plDynamicArray<plUInt32>& out_rows) const
{
  out_rows.Clear();
  if (m_pModel == nullptr)
    return;

  const auto& rows = m_pModel->GetFlatRows();
  for (plUInt32 r = 0; r < rows.GetCount(); ++r)
  {
    if (IsPrimarySelected(rows[r]))
      out_rows.InsertAt(0, r);
    else if (m_ExtraSelectedRows.Contains(KeyOf(rows[r])))
      out_rows.PushBack(r);
  }
}

void plSequenceTrackView::SelectRow(const plSequenceModel::FlatRow& row)
{
  if (IsPrimarySelected(row) && m_ExtraSelectedRows.IsEmpty())
    return;

  m_SelectedRow = row.m_ObjectGuid;
  m_SelectedKind = row.m_Kind;
  m_uiSelectedClipKind = static_cast<plUInt8>(row.m_ClipKind.GetValue());
  m_ExtraSelectedRows.Clear();
  Refresh();

  if (m_OnRowSelectionChanged)
    m_OnRowSelectionChanged();
}

void plSequenceTrackView::ExtendRowSelection(const plSequenceModel::FlatRow& row, bool bRange)
{
  const RowKey key = KeyOf(row);

  if (!bRange)
  {
    // Ctrl: in or out of the selection; the row last clicked stays the one the curve dock follows
    if (IsPrimarySelected(row))
    {
      if (m_ExtraSelectedRows.IsEmpty())
        return;

      m_SelectedRow = m_ExtraSelectedRows[0].m_Guid;
      m_SelectedKind = m_ExtraSelectedRows[0].m_Kind;
      m_uiSelectedClipKind = m_ExtraSelectedRows[0].m_uiClipKind;
      m_ExtraSelectedRows.RemoveAtAndCopy(0);
    }
    else if (!m_ExtraSelectedRows.RemoveAndCopy(key))
    {
      m_ExtraSelectedRows.PushBack(key);
    }
  }
  else
  {
    // Shift: every shown row from the last clicked one to this one
    plInt32 iFrom = -1, iTo = -1;
    for (plUInt32 l = 0; l < m_LaneRows.GetCount(); ++l)
    {
      const plSequenceModel::FlatRow& laneRow = m_pModel->GetFlatRows()[m_LaneRows[l]];
      if (IsPrimarySelected(laneRow))
        iFrom = static_cast<plInt32>(l);
      if (KeyOf(laneRow) == key)
        iTo = static_cast<plInt32>(l);
    }

    if (iTo < 0)
      return;

    if (iFrom < 0)
    {
      SelectRow(row);
      return;
    }

    for (plInt32 l = plMath::Min(iFrom, iTo); l <= plMath::Max(iFrom, iTo); ++l)
    {
      const plSequenceModel::FlatRow& laneRow = m_pModel->GetFlatRows()[m_LaneRows[l]];
      if (!IsSelected(laneRow))
        m_ExtraSelectedRows.PushBack(KeyOf(laneRow));
    }
  }

  Refresh();

  if (m_OnRowSelectionChanged)
    m_OnRowSelectionChanged();
}

void plSequenceTrackView::SelectRowFor(const plUuid& objectGuid)
{
  if (m_pModel == nullptr)
    return;

  for (const auto& row : m_pModel->GetFlatRows())
  {
    if (row.m_ObjectGuid == objectGuid && row.m_Kind != plSequenceModel::RowKind::ClipLane)
    {
      SelectRow(row);
      return;
    }
  }
}

bool plSequenceTrackView::IsRowCollapsed(const plSequenceModel::FlatRow& row) const
{
  // hidden when any ancestor is folded
  for (plInt32 iParent = m_pModel->GetNode(row.m_iNode).m_iParent; iParent >= 0; iParent = m_pModel->GetNode(iParent).m_iParent)
  {
    if (m_Collapsed.Contains(m_pModel->GetNode(iParent).m_ObjectGuid))
      return true;
  }

  return false;
}

const plSequenceModel::FlatRow* plSequenceTrackView::GetRowOfLane(plInt32 iLane) const
{
  if (m_pModel == nullptr || iLane < 0 || static_cast<plUInt32>(iLane) >= m_LaneRows.GetCount())
    return nullptr;

  return &m_pModel->GetFlatRows()[m_LaneRows[iLane]];
}

//////////////////////////////////////////////////////////////////////////
// Row flags

bool plSequenceTrackView::CanSetRowFlag(const plSequenceModel::FlatRow& row, const char* szFlag) const
{
  using Kind = plSequenceModel::RowKind;

  switch (row.m_Kind)
  {
    case Kind::CameraCutLane:
      return false; // the view always keeps its cameras

    case Kind::ClipLane:
    case Kind::EventLane:
      return plStringUtils::IsEqual(szFlag, "Solo");

    default:
      return true;
  }
}

bool plSequenceTrackView::GetRowFlag(const plSequenceModel::FlatRow& row, const char* szFlag) const
{
  using Kind = plSequenceModel::RowKind;

  plSequenceAssetDocument* pDoc = GetDocument();
  if (pDoc == nullptr || !CanSetRowFlag(row, szFlag))
    return false;

  switch (row.m_Kind)
  {
    case Kind::VectorGroup:
    {
      // as far as every axis has it
      for (const plUuid& axisGuid : row.m_AxisTracks)
      {
        if (!pDoc->GetRowFlag(axisGuid, szFlag))
          return false;
      }
      return !row.m_AxisTracks.IsEmpty();
    }

    case Kind::Folder:
    {
      const plSequenceModel::Node& folder = m_pModel->GetNode(row.m_iNode);
      for (plInt32 iChild : folder.m_Children)
      {
        if (!pDoc->GetRowFlag(m_pModel->GetNode(iChild).m_ObjectGuid, szFlag))
          return false;
      }
      return !folder.m_Children.IsEmpty();
    }

    case Kind::ClipLane:
      return pDoc->IsLaneSoloed(row.m_ObjectGuid, static_cast<plUInt8>(row.m_ClipKind.GetValue()));

    case Kind::EventLane:
    {
      const plDocumentObject* pEventTrackObj = pDoc->GetObjectManager()->GetObject(row.m_ObjectGuid);
      return pEventTrackObj != nullptr && pEventTrackObj->GetParent() != nullptr && pDoc->IsLaneSoloed(pEventTrackObj->GetParent()->GetGuid(), plSequenceEventLaneMarker);
    }

    default:
      return pDoc->GetRowFlag(row.m_ObjectGuid, szFlag);
  }
}

void plSequenceTrackView::SetRowsFlag(plArrayPtr<const plUInt32> rows, const char* szFlag, bool bValue)
{
  using Kind = plSequenceModel::RowKind;

  plSequenceAssetDocument* pDoc = GetDocument();
  if (pDoc == nullptr || rows.IsEmpty())
    return;

  // copied: the first flag set rebuilds the model and its rows
  plHybridArray<plSequenceModel::FlatRow, 8> targets;
  plHybridArray<plHybridArray<plUuid, 4>, 8> folderBindings;
  for (plUInt32 r : rows)
  {
    const plSequenceModel::FlatRow& row = m_pModel->GetFlatRows()[r];
    if (!CanSetRowFlag(row, szFlag))
      continue;

    targets.PushBack(row);

    auto& bindings = folderBindings.ExpandAndGetRef();
    if (row.m_Kind == Kind::Folder)
    {
      for (plInt32 iChild : m_pModel->GetNode(row.m_iNode).m_Children)
        bindings.PushBack(m_pModel->GetNode(iChild).m_ObjectGuid);
    }
  }

  if (targets.IsEmpty())
    return;

  plStringBuilder sWhat;
  sWhat.Set(bValue ? "Set " : "Clear ", szFlag);

  plCommandHistory* pHistory = pDoc->GetCommandHistory();
  pHistory->StartTransaction(sWhat);

  for (plUInt32 t = 0; t < targets.GetCount(); ++t)
  {
    const plSequenceModel::FlatRow& row = targets[t];
    switch (row.m_Kind)
    {
      case Kind::VectorGroup:
        for (const plUuid& axisGuid : row.m_AxisTracks)
          pDoc->SetRowFlag(axisGuid, szFlag, bValue);
        break;

      case Kind::Folder:
        for (const plUuid& bindingGuid : folderBindings[t])
          pDoc->SetRowFlag(bindingGuid, szFlag, bValue);
        break;

      case Kind::ClipLane:
        pDoc->SetLaneSolo(row.m_ObjectGuid, static_cast<plUInt8>(row.m_ClipKind.GetValue()), bValue);
        break;

      case Kind::EventLane:
        if (const plDocumentObject* pEventTrackObj = pDoc->GetObjectManager()->GetObject(row.m_ObjectGuid); pEventTrackObj != nullptr && pEventTrackObj->GetParent() != nullptr)
          pDoc->SetLaneSolo(pEventTrackObj->GetParent()->GetGuid(), plSequenceEventLaneMarker, bValue);
        break;

      default:
        pDoc->SetRowFlag(row.m_ObjectGuid, szFlag, bValue);
        break;
    }
  }

  pHistory->FinishTransaction();
}

void plSequenceTrackView::ToggleSelectedRowsFlag(const char* szFlag)
{
  plDynamicArray<plUInt32> rows;
  GetSelectedRows(rows);

  bool bAllSet = true;
  bool bAny = false;
  for (plUInt32 r : rows)
  {
    const plSequenceModel::FlatRow& row = m_pModel->GetFlatRows()[r];
    if (!CanSetRowFlag(row, szFlag))
      continue;

    bAny = true;
    bAllSet = bAllSet && GetRowFlag(row, szFlag);
  }

  if (bAny)
    SetRowsFlag(rows, szFlag, !bAllSet);
}

//////////////////////////////////////////////////////////////////////////
// Isolation

void plSequenceTrackView::GetIsolationVisibility(plDynamicArray<bool>& out_visible) const
{
  const auto& rows = m_pModel->GetFlatRows();
  out_visible.Clear();
  out_visible.SetCount(rows.GetCount(), false);

  // node -> flat row, for walking up to the parents
  plInt32 iMaxNode = -1;
  for (const auto& row : rows)
    iMaxNode = plMath::Max(iMaxNode, row.m_iNode);

  plDynamicArray<plInt32> flatOfNode;
  flatOfNode.SetCount(static_cast<plUInt32>(iMaxNode + 1), -1);
  for (plUInt32 r = 0; r < rows.GetCount(); ++r)
    flatOfNode[rows[r].m_iNode] = static_cast<plInt32>(r);

  for (plUInt32 r = 0; r < rows.GetCount(); ++r)
  {
    // the camera cuts stay, so isolated rows are still seen against the shots
    if (rows[r].IsCameraCutLane())
      out_visible[r] = true;

    if (!m_IsolatedRows.Contains(KeyOf(rows[r])))
      continue;

    out_visible[r] = true;
    for (plUInt32 s = r + 1; s < rows.GetCount() && rows[s].m_uiDepth > rows[r].m_uiDepth; ++s)
      out_visible[s] = true;

    for (plInt32 p = m_pModel->GetNode(rows[r].m_iNode).m_iParent; p >= 0; p = m_pModel->GetNode(p).m_iParent)
    {
      if (flatOfNode[p] >= 0)
        out_visible[flatOfNode[p]] = true;
    }
  }
}

void plSequenceTrackView::GetIsolationCounts(plUInt32& out_uiIsolated, plUInt32& out_uiTotal) const
{
  out_uiIsolated = 0;
  out_uiTotal = 0;
  if (m_pModel == nullptr)
    return;

  for (const auto& row : m_pModel->GetFlatRows())
  {
    if (row.IsCameraCutLane())
      continue;

    ++out_uiTotal;
    if (m_IsolatedRows.Contains(KeyOf(row)))
      ++out_uiIsolated;
  }
}

void plSequenceTrackView::IsolateSelectedRows()
{
  plDynamicArray<plUInt32> rows;
  GetSelectedRows(rows);
  if (rows.IsEmpty())
    return;

  m_IsolatedRows.Clear();
  for (plUInt32 r : rows)
    m_IsolatedRows.PushBack(KeyOf(m_pModel->GetFlatRows()[r]));

  Refresh();

  if (m_OnIsolationChanged)
    m_OnIsolationChanged();
}

void plSequenceTrackView::ShowAllRows()
{
  if (m_IsolatedRows.IsEmpty())
    return;

  m_IsolatedRows.Clear();
  Refresh();

  if (m_OnIsolationChanged)
    m_OnIsolationChanged();
}

void plSequenceTrackView::SoloIsolatedRows()
{
  plDynamicArray<plUInt32> rows;
  const auto& flatRows = m_pModel->GetFlatRows();
  for (plUInt32 r = 0; r < flatRows.GetCount(); ++r)
  {
    if (m_IsolatedRows.Contains(KeyOf(flatRows[r])))
      rows.PushBack(r);
  }

  SetRowsFlag(rows, "Solo", true);
}

//////////////////////////////////////////////////////////////////////////
// Curves in the rows

bool plSequenceTrackView::CanShowCurve(const plSequenceModel::FlatRow& row) const
{
  if (row.m_Kind == plSequenceModel::RowKind::VectorGroup)
    return true;

  return row.m_Kind == plSequenceModel::RowKind::Track && !IsColorTrack(row.m_ObjectGuid);
}

plSequenceTrackView::CurveRow* plSequenceTrackView::FindCurveRow(const plSequenceModel::FlatRow& row)
{
  const RowKey key = KeyOf(row);
  for (CurveRow& curveRow : m_CurveRows)
  {
    if (curveRow.m_Row == key)
      return &curveRow;
  }

  return nullptr;
}

const plSequenceTrackView::CurveRow* plSequenceTrackView::FindCurveRow(const plSequenceModel::FlatRow& row) const
{
  return const_cast<plSequenceTrackView*>(this)->FindCurveRow(row);
}

bool plSequenceTrackView::IsCurveShown(const plSequenceModel::FlatRow& row) const
{
  return FindCurveRow(row) != nullptr;
}

void plSequenceTrackView::ToggleCurvesOfSelectedRows()
{
  plDynamicArray<plUInt32> rows;
  GetSelectedRows(rows);

  // all open when any is closed, else all closed
  bool bAllShown = true;
  bool bAny = false;
  for (plUInt32 r : rows)
  {
    const plSequenceModel::FlatRow& row = m_pModel->GetFlatRows()[r];
    if (!CanShowCurve(row))
      continue;

    bAny = true;
    bAllShown = bAllShown && IsCurveShown(row);
  }

  if (!bAny)
    return;

  for (plUInt32 r : rows)
  {
    const plSequenceModel::FlatRow& row = m_pModel->GetFlatRows()[r];
    if (!CanShowCurve(row))
      continue;

    if (bAllShown)
      m_CurveRows.RemoveAndCopy(*FindCurveRow(row));
    else if (!IsCurveShown(row))
      m_CurveRows.ExpandAndGetRef().m_Row = KeyOf(row);
  }

  Refresh();
}

void plSequenceTrackView::SetAllCurvesShown(bool bShown)
{
  m_CurveRows.Clear();

  if (bShown && m_pModel != nullptr)
  {
    for (const auto& row : m_pModel->GetFlatRows())
    {
      // an axis under a vector group shows on the group's curve
      const plInt32 iParent = m_pModel->GetNode(row.m_iNode).m_iParent;
      if (iParent >= 0 && m_pModel->GetNode(iParent).m_Kind == plSequenceModel::RowKind::VectorGroup)
        continue;

      if (CanShowCurve(row))
        m_CurveRows.ExpandAndGetRef().m_Row = KeyOf(row);
    }
  }

  Refresh();
}

void plSequenceTrackView::Refresh()
{
  plEngineTrackContent content;
  BuildContent(content);
  m_pView->SetContent(std::move(content));

  if (const plSequenceAssetDocument* pDoc = GetDocument())
    m_pView->SetPlayhead(ToSeconds(static_cast<plInt64>(pDoc->GetScrubberPosition())));

  m_pView->SetSnapStep(GetSnapStep());
}

void plSequenceTrackView::BuildContent(plEngineTrackContent& out_content)
{
  m_LaneRows.Clear();
  m_Keys.Clear();
  m_Clips.Clear();
  m_Markers.Clear();

  plSequenceAssetDocument* pDoc = GetDocument();
  if (pDoc == nullptr || m_pModel == nullptr)
    return;

  out_content.m_fDuration = ToSeconds(static_cast<plInt64>(pDoc->GetDurationTicks()));
  out_content.m_uiFramesPerSecond = plMath::Max<plUInt32>(1, pDoc->GetProperties()->m_uiFramesPerSecond);

  const auto& rows = m_pModel->GetFlatRows();

  plDynamicArray<bool> isolated;
  if (IsIsolating())
  {
    // isolated rows that were all deleted leave nothing to isolate
    plUInt32 uiIsolated = 0, uiTotal = 0;
    GetIsolationCounts(uiIsolated, uiTotal);
    if (uiIsolated == 0)
    {
      m_IsolatedRows.Clear();
      if (m_OnIsolationChanged)
        m_OnIsolationChanged();
    }
    else
      GetIsolationVisibility(isolated);
  }

  for (plUInt32 r = 0; r < rows.GetCount(); ++r)
  {
    if (IsRowCollapsed(rows[r]))
      continue;

    if (!isolated.IsEmpty() && !isolated[r])
      continue;

    const plUInt32 uiLane = out_content.m_Lanes.GetCount();
    m_LaneRows.PushBack(r);
    AddLaneContent(uiLane, r, out_content);
  }

  // markers: a flag on the ruler with a line down the lanes
  const plDocumentObject* pPropObj = pDoc->GetPropertyObject();
  const plInt32 iMarkerCount = pPropObj->GetTypeAccessor().GetCount("Markers");
  for (plInt32 i = 0; i < iMarkerCount; ++i)
  {
    const plVariant guid = pPropObj->GetTypeAccessor().GetValue("Markers", i);
    const plDocumentObject* pMarkerObj = guid.IsA<plUuid>() ? pDoc->GetObjectManager()->GetObject(guid.Get<plUuid>()) : nullptr;
    if (pMarkerObj == nullptr)
      continue;

    plEngineTrackMarker& marker = out_content.m_Markers.ExpandAndGetRef();
    marker.m_uiId = IdOf(pMarkerObj->GetGuid());
    marker.m_fTime = ToSeconds(pMarkerObj->GetTypeAccessor().GetValue("Tick").ConvertTo<plInt64>());
    marker.m_sLabel = pMarkerObj->GetTypeAccessor().GetValue("Name").ConvertTo<plString>();
    m_Markers.Insert(marker.m_uiId, pMarkerObj->GetGuid());
  }

  // the playback range: IN and OUT on the ruler, draggable like any marker
  if (pDoc->HasPlaybackRange())
  {
    plEngineTrackMarker& in = out_content.m_Markers.ExpandAndGetRef();
    in.m_uiId = s_uiRangeInMarker;
    in.m_fTime = ToSeconds(static_cast<plInt64>(pDoc->GetRangeStartTick()));
    in.m_sLabel = "IN";
    in.m_Color = plEditorUi::Accent();

    plEngineTrackMarker& out = out_content.m_Markers.ExpandAndGetRef();
    out.m_uiId = s_uiRangeOutMarker;
    out.m_fTime = ToSeconds(static_cast<plInt64>(pDoc->GetRangeEndTick()));
    out.m_sLabel = "OUT";
    out.m_Color = plEditorUi::Accent();
  }
}

void plSequenceTrackView::AddLaneContent(plUInt32 uiLane, plUInt32 uiRow, plEngineTrackContent& ref_content)
{
  using Kind = plSequenceModel::RowKind;

  const plSequenceModel::FlatRow& row = m_pModel->GetFlatRows()[uiRow];
  const plSequenceModel::Node& node = m_pModel->GetNode(row.m_iNode);

  // the head: strip and icon in the row's category colour, the name, its path or component, a twisty and an add
  // button on bindings
  plEngineTrackLane& lane = ref_content.m_Lanes.ExpandAndGetRef();
  lane.m_sLabel = node.m_sDisplay;
  lane.m_sSubLabel = node.m_sSubText;
  lane.m_StripColor = node.m_Color;
  lane.m_sIcon = node.m_sIconPath;
  lane.m_uiDepth = row.m_uiDepth;
  lane.m_bGroup = row.m_Kind == Kind::Binding || row.m_Kind == Kind::Folder;
  lane.m_bExpandable = (row.m_Kind == Kind::Binding || row.m_Kind == Kind::VectorGroup || row.m_Kind == Kind::Folder) && !node.m_Children.IsEmpty();
  lane.m_bExpanded = !m_Collapsed.Contains(row.m_ObjectGuid);
  lane.m_bAddButton = row.m_Kind == Kind::Binding && !node.m_bUnresolved;
  lane.m_bHighlighted = IsSelected(row);
  lane.m_fHeight = row.IsCameraCutLane() ? CameraLaneHeight : row.IsClipLane() ? ClipLaneHeight : RowHeight;
  AddRowToggles(row, lane);

  const CurveRow* pCurveRow = CanShowCurve(row) ? FindCurveRow(row) : nullptr;
  if (pCurveRow != nullptr)
  {
    lane.m_bCurve = true;
    lane.m_bResizable = true;
    lane.m_fHeight = pCurveRow->m_fHeight;
  }

  if (node.m_iAxis >= 0)
    lane.m_Swatches.PushBack(plEditorUi::Axis(static_cast<plUInt32>(node.m_iAxis)));

  if (node.m_bUnresolved)
    lane.m_LabelColor = plEditorUi::Danger();
  else if (node.m_bMuted || node.m_bSilencedBySolo)
    lane.m_LabelColor = plEditorUi::Dim(); // a row that plays nothing steps back
  else if (node.m_bSolo)
    lane.m_LabelColor = plEditorUi::Accent();

  if (node.m_bMuted || node.m_bSilencedBySolo)
    lane.m_IconColor = plEditorUi::Dim();

  switch (row.m_Kind)
  {
    case Kind::Binding:
      AddBindingSummary(uiLane, uiRow, ref_content);
      break;

    case Kind::Folder:
      break; // a head only

    case Kind::CameraCutLane:
      AddCameraCuts(uiLane, ref_content);
      break;

    case Kind::ClipLane:
      AddClips(uiLane, row, ref_content);
      break;

    case Kind::EventLane:
      AddEvents(uiLane, row, ref_content);
      break;

    default:
      if (pCurveRow != nullptr)
        AddCurveLane(uiLane, uiRow, lane, ref_content);
      else if (IsColorTrack(row.m_ObjectGuid))
        AddColorKeys(uiLane, row, ref_content);
      else
        AddCurveKeys(uiLane, row, ref_content);
      break;
  }
}

void plSequenceTrackView::AddRowToggles(const plSequenceModel::FlatRow& row, plEngineTrackLane& ref_lane) const
{
  struct ToggleDesc
  {
    const char* m_szFlag;
    const char* m_szText;
    plColorGammaUB m_Color;
  };

  const ToggleDesc toggles[] = {
    {"Muted", "M", plEditorUi::Danger()},
    {"Solo", "S", plEditorUi::Warning()},
    {"Locked", "L", plEditorUi::Muted()},
  };

  for (plUInt32 i = 0; i < PL_ARRAY_SIZE(toggles); ++i)
  {
    if (!CanSetRowFlag(row, toggles[i].m_szFlag))
      continue;

    plEngineTrackToggle& toggle = ref_lane.m_Toggles.ExpandAndGetRef();
    toggle.m_uiId = ToggleMute + i;
    toggle.m_sText = toggles[i].m_szText;
    toggle.m_OnColor = toggles[i].m_Color;
    toggle.m_bOn = GetRowFlag(row, toggles[i].m_szFlag);
  }

  if (CanShowCurve(row))
  {
    plEngineTrackToggle& toggle = ref_lane.m_Toggles.ExpandAndGetRef();
    toggle.m_uiId = ToggleCurve;
    toggle.m_sText = "C";
    toggle.m_bOn = IsCurveShown(row);
  }
}

void plSequenceTrackView::AddCurveLane(plUInt32 uiLane, plUInt32 uiRow, plEngineTrackLane& ref_lane, plEngineTrackContent& ref_content)
{
  plSequenceAssetDocument* pDoc = GetDocument();
  const plSequenceModel::FlatRow& row = m_pModel->GetFlatRows()[uiRow];
  const plSequenceModel::Node& node = m_pModel->GetNode(row.m_iNode);
  const plDocumentObjectManager* pManager = pDoc->GetObjectManager();

  // keys of a locked row are drawn and cannot be picked
  const bool bLocked = node.m_bLocked;

  plHybridArray<plUuid, 4> tracks;
  if (row.m_AxisTracks.IsEmpty())
    tracks.PushBack(row.m_ObjectGuid);
  else
    tracks = row.m_AxisTracks;

  double fMin = plMath::HighValue<double>();
  double fMax = -plMath::HighValue<double>();

  for (plUInt32 c = 0; c < tracks.GetCount(); ++c)
  {
    // a vector's axes in the axis colours, one track in its row's colour
    ref_lane.m_CurveColors.PushBack(tracks.GetCount() > 1 ? plEditorUi::Axis(c) : node.m_Color);

    const plSequenceTrack* pTrack = pDoc->GetTrack(tracks[c]);
    const plDocumentObject* pTrackObj = pManager->GetObject(tracks[c]);
    if (pTrack == nullptr || pTrackObj == nullptr)
      continue;

    const plVariant curveGuid = pTrackObj->GetTypeAccessor().GetValue("FloatCurve");
    const plDocumentObject* pCurveObj = curveGuid.IsA<plUuid>() ? pManager->GetObject(curveGuid.Get<plUuid>()) : nullptr;
    if (pCurveObj == nullptr)
      continue;

    // the tangents the runtime evaluates: modes applied, clamped to their segments
    plCurve1D curve;
    pTrack->m_FloatCurve.ConvertToRuntimeData(curve);
    curve.SortControlPoints();
    curve.ApplyTangentModes();
    curve.ClampTangents();

    const plInt32 iCpCount = pCurveObj->GetTypeAccessor().GetCount("ControlPoints");
    for (plUInt32 i = 0; i < curve.GetNumControlPoints(); ++i)
    {
      const plCurve1D::ControlPoint& cp = curve.GetControlPoint(i);
      if (static_cast<plInt32>(cp.m_uiOriginalIndex) >= iCpCount || cp.m_uiOriginalIndex >= pTrack->m_FloatCurve.m_ControlPoints.GetCount())
        continue;

      const plVariant cpGuid = pCurveObj->GetTypeAccessor().GetValue("ControlPoints", cp.m_uiOriginalIndex);
      if (!cpGuid.IsA<plUuid>())
        continue;

      const plCurveControlPointData& data = pTrack->m_FloatCurve.m_ControlPoints[cp.m_uiOriginalIndex];

      plEngineTrackKey& key = ref_content.m_Keys.ExpandAndGetRef();
      key.m_uiId = IdOf(cpGuid.Get<plUuid>());
      key.m_uiLane = uiLane;
      key.m_fTime = ToSeconds(data.m_iTick);
      key.m_fValue = cp.m_Position.y;
      key.m_vInTangent = plVec2d(cp.m_LeftTangent.x, cp.m_LeftTangent.y);
      key.m_vOutTangent = plVec2d(cp.m_RightTangent.x, cp.m_RightTangent.y);
      key.m_uiCurve = static_cast<plUInt8>(c);
      key.m_bTangentsLinked = data.m_bTangentsLinked;
      key.m_bSelectable = !bLocked;

      KeyRef ref;
      ref.m_TrackGuid = tracks[c];
      ref.m_CpGuid = cpGuid.Get<plUuid>();
      ref.m_iTick = data.m_iTick;
      ref.m_iCurveRow = static_cast<plInt32>(uiRow);
      ref.m_bTangentsLinked = data.m_bTangentsLinked;
      m_Keys.Insert(key.m_uiId, ref);

      fMin = plMath::Min(fMin, cp.m_Position.y);
      fMax = plMath::Max(fMax, cp.m_Position.y);
    }
  }

  // the range fits the keys with a margin; a flat curve gets room around its value
  if (fMin > fMax)
  {
    fMin = 0.0;
    fMax = 1.0;
  }
  else if (fMax - fMin < 1e-6)
  {
    const double fPad = plMath::Max(plMath::Abs(fMax) * 0.1, 0.5);
    fMin -= fPad;
    fMax += fPad;
  }
  else
  {
    const double fPad = (fMax - fMin) * 0.08;
    fMin -= fPad;
    fMax += fPad;
  }

  ref_lane.m_fValueMin = fMin;
  ref_lane.m_fValueMax = fMax;
}

void plSequenceTrackView::AddBindingSummary(plUInt32 uiLane, plUInt32 uiRow, plEngineTrackContent& ref_content)
{
  // Every tick any of the binding's tracks is keyed on, small and grey: collapsing a binding still
  // shows where its timing sits.
  const auto& rows = m_pModel->GetFlatRows();
  plSet<plInt64> ticks;
  for (plUInt32 s = uiRow + 1; s < rows.GetCount() && rows[s].m_uiDepth > rows[uiRow].m_uiDepth; ++s)
  {
    if (rows[s].m_Kind == plSequenceModel::RowKind::VectorGroup)
      continue; // its axes are listed separately, so counting it too would double up

    ForEachKey(rows[s], [&](const plUuid&, plInt64 iTick, double)
      { ticks.Insert(iTick); });

    if (IsColorTrack(rows[s].m_ObjectGuid))
    {
      plDynamicArray<plSequenceAssetDocument::ColorKey> colorKeys;
      GetDocument()->GetColorKeys(rows[s].m_ObjectGuid, colorKeys);
      for (const auto& colorKey : colorKeys)
        ticks.Insert(colorKey.m_iTick);
    }
  }

  for (plInt64 iTick : ticks)
  {
    plEngineTrackKey& key = ref_content.m_Keys.ExpandAndGetRef();
    key.m_uiId = IdOf(rows[uiRow].m_ObjectGuid) ^ static_cast<plUInt64>(iTick);
    key.m_uiLane = uiLane;
    key.m_fTime = ToSeconds(iTick);
    key.m_bSelectable = false;
  }
}

void plSequenceTrackView::AddCameraCuts(plUInt32 uiLane, plEngineTrackContent& ref_content)
{
  plSequenceAssetDocument* pDoc = GetDocument();
  const plDocumentObject* pPropObj = pDoc->GetPropertyObject();
  const plInt32 iCutCount = pPropObj->GetTypeAccessor().GetCount("CameraCuts");

  struct Cut
  {
    PL_DECLARE_POD_TYPE();

    const plDocumentObject* m_pObject;
    plInt64 m_iStart;
    plInt64 m_iDuration;
  };

  plHybridArray<Cut, 8> cuts;
  for (plInt32 c = 0; c < iCutCount; ++c)
  {
    const plVariant guid = pPropObj->GetTypeAccessor().GetValue("CameraCuts", c);
    const plDocumentObject* pCutObj = guid.IsA<plUuid>() ? pDoc->GetObjectManager()->GetObject(guid.Get<plUuid>()) : nullptr;
    if (pCutObj != nullptr)
      cuts.PushBack({pCutObj, pCutObj->GetTypeAccessor().GetValue("StartTick").ConvertTo<plInt64>(), plMath::Max<plInt64>(1, pCutObj->GetTypeAccessor().GetValue("DurationTicks").ConvertTo<plInt64>())});
  }

  cuts.Sort([](const Cut& lhs, const Cut& rhs)
    { return lhs.m_iStart < rhs.m_iStart; });

  const plColorGammaUB rendering = Category("Rendering");
  for (plUInt32 c = 0; c < cuts.GetCount(); ++c)
  {
    const Cut& cut = cuts[c];
    const bool bBroken = !pDoc->CanResolveCameraCut(cut.m_pObject->GetGuid());

    plEngineTrackClip& clip = ref_content.m_Clips.ExpandAndGetRef();
    clip.m_uiId = IdOf(cut.m_pObject->GetGuid());
    clip.m_uiLane = uiLane;
    clip.m_fStart = ToSeconds(cut.m_iStart);
    clip.m_fDuration = ToSeconds(cut.m_iDuration);

    // A cut holds the camera until the next one starts even if its own tail is shorter; the tail is what trims.
    const plInt64 iNextStart = c + 1 < cuts.GetCount() ? cuts[c + 1].m_iStart : static_cast<plInt64>(pDoc->GetDurationTicks());
    clip.m_fHoldUntil = ToSeconds(plMath::Max(cut.m_iStart + cut.m_iDuration, iNextStart));
    clip.m_bCanTrimStart = false;

    // The wedge at a cut's start is its transition from the cut before; the lane's two ends blend with the gameplay
    // camera. A dip is centred on the cut, so its wedge starts half its length early.
    const plSequenceData* pData = pDoc->GetProperties();
    plSequenceTransitionType::Enum transition = plSequenceTransitionType::Cut;
    if (c > 0)
    {
      transition = static_cast<plSequenceTransitionType::Enum>(cut.m_pObject->GetTypeAccessor().GetValue("Transition").ConvertTo<plInt64>());
      if (transition != plSequenceTransitionType::Cut)
      {
        const plInt64 iLength = cut.m_pObject->GetTypeAccessor().GetValue("TransitionTicks").ConvertTo<plInt64>();
        clip.m_fBlendIn = ToSeconds(transition == plSequenceTransitionType::DipToColor ? iLength / 2 : iLength);
      }
    }
    else
    {
      clip.m_fBlendIn = ToSeconds(static_cast<plInt64>(pData->m_uiGameplayBlendInTicks));
    }

    if (c + 1 == cuts.GetCount())
      clip.m_fBlendOut = ToSeconds(static_cast<plInt64>(plMath::Min(pData->m_uiGameplayBlendOutTicks, pDoc->GetDurationTicks())));

    // A cut whose camera cannot be resolved will not pilot and will not play; say so on the bar.
    plStringBuilder sLabel = cut.m_pObject->GetTypeAccessor().GetValue("CameraName").ConvertTo<plString>();
    if (transition != plSequenceTransitionType::Cut && transition < PL_ARRAY_SIZE(s_szTransitionNames))
      sLabel.PrependFormat("{} > ", s_szTransitionNames[transition]);

    if (bBroken)
    {
      sLabel.Append("  (camera not found)");
      clip.m_Color = Mix(plEditorUi::Background(), plEditorUi::Danger(), 0.3f);
      clip.m_TextColor = plEditorUi::Danger();
    }
    else
    {
      clip.m_Color = Mix(plEditorUi::Background(), rendering, 0.35f);
      clip.m_bFilmstrip = true;
    }

    clip.m_sLabel = sLabel;

    ClipRef ref;
    ref.m_Guid = cut.m_pObject->GetGuid();
    ref.m_bCut = true;
    ref.m_iStart = cut.m_iStart;
    ref.m_iDuration = cut.m_iDuration;
    m_Clips.Insert(clip.m_uiId, ref);
  }
}

void plSequenceTrackView::AddClips(plUInt32 uiLane, const plSequenceModel::FlatRow& row, plEngineTrackContent& ref_content)
{
  const plSequenceModel::Node& laneNode = m_pModel->GetNode(row.m_iNode);
  const plColorGammaUB laneColor = laneNode.m_Color;
  const bool bLaneMuted = laneNode.m_bMuted;
  const bool bLaneLocked = laneNode.m_bLocked;

  ForEachClip(row, [&](const plDocumentObject* pClipObj)
    {
    const plInt64 iStart = pClipObj->GetTypeAccessor().GetValue("StartTick").ConvertTo<plInt64>();
    const plInt64 iDuration = plMath::Max<plInt64>(1, pClipObj->GetTypeAccessor().GetValue("DurationTicks").ConvertTo<plInt64>());
    const plInt64 iKind = pClipObj->GetTypeAccessor().GetValue("Kind").ConvertTo<plInt64>();

    // Each clip kind names its payload differently (PlayTrigger / Clip / Sequence), so the label
    // comes off the native object; the trigger's name, not its asset GUID.
    const plSequenceClip* pClip = GetDocument()->GetClip(pClipObj->GetGuid());
    const plString sPayload = pClip != nullptr ? pClip->m_sPayload : plString();
    const plString sFriendly = plSequenceWaveformCache::PayloadDisplayName(sPayload);

    plEngineTrackClip& clip = ref_content.m_Clips.ExpandAndGetRef();
    clip.m_uiId = IdOf(pClipObj->GetGuid());
    clip.m_uiLane = uiLane;
    clip.m_fStart = ToSeconds(iStart);
    clip.m_fDuration = ToSeconds(iDuration);
    clip.m_fBlendIn = ToSeconds(pClipObj->GetTypeAccessor().GetValue("BlendInTicks").ConvertTo<plInt64>());
    clip.m_fBlendOut = ToSeconds(pClipObj->GetTypeAccessor().GetValue("BlendOutTicks").ConvertTo<plInt64>());
    clip.m_sLabel = sFriendly.IsEmpty() ? plString("<empty>") : sFriendly;
    clip.m_Color = Mix(plEditorUi::Background(), laneColor, 0.32f);

    if (iKind == plSequenceClipKind::DialogueLine && pClip != nullptr)
    {
      // "Speaker: the line", and a warning when it is up for too short a time to be read
      const plStringView sText = pClip->m_sText.IsEmpty() ? pClip->m_sPayload.GetView() : pClip->m_sText.GetView();
      plStringBuilder sLabel;
      if (!pClip->m_sSpeaker.IsEmpty())
        sLabel.Append(pClip->m_sSpeaker, ": ");
      sLabel.Append(sText.IsEmpty() ? plStringView("<no text>") : sText);

      const double fSeconds = ToSeconds(iDuration);
      const double fCharsPerSecond = fSeconds > 0.0 ? static_cast<double>(plUnicodeUtils::CountUtf8Characters(sText.GetStartPointer(), sText.GetEndPointer())) / fSeconds : 0.0;
      if (fCharsPerSecond > plSequenceMaxReadingSpeed)
      {
        sLabel.PrependFormat("! {} cps  ", static_cast<plInt32>(plMath::Round(fCharsPerSecond)));
        clip.m_TextColor = plEditorUi::WarningText();
      }

      clip.m_sLabel = sLabel;
    }
    else if (iKind == plSequenceClipKind::SubSequence && pClip != nullptr && !sFriendly.IsEmpty())
    {
      // what the shot plays, and how its clock maps from this one
      plStringBuilder sLabel = sFriendly;
      if (pClip->m_fSpeed != 1.0f)
        sLabel.AppendFormat("  x{}", plArgF(pClip->m_fSpeed, 2));
      if (pClip->m_uiTrimStartTicks > 0)
        sLabel.AppendFormat("  from {}s", plArgF(ToSeconds(static_cast<plInt64>(pClip->m_uiTrimStartTicks)), 2));
      clip.m_sLabel = sLabel;
    }

    // Audio clips draw the sample's real peak envelope over the sample's own length at the clip's
    // speed, dialogue lines their voice line's; a payload with no decodable file keeps the plain bar.
    const plString sWaveformTrigger = iKind == plSequenceClipKind::AudioTrigger ? sPayload : (pClip != nullptr && iKind == plSequenceClipKind::DialogueLine) ? pClip->m_sVoice : plString();
    if (!sWaveformTrigger.IsEmpty())
    {
      if (const auto* pPeaks = m_Waveforms.GetPeaks(sWaveformTrigger))
      {
        const double fSpeed = plMath::Max(0.0001, pClipObj->GetTypeAccessor().GetValue("Speed").ConvertTo<double>());
        clip.m_Waveform.m_fSeconds = plMath::Max(0.0001, pPeaks->m_fDurationSeconds) / fSpeed;
        for (plUInt32 b = 0; b < plSequenceWaveformCache::BucketCount; ++b)
        {
          clip.m_Waveform.m_Min.PushBack(pPeaks->m_Min[b]);
          clip.m_Waveform.m_Max.PushBack(pPeaks->m_Max[b]);
        }
      }
    }

    if (iKind == plSequenceClipKind::Activation)
    {
      clip.m_sLabel = "active";
    }
    else if (iKind == plSequenceClipKind::AnimationClip && pClip != nullptr && !sFriendly.IsEmpty())
    {
      // what the timing fields do to the animation, readable off the bar
      plStringBuilder sLabel = sFriendly;
      if (pClip->m_fSpeed != 1.0f)
        sLabel.AppendFormat("  x{}", plArgF(pClip->m_fSpeed, 2));
      if (pClip->m_uiTrimStartTicks > 0)
        sLabel.AppendFormat("  from {}s", plArgF(ToSeconds(static_cast<plInt64>(pClip->m_uiTrimStartTicks)), 2));
      if (pClip->m_bLoop)
        sLabel.Append("  loop");
      if (pClip->m_bHoldLastFrame)
        sLabel.Append("  hold");
      clip.m_sLabel = sLabel;
    }

    // a muted clip, or any clip of a muted binding, plays nothing: it is drawn faint and says so
    const bool bClipMuted = pClip != nullptr && pClip->m_bMuted;
    if (bClipMuted || bLaneMuted)
    {
      clip.m_Color = Mix(plEditorUi::Background(), laneColor, 0.1f);
      clip.m_TextColor = plEditorUi::Dim();

      if (bClipMuted)
        clip.m_sLabel = plStringBuilder(clip.m_sLabel, "  (muted)");
    }

    if (bLaneLocked)
    {
      clip.m_bCanMove = false;
      clip.m_bCanTrimStart = false;
      clip.m_bCanTrimEnd = false;
    }

    ClipRef ref;
    ref.m_Guid = pClipObj->GetGuid();
    ref.m_iStart = iStart;
    ref.m_iDuration = iDuration;
    m_Clips.Insert(clip.m_uiId, ref); });
}

void plSequenceTrackView::AddEvents(plUInt32 uiLane, const plSequenceModel::FlatRow& row, plEngineTrackContent& ref_content)
{
  // a diamond per event with its name beside it, so events read against the shots and clips
  const plDocumentObject* pTrackObj = GetDocument()->GetObjectManager()->GetObject(row.m_ObjectGuid);
  if (pTrackObj == nullptr)
    return;

  const plColorGammaUB gameplay = Category("Gameplay");
  const plInt32 iCount = pTrackObj->GetTypeAccessor().GetCount("ControlPoints");
  for (plInt32 i = 0; i < iCount; ++i)
  {
    const plVariant cpGuid = pTrackObj->GetTypeAccessor().GetValue("ControlPoints", i);
    const plDocumentObject* pCpObj = cpGuid.IsA<plUuid>() ? GetDocument()->GetObjectManager()->GetObject(cpGuid.Get<plUuid>()) : nullptr;
    if (pCpObj == nullptr)
      continue;

    const plInt64 iTick = pCpObj->GetTypeAccessor().GetValue("Tick").ConvertTo<plInt64>();

    plEngineTrackKey& key = ref_content.m_Keys.ExpandAndGetRef();
    key.m_uiId = IdOf(pCpObj->GetGuid());
    key.m_uiLane = uiLane;
    key.m_fTime = ToSeconds(iTick);
    key.m_Color = gameplay;
    key.m_sLabel = EventKeyLabel(pCpObj->GetTypeAccessor().GetValue("Event").ConvertTo<plString>());
    key.m_bSelectable = !m_pModel->GetNode(row.m_iNode).m_bLocked;

    KeyRef ref;
    ref.m_TrackGuid = row.m_ObjectGuid;
    ref.m_CpGuid = pCpObj->GetGuid();
    ref.m_iTick = iTick;
    m_Keys.Insert(key.m_uiId, ref);
  }
}

void plSequenceTrackView::AddColorKeys(plUInt32 uiLane, const plSequenceModel::FlatRow& row, plEngineTrackContent& ref_content)
{
  const plSequenceTrack* pTrack = GetDocument()->GetTrack(row.m_ObjectGuid);
  if (pTrack == nullptr)
    return;

  // The evaluated ramp: a gradient has a value at every tick, so the lane shows the actual animation. Sampled finely
  // enough that alpha and intensity stops read correctly.
  plEngineTrackLane& lane = ref_content.m_Lanes[uiLane];
  const plInt64 iDuration = plMath::Max<plInt64>(1, static_cast<plInt64>(GetDocument()->GetDurationTicks()));
  constexpr plUInt32 uiSamples = 128;
  for (plUInt32 s = 0; s <= uiSamples; ++s)
  {
    const plInt64 iTick = iDuration * s / uiSamples;
    const plColorGammaUB color = pTrack->m_ColorGradient.Evaluate(iTick);
    lane.m_Gradient.PushBack({ToSeconds(iTick), color});
  }

  // Colour keys sit on the ramp as swatch diamonds - the same shape as every other key, so they
  // select, drag and delete alike, but filled with the colour they hold.
  plDynamicArray<plSequenceAssetDocument::ColorKey> colorKeys;
  GetDocument()->GetColorKeys(row.m_ObjectGuid, colorKeys);
  for (const auto& colorKey : colorKeys)
  {
    plEngineTrackKey& key = ref_content.m_Keys.ExpandAndGetRef();
    key.m_uiId = IdOf(colorKey.m_ColorCp);
    key.m_uiLane = uiLane;
    key.m_fTime = ToSeconds(colorKey.m_iTick);
    key.m_Color = colorKey.m_Value;
    key.m_bSwatch = true;
    key.m_bSelectable = !m_pModel->GetNode(row.m_iNode).m_bLocked;

    KeyRef ref;
    ref.m_TrackGuid = row.m_ObjectGuid;
    ref.m_CpGuid = colorKey.m_ColorCp;
    ref.m_iTick = colorKey.m_iTick;
    m_Keys.Insert(key.m_uiId, ref);
  }
}

void plSequenceTrackView::AddCurveKeys(plUInt32 uiLane, const plSequenceModel::FlatRow& row, plEngineTrackContent& ref_content)
{
  // keys of a locked row are drawn and cannot be picked, which is what keeps them from being moved or deleted
  const bool bLocked = m_pModel->GetNode(row.m_iNode).m_bLocked;

  ForEachKey(row, [&](const plUuid& cpGuid, plInt64 iTick, double)
    {
    plEngineTrackKey& key = ref_content.m_Keys.ExpandAndGetRef();
    key.m_uiId = IdOf(cpGuid);
    key.m_uiLane = uiLane;
    key.m_fTime = ToSeconds(iTick);
    key.m_bSelectable = !bLocked;

    KeyRef ref;
    ref.m_TrackGuid = row.m_ObjectGuid;
    ref.m_CpGuid = cpGuid;
    ref.m_iTick = iTick;
    ref.m_AxisTracks = row.m_AxisTracks;
    m_Keys.Insert(key.m_uiId, ref); });
}

plString plSequenceTrackView::GetThumbnail(double fTime)
{
  if (m_pThumbnails == nullptr)
    return {};

  const plSequenceThumbnailCache::Thumbnail* pThumb = m_pThumbnails->GetThumbnail(ToTicks(fTime));
  if (pThumb == nullptr)
    return {};

  // each image becomes a texture once
  plString* pResource = nullptr;
  if (m_ThumbnailTextures.TryGetValue(pThumb->m_uiSerial, pResource))
    return *pResource;

  plStringBuilder sName;
  sName.SetFormat("Sequencer/{}", pThumb->m_uiSerial);
  const plString sResource = plEditorUi::ImageTexture(sName, plSequenceThumbnailCache::ThumbnailWidth, plSequenceThumbnailCache::ThumbnailHeight, pThumb->m_Pixels.GetArrayPtr()).GetResourceID();
  m_ThumbnailTextures.Insert(pThumb->m_uiSerial, sResource);
  return sResource;
}

void plSequenceTrackView::ForEachKey(const plSequenceModel::FlatRow& row, plDelegate<void(const plUuid&, plInt64, double)> callback) const
{
  if (row.IsBinding() || m_pModel == nullptr)
    return;

  const plDocumentObjectManager* pManager = m_pModel->GetDocument()->GetObjectManager();

  // A vector group's row is one key per tick over all of its axes: a tick where any axis is keyed
  // shows a key, and it stands for the whole vector.
  if (row.m_Kind == plSequenceModel::RowKind::VectorGroup)
  {
    plMap<plInt64, plUuid> byTick;

    for (const plUuid& trackGuid : row.m_AxisTracks)
    {
      plSequenceModel::FlatRow axisRow;
      axisRow.m_ObjectGuid = trackGuid;
      ForEachKey(axisRow, [&](const plUuid& cpGuid, plInt64 iTick, double)
        {
        // first axis to key a tick owns the group's key identity, so selection is stable
        if (!byTick.Contains(iTick))
          byTick.Insert(iTick, cpGuid); });
    }

    for (auto it : byTick)
      callback(it.Value(), it.Key(), 0.0);

    return;
  }

  const plDocumentObject* pTrackObj = pManager->GetObject(row.m_ObjectGuid);
  if (pTrackObj == nullptr)
    return;

  // A colour track is driven by its gradient; its float curve is unused.
  if (pTrackObj->GetTypeAccessor().GetValue("Target").ConvertTo<plInt64>() == plPropertyAnimTarget::Color)
    return;

  const plVariant curveGuid = pTrackObj->GetTypeAccessor().GetValue("FloatCurve");
  const plDocumentObject* pCurveObj = curveGuid.IsA<plUuid>() ? pManager->GetObject(curveGuid.Get<plUuid>()) : nullptr;
  if (pCurveObj == nullptr)
    return;

  const plInt32 iCpCount = pCurveObj->GetTypeAccessor().GetCount("ControlPoints");
  for (plInt32 i = 0; i < iCpCount; ++i)
  {
    const plVariant cpGuid = pCurveObj->GetTypeAccessor().GetValue("ControlPoints", i);
    const plDocumentObject* pCpObj = cpGuid.IsA<plUuid>() ? pManager->GetObject(cpGuid.Get<plUuid>()) : nullptr;
    if (pCpObj == nullptr)
      continue;

    const plInt64 iTick = pCpObj->GetTypeAccessor().GetValue("Tick").ConvertTo<plInt64>();
    const double fValue = pCpObj->GetTypeAccessor().GetValue("Value").ConvertTo<double>();
    callback(pCpObj->GetGuid(), iTick, fValue);
  }
}

void plSequenceTrackView::ForEachClip(const plSequenceModel::FlatRow& row, plDelegate<void(const plDocumentObject*)> callback) const
{
  if (!row.IsClipLane() || m_pModel == nullptr)
    return;

  const plDocumentObjectManager* pManager = GetDocument()->GetObjectManager();
  const plDocumentObject* pOwnerObj = pManager->GetObject(row.m_ObjectGuid);
  if (pOwnerObj == nullptr)
    return;

  const plInt32 iCount = pOwnerObj->GetTypeAccessor().GetCount("Clips");
  for (plInt32 c = 0; c < iCount; ++c)
  {
    const plVariant guid = pOwnerObj->GetTypeAccessor().GetValue("Clips", c);
    const plDocumentObject* pClipObj = guid.IsA<plUuid>() ? pManager->GetObject(guid.Get<plUuid>()) : nullptr;
    if (pClipObj == nullptr)
      continue;

    // Clips live on the binding but are drawn on the lane of their kind, so audio does not share a
    // row with animation.
    if (pClipObj->GetTypeAccessor().GetValue("Kind").ConvertTo<plInt64>() != (plInt64)row.m_ClipKind.GetValue())
      continue;

    callback(pClipObj);
  }
}

bool plSequenceTrackView::IsColorTrack(const plUuid& trackGuid) const
{
  const plSequenceTrack* pTrack = GetDocument() != nullptr ? GetDocument()->GetTrack(trackGuid) : nullptr;
  return pTrack != nullptr && pTrack->m_Target == plPropertyAnimTarget::Color;
}

//////////////////////////////////////////////////////////////////////////
// View events

void plSequenceTrackView::OnViewEvent(const plEngineTrackViewEvent& e)
{
  using Type = plEngineTrackViewEvent::Type;

  plSequenceAssetDocument* pDoc = GetDocument();
  if (pDoc == nullptr)
    return;

  switch (e.m_Type)
  {
    case Type::Scrub:
      if (m_OnScrubRequested)
        m_OnScrubRequested(static_cast<plUInt64>(plMath::Max<plInt64>(0, SnapTick(ToTicks(e.m_fTime)))));
      break;

    case Type::SelectionChanged:
      m_bHeadFocus = false;
      OnSelectionChanged();
      break;

    case Type::MoveKeys:
      MoveSelectedKeys(ToTicks(e.m_fDelta));
      break;

    case Type::ScaleKeys:
      ScaleSelectedKeys(ToTicks(e.m_fPivot), e.m_fFactor);
      break;

    case Type::EditClip:
      OnEditClip(e.m_uiId, e.m_fStart, e.m_fDuration);
      break;

    case Type::MoveMarker:
    {
      plUuid markerGuid;
      if (e.m_uiId == s_uiRangeInMarker || e.m_uiId == s_uiRangeOutMarker)
      {
        SetRangeEdge(e.m_uiId == s_uiRangeInMarker, SnapTick(ToTicks(e.m_fTime)));
      }
      else if (m_Markers.TryGetValue(e.m_uiId, markerGuid))
      {
        plCommandHistory* pHistory = pDoc->GetCommandHistory();
        pHistory->StartTransaction("Move Marker");

        plSetObjectPropertyCommand cmd;
        cmd.m_Object = markerGuid;
        cmd.m_sProperty = "Tick";
        cmd.m_NewValue = static_cast<plUInt64>(plMath::Max<plInt64>(0, ToTicks(e.m_fTime)));
        pHistory->AddCommand(cmd).AssertSuccess();

        pHistory->FinishTransaction();
      }
      break;
    }

    case Type::MoveCurveKeys:
      OnMoveCurveKeys(e.m_fDelta, e.m_fValue);
      break;

    case Type::EditTangent:
      OnEditTangent(e);
      break;

    case Type::LaneToggle:
      OnLaneToggle(e);
      break;

    case Type::LaneResized:
      OnLaneResized(e);
      break;

    case Type::AddKey:
      OnAddKey(e);
      break;

    case Type::KeyActivated:
      OnKeyActivated(e.m_uiId);
      break;

    case Type::ClipActivated:
      OnClipActivated(e.m_uiId);
      break;

    case Type::MarkerActivated:
    {
      plUuid markerGuid;
      if (m_Markers.TryGetValue(e.m_uiId, markerGuid))
        RenameMarker(markerGuid);
      break;
    }

    case Type::RulerActivated:
      // double-clicking the ruler names the moment under the cursor, which is how a marker is made
      AddMarkerAt(ToTicks(e.m_fTime));
      break;

    case Type::DeleteSelection:
    {
      ClipRef clip;
      plUuid markerGuid;
      if (m_Clips.TryGetValue(m_pView->GetSelectedClip(), clip))
      {
        if (!pDoc->IsLocked(clip.m_Guid))
          RemoveObject(clip.m_bCut ? "Delete Camera Cut" : "Remove Clip", clip.m_Guid);
      }
      else if (m_pView->GetSelectedMarker() == s_uiRangeInMarker || m_pView->GetSelectedMarker() == s_uiRangeOutMarker)
        pDoc->SetPlaybackRange(0, 0);
      else if (m_Markers.TryGetValue(m_pView->GetSelectedMarker(), markerGuid))
        RemoveObject("Delete Marker", markerGuid);
      else
        DeleteSelectedKeys();

      m_pView->ClearSelection();
      break;
    }

    case Type::ContextMenu:
      OnContextMenu(e);
      break;

    case Type::KeyPress:
      OnKeyPress(*e.m_pKey);
      break;

    case Type::LaneClicked:
    case Type::LaneToggled:
    case Type::LaneButton:
    case Type::LaneContextMenu:
      OnLaneEvent(e);
      break;

    default:
      break;
  }
}

void plSequenceTrackView::OnLaneEvent(const plEngineTrackViewEvent& e)
{
  using Type = plEngineTrackViewEvent::Type;

  const plSequenceModel::FlatRow* pRow = GetRowOfLane(e.m_iLane);
  if (pRow == nullptr)
    return;

  if (e.m_Type == Type::LaneToggled)
  {
    if (!m_Collapsed.Remove(pRow->m_ObjectGuid))
      m_Collapsed.Insert(pRow->m_ObjectGuid);

    Refresh();
    return;
  }

  // A head click selects its row; Del then removes it, so the key selection steps aside. Ctrl adds or removes the
  // row, Shift adds the rows up to it.
  const plSequenceModel::FlatRow row = *pRow;
  m_bHeadFocus = true;
  m_pView->ClearSelection();

  const bool bCtrl = (e.m_uiModifiers & plEditorUiPointerEvent::Control) != 0;
  const bool bShift = (e.m_uiModifiers & plEditorUiPointerEvent::Shift) != 0;
  if (e.m_Type == Type::LaneClicked && (bCtrl || bShift))
    ExtendRowSelection(row, bShift);
  else if (e.m_Type != Type::LaneContextMenu || !IsSelected(row))
    SelectRow(row);

  if (e.m_Type == Type::LaneButton && m_OnRowAddRequested)
    m_OnRowAddRequested(e.m_vPosition);
  else if (e.m_Type == Type::LaneContextMenu && m_OnRowContextMenuRequested)
    m_OnRowContextMenuRequested(e.m_vPosition);
}

void plSequenceTrackView::OnSelectionChanged()
{
  plSequenceAssetDocument* pDoc = GetDocument();

  // selecting a cut or clip puts it in the property grid, where its camera, trigger, speed and blends are edited
  ClipRef clip;
  if (m_Clips.TryGetValue(m_pView->GetSelectedClip(), clip))
  {
    pDoc->GetSelectionManager()->SetSelection(pDoc->GetObjectManager()->GetObject(clip.m_Guid));
    return;
  }

  // the key last clicked selects its track's row, so the curve dock shows that curve, then reports the key
  const auto& keys = m_pView->GetSelectedKeys();
  KeyRef key;
  if (!keys.IsEmpty() && m_Keys.TryGetValue(keys.PeekBack(), key))
  {
    // a key on a curve row selects that row, which for a vector group is the group and not its axis
    if (key.m_iCurveRow >= 0 && static_cast<plUInt32>(key.m_iCurveRow) < m_pModel->GetFlatRows().GetCount())
    {
      const plSequenceModel::FlatRow row = m_pModel->GetFlatRows()[key.m_iCurveRow];
      if (!IsSelected(row))
        SelectRow(row);
    }
    else
      SelectRowFor(key.m_AxisTracks.IsEmpty() ? key.m_TrackGuid : key.m_AxisTracks[0]);

    if (m_OnKeySelected)
      m_OnKeySelected(key.m_TrackGuid, key.m_CpGuid);
  }
}

void plSequenceTrackView::OnEditClip(plUInt64 uiClip, double fStart, double fDuration)
{
  ClipRef clip;
  if (!m_Clips.TryGetValue(uiClip, clip) || GetDocument()->IsLocked(clip.m_Guid))
    return;

  const plInt64 iStart = plMath::Max<plInt64>(0, ToTicks(fStart));
  const plInt64 iDuration = plMath::Max<plInt64>(1, ToTicks(fDuration));
  const bool bMove = iDuration == clip.m_iDuration;

  plCommandHistory* pHistory = GetDocument()->GetCommandHistory();
  if (clip.m_bCut)
    pHistory->StartTransaction(bMove ? "Move Camera Cut" : "Trim Camera Cut");
  else
    pHistory->StartTransaction(bMove ? "Move Clip" : "Trim Clip");

  plSetObjectPropertyCommand cmd;
  cmd.m_Object = clip.m_Guid;

  cmd.m_sProperty = "StartTick";
  cmd.m_NewValue = static_cast<plUInt64>(iStart);
  pHistory->AddCommand(cmd).AssertSuccess();

  cmd.m_sProperty = "DurationTicks";
  cmd.m_NewValue = static_cast<plUInt64>(iDuration);
  pHistory->AddCommand(cmd).AssertSuccess();

  pHistory->FinishTransaction();
}

void plSequenceTrackView::OnAddKey(const plEngineTrackViewEvent& e)
{
  const plSequenceModel::FlatRow* pRow = GetRowOfLane(e.m_iLane);
  plSequenceAssetDocument* pDoc = GetDocument();
  if (pRow == nullptr)
    return;

  const plSequenceModel::FlatRow row = *pRow;
  const plInt64 iTick = SnapTick(ToTicks(e.m_fTime));

  if (m_pModel->GetNode(row.m_iNode).m_bLocked)
  {
    plEditorUiServices::ShowAllDocumentsTemporaryStatusBarMessage(plFmt("This row is locked."), plTime::MakeFromSeconds(3));
    return;
  }

  // Events are named, and an unnamed one fires nothing, so the name is asked for up front. The row is
  // the sequence's event track or a binding's, whose keys go to the bound object.
  if (row.IsEventLane())
  {
    bool bOk = false;
    const plString sName = plEnginePrompt::GetText("Add Event", s_szEventPromptLabel, {}, &bOk);
    if (bOk && !sName.IsEmpty())
    {
      const plUInt64 uiKey = IdOf(pDoc->InsertEventTrackCpAt(row.m_ObjectGuid, iTick, sName));
      SelectKeyIds(plMakeArrayPtr(&uiKey, 1));
    }
    return;
  }

  if (row.IsBinding())
    return;

  // A clip lane drops a clip of its own kind and selects it, ready to be given a payload in the property grid.
  if (row.IsClipLane())
  {
    const plUuid clipGuid = pDoc->AddClip(row.m_ObjectGuid, row.m_ClipKind, static_cast<plUInt64>(iTick), "");
    if (clipGuid.IsValid())
    {
      m_pView->SetSelectedClip(IdOf(clipGuid));
      pDoc->GetSelectionManager()->SetSelection(pDoc->GetObjectManager()->GetObject(clipGuid));
    }
    return;
  }

  // Colour tracks key their gradient. The new key takes the colour the gradient already has at that tick, so
  // inserting one never changes what the track evaluates to, and then opens its picker.
  const plSequenceTrack* pTrack = pDoc->GetTrack(row.m_ObjectGuid);
  if (pTrack != nullptr && pTrack->m_Target == plPropertyAnimTarget::Color)
  {
    pDoc->SetColorKey(row.m_ObjectGuid, iTick, pTrack->m_ColorGradient.Evaluate(iTick));
    const plUInt64 uiKey = IdOf(pDoc->FindGradientColorCp(row.m_ObjectGuid, iTick));
    SelectKeyIds(plMakeArrayPtr(&uiKey, 1));
    EditColorKey(row.m_ObjectGuid, iTick);
    return;
  }

  // A curve row keys the curve closest to the pointer, at the value under it.
  if (IsCurveShown(row))
  {
    plUuid trackGuid = row.m_ObjectGuid;
    if (!row.m_AxisTracks.IsEmpty())
      trackGuid = row.m_AxisTracks[plMath::Min<plUInt32>(e.m_uiCurve, row.m_AxisTracks.GetCount() - 1)];

    const plUuid cpGuid = pDoc->InsertCurveCpAt(trackGuid, iTick, e.m_fValue);
    const plUInt64 uiKey = IdOf(cpGuid);
    SelectKeyIds(plMakeArrayPtr(&uiKey, 1));

    if (m_OnKeySelected)
      m_OnKeySelected(trackGuid, cpGuid);
    return;
  }

  // On a vector group, one double-click keys the whole vector - each axis at the value it already holds.
  if (row.m_Kind == plSequenceModel::RowKind::VectorGroup)
  {
    pDoc->InsertVectorKey(row.m_AxisTracks, iTick);
    const plUInt64 uiKey = IdOf(pDoc->FindCurveCp(row.m_AxisTracks[0], iTick));
    SelectKeyIds(plMakeArrayPtr(&uiKey, 1));
    return;
  }

  // the key takes the value the curve already has there, so adding one never changes the animation
  const double fValue = pTrack != nullptr ? pTrack->m_FloatCurve.Evaluate(iTick) : 0.0;
  const plUuid cpGuid = pDoc->InsertCurveCpAt(row.m_ObjectGuid, iTick, fValue);
  const plUInt64 uiKey = IdOf(cpGuid);
  SelectKeyIds(plMakeArrayPtr(&uiKey, 1));

  if (m_OnKeySelected)
    m_OnKeySelected(row.m_ObjectGuid, cpGuid);
}

void plSequenceTrackView::OnMoveCurveKeys(double fDeltaSeconds, double fDeltaValue)
{
  plDynamicArray<KeyRef> keys;
  GetSelectedKeyRefs(keys);
  if (keys.IsEmpty())
    return;

  const plInt64 iDeltaTicks = ToTicks(fDeltaSeconds);
  if (iDeltaTicks == 0 && fDeltaValue == 0.0)
    return;

  plSequenceAssetDocument* pDoc = GetDocument();
  const plDynamicArray<plUInt64> selection = m_pView->GetSelectedKeys();

  plCommandHistory* pHistory = pDoc->GetCommandHistory();
  pHistory->StartTransaction("Move Keys");

  for (KeyRef& key : keys)
  {
    // keys on other rows go along in time only
    if (key.m_iCurveRow < 0)
    {
      MoveKeyTo(key, plMath::Max<plInt64>(0, key.m_iTick + iDeltaTicks), pHistory);
      continue;
    }

    const plDocumentObject* pCpObj = pDoc->GetObjectManager()->GetObject(key.m_CpGuid);
    if (pCpObj == nullptr)
      continue;

    plSetObjectPropertyCommand cmd;
    cmd.m_Object = key.m_CpGuid;

    if (iDeltaTicks != 0)
    {
      cmd.m_sProperty = "Tick";
      cmd.m_NewValue = plMath::Max<plInt64>(0, key.m_iTick + iDeltaTicks);
      pHistory->AddCommand(cmd).AssertSuccess();
    }

    if (fDeltaValue != 0.0)
    {
      cmd.m_sProperty = "Value";
      cmd.m_NewValue = pCpObj->GetTypeAccessor().GetValue("Value").ConvertTo<double>() + fDeltaValue;
      pHistory->AddCommand(cmd).AssertSuccess();
    }
  }

  pHistory->FinishTransaction();

  Refresh();
  m_pView->SetSelectedKeys(selection);
}

void plSequenceTrackView::OnEditTangent(const plEngineTrackViewEvent& e)
{
  KeyRef key;
  plSequenceAssetDocument* pDoc = GetDocument();
  if (!m_Keys.TryGetValue(e.m_uiId, key) || key.m_iCurveRow < 0 || pDoc->GetObjectManager()->GetObject(key.m_CpGuid) == nullptr)
    return;

  const plDynamicArray<plUInt64> selection = m_pView->GetSelectedKeys();
  const bool bBreak = (e.m_uiModifiers & plEditorUiPointerEvent::Alt) != 0;
  const plVec2 vTangent(static_cast<float>(e.m_vTangent.x), static_cast<float>(e.m_vTangent.y));

  plCommandHistory* pHistory = pDoc->GetCommandHistory();
  pHistory->StartTransaction("Edit Tangent");

  plSetObjectPropertyCommand cmd;
  cmd.m_Object = key.m_CpGuid;

  // a dragged handle keeps the shape it was given
  cmd.m_sProperty = e.m_bOutTangent ? "RightTangent" : "LeftTangent";
  cmd.m_NewValue = vTangent;
  pHistory->AddCommand(cmd).AssertSuccess();

  cmd.m_sProperty = e.m_bOutTangent ? "RightTangentMode" : "LeftTangentMode";
  cmd.m_NewValue = static_cast<plInt64>(plCurveTangentMode::Bezier);
  pHistory->AddCommand(cmd).AssertSuccess();

  if (bBreak)
  {
    cmd.m_sProperty = "Linked";
    cmd.m_NewValue = false;
    pHistory->AddCommand(cmd).AssertSuccess();
  }
  else if (key.m_bTangentsLinked)
  {
    // linked handles stay one straight line through the key
    cmd.m_sProperty = e.m_bOutTangent ? "LeftTangent" : "RightTangent";
    cmd.m_NewValue = -vTangent;
    pHistory->AddCommand(cmd).AssertSuccess();

    cmd.m_sProperty = e.m_bOutTangent ? "LeftTangentMode" : "RightTangentMode";
    cmd.m_NewValue = static_cast<plInt64>(plCurveTangentMode::Bezier);
    pHistory->AddCommand(cmd).AssertSuccess();
  }

  pHistory->FinishTransaction();

  Refresh();
  m_pView->SetSelectedKeys(selection);
}

void plSequenceTrackView::OnLaneToggle(const plEngineTrackViewEvent& e)
{
  const plSequenceModel::FlatRow* pRow = GetRowOfLane(e.m_iLane);
  if (pRow == nullptr)
    return;

  // a toggle on a selected row applies to every selected row, else to its own row only
  plDynamicArray<plUInt32> rows;
  if (IsSelected(*pRow))
    GetSelectedRows(rows);
  else
    rows.PushBack(m_LaneRows[e.m_iLane]);

  if (e.m_uiId == ToggleCurve)
  {
    const bool bShow = !IsCurveShown(*pRow);
    for (plUInt32 r : rows)
    {
      const plSequenceModel::FlatRow& row = m_pModel->GetFlatRows()[r];
      if (!CanShowCurve(row))
        continue;

      if (CurveRow* pCurveRow = FindCurveRow(row); pCurveRow != nullptr && !bShow)
        m_CurveRows.RemoveAndCopy(*pCurveRow);
      else if (pCurveRow == nullptr && bShow)
        m_CurveRows.ExpandAndGetRef().m_Row = KeyOf(row);
    }

    Refresh();
    return;
  }

  if (e.m_uiId < ToggleMute || e.m_uiId > ToggleLock)
    return;

  const char* szFlag = s_szToggleFlags[e.m_uiId - ToggleMute];
  SetRowsFlag(rows, szFlag, !GetRowFlag(*pRow, szFlag));
}

void plSequenceTrackView::OnLaneResized(const plEngineTrackViewEvent& e)
{
  const plSequenceModel::FlatRow* pRow = GetRowOfLane(e.m_iLane);
  if (pRow == nullptr)
    return;

  if (CurveRow* pCurveRow = FindCurveRow(*pRow))
    pCurveRow->m_fHeight = plMath::Clamp(static_cast<float>(e.m_fValue), s_fMinCurveLaneHeight, s_fMaxCurveLaneHeight);

  Refresh();
}

void plSequenceTrackView::OnKeyActivated(plUInt64 uiKey)
{
  KeyRef key;
  if (!m_Keys.TryGetValue(uiKey, key))
    return;

  // a colour key opens its picker; an event renames
  if (IsColorTrack(key.m_TrackGuid))
    EditColorKey(key.m_TrackGuid, key.m_iTick);
  else if (GetDocument()->GetObjectManager()->GetObject(key.m_CpGuid) != nullptr && GetDocument()->GetObjectManager()->GetObject(key.m_CpGuid)->GetTypeAccessor().GetValue("Event").IsA<plString>())
    RenameEvent(key);
}

void plSequenceTrackView::OnClipActivated(plUInt64 uiClip)
{
  ClipRef clip;
  if (!m_Clips.TryGetValue(uiClip, clip) || clip.m_bCut)
    return;

  // Double-clicking a shot opens the sequence it plays, the way a prefab opens from the scene.
  const plSequenceClip* pClip = GetDocument()->GetClip(clip.m_Guid);
  if (pClip == nullptr || pClip->m_Kind != plSequenceClipKind::SubSequence || pClip->m_sPayload.IsEmpty())
    return;

  plString sPath;
  {
    const auto pSubAsset = plAssetCurator::GetSingleton()->FindSubAsset(pClip->m_sPayload);
    if (!pSubAsset.isValid() || pSubAsset->m_pAssetInfo == nullptr)
    {
      plEditorUiServices::ShowAllDocumentsTemporaryStatusBarMessage(plFmt("The shot's sequence asset could not be found."), plTime::MakeFromSeconds(4));
      return;
    }

    sPath = pSubAsset->m_pAssetInfo->m_Path.GetAbsolutePath();
  }

  // a new document frame subscribes to the platform events this click is being dispatched by; open after it
  plEditorUiRuntime::RunAfterFrame([sPath]()
    { plEditorApp::GetSingleton()->OpenDocument(sPath, plDocumentFlags::RequestWindow | plDocumentFlags::AddToRecentFilesList); });
}

void plSequenceTrackView::OnContextMenu(const plEngineTrackViewEvent& e)
{
  using Target = plEngineTrackViewEvent::Target;
  using plEditorUi::Icon;
  using plEditorUi::IconPath;

  plSequenceAssetDocument* pDoc = GetDocument();
  plEditorUiMenu menu;

  // what is under the pointer decides the menu; the view selected it already
  if (e.m_Target == Target::Marker && (e.m_uiId == s_uiRangeInMarker || e.m_uiId == s_uiRangeOutMarker))
  {
    auto& item = menu.AddAction("Clear Playback Range", MenuId::ClearRange, "Del");
    item.m_sIcon = IconPath(Icon::Clear);
  }
  else if (e.m_Target == Target::Marker)
  {
    menu.AddAction("Rename Marker...", MenuId::RenameMarkerItem);
    menu.AddSeparator();
    auto& item = menu.AddAction("Delete Marker", MenuId::DeleteMarker, "Del");
    item.m_sIcon = IconPath(Icon::Clear);
    item.m_bDanger = true;
  }
  else if (e.m_Target == Target::Clip)
  {
    ClipRef clip;
    m_Clips.TryGetValue(e.m_uiId, clip);
    if (clip.m_bCut)
    {
      BuildCutTransitionMenu(menu, clip.m_Guid);
      menu.AddSeparator();

      auto& item = menu.AddAction("Delete Camera Cut", MenuId::DeleteCut, "Del");
      item.m_sIcon = IconPath(Icon::Clear);
      item.m_bDanger = true;
    }
    else
    {
      // Fitting after a manual resize: the auto-fit only fires the first time a trigger is set.
      if (const plSequenceClip* pClip = pDoc->GetClip(clip.m_Guid); pClip != nullptr && pClip->m_Kind == plSequenceClipKind::AudioTrigger && !pClip->m_sPayload.IsEmpty())
      {
        menu.AddAction("Fit to Trigger Length", MenuId::FitToTrigger);
        menu.AddSeparator();
      }

      const plSequenceClip* pClip = pDoc->GetClip(clip.m_Guid);
      const bool bLocked = pDoc->IsLocked(clip.m_Guid);
      const plInt64 iPlayhead = static_cast<plInt64>(pDoc->GetScrubberPosition());
      const bool bPlayheadInside = iPlayhead > clip.m_iStart && iPlayhead < clip.m_iStart + clip.m_iDuration;

      auto& split = menu.AddAction("Split at Playhead", MenuId::SplitClip, "S");
      split.m_bEnabled = !bLocked && bPlayheadInside;
      if (!bPlayheadInside)
        split.m_sTooltip = "Move the playhead inside the clip first.";

      menu.AddAction("Duplicate", MenuId::DuplicateClip, "Ctrl+D").m_bEnabled = !bLocked;
      menu.AddAction("Copy", MenuId::CopyClipItem, "Ctrl+C").m_sIcon = IconPath(Icon::Copy);

      auto& mute = menu.AddAction("Mute", MenuId::MuteClip, "M");
      mute.m_sIcon = IconPath(Icon::Hidden);
      mute.m_bCheckable = true;
      mute.m_bChecked = pClip != nullptr && pClip->m_bMuted;
      mute.m_bEnabled = !bLocked;

      menu.AddSeparator();
      auto& ripple = menu.AddAction("Ripple Delete", MenuId::RippleDeleteClip);
      ripple.m_sTooltip = "Removes the clip and moves the later clips of this lane earlier by its length.";
      ripple.m_bEnabled = !bLocked;
      ripple.m_bDanger = true;

      auto& item = menu.AddAction("Delete Clip", MenuId::DeleteClip, "Del");
      item.m_sIcon = IconPath(Icon::Clear);
      item.m_bDanger = true;
      item.m_bEnabled = !bLocked;
    }
  }
  else if (e.m_Target == Target::Key)
  {
    plDynamicArray<KeyRef> keys;
    GetSelectedKeyRefs(keys);

    const plSequenceModel::FlatRow* pRow = GetRowOfLane(e.m_iLane);
    if (pRow != nullptr && pRow->IsEventLane() && keys.GetCount() == 1)
      menu.AddAction("Rename Event...", MenuId::RenameEvent);

    // Ease presets, applied to both sides of every selected curve key; colour stops and events are skipped.
    auto& ease = menu.AddSubmenu("Ease");
    auto addEase = [&](const char* szLabel, plUInt32 uiId)
    {
      auto& item = ease.m_Children.ExpandAndGetRef();
      item.m_sLabel = szLabel;
      item.m_uiId = uiId;
    };
    addEase("Auto", MenuId::EaseAuto);
    addEase("Linear", MenuId::EaseLinear);
    ease.m_Children.ExpandAndGetRef().m_Type = plEditorUiMenuItem::Type::Separator;
    addEase("Ease In", MenuId::EaseIn);
    addEase("Ease Out", MenuId::EaseOut);
    addEase("Ease In/Out", MenuId::EaseInOut);

    menu.AddSeparator();
    plStringBuilder sDelete;
    if (keys.GetCount() > 1)
      sDelete.SetFormat("Delete {} Keys", keys.GetCount());
    else
      sDelete = "Delete Key";
    auto& item = menu.AddAction(sDelete, MenuId::DeleteKeys, "Del");
    item.m_sIcon = IconPath(Icon::Clear);
    item.m_bDanger = true;

    menu.AddSeparator();
    menu.AddAction("Copy", MenuId::CopyKeys, "Ctrl+C").m_sIcon = IconPath(Icon::Copy);
  }
  else
  {
    // empty lane space
    auto& paste = menu.AddAction("Paste Keys at Playhead", MenuId::PasteKeys, "Ctrl+V");
    paste.m_bEnabled = !m_Clipboard.IsEmpty();
    menu.AddAction("Select All Keys", MenuId::SelectAll, "Ctrl+A");

    // a copied clip goes onto the lane under the pointer when that lane holds clips of its kind
    if (const plSequenceModel::FlatRow* pRow = GetRowOfLane(e.m_iLane); pRow != nullptr && pRow->IsClipLane())
    {
      menu.AddAction("Paste Clip Here", MenuId::PasteClipItem).m_bEnabled = pDoc->CanPasteClip() && !m_pModel->GetNode(pRow->m_iNode).m_bLocked;
    }

    menu.AddSeparator();
    menu.AddAction("Add Marker Here...", MenuId::AddMarker).m_sIcon = IconPath(Icon::Bookmark);

    // the part of the sequence Play runs and Loop repeats
    menu.AddSeparator();
    menu.AddAction("Start Playback Range Here", MenuId::RangeStartHere);
    menu.AddAction("End Playback Range Here", MenuId::RangeEndHere);
    menu.AddAction("Clear Playback Range", MenuId::ClearRange).m_bEnabled = pDoc->HasPlaybackRange();
  }

  // the clip lane under the pointer, selected so a pasted clip lands on it
  if (const plSequenceModel::FlatRow* pRow = GetRowOfLane(e.m_iLane); pRow != nullptr && pRow->IsClipLane() && e.m_Target == Target::Empty)
  {
    const plSequenceModel::FlatRow row = *pRow;
    SelectRow(row);
  }

  const plUInt64 uiTarget = e.m_uiId;
  const plInt64 iTick = SnapTick(ToTicks(e.m_fTime));
  m_pView->ShowContextMenu(e.m_vPosition, std::move(menu), [this, uiTarget, iTick](plUInt32 uiId)
    {
    ClipRef clip;
    plUuid markerGuid;
    plDynamicArray<KeyRef> keys;

    switch (uiId)
    {
      case MenuId::RenameEvent:
        GetSelectedKeyRefs(keys);
        if (keys.GetCount() == 1)
          RenameEvent(keys[0]);
        break;
      case MenuId::EaseAuto:
        SetSelectedKeyTangents(plCurveTangentMode::Auto, plCurveTangentMode::Auto);
        break;
      case MenuId::EaseLinear:
        SetSelectedKeyTangents(plCurveTangentMode::Linear, plCurveTangentMode::Linear);
        break;
      case MenuId::EaseIn:
        SetSelectedKeyTangents(plCurveTangentMode::Linear, plCurveTangentMode::Auto);
        break;
      case MenuId::EaseOut:
        SetSelectedKeyTangents(plCurveTangentMode::Auto, plCurveTangentMode::Linear);
        break;
      case MenuId::EaseInOut:
        SetSelectedKeyTangents(plCurveTangentMode::Bezier, plCurveTangentMode::Bezier);
        break;
      case MenuId::DeleteKeys:
        DeleteSelectedKeys();
        break;
      case MenuId::CopyKeys:
        CopySelectedKeys();
        break;
      case MenuId::FitToTrigger:
        if (m_Clips.TryGetValue(uiTarget, clip))
          FitClipToTrigger(clip.m_Guid);
        break;
      case MenuId::DeleteClip:
      case MenuId::DeleteCut:
        if (m_Clips.TryGetValue(uiTarget, clip))
          RemoveObject(clip.m_bCut ? "Delete Camera Cut" : "Delete Clip", clip.m_Guid);
        break;
      case MenuId::DeleteMarker:
        if (m_Markers.TryGetValue(uiTarget, markerGuid))
          RemoveObject("Delete Marker", markerGuid);
        break;
      case MenuId::RenameMarkerItem:
        if (m_Markers.TryGetValue(uiTarget, markerGuid))
          RenameMarker(markerGuid);
        break;
      case MenuId::PasteKeys:
        PasteKeysAtPlayhead();
        break;
      case MenuId::SelectAll:
        SelectAllKeys();
        break;
      case MenuId::AddMarker:
        AddMarkerAt(iTick);
        break;
      case MenuId::SplitClip:
        SplitSelectedClip();
        break;
      case MenuId::DuplicateClip:
        DuplicateSelectedClip();
        break;
      case MenuId::RippleDeleteClip:
        RippleDeleteSelectedClip();
        break;
      case MenuId::MuteClip:
        ToggleSelectedClipMute();
        break;
      case MenuId::CopyClipItem:
        CopySelectedClip();
        break;
      case MenuId::PasteClipItem:
        PasteClipAt(iTick);
        break;
      case MenuId::RangeStartHere:
        SetRangeEdge(true, iTick);
        break;
      case MenuId::RangeEndHere:
        SetRangeEdge(false, iTick);
        break;
      case MenuId::ClearRange:
        GetDocument()->SetPlaybackRange(0, 0);
        break;
      default:
        if (uiId >= MenuId::TransitionLength && m_Clips.TryGetValue(uiTarget, clip) && clip.m_bCut)
          EditCutTransition(clip.m_Guid, uiId);
        break;
    } });
}

void plSequenceTrackView::BuildCutTransitionMenu(plEditorUiMenu& ref_menu, const plUuid& cutGuid) const
{
  const plSequenceAssetDocument* pDoc = GetDocument();
  const plDocumentObject* pCutObj = pDoc->GetObjectManager()->GetObject(cutGuid);
  if (pCutObj == nullptr)
    return;

  const plIReflectedTypeAccessor& acc = pCutObj->GetTypeAccessor();
  const plUInt32 uiType = plMath::Min<plUInt32>(acc.GetValue("Transition").ConvertTo<plUInt32>(), PL_ARRAY_SIZE(s_szTransitionNames) - 1);
  const plUInt32 uiDirection = plMath::Min<plUInt32>(acc.GetValue("TransitionDirection").ConvertTo<plUInt32>(), PL_ARRAY_SIZE(s_szTransitionDirections) - 1);
  const plUInt32 uiEase = plMath::Min<plUInt32>(acc.GetValue("TransitionEase").ConvertTo<plUInt32>(), PL_ARRAY_SIZE(s_szTransitionEases) - 1);
  const plInt64 iStart = acc.GetValue("StartTick").ConvertTo<plInt64>();

  // The earliest cut comes from the gameplay camera, which the lane's own blend in covers.
  bool bFirst = true;
  const plDocumentObject* pPropObj = const_cast<plSequenceAssetDocument*>(pDoc)->GetPropertyObject();
  for (plInt32 c = 0; c < pPropObj->GetTypeAccessor().GetCount("CameraCuts"); ++c)
  {
    const plVariant guid = pPropObj->GetTypeAccessor().GetValue("CameraCuts", c);
    const plDocumentObject* pOther = guid.IsA<plUuid>() ? pDoc->GetObjectManager()->GetObject(guid.Get<plUuid>()) : nullptr;
    if (pOther != nullptr && pOther != pCutObj && pOther->GetTypeAccessor().GetValue("StartTick").ConvertTo<plInt64>() < iStart)
      bFirst = false;
  }

  plStringBuilder sLabel;
  sLabel.SetFormat("Transition: {}", s_szTransitionNames[uiType]);
  auto& transition = ref_menu.AddSubmenu(sLabel);
  transition.m_sIcon = plEditorUi::IconPath(plEditorUi::Icon::Camera);

  if (bFirst)
  {
    auto& item = transition.m_Children.ExpandAndGetRef();
    item.m_sLabel = "The first cut blends in from gameplay";
    item.m_bEnabled = false;
    item.m_sTooltip = "Set that on the Camera Cuts row: Blend In from Gameplay.";
    return;
  }

  auto addItem = [](plEditorUiMenuItem& ref_parent, plStringView sText, plUInt32 uiId, bool bChecked) -> plEditorUiMenuItem&
  {
    auto& item = ref_parent.m_Children.ExpandAndGetRef();
    item.m_sLabel = sText;
    item.m_uiId = uiId;
    item.m_bCheckable = true;
    item.m_bChecked = bChecked;
    return item;
  };

  for (plUInt32 t = 0; t < PL_ARRAY_SIZE(s_szTransitionNames); ++t)
    addItem(transition, s_szTransitionNames[t], MenuId::TransitionType + t, t == uiType);

  if (uiType == plSequenceTransitionType::Cut)
    return;

  transition.m_Children.ExpandAndGetRef().m_Type = plEditorUiMenuItem::Type::Separator;

  sLabel.SetFormat("Length: {}s...", plArgF(ToSeconds(acc.GetValue("TransitionTicks").ConvertTo<plInt64>()), 2));
  addItem(transition, sLabel, MenuId::TransitionLength, false).m_bCheckable = false;

  auto& ease = transition.m_Children.ExpandAndGetRef();
  ease.m_Type = plEditorUiMenuItem::Type::Submenu;
  ease.m_sLabel = plStringBuilder("Ease: ", s_szTransitionEases[uiEase]);
  for (plUInt32 i = 0; i < PL_ARRAY_SIZE(s_szTransitionEases); ++i)
    addItem(ease, s_szTransitionEases[i], MenuId::TransitionEase + i, i == uiEase);

  if (uiType == plSequenceTransitionType::Wipe || uiType == plSequenceTransitionType::Push)
  {
    auto& direction = transition.m_Children.ExpandAndGetRef();
    direction.m_Type = plEditorUiMenuItem::Type::Submenu;
    direction.m_sLabel = plStringBuilder("Direction: ", s_szTransitionDirections[uiDirection]);
    for (plUInt32 d = 0; d < PL_ARRAY_SIZE(s_szTransitionDirections); ++d)
      addItem(direction, s_szTransitionDirections[d], MenuId::TransitionDirection + d, d == uiDirection);
  }

  if (uiType == plSequenceTransitionType::Wipe)
  {
    sLabel.SetFormat("Soft Edge: {}%...", plArgF(acc.GetValue("TransitionSoftness").ConvertTo<double>() * 100.0, 0));
    addItem(transition, sLabel, MenuId::TransitionSoftness, false).m_bCheckable = false;
  }

  if (uiType == plSequenceTransitionType::DipToColor)
    addItem(transition, "Colour...", MenuId::TransitionColor, false).m_bCheckable = false;
}

void plSequenceTrackView::EditCutTransition(const plUuid& cutGuid, plUInt32 uiId)
{
  plSequenceAssetDocument* pDoc = GetDocument();
  const plDocumentObject* pCutObj = pDoc->GetObjectManager()->GetObject(cutGuid);
  if (pCutObj == nullptr || pDoc->IsLocked(cutGuid))
    return;

  const plIReflectedTypeAccessor& acc = pCutObj->GetTypeAccessor();

  plSetObjectPropertyCommand cmd;
  cmd.m_Object = cutGuid;
  bool bOk = true;

  if (uiId >= MenuId::TransitionEase)
  {
    cmd.m_sProperty = "TransitionEase";
    cmd.m_NewValue = static_cast<plInt64>(uiId - MenuId::TransitionEase);
  }
  else if (uiId >= MenuId::TransitionDirection)
  {
    cmd.m_sProperty = "TransitionDirection";
    cmd.m_NewValue = static_cast<plInt64>(uiId - MenuId::TransitionDirection);
  }
  else if (uiId >= MenuId::TransitionType)
  {
    cmd.m_sProperty = "Transition";
    cmd.m_NewValue = static_cast<plInt64>(uiId - MenuId::TransitionType);
  }
  else if (uiId == MenuId::TransitionLength)
  {
    const double fSeconds = plEnginePrompt::GetDouble("Transition Length", "Seconds the transition into this cut takes:",
      ToSeconds(acc.GetValue("TransitionTicks").ConvertTo<plInt64>()), 0.01, 30.0, 2, &bOk);
    cmd.m_sProperty = "TransitionTicks";
    cmd.m_NewValue = static_cast<plUInt64>(plMath::Max<plInt64>(1, ToTicks(fSeconds)));
  }
  else if (uiId == MenuId::TransitionSoftness)
  {
    const double fPercent = plEnginePrompt::GetDouble("Soft Edge", "Width of the wipe's soft edge, as a percentage of the screen:",
      acc.GetValue("TransitionSoftness").ConvertTo<double>() * 100.0, 0.0, 100.0, 0, &bOk);
    cmd.m_sProperty = "TransitionSoftness";
    cmd.m_NewValue = static_cast<float>(fPercent / 100.0);
  }
  else if (uiId == MenuId::TransitionColor)
  {
    plColor color = acc.GetValue("TransitionColor").ConvertTo<plColor>();
    bOk = plEngineColorDialog::PickColor(color, false, false, "Dip Colour");
    cmd.m_sProperty = "TransitionColor";
    cmd.m_NewValue = color;
  }
  else
  {
    return;
  }

  if (!bOk)
    return;

  plCommandHistory* pHistory = pDoc->GetCommandHistory();
  pHistory->StartTransaction("Edit Cut Transition");
  if (pHistory->AddCommand(cmd).Failed())
    pHistory->CancelTransaction();
  else
    pHistory->FinishTransaction();

  Refresh();
}

//////////////////////////////////////////////////////////////////////////
// Clips, the playback range and key navigation

bool plSequenceTrackView::GetSelectedClip(ClipRef& out_clip) const
{
  // camera cuts are shots, not clips: they split by adding a cut
  return m_Clips.TryGetValue(m_pView->GetSelectedClip(), out_clip) && !out_clip.m_bCut && !GetDocument()->IsLocked(out_clip.m_Guid);
}

void plSequenceTrackView::SplitSelectedClip()
{
  ClipRef clip;
  if (!GetSelectedClip(clip))
    return;

  plSequenceAssetDocument* pDoc = GetDocument();
  const plUuid newGuid = pDoc->SplitClip(clip.m_Guid, pDoc->GetScrubberPosition());
  if (!newGuid.IsValid())
    return;

  // the second half is selected, so splitting again further along needs no click
  Refresh();
  m_pView->SetSelectedClip(IdOf(newGuid));
  pDoc->GetSelectionManager()->SetSelection(pDoc->GetObjectManager()->GetObject(newGuid));
}

void plSequenceTrackView::DuplicateSelectedClip()
{
  ClipRef clip;
  if (!GetSelectedClip(clip))
    return;

  plSequenceAssetDocument* pDoc = GetDocument();
  const plUuid newGuid = pDoc->DuplicateClip(clip.m_Guid);
  if (!newGuid.IsValid())
    return;

  Refresh();
  m_pView->SetSelectedClip(IdOf(newGuid));
  pDoc->GetSelectionManager()->SetSelection(pDoc->GetObjectManager()->GetObject(newGuid));
}

void plSequenceTrackView::RippleDeleteSelectedClip()
{
  ClipRef clip;
  if (!GetSelectedClip(clip))
    return;

  GetDocument()->RippleDeleteClip(clip.m_Guid);
  m_pView->ClearSelection();
  Refresh();
}

void plSequenceTrackView::ToggleSelectedClipMute()
{
  ClipRef clip;
  if (!GetSelectedClip(clip))
    return;

  plSequenceAssetDocument* pDoc = GetDocument();
  pDoc->SetRowFlag(clip.m_Guid, "Muted", !pDoc->GetRowFlag(clip.m_Guid, "Muted"));
}

void plSequenceTrackView::CopySelectedClip()
{
  ClipRef clip;
  if (!m_Clips.TryGetValue(m_pView->GetSelectedClip(), clip) || clip.m_bCut)
    return;

  plSequenceAssetDocument* pDoc = GetDocument();
  const plDocumentObject* pClipObj = pDoc->GetObjectManager()->GetObject(clip.m_Guid);
  if (pClipObj == nullptr || pClipObj->GetParent() == nullptr)
    return;

  pDoc->CopyClip(clip.m_Guid);
  m_ClipCopyOwner = pClipObj->GetParent()->GetGuid();
  m_bClipCopiedLast = true;
}

void plSequenceTrackView::PasteClipAt(plInt64 iTick)
{
  plSequenceAssetDocument* pDoc = GetDocument();
  if (!pDoc->CanPasteClip())
    return;

  // the selected clip lane's owner, else where the clip came from
  plUuid ownerGuid = m_ClipCopyOwner;
  if (const plSequenceModel::FlatRow* pRow = GetSelectedRow(); pRow != nullptr && pRow->IsClipLane())
    ownerGuid = pRow->m_ObjectGuid;

  if (pDoc->GetObjectManager()->GetObject(ownerGuid) == nullptr || pDoc->IsLocked(ownerGuid))
    return;

  const plUuid newGuid = pDoc->PasteClip(ownerGuid, static_cast<plUInt64>(plMath::Max<plInt64>(0, iTick)));
  if (!newGuid.IsValid())
  {
    plEditorUiServices::ShowAllDocumentsTemporaryStatusBarMessage(plFmt("That clip acts on an object, so it can only be pasted onto a binding."), plTime::MakeFromSeconds(4));
    return;
  }

  Refresh();
  m_pView->SetSelectedClip(IdOf(newGuid));
  pDoc->GetSelectionManager()->SetSelection(pDoc->GetObjectManager()->GetObject(newGuid));
}

void plSequenceTrackView::JumpToNeighbourKey(bool bForward)
{
  plSequenceAssetDocument* pDoc = GetDocument();

  // a selected track or vector row narrows the search to its own keys
  plHybridArray<plUuid, 4> tracks;
  if (const plSequenceModel::FlatRow* pRow = GetSelectedRow())
  {
    if (pRow->m_Kind == plSequenceModel::RowKind::VectorGroup)
      tracks = pRow->m_AxisTracks;
    else if (pRow->m_Kind == plSequenceModel::RowKind::Track)
      tracks.PushBack(pRow->m_ObjectGuid);
  }

  plUInt64 uiTick = 0;
  if (pDoc->FindNeighbourTick(pDoc->GetScrubberPosition(), bForward, tracks, uiTick) && m_OnScrubRequested)
    m_OnScrubRequested(plMath::Min(uiTick, pDoc->GetDurationTicks()));
}

void plSequenceTrackView::SetRangeEdge(bool bStart, plInt64 iTick)
{
  plSequenceAssetDocument* pDoc = GetDocument();
  const plUInt64 uiTick = static_cast<plUInt64>(plMath::Clamp<plInt64>(iTick, 0, static_cast<plInt64>(pDoc->GetDurationTicks())));
  const plSequenceData* pData = pDoc->GetProperties();

  // An end at or before the start is no range, so setting one edge past the other drops the other.
  if (bStart)
    pDoc->SetPlaybackRange(uiTick, pData->m_uiRangeEndTicks > uiTick ? pData->m_uiRangeEndTicks : 0);
  else
    pDoc->SetPlaybackRange(pData->m_uiRangeStartTicks < uiTick ? pData->m_uiRangeStartTicks : 0, uiTick);
}

void plSequenceTrackView::OnKeyPress(const plEditorUiKeyEvent& key)
{
  using Key = plEditorUiKeyEvent::Key;
  const bool bCtrl = key.m_uiModifiers == plEditorUiPointerEvent::Control;

  const bool bPlain = key.m_uiModifiers == 0;
  const bool bShift = key.m_uiModifiers == plEditorUiPointerEvent::Shift;
  const bool bCharacter = key.m_Key == Key::Character;
  const plUInt32 uiLower = bCharacter ? plStringUtils::ToLowerChar(key.m_uiCharacter) : 0;
  const bool bClipSelected = m_pView->GetSelectedClip() != 0;

  if (bCtrl && uiLower == 'c')
  {
    // whichever is selected is what gets copied, and what Ctrl+V then pastes
    if (bClipSelected)
    {
      CopySelectedClip();
    }
    else
    {
      CopySelectedKeys();
      m_bClipCopiedLast = false;
    }
  }
  else if (bCtrl && uiLower == 'v')
  {
    if (m_bClipCopiedLast)
      PasteClipAt(SnapTick(static_cast<plInt64>(GetDocument()->GetScrubberPosition())));
    else
      PasteKeysAtPlayhead();
  }
  else if (bCtrl && uiLower == 'a')
    SelectAllKeys();
  else if (bCtrl && uiLower == 'd' && bClipSelected)
    DuplicateSelectedClip();
  else if (bPlain && uiLower == 's' && bClipSelected)
    SplitSelectedClip();
  else if (bPlain && uiLower == 'm' && bClipSelected)
    ToggleSelectedClipMute();
  else if (bPlain && uiLower == 'c')
    ToggleCurvesOfSelectedRows();
  else if (bShift && uiLower == 's')
    ToggleSelectedRowsFlag("Solo");
  else if (bShift && uiLower == 'i')
  {
    if (IsIsolating())
      ShowAllRows();
    else
      IsolateSelectedRows();
  }
  else if (bPlain && uiLower == 'i')
    SetRangeEdge(true, static_cast<plInt64>(GetDocument()->GetScrubberPosition()));
  else if (bPlain && uiLower == 'o')
    SetRangeEdge(false, static_cast<plInt64>(GetDocument()->GetScrubberPosition()));
  else if (bPlain && (key.m_Key == Key::PageUp || key.m_Key == Key::PageDown))
    JumpToNeighbourKey(key.m_Key == Key::PageDown);
  else if ((key.m_Key == Key::Left || key.m_Key == Key::Right) && key.m_uiModifiers == 0 && !m_pView->GetSelectedKeys().IsEmpty())
  {
    // nudge the whole selection by a frame, which is how a beat gets fixed without a mouse
    const plInt64 iStep = plMath::Max<plInt64>(1, static_cast<plInt64>(GetDocument()->GetTicksPerFrame()));
    MoveSelectedKeys(key.m_Key == Key::Left ? -iStep : iStep);
  }
  else if (key.m_Key == Key::Delete && key.m_uiModifiers == 0 && m_bHeadFocus && m_OnRowDeleteRequested)
    m_OnRowDeleteRequested();
  else
    return;

  key.m_bHandled = true;
}

//////////////////////////////////////////////////////////////////////////
// Edits

void plSequenceTrackView::GetSelectedKeyRefs(plDynamicArray<KeyRef>& out_keys) const
{
  out_keys.Clear();
  for (plUInt64 uiKey : m_pView->GetSelectedKeys())
  {
    const KeyRef* pKey = nullptr;
    if (m_Keys.TryGetValue(uiKey, pKey))
      out_keys.PushBack(*pKey);
  }
}

void plSequenceTrackView::SelectKeyIds(plArrayPtr<const plUInt64> keys)
{
  Refresh();
  m_pView->SetSelectedKeys(keys);
}

void plSequenceTrackView::SelectAllKeys()
{
  plDynamicArray<plUInt64> keys;
  for (auto it = m_Keys.GetIterator(); it.IsValid(); ++it)
    keys.PushBack(it.Key());

  m_pView->SetSelectedKeys(keys);
}

void plSequenceTrackView::MoveKeyTo(KeyRef& ref_key, plInt64 iTo, plCommandHistory* pHistory)
{
  if (ref_key.m_iTick == iTo)
    return;

  plSequenceAssetDocument* pDoc = GetDocument();

  if (IsColorTrack(ref_key.m_TrackGuid))
  {
    pDoc->MoveColorKey(ref_key.m_TrackGuid, ref_key.m_iTick, iTo);
  }
  else if (!ref_key.m_AxisTracks.IsEmpty())
  {
    pDoc->MoveVectorKey(ref_key.m_AxisTracks, ref_key.m_iTick, iTo);
  }
  else
  {
    plSetObjectPropertyCommand cmd;
    cmd.m_Object = ref_key.m_CpGuid;
    cmd.m_sProperty = "Tick";
    cmd.m_NewValue = iTo;
    pHistory->AddCommand(cmd).AssertSuccess();
  }

  ref_key.m_iTick = iTo;
}

void plSequenceTrackView::MoveSelectedKeys(plInt64 iDeltaTicks)
{
  plDynamicArray<KeyRef> keys;
  GetSelectedKeyRefs(keys);
  if (iDeltaTicks == 0 || keys.IsEmpty())
    return;

  // the selection stays on the moved keys: colour and vector keys get new identities when they move
  const plDynamicArray<plUInt64> selection = m_pView->GetSelectedKeys();

  plCommandHistory* pHistory = GetDocument()->GetCommandHistory();
  pHistory->StartTransaction("Move Keys");

  for (KeyRef& key : keys)
    MoveKeyTo(key, plMath::Max<plInt64>(0, key.m_iTick + iDeltaTicks), pHistory);

  pHistory->FinishTransaction();

  Refresh();
  m_pView->SetSelectedKeys(selection);
}

void plSequenceTrackView::ScaleSelectedKeys(plInt64 iPivotTick, double fFactor)
{
  plDynamicArray<KeyRef> keys;
  GetSelectedKeyRefs(keys);
  if (keys.GetCount() < 2 || fFactor <= 0.0)
    return;

  plCommandHistory* pHistory = GetDocument()->GetCommandHistory();
  pHistory->StartTransaction("Retime Keys");

  // Moved outward-first so two keys never briefly land on the same tick: a colour or vector key is
  // found by tick, and a collision mid-batch would make the second one retarget the first.
  const bool bGrowing = fFactor > 1.0;
  keys.Sort([&](const KeyRef& a, const KeyRef& b) -> bool
    {
    const plInt64 iDistA = plMath::Abs(a.m_iTick - iPivotTick);
    const plInt64 iDistB = plMath::Abs(b.m_iTick - iPivotTick);
    return bGrowing ? (iDistA > iDistB) : (iDistA < iDistB); });

  for (KeyRef& key : keys)
  {
    const plInt64 iTo = plMath::Max<plInt64>(0, iPivotTick + static_cast<plInt64>(plMath::Round(static_cast<double>(key.m_iTick - iPivotTick) * fFactor)));
    MoveKeyTo(key, SnapTick(iTo), pHistory);
  }

  pHistory->FinishTransaction();
}

void plSequenceTrackView::SetSelectedKeyTangents(plInt64 iLeftMode, plInt64 iRightMode)
{
  plDynamicArray<KeyRef> keys;
  GetSelectedKeyRefs(keys);
  if (keys.IsEmpty())
    return;

  plSequenceAssetDocument* pDoc = GetDocument();
  plCommandHistory* pHistory = pDoc->GetCommandHistory();
  pHistory->StartTransaction("Set Key Tangents");

  for (const KeyRef& key : keys)
  {
    // Only curve control points have tangents - colour stops and events do not.
    const plDocumentObject* pCpObj = pDoc->GetObjectManager()->GetObject(key.m_CpGuid);
    if (pCpObj == nullptr || pCpObj->GetType() != plGetStaticRTTI<plCurveControlPointData>())
      continue;

    plSetObjectPropertyCommand cmd;
    cmd.m_Object = key.m_CpGuid;

    cmd.m_sProperty = "LeftTangentMode";
    cmd.m_NewValue = iLeftMode;
    pHistory->AddCommand(cmd).AssertSuccess();

    cmd.m_sProperty = "RightTangentMode";
    cmd.m_NewValue = iRightMode;
    pHistory->AddCommand(cmd).AssertSuccess();
  }

  pHistory->FinishTransaction();
}

void plSequenceTrackView::DeleteSelectedKeys()
{
  plDynamicArray<KeyRef> keys;
  GetSelectedKeyRefs(keys);
  if (keys.IsEmpty())
    return;

  plSequenceAssetDocument* pDoc = GetDocument();
  plCommandHistory* pHistory = pDoc->GetCommandHistory();
  pHistory->StartTransaction("Delete Keys");

  for (const KeyRef& key : keys)
  {
    if (IsColorTrack(key.m_TrackGuid))
    {
      pDoc->RemoveColorKey(key.m_TrackGuid, key.m_iTick);
    }
    else if (!key.m_AxisTracks.IsEmpty())
    {
      pDoc->RemoveVectorKey(key.m_AxisTracks, key.m_iTick);
    }
    else
    {
      plRemoveObjectCommand cmd;
      cmd.m_Object = key.m_CpGuid;
      pHistory->AddCommand(cmd).AssertSuccess();
    }
  }

  pHistory->FinishTransaction();
  m_pView->ClearSelection();
}

void plSequenceTrackView::CopySelectedKeys()
{
  plDynamicArray<KeyRef> keys;
  GetSelectedKeyRefs(keys);

  m_Clipboard.Clear();
  if (keys.IsEmpty())
    return;

  // Offsets are relative to the earliest key, so a paste keeps the shape of what was copied.
  plInt64 iEarliest = plMath::MaxValue<plInt64>();
  for (const KeyRef& key : keys)
    iEarliest = plMath::Min(iEarliest, key.m_iTick);

  for (const KeyRef& key : keys)
  {
    const plDocumentObject* pCpObj = GetDocument()->GetObjectManager()->GetObject(key.m_CpGuid);
    if (pCpObj == nullptr)
      continue;

    CopiedKey& copied = m_Clipboard.ExpandAndGetRef();
    copied.m_TrackGuid = key.m_TrackGuid;
    copied.m_iOffsetTicks = key.m_iTick - iEarliest;

    const plVariant event = pCpObj->GetTypeAccessor().GetValue("Event");
    if (event.IsA<plString>())
    {
      copied.m_bIsEvent = true;
      copied.m_sEvent = event.Get<plString>();
    }
    else
    {
      copied.m_fValue = pCpObj->GetTypeAccessor().GetValue("Value").ConvertTo<double>();
    }
  }
}

void plSequenceTrackView::PasteKeysAtPlayhead()
{
  if (m_Clipboard.IsEmpty())
    return;

  plSequenceAssetDocument* pDoc = GetDocument();
  const plInt64 iBase = SnapTick(static_cast<plInt64>(pDoc->GetScrubberPosition()));

  plCommandHistory* pHistory = pDoc->GetCommandHistory();
  pHistory->StartTransaction("Paste Keys");

  plDynamicArray<plUInt64> pasted;
  for (const CopiedKey& copied : m_Clipboard)
  {
    // The track may have been deleted or locked between copy and paste; that key is dropped.
    if (pDoc->GetObjectManager()->GetObject(copied.m_TrackGuid) == nullptr || pDoc->IsLocked(copied.m_TrackGuid))
      continue;

    const plInt64 iTick = iBase + copied.m_iOffsetTicks;
    const plUuid cpGuid = copied.m_bIsEvent ? pDoc->InsertEventTrackCpAt(copied.m_TrackGuid, iTick, copied.m_sEvent) : pDoc->InsertCurveCpAt(copied.m_TrackGuid, iTick, copied.m_fValue);
    if (cpGuid.IsValid())
      pasted.PushBack(IdOf(cpGuid));
  }

  pHistory->FinishTransaction();
  SelectKeyIds(pasted);
}

void plSequenceTrackView::RemoveObject(const char* szUndoName, const plUuid& guid)
{
  plCommandHistory* pHistory = GetDocument()->GetCommandHistory();
  pHistory->StartTransaction(szUndoName);

  plRemoveObjectCommand cmd;
  cmd.m_Object = guid;
  if (pHistory->AddCommand(cmd).Failed())
  {
    pHistory->CancelTransaction();
    return;
  }

  pHistory->FinishTransaction();

  // a removed marker is not part of the model, so nothing else redraws the ruler
  Refresh();
}

void plSequenceTrackView::AddMarkerAt(plInt64 iTick)
{
  bool bOk = false;
  const plString sName = plEnginePrompt::GetText("Add Marker", "Marker name:", {}, &bOk);
  if (bOk && !sName.IsEmpty())
    GetDocument()->AddMarker(iTick, sName);
}

void plSequenceTrackView::RenameMarker(const plUuid& markerGuid)
{
  const plDocumentObject* pMarkerObj = GetDocument()->GetObjectManager()->GetObject(markerGuid);
  if (pMarkerObj == nullptr)
    return;

  const plString sCurrent = pMarkerObj->GetTypeAccessor().GetValue("Name").ConvertTo<plString>();

  bool bOk = false;
  const plString sName = plEnginePrompt::GetText("Rename Marker", "Marker name:", sCurrent, &bOk);
  if (!bOk || sName.IsEmpty())
    return;

  plCommandHistory* pHistory = GetDocument()->GetCommandHistory();
  pHistory->StartTransaction("Rename Marker");

  plSetObjectPropertyCommand cmd;
  cmd.m_Object = markerGuid;
  cmd.m_sProperty = "Name";
  cmd.m_NewValue = sName;
  pHistory->AddCommand(cmd).AssertSuccess();

  pHistory->FinishTransaction();
}

void plSequenceTrackView::RenameEvent(const KeyRef& key)
{
  const plDocumentObject* pCpObj = GetDocument()->GetObjectManager()->GetObject(key.m_CpGuid);
  if (pCpObj == nullptr)
    return;

  const plString sCurrent = pCpObj->GetTypeAccessor().GetValue("Event").ConvertTo<plString>();

  bool bOk = false;
  const plString sName = plEnginePrompt::GetText("Edit Event", s_szEventPromptLabel, sCurrent, &bOk);
  if (!bOk || sName.IsEmpty())
    return;

  plCommandHistory* pHistory = GetDocument()->GetCommandHistory();
  pHistory->StartTransaction("Rename Event");

  plSetObjectPropertyCommand cmd;
  cmd.m_Object = key.m_CpGuid;
  cmd.m_sProperty = "Event";
  cmd.m_NewValue = sName;
  pHistory->AddCommand(cmd).AssertSuccess();

  pHistory->FinishTransaction();
}

void plSequenceTrackView::FitClipToTrigger(const plUuid& clipGuid)
{
  plSequenceAssetDocument* pDoc = GetDocument();
  const plSequenceClip* pClip = pDoc != nullptr ? pDoc->GetClip(clipGuid) : nullptr;
  if (pClip == nullptr || pDoc->GetObjectManager()->GetObject(clipGuid) == nullptr)
    return;

  // a dialogue line fits its voice line, an audio clip its trigger
  const plString& sTrigger = pClip->m_Kind == plSequenceClipKind::DialogueLine ? pClip->m_sVoice : pClip->m_sPayload;

  const auto* pPeaks = m_Waveforms.GetPeaks(sTrigger);
  if (pPeaks == nullptr || pPeaks->m_fDurationSeconds <= 0.0)
  {
    plEditorUiServices::ShowAllDocumentsTemporaryStatusBarMessage(plFmt("That trigger does not resolve to a decodable sample."), plTime::MakeFromSeconds(4));
    return;
  }

  plCommandHistory* pHistory = pDoc->GetCommandHistory();
  pHistory->StartTransaction(pClip->m_Kind == plSequenceClipKind::DialogueLine ? "Hold Line for Voice" : "Fit Clip to Trigger");

  plSetObjectPropertyCommand cmd;
  cmd.m_Object = clipGuid;
  cmd.m_sProperty = "DurationTicks";
  cmd.m_NewValue = static_cast<plUInt64>(plMath::Max(1.0, pPeaks->m_fDurationSeconds * static_cast<double>(plSequenceTicksPerSecond)));
  pHistory->AddCommand(cmd).AssertSuccess();

  pHistory->FinishTransaction();
}

void plSequenceTrackView::EditColorKey(const plUuid& trackGuid, plInt64 iTick)
{
  const plSequenceTrack* pTrack = GetDocument()->GetTrack(trackGuid);
  if (pTrack == nullptr)
    return;

  plSequenceAssetDocument* pDoc = GetDocument();
  plColor color = pTrack->m_ColorGradient.Evaluate(iTick);

  // Temporary commands so live picking previews on the lane and in the viewport, and cancelling
  // leaves the undo stack exactly as it was.
  pDoc->GetCommandHistory()->BeginTemporaryCommands("Edit Colour Key");

  const bool bAccepted = plEngineColorDialog::PickColor(color, true, true, "Colour Key", [pDoc, trackGuid, iTick](const plColor& current)
    { pDoc->SetColorKey(trackGuid, iTick, current); });

  if (bAccepted)
  {
    pDoc->SetColorKey(trackGuid, iTick, color);
    pDoc->GetCommandHistory()->FinishTemporaryCommands();
  }
  else
  {
    pDoc->GetCommandHistory()->CancelTemporaryCommands();
  }
}

PL_STATICLINK_FILE(EditorPluginSequencer, EditorPluginSequencer_SequenceAsset_SequenceTrackView);
