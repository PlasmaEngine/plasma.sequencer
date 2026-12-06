#include <SequencerPlugin/SequencerPluginPCH.h>

#include <Foundation/Configuration/CVar.h>
#include <Foundation/IO/FileSystem/FileReader.h>
#include <Foundation/IO/FileSystem/FileWriter.h>
#include <Foundation/IO/OpenDdlReader.h>
#include <Foundation/IO/OpenDdlUtils.h>
#include <Foundation/IO/OpenDdlWriter.h>
#include <Foundation/Utilities/CommandLineUtils.h>
#include <Foundation/Utilities/ConversionUtils.h>
#include <SequencerPlugin/Capture/SequenceRenderQueue.h>

namespace
{
  plStringView ReadString(const plOpenDdlReaderElement* pParent, plStringView sName, plStringView sDefault = {})
  {
    const plOpenDdlReaderElement* pElement = pParent->FindChildOfType(plOpenDdlPrimitiveType::String, sName);
    return pElement != nullptr ? pElement->GetPrimitivesString()[0] : sDefault;
  }

  plUInt32 ReadUInt(const plOpenDdlReaderElement* pParent, plStringView sName, plUInt32 uiDefault)
  {
    const plOpenDdlReaderElement* pElement = pParent->FindChildOfType(plOpenDdlPrimitiveType::UInt32, sName);
    return pElement != nullptr ? pElement->GetPrimitivesUInt32()[0] : uiDefault;
  }

  plUInt64 ReadUInt64(const plOpenDdlReaderElement* pParent, plStringView sName, plUInt64 uiDefault)
  {
    const plOpenDdlReaderElement* pElement = pParent->FindChildOfType(plOpenDdlPrimitiveType::UInt64, sName);
    return pElement != nullptr ? pElement->GetPrimitivesUInt64()[0] : uiDefault;
  }

  bool ReadBool(const plOpenDdlReaderElement* pParent, plStringView sName, bool bDefault)
  {
    const plOpenDdlReaderElement* pElement = pParent->FindChildOfType(plOpenDdlPrimitiveType::Bool, sName);
    return pElement != nullptr ? pElement->GetPrimitivesBool()[0] : bDefault;
  }

  float ReadFloat(const plOpenDdlReaderElement* pParent, plStringView sName, float fDefault)
  {
    const plOpenDdlReaderElement* pElement = pParent->FindChildOfType(plOpenDdlPrimitiveType::Float, sName);
    return pElement != nullptr ? pElement->GetPrimitivesFloat()[0] : fDefault;
  }

  /// "mp4" and "mov" pick a video codec; the frame formats pick how the numbered frames are written.
  bool ApplyFormat(plStringView sFormat, plSequenceCaptureDesc& ref_capture)
  {
    plSequenceFrameFormat::Enum frameFormat;
    if (plSequenceFrameFormat::FromString(sFormat, frameFormat))
    {
      ref_capture.m_FrameFormat = frameFormat;
      ref_capture.m_bWriteFrames = true;
      return true;
    }

    if (sFormat.IsEqual_NoCase("mp4"))
    {
      ref_capture.m_bEncodeVideo = true;
      ref_capture.m_Codec = plSequenceVideoCodec::H264;
      return true;
    }

    if (sFormat.IsEqual_NoCase("mov"))
    {
      ref_capture.m_bEncodeVideo = true;
      ref_capture.m_Codec = plSequenceVideoCodec::ProRes;
      return true;
    }

    return false;
  }
} // namespace

void plSequenceRenderQueue::Save(plStreamWriter& inout_stream) const
{
  plOpenDdlWriter writer;
  writer.SetOutputStream(&inout_stream);
  writer.SetCompactMode(false);
  writer.SetPrimitiveTypeStringMode(plOpenDdlWriter::TypeStringMode::Compliant);

  for (const plSequenceRenderJob& job : m_Jobs)
  {
    const plSequenceCaptureDesc& capture = job.m_Capture;

    writer.BeginObject("RenderJob");

    plOpenDdlUtils::StoreString(writer, job.m_sName, "Name");
    plOpenDdlUtils::StoreString(writer, job.m_sSequence, "Sequence");
    plOpenDdlUtils::StoreString(writer, job.m_sScene, "Scene");
    plOpenDdlUtils::StoreBool(writer, job.m_bEnabled, "Enabled");
    plOpenDdlUtils::StoreString(writer, capture.m_sOutputFolder, "Output");
    plOpenDdlUtils::StoreUInt32(writer, capture.m_uiWidth, "Width");
    plOpenDdlUtils::StoreUInt32(writer, capture.m_uiHeight, "Height");
    plOpenDdlUtils::StoreUInt32(writer, capture.m_uiFramesPerSecond, "FramesPerSecond");
    plOpenDdlUtils::StoreUInt64(writer, capture.m_uiStartTick, "StartTick");
    plOpenDdlUtils::StoreUInt64(writer, capture.m_uiEndTick, "EndTick");
    plOpenDdlUtils::StoreBool(writer, capture.m_bWriteFrames, "WriteFrames");
    plOpenDdlUtils::StoreString(writer, plSequenceFrameFormat::GetExtension(capture.m_FrameFormat), "FrameFormat");
    plOpenDdlUtils::StoreString(writer, capture.m_sFilePrefix, "FilePrefix");
    plOpenDdlUtils::StoreBool(writer, capture.m_bEncodeVideo, "EncodeVideo");
    plOpenDdlUtils::StoreUInt32(writer, capture.m_EncoderKind.GetValue(), "Encoder");
    plOpenDdlUtils::StoreUInt32(writer, capture.m_Codec.GetValue(), "Codec");
    plOpenDdlUtils::StoreUInt32(writer, capture.m_Quality.GetValue(), "Quality");
    plOpenDdlUtils::StoreUInt32(writer, capture.m_uiBitRate, "BitRate");
    plOpenDdlUtils::StoreUInt32(writer, capture.m_uiSamplesPerFrame, "Samples");
    plOpenDdlUtils::StoreFloat(writer, capture.m_fShutter, "Shutter");
    plOpenDdlUtils::StoreUInt32(writer, capture.m_uiWarmUpFramesAtStart, "WarmUp");
    plOpenDdlUtils::StoreUInt32(writer, capture.m_uiWarmUpFramesPerCut, "CutWarmUp");

    for (const plString& sCVar : job.m_CVars)
    {
      plOpenDdlUtils::StoreString(writer, sCVar, "CVar");
    }

    writer.EndObject();
  }
}

plResult plSequenceRenderQueue::Load(plStreamReader& inout_stream)
{
  m_Jobs.Clear();

  plOpenDdlReader reader;
  if (reader.ParseDocument(inout_stream).Failed())
    return PL_FAILURE;

  const plOpenDdlReaderElement* pRoot = reader.GetRootElement();
  if (pRoot == nullptr)
    return PL_SUCCESS; // an empty file is an empty queue

  for (const plOpenDdlReaderElement* pJob = pRoot->GetFirstChild(); pJob != nullptr; pJob = pJob->GetSibling())
  {
    if (!pJob->IsCustomType("RenderJob"))
      continue;

    plSequenceRenderJob& job = m_Jobs.ExpandAndGetRef();
    plSequenceCaptureDesc& capture = job.m_Capture;

    job.m_sName = ReadString(pJob, "Name");
    job.m_sSequence = ReadString(pJob, "Sequence");
    job.m_sScene = ReadString(pJob, "Scene");
    job.m_bEnabled = ReadBool(pJob, "Enabled", true);
    capture.m_sOutputFolder = ReadString(pJob, "Output");
    capture.m_uiWidth = ReadUInt(pJob, "Width", capture.m_uiWidth);
    capture.m_uiHeight = ReadUInt(pJob, "Height", capture.m_uiHeight);
    capture.m_uiFramesPerSecond = ReadUInt(pJob, "FramesPerSecond", capture.m_uiFramesPerSecond);
    capture.m_uiStartTick = ReadUInt64(pJob, "StartTick", 0);
    capture.m_uiEndTick = ReadUInt64(pJob, "EndTick", 0);
    capture.m_bWriteFrames = ReadBool(pJob, "WriteFrames", true);

    plSequenceFrameFormat::Enum frameFormat = plSequenceFrameFormat::Default;
    plSequenceFrameFormat::FromString(ReadString(pJob, "FrameFormat", "png"), frameFormat);
    capture.m_FrameFormat = frameFormat;

    capture.m_sFilePrefix = ReadString(pJob, "FilePrefix", "frame");
    capture.m_bEncodeVideo = ReadBool(pJob, "EncodeVideo", false);
    capture.m_EncoderKind.SetValue(static_cast<plVideoEncoderKind::StorageType>(ReadUInt(pJob, "Encoder", capture.m_EncoderKind.GetValue())));
    capture.m_Codec.SetValue(static_cast<plSequenceVideoCodec::StorageType>(ReadUInt(pJob, "Codec", capture.m_Codec.GetValue())));
    capture.m_Quality.SetValue(static_cast<plVideoQuality::StorageType>(ReadUInt(pJob, "Quality", capture.m_Quality.GetValue())));
    capture.m_uiBitRate = ReadUInt(pJob, "BitRate", capture.m_uiBitRate);
    capture.m_uiSamplesPerFrame = static_cast<plUInt8>(plMath::Clamp<plUInt32>(ReadUInt(pJob, "Samples", 1), 1, 255));
    capture.m_fShutter = plMath::Clamp(ReadFloat(pJob, "Shutter", 0.5f), 0.0f, 1.0f);
    capture.m_uiWarmUpFramesAtStart = static_cast<plUInt16>(plMath::Min<plUInt32>(ReadUInt(pJob, "WarmUp", 0), 65535));
    capture.m_uiWarmUpFramesPerCut = static_cast<plUInt8>(plMath::Min<plUInt32>(ReadUInt(pJob, "CutWarmUp", 2), 255));

    for (const plOpenDdlReaderElement* pChild = pJob->GetFirstChild(); pChild != nullptr; pChild = pChild->GetSibling())
    {
      if (pChild->GetPrimitivesType() == plOpenDdlPrimitiveType::String && pChild->GetName() == "CVar" && pChild->GetNumPrimitives() > 0)
        job.m_CVars.PushBack(pChild->GetPrimitivesString()[0]);
    }
  }

  return PL_SUCCESS;
}

plResult plSequenceRenderQueue::SaveFile(plStringView sFile) const
{
  plFileWriter file;
  PL_SUCCEED_OR_RETURN(file.Open(sFile));

  Save(file);
  file.Close();

  return PL_SUCCESS;
}

plResult plSequenceRenderQueue::LoadFile(plStringView sFile)
{
  plFileReader file;
  PL_SUCCEED_OR_RETURN(file.Open(sFile));

  return Load(file);
}

bool plSequenceRenderQueue::IsRenderRequested(const plCommandLineUtils& cmd)
{
  return cmd.GetOptionIndex("-renderSequence") >= 0 || cmd.GetOptionIndex("-renderQueue") >= 0;
}

bool plSequenceRenderQueue::ParseCVarAssignment(plStringView sAssignment, plStringBuilder& out_sName, plStringBuilder& out_sValue)
{
  const char* szEquals = sAssignment.FindSubString("=");
  if (szEquals == nullptr)
    return false;

  out_sName = plStringView(sAssignment.GetStartPointer(), szEquals);
  out_sValue = plStringView(szEquals + 1, sAssignment.GetEndPointer());
  out_sName.Trim(" \t\"");
  out_sValue.Trim(" \t\"");

  return !out_sName.IsEmpty();
}

bool plSequenceRenderQueue::ParseResolution(plStringView sText, plUInt32& out_uiWidth, plUInt32& out_uiHeight)
{
  plStringBuilder s = sText;
  s.ToLower();

  const char* szSeparator = s.FindSubString("x");
  if (szSeparator == nullptr)
    return false;

  plUInt32 uiWidth = 0;
  plUInt32 uiHeight = 0;

  if (plConversionUtils::StringToUInt(plStringView(s.GetData(), szSeparator), uiWidth).Failed() ||
      plConversionUtils::StringToUInt(plStringView(szSeparator + 1), uiHeight).Failed() || uiWidth == 0 || uiHeight == 0)
    return false;

  out_uiWidth = uiWidth;
  out_uiHeight = uiHeight;
  return true;
}

plResult plSequenceRenderQueue::ApplyCommandLineOptions(const plCommandLineUtils& cmd, plSequenceRenderJob& ref_job, plStringBuilder& out_sError)
{
  plSequenceCaptureDesc& capture = ref_job.m_Capture;

  if (cmd.GetOptionIndex("-res") >= 0)
  {
    if (!ParseResolution(cmd.GetStringOption("-res"), capture.m_uiWidth, capture.m_uiHeight))
    {
      out_sError.SetFormat("-res '{0}' is not a resolution. Write it as 1920x1080.", cmd.GetStringOption("-res"));
      return PL_FAILURE;
    }
  }

  if (cmd.GetOptionIndex("-fps") >= 0)
  {
    capture.m_uiFramesPerSecond = cmd.GetUIntOption("-fps", capture.m_uiFramesPerSecond);

    if (capture.m_uiFramesPerSecond == 0 || capture.m_uiFramesPerSecond > plSequenceTicksPerSecond)
    {
      out_sError.SetFormat("-fps {0} cannot be rendered.", capture.m_uiFramesPerSecond);
      return PL_FAILURE;
    }
  }

  if (cmd.GetOptionIndex("-range") >= 0)
  {
    // in output frames, because that is how a shot list names a range
    const plStringView sRange = cmd.GetStringOption("-range");
    const char* szSeparator = sRange.FindSubString("-");

    plUInt32 uiFirst = 0;
    plUInt32 uiLast = 0;

    if (szSeparator == nullptr || plConversionUtils::StringToUInt(plStringView(sRange.GetStartPointer(), szSeparator), uiFirst).Failed() ||
        plConversionUtils::StringToUInt(plStringView(szSeparator + 1, sRange.GetEndPointer()), uiLast).Failed() || uiLast < uiFirst)
    {
      out_sError.SetFormat("-range '{0}' is not a frame range. Write it as 0-240.", sRange);
      return PL_FAILURE;
    }

    const plUInt64 uiTicksPerFrame = plMath::Max<plUInt64>(1, plSequenceTicksPerSecond / plMath::Max<plUInt32>(1, capture.m_uiFramesPerSecond));
    capture.m_uiStartTick = uiFirst * uiTicksPerFrame;
    capture.m_uiEndTick = (static_cast<plUInt64>(uiLast) + 1) * uiTicksPerFrame; // the last frame is rendered too
  }

  if (cmd.GetOptionIndex("-format") >= 0)
  {
    const plUInt32 uiFormats = cmd.GetStringOptionArguments("-format");
    for (plUInt32 i = 0; i < uiFormats; ++i)
    {
      if (!ApplyFormat(cmd.GetStringOption("-format", i), capture))
      {
        out_sError.SetFormat("-format '{0}' is not known. Use png, exr, jpg, mp4 or mov.", cmd.GetStringOption("-format", i));
        return PL_FAILURE;
      }
    }
  }

  if (cmd.GetBoolOption("-noFrames"))
  {
    if (!capture.m_bEncodeVideo)
    {
      out_sError = "-noFrames needs a video format (-format mp4 or mov), or the render would write nothing.";
      return PL_FAILURE;
    }

    capture.m_bWriteFrames = false;
  }

  if (cmd.GetOptionIndex("-samples") >= 0)
    capture.m_uiSamplesPerFrame = static_cast<plUInt8>(plMath::Clamp<plUInt32>(cmd.GetUIntOption("-samples", 1), 1, 255));

  if (cmd.GetOptionIndex("-shutter") >= 0)
    capture.m_fShutter = plMath::Clamp(static_cast<float>(cmd.GetFloatOption("-shutter", 0.5)), 0.0f, 1.0f);

  if (cmd.GetOptionIndex("-warmup") >= 0)
    capture.m_uiWarmUpFramesAtStart = static_cast<plUInt16>(plMath::Min<plUInt32>(cmd.GetUIntOption("-warmup", 0), 65535));

  if (cmd.GetOptionIndex("-cutWarmup") >= 0)
    capture.m_uiWarmUpFramesPerCut = static_cast<plUInt8>(plMath::Min<plUInt32>(cmd.GetUIntOption("-cutWarmup", 2), 255));

  if (cmd.GetOptionIndex("-cvars") >= 0)
  {
    plStringBuilder sAll = cmd.GetStringOption("-cvars");

    plHybridArray<plStringView, 8> parts;
    sAll.Split(false, parts, ";");

    for (plStringView sPart : parts)
    {
      plStringBuilder sName, sValue;
      if (!ParseCVarAssignment(sPart, sName, sValue))
      {
        out_sError.SetFormat("-cvars entry '{0}' is not Name=Value.", sPart);
        return PL_FAILURE;
      }

      plStringBuilder sAssignment;
      sAssignment.Set(sName, "=", sValue);
      ref_job.m_CVars.PushBack(sAssignment);
    }
  }

  return PL_SUCCESS;
}

plResult plSequenceRenderQueue::JobsFromCommandLine(const plCommandLineUtils& cmd, plDynamicArray<plSequenceRenderJob>& out_jobs, plStringBuilder& out_sError)
{
  out_jobs.Clear();
  out_sError.Clear();

  const plStringView sOut = cmd.GetStringOption("-out");

  if (cmd.GetOptionIndex("-renderQueue") >= 0)
  {
    const plStringView sQueueFile = cmd.GetStringOption("-renderQueue");

    plSequenceRenderQueue queue;
    if (sQueueFile.IsEmpty() || queue.LoadFile(sQueueFile).Failed())
    {
      out_sError.SetFormat("The render queue '{0}' could not be read.", sQueueFile);
      return PL_FAILURE;
    }

    for (plSequenceRenderJob& job : queue.m_Jobs)
    {
      if (!job.m_bEnabled)
        continue;

      PL_SUCCEED_OR_RETURN(ApplyCommandLineOptions(cmd, job, out_sError));

      if (!sOut.IsEmpty())
      {
        // one folder per job, or the jobs would overwrite each other's frames
        plStringBuilder sFolder = sOut;
        sFolder.AppendPath(job.m_sName.IsEmpty() ? plStringView("Job") : job.m_sName.GetView());
        job.m_Capture.m_sOutputFolder = sFolder;
      }

      if (job.m_Capture.m_sOutputFolder.IsEmpty())
      {
        out_sError.SetFormat("The job '{0}' has no output folder. Give it one in the queue, or pass -out.", job.m_sName);
        return PL_FAILURE;
      }

      out_jobs.PushBack(job);
    }

    if (out_jobs.IsEmpty())
    {
      out_sError.SetFormat("The render queue '{0}' has no enabled jobs.", sQueueFile);
      return PL_FAILURE;
    }

    return PL_SUCCESS;
  }

  if (cmd.GetOptionIndex("-renderSequence") >= 0)
  {
    plSequenceRenderJob job;
    job.m_sSequence = cmd.GetStringOption("-renderSequence");
    job.m_sScene = cmd.GetStringOption("-scene");
    job.m_sName = plPathUtils::GetFileName(job.m_sSequence);
    job.m_Capture.m_sOutputFolder = sOut;

    if (job.m_sSequence.IsEmpty())
    {
      out_sError = "-renderSequence needs the sequence to render.";
      return PL_FAILURE;
    }

    if (sOut.IsEmpty())
    {
      out_sError = "-renderSequence needs an output folder: pass -out <folder>.";
      return PL_FAILURE;
    }

    PL_SUCCEED_OR_RETURN(ApplyCommandLineOptions(cmd, job, out_sError));

    out_jobs.PushBack(job);
    return PL_SUCCESS;
  }

  out_sError = "No render was asked for: pass -renderSequence or -renderQueue.";
  return PL_FAILURE;
}

void plSequenceRenderQueue::MakeCommandLine(const plSequenceRenderJob& job, plStringView sProject, plStringBuilder& out_sCommandLine)
{
  const plSequenceCaptureDesc& capture = job.m_Capture;

  out_sCommandLine.SetFormat("Player.exe -project \"{0}\"", sProject);

  if (!job.m_sScene.IsEmpty())
    out_sCommandLine.AppendFormat(" -scene \"{0}\"", job.m_sScene);

  out_sCommandLine.AppendFormat(" -renderSequence \"{0}\" -out \"{1}\" -res {2}x{3} -fps {4}", job.m_sSequence, capture.m_sOutputFolder, capture.m_uiWidth,
    capture.m_uiHeight, capture.m_uiFramesPerSecond);

  if (capture.m_uiEndTick > capture.m_uiStartTick)
  {
    const plUInt64 uiTicksPerFrame = plMath::Max<plUInt64>(1, plSequenceTicksPerSecond / plMath::Max<plUInt32>(1, capture.m_uiFramesPerSecond));
    out_sCommandLine.AppendFormat(" -range {0}-{1}", capture.m_uiStartTick / uiTicksPerFrame, (capture.m_uiEndTick - 1) / uiTicksPerFrame);
  }

  out_sCommandLine.Append(" -format ");

  if (capture.m_bWriteFrames || !capture.m_bEncodeVideo)
    out_sCommandLine.Append(plSequenceFrameFormat::GetExtension(capture.m_FrameFormat));

  if (capture.m_bEncodeVideo)
  {
    if (capture.m_bWriteFrames)
      out_sCommandLine.Append(" ");

    out_sCommandLine.Append(capture.m_Codec == plSequenceVideoCodec::ProRes ? "mov" : "mp4");

    if (!capture.m_bWriteFrames)
      out_sCommandLine.Append(" -noFrames");
  }

  if (capture.m_uiSamplesPerFrame > 1)
    out_sCommandLine.AppendFormat(" -samples {0} -shutter {1}", capture.m_uiSamplesPerFrame, plArgF(capture.m_fShutter, 2));

  if (capture.m_uiWarmUpFramesAtStart > 0)
    out_sCommandLine.AppendFormat(" -warmup {0}", capture.m_uiWarmUpFramesAtStart);

  if (capture.m_uiWarmUpFramesPerCut != 2)
    out_sCommandLine.AppendFormat(" -cutWarmup {0}", capture.m_uiWarmUpFramesPerCut);

  if (!job.m_CVars.IsEmpty())
  {
    out_sCommandLine.Append(" -cvars \"");

    for (plUInt32 i = 0; i < job.m_CVars.GetCount(); ++i)
    {
      if (i > 0)
        out_sCommandLine.Append(";");

      out_sCommandLine.Append(job.m_CVars[i].GetView());
    }

    out_sCommandLine.Append("\"");
  }
}

//////////////////////////////////////////////////////////////////////////

plSequenceCVarOverrides::~plSequenceCVarOverrides()
{
  Restore();
}

namespace
{
  /// Sets a console variable from text. Returns false when the text is not a value of the variable's type.
  bool SetCVarFromString(plCVar* pCVar, plStringView sValue)
  {
    switch (pCVar->GetType())
    {
      case plCVarType::Float:
      {
        double fValue = 0.0;
        if (plConversionUtils::StringToFloat(sValue, fValue).Failed())
          return false;

        *static_cast<plCVarFloat*>(pCVar) = static_cast<float>(fValue);
        return true;
      }

      case plCVarType::Int:
      {
        plInt32 iValue = 0;
        if (plConversionUtils::StringToInt(sValue, iValue).Failed())
          return false;

        *static_cast<plCVarInt*>(pCVar) = iValue;
        return true;
      }

      case plCVarType::Bool:
      {
        bool bValue = false;
        if (plConversionUtils::StringToBool(sValue, bValue).Failed())
          return false;

        *static_cast<plCVarBool*>(pCVar) = bValue;
        return true;
      }

      case plCVarType::String:
        *static_cast<plCVarString*>(pCVar) = sValue;
        return true;

      default:
        return false;
    }
  }

  void GetCVarAsString(plCVar* pCVar, plStringBuilder& out_sValue)
  {
    switch (pCVar->GetType())
    {
      case plCVarType::Float:
        out_sValue.SetFormat("{0}", static_cast<plCVarFloat*>(pCVar)->GetValue());
        break;
      case plCVarType::Int:
        out_sValue.SetFormat("{0}", static_cast<plCVarInt*>(pCVar)->GetValue());
        break;
      case plCVarType::Bool:
        out_sValue = static_cast<plCVarBool*>(pCVar)->GetValue() ? "true" : "false";
        break;
      case plCVarType::String:
        out_sValue = static_cast<plCVarString*>(pCVar)->GetValue().GetView();
        break;
      default:
        out_sValue.Clear();
        break;
    }
  }
} // namespace

void plSequenceCVarOverrides::Apply(plArrayPtr<const plString> assignments)
{
  for (const plString& sAssignment : assignments)
  {
    plStringBuilder sName, sValue;
    if (!plSequenceRenderQueue::ParseCVarAssignment(sAssignment, sName, sValue))
    {
      plLog::Warning("Sequence render: '{0}' is not Name=Value, so it is ignored.", sAssignment);
      continue;
    }

    plCVar* pCVar = plCVar::FindCVarByName(sName);
    if (pCVar == nullptr)
    {
      plLog::Warning("Sequence render: there is no console variable '{0}'.", sName);
      continue;
    }

    plStringBuilder sOriginal;
    GetCVarAsString(pCVar, sOriginal);

    if (!SetCVarFromString(pCVar, sValue))
    {
      plLog::Warning("Sequence render: '{0}' is not a value '{1}' can take.", sValue, sName);
      continue;
    }

    Entry& entry = m_Entries.ExpandAndGetRef();
    entry.m_sName = sName;
    entry.m_sOriginal = sOriginal;
  }
}

void plSequenceCVarOverrides::Restore()
{
  // newest first, so a variable set twice ends on the value it had before the first
  for (plUInt32 i = m_Entries.GetCount(); i > 0; --i)
  {
    const Entry& entry = m_Entries[i - 1];

    if (plCVar* pCVar = plCVar::FindCVarByName(entry.m_sName))
    {
      SetCVarFromString(pCVar, entry.m_sOriginal);
    }
  }

  m_Entries.Clear();
}

PL_STATICLINK_FILE(SequencerPlugin, SequencerPlugin_Capture_Implementation_SequenceRenderQueue);
