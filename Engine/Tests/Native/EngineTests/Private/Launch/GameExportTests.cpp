#include "NativeCookFixture.h"
#include "GameExport.h"
#include "Asset/Cook.h"
#include "Json/Json.h"
#include "Misc/RuntimePaths.h"
#include "Misc/Version.h"
#include "Plugins/PluginResolution.h"
#include "Misc/FileHelper.h"
#include "Plugins/PluginCook.h"
#include "Modules/ModuleManager.h"
#include "NativeTestSupport.h"
#include <gtest/gtest.h>
#if defined(__APPLE__)
#include <mach-o/loader.h>
#endif

namespace Durin
{
    TEST(FGameExportModuleLifecycleTests, LoadsRegisteredToolsModule)
    {
        EXPECT_NE(FModuleManager::Get().LoadModule("GameExport"),nullptr);
    }
    namespace
    {
        auto Write(const std::filesystem::path& File,std::string_view Text) -> void
        { std::filesystem::create_directories(File.parent_path()); std::ofstream(File,std::ios::binary).write(Text.data(),static_cast<std::streamsize>(Text.size())); }
        auto EmptyPE() -> std::string
        {
            std::string B(512,'\0');
            const auto Put=[&](size_t O,uint32 Value,size_t Size){std::memcpy(B.data()+O,&Value,Size);};
            Put(0,0x5a4d,2); Put(0x3c,64,4); Put(64,0x4550,4); Put(68,0x8664,2); Put(64+20,240,2); Put(88,0x20b,2);
            return B;
        }
        auto ImportPE(bool Delay) -> std::string
        {
            std::string B(1024,'\0');
            const auto Put=[&](size_t O,uint32 V,size_t N){std::memcpy(B.data()+O,&V,N);};
            Put(0,0x5a4d,2); Put(0x3c,128,4); Put(128,0x4550,4); Put(132,0x8664,2); Put(134,1,2); Put(148,240,2); Put(152,0x20b,2);
            Put(152+240+8,512,4); Put(152+240+12,0x1000,4); Put(152+240+16,512,4); Put(152+240+20,512,4);
            Put(152+112+(Delay?13:1)*8,0x1000,4); Put(152+112+(Delay?13:1)*8+4,64,4);
            Put(512+(Delay?4:12),0x1080,4); if (Delay) Put(512,1,4);
            std::memcpy(B.data()+640,"leaf.dll",9); return B;
        }
        class FGameExportTests : public testing::Test
        {
        protected:
            std::filesystem::path Root,Engine,Cook,Output,Runtime,Project;
            FJsonDocument Request,Receipt;
            std::vector<std::string> Events;
            void SetUp() override
            {
                Root=Testing::CreateTestFixtureDirectory("GameExport"); Engine=Root/"source/Engine";
                Project=Root/"source/Example/Example.dproject"; Cook=Root/"cook"; Output=Root/"output";
                Runtime=Engine/"Binaries/Win64/Debug/Runtime/DurinGame";
                Write(Engine/"Engine.dproject",R"({"ProjectName":"Engine","BaseModules":[]})");
                Write(Project,R"({"ProjectName":"Example","BaseModules":[]})");
                Write(Root/"source/Durin.dworkspace",R"({"Projects":["Engine/Engine.dproject","Example/Example.dproject"]})");
                Write(Runtime/"DurinGame.exe",EmptyPE()); Write(Runtime/"DurinGame-Core.dll",EmptyPE());
                const auto Policy=Engine/"Source/Developer/GameExport/Contracts/win64-system-v1.json";
                std::filesystem::create_directories(Policy.parent_path()); std::filesystem::copy_file(DURIN_EXPORT_SYSTEM_POLICY,Policy);
                FPluginResolveRequest Resolve; Resolve.EngineRoot=Engine; Resolve.ProjectFile=Project;
                Resolve.ProjectFiles={Engine/"Engine.dproject",Project}; Resolve.RuntimeVariant="DurinGame";
                const auto Selection=ResolvePlugins(Resolve); ASSERT_TRUE(Selection) << Selection.error();
                FJsonDocument Snapshot; auto S=Snapshot.GetMutableRoot(); S.EnsureObject(); S.SetChildValue("SchemaVersion",2);
                S.SetChildValue("EngineVersion",GetEngineVersionString()); S.SetChildValue("Platform","Win64"); S.SetChildValue("Architecture","x64"); S.SetChildValue("Configuration","Debug"); S.SetChildValue("ToolchainABI","fixture-abi");
                S.SetChildValue("Selection",Selection->ManifestJson); S.SetChildValue("ProjectDescriptor",R"({"ProjectName":"Example","BaseModules":[]})");
                S.SetChildValue("PluginStartupConfig","{}");
                S.SetChildValue("EngineGameDefaults","{}\n"); S.SetChildValue("Project.yaml","{}\n"); S.SetChildValue("DurinGame.yaml","{}\n"); S.AddArray("Mounts");
                Write(Cook/"Metadata/ExportEvidence.json",Snapshot.ToString()); Write(Cook/"Content/Shaders/ShaderLibrary.dslb","fixture shader");
                FJsonDocument Backend; auto B=Backend.GetMutableRoot(); B.EnsureObject(); B.SetChildValue("SchemaVersion",1); B.SetChildValue("Kind","source-stage"); B.SetChildValue("TargetReceipt",(Root/"build/TargetReceipt.json").generic_string()); B.SetChildValue("ArtifactsRoot",(Root/"build").generic_string()); B.SetChildValue("DependenciesRoot",Engine.generic_string());
                Backend.SaveToFile((Root/"backend.json").generic_string());
                ASSERT_TRUE(Receipt.Parse(R"({"SchemaVersion":2,"Status":"succeeded","Identity":{"EngineBuild":"fixture","Project":"Example","Platform":"Win64","Architecture":"x64","Configuration":"Debug","RuntimeVariant":"DurinGame","ToolchainABI":"fixture-abi","Target":"DurinLauncher"},"Products":[],"Modules":[],"Inputs":[],"SelectionFingerprint":"fixture","BuildInputs":[],"Prerequisites":{"SystemPolicy":"win64-system-v1","CRT":"developer-debug-crt","MinimumVersion":"14.44.0.0","Provenance":"fixture-abi","License":"fixture"}})"));
                AddNativeModule("Core","Engine"); AddNativeModule("DurinLauncher","Engine").GetRef("Linked").AppendValue("Core");
                AddNativeProduct("Core",Runtime/"DurinGame-Core.dll","Binaries/Win64/DurinGame-Core.dll","NativeLibrary");
                AddNativeProduct("DurinLauncher",Runtime/"DurinGame.exe","Binaries/Win64/Example.exe","Executable"); PublishReceipt(); CommitCook();
                auto R=Request.GetMutableRoot(); R.EnsureObject(); R.SetChildValue("ProtocolVersion",1); R.SetChildValue("Kind","request"); R.SetChildValue("RequestId","Test1"); R.SetChildValue("Operation","stage");
                R.SetChildValue("ProjectFile",Project.generic_string()); R.SetChildValue("EngineRoot",Engine.generic_string()); R.SetChildValue("Platform","Win64"); R.SetChildValue("Configuration","Debug"); R.SetChildValue("Output",Output.generic_string()); R.SetChildValue("Backend","source"); R.SetChildValue("BackendMetadata",(Root/"backend.json").generic_string()); R.SetChildValue("Build","reuse"); R.SetChildValue("Cook","reuse"); R.SetChildValue("Verify",false); R.SetChildValue("Archive",false); R.SetChildValue("CookDirectory",Cook.generic_string());
            }
            auto AddNativeModule(std::string_view Name,std::string_view Owner) -> FJsonNodeRef
            {
                auto M=Receipt.GetMutableRoot().GetRef("Modules").AppendObject(); M.SetChildValue("Name",Name); M.SetChildValue("Owner",Owner); M.SetChildValue("Host","Runtime");
                M.AddArray("Linked"); M.AddArray("Dynamic"); M.AddArray("RuntimeFiles"); return M;
            }
            auto NativeModule(std::string_view Name) -> FJsonNodeRef
            {
                auto Modules=Receipt.GetMutableRoot().GetRef("Modules");
                for(size_t I=0;I<Modules.Num();++I) if(Modules.GetView(I).GetView("Name").GetString()==Name) return Modules.GetRef(I);
                throw std::runtime_error("Missing fixture module");
            }
            void AddNativeProduct(std::string_view Module,const std::filesystem::path& File,std::string_view Destination,std::string_view Kind)
            {
                auto P=Receipt.GetMutableRoot().GetRef("Products").AppendObject(); P.SetChildValue("Module",Module); P.SetChildValue("Owner",NativeModule(Module).GetView("Owner").GetString()); P.SetChildValue("Host","Runtime");
                auto Source=P.AddObject("Source"); const bool IsEngine=File.generic_string().starts_with(Engine.generic_string()+"/");
                Source.SetChildValue("Root",IsEngine?"Engine":"Artifacts"); Source.SetChildValue("Path",File.lexically_relative(IsEngine?Engine:Root/"build").generic_string());
                P.SetChildValue("Destination",Destination); P.SetChildValue("Kind",Kind); P.SetChildValue("Sha256",FileSha256(File));
                NativeModule(Module).GetRef("RuntimeFiles").AppendValue(Destination);
            }
            void PublishReceipt()
            {
                auto R=Receipt.GetMutableRoot(); auto Products=R.GetRef("Products");
                for(size_t I=0;I<Products.Num();++I) {auto P=Products.GetRef(I); const auto Ref=P.GetView("Source"); P.SetChildValue("Sha256",FileSha256((Ref.GetView("Root").GetString()=="Engine"?Engine:Root/"build")/Ref.GetView("Path").GetString()));}
                R.GetRef("Identity").SetChildValue("EngineBuild",std::string(GetEngineVersionString())+":"+FileSha256(Runtime/"DurinGame-Core.dll"));
                auto Inputs=R.AddArray("Inputs"); std::string Fingerprint;
                for(const auto& [Kind,File]:{std::pair{"Engine",Engine/"Engine.dproject"},std::pair{"Project",Project}})
                {auto I=Inputs.AppendObject(); I.SetChildValue("Root",Kind); I.SetChildValue("Path",File.filename().generic_string()); const auto Hash=FileSha256(File); I.SetChildValue("Sha256",Hash); Fingerprint+=std::string(Kind)+"/"+File.filename().generic_string()+":"+Hash+"\n";}
                R.SetChildValue("InputFingerprint",BytesSha256(std::as_bytes(std::span(Fingerprint.data(),Fingerprint.size()))));
                Write(Root/"build/TargetReceipt.json",Receipt.ToString());
            }
            void CommitCook()
            {
                FJsonDocument TargetEvidence; ASSERT_TRUE(TargetEvidence.LoadFromFile(Cook/"Metadata/ExportEvidence.json"));
                FJsonDocument RuntimeSnapshot; std::string Reason; ASSERT_TRUE(MakeRuntimeCookSnapshot(TargetEvidence.GetRootView(),RuntimeSnapshot,Reason))<<Reason;
                Write(Cook/"Content/RuntimeCook.json",RuntimeSnapshot.ToString());
                FCookManifest CM; CM.TargetPlatform=TargetEvidence.GetRootView().GetView("Platform").GetString()=="MacOS"
                    ? ECookTargetPlatform::MacOS : ECookTargetPlatform::Win64; CM.TargetProfile=ECookTargetProfile::Game;
                for (const auto& [Path,Kind]:{std::pair{"Metadata/ExportEvidence.json",ECookManifestEntryKind::PluginSnapshot},std::pair{"Content/RuntimeCook.json",ECookManifestEntryKind::PluginSnapshot},std::pair{"Content/Shaders/ShaderLibrary.dslb",ECookManifestEntryKind::ShaderLibrary}})
                {
                    const auto Data=FFileHelper::LoadFileToArray(Cook/Path); ASSERT_TRUE(Data);
                    const auto Hash=FXxHash128::HashBuffer(*Data); CM.Entries.push_back({Kind,Path,Data->size(),Hash.HashLow,Hash.HashHigh});
                }
                ASSERT_TRUE(Testing::WriteCookFixtureManifest(Cook, {}, std::move(CM)));
            }
            void TearDown() override { Testing::RemoveTestWorkDirectory(Root); }
            int Attempt=0;
            auto ExecuteFresh() -> int
            {
                Request.GetMutableRoot().SetChildValue("Output",(Root/("attempt-"+std::to_string(++Attempt))).generic_string());
                return Execute();
            }
            auto Execute(const std::function<bool()>& Cancel={},const std::function<void(std::string_view)>& Observe={}) -> int
            { Events.clear(); return ExecuteGameExportRequest(Request.ToString(),Cancel,[&](std::string_view E){Events.emplace_back(E); if (Observe) Observe(E);}); }
        };
    }
#if defined(__APPLE__)
    TEST_F(FGameExportTests, MacStageRequiresRelocatableDeclaredDylibs)
    {
        Request.GetMutableRoot().SetChildValue("Platform","MacOS");
        Write(Engine/"Source/Developer/GameExport/Contracts/macos-system-v1.json",
            R"({"SystemPolicy":"macos-system-v1","SystemLibraryRoots":["/usr/lib/","/System/Library/"]})");
        FPluginResolveRequest Resolve;
        Resolve.EngineRoot=Engine; Resolve.ProjectFile=Project; Resolve.Platform="MacOS";
        Resolve.ProjectFiles={Engine/"Engine.dproject",Project}; Resolve.RuntimeVariant="DurinGame";
        const auto Selection=ResolvePlugins(Resolve);
        ASSERT_TRUE(Selection) << Selection.error();
        FJsonDocument Snapshot;
        ASSERT_TRUE(Snapshot.LoadFromFile(Cook/"Metadata/ExportEvidence.json"));
        auto S=Snapshot.GetMutableRoot();
        S.SetChildValue("Platform","MacOS"); S.SetChildValue("Architecture","arm64");
        S.SetChildValue("Selection",Selection->ManifestJson);
        Write(Cook/"Metadata/ExportEvidence.json",Snapshot.ToString());

        auto R=Receipt.GetMutableRoot();
        R.GetRef("Identity").SetChildValue("Platform","MacOS");
        R.GetRef("Identity").SetChildValue("Architecture","arm64");
        auto Policy=R.AddObject("Prerequisites");
        Policy.SetChildValue("SystemPolicy","macos-system-v1");
        Policy.SetChildValue("Provenance","fixture-abi");
        const auto Bind=[&](size_t Index, const char* Module, const char* Destination) {
            R.GetRef("Products").GetRef(Index).SetChildValue("Destination",Destination);
            NativeModule(Module).GetRef("RuntimeFiles").GetRef(size_t{0}).SetValue(Destination);
        };
        Bind(0,"Core","Binaries/MacOS/libDurinGame-Core.dylib");
        Bind(1,"DurinLauncher","Binaries/MacOS/Example");
        const auto Image=[](uint32 Kind, std::string_view Name) {
            mach_header_64 Header{};
            Header.magic=MH_MAGIC_64; Header.cputype=CPU_TYPE_ARM64; Header.filetype=Kind;
            Header.ncmds=1; Header.sizeofcmds=128;
            dylib_command Load{};
            Load.cmd=LC_LOAD_DYLIB; Load.cmdsize=Header.sizeofcmds; Load.dylib.name.offset=sizeof(Load);
            std::string Bytes(sizeof(Header)+Header.sizeofcmds,'\0');
            std::memcpy(Bytes.data(),&Header,sizeof(Header));
            std::memcpy(Bytes.data()+sizeof(Header),&Load,sizeof(Load));
            Bytes.replace(sizeof(Header)+sizeof(Load),Name.size(),Name);
            return Bytes;
        };
        Write(Runtime/"DurinGame-Core.dll",Image(MH_DYLIB,"/usr/lib/libSystem.B.dylib"));
        Write(Runtime/"DurinGame.exe",Image(MH_EXECUTE,"@rpath/libDurinGame-Core.dylib"));
        PublishReceipt(); CommitCook();
        ASSERT_EQ(Execute(),0) << Events.back();
        EXPECT_TRUE(std::filesystem::exists(Output/"Binaries/MacOS/Example"));
        EXPECT_FALSE(std::filesystem::exists(Output/"RunGame.bat"));
        for (const auto* Import : {"@rpath/missing.dylib", "/build/libDurinGame-Core.dylib"})
        {
            Write(Runtime/"DurinGame.exe",Image(MH_EXECUTE,Import));
            PublishReceipt();
            EXPECT_NE(ExecuteFresh(),0);
            EXPECT_NE(Events.back().find(Import[0]=='@'?"Missing declared dylib":"Non-relocatable Mach-O"),std::string::npos) << Events.back();
        }
    }
#endif
    TEST_F(FGameExportTests, GeneratedTargetSelectorDisambiguatesPlatformAndPresetForStage)
    {
        FJsonDocument B; ASSERT_TRUE(B.LoadFromFile(Root/"backend.json")); auto Games=B.GetMutableRoot().AddArray("Games");
        for(const auto* Name:{"Default","Alternate","Foreign"}) {
            auto G=Games.AppendObject(); G.SetChildValue("Name",Name); G.SetChildValue("Project","Example");
            G.SetChildValue("Platform",std::string_view(Name)=="Foreign"?"MacOS":"Win64"); G.SetChildValue("Configuration","Debug");
            G.SetChildValue("TargetReceipt",(Root/"build/TargetReceipt.json").generic_string());
            G.SetChildValue("ArtifactsRoot",(Root/"build").generic_string()); G.SetChildValue("DependenciesRoot",Engine.generic_string());
        }
        Write(Root/"backend.json",B.ToString());
        EXPECT_EQ(Execute(),3); EXPECT_FALSE(std::filesystem::exists(Output));
        Request.GetMutableRoot().AddArray("AllowedPresets").AppendValue("Alternate");
        ASSERT_EQ(Execute(),0) << Events.back();
        Request.GetMutableRoot().SetChildValue("Preset","Default"); EXPECT_EQ(ExecuteFresh(),3);
        Request.GetMutableRoot().SetChildValue("Preset","Alternate"); ASSERT_EQ(ExecuteFresh(),0) << Events.back();
        Request.GetMutableRoot().SetChildValue("Preset","Foreign"); EXPECT_EQ(ExecuteFresh(),3);
    }
    TEST_F(FGameExportTests, PreviewChecksConfigurationWithoutAdmittingCookProducts)
    {
        Write(Cook/"Content/Shaders/ShaderLibrary.dslb","corrupt");
        for(const auto* Operation:{"preview","stage","export"}) {
            Request.GetMutableRoot().SetChildValue("Operation",Operation);
            Request.GetMutableRoot().SetChildValue("Preview",true);
            ASSERT_EQ(Execute(),0) << Events.back();
            EXPECT_FALSE(std::filesystem::exists(Output));
            FJsonDocument Result; ASSERT_TRUE(Result.Parse(Events.back()));
            EXPECT_TRUE(Result.GetRootView().GetView("PlanFingerprint").IsNull());
        }
        Request.GetMutableRoot().SetChildValue("Preview",false);
        EXPECT_NE(Execute(),0); EXPECT_FALSE(std::filesystem::exists(Output/"ExportComplete.json"));
    }
    TEST_F(FGameExportTests, PrebuiltRequiresComponentEvenForConfigurationPreview)
    {
        FJsonDocument B; ASSERT_TRUE(B.LoadFromFile(Root/"backend.json"));
        B.GetMutableRoot().SetChildValue("Kind","prebuilt-stage"); Write(Root/"backend.json",B.ToString());
        Request.GetMutableRoot().SetChildValue("Backend","prebuilt");
        Request.GetMutableRoot().SetChildValue("Preview",true);
        EXPECT_EQ(Execute(),3); EXPECT_FALSE(std::filesystem::exists(Output));
    }
    TEST_F(FGameExportTests, PrebuiltReceiptRemainsSealedAfterComponentAdmission)
    {
        Request.GetMutableRoot().SetChildValue("Backend","prebuilt");
        const auto Component=Root/"ExportComponent.json", Worker=Root/"worker.exe";
        Write(Worker,"worker");
        FJsonDocument B; ASSERT_TRUE(B.LoadFromFile(Root/"backend.json"));
        B.GetMutableRoot().SetChildValue("Kind","prebuilt-stage");
        B.GetMutableRoot().SetChildValue("CookDirectory","cook");
        B.GetMutableRoot().SetChildValue("Component",Component.generic_string()); Write(Root/"backend.json",B.ToString());
        FJsonDocument C; auto V=C.GetMutableRoot(); V.EnsureObject();
        V.SetChildValue("SchemaVersion",2); V.SetChildValue("ProtocolVersion",1); V.SetChildValue("Name","DurinExportTool");
        V.SetChildValue("Worker","worker.exe"); V.SetChildValue("BackendMetadata","backend.json");
        auto Files=V.AddArray("Files");
        for(const auto* Name:{"worker.exe","backend.json","build/TargetReceipt.json","cook/CookManifest.bin"}) {auto F=Files.AppendObject(); F.SetChildValue("Path",Name); F.SetChildValue("Sha256",FileSha256(Root/Name));}
        Write(Component,C.ToString()); Write(Worker,"corrupt");
        Request.GetMutableRoot().SetChildValue("Preview",true);
        EXPECT_EQ(Execute(),3);
        Write(Worker,"worker"); ASSERT_EQ(Execute(),0) << Events.back();
        // Simulate inventory access becoming unavailable after admission: cached immutable metadata is reused.
        std::filesystem::remove(Worker); std::filesystem::remove(Component);
        Request.GetMutableRoot().SetChildValue("Preview",false);
        ASSERT_EQ(Execute(),0) << Events.back();
        Write(Root/"build/TargetReceipt.json",Receipt.ToString()+"\n");
        EXPECT_NE(ExecuteFresh(),0);
        EXPECT_NE(Events.back().find("rebundle"),std::string::npos) << Events.back();
    }
    TEST_F(FGameExportTests, ExportUsesFreshDirectoryAndBindsCompletionMarker)
    {
        Request.GetMutableRoot().SetChildValue("Operation","export");
        Request.GetMutableRoot().SetChildValue("Preview",true);
        ASSERT_EQ(Execute(),0) << Events.back(); EXPECT_FALSE(std::filesystem::exists(Output));
        Request.GetMutableRoot().SetChildValue("Preview",false);
        ASSERT_EQ(Execute(),0) << Events.back();
        FJsonDocument Marker; ASSERT_TRUE(Marker.LoadFromFile(Output/"ExportComplete.json"));
        EXPECT_EQ(Marker.GetRootView().GetView("RuntimeManifestSha256").GetString(),FileSha256(Output/"Delivery/Runtime.json"));
        const auto Previous=FileSha256(Output/"ExportComplete.json");
        EXPECT_EQ(Execute(),2); EXPECT_EQ(FileSha256(Output/"ExportComplete.json"),Previous);
    }
    TEST_F(FGameExportTests, FailedExportRemainsUnmarkedAndNeverReplacesAnotherInvocation)
    {
        Request.GetMutableRoot().SetChildValue("Operation","export");
        Write(Cook/"Content/Shaders/ShaderLibrary.dslb","corrupt");
        EXPECT_NE(Execute(),0); EXPECT_FALSE(std::filesystem::exists(Output/"ExportComplete.json"));
        EXPECT_TRUE(std::filesystem::is_directory(Output));
        EXPECT_EQ(Execute(),2);
    }
    TEST_F(FGameExportTests, FailedVerificationAndMarkerPublicationLeaveNoCompletedExport)
    {
        Request.GetMutableRoot().SetChildValue("Operation","export"); Request.GetMutableRoot().SetChildValue("Verify",true);
        EXPECT_EQ(Execute(),9); EXPECT_FALSE(std::filesystem::exists(Output/"ExportComplete.json"));
        Testing::RemoveTestWorkDirectory(Output);
        Request.GetMutableRoot().SetChildValue("Verify",false);
        EXPECT_EQ(Execute({},[&](std::string_view Event){
            FJsonDocument E; if(E.Parse(Event) && E.GetRootView().GetView("Message").GetString()=="Writing completion marker")
                std::filesystem::create_directory(Output/"ExportComplete.json");
        }),11);
        EXPECT_FALSE(std::filesystem::is_regular_file(Output/"ExportComplete.json"));
    }
    TEST_F(FGameExportTests, ExplicitCookOverridesBackendThenProjectTargetDefault)
    {
        FJsonDocument Backend;
        ASSERT_TRUE(Backend.LoadFromFile(Root/"backend.json"));
        const auto Original=Backend.ToString();
        Backend.GetMutableRoot().SetChildValue("CookDirectory",(Root/"missing").generic_string());
        ASSERT_TRUE(Backend.SaveToFile((Root/"backend.json").generic_string()));
        ASSERT_EQ(ExecuteFresh(),0);
        Request.GetMutableRoot().SetChildValue("CookDirectory","");
        EXPECT_NE(ExecuteFresh(),0);
        Backend.GetMutableRoot().SetChildValue("CookDirectory",Cook.generic_string());
        ASSERT_TRUE(Backend.SaveToFile((Root/"backend.json").generic_string()));
        ASSERT_EQ(ExecuteFresh(),0);
        Write(Root/"backend.json",Original);
        const auto Default=Project.parent_path()/"Saved/Cooked/Win64-x64/Debug";
        std::filesystem::create_directories(Default.parent_path());
        std::filesystem::rename(Cook,Default);
        ASSERT_EQ(ExecuteFresh(),0) << Events.back();
        Request.GetMutableRoot().SetChildValue("Configuration","Release");
        EXPECT_NE(ExecuteFresh(),0);
        EXPECT_FALSE(std::filesystem::exists(Default.parent_path()/"Release"));
    }

    TEST_F(FGameExportTests, RejectsWorkingDirectoryOverlapBeforeAllocation)
    {
        Request.GetMutableRoot().SetChildValue("Operation","export");
        Request.GetMutableRoot().SetChildValue("Cook","auto");
        FJsonDocument Backend;
        ASSERT_TRUE(Backend.LoadFromFile(Root/"backend.json"));
        Backend.GetMutableRoot().SetChildValue("AssetTool",(Root/"backend.json").generic_string());
        auto Environment=Backend.GetMutableRoot().AddObject("Environment");
        for (const auto& Directory : {Cook/"logs", Output/"logs", std::filesystem::path(Output.generic_string()+".cook.log")})
        {
            Environment.SetChildValue("DURIN_COOK_LOG_ROOT",Directory.generic_string());
            ASSERT_TRUE(Backend.SaveToFile((Root/"backend.json").generic_string()));
            EXPECT_NE(Execute(),0);
            EXPECT_FALSE(std::filesystem::exists(Output));
        }
    }
    TEST_F(FGameExportTests, NonExecutableBuildCookAndArchiveToolsLeaveExportIncomplete)
    {
        FJsonDocument B; ASSERT_TRUE(B.LoadFromFile(Root/"backend.json")); auto V=B.GetMutableRoot();
        // A regular file passes path validation but cannot be launched as a tool.
        const auto InvalidTool = (Root/"backend.json").generic_string();
        V.SetChildValue("CMake", InvalidTool);
        V.SetChildValue("AssetTool", InvalidTool);
        V.SetChildValue("WorkingDirectory",Root.generic_string());
        auto Game=V.AddArray("Games").AppendObject(); Game.SetChildValue("Name","Fixture"); Game.SetChildValue("Project","Example"); Game.SetChildValue("Configuration","Debug");
        Game.SetChildValue("TargetReceipt",(Root/"build/TargetReceipt.json").generic_string()); Game.SetChildValue("ArtifactsRoot",(Root/"build").generic_string()); Game.SetChildValue("DependenciesRoot",Engine.generic_string());
        ASSERT_TRUE(B.SaveToFile((Root/"backend.json").generic_string())); Request.GetMutableRoot().SetChildValue("Operation","export");
        Request.GetMutableRoot().SetChildValue("Build","auto"); EXPECT_EQ(Execute(),6);
        EXPECT_FALSE(std::filesystem::exists(Output/"ExportComplete.json")); Testing::RemoveTestWorkDirectory(Output);
        // Cook's cwd is the fixture workspace, so no source-checkout files are touched.
        Request.GetMutableRoot().SetChildValue("Build","reuse"); Request.GetMutableRoot().SetChildValue("Cook","auto"); EXPECT_EQ(Execute(),7);
        EXPECT_FALSE(std::filesystem::exists(Output/"ExportComplete.json")); Testing::RemoveTestWorkDirectory(Output);
        Request.GetMutableRoot().SetChildValue("Cook","reuse"); Request.GetMutableRoot().SetChildValue("Archive",true); EXPECT_EQ(Execute(),10);
        EXPECT_FALSE(std::filesystem::exists(Output/"ExportComplete.json"));
    }
    TEST_F(FGameExportTests, ExplicitReceiptMustMatchSelectedBackendWithoutAllocatingOutput)
    {
        Request.GetMutableRoot().SetChildValue("Operation","export");
        Request.GetMutableRoot().SetChildValue("Receipt",(Cook/"CookManifest.bin").generic_string());
        EXPECT_NE(ExecuteFresh(),0); EXPECT_FALSE(std::filesystem::exists(Output));
        Request.GetMutableRoot().SetChildValue("Receipt",(Root/"build/TargetReceipt.json").generic_string());
        Request.GetMutableRoot().SetChildValue("Preview",true);
        EXPECT_EQ(Execute(),0); EXPECT_FALSE(std::filesystem::exists(Output));
    }
    TEST_F(FGameExportTests, LowLevelStagePreviewUsesReadOnlyConfigurationCheck)
    {
        Request.GetMutableRoot().SetChildValue("Preview",true);
        EXPECT_EQ(Execute(),0); EXPECT_FALSE(std::filesystem::exists(Output));
    }
    TEST_F(FGameExportTests, ExportCancellationBeforeAllocationLeavesNoMarker)
    {
        Request.GetMutableRoot().SetChildValue("Operation","export");
        EXPECT_EQ(Execute([]{return true;}),130);
        EXPECT_FALSE(std::filesystem::exists(Output));
    }
    TEST_F(FGameExportTests, PreviewDoesNotCreateOutputOrClaimProductFingerprint)
    {
        Request.GetMutableRoot().SetChildValue("Operation","preview"); ASSERT_EQ(Execute(),0);
        EXPECT_FALSE(std::filesystem::exists(Output)); FJsonDocument Preview; ASSERT_TRUE(Preview.Parse(Events.back()));
        Request.GetMutableRoot().SetChildValue("Operation","stage"); ASSERT_EQ(Execute(),0);
        FJsonDocument Result; ASSERT_TRUE(Result.Parse(Events.back()));
        EXPECT_TRUE(Preview.GetRootView().GetView("PlanFingerprint").IsNull());
        EXPECT_TRUE(Result.GetRootView().GetView("PlanFingerprint").IsString());
        EXPECT_TRUE(std::filesystem::is_regular_file(Output/"Runtime.json")); EXPECT_FALSE(std::filesystem::exists(Output/"Engine/Content"));
        EXPECT_TRUE(ReadRuntimePathContext(Output/"Runtime.json",Output/"Binaries/Win64/Example.exe",false));
        EXPECT_FALSE(std::filesystem::exists(Output/"Example.dproject"));
    }
    TEST_F(FGameExportTests, StageReusesOneCookAcrossReceiptEncodingAndCompatibleRebuild)
    {
        const auto OriginalManifest=FileSha256(Cook/"CookManifest.bin");
        const auto OriginalEvidence=FileSha256(Cook/"Metadata/ExportEvidence.json");
        const auto ReceiptFile=Root/"build/TargetReceipt.json";
        const auto Shader=Cook/"Content/Shaders/ShaderLibrary.dslb";
        const auto OriginalShader=FileSha256(Shader);
        const auto OriginalRuntime=FileSha256(Cook/"Content/RuntimeCook.json");
        for (const bool Rebuild:{false,true})
        {
            if (Rebuild)
            {
                Write(Runtime/"DurinGame-Core.dll",EmptyPE()+"compatible rebuild");
                PublishReceipt();
            }
            else Write(ReceiptFile,Receipt.ToString()+"\n");
            const auto Delivery=Root/(Rebuild?"rebuilt-game":"reencoded-game");
            Request.GetMutableRoot().SetChildValue("Output",Delivery.generic_string());
            ASSERT_EQ(Execute(),0) << Events.back();
            EXPECT_EQ(FileSha256(Delivery/"Content/Shaders/ShaderLibrary.dslb"),OriginalShader);
            EXPECT_EQ(FileSha256(Delivery/"Binaries/Win64/DurinGame-Core.dll"),FileSha256(Runtime/"DurinGame-Core.dll"));
            EXPECT_EQ(FileSha256(std::filesystem::path(Delivery.generic_string()+".evidence")/"AvailabilityReceipt.json"),FileSha256(ReceiptFile));
        }
        EXPECT_EQ(FileSha256(Cook/"CookManifest.bin"),OriginalManifest);
        EXPECT_EQ(FileSha256(Cook/"Metadata/ExportEvidence.json"),OriginalEvidence);
        EXPECT_EQ(FileSha256(Cook/"Content/RuntimeCook.json"),OriginalRuntime);
        EXPECT_EQ(FileSha256(Shader),OriginalShader);
    }

    TEST_F(FGameExportTests, AvailabilityReceiptChangedDuringStageLeavesNoMarker)
    {
        bool Changed=false;
        const auto Code=Execute({},[&](std::string_view Event) {
            if (!Changed && Event.find("Content/Shaders/ShaderLibrary.dslb")!=std::string_view::npos)
            {
                Changed=true;
                Write(Root/"build/TargetReceipt.json",Receipt.ToString()+"\n");
            }
        });
        ASSERT_TRUE(Changed);
        EXPECT_NE(Code,0);
        EXPECT_FALSE(std::filesystem::exists(Output/"ExportComplete.json"));
        ASSERT_FALSE(Events.empty());
        EXPECT_NE(Events.back().find("Availability receipt changed"),std::string::npos);
    }

    TEST_F(FGameExportTests, ObsoleteAndMixedEvidenceRequiresRegeneration)
    {
        FJsonDocument Snapshot;
        ASSERT_TRUE(Snapshot.LoadFromFile(Cook/"Metadata/ExportEvidence.json"));
        for (const bool Mixed:{false,true})
        {
            for (auto* Document:{&Receipt,&Snapshot})
            {
                Document->GetMutableRoot().SetChildValue("SchemaVersion",Mixed?2:1);
                if (Mixed) Document->GetMutableRoot().SetChildValue("Unexpected",true);
            }
            Write(Root/"build/TargetReceipt.json",Receipt.ToString());
            EXPECT_NE(ExecuteFresh(),0);
            FJsonDocument RuntimeSnapshot; std::string Reason;
            EXPECT_FALSE(MakeRuntimeCookSnapshot(Snapshot.GetRootView(),RuntimeSnapshot,Reason));
        }
    }

    TEST_F(FGameExportTests, PrebuiltRequiresMatchingReceiptAndCompleteGameInputs)
    {
        const auto ReceiptPath=Root/"build/TargetReceipt.json";
        Receipt.GetMutableRoot().GetRef("Identity").SetChildValue("Configuration","Release");
        Write(Root/"Other.json",Receipt.ToString());
        const auto Rejected=CopyPrebuiltCook(Cook,Root/"Other.json",Output);
        ASSERT_FALSE(Rejected);
        EXPECT_NE(Rejected.error().find("Wrong receipt"),std::string::npos);
        EXPECT_FALSE(std::filesystem::exists(Output/"CookManifest.bin"));
        const auto File=Cook/"CookManifest.bin";
        FCookManifest Original;
        ASSERT_TRUE(DecodeCookManifest(FFileHelper::LoadFileToArray(File).value(),Original));
        for (const auto& Entry:Original.Entries)
        {
            if (Entry.Kind!=ECookManifestEntryKind::ShaderLibrary && Entry.Kind!=ECookManifestEntryKind::PluginSnapshot) continue;
            auto Manifest=Original;
            std::erase_if(Manifest.Entries,[&](const auto& Item){return Item.RelativePath==Entry.RelativePath;});
            FByteBuffer Bytes;
            ASSERT_TRUE(EncodeCookManifest(Manifest,Bytes));
            ASSERT_TRUE(FFileHelper::SaveArrayToFile(Bytes,File));
            const auto Destination=Root/("Missing-"+std::filesystem::path(Entry.RelativePath).filename().string());
            EXPECT_FALSE(CopyPrebuiltCook(Cook,ReceiptPath,Destination));
            EXPECT_FALSE(std::filesystem::exists(Destination/"CookManifest.bin"));
        }
    }

    TEST_F(FGameExportTests, PrebuiltCopyIncludesOnlyDeclaredFilesRegardlessOfDirectoryNames)
    {
        const auto File=Cook/"CookManifest.bin";
        FCookManifest Manifest;
        ASSERT_TRUE(DecodeCookManifest(FFileHelper::LoadFileToArray(File).value(),Manifest));
        for (const auto* Name:{"Content/Game/Logs/A.dasset","Content/Game/DerivedDataCache/B.dasset"})
        {
            Write(Cook/Name,"data");
            const auto Data=FFileHelper::LoadFileToArray(Cook/Name).value();
            const auto Hash=FXxHash128::HashBuffer(Data);
            Manifest.Entries.push_back({ECookManifestEntryKind::CookedPackage,Name,Data.size(),Hash.HashLow,Hash.HashHigh});
        }
        FByteBuffer Bytes;
        ASSERT_TRUE(EncodeCookManifest(Manifest,Bytes));
        ASSERT_TRUE(FFileHelper::SaveArrayToFile(Bytes,File));
        Write(Cook/"Content/Game/unowned","skip");
        Write(Cook/CookLayout::State,"skip");
        ASSERT_TRUE(CopyPrebuiltCook(Cook,Root/"build/TargetReceipt.json",Output));
        for (const auto& Entry:Manifest.Entries)
            EXPECT_EQ(FileSha256(Output/Entry.RelativePath),FileSha256(Cook/Entry.RelativePath));
        EXPECT_EQ(FileSha256(Output/"CookManifest.bin"),FileSha256(File));
        EXPECT_FALSE(std::filesystem::exists(Output/CookLayout::State));
        EXPECT_FALSE(std::filesystem::exists(Output/"Content/Game/unowned"));
        Write(Cook/"Content/Game/Logs/A.dasset","changed");
        EXPECT_FALSE(CopyPrebuiltCook(Cook,Root/"build/TargetReceipt.json",Root/"Rejected"));
        EXPECT_FALSE(std::filesystem::exists(Root/"Rejected/CookManifest.bin"));
    }

    TEST_F(FGameExportTests, CompetingCommitCannotReplaceAdmittedEvidence)
    {
        const auto Original=FileSha256(Cook/"CookManifest.bin");
        bool Changed=false;
        const auto Code=Execute({},[&](std::string_view Event) {
            if (!Changed && Event.find("Metadata/ExportEvidence.json")!=std::string_view::npos)
            {
                Changed=true;
                Write(Cook/"Content/Shaders/ShaderLibrary.dslb","next generation");
                CommitCook();
            }
        });
        ASSERT_TRUE(Changed);
        ASSERT_NE(Original,FileSha256(Cook/"CookManifest.bin"));
        if (Code==0)
        {
            const auto Evidence=std::filesystem::path(Output.generic_string()+".evidence");
            EXPECT_EQ(FileSha256(Evidence/"CookManifest.bin"),Original);
            EXPECT_NE(FileSha256(Output/"Content/Shaders/ShaderLibrary.dslb"),FileSha256(Cook/"Content/Shaders/ShaderLibrary.dslb"));
        }
        else EXPECT_FALSE(std::filesystem::exists(Output/"ExportComplete.json"));
    }

    TEST_F(FGameExportTests, ChangedPayloadDuringCopyLeavesNoMarker)
    {
        bool Changed=false;
        const auto Code=Execute({},[&](std::string_view Event) {
            if (!Changed && Event.find("Content/Shaders/ShaderLibrary.dslb")!=std::string_view::npos)
            {
                Changed=true;
                Write(Cook/"Content/Shaders/ShaderLibrary.dslb","next generation");
                CommitCook();
            }
        });
        ASSERT_TRUE(Changed);
        EXPECT_NE(Code,0);
        EXPECT_FALSE(std::filesystem::exists(Output/"ExportComplete.json"));
    }

    TEST_F(FGameExportTests, RejectsConflictingCookedPackageExtensions)
    {
        const auto File = Cook / "CookManifest.bin";
        FCookManifest Manifest;
        ASSERT_TRUE(DecodeCookManifest(FFileHelper::LoadFileToArray(File).value(), Manifest));
        Write(Cook / "Content/Game/Conflict.dasset", "package");
        Write(Cook / "Content/Game/Conflict.dmap", "conflict");
        const auto Data = FFileHelper::LoadFileToArray(Cook / "Content/Game/Conflict.dasset").value();
        const auto Hash = FXxHash128::HashBuffer(Data);
        Manifest.Entries.push_back({ECookManifestEntryKind::CookedPackage, "Content/Game/Conflict.dasset", Data.size(), Hash.HashLow, Hash.HashHigh});
        FByteBuffer Bytes;
        ASSERT_TRUE(EncodeCookManifest(Manifest, Bytes));
        ASSERT_TRUE(FFileHelper::SaveArrayToFile(Bytes, File));
        EXPECT_NE(ExecuteFresh(), 0);
        ASSERT_FALSE(Events.empty());
        EXPECT_NE(Events.back().find("conflicting cooked package"), std::string::npos);
    }

    TEST_F(FGameExportTests, CorruptCookPreservesCommittedOutput)
    {
        ASSERT_EQ(Execute(),0) << Events.back();
        const auto Previous=FileSha256(Output/"Runtime.json");
        Write(Cook/"Content/Shaders/ShaderLibrary.dslb","corrupt");
        EXPECT_NE(ExecuteFresh(),0);
        EXPECT_EQ(FileSha256(Output/"Runtime.json"),Previous);
        ASSERT_FALSE(Events.empty());
        EXPECT_NE(Events.back().find("ShaderLibrary.dslb"),std::string::npos);
    }
    TEST_F(FGameExportTests, ChangedProjectDescriptorRequiresRecook)
    {
        Write(Project,R"({"ProjectName":"Example","BaseModules":["NewModule"]})");
        EXPECT_NE(Execute(),0);
        ASSERT_FALSE(Events.empty());
        EXPECT_NE(Events.back().find("Project changed since Cook"),std::string::npos);
    }
    TEST_F(FGameExportTests, ChangedPluginStartupConfigurationRequiresRecook)
    {
        ASSERT_EQ(Execute(),0) << Events.back();
        Write(Output/"previous","keep");
        Write(Project.parent_path()/"Configs/Plugins.json",R"({"Plugins":{}})");
        EXPECT_NE(ExecuteFresh(),0);
        EXPECT_TRUE(std::filesystem::exists(Output/"previous"));
        EXPECT_NE(Events.back().find("Plugin startup configuration differs"),std::string::npos);
    }
    TEST_F(FGameExportTests, CancellationAcknowledgesCleanupWithoutReplacingOutput)
    {
        Write(Output/"previous","keep"); EXPECT_EQ(Execute([]{return true;}),130);
        EXPECT_TRUE(std::filesystem::exists(Output/"previous"));
        ASSERT_GE(Events.size(),2u); FJsonDocument Ack; ASSERT_TRUE(Ack.Parse(Events[Events.size()-2]));
        EXPECT_EQ(Ack.GetRootView().GetView("Kind").GetString(),"cancelAcknowledged");
        EXPECT_TRUE(Ack.GetRootView().GetView("ChildrenRetired").GetBool());
    }
    TEST_F(FGameExportTests, RejectsProtocolAndUnsupportedCapabilities)
    {
        Request.GetMutableRoot().SetChildValue("ProtocolVersion",2); EXPECT_EQ(Execute(),2);
        Request.GetMutableRoot().SetChildValue("ProtocolVersion",1); Request.GetMutableRoot().SetChildValue("Backend","prebuilt"); EXPECT_EQ(Execute(),3);
        EXPECT_FALSE(std::filesystem::exists(Output));
    }
    TEST_F(FGameExportTests, OrdinaryAndDelayImportsSelectOnlyRequiredThirdPartyLibraries)
    {
        Write(Runtime/"leaf.dll",EmptyPE()); Write(Runtime/"unrelated.dll",EmptyPE());
        AddNativeProduct("Core",Runtime/"leaf.dll","Binaries/Win64/leaf.dll","NativeLibrary");
        for (bool Delay:{false,true})
        {
            Write(Runtime/"DurinGame-Core.dll",ImportPE(Delay)); PublishReceipt();
            if(std::filesystem::exists(Output)) { Testing::RemoveTestWorkDirectory(Output); Testing::RemoveTestWorkDirectory(std::filesystem::path(Output.generic_string()+".evidence")); }
            ASSERT_EQ(Execute(),0) << Events.back();
            const auto Staged=Output/"Binaries/Win64";
            EXPECT_TRUE(std::filesystem::exists(Staged/"leaf.dll")); EXPECT_FALSE(std::filesystem::exists(Staged/"unrelated.dll"));
        }
        std::filesystem::remove(Runtime/"leaf.dll"); EXPECT_NE(ExecuteFresh(),0);
        EXPECT_TRUE(std::filesystem::exists(Output/"Runtime.json"));
    }
    TEST_F(FGameExportTests, CancelDuringCopyLeavesPartialDirectoryWithoutCompletion)
    {
        bool Cancelled=false;
        EXPECT_EQ(Execute([&]{return Cancelled;},[&](std::string_view Event){
            FJsonDocument D; ASSERT_TRUE(D.Parse(Event));
            if(D.GetRootView().GetView("Phase").GetString()=="stage") Cancelled=true;
        }),130);
        EXPECT_TRUE(std::filesystem::is_directory(Output));
        EXPECT_FALSE(std::filesystem::exists(Output/"ExportComplete.json"));
        EXPECT_EQ(Execute(),2);
    }
    TEST_F(FGameExportTests, WriterOwnershipAndOverlappingInputsRejectBeforePublication)
    {
        Write(Output/"previous","keep");
        EXPECT_EQ(Execute(),2); EXPECT_TRUE(std::filesystem::exists(Output/"previous"));
        Request.GetMutableRoot().SetChildValue("Output",Runtime.generic_string()); EXPECT_NE(Execute(),0);
        EXPECT_TRUE(std::filesystem::exists(Runtime/"DurinGame.exe"));
        const auto Dependencies=Root/"dependencies"; Write(Dependencies/"keep","dependency");
        FJsonDocument Backend; ASSERT_TRUE(Backend.LoadFromFile(Root/"backend.json"));
        Backend.GetMutableRoot().SetChildValue("DependenciesRoot",Dependencies.generic_string()); Write(Root/"backend.json",Backend.ToString());
        Request.GetMutableRoot().SetChildValue("Output",Dependencies.generic_string()); EXPECT_NE(Execute(),0);
        EXPECT_TRUE(std::filesystem::is_regular_file(Dependencies/"keep"));
    }
    TEST_F(FGameExportTests, ReceiptAloneBindsDetachedPluginRuntimeEnvelope)
    {
        const std::string Descriptor=R"({"ProjectName":"Example","BaseModules":[]})";
        const std::string Startup=R"({"Plugins":{"Water":true}})";
        Write(Project.parent_path()/"Configs/Plugins.json",Startup);
        Write(Project,Descriptor);
        Write(Project.parent_path()/"Plugins/Water/Water.dplugin",R"({"SchemaVersion":1,"Id":"Water","Modules":[{"Name":"Water","Path":"Source"}]})");
        Write(Project.parent_path()/"Plugins/Water/Source/Water.dmodule",R"({"ModuleName":"Water"})");
        FPluginResolveRequest Resolve; Resolve.EngineRoot=Engine; Resolve.ProjectFile=Project; Resolve.ProjectFiles={Engine/"Engine.dproject",Project}; Resolve.RuntimeVariant="DurinGame";
        const auto Selection=ResolvePlugins(Resolve); ASSERT_TRUE(Selection) << Selection.error();
        FJsonDocument Snapshot; ASSERT_TRUE(Snapshot.LoadFromFile(Cook/"Metadata/ExportEvidence.json"));
        Snapshot.GetMutableRoot().SetChildValue("Selection",Selection->ManifestJson); Snapshot.GetMutableRoot().SetChildValue("ProjectDescriptor",Descriptor);
        Snapshot.GetMutableRoot().SetChildValue("PluginStartupConfig",Startup);
        Write(Cook/"Metadata/ExportEvidence.json",Snapshot.ToString()); CommitCook();
        const auto Inventory=Root/"build/PluginBuild.json";
        Write(Inventory.parent_path()/"Runtime/Water.dll",EmptyPE()); Write(Inventory.parent_path()/"Runtime/native.dll",EmptyPE());
        FJsonDocument Frozen; ASSERT_TRUE(Frozen.Parse(Selection->ManifestJson));
        auto Captured=Receipt.GetMutableRoot().AddArray("BuildInputs"); const auto Inputs=Frozen.GetRootView().GetView("Inputs");
        for(size_t I=0;I<Inputs.Num();++I) {auto Item=Captured.AppendObject(); Item.SetChildValue("Path",Inputs.GetView(I).GetView("Path").GetString()); Item.SetChildValue("Hash",Inputs.GetView(I).GetView("Hash").GetString());}
        auto Water=AddNativeModule("Water","Water"); Water.GetRef("Linked").AppendValue("Core");
        Water.SetChildValue("Phase","Providers"); Water.SetChildValue("Binary","Binaries/Win64/Water.dll");
        AddNativeProduct("Water",Inventory.parent_path()/"Runtime/Water.dll","Binaries/Win64/Water.dll","NativeLibrary");
        AddNativeProduct("Water",Inventory.parent_path()/"Runtime/native.dll","Binaries/Win64/native.dll","NativeLibrary"); PublishReceipt();
        Write(Inventory,"not a valid legacy inventory");
        ASSERT_EQ(Execute(),0) << Events.back();
        const auto Previous=FileSha256(Output/"Runtime.json"),Original=Receipt.ToString();
        const auto RejectReceipt=[&] {Write(Root/"build/TargetReceipt.json",Receipt.ToString()); EXPECT_NE(ExecuteFresh(),0); EXPECT_EQ(FileSha256(Output/"Runtime.json"),Previous); ASSERT_TRUE(Receipt.Parse(Original));};
        NativeModule("Water").SetChildValue("Phase","EngineReady"); RejectReceipt();
        NativeModule("Water").SetChildValue("Binary","Binaries/Win64/Missing.dll"); RejectReceipt();
        auto BuiltInputs=Receipt.GetMutableRoot().GetRef("BuildInputs");
        for(size_t I=0;I<BuiltInputs.Num();++I) if(BuiltInputs.GetView(I).GetView("Path").GetString().starts_with("Plugin/Water")) {BuiltInputs.GetRef(I).SetChildValue("Hash","stale"); break;}
        RejectReceipt(); PublishReceipt();
        FJsonDocument RuntimeManifest; ASSERT_TRUE(RuntimeManifest.LoadFromFile(Output/"Runtime.json"));
        const auto View=RuntimeManifest.GetRootView(); EXPECT_EQ(View.GetView("Plugins").GetView(0).GetString(),"Water"); EXPECT_EQ(View.GetView("Binaries").Num(),1u);
        FPluginResolution Admitted; std::vector<FAdmittedPluginBinary> Binaries; FPluginResources Resources; std::string Error;
        const FPluginBuildIdentity Host{std::string(GetEngineVersionString())+":"+FileSha256(Runtime/"DurinGame-Core.dll"),"Win64","x64","Debug","DurinGame","fixture-abi"};
        EXPECT_TRUE(ReadPluginRuntimeInventory(Output/"Runtime.json","",Host,Admitted,Binaries,Resources,Error)) << Error;
        EXPECT_EQ(Binaries.size(),1u);
        std::filesystem::remove(Inventory.parent_path()/"Runtime/native.dll"); EXPECT_NE(ExecuteFresh(),0); EXPECT_TRUE(std::filesystem::exists(Output/"Runtime.json"));
    }
    TEST_F(FGameExportTests, StageMarkerFailureLeavesUnmarkedDeliveryAndRejectsRetry)
    {
        const auto Code=Execute({},[&](std::string_view Event){
            FJsonDocument D; ASSERT_TRUE(D.Parse(Event));
            if(D.GetRootView().GetView("Phase").GetString()=="publish")
                std::filesystem::create_directory(Output/"ExportComplete.json");
        });
        EXPECT_EQ(Code,11);
        EXPECT_TRUE(std::filesystem::exists(Output/"Runtime.json"));
        EXPECT_FALSE(std::filesystem::is_regular_file(Output/"ExportComplete.json"));
        EXPECT_EQ(Execute(),2);
    }
    TEST_F(FGameExportTests, InvalidCorrelationUsesSchemaValidFailureIdentity)
    {
        Request.GetMutableRoot().SetChildValue("RequestId","123-invalid"); EXPECT_EQ(Execute(),2);
        FJsonDocument Result; ASSERT_TRUE(Result.Parse(Events.back()));
        EXPECT_EQ(Result.GetRootView().GetView("RequestId").GetString(),"InvalidRequest");
    }
    TEST_F(FGameExportTests, DeliveryContainsOnlyRuntimeSnapshotAndExternalEvidence)
    {
        ASSERT_EQ(Execute(),0)<<Events.back();
        EXPECT_TRUE(std::filesystem::exists(Output/"Binaries/Win64/Example.exe"));
        EXPECT_TRUE(std::filesystem::exists(Output/"Config/Defaults/DurinGame.yaml"));
        EXPECT_FALSE(std::filesystem::exists(Output/"Content/ExportEvidence.json"));
        EXPECT_FALSE(std::filesystem::exists(Output/"NativeInputs.txt"));
        FJsonDocument Minimal; ASSERT_TRUE(Minimal.LoadFromFile(Output/"Content/RuntimeCook.json"));
        EXPECT_FALSE(Minimal.GetRootView().Contains("ProjectDescriptor")); EXPECT_FALSE(Minimal.GetRootView().Contains("PluginStartupConfig"));
        FJsonDocument Frozen; ASSERT_TRUE(Frozen.Parse(Minimal.GetRootView().GetView("Selection").GetString()));
        EXPECT_FALSE(Frozen.GetRootView().Contains("Inputs"));
        const auto Bytes=FFileHelper::LoadFileToArray(Output/"Content/CookManifest.bin"); ASSERT_TRUE(Bytes);
        FCookManifest CM; ASSERT_TRUE(DecodeCookManifest(*Bytes,CM));
        EXPECT_TRUE(std::filesystem::is_regular_file(Output/"Content/CookedRegistry.bin"));
        EXPECT_EQ(std::ranges::count(CM.Entries,ECookManifestEntryKind::RegistryIndex,&FCookManifestEntry::Kind),1);
        EXPECT_TRUE(std::ranges::none_of(CM.Entries,[](const auto& E){return E.RelativePath==CookLayout::Evidence;}));
        const auto Evidence=std::filesystem::path(Output.generic_string()+".evidence");
        ASSERT_TRUE(std::filesystem::is_directory(Evidence));
        EXPECT_TRUE(std::filesystem::is_regular_file(Evidence/"ExportEvidence.json"));
        FJsonDocument Selected; ASSERT_TRUE(Selected.LoadFromFile(Evidence/"TargetReceipt.json"));
        EXPECT_EQ(Selected.GetRootView().GetView("Identity").GetView("EngineBuild").GetString(),Receipt.GetRootView().GetView("Identity").GetView("EngineBuild").GetString());
        Request.GetMutableRoot().SetChildValue("Output",(Root/"RenamedExport").generic_string()); ASSERT_EQ(Execute(),0);
        FJsonDocument A,B; ASSERT_TRUE(A.LoadFromFile(Output/"Runtime.json")); ASSERT_TRUE(B.LoadFromFile(Root/"RenamedExport/Runtime.json"));
        EXPECT_EQ(A.ToString(),B.ToString());
    }
    TEST_F(FGameExportTests, MissingFrozenConfigOrRuntimeSnapshotPreservesOutput)
    {
        Write(Output/"previous","keep"); std::filesystem::remove(Cook/"Content/RuntimeCook.json");
        EXPECT_NE(ExecuteFresh(),0); EXPECT_TRUE(std::filesystem::is_regular_file(Output/"previous"));
    }
    TEST_F(FGameExportTests, DynamicModuleAndRuntimeDataAreDeclaredWithoutDirectoryDiscovery)
    {
        Write(Runtime/"Dynamic.dll",EmptyPE()); Write(Runtime/"payload.bin","declared data"); Write(Runtime/"DurinGame-Stale.dll",EmptyPE());
        AddNativeModule("Dynamic","Engine").GetRef("Linked").AppendValue("Core");
        NativeModule("DurinLauncher").GetRef("Dynamic").AppendValue("Dynamic");
        AddNativeProduct("Dynamic",Runtime/"Dynamic.dll","Binaries/Win64/Dynamic.dll","NativeLibrary");
        AddNativeProduct("Dynamic",Runtime/"payload.bin","Resources/payload.bin","RuntimeData"); PublishReceipt();
        ASSERT_EQ(Execute(),0)<<Events.back();
        EXPECT_TRUE(std::filesystem::exists(Output/"Binaries/Win64/Dynamic.dll"));
        EXPECT_TRUE(std::filesystem::exists(Output/"Resources/payload.bin"));
        FJsonDocument Manifest; ASSERT_TRUE(Manifest.LoadFromFile(Output/"Runtime.json"));
        EXPECT_EQ(Manifest.GetRootView().GetView("NativeLibraries").Num(),2u);
        EXPECT_FALSE(std::filesystem::exists(Output/"Binaries/Win64/DurinGame-Stale.dll"));
        const auto Previous=FileSha256(Output/"Runtime.json"); Write(Runtime/"payload.bin","changed");
        EXPECT_NE(ExecuteFresh(),0); EXPECT_EQ(FileSha256(Output/"Runtime.json"),Previous);
    }
    TEST_F(FGameExportTests, ReceiptRejectsWrongIdentityMissingEdgesEditorAndInactiveOwners)
    {
        Write(Output/"previous","keep"); const auto Original=Receipt.ToString();
        const auto Reject=[&] { Write(Root/"build/TargetReceipt.json",Receipt.ToString()); EXPECT_NE(ExecuteFresh(),0); EXPECT_TRUE(std::filesystem::exists(Output/"previous")); ASSERT_TRUE(Receipt.Parse(Original)); };
        Receipt.GetMutableRoot().GetRef("Identity").SetChildValue("ToolchainABI","wrong"); Reject();
        NativeModule("Core").SetChildValue("Host","Editor"); Reject();
        NativeModule("Core").GetRef("Dynamic").AppendValue("Absent"); Reject();
        NativeModule("Core").GetRef("RuntimeFiles").AppendValue("Missing/data.bin"); Reject();
        AddNativeModule("Inactive","Water"); NativeModule("Core").GetRef("Dynamic").AppendValue("Inactive"); Reject();
        AddNativeProduct("Core",Runtime/"DurinGame-Core.dll","Binaries/Win64/Example.exe","NativeLibrary"); Reject();
        Write(Runtime/"Alternate.dll",EmptyPE()+"different bytes");
        AddNativeProduct("Core",Runtime/"Alternate.dll","Other/DurinGame-Core.dll","NativeLibrary"); Reject();
    }
    TEST_F(FGameExportTests, UndeclaredImportsNeverAuthorizeFilesFoundBesideTheExecutable)
    {
        Write(Runtime/"leaf.dll",EmptyPE()); Write(Runtime/"DurinGame-Core.dll",ImportPE(false)); PublishReceipt();
        Write(Output/"previous","keep"); EXPECT_NE(ExecuteFresh(),0);
        EXPECT_TRUE(std::filesystem::exists(Output/"previous"));
        EXPECT_NE(Events.back().find("Missing declared native dependency"),std::string::npos);
        AddNativeProduct("Core",Runtime/"leaf.dll","Binaries/Win64/leaf.dll","RuntimeData"); PublishReceipt();
        EXPECT_NE(ExecuteFresh(),0); EXPECT_NE(Events.back().find("Missing declared native dependency"),std::string::npos);
    }

    TEST_F(FGameExportTests, WrongPEMachineCannotMasqueradeAsAnX64Receipt)
    {
        auto Binary=EmptyPE(); const uint16 Machine=0x14c; std::memcpy(Binary.data()+68,&Machine,2);
        Write(Runtime/"DurinGame-Core.dll",Binary); PublishReceipt(); Write(Output/"previous","keep");
        EXPECT_NE(ExecuteFresh(),0); EXPECT_TRUE(std::filesystem::exists(Output/"previous"));
        EXPECT_NE(Events.back().find("x64 PE machine"),std::string::npos);
    }

    TEST_F(FGameExportTests, ReceiptProductsCannotReplaceGeneratedConfigOrCookFiles)
    {
        Write(Output/"previous","keep"); Write(Runtime/"data.bin","native data"); const auto Original=Receipt.ToString();
        for(const auto* Destination:{"Config/DurinGame.yaml","Content/Shaders/ShaderLibrary.dslb"})
        {
            AddNativeProduct("Core",Runtime/"data.bin",Destination,"RuntimeData"); PublishReceipt();
            EXPECT_NE(ExecuteFresh(),0); EXPECT_TRUE(std::filesystem::is_regular_file(Output/"previous"));
            EXPECT_NE(Events.back().find("Colliding delivery destination"),std::string::npos);
            ASSERT_TRUE(Receipt.Parse(Original));
        }
    }

}
