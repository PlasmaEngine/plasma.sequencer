using PlasmaBuild.Core.Configuration;
using PlasmaBuild.Core.Rules;

public class SequencerTestModule : ModuleRules
{
    public SequencerTestModule(BuildContext context) : base(context)
    {
        PlasmaPackageSdk.ConfigurePackageModule(this, context, "Tests/SequencerTest", "SequencerTestPCH.h", "BUILDSYSTEM_BUILDING_SEQUENCERTEST_LIB");
        PlasmaPackageSdk.AddPackagePluginImport(this, context, "Source/SequencerPlugin", "plSequencerPlugin");
    }
}
