# Texture Cooked Base-State Fixtures

`CookedPackages/Game/` contains three source-free DAST v20 Win64 Game packages.
Each concrete texture class declares its native `PlatformData`. The 2×1
Texture2D and six 1×1 cube faces store their payloads inline. The 65³ R8
volume uses an external `VolumeTexture.dbulk` file.

## Regeneration

The opt-in [generator](../../Private/Texture/TextureCookedBaseStateTests.cpp)
constructs the sources in memory and publishes them through the engine Cook
path. Run it from the repository root in PowerShell.

```powershell
$env:GTEST_ALSO_RUN_DISABLED_TESTS = '1'
$env:DURIN_TEST_KEEP_WORK = '1'
try {
    .\DevTool.bat test TextureTests TextureFixtureGeneration.DISABLED_CookBaseState
} finally {
    Remove-Item Env:GTEST_ALSO_RUN_DISABLED_TESTS, Env:DURIN_TEST_KEEP_WORK
}
```

After a passing run, open `TextureCookedBaseState/Cooked/Content/Game/` under
the retained work directory printed by the runner. Copy the three `.dasset`
files and `VolumeTexture.dbulk` together into `CookedPackages/Game/`. The
consumer tests create their own manifest. Verify the deployed copies with
`.\DevTool.bat test TextureTests FTextureCookedBaseStateTests.*`.
