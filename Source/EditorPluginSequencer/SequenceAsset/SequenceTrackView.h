#pragma once

#include <EditorPluginSequencer/SequenceAsset/SequenceModel.h>
#include <EditorPluginSequencer/SequenceAsset/SequenceThumbnailCache.h>
#include <EditorPluginSequencer/SequenceAsset/SequenceWaveformCache.h>
#include <EditorUi/Runtime.h>
#include <Foundation/Containers/HashTable.h>
#include <Foundation/Containers/Set.h>
#include <Foundation/Types/UniquePtr.h>
#include <GuiFoundation/EngineUi/EngineTrackView.h>

#include <functional>

/// \brief The Sequencer's timeline: drives the editor's shared track view (plEditorUiTrackView) from the sequence model.
///
/// One row per binding, track and lane, with its head on the left (twisty, icon, name, path, add button) and its lane
/// on the right: camera cuts with thumbnails and blends, clips with waveforms, colour tracks as gradient bars, curve
/// keys, events and markers. The view handles picking, dragging, snapping and zoom; every edit it reports lands here
/// as one undo step, through the same document commands as before. Rows, colours, menus and commands are the
/// package's own. The view is a content its owner shows (the Sequencer panel); it must outlive this object.
class plSequenceTrackView
{
public:
  explicit plSequenceTrackView(plEditorUiTrackView& ref_view);
  ~plSequenceTrackView();

  enum class SnapMode
  {
    Frame,     ///< snap to whole display frames (default)
    HalfFrame, ///< snap to half frames, for offsetting against the beat
    Free,      ///< no snapping, tick resolution
  };

  void SetModel(plSequenceModel* pModel);
  void SetSnapMode(SnapMode mode);

  /// The engine view, for the panel's menus and for tests.
  plEditorUiTrackView* GetView() const { return m_pView; }

  /// The selected row - its head is highlighted and the curve dock follows it. nullptr when none is.
  const plSequenceModel::FlatRow* GetSelectedRow() const;

  /// Selects the first row showing an object (a vector group before its first axis, never a clip lane).
  void SelectRowFor(const plUuid& objectGuid);

  /// The selected rows as flat row indices: the row last clicked first, then the ones added with Ctrl or Shift.
  void GetSelectedRows(plDynamicArray<plUInt32>& out_rows) const;

  /// Rebuilds what the view shows from the document.
  void Refresh();

  /// \name Row flags
  /// Mute, solo and lock of any row: a vector group stands for its axes, a folder for its bindings, and a clip or
  /// event lane can be soloed (not muted or locked). Flags are "Muted", "Solo" and "Locked".
  ///@{
  bool GetRowFlag(const plSequenceModel::FlatRow& row, const char* szFlag) const;
  bool CanSetRowFlag(const plSequenceModel::FlatRow& row, const char* szFlag) const;

  /// Sets the flag on every row in one undo step.
  void SetRowsFlag(plArrayPtr<const plUInt32> rows, const char* szFlag, bool bValue);

  /// Flips the flag of the selected rows: on for all of them unless all already have it.
  void ToggleSelectedRowsFlag(const char* szFlag);
  ///@}

  /// \name Isolation
  /// Isolating shows only the selected rows, with their parents for context and their children. It is a view setting,
  /// not saved in the sequence.
  ///@{
  void IsolateSelectedRows();
  void ShowAllRows();
  bool IsIsolating() const { return !m_IsolatedRows.IsEmpty(); }
  void GetIsolationCounts(plUInt32& out_uiIsolated, plUInt32& out_uiTotal) const;

  /// Solos the isolated rows, so what plays matches what is shown.
  void SoloIsolatedRows();

  std::function<void()> m_OnIsolationChanged;
  ///@}

  /// \name Curves in the rows
  /// A curve row shows its track's curve in the lane, with the keys at their values; a vector group shows its axes on
  /// top of each other. Colour tracks keep their gradient bar.
  ///@{
  bool CanShowCurve(const plSequenceModel::FlatRow& row) const;
  bool IsCurveShown(const plSequenceModel::FlatRow& row) const;
  void ToggleCurvesOfSelectedRows();
  void SetAllCurvesShown(bool bShown);
  bool IsAnyCurveShown() const { return !m_CurveRows.IsEmpty(); }
  ///@}

  static constexpr float RowHeight = 24.0f;
  /// A curve row starts this tall; its bottom edge drags it between 60 and 320.
  static constexpr float CurveLaneHeight = 120.0f;
  /// The camera cut lane is taller than a track lane so its preview images are legible.
  static constexpr float CameraLaneHeight = 48.0f;
  /// Clip lanes are taller too: a waveform and a label share the bar.
  static constexpr float ClipLaneHeight = 40.0f;
  static constexpr float HeadWidth = 240.0f;

  /// \name Reports to the owner
  ///@{

  std::function<void(plUInt64 uiTick)> m_OnScrubRequested;

  /// \brief A key was clicked or created. Carries the track and control-point document guids.
  std::function<void(const plUuid& trackGuid, const plUuid& cpGuid)> m_OnKeySelected;

  /// The selected row changed (a head was clicked, or a key selected its track).
  std::function<void()> m_OnRowSelectionChanged;

  /// A row's head was right-clicked (it is selected first), or its add button clicked; vPosition is in view units.
  std::function<void(const plVec2& vPosition)> m_OnRowContextMenuRequested;
  std::function<void(const plVec2& vPosition)> m_OnRowAddRequested;

  /// Del after clicking a head: remove that row's binding or track.
  std::function<void()> m_OnRowDeleteRequested;

  ///@}

private:
  struct KeyRef
  {
    plUuid m_TrackGuid;
    plUuid m_CpGuid;
    plInt64 m_iTick = 0;

    /// Non-empty when the key was picked on a vector group row: every axis it stands for, so moving
    /// and deleting reach all of them and not just the axis that happened to own the identity.
    plHybridArray<plUuid, 4> m_AxisTracks;

    /// A key on a curve row: it moves in value too, and selecting it selects that row. The flat row index.
    plInt32 m_iCurveRow = -1;
    bool m_bTangentsLinked = true;

    bool IsValid() const { return m_CpGuid.IsValid(); }
  };

  /// What tells rows apart across rebuilds: the object, the kind and, for a clip lane, the clip kind.
  struct RowKey
  {
    plUuid m_Guid;
    plSequenceModel::RowKind m_Kind = plSequenceModel::RowKind::Track;
    plUInt8 m_uiClipKind = 0;

    bool operator==(const RowKey& rhs) const { return m_Guid == rhs.m_Guid && m_Kind == rhs.m_Kind && m_uiClipKind == rhs.m_uiClipKind; }
  };

  static RowKey KeyOf(const plSequenceModel::FlatRow& row);

  struct CurveRow
  {
    RowKey m_Row;
    float m_fHeight = CurveLaneHeight;

    bool operator==(const CurveRow& rhs) const { return m_Row == rhs.m_Row; }
  };

  struct ClipRef
  {
    plUuid m_Guid;
    bool m_bCut = false; ///< a camera cut, else a clip
    plInt64 m_iStart = 0;
    plInt64 m_iDuration = 0;
  };

  plSequenceAssetDocument* GetDocument() const { return m_pModel != nullptr ? m_pModel->GetDocument() : nullptr; }

  void OnModelEvent(const plSequenceModelEvent& e);
  void OnViewEvent(const plEngineTrackViewEvent& e);
  void OnSelectionChanged();
  void OnAddKey(const plEngineTrackViewEvent& e);
  void OnMoveCurveKeys(double fDeltaSeconds, double fDeltaValue);
  void OnEditTangent(const plEngineTrackViewEvent& e);
  void OnLaneToggle(const plEngineTrackViewEvent& e);
  void OnLaneResized(const plEngineTrackViewEvent& e);
  void OnKeyActivated(plUInt64 uiKey);
  void OnClipActivated(plUInt64 uiClip);
  void OnContextMenu(const plEngineTrackViewEvent& e);
  void OnKeyPress(const plEditorUiKeyEvent& key);
  void OnEditClip(plUInt64 uiClip, double fStart, double fDuration);
  void OnLaneEvent(const plEngineTrackViewEvent& e);

  // Ticks are the document's unit; the view works in seconds.
  static double ToSeconds(plInt64 iTick) { return static_cast<double>(iTick) / static_cast<double>(plSequenceTicksPerSecond); }
  static plInt64 ToTicks(double fSeconds) { return static_cast<plInt64>(plMath::Round(fSeconds * static_cast<double>(plSequenceTicksPerSecond))); }
  static plUInt64 IdOf(const plUuid& guid);
  plInt64 SnapTick(plInt64 iTick) const;
  double GetSnapStep() const;

  void BuildContent(plEngineTrackContent& out_content);
  void AddLaneContent(plUInt32 uiLane, plUInt32 uiRow, plEngineTrackContent& ref_content);
  void AddBindingSummary(plUInt32 uiLane, plUInt32 uiRow, plEngineTrackContent& ref_content);
  void AddCameraCuts(plUInt32 uiLane, plEngineTrackContent& ref_content);

  /// The Transition submenu of a camera cut: how the picture changes into it, and that transition's settings.
  void BuildCutTransitionMenu(plEditorUiMenu& ref_menu, const plUuid& cutGuid) const;
  void EditCutTransition(const plUuid& cutGuid, plUInt32 uiMenuId);
  void AddClips(plUInt32 uiLane, const plSequenceModel::FlatRow& row, plEngineTrackContent& ref_content);
  void AddEvents(plUInt32 uiLane, const plSequenceModel::FlatRow& row, plEngineTrackContent& ref_content);
  void AddColorKeys(plUInt32 uiLane, const plSequenceModel::FlatRow& row, plEngineTrackContent& ref_content);
  void AddCurveKeys(plUInt32 uiLane, const plSequenceModel::FlatRow& row, plEngineTrackContent& ref_content);

  /// A curve row's keys at their values, with the tangents the runtime evaluates, and the lane's value range.
  void AddCurveLane(plUInt32 uiLane, plUInt32 uiRow, plEngineTrackLane& ref_lane, plEngineTrackContent& ref_content);

  /// The head's M, S, L and C buttons of a row.
  void AddRowToggles(const plSequenceModel::FlatRow& row, plEngineTrackLane& ref_lane) const;
  plString GetThumbnail(double fTime);

  bool IsRowCollapsed(const plSequenceModel::FlatRow& row) const;

  /// While isolating: which flat rows show (the isolated ones, their parents and their children).
  void GetIsolationVisibility(plDynamicArray<bool>& out_visible) const;
  CurveRow* FindCurveRow(const plSequenceModel::FlatRow& row);
  const CurveRow* FindCurveRow(const plSequenceModel::FlatRow& row) const;
  const plSequenceModel::FlatRow* GetRowOfLane(plInt32 iLane) const;

  /// Rows are told apart by object, kind and clip kind: a clip lane shows its owner's object, a vector group its
  /// first axis track.
  bool IsSelected(const plSequenceModel::FlatRow& row) const;
  bool IsPrimarySelected(const plSequenceModel::FlatRow& row) const;
  void SelectRow(const plSequenceModel::FlatRow& row);

  /// Ctrl adds or removes one row; Shift (bRange) adds every shown row up to it.
  void ExtendRowSelection(const plSequenceModel::FlatRow& row, bool bRange);

  /// Iterates the control points of the track in the given flat row. Callback: (cpGuid, tick, value).
  void ForEachKey(const plSequenceModel::FlatRow& row, plDelegate<void(const plUuid&, plInt64, double)> callback) const;
  void ForEachClip(const plSequenceModel::FlatRow& row, plDelegate<void(const plDocumentObject*)> callback) const;

  /// A colour track is keyed on its gradient, so its keys, drag and delete take a different path.
  bool IsColorTrack(const plUuid& trackGuid) const;

  /// Opens the colour picker on the key at a tick, previewing live through temporary commands.
  void EditColorKey(const plUuid& trackGuid, plInt64 iTick);

  /// Watches for an audio clip's trigger being set, so the clip can take the sample's length.
  void DocumentPropertyEventHandler(const plDocumentObjectPropertyEvent& e);

  void GetSelectedKeyRefs(plDynamicArray<KeyRef>& out_keys) const;
  void SelectKeyIds(plArrayPtr<const plUInt64> keys);
  void SelectAllKeys();
  void MoveKeyTo(KeyRef& ref_key, plInt64 iTo, plCommandHistory* pHistory);
  void MoveSelectedKeys(plInt64 iDeltaTicks);

  /// Retime: scales every selected key's distance from the pivot, so a whole beat stretches or
  /// compresses without its internal shape changing.
  void ScaleSelectedKeys(plInt64 iPivotTick, double fFactor);

  /// Ease presets - plCurveTangentMode values applied to both sides of every selected curve key.
  void SetSelectedKeyTangents(plInt64 iLeftMode, plInt64 iRightMode);

  void DeleteSelectedKeys();
  void CopySelectedKeys();
  void PasteKeysAtPlayhead();
  void RemoveObject(const char* szUndoName, const plUuid& guid);
  void AddMarkerAt(plInt64 iTick);
  void RenameMarker(const plUuid& markerGuid);
  void RenameEvent(const KeyRef& key);
  void FitClipToTrigger(const plUuid& clipGuid);

  /// One copied key: which track it came from and how far it sat from the earliest key in the
  /// copy, so a paste lands as a group at the playhead rather than back where it was cut from.
  struct CopiedKey
  {
    plUuid m_TrackGuid;
    plInt64 m_iOffsetTicks = 0;
    double m_fValue = 0.0;
    plString m_sEvent; ///< event keys carry a name instead of a value
    bool m_bIsEvent = false;
  };

  plEditorUiTrackView* m_pView = nullptr;
  plSequenceModel* m_pModel = nullptr;
  plUniquePtr<plSequenceThumbnailCache> m_pThumbnails;
  SnapMode m_SnapMode = SnapMode::Frame;

  /// Peak envelopes behind audio clips. Owned here because it is purely presentational - nothing in
  /// the document or the runtime depends on it.
  mutable plSequenceWaveformCache m_Waveforms;

  // what the view's ids stand for, rebuilt with the content
  plDynamicArray<plUInt32> m_LaneRows; ///< lane -> flat row
  plHashTable<plUInt64, KeyRef> m_Keys;
  plHashTable<plUInt64, ClipRef> m_Clips;
  plHashTable<plUInt64, plUuid> m_Markers;
  plHashTable<plUInt32, plString> m_ThumbnailTextures; ///< thumbnail serial -> texture resource

  plSet<plUuid> m_Collapsed; ///< bindings and vector groups whose rows are folded
  plUuid m_SelectedRow;      ///< the object of the highlighted row
  plSequenceModel::RowKind m_SelectedKind = plSequenceModel::RowKind::Track;
  plUInt8 m_uiSelectedClipKind = 0;
  bool m_bHeadFocus = false; ///< a head was clicked last, so Del removes its row

  plHybridArray<RowKey, 8> m_ExtraSelectedRows; ///< added to the selection with Ctrl or Shift on a head
  plHybridArray<RowKey, 8> m_IsolatedRows;      ///< empty: every row shows
  plHybridArray<CurveRow, 8> m_CurveRows;       ///< rows showing their curve, with their heights

  plHybridArray<CopiedKey, 16> m_Clipboard;

  plEditorUiTimerGroup m_Timers; ///< work that waits until the current transaction is over

  // Clip editing on the selected clip. Each is one undo step and does nothing on a camera cut or a locked row.
  bool GetSelectedClip(ClipRef& out_clip) const;
  void SplitSelectedClip();
  void DuplicateSelectedClip();
  void RippleDeleteSelectedClip();
  void ToggleSelectedClipMute();
  void CopySelectedClip();

  /// Pastes the copied clip at a tick: onto the selected clip lane when it is of the clip's kind, else onto the
  /// binding (or the sequence) the clip was copied from.
  void PasteClipAt(plInt64 iTick);

  /// Moves the playhead to the previous or next key. With a track row selected only its keys count, otherwise every
  /// key, clip edge, cut and marker does.
  void JumpToNeighbourKey(bool bForward);

  /// Sets the start or the end of the playback range, which the ruler shows as the IN and OUT markers.
  void SetRangeEdge(bool bStart, plInt64 iTick);

  plUuid m_ClipCopyOwner;        ///< the binding, or the sequence's own object, the copied clip came from
  bool m_bClipCopiedLast = false; ///< Ctrl+V pastes the clip rather than the copied keys
};
