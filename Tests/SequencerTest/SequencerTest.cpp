#include <SequencerTest/SequencerTestPCH.h>

#include <Core/ResourceManager/ResourceManager.h>
#include <Core/World/EventMessageHandlerComponent.h>
#include <Core/World/World.h>
#include <Foundation/Configuration/CVar.h>
#include <Foundation/Configuration/Startup.h>
#include <Foundation/IO/MemoryStream.h>
#include <Foundation/Utilities/CommandLineUtils.h>
#include <RendererCore/Components/CameraComponent.h>
#include <SequencerPlugin/Capture/SequenceCapture.h>
#include <SequencerPlugin/Capture/SequenceRenderQueue.h>
#include <SequencerPlugin/Components/SequencePlayerComponent.h>
#include <SequencerPlugin/Playback/SequenceClipEval.h>
#include <SequencerPlugin/Playback/SequenceTransition.h>
#include <SequencerPlugin/Resources/SequenceResource.h>

#include <cstdio>

// Headless checks for the Sequencer: the compiled format, the time maths of clips, the player component in a world
// without a renderer, the offline render stepper and the render queue's command line.
// Prints one line per check and returns the number of failures.

plCVarFloat cvar_SequencerTestValue("SequencerTest.Value", 3.0f, plCVarFlags::None, "Driven by the console variable track check");

//////////////////////////////////////////////////////////////////////////

/// Records every sequence message that reaches its object.
using plSequencerTestReceiverManager = plComponentManager<class plSequencerTestReceiver, plBlockStorageType::Compact>;

class plSequencerTestReceiver : public plEventMessageHandlerComponent
{
  PL_DECLARE_COMPONENT_TYPE(plSequencerTestReceiver, plEventMessageHandlerComponent, plSequencerTestReceiverManager);

public:
  plSequencerTestReceiver() = default;
  ~plSequencerTestReceiver() = default;

  void OnSequenceEvent(plMsgSequenceEvent& ref_msg)
  {
    plStringBuilder s;
    s.SetFormat("{0}{1}{2}{3}", ref_msg.m_sEvent.GetView(), ref_msg.m_sParameter.IsEmpty() ? "" : ":", ref_msg.m_sParameter, ref_msg.m_bSkipped ? "*" : "");
    m_Events.PushBack(s);
  }

  void OnSequenceFinished(plMsgSequenceFinished& ref_msg) { ++m_uiFinished; }

  void OnSequenceFade(plMsgSequenceFade& ref_msg)
  {
    m_fLastFade = ref_msg.m_fAmount;
    ++m_uiFadeMessages;
  }

  bool Has(const char* szEvent) const
  {
    for (const plString& s : m_Events)
    {
      if (s == szEvent)
        return true;
    }

    return false;
  }

  plUInt32 Count(const char* szEvent) const
  {
    plUInt32 uiCount = 0;
    for (const plString& s : m_Events)
    {
      if (s == szEvent)
        ++uiCount;
    }

    return uiCount;
  }

  plDynamicArray<plString> m_Events;
  plUInt32 m_uiFinished = 0;
  plUInt32 m_uiFadeMessages = 0;
  float m_fLastFade = -1.0f;
};

// clang-format off
PL_BEGIN_COMPONENT_TYPE(plSequencerTestReceiver, 1, plComponentMode::Static)
{
  PL_BEGIN_MESSAGEHANDLERS
  {
    PL_MESSAGE_HANDLER(plMsgSequenceEvent, OnSequenceEvent),
    PL_MESSAGE_HANDLER(plMsgSequenceFinished, OnSequenceFinished),
    PL_MESSAGE_HANDLER(plMsgSequenceFade, OnSequenceFade),
  }
  PL_END_MESSAGEHANDLERS;
}
PL_END_COMPONENT_TYPE;
// clang-format on

//////////////////////////////////////////////////////////////////////////

namespace
{
  plUInt32 s_uiFailures = 0;
  plUInt32 s_uiChecks = 0;
  plUInt32 s_uiResource = 0;

  constexpr plUInt64 Second = plSequenceTicksPerSecond;

  void Check(bool bOk, const char* szWhat, double fValue = 0.0)
  {
    ++s_uiChecks;

    if (!bOk)
      ++s_uiFailures;

    std::printf("%s  %s (%.6f)\n", bOk ? "PASS" : "FAIL", szWhat, fValue);
  }

  bool Near(double a, double b, double fEps = 0.02)
  {
    return plMath::Abs(a - b) <= fEps;
  }

  /// A curve of straight segments through the given (seconds, value) points.
  void MakeCurve(plCurve1D& out_curve, std::initializer_list<plVec2d> points)
  {
    out_curve.Clear();

    for (const plVec2d& p : points)
    {
      plCurve1D::ControlPoint& cp = out_curve.AddControlPoint(p.x);
      cp.m_Position.y = p.y;
      cp.m_TangentModeLeft = plCurveTangentMode::Linear;
      cp.m_TangentModeRight = plCurveTangentMode::Linear;
    }

    out_curve.SortControlPoints();
    out_curve.ApplyTangentModes();
    out_curve.CreateLinearApproximation();
  }

  plSequenceEventDesc MakeEvent(const char* szEvent, plUInt64 uiTick)
  {
    plStringBuilder sName, sParameter;
    bool bFireIfSkipped = false;
    plSequenceEventDesc::ParseEventString(szEvent, sName, sParameter, bFireIfSkipped);

    plSequenceEventDesc e;
    e.m_sName.Assign(sName.GetView());
    e.m_sParameter = sParameter;
    e.m_bFireIfSkipped = bFireIfSkipped;
    e.m_uiTick = uiTick;
    return e;
  }

  plSequenceClipDesc MakeClip(plSequenceClipKind::Enum kind, const char* szPayload, plUInt64 uiStart, plUInt64 uiDuration)
  {
    plSequenceClipDesc clip;
    clip.m_Kind = kind;
    clip.m_sPayload = szPayload;
    clip.m_uiStartTick = uiStart;
    clip.m_uiDurationTicks = uiDuration;
    return clip;
  }

  /// A binding that moves its object along X from 0 to 10 over the first two seconds.
  plSequenceBindingDesc MakeMoverBinding(const char* szName, const char* szPath)
  {
    plSequenceBindingDesc binding;
    binding.m_sName = szName;
    binding.m_sObjectSearchSequence = szPath;

    plSequenceTrackDesc& track = binding.m_Tracks.ExpandAndGetRef();
    track.m_sPropertyPath = "LocalPosition";
    track.m_Target = plPropertyAnimTarget::VectorX;
    MakeCurve(track.m_FloatCurve, {plVec2d(0, 0), plVec2d(2, 10)});

    return binding;
  }

  plSequenceResourceHandle MakeResource(plSequenceResourceDescriptor&& desc, plStringBuilder* out_pId = nullptr)
  {
    plStringBuilder sId;
    sId.SetFormat("SequencerTest_{0}", s_uiResource++);

    if (out_pId != nullptr)
      *out_pId = sId;

    return plResourceManager::CreateResource<plSequenceResource>(sId, std::move(desc));
  }

  struct Scene
  {
    plGameObject* m_pPlayerObject = nullptr;
    plSequencePlayerComponent* m_pPlayer = nullptr;
    plSequencerTestReceiver* m_pReceiver = nullptr;
  };

  plGameObject* AddObject(plWorld& world, const char* szName, plGameObject* pParent = nullptr, const plVec3& vPosition = plVec3::MakeZero())
  {
    plGameObjectDesc desc;
    desc.m_sName.Assign(szName);
    desc.m_bDynamic = true;
    desc.m_LocalPosition = vPosition;

    if (pParent != nullptr)
      desc.m_hParent = pParent->GetHandle();

    plGameObject* pObject = nullptr;
    world.CreateObject(desc, pObject);
    return pObject;
  }

  plSequencerTestReceiver* AddReceiver(plGameObject* pObject)
  {
    plSequencerTestReceiver* pReceiver = nullptr;
    plSequencerTestReceiver::CreateComponent(pObject, pReceiver);
    return pReceiver;
  }

  Scene MakeScene(plWorld& world, const plSequenceResourceHandle& hSequence)
  {
    world.GetClock().SetFixedTimeStep(plTime::MakeFromSeconds(1.0 / 60.0));
    world.SetWorldSimulationEnabled(true);

    Scene scene;
    scene.m_pPlayerObject = AddObject(world, "Cutscene");
    scene.m_pReceiver = AddReceiver(scene.m_pPlayerObject);

    plSequencePlayerComponent::CreateComponent(scene.m_pPlayerObject, scene.m_pPlayer);
    scene.m_pPlayer->SetSequence(hSequence);
    scene.m_pPlayer->m_bDrawFade = false;      // nothing renders here
    scene.m_pPlayer->m_bShowSubtitles = false;

    return scene;
  }

  void Step(plWorld& world, plUInt32 uiFrames)
  {
    for (plUInt32 i = 0; i < uiFrames; ++i)
      world.Update();
  }

  //////////////////////////////////////////////////////////////////////////

  void TestEventStrings()
  {
    plStringBuilder sName, sParameter, sBack;
    bool bFireIfSkipped = false;

    plSequenceEventDesc::ParseEventString("Open", sName, sParameter, bFireIfSkipped);
    Check(sName == "Open" && sParameter.IsEmpty() && !bFireIfSkipped, "event string: a bare name");

    plSequenceEventDesc::ParseEventString("!Give:Sword", sName, sParameter, bFireIfSkipped);
    Check(sName == "Give" && sParameter == "Sword" && bFireIfSkipped, "event string: name, parameter and fire-if-skipped");

    plSequenceEventDesc::MakeEventString("Give", "Sword", true, sBack);
    Check(sBack == "!Give:Sword", "event string: writes back what it parsed");
  }

  void TestResourceRoundTrip()
  {
    plSequenceResourceDescriptor desc;
    desc.m_uiFramesPerSecond = 24;
    desc.m_uiDurationTicks = 7 * Second;
    desc.m_uiGameplayBlendInTicks = 100;
    desc.m_uiGameplayBlendOutTicks = 200;
    desc.m_GameplayBlendCurve = plSequenceBlendCurve::EaseOut;

    plSequenceBindingDesc& binding = desc.m_Bindings.ExpandAndGetRef();
    binding = MakeMoverBinding("Hero", "Hero/Body");
    binding.m_sSpawnPrefab = "{ prefab }";
    binding.m_vSpawnPosition.Set(1, 2, 3);
    binding.m_qSpawnRotation = plQuat::MakeFromAxisAndAngle(plVec3(0, 0, 1), plAngle::MakeFromDegree(90));
    binding.m_Events.PushBack(MakeEvent("!Open:Wide", 480));

    plSequenceClipDesc& anim = binding.m_Clips.ExpandAndGetRef();
    anim = MakeClip(plSequenceClipKind::AnimationClip, "{ walk }", Second, 2 * Second);
    anim.m_fSpeed = 1.5f;
    anim.m_uiBlendInTicks = 240;
    anim.m_uiBlendOutTicks = 120;
    anim.m_uiTrimStartTicks = 60;
    anim.m_bLoop = true;
    anim.m_bHoldLastFrame = true;

    binding.m_Clips.PushBack(MakeClip(plSequenceClipKind::Activation, "", 0, 3 * Second));

    plSequenceClipDesc& line = desc.m_Clips.ExpandAndGetRef();
    line = MakeClip(plSequenceClipKind::DialogueLine, "Line.Key", 2 * Second, Second);
    line.m_sSpeaker = "Ana";
    line.m_sText = "Hello";
    line.m_sVoice = "VO_Hello";

    plSequenceCameraCutDesc& cut = desc.m_CameraCuts.ExpandAndGetRef();
    cut.m_sCameraObjectPath = "CamA";
    cut.m_uiStartTick = 240;
    cut.m_uiBlendInTicks = 48;

    desc.m_Events.PushBack(MakeEvent("Done", 6 * Second));

    plSequenceGlobalTrackDesc& fade = desc.m_GlobalTracks.ExpandAndGetRef();
    fade.m_Kind = plSequenceGlobalTrackKind::Fade;
    fade.m_Color = plColor::White;
    MakeCurve(fade.m_Curve, {plVec2d(0, 1), plVec2d(1, 0)});

    plSequenceGlobalTrackDesc& cvar = desc.m_GlobalTracks.ExpandAndGetRef();
    cvar.m_Kind = plSequenceGlobalTrackKind::ConsoleVariable;
    cvar.m_sName = "Some.CVar";
    MakeCurve(cvar.m_Curve, {plVec2d(0, 2), plVec2d(3, 5)});

    plDefaultMemoryStreamStorage storage;
    plMemoryStreamWriter writer(&storage);
    desc.Save(writer);

    plSequenceResourceDescriptor back;
    plMemoryStreamReader reader(&storage);
    const bool bLoaded = back.Load(reader).Succeeded();

    Check(bLoaded, "format: a saved sequence loads");

    if (!bLoaded || back.m_Bindings.GetCount() != 1 || back.m_Bindings[0].m_Clips.GetCount() != 2 || back.m_GlobalTracks.GetCount() != 2 || back.m_Clips.GetCount() != 1 ||
        back.m_CameraCuts.GetCount() != 1)
    {
      Check(false, "format: bindings, clips, cuts and sequence-level tracks all come back");
      return;
    }

    Check(back.m_uiFramesPerSecond == 24 && back.m_uiDurationTicks == 7 * Second && back.m_uiGameplayBlendInTicks == 100 && back.m_uiGameplayBlendOutTicks == 200 &&
            back.m_GameplayBlendCurve == plSequenceBlendCurve::EaseOut,
      "format: rate, length and gameplay blends");

    const plSequenceBindingDesc& b = back.m_Bindings[0];
    Check(b.m_sName == "Hero" && b.m_sObjectSearchSequence == "Hero/Body" && b.m_Tracks.GetCount() == 1 && b.m_Tracks[0].m_sPropertyPath == "LocalPosition" &&
            b.m_Tracks[0].m_Target == plPropertyAnimTarget::VectorX,
      "format: binding and its track");

    Check(b.m_sSpawnPrefab == "{ prefab }" && b.m_vSpawnPosition.IsEqual(plVec3(1, 2, 3), 0.0001f) && b.m_qSpawnRotation.IsEqualRotation(binding.m_qSpawnRotation, 0.0001f),
      "format: spawnable binding (prefab and spawn transform)");

    const plSequenceClipDesc& a = b.m_Clips[0];
    Check(a.m_Kind == plSequenceClipKind::AnimationClip && a.m_sPayload == "{ walk }" && a.m_uiStartTick == Second && a.m_uiDurationTicks == 2 * Second && a.m_fSpeed == 1.5f &&
            a.m_uiBlendInTicks == 240 && a.m_uiBlendOutTicks == 120 && a.m_uiTrimStartTicks == 60,
      "format: animation clip timing, speed, blends and trim");
    Check(a.m_bLoop && a.m_bHoldLastFrame && !b.m_Clips[1].m_bLoop, "format: loop and hold-last-frame flags");
    Check(b.m_Clips[1].m_Kind == plSequenceClipKind::Activation, "format: activation clip");

    Check(b.m_Events.GetCount() == 1 && b.m_Events[0].m_sName.GetView() == "Open" && b.m_Events[0].m_sParameter == "Wide" && b.m_Events[0].m_bFireIfSkipped &&
            b.m_Events[0].m_uiTick == 480,
      "format: binding event with parameter and fire-if-skipped");

    Check(back.m_Clips[0].m_sSpeaker == "Ana" && back.m_Clips[0].m_sText == "Hello" && back.m_Clips[0].m_sVoice == "VO_Hello", "format: dialogue line");
    Check(back.m_CameraCuts[0].m_sCameraObjectPath == "CamA" && back.m_CameraCuts[0].m_uiStartTick == 240 && back.m_CameraCuts[0].m_uiBlendInTicks == 48, "format: camera cut");

    Check(back.m_GlobalTracks[0].m_Kind == plSequenceGlobalTrackKind::Fade && back.m_GlobalTracks[0].m_Color == plColor::White &&
            back.m_GlobalTracks[1].m_Kind == plSequenceGlobalTrackKind::ConsoleVariable && back.m_GlobalTracks[1].m_sName == "Some.CVar",
      "format: fade and console variable tracks");

    const double fFade = back.m_GlobalTracks[0].m_Curve.Evaluate(0.5);
    const double fMove = b.m_Tracks[0].m_FloatCurve.Evaluate(1.0);
    Check(Near(fFade, 0.5) && Near(fMove, 5.0, 0.05), "format: loaded curves evaluate without further preparation", fFade);
  }

  void TestBlendCurve()
  {
    bool bOk = true;

    for (plUInt32 c = plSequenceBlendCurve::Linear; c <= plSequenceBlendCurve::EaseOut; ++c)
    {
      const auto curve = static_cast<plSequenceBlendCurve::Enum>(c);
      bOk &= Near(plSequenceBlendCurve::Apply(curve, 0.0f), 0.0, 0.0001);
      bOk &= Near(plSequenceBlendCurve::Apply(curve, 1.0f), 1.0, 0.0001);

      float fPrev = 0.0f;
      for (float t = 0.0f; t <= 1.0f; t += 0.05f)
      {
        const float v = plSequenceBlendCurve::Apply(curve, t);
        bOk &= v >= fPrev - 0.0001f;
        fPrev = v;
      }
    }

    Check(bOk, "camera blend curves start at 0, end at 1 and never go back");
  }

  void TestClipEval()
  {
    plHybridArray<plSequenceAnimSample, 4> samples;

    // one clip with a blend in and out
    {
      plSequenceClipDesc clip = MakeClip(plSequenceClipKind::AnimationClip, "A", Second, 4 * Second);
      clip.m_uiBlendInTicks = Second;
      clip.m_uiBlendOutTicks = Second;

      const plSequenceClipDesc* clips[] = {&clip};

      plSequenceClipEval::ComputeAnimationSamples(clips, Second / 2, samples);
      Check(samples.IsEmpty(), "clip: nothing before it starts");

      plSequenceClipEval::ComputeAnimationSamples(clips, Second + Second / 2, samples);
      Check(samples.GetCount() == 1 && Near(samples[0].m_fWeight, 0.5, 0.001) && Near(samples[0].m_fLocalSeconds, 0.5, 0.001), "clip: half way through the blend in", samples.IsEmpty() ? -1.0 : samples[0].m_fWeight);

      plSequenceClipEval::ComputeAnimationSamples(clips, 3 * Second, samples);
      Check(samples.GetCount() == 1 && Near(samples[0].m_fWeight, 1.0, 0.001) && Near(samples[0].m_fLocalSeconds, 2.0, 0.001), "clip: full weight in the middle");

      plSequenceClipEval::ComputeAnimationSamples(clips, 5 * Second - Second / 4, samples);
      Check(samples.GetCount() == 1 && Near(samples[0].m_fWeight, 0.25, 0.001), "clip: a quarter left of the blend out", samples.IsEmpty() ? -1.0 : samples[0].m_fWeight);

      plSequenceClipEval::ComputeAnimationSamples(clips, 5 * Second, samples);
      Check(samples.IsEmpty(), "clip: nothing from its end on");
    }

    // speed and trim
    {
      plSequenceClipDesc clip = MakeClip(plSequenceClipKind::AnimationClip, "A", 0, 4 * Second);
      clip.m_fSpeed = 2.0f;
      clip.m_uiTrimStartTicks = Second / 2;

      const plSequenceClipDesc* clips[] = {&clip};
      plSequenceClipEval::ComputeAnimationSamples(clips, Second, samples);
      Check(samples.GetCount() == 1 && Near(samples[0].m_fLocalSeconds, 2.5, 0.001), "clip: speed scales the time into the animation, trim offsets it", samples.IsEmpty() ? -1.0 : samples[0].m_fLocalSeconds);
    }

    // two overlapping clips cross-fade over the overlap
    {
      plSequenceClipDesc a = MakeClip(plSequenceClipKind::AnimationClip, "A", 0, 2 * Second);
      plSequenceClipDesc b = MakeClip(plSequenceClipKind::AnimationClip, "B", Second, 2 * Second);

      const plSequenceClipDesc* clips[] = {&a, &b};

      plSequenceClipEval::ComputeAnimationSamples(clips, Second + Second / 4, samples);

      float fA = -1.0f;
      float fB = -1.0f;
      for (const plSequenceAnimSample& s : samples)
      {
        (s.m_uiClip == 0 ? fA : fB) = s.m_fWeight;
      }

      Check(samples.GetCount() == 2 && Near(fB, 0.25, 0.001) && Near(fA, 0.75, 0.001), "clip: an overlap is a cross-fade that sums to 1 (incoming weight)", fB);

      plSequenceClipEval::ComputeAnimationSamples(clips, 2 * Second + 1, samples);
      Check(samples.GetCount() == 1 && samples[0].m_uiClip == 1 && Near(samples[0].m_fWeight, 1.0, 0.001), "clip: after the overlap only the later clip plays");
    }

    // hold last frame
    {
      plSequenceClipDesc a = MakeClip(plSequenceClipKind::AnimationClip, "A", 0, Second);
      a.m_bHoldLastFrame = true;
      plSequenceClipDesc b = MakeClip(plSequenceClipKind::AnimationClip, "B", 3 * Second, Second);

      const plSequenceClipDesc* clips[] = {&a, &b};

      plSequenceClipEval::ComputeAnimationSamples(clips, 2 * Second, samples);
      Check(samples.GetCount() == 1 && samples[0].m_uiClip == 0 && Near(samples[0].m_fLocalSeconds, 1.0, 0.001) && Near(samples[0].m_fWeight, 1.0, 0.001), "clip: a held clip stays on its last frame after it ends");

      plSequenceClipEval::ComputeAnimationSamples(clips, 3 * Second + Second / 2, samples);
      Check(samples.GetCount() == 1 && samples[0].m_uiClip == 1, "clip: the hold ends when the next clip starts");

      plSequenceClipEval::ComputeAnimationSamples(clips, 5 * Second, samples);
      Check(samples.GetCount() == 1 && samples[0].m_uiClip == 0, "clip: the hold comes back when no later clip holds");
    }

    // normalized position
    {
      plSequenceClipDesc clip = MakeClip(plSequenceClipKind::AnimationClip, "A", 0, 10 * Second);
      const plTime duration = plTime::MakeFromSeconds(2.0);

      Check(Near(plSequenceClipEval::NormalizedPosition(clip, 1.0, duration), 0.5, 0.0001), "clip: half way through the animation is 0.5");
      Check(Near(plSequenceClipEval::NormalizedPosition(clip, 5.0, duration), 1.0, 0.0001), "clip: past the end clamps to the last frame");

      clip.m_bLoop = true;
      Check(Near(plSequenceClipEval::NormalizedPosition(clip, 5.0, duration), 0.5, 0.0001), "clip: a looping clip wraps");
      Check(plSequenceClipEval::NormalizedPosition(clip, 1.0, plTime::MakeZero()) == 0.0f, "clip: an animation without length samples its first frame");
    }

    // activation
    {
      plSequenceClipDesc on1 = MakeClip(plSequenceClipKind::Activation, "", Second, Second);
      plSequenceClipDesc on2 = MakeClip(plSequenceClipKind::Activation, "", 4 * Second, Second);
      plSequenceClipDesc other = MakeClip(plSequenceClipKind::AudioTrigger, "Boom", 0, Second);

      const plSequenceClipDesc* clips[] = {&on1, &on2, &other};
      const plSequenceClipDesc* noActivation[] = {&other};

      bool bHas = false;
      Check(!plSequenceClipEval::IsActiveAt(clips, 0, bHas) && bHas, "activation: off before the first clip");
      Check(plSequenceClipEval::IsActiveAt(clips, Second, bHas), "activation: on from the clip's first tick");
      Check(!plSequenceClipEval::IsActiveAt(clips, 2 * Second, bHas), "activation: off from the clip's end");
      Check(plSequenceClipEval::IsActiveAt(clips, 4 * Second + 10, bHas), "activation: on again in the second clip");
      Check(!plSequenceClipEval::IsActiveAt(noActivation, 10, bHas) && !bHas, "activation: an object without activation clips is left alone");
    }

    // sub-frame samples
    {
      Check(plSequenceClipEval::SubFrameOffset(80, 0, 4, 0.5f) == 0, "samples: the first sits on the frame's own tick");
      Check(plSequenceClipEval::SubFrameOffset(80, 2, 4, 0.5f) == 20, "samples: spread evenly over the open shutter", (double)plSequenceClipEval::SubFrameOffset(80, 2, 4, 0.5f));
      Check(plSequenceClipEval::SubFrameOffset(80, 3, 4, 1.0f) == 60, "samples: a full shutter spreads over the whole frame");
      Check(plSequenceClipEval::SubFrameOffset(80, 3, 1, 1.0f) == 0, "samples: one sample per frame never moves");
    }
  }

  void TestPlayerTracksAndEvents()
  {
    plSequenceResourceDescriptor desc;
    desc.m_uiDurationTicks = 2 * Second;
    desc.m_Bindings.PushBack(MakeMoverBinding("Door", "Door"));
    desc.m_Bindings[0].m_Events.PushBack(MakeEvent("Open", Second));
    desc.m_Events.PushBack(MakeEvent("Start", 0));
    desc.m_Events.PushBack(MakeEvent("Mid:Half", Second));
    desc.m_Events.PushBack(MakeEvent("!Must", Second + Second / 2));
    desc.m_Events.PushBack(MakeEvent("End", 2 * Second));

    plWorldDesc worldDesc("SequencerPlayerTest");
    plWorld world(worldDesc);
    PL_LOCK(world.GetWriteMarker());

    Scene scene = MakeScene(world, MakeResource(std::move(desc)));
    plGameObject* pDoor = AddObject(world, "Door", scene.m_pPlayerObject);
    plSequencerTestReceiver* pDoorReceiver = AddReceiver(pDoor);

    Step(world, 2);

    scene.m_pPlayer->Play();
    Step(world, 1);
    Check(scene.m_pReceiver->Count("Start") == 1, "player: a key on tick 0 fires on the first frame");

    Step(world, 59); // one second in
    Check(Near(pDoor->GetLocalPosition().x, 5.0, 0.1), "player: a vector track drives the bound object (x after 1 s)", pDoor->GetLocalPosition().x);
    Check(Near(scene.m_pPlayer->GetPlaybackTime().GetSeconds(), 1.0, 0.001), "player: the playhead follows the clock", scene.m_pPlayer->GetPlaybackTime().GetSeconds());

    Step(world, 2);
    Check(scene.m_pReceiver->Count("Mid:Half") == 1, "player: an event key fires once, with its parameter");
    Check(pDoorReceiver->Count("Open") == 1 && !scene.m_pReceiver->Has("Open"), "player: a binding's event goes to the bound object");

    scene.m_pPlayer->Pause();
    const double fPaused = scene.m_pPlayer->GetPlaybackTime().GetSeconds();
    Step(world, 30);
    Check(scene.m_pPlayer->GetPlaybackTime().GetSeconds() == fPaused && !scene.m_pPlayer->IsPlaying(), "player: paused, the playhead stays");

    scene.m_pPlayer->Play();
    Step(world, 70);
    Check(scene.m_pReceiver->Count("End") == 1 && scene.m_pReceiver->m_uiFinished == 1 && !scene.m_pPlayer->IsPlaying(), "player: the last key fires and the sequence reports that it finished");
    Check(scene.m_pReceiver->Count("Start") == 1 && scene.m_pReceiver->Count("Must") == 1, "player: nothing fired twice across the pause");
    Check(Near(pDoor->GetLocalPosition().x, 10.0, 0.05), "player: the track holds its last value at the end", pDoor->GetLocalPosition().x);

    // seeking: only keys marked fire-if-skipped fire, and they say so
    scene.m_pReceiver->m_Events.Clear();
    scene.m_pPlayer->Play();
    Step(world, 1);
    scene.m_pPlayer->SetPlaybackTime(plTime::MakeFromSeconds(1.75));
    Check(scene.m_pReceiver->Has("Must*") && !scene.m_pReceiver->Has("Mid:Half") && !scene.m_pReceiver->Has("Mid:Half*"), "player: a seek fires only the keys marked fire-if-skipped");
    Check(Near(pDoor->GetLocalPosition().x, 8.75, 0.1), "player: a seek applies the tracks at once", pDoor->GetLocalPosition().x);

    scene.m_pPlayer->SetPlaybackTime(plTime::MakeFromSeconds(0.5));
    Check(scene.m_pReceiver->Count("Must*") == 1, "player: seeking backwards fires nothing");

    // skip
    scene.m_pReceiver->m_Events.Clear();
    scene.m_pReceiver->m_uiFinished = 0;
    scene.m_pPlayer->Skip();
    Step(world, 1);
    Check(scene.m_pReceiver->Has("Must*") && scene.m_pReceiver->m_uiFinished == 1, "player: a skip fires the must-fire keys and finishes");

    // loop
    scene.m_pReceiver->m_Events.Clear();
    scene.m_pReceiver->m_uiFinished = 0;
    scene.m_pPlayer->m_bLoop = true;
    scene.m_pPlayer->Play();
    Step(world, 300); // five seconds: two and a half times round
    Check(scene.m_pReceiver->Count("Mid:Half") == 3 && scene.m_pReceiver->Count("Start") == 3 && scene.m_pReceiver->m_uiFinished == 0, "player: looping fires each key once per round (rounds of the mid key)",
      scene.m_pReceiver->Count("Mid:Half"));

    scene.m_pPlayer->Stop();
    Check(scene.m_pPlayer->GetPlaybackTime().IsZero() && !scene.m_pPlayer->IsPlaying(), "player: stop returns to the start");
  }

  void TestRangeReverseSpeed()
  {
    plSequenceResourceDescriptor desc;
    desc.m_uiDurationTicks = 4 * Second;
    desc.m_Bindings.PushBack(MakeMoverBinding("Door", "Door"));
    desc.m_Events.PushBack(MakeEvent("Early", Second / 2));
    desc.m_Events.PushBack(MakeEvent("Inside", Second + Second / 2));
    desc.m_Events.PushBack(MakeEvent("Late", 3 * Second));

    plWorldDesc worldDesc("SequencerRangeTest");
    plWorld world(worldDesc);
    PL_LOCK(world.GetWriteMarker());

    Scene scene = MakeScene(world, MakeResource(std::move(desc)));
    AddObject(world, "Door", scene.m_pPlayerObject);
    Step(world, 2);

    Check(Near(scene.m_pPlayer->GetDuration().GetSeconds(), 4.0, 0.0001), "player: reports the sequence's length", scene.m_pPlayer->GetDuration().GetSeconds());

    scene.m_pPlayer->PlayRange(plTime::MakeFromSeconds(1.0), plTime::MakeFromSeconds(2.0));
    Check(Near(scene.m_pPlayer->GetPlaybackTime().GetSeconds(), 1.0, 0.0001), "range: playback starts at the range's start");

    Step(world, 90);
    Check(scene.m_pReceiver->Count("Inside") == 1 && !scene.m_pReceiver->Has("Early") && !scene.m_pReceiver->Has("Late") && scene.m_pReceiver->m_uiFinished == 1,
      "range: only the keys inside the range fire, and it finishes at the range's end");

    // looping range
    scene.m_pReceiver->m_Events.Clear();
    scene.m_pPlayer->m_bLoop = true;
    scene.m_pPlayer->PlayRange(plTime::MakeFromSeconds(1.0), plTime::MakeFromSeconds(2.0));
    Step(world, 150);
    const double fInLoop = scene.m_pPlayer->GetPlaybackTime().GetSeconds();
    Check(scene.m_pReceiver->Count("Inside") == 3 && fInLoop >= 1.0 && fInLoop <= 2.0, "range: looping repeats the range only (playhead)", fInLoop);
    scene.m_pPlayer->Stop();
    scene.m_pPlayer->m_bLoop = false;
    scene.m_pPlayer->ClearRange();

    // speed
    scene.m_pPlayer->SetSpeed(2.0f);
    scene.m_pPlayer->Play();
    Step(world, 60);
    Check(Near(scene.m_pPlayer->GetPlaybackTime().GetSeconds(), 2.0, 0.001), "speed: 2 plays two seconds per second", scene.m_pPlayer->GetPlaybackTime().GetSeconds());
    scene.m_pPlayer->Stop();

    // reverse
    scene.m_pReceiver->m_uiFinished = 0;
    scene.m_pPlayer->SetSpeed(-1.0f);
    scene.m_pPlayer->Play();
    Step(world, 1);
    const double fStart = scene.m_pPlayer->GetPlaybackTime().GetSeconds();
    Step(world, 59);
    Check(fStart > 3.9 && Near(scene.m_pPlayer->GetPlaybackTime().GetSeconds(), 3.0, 0.001), "reverse: a negative speed starts at the end and runs backwards", scene.m_pPlayer->GetPlaybackTime().GetSeconds());
    Step(world, 200);
    Check(scene.m_pReceiver->m_uiFinished == 1 && !scene.m_pPlayer->IsPlaying(), "reverse: finishes when it reaches the start");
    scene.m_pPlayer->SetSpeed(1.0f);
  }

  void TestActivationAndOverrides()
  {
    plSequenceResourceDescriptor desc;
    desc.m_uiDurationTicks = 3 * Second;

    plSequenceBindingDesc& binding = desc.m_Bindings.ExpandAndGetRef();
    binding = MakeMoverBinding("Actor", "Actor");
    binding.m_Clips.PushBack(MakeClip(plSequenceClipKind::Activation, "", Second, Second));

    plWorldDesc worldDesc("SequencerActivationTest");
    plWorld world(worldDesc);
    PL_LOCK(world.GetWriteMarker());

    Scene scene = MakeScene(world, MakeResource(std::move(desc)));
    plGameObject* pActor = AddObject(world, "Actor", scene.m_pPlayerObject);
    plGameObject* pStandIn = AddObject(world, "StandIn", scene.m_pPlayerObject);
    plGameObject* pOther = AddObject(world, "Other");
    Step(world, 2);

    scene.m_pPlayer->Play();
    Step(world, 30);
    Check(!pActor->GetActiveFlag(), "activation: the object is off before its clip");
    Step(world, 60);
    Check(pActor->GetActiveFlag(), "activation: on inside the clip");
    Step(world, 60);
    Check(!pActor->GetActiveFlag(), "activation: off after it");
    Step(world, 60);
    Check(pActor->GetActiveFlag() && !scene.m_pPlayer->IsPlaying(), "activation: the object gets its own flag back when the sequence ends");

    // override by path
    const float fActorX = pActor->GetLocalPosition().x;
    pActor->SetLocalPosition(plVec3::MakeZero());
    scene.m_pPlayer->SetBindingOverridePath("Actor", "StandIn");
    scene.m_pPlayer->Stop();
    scene.m_pPlayer->SetSequence(plSequenceResourceHandle());
    plSequenceResourceDescriptor desc2;
    desc2.m_uiDurationTicks = 3 * Second;
    desc2.m_Bindings.PushBack(MakeMoverBinding("Actor", "Actor"));
    scene.m_pPlayer->SetSequence(MakeResource(std::move(desc2)));

    scene.m_pPlayer->Play();
    Step(world, 60);
    Check(Near(pStandIn->GetLocalPosition().x, 5.0, 0.1) && pActor->GetLocalPosition().x == 0.0f && fActorX > 9.0f, "override: a binding pointed at another object by path drives that object", pStandIn->GetLocalPosition().x);
    scene.m_pPlayer->Stop();

    // override by handle wins over the path
    scene.m_pPlayer->SetSequence(plSequenceResourceHandle());
    plSequenceResourceDescriptor desc3;
    desc3.m_uiDurationTicks = 3 * Second;
    desc3.m_Bindings.PushBack(MakeMoverBinding("Actor", "Actor"));
    scene.m_pPlayer->SetSequence(MakeResource(std::move(desc3)));
    scene.m_pPlayer->SetBindingOverride("Actor", pOther->GetHandle());
    pStandIn->SetLocalPosition(plVec3::MakeZero());

    scene.m_pPlayer->Play();
    Step(world, 60);
    Check(Near(pOther->GetLocalPosition().x, 5.0, 0.1) && pStandIn->GetLocalPosition().x == 0.0f, "override: a handle override wins over a path override", pOther->GetLocalPosition().x);
    scene.m_pPlayer->Stop();

    // removing both goes back to the authored object
    scene.m_pPlayer->SetBindingOverride("Actor", plGameObjectHandle());
    scene.m_pPlayer->SetBindingOverridePath("Actor", "");
    Check(scene.m_pPlayer->m_BindingOverrides.IsEmpty(), "override: an empty path removes the override");
  }

  void TestGlobalTracks()
  {
    plSequenceResourceDescriptor desc;
    desc.m_uiDurationTicks = 2 * Second;

    plSequenceGlobalTrackDesc& fade = desc.m_GlobalTracks.ExpandAndGetRef();
    fade.m_Kind = plSequenceGlobalTrackKind::Fade;
    fade.m_Color = plColor::White;
    MakeCurve(fade.m_Curve, {plVec2d(0, 1), plVec2d(1, 0), plVec2d(2, 0)});

    plSequenceGlobalTrackDesc& cvar = desc.m_GlobalTracks.ExpandAndGetRef();
    cvar.m_Kind = plSequenceGlobalTrackKind::ConsoleVariable;
    cvar.m_sName = "SequencerTest.Value";
    MakeCurve(cvar.m_Curve, {plVec2d(0, 10), plVec2d(2, 20)});

    plSequenceGlobalTrackDesc& missing = desc.m_GlobalTracks.ExpandAndGetRef();
    missing.m_Kind = plSequenceGlobalTrackKind::ConsoleVariable;
    missing.m_sName = "SequencerTest.DoesNotExist";
    MakeCurve(missing.m_Curve, {plVec2d(0, 1), plVec2d(2, 2)});

    plWorldDesc worldDesc("SequencerGlobalTrackTest");
    plWorld world(worldDesc);
    PL_LOCK(world.GetWriteMarker());

    Scene scene = MakeScene(world, MakeResource(std::move(desc)));
    Step(world, 2);

    cvar_SequencerTestValue = 3.0f;

    scene.m_pPlayer->Play();
    Step(world, 30);
    Check(Near(scene.m_pPlayer->GetFadeAmount(), 0.5, 0.03) && scene.m_pPlayer->GetFadeColor() == plColor::White, "fade: the track sets the amount and the colour (after 0.5 s)", scene.m_pPlayer->GetFadeAmount());
    Check(Near(scene.m_pReceiver->m_fLastFade, scene.m_pPlayer->GetFadeAmount(), 0.0001) && scene.m_pReceiver->m_uiFadeMessages > 10, "fade: every change is sent as a message");
    Check(Near(cvar_SequencerTestValue.GetValue(), 12.5, 0.2), "console variable: the track drives it", cvar_SequencerTestValue.GetValue());

    Step(world, 60);
    const plUInt32 uiMessages = scene.m_pReceiver->m_uiFadeMessages;
    Step(world, 10);
    Check(scene.m_pPlayer->GetFadeAmount() == 0.0f && scene.m_pReceiver->m_uiFadeMessages == uiMessages, "fade: no messages while the amount does not change");

    Step(world, 60);
    Check(!scene.m_pPlayer->IsPlaying() && cvar_SequencerTestValue.GetValue() == 3.0f, "console variable: restored when the sequence ends", cvar_SequencerTestValue.GetValue());

    // stopping mid-way restores too, and clears the fade
    scene.m_pPlayer->Play();
    Step(world, 20);
    const bool bCovered = scene.m_pPlayer->GetFadeAmount() > 0.5f;
    scene.m_pPlayer->Stop();
    Check(bCovered && scene.m_pPlayer->GetFadeAmount() == 0.0f && scene.m_pReceiver->m_fLastFade == 0.0f && cvar_SequencerTestValue.GetValue() == 3.0f,
      "stop: the fade clears and the console variable goes back");
  }

  void TestTimeDilation()
  {
    plSequenceResourceDescriptor desc;
    desc.m_uiDurationTicks = 2 * Second;
    desc.m_Bindings.PushBack(MakeMoverBinding("Door", "Door"));

    plSequenceGlobalTrackDesc& slow = desc.m_GlobalTracks.ExpandAndGetRef();
    slow.m_Kind = plSequenceGlobalTrackKind::TimeDilation;
    MakeCurve(slow.m_Curve, {plVec2d(0, 0.5), plVec2d(2, 0.5)});

    plWorldDesc worldDesc("SequencerDilationTest");
    plWorld world(worldDesc);
    PL_LOCK(world.GetWriteMarker());

    Scene scene = MakeScene(world, MakeResource(std::move(desc)));
    AddObject(world, "Door", scene.m_pPlayerObject);
    Step(world, 2);

    scene.m_pPlayer->Play();
    Step(world, 61);
    Check(Near(world.GetClock().GetSpeed(), 0.5, 0.0001), "time dilation: the world clock runs at the track's speed", world.GetClock().GetSpeed());
    Check(Near(scene.m_pPlayer->GetPlaybackTime().GetSeconds(), 61.0 / 60.0, 0.02), "time dilation: the sequence keeps its own pace", scene.m_pPlayer->GetPlaybackTime().GetSeconds());

    Step(world, 70);
    Check(!scene.m_pPlayer->IsPlaying() && Near(world.GetClock().GetSpeed(), 1.0, 0.0001), "time dilation: the clock speed is restored at the end", world.GetClock().GetSpeed());
  }

  void TestCameraCuts()
  {
    plSequenceResourceDescriptor desc;
    desc.m_uiDurationTicks = 3 * Second;

    plSequenceCameraCutDesc& cutA = desc.m_CameraCuts.ExpandAndGetRef();
    cutA.m_sCameraObjectPath = "CamA";
    cutA.m_uiStartTick = 0;

    plSequenceCameraCutDesc& cutB = desc.m_CameraCuts.ExpandAndGetRef();
    cutB.m_sCameraObjectPath = "CamB";
    cutB.m_uiStartTick = Second;

    plSequenceCameraCutDesc& cutC = desc.m_CameraCuts.ExpandAndGetRef();
    cutC.m_sCameraObjectPath = "CamC";
    cutC.m_uiStartTick = 2 * Second;
    cutC.m_uiBlendInTicks = Second / 2;
    cutC.m_Transition = plSequenceTransitionType::CameraBlend;

    plWorldDesc worldDesc("SequencerCutTest");
    plWorld world(worldDesc);
    PL_LOCK(world.GetWriteMarker());

    Scene scene = MakeScene(world, MakeResource(std::move(desc)));

    auto addCamera = [&](const char* szName, const plVec3& vPosition, plCameraUsageHint::Enum hint)
    {
      plGameObject* pObject = AddObject(world, szName, nullptr, vPosition);
      plCameraComponent* pCamera = nullptr;
      plCameraComponent::CreateComponent(pObject, pCamera);
      pCamera->SetUsageHint(hint);
      return pCamera;
    };

    plCameraComponent* pGameplay = addCamera("Gameplay", plVec3(0, 0, 0), plCameraUsageHint::MainView);
    plCameraComponent* pA = addCamera("CamA", plVec3(10, 0, 0), plCameraUsageHint::None);
    plCameraComponent* pB = addCamera("CamB", plVec3(20, 0, 0), plCameraUsageHint::None);
    plCameraComponent* pC = addCamera("CamC", plVec3(40, 0, 0), plCameraUsageHint::None);

    auto mainViews = [&]()
    { return (pGameplay->GetUsageHint() == plCameraUsageHint::MainView ? 1 : 0) + (pA->GetUsageHint() == plCameraUsageHint::MainView ? 1 : 0) +
             (pB->GetUsageHint() == plCameraUsageHint::MainView ? 1 : 0) + (pC->GetUsageHint() == plCameraUsageHint::MainView ? 1 : 0); };

    Step(world, 2);

    scene.m_pPlayer->Play();
    Step(world, 30);
    Check(pA->GetUsageHint() == plCameraUsageHint::MainView && mainViews() == 1, "cuts: the first cut's camera is the only main view");

    Step(world, 60);
    Check(pB->GetUsageHint() == plCameraUsageHint::MainView && mainViews() == 1, "cuts: the second cut takes over at its tick");

    Step(world, 45); // 2.25 s: half way through the blend into C
    const float fBlendX = pC->GetOwner()->GetGlobalPosition().x;
    Check(pC->GetUsageHint() == plCameraUsageHint::MainView && mainViews() == 1 && fBlendX > 21.0f && fBlendX < 39.0f, "cuts: a blended cut moves the incoming camera from the outgoing pose (x half way)", fBlendX);

    Step(world, 20); // 2.58 s: the blend is over
    Check(Near(pC->GetOwner()->GetGlobalPosition().x, 40.0, 0.01), "cuts: after the blend the camera is back on its own pose", pC->GetOwner()->GetGlobalPosition().x);

    Step(world, 40);
    Check(!scene.m_pPlayer->IsPlaying() && pGameplay->GetUsageHint() == plCameraUsageHint::MainView && mainViews() == 1, "cuts: the gameplay camera has the view back when the sequence ends");

    // stopping mid-way hands the view back as well
    scene.m_pPlayer->Play();
    Step(world, 70);
    scene.m_pPlayer->Stop();
    Check(pGameplay->GetUsageHint() == plCameraUsageHint::MainView && mainViews() == 1, "cuts: stop hands the view back");
  }

  void TestSubSequences()
  {
    plSequenceResourceDescriptor child;
    child.m_uiDurationTicks = 4 * Second;
    child.m_Bindings.PushBack(MakeMoverBinding("Door", "Door"));
    child.m_Events.PushBack(MakeEvent("ChildKey", Second + Second / 2));

    plStringBuilder sChild;
    MakeResource(std::move(child), &sChild);

    // the shot starts one second in, and plays the child from its half-second mark
    plSequenceResourceDescriptor parent;
    parent.m_uiDurationTicks = 3 * Second;
    plSequenceClipDesc& shot = parent.m_Clips.ExpandAndGetRef();
    shot = MakeClip(plSequenceClipKind::SubSequence, sChild, Second, Second + Second / 2);
    shot.m_uiTrimStartTicks = Second / 2;

    plWorldDesc worldDesc("SequencerShotTest");
    plWorld world(worldDesc);
    PL_LOCK(world.GetWriteMarker());

    Scene scene = MakeScene(world, MakeResource(std::move(parent)));
    plGameObject* pDoor = AddObject(world, "Door", scene.m_pPlayerObject);
    Step(world, 2);

    scene.m_pPlayer->Play();
    Step(world, 30);
    Check(pDoor->GetLocalPosition().x == 0.0f, "shot: nothing moves before the shot starts");

    Step(world, 60); // parent 1.5 s -> child 0.5 + 0.5 = 1.0 s -> x = 5
    Check(Near(pDoor->GetLocalPosition().x, 5.0, 0.15), "shot: the child plays at the time the clip maps the playhead to (x)", pDoor->GetLocalPosition().x);

    Step(world, 45); // parent 2.25 s -> child 1.75 s: the key at 1.5 s has passed
    Check(scene.m_pReceiver->Count("ChildKey") == 1, "shot: the child's event keys reach the parent's object", scene.m_pReceiver->Count("ChildKey"));

    Step(world, 60);
    Check(!scene.m_pPlayer->IsPlaying() && scene.m_pReceiver->m_uiFinished == 1, "shot: the parent finishes once");

    // a sequence that contains itself must not recurse
    plSequenceResourceDescriptor loop;
    loop.m_uiDurationTicks = 2 * Second;
    loop.m_Clips.PushBack(MakeClip(plSequenceClipKind::SubSequence, "SequencerTest_Recursive", 0, 2 * Second));
    plSequenceResourceHandle hLoop = plResourceManager::CreateResource<plSequenceResource>("SequencerTest_Recursive", std::move(loop));

    plGameObject* pLoopObject = AddObject(world, "Recursive");
    plSequencePlayerComponent* pLoopPlayer = nullptr;
    plSequencePlayerComponent::CreateComponent(pLoopObject, pLoopPlayer);
    pLoopPlayer->SetSequence(hLoop);
    pLoopPlayer->m_bDrawFade = false;
    pLoopPlayer->Play();
    Step(world, 150);
    Check(!pLoopPlayer->IsPlaying(), "shot: a sequence that contains itself plays through without recursing");
  }

  void TestCapture()
  {
    plImageHeader header;
    header.SetWidth(2);
    header.SetHeight(2);
    header.SetImageFormat(plImageFormat::R8G8B8A8_UNORM);

    plImage frame;
    frame.ResetAndAlloc(header);
    plMemoryUtils::ZeroFill(frame.GetPixelPointer<plUInt8>(), 16);

    plSequenceCaptureDesc desc;
    desc.m_uiWidth = 2;
    desc.m_uiHeight = 2;
    desc.m_uiFramesPerSecond = 60;
    desc.m_bWriteFrames = false;
    desc.m_uiWarmUpFramesPerCut = 3;
    desc.m_uiStartTick = Second;
    desc.m_uiEndTick = Second + 10 * 80;

    // fixed step
    {
      plSequenceCapture capture;
      const bool bBegan = capture.Begin(desc, 10 * Second).Succeeded();

      plUInt32 uiSubmitted = 0;
      bool bEvenSteps = true;

      while (bBegan && capture.IsCapturing() && uiSubmitted < 100)
      {
        bEvenSteps &= capture.GetCurrentTick() == Second + uiSubmitted * 80ull;
        capture.SubmitFrame(frame).IgnoreResult();
        ++uiSubmitted;
      }

      Check(bBegan && capture.GetTotalFrames() == 10 && uiSubmitted == 10 && capture.GetFramesWritten() == 10 && bEvenSteps, "render: a range renders one frame per 1/fps, whatever the wall clock does", uiSubmitted);
      capture.Finish().IgnoreResult();
    }

    // warm-up at the start and after a cut holds the clock
    {
      plSequenceCaptureDesc warm = desc;
      warm.m_uiWarmUpFramesAtStart = 5;

      plSequenceCapture capture;
      capture.Begin(warm, 10 * Second).IgnoreResult();

      plUInt32 uiWarm = 0;
      while (capture.IsWarmUpFrame() && uiWarm < 100)
      {
        capture.SubmitFrame(frame).IgnoreResult();
        ++uiWarm;
      }

      Check(uiWarm == 5 && capture.GetFramesWritten() == 0 && capture.GetCurrentTick() == Second, "render: start warm-up frames are rendered and dropped without moving the clock", uiWarm);

      capture.SubmitFrame(frame).IgnoreResult();
      capture.NotifyCameraCut();

      const plUInt64 uiAtCut = capture.GetCurrentTick();
      plUInt32 uiCutWarm = 0;
      while (capture.IsWarmUpFrame() && uiCutWarm < 100)
      {
        capture.SubmitFrame(frame).IgnoreResult();
        ++uiCutWarm;
      }

      Check(uiCutWarm == 3 && capture.GetFramesWritten() == 1 && capture.GetCurrentTick() == uiAtCut, "render: a camera cut gets its warm-up frames at the cut's tick", uiCutWarm);
      capture.Abort();
    }

    // several samples per frame
    {
      plSequenceCaptureDesc multi = desc;
      multi.m_uiSamplesPerFrame = 4;
      multi.m_fShutter = 0.5f;

      plSequenceCapture capture;
      capture.Begin(multi, 10 * Second).IgnoreResult();

      bool bTicks = true;
      for (plUInt32 s = 0; s < 4; ++s)
      {
        bTicks &= capture.GetSampleIndex() == s;
        bTicks &= capture.GetFrameTick() == Second;
        bTicks &= capture.GetCurrentTick() == Second + s * 10ull; // 80 ticks * 0.5 shutter / 4 samples
        capture.SubmitFrame(frame).IgnoreResult();
      }

      Check(bTicks && capture.GetFramesWritten() == 1 && capture.GetCurrentTick() == Second + 80 && capture.GetSampleIndex() == 0, "render: four samples make one frame, each posed later inside the shutter");

      plUInt32 uiSubmitted = 4;
      while (capture.IsCapturing() && uiSubmitted < 1000)
      {
        capture.SubmitFrame(frame).IgnoreResult();
        ++uiSubmitted;
      }

      Check(uiSubmitted == 40 && capture.GetFramesWritten() == 10, "render: ten frames of four samples take forty renders", uiSubmitted);
      capture.Finish().IgnoreResult();
    }

    // file names and refusals
    {
      plSequenceCaptureDesc named = desc;
      named.m_sOutputFolder = "D:/Renders/Shot";
      named.m_sFilePrefix = "shot010";
      named.m_FrameFormat = plSequenceFrameFormat::Exr;

      plSequenceCapture capture;
      capture.Begin(named, 10 * Second).IgnoreResult();

      plStringBuilder sFile;
      capture.GetFrameFile(42, sFile);
      Check(sFile == "D:/Renders/Shot/shot010_000042.exr", "render: frames are named <prefix>_<six digits>.<format>");
      capture.Abort();

      plSequenceCaptureDesc empty = desc;
      empty.m_uiStartTick = 5 * Second;
      empty.m_uiEndTick = 2 * Second;

      plSequenceCapture refused;
      Check(refused.Begin(empty, 10 * Second).Failed(), "render: an empty range is refused before anything renders");

      plSequenceFrameFormat::Enum format = plSequenceFrameFormat::Png;
      Check(plSequenceFrameFormat::FromString("EXR", format) && format == plSequenceFrameFormat::Exr && !plSequenceFrameFormat::FromString("tga", format), "render: frame formats parse by name, unknown ones are refused");
    }
  }

  void SetArgs(plCommandLineUtils& ref_cmd, std::initializer_list<const char*> args)
  {
    plHybridArray<const char*, 32> argv;
    argv.PushBack("SequencerTest.exe");

    for (const char* szArg : args)
      argv.PushBack(szArg);

    ref_cmd.SetCommandLine(argv.GetCount(), argv.GetData());
  }

  void TestRenderQueue()
  {
    plUInt32 uiWidth = 0;
    plUInt32 uiHeight = 0;
    Check(plSequenceRenderQueue::ParseResolution("3840x2160", uiWidth, uiHeight) && uiWidth == 3840 && uiHeight == 2160, "queue: 3840x2160 is a resolution");
    Check(plSequenceRenderQueue::ParseResolution("1280X720", uiWidth, uiHeight) && uiWidth == 1280 && uiHeight == 720, "queue: the separator may be upper case");
    Check(!plSequenceRenderQueue::ParseResolution("1920", uiWidth, uiHeight) && !plSequenceRenderQueue::ParseResolution("0x720", uiWidth, uiHeight) &&
            !plSequenceRenderQueue::ParseResolution("wide", uiWidth, uiHeight),
      "queue: anything else is refused");

    plStringBuilder sName, sValue;
    Check(plSequenceRenderQueue::ParseCVarAssignment(" Render.Quality = 3 ", sName, sValue) && sName == "Render.Quality" && sValue == "3", "queue: Name=Value splits and trims");
    Check(!plSequenceRenderQueue::ParseCVarAssignment("NoValue", sName, sValue) && !plSequenceRenderQueue::ParseCVarAssignment("=3", sName, sValue), "queue: a missing name or '=' is refused");

    plStringBuilder sError;
    plDynamicArray<plSequenceRenderJob> jobs;

    // one sequence from the command line
    {
      plCommandLineUtils cmd;
      SetArgs(cmd, {"-renderSequence", "Cinematics/Intro.plSequence", "-scene", "Levels/Dock.plScene", "-out", "D:/Renders", "-res", "3840x2160", "-fps", "24", "-range", "24-47", "-format", "exr",
                     "-samples", "8", "-shutter", "0.25", "-warmup", "30", "-cutWarmup", "4", "-cvars", "SequencerTest.Value=7;Other.Thing=on"});

      Check(plSequenceRenderQueue::IsRenderRequested(cmd), "queue: -renderSequence asks for a render");

      const bool bOk = plSequenceRenderQueue::JobsFromCommandLine(cmd, jobs, sError).Succeeded() && jobs.GetCount() == 1;
      Check(bOk, "queue: a full command line describes one job");

      if (bOk)
      {
        const plSequenceRenderJob& job = jobs[0];
        const plSequenceCaptureDesc& c = job.m_Capture;

        Check(job.m_sSequence == "Cinematics/Intro.plSequence" && job.m_sScene == "Levels/Dock.plScene" && job.m_sName == "Intro" && c.m_sOutputFolder == "D:/Renders", "queue: sequence, scene, name and output folder");
        Check(c.m_uiWidth == 3840 && c.m_uiHeight == 2160 && c.m_uiFramesPerSecond == 24, "queue: resolution and frame rate");
        Check(c.m_uiStartTick == 24 * 200 && c.m_uiEndTick == 48 * 200, "queue: -range is in output frames, last frame included (end tick)", (double)c.m_uiEndTick);
        Check(c.m_FrameFormat == plSequenceFrameFormat::Exr && c.m_bWriteFrames && !c.m_bEncodeVideo, "queue: -format exr writes EXR frames and no video");
        Check(c.m_uiSamplesPerFrame == 8 && Near(c.m_fShutter, 0.25, 0.0001) && c.m_uiWarmUpFramesAtStart == 30 && c.m_uiWarmUpFramesPerCut == 4, "queue: samples, shutter and warm-up");
        Check(job.m_CVars.GetCount() == 2 && job.m_CVars[0] == "SequencerTest.Value=7" && job.m_CVars[1] == "Other.Thing=on", "queue: console variables");

        // the command line the editor shows for a job describes the same job
        plStringBuilder sCommandLine;
        plSequenceRenderQueue::MakeCommandLine(job, "D:/Project", sCommandLine);
        Check(sCommandLine.FindSubString("-renderSequence \"Cinematics/Intro.plSequence\"") != nullptr && sCommandLine.FindSubString("-res 3840x2160 -fps 24") != nullptr &&
                sCommandLine.FindSubString("-range 24-47") != nullptr && sCommandLine.FindSubString("-format exr") != nullptr && sCommandLine.FindSubString("-samples 8") != nullptr &&
                sCommandLine.FindSubString("-warmup 30") != nullptr && sCommandLine.FindSubString("-cutWarmup 4") != nullptr &&
                sCommandLine.FindSubString("-cvars \"SequencerTest.Value=7;Other.Thing=on\"") != nullptr,
          "queue: the command line written for a job names every option it has");

        // console variable overrides apply and restore
        cvar_SequencerTestValue = 3.0f;
        {
          plSequenceCVarOverrides overrides;
          overrides.Apply(job.m_CVars);
          Check(cvar_SequencerTestValue.GetValue() == 7.0f, "queue: a job's console variables are set for the render", cvar_SequencerTestValue.GetValue());
        }
        Check(cvar_SequencerTestValue.GetValue() == 3.0f, "queue: and put back afterwards", cvar_SequencerTestValue.GetValue());
      }
    }

    // video formats
    {
      plCommandLineUtils cmd;
      SetArgs(cmd, {"-renderSequence", "A.plSequence", "-out", "D:/Renders", "-format", "mov", "-noFrames"});

      const bool bOk = plSequenceRenderQueue::JobsFromCommandLine(cmd, jobs, sError).Succeeded() && jobs.GetCount() == 1;
      Check(bOk && jobs[0].m_Capture.m_bEncodeVideo && jobs[0].m_Capture.m_Codec == plSequenceVideoCodec::ProRes && !jobs[0].m_Capture.m_bWriteFrames, "queue: -format mov -noFrames keeps only a ProRes video");
    }

    // refusals, each with a reason
    {
      plCommandLineUtils noOut;
      SetArgs(noOut, {"-renderSequence", "A.plSequence"});
      Check(plSequenceRenderQueue::JobsFromCommandLine(noOut, jobs, sError).Failed() && !sError.IsEmpty(), "queue: a render without an output folder is refused with a reason");

      plCommandLineUtils badRes;
      SetArgs(badRes, {"-renderSequence", "A.plSequence", "-out", "D:/R", "-res", "big"});
      Check(plSequenceRenderQueue::JobsFromCommandLine(badRes, jobs, sError).Failed() && sError.FindSubString("1920x1080") != nullptr, "queue: a bad resolution says how to write one");

      plCommandLineUtils badFormat;
      SetArgs(badFormat, {"-renderSequence", "A.plSequence", "-out", "D:/R", "-format", "tga"});
      Check(plSequenceRenderQueue::JobsFromCommandLine(badFormat, jobs, sError).Failed(), "queue: an unknown format is refused");

      plCommandLineUtils noVideo;
      SetArgs(noVideo, {"-renderSequence", "A.plSequence", "-out", "D:/R", "-noFrames"});
      Check(plSequenceRenderQueue::JobsFromCommandLine(noVideo, jobs, sError).Failed(), "queue: -noFrames without a video format is refused, as it would write nothing");

      plCommandLineUtils nothing;
      SetArgs(nothing, {"-out", "D:/R"});
      Check(!plSequenceRenderQueue::IsRenderRequested(nothing), "queue: no render is asked for without -renderSequence or -renderQueue");
    }

    // the queue file
    {
      plSequenceRenderQueue queue;

      plSequenceRenderJob& a = queue.m_Jobs.ExpandAndGetRef();
      a.m_sName = "Intro";
      a.m_sSequence = "Cinematics/Intro.plSequence";
      a.m_sScene = "Levels/Dock.plScene";
      a.m_Capture.m_sOutputFolder = "D:/Renders/Intro";
      a.m_Capture.m_uiWidth = 2560;
      a.m_Capture.m_uiHeight = 1440;
      a.m_Capture.m_uiFramesPerSecond = 30;
      a.m_Capture.m_uiStartTick = 160;
      a.m_Capture.m_uiEndTick = 4800;
      a.m_Capture.m_FrameFormat = plSequenceFrameFormat::Exr;
      a.m_Capture.m_sFilePrefix = "intro";
      a.m_Capture.m_bEncodeVideo = true;
      a.m_Capture.m_Codec = plSequenceVideoCodec::ProRes;
      a.m_Capture.m_uiSamplesPerFrame = 16;
      a.m_Capture.m_fShutter = 0.75f;
      a.m_Capture.m_uiWarmUpFramesAtStart = 120;
      a.m_Capture.m_uiWarmUpFramesPerCut = 6;
      a.m_CVars.PushBack("A.B=1");
      a.m_CVars.PushBack("C.D=two");

      plSequenceRenderJob& b = queue.m_Jobs.ExpandAndGetRef();
      b.m_sName = "Outro";
      b.m_sSequence = "Cinematics/Outro.plSequence";
      b.m_bEnabled = false;

      plDefaultMemoryStreamStorage storage;
      plMemoryStreamWriter writer(&storage);
      queue.Save(writer);

      plSequenceRenderQueue back;
      plMemoryStreamReader reader(&storage);
      const bool bOk = back.Load(reader).Succeeded() && back.m_Jobs.GetCount() == 2;
      Check(bOk, "queue: a saved queue loads with all its jobs");

      if (bOk)
      {
        const plSequenceRenderJob& j = back.m_Jobs[0];
        const plSequenceCaptureDesc& c = j.m_Capture;

        Check(j.m_sName == "Intro" && j.m_sSequence == "Cinematics/Intro.plSequence" && j.m_sScene == "Levels/Dock.plScene" && j.m_bEnabled && !back.m_Jobs[1].m_bEnabled, "queue file: names, scene and the enabled flag");
        Check(c.m_sOutputFolder == "D:/Renders/Intro" && c.m_uiWidth == 2560 && c.m_uiHeight == 1440 && c.m_uiFramesPerSecond == 30 && c.m_uiStartTick == 160 && c.m_uiEndTick == 4800, "queue file: output, size, rate and range");
        Check(c.m_FrameFormat == plSequenceFrameFormat::Exr && c.m_sFilePrefix == "intro" && c.m_bEncodeVideo && c.m_Codec == plSequenceVideoCodec::ProRes, "queue file: frame format, prefix and video");
        Check(c.m_uiSamplesPerFrame == 16 && Near(c.m_fShutter, 0.75, 0.0001) && c.m_uiWarmUpFramesAtStart == 120 && c.m_uiWarmUpFramesPerCut == 6, "queue file: samples, shutter and warm-up");
        Check(j.m_CVars.GetCount() == 2 && j.m_CVars[0] == "A.B=1" && j.m_CVars[1] == "C.D=two", "queue file: console variables, in order");
      }
    }
  }

  plSequenceCameraCutDesc MakeCut(const char* szCamera, plUInt64 uiStart, plSequenceTransitionType::Enum transition = plSequenceTransitionType::Cut, plUInt64 uiLength = 0)
  {
    plSequenceCameraCutDesc cut;
    cut.m_sCameraObjectPath = szCamera;
    cut.m_uiStartTick = uiStart;
    cut.m_Transition = transition;
    cut.m_uiBlendInTicks = uiLength;
    cut.m_TransitionEase = plSequenceBlendCurve::Linear;
    return cut;
  }

  void TestTransitionEval()
  {
    plHybridArray<plSequenceCameraCutDesc, 8> cuts;
    cuts.PushBack(MakeCut("A", 0));
    cuts.PushBack(MakeCut("B", Second, plSequenceTransitionType::Dissolve, Second / 2));
    cuts.PushBack(MakeCut("C", 2 * Second, plSequenceTransitionType::Wipe, Second / 2));
    cuts.PushBack(MakeCut("D", 3 * Second, plSequenceTransitionType::DipToColor, Second));
    cuts.PushBack(MakeCut("E", 4 * Second, plSequenceTransitionType::Push, Second / 2));
    cuts.PushBack(MakeCut("F", 5 * Second, plSequenceTransitionType::CameraBlend, Second / 2));
    cuts[2].m_TransitionDirection = plSequenceTransitionDirection::Right;
    cuts[2].m_fTransitionSoftness = 0.2f;
    cuts[3].m_TransitionColor = plColor::White;
    cuts[4].m_TransitionDirection = plSequenceTransitionDirection::Up;

    plSequenceTransitionState s;

    plSequenceTransitionEval::Evaluate(cuts, Second / 2, s);
    Check(!s.HasPicture() && s.m_fDip == 0.0f, "transitions: nothing between transitions");

    plSequenceTransitionEval::Evaluate(cuts, Second + Second / 4, s);
    Check(s.HasPicture() && s.m_Type == plSequenceTransitionType::Dissolve && s.m_iOutgoingCut == 0 && s.m_iIncomingCut == 1 && Near(s.m_fProgress, 0.5, 0.001),
      "transitions: a dissolve mixes the cut before with its own, half way at half its length", s.m_fProgress);

    plSequenceTransitionEval::Evaluate(cuts, Second + Second / 2, s);
    Check(!s.HasPicture(), "transitions: a dissolve is over at the end of its length");

    plSequenceTransitionEval::Evaluate(cuts, 2 * Second + Second / 10, s);
    Check(s.m_Type == plSequenceTransitionType::Wipe && s.m_Direction == plSequenceTransitionDirection::Right && Near(s.m_fSoftness, 0.2, 0.0001) && Near(s.m_fProgress, 0.2, 0.001),
      "transitions: a wipe carries its direction and soft edge", s.m_fProgress);

    // the dip is centred on its cut: half its length before and after
    plSequenceTransitionEval::Evaluate(cuts, 2 * Second + 3 * Second / 4, s);
    Check(!s.HasPicture() && Near(s.m_fDip, 0.5, 0.001) && s.m_DipColor == plColor::White, "transitions: a dip begins before its cut, in its colour", s.m_fDip);

    plSequenceTransitionEval::Evaluate(cuts, 3 * Second, s);
    Check(Near(s.m_fDip, 1.0, 0.001), "transitions: a dip covers the screen on its cut", s.m_fDip);

    plSequenceTransitionEval::Evaluate(cuts, 3 * Second + Second / 4, s);
    Check(Near(s.m_fDip, 0.5, 0.001), "transitions: and uncovers it after", s.m_fDip);

    plSequenceTransitionEval::Evaluate(cuts, 3 * Second + Second / 2, s);
    Check(s.m_fDip == 0.0f, "transitions: a dip is over half its length after the cut");

    plSequenceTransitionEval::Evaluate(cuts, 4 * Second + Second / 4, s);
    Check(s.m_Type == plSequenceTransitionType::Push && s.m_iOutgoingCut == 3 && s.m_iIncomingCut == 4 && s.m_Direction == plSequenceTransitionDirection::Up,
      "transitions: a push names both cuts and its direction");

    plSequenceTransitionEval::Evaluate(cuts, 5 * Second + Second / 4, s);
    Check(!s.HasPicture() && s.m_fDip == 0.0f, "transitions: a camera blend needs no second picture");

    plUInt64 uiStart = 0, uiEnd = 0;
    plSequenceTransitionEval::GetWindow(cuts[3], uiStart, uiEnd);
    Check(uiStart == 2 * Second + Second / 2 && uiEnd == 3 * Second + Second / 2, "transitions: a dip's window is centred on its cut");
    plSequenceTransitionEval::GetWindow(cuts[1], uiStart, uiEnd);
    Check(uiStart == Second && uiEnd == Second + Second / 2, "transitions: a dissolve's window starts on its cut");

    // the first cut comes from gameplay, which the gameplay blend covers
    plHybridArray<plSequenceCameraCutDesc, 2> first;
    first.PushBack(MakeCut("A", 0, plSequenceTransitionType::Dissolve, Second));
    plSequenceTransitionEval::Evaluate(first, Second / 2, s);
    Check(!s.HasPicture(), "transitions: the first cut has no cut to come from");

    cuts[1].m_TransitionEase = plSequenceBlendCurve::EaseInOut;
    plSequenceTransitionEval::Evaluate(cuts, Second + Second / 8, s);
    Check(s.m_fProgress > 0.0f && s.m_fProgress < 0.25f, "transitions: ease in-out starts slower than linear", s.m_fProgress);
  }

  void TestTransitionPlayback()
  {
    plSequenceResourceDescriptor desc;
    desc.m_uiDurationTicks = 3 * Second;
    desc.m_CameraCuts.PushBack(MakeCut("CamA", 0));
    desc.m_CameraCuts.PushBack(MakeCut("CamB", Second, plSequenceTransitionType::Dissolve, Second / 2));
    desc.m_CameraCuts.PushBack(MakeCut("CamC", 2 * Second, plSequenceTransitionType::DipToColor, Second / 2));
    desc.m_CameraCuts[2].m_TransitionColor = plColor::Red;

    plWorldDesc worldDesc("SequencerTransitionTest");
    plWorld world(worldDesc);
    PL_LOCK(world.GetWriteMarker());

    Scene scene = MakeScene(world, MakeResource(std::move(desc)));

    auto addCamera = [&](const char* szName, const plVec3& vPosition, plCameraUsageHint::Enum hint)
    {
      plGameObject* pObject = AddObject(world, szName, nullptr, vPosition);
      plCameraComponent* pCamera = nullptr;
      plCameraComponent::CreateComponent(pObject, pCamera);
      pCamera->SetUsageHint(hint);
      return pCamera;
    };

    addCamera("Gameplay", plVec3(0, 0, 0), plCameraUsageHint::MainView);
    addCamera("CamA", plVec3(10, 0, 0), plCameraUsageHint::None);
    plCameraComponent* pB = addCamera("CamB", plVec3(20, 0, 0), plCameraUsageHint::None);
    plCameraComponent* pC = addCamera("CamC", plVec3(40, 0, 0), plCameraUsageHint::None);

    Step(world, 2);
    scene.m_pPlayer->Play();

    // 1.25 s, inside the dissolve: the view is the incoming camera at its own pose, and with no renderer nothing more
    Step(world, 75);
    Check(pB->GetUsageHint() == plCameraUsageHint::MainView && Near(pB->GetOwner()->GetGlobalPosition().x, 20.0, 0.01) && scene.m_pPlayer->GetFadeAmount() == 0.0f,
      "transition playback: during a dissolve the incoming camera holds the view, unmoved");

    // 1.9 s: the dip into C has started
    Step(world, 39);
    Check(scene.m_pPlayer->GetFadeAmount() > 0.0f && scene.m_pReceiver->m_fLastFade == scene.m_pPlayer->GetFadeAmount(),
      "transition playback: a dip drives the fade cover and its message", scene.m_pPlayer->GetFadeAmount());

    // 2.0 s: fully covered, and the cut has taken the view
    Step(world, 6);
    Check(Near(scene.m_pPlayer->GetFadeAmount(), 1.0, 0.05) && pC->GetUsageHint() == plCameraUsageHint::MainView, "transition playback: covered on the cut, which has taken the view",
      scene.m_pPlayer->GetFadeAmount());

    // 2.5 s: the dip is over
    Step(world, 30);
    Check(scene.m_pPlayer->GetFadeAmount() == 0.0f && scene.m_pReceiver->m_fLastFade == 0.0f, "transition playback: the cover lifts after the dip");

    scene.m_pPlayer->Stop();
    Check(scene.m_pPlayer->GetFadeAmount() == 0.0f, "transition playback: stop leaves no cover");
  }

  void TestTransitionFormat()
  {
    plSequenceResourceDescriptor desc;
    desc.m_uiDurationTicks = 4 * Second;
    desc.m_CameraCuts.PushBack(MakeCut("A", 0));
    desc.m_CameraCuts.PushBack(MakeCut("B", Second, plSequenceTransitionType::Wipe, Second / 3));
    desc.m_CameraCuts.PushBack(MakeCut("C", 2 * Second, plSequenceTransitionType::CameraBlend, Second / 4));
    desc.m_CameraCuts[1].m_TransitionDirection = plSequenceTransitionDirection::Down;
    desc.m_CameraCuts[1].m_TransitionEase = plSequenceBlendCurve::EaseOut;
    desc.m_CameraCuts[1].m_TransitionColor = plColor::Green;
    desc.m_CameraCuts[1].m_fTransitionSoftness = 0.35f;

    plDefaultMemoryStreamStorage storage;
    plMemoryStreamWriter writer(&storage);
    desc.Save(writer);

    {
      plSequenceResourceDescriptor back;
      plMemoryStreamReader reader(&storage);
      const bool bOk = back.Load(reader).Succeeded() && back.m_CameraCuts.GetCount() == 3;
      Check(bOk, "transition format: a saved sequence with transitions loads");

      if (bOk)
      {
        const plSequenceCameraCutDesc& w = back.m_CameraCuts[1];
        Check(w.m_Transition == plSequenceTransitionType::Wipe && w.m_uiBlendInTicks == Second / 3 && w.m_TransitionDirection == plSequenceTransitionDirection::Down &&
                w.m_TransitionEase == plSequenceBlendCurve::EaseOut && w.m_TransitionColor == plColor::Green && w.m_fTransitionSoftness == 0.35f,
          "transition format: type, length, direction, ease, colour and soft edge come back");
        Check(back.m_CameraCuts[0].m_Transition == plSequenceTransitionType::Cut && back.m_CameraCuts[2].m_Transition == plSequenceTransitionType::CameraBlend,
          "transition format: every cut keeps its own transition");
      }
    }

    // The same sequence as version 7 wrote it: the version byte said 7, and the per-cut transition block at the end
    // (three one-byte enums, a colour and a float) was not there. A cut with a blend length was a camera blend.
    {
      plDynamicArray<plUInt8> bytes;
      bytes.SetCountUninitialized(storage.GetStorageSize32());
      plMemoryStreamReader copy(&storage);
      copy.ReadBytes(bytes.GetData(), bytes.GetCount());

      constexpr plUInt32 uiTransitionBytes = 3 + sizeof(plColor) + sizeof(float);
      bytes[0] = 7;
      bytes.SetCount(bytes.GetCount() - 3 * uiTransitionBytes);

      plRawMemoryStreamReader reader(bytes.GetData(), bytes.GetCount());
      plSequenceResourceDescriptor back;
      const bool bOk = back.Load(reader).Succeeded() && back.m_CameraCuts.GetCount() == 3;
      Check(bOk && back.m_CameraCuts[0].m_Transition == plSequenceTransitionType::Cut && back.m_CameraCuts[1].m_Transition == plSequenceTransitionType::CameraBlend &&
              back.m_CameraCuts[2].m_Transition == plSequenceTransitionType::CameraBlend && back.m_CameraCuts[1].m_uiBlendInTicks == Second / 3,
        "transition format: a version 7 sequence loads its blends as camera blends and the rest as cuts");
    }
  }
} // namespace

int main(int argc, const char** argv)
{
  plStartup::StartupCoreSystems();

  {
    TestEventStrings();
    TestResourceRoundTrip();
    TestBlendCurve();
    TestClipEval();
    TestPlayerTracksAndEvents();
    TestRangeReverseSpeed();
    TestActivationAndOverrides();
    TestGlobalTracks();
    TestTimeDilation();
    TestCameraCuts();
    TestTransitionEval();
    TestTransitionPlayback();
    TestTransitionFormat();
    TestSubSequences();
    TestCapture();
    TestRenderQueue();
  }

  std::printf("\n%u checks, %u failed\n", s_uiChecks, s_uiFailures);

  plStartup::ShutdownCoreSystems();
  return static_cast<int>(s_uiFailures);
}
