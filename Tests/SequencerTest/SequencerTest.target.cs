using PlasmaBuild.Core.Configuration;
using PlasmaBuild.Core.Rules;

/// Headless checks for the sequence format, the player and the offline render stepper. A console program without a
/// window: run it with the SDK's Binaries/<platform>_<config> directory on PATH.
public class SequencerTestTarget : TargetRules
{
    public SequencerTestTarget(BuildContext context) : base(context)
    {
        Type = TargetType.Executable;
        OutputName = "SequencerTest";
        OutputDirectory = PlasmaPackageSdk.PackageBinaryDirectory(context);
        UsePCHFiles = false;
        UseUnityBuild = false;
        TargetDependencies.Add("SequencerPlugin");
        ExtraModules.Add("SequencerTestModule");
    }
}
