#pragma once

#include <Foundation/Containers/DynamicArray.h>
#include <SequencerPlugin/Capture/SequenceCapture.h>

class plCommandLineUtils;

/// \brief One offline render: which sequence, in which scene, and how to render it.
struct PL_SEQUENCER_DLL plSequenceRenderJob
{
  plString m_sName;     ///< shown in the queue, and the folder below the queue's output folder
  plString m_sSequence; ///< the Sequence asset, by path or guid
  plString m_sScene;    ///< the scene to load for it; empty keeps the scene the application starts with
  bool m_bEnabled = true;

  /// Size, rate, range, format, samples and warm-up. m_sOutputFolder is the job's own folder.
  plSequenceCaptureDesc m_Capture;

  /// Console variables set for the length of the job, as "Name=Value". They are put back afterwards.
  plDynamicArray<plString> m_CVars;
};

/// \brief A saved list of render jobs, and the command line that describes one.
///
/// The queue is a small text file (OpenDDL) saved with the project, so the same list renders from the editor's
/// Render Queue tab and from a build machine:
///
///   Player.exe -project <project> -renderQueue Cinematics/Trailer.plRenderQueue -out D:/Renders
///   Player.exe -project <project> -scene <scene> -renderSequence <sequence> -out D:/Renders -format exr -samples 8
///
/// Options, all optional except the sequence or the queue:
///   -out <folder>      output folder; a queue puts each job in a sub-folder named after the job
///   -res <W>x<H>       resolution, for example 3840x2160
///   -fps <n>           output frame rate
///   -range <a>-<b>     first and last frame to render, in output frames
///   -format <f>        png, exr, jpg for numbered frames; mp4 or mov for a video next to them
///   -samples <n>       renders averaged per frame (motion blur and smoother edges)
///   -shutter <0..1>    part of the frame the samples are spread over, default 0.5
///   -warmup <n>        frames rendered and discarded before the first frame
///   -cutWarmup <n>     frames rendered and discarded after each camera cut
///   -cvars "A=1;B=2"   console variables for the length of the render
///   -noFrames          with a video format: keep only the video
class PL_SEQUENCER_DLL plSequenceRenderQueue
{
public:
  plDynamicArray<plSequenceRenderJob> m_Jobs;

  void Save(plStreamWriter& inout_stream) const;
  plResult Load(plStreamReader& inout_stream);

  plResult SaveFile(plStringView sFile) const;
  plResult LoadFile(plStringView sFile);

  /// \brief Whether the command line asks for an offline render at all.
  static bool IsRenderRequested(const plCommandLineUtils& cmd);

  /// \brief Builds the jobs a command line asks for: the one sequence it names, or the queue file it names with the
  /// other options applied on top of every job.
  ///
  /// Fails with a readable reason in \a out_sError when the options do not describe a render.
  static plResult JobsFromCommandLine(const plCommandLineUtils& cmd, plDynamicArray<plSequenceRenderJob>& out_jobs, plStringBuilder& out_sError);

  /// \brief Applies the per-job options of a command line (-res, -fps, -range, -format, -samples ...) to \a ref_job.
  static plResult ApplyCommandLineOptions(const plCommandLineUtils& cmd, plSequenceRenderJob& ref_job, plStringBuilder& out_sError);

  /// \brief The command line that renders \a job, as the Render Queue tab shows it.
  static void MakeCommandLine(const plSequenceRenderJob& job, plStringView sProject, plStringBuilder& out_sCommandLine);

  /// \brief Splits "Name=Value". False when there is no name or no '='.
  static bool ParseCVarAssignment(plStringView sAssignment, plStringBuilder& out_sName, plStringBuilder& out_sValue);

  /// \brief Parses "1920x1080". False when it is not two positive numbers.
  static bool ParseResolution(plStringView sText, plUInt32& out_uiWidth, plUInt32& out_uiHeight);
};

/// \brief Console variables changed for a render, and their values from before.
class PL_SEQUENCER_DLL plSequenceCVarOverrides
{
public:
  ~plSequenceCVarOverrides();

  /// \brief Sets every "Name=Value". Unknown names and unparsable values are reported and skipped.
  void Apply(plArrayPtr<const plString> assignments);

  /// \brief Puts every changed variable back.
  void Restore();

private:
  struct Entry
  {
    plString m_sName;
    plString m_sOriginal;
  };

  plDynamicArray<Entry> m_Entries;
};
