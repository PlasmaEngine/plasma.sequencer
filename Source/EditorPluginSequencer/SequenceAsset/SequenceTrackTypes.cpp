#include <EditorPluginSequencer/EditorPluginSequencerPCH.h>

#include <EditorPluginSequencer/SequenceAsset/SequenceTrackTypes.h>
#include <EditorUi/Widgets.h>

namespace
{
  plDynamicArray<plSequenceTrackType>& Types()
  {
    static plDynamicArray<plSequenceTrackType> s_Types;

    if (s_Types.IsEmpty())
    {
      using plEditorUi::Icon;
      using plEditorUi::IconPath;

      auto add = [](const char* szName, const char* szDescription, const char* szCategory, plString sIcon, plSequenceTrackFamily family,
                   plSequenceTrackLane lane, plInt32 iClipKind, bool bOnePerOwner)
      {
        plSequenceTrackType& type = s_Types.ExpandAndGetRef();
        type.m_sName = szName;
        type.m_sDescription = szDescription;
        type.m_sColorCategory = szCategory;
        type.m_sIcon = sIcon;
        type.m_Family = family;
        type.m_Lane = lane;
        type.m_iClipKind = iClipKind;
        type.m_bOnePerOwner = bOnePerOwner;
      };

      // sequence tracks first, in the order the outliner pins them to the top
      add("Camera Cuts", "Shots by camera, each with its transition in: cut, camera blend, dissolve, dip, wipe or push. The lane's ends blend with gameplay", "Rendering", IconPath(Icon::Camera),
        plSequenceTrackFamily::Sequence, plSequenceTrackLane::CameraCuts, -1, true);
      add("Dialogue", "Spoken lines with subtitles and an optional voice line", "UI", ":/TypeIcons/SequenceDialogue.svg",
        plSequenceTrackFamily::Both, plSequenceTrackLane::Clips, plSequenceClipKind::DialogueLine, true);
      add("Shots", "Other sequences, played on this sequence's clock", "Scripting", ":/AssetIcons/Sequence.svg",
        plSequenceTrackFamily::Sequence, plSequenceTrackLane::Clips, plSequenceClipKind::SubSequence, true);
      add("Events", "Named keys sent to gameplay scripts", "Gameplay", IconPath(Icon::Event),
        plSequenceTrackFamily::Both, plSequenceTrackLane::Events, -1, true);
      add("Audio", "Audio triggers: music and stingers, or positioned sound on an object", "Audio", IconPath(Icon::Volume),
        plSequenceTrackFamily::Both, plSequenceTrackLane::Clips, plSequenceClipKind::AudioTrigger, true);
      add("Fade", "A curve that fades the screen to a colour: 0 is clear, 1 fully covered", "Rendering", IconPath(Icon::Hidden),
        plSequenceTrackFamily::Sequence, plSequenceTrackLane::Fade, -1, false);
      add("Time Dilation", "A curve that sets the world's speed: 1 is normal, 0.5 half speed", "Utilities", IconPath(Icon::Curve),
        plSequenceTrackFamily::Sequence, plSequenceTrackLane::TimeDilation, -1, true);
      add("Console Variable", "A curve that drives a numeric console variable, restored when the sequence stops", "Scripting", IconPath(Icon::Source),
        plSequenceTrackFamily::Sequence, plSequenceTrackLane::ConsoleVariable, -1, false);

      // object tracks
      add("Transform", "Position, rotation and scale", "Gameplay", IconPath(Icon::Move),
        plSequenceTrackFamily::Object, plSequenceTrackLane::Transform, -1, false);
      add("Property", "A curve on any number property of the object or its children", "XR", ":/AssetIcons/Curve1D.svg",
        plSequenceTrackFamily::Object, plSequenceTrackLane::Property, -1, false);
      add("Colour", "Colour keys on a colour property", "Effects", ":/AssetIcons/ColorGradient.svg",
        plSequenceTrackFamily::Object, plSequenceTrackLane::Color, -1, false);
      add("Animation", "Animation clips played on the object", "Animation", ":/AssetIcons/Animation_Clip.svg",
        plSequenceTrackFamily::Object, plSequenceTrackLane::Clips, plSequenceClipKind::AnimationClip, true);
      add("Activation", "Spans during which the object is active; outside them it is inactive", "Utilities", IconPath(Icon::Visible),
        plSequenceTrackFamily::Object, plSequenceTrackLane::Clips, plSequenceClipKind::Activation, true);
    }

    return s_Types;
  }
} // namespace

const plDynamicArray<plSequenceTrackType>& plSequenceTrackTypes::GetAll()
{
  return Types();
}

void plSequenceTrackTypes::Register(const plSequenceTrackType& type)
{
  Types().PushBack(type);
}

const plSequenceTrackType* plSequenceTrackTypes::FindClipType(plSequenceClipKind::Enum kind)
{
  for (const plSequenceTrackType& type : Types())
  {
    if (type.m_Lane == plSequenceTrackLane::Clips && type.m_iClipKind == static_cast<plInt32>(kind))
      return &type;
  }

  return nullptr;
}

const plSequenceTrackType* plSequenceTrackTypes::FindLaneType(plSequenceTrackLane lane)
{
  for (const plSequenceTrackType& type : Types())
  {
    if (type.m_Lane == lane)
      return &type;
  }

  return nullptr;
}

PL_STATICLINK_FILE(EditorPluginSequencer, EditorPluginSequencer_SequenceAsset_SequenceTrackTypes);
