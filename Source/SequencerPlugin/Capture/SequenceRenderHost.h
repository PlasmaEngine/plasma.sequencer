#pragma once

#include <Core/GameApplication/GameApplicationBase.h>
#include <Core/World/Declarations.h>
#include <Foundation/Types/UniquePtr.h>
#include <SequencerPlugin/Capture/SequenceRenderQueue.h>

class plGameState;
class plWorld;

/// \brief Renders the jobs a command line asks for inside a running game application, then quits it.
///
/// Installed when the plugin starts and the command line carries -renderSequence or -renderQueue (see
/// plSequenceRenderQueue for the options). It follows the application's frame events:
///
///  - before the world updates it loads the job's scene, waits for the loading screen to go, puts a sequence player
///    into the main world and poses it at the tick the capture asks for. The world clock runs at a fixed step, so a
///    frame takes as long as it takes and the result is still frame-exact.
///  - before the image is presented it reads the window's image back and hands it to the capture.
///
/// With pipelined rendering the image on screen is one application frame behind the world, so each pose is held for
/// two application frames and the second one is captured; the world's fixed step is split to match.
///
/// The image is the window's: when the window is not the size of the job, each frame is scaled to it. Audio is not
/// part of a command-line render.
class PL_SEQUENCER_DLL plSequenceRenderHost
{
public:
  /// Installs the host when the command line asks for a render and a game application runs. Does nothing otherwise.
  static void InstallIfRequested();

  /// Removes the host. Safe when none is installed.
  static void Uninstall();

  /// Whether a host is installed and still has work.
  static bool IsActive();

  plSequenceRenderHost();
  ~plSequenceRenderHost();

private:
  enum class State : plUInt8
  {
    NextJob,
    WaitForScene,
    Settle,
    Render,
    Done,
  };

  void OnExecutionEvent(const plGameApplicationExecutionEvent& e);
  void BeforeWorldUpdates();
  void BeforePresent();

  plGameState* GetGameState() const;
  bool IsSceneReady(plGameState* pState) const;
  plResult BeginJob(plGameState* pState);
  void PoseFrame(plWorld* pWorld);
  void EndJob(bool bSucceeded);
  void FailJob(plStringView sReason);
  void Quit();

  plDynamicArray<plSequenceRenderJob> m_Jobs;
  plUInt32 m_uiJob = 0;
  plUInt32 m_uiFailedJobs = 0;
  State m_State = State::NextJob;

  plSequenceCapture m_Capture;
  plSequenceCVarOverrides m_CVars;

  plWorld* m_pWorld = nullptr;       ///< the world the player was put into
  plGameObjectHandle m_hPlayerObject;
  plTime m_OriginalFixedStep;

  plUInt32 m_uiSettleFrames = 0;     ///< application frames left before the job starts
  plUInt32 m_uiHoldFrames = 1;       ///< application frames one pose is held for
  plUInt32 m_uiHeld = 0;             ///< how long the current pose has been held
  plUInt32 m_uiNextCut = 0;          ///< the first camera cut the capture has not reached
  plDynamicArray<plUInt64> m_CutTicks;
  bool m_bSceneRequested = false;
  bool m_bWarnedScale = false;

  static plUniquePtr<plSequenceRenderHost> s_pInstance;
};
