#pragma once

#include <EditorPluginSequencer/EditorPluginSequencerDLL.h>
#include <Foundation/Containers/DynamicArray.h>
#include <Foundation/Strings/String.h>
#include <SequencerPlugin/Resources/SequenceResource.h>

/// \brief Where a track type can live: on the sequence itself, under a binding, or both.
enum class plSequenceTrackFamily : plUInt8
{
  Sequence = PL_BIT(0), ///< needs nothing in the level: cuts, dialogue, shots, music
  Object = PL_BIT(1),   ///< acts on a bound scene object
  Both = Sequence | Object,
};

/// \brief What a track type's row holds, which decides how the timeline draws and edits it.
enum class plSequenceTrackLane : plUInt8
{
  CameraCuts, ///< the sequence's shot blocks
  Events,     ///< named keys
  Clips,      ///< spans of one plSequenceClipKind
  Transform,  ///< Position, Rotation and Scale vector groups
  Property,   ///< a float curve on a component property
  Color,      ///< colour keys

  // sequence-level curves, see plSequenceGlobalTrackKind
  Fade,            ///< screen fade amount
  TimeDilation,    ///< world clock speed
  ConsoleVariable, ///< a numeric console variable
};

/// \brief One kind of track: its name, where it can live, how its row looks and what it holds.
///
/// Every place that lists or draws track types - the + Track menu, the outliner rows, their colours
/// and icons - reads this list, so a type is described once. Other plugins can add their own.
struct PL_EDITORPLUGINSEQUENCER_DLL plSequenceTrackType
{
  plString m_sName;          ///< "Dialogue"
  plString m_sDescription;   ///< one line for the + Track menu
  plString m_sColorCategory; ///< plColorScheme category the row is tinted with
  plString m_sIcon;          ///< SVG resource path of the row icon
  plSequenceTrackFamily m_Family = plSequenceTrackFamily::Both;
  plSequenceTrackLane m_Lane = plSequenceTrackLane::Clips;
  plInt32 m_iClipKind = -1;  ///< plSequenceClipKind for clip lanes, -1 otherwise
  bool m_bOnePerOwner = true; ///< the sequence or a binding has at most one row of this type

  bool CanLiveOn(plSequenceTrackFamily family) const { return (static_cast<plUInt8>(m_Family) & static_cast<plUInt8>(family)) != 0; }
};

/// \brief The list of track types the Sequencer knows.
class PL_EDITORPLUGINSEQUENCER_DLL plSequenceTrackTypes
{
public:
  /// \brief All registered types, in menu order.
  static const plDynamicArray<plSequenceTrackType>& GetAll();

  /// \brief Adds a type. Types from other plugins appear in the + Track menu after the built-in ones.
  static void Register(const plSequenceTrackType& type);

  /// \brief The type that draws clips of this kind, or nullptr.
  static const plSequenceTrackType* FindClipType(plSequenceClipKind::Enum kind);

  /// \brief The first type with this lane, or nullptr.
  static const plSequenceTrackType* FindLaneType(plSequenceTrackLane lane);
};
