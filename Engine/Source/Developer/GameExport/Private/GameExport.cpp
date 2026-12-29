#include "GameExport.h"
#include "ExportPipeline.h"
#include "NativeDeployment.h"
#include "Asset/Cook.h"
#include "Misc/TargetIdentity.h"
#if defined(__APPLE__)
#include <mach-o/loader.h>
#include <uuid/uuid.h>
#endif
#include "Json/Json.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageFilePath.h"
#include "Misc/RuntimePaths.h"
#include "Misc/StringHelper.h"
#include "Plugins/PluginResolution.h"
#include "Plugins/PluginCook.h"
#include "Project/Project.h"

namespace Durin
{
    namespace
    {
        using Path=std::filesystem::path;
        auto Require(bool Value,std::string Message) -> void { if (!Value) throw std::runtime_error(std::move(Message)); }
        auto Text(FJsonNodeView Node,std::string_view Key) -> std::string
        {
            auto V=Node.GetView(Key); Require(V.IsString() && !V.GetString().empty(),"Missing string: "+std::string(Key)); return V.GetString();
        }
        auto Read(const Path& File) -> FJsonDocument
        {
            FJsonDocument D; Require(D.LoadFromFile(File).has_value(),"Missing/invalid JSON: "+File.generic_string()); return D;
        }
        auto CopyJson(FJsonNodeRef To,FJsonNodeView From) -> void
        {
            if (From.IsObject()) { To.EnsureObject(); From.ForEachObjectMember([&](std::string_view Key,FJsonNodeView V){ CopyJson(To.AddObject(Key),V); }); }
            else if (From.IsArray()) { To.EnsureArray(); for (size_t I=0;I<From.Num();++I) CopyJson(To.AppendObject(),From.GetView(I)); }
            else if (From.IsString()) To.SetValue(From.GetString());
            else if (From.IsBool()) To.SetValue(From.GetBool());
            else if (From.IsInt()) To.SetValue(From.GetInt());
            else if (From.IsUInt()) To.SetValue(From.GetUInt());
            else To.SetValue(nullptr);
        }
        auto Save(const Path& File,std::string_view Bytes) -> void
        {
            std::filesystem::create_directories(File.parent_path());
            std::ofstream Stream(File,std::ios::binary); Stream.write(Bytes.data(),static_cast<std::streamsize>(Bytes.size()));
            Require(Stream.good(),"Cannot write: "+File.generic_string());
        }
#if defined(__APPLE__)
        auto MachImports(const Path& File, FJsonNodeView Policy, std::string& ImageUuid) -> std::vector<std::string>
        {
            Require(Text(Policy,"SystemPolicy")=="macos-system-v1","Expected macOS prerequisite policy");
            const auto Roots=Policy.GetView("SystemLibraryRoots");
            const auto Bytes=FFileHelper::LoadFileToArray(File);
            mach_header_64 Header{};
            Require(Bytes && Bytes->size()>=sizeof(Header),"Missing Mach-O header");
            std::memcpy(&Header,Bytes->data(),sizeof(Header));
            Require(Header.magic==MH_MAGIC_64 && Header.cputype==CPU_TYPE_ARM64
                && Header.sizeofcmds<=Bytes->size()-sizeof(Header),"Expected arm64 Mach-O: "+File.string());
            auto Cursor=reinterpret_cast<const char*>(Bytes->data())+sizeof(Header);
            const auto End=Cursor+Header.sizeofcmds;
            std::vector<std::string> Result;
            for(uint32 I=0;I<Header.ncmds;++I)
            {
                load_command Command{};
                Require(End-Cursor>=sizeof(Command),"Truncated Mach-O load command");
                std::memcpy(&Command,Cursor,sizeof(Command));
                Require(Command.cmdsize>=sizeof(Command) && Command.cmdsize<=End-Cursor,"Invalid Mach-O command length");
                const auto CommandString=[&](uint32 Offset, size_t Minimum) {
                    Require(Offset>=Minimum && Offset<Command.cmdsize,"Invalid Mach-O string offset");
                    const auto Name=Cursor+Offset;
                    const auto Stop=static_cast<const char*>(std::memchr(Name,0,Command.cmdsize-Offset));
                    Require(Stop && Stop!=Name,"Invalid Mach-O string");
                    return std::string(Name,Stop);
                };
                if(Command.cmd==LC_UUID)
                {
                    uuid_command Uuid{};
                    Require(Command.cmdsize>=sizeof(Uuid) && ImageUuid.empty(),"Invalid Mach-O UUID command");
                    std::memcpy(&Uuid,Cursor,sizeof(Uuid));
                    uuid_string_t Value{};
                    uuid_unparse_lower(Uuid.uuid,Value);
                    ImageUuid=Value;
                }
                if(Command.cmd==LC_RPATH)
                {
                    rpath_command RPath{};
                    Require(Command.cmdsize>=sizeof(RPath),"Invalid rpath command");
                    std::memcpy(&RPath,Cursor,sizeof(RPath));
                    const auto PathName=CommandString(RPath.path.offset,sizeof(RPath));
                    Require(PathName=="@loader_path" || PathName=="@executable_path",
                        "Non-relocatable Mach-O search path: "+PathName);
                }
                if(Command.cmd==LC_LOAD_DYLIB || Command.cmd==LC_LOAD_WEAK_DYLIB ||
                    Command.cmd==LC_REEXPORT_DYLIB || Command.cmd==LC_LOAD_UPWARD_DYLIB)
                {
                    dylib_command Library{};
                    Require(Command.cmdsize>=sizeof(Library),"Invalid dylib command");
                    std::memcpy(&Library,Cursor,sizeof(Library));
                    const Path Import(CommandString(Library.dylib.name.offset,sizeof(Library)));
                    bool System=false;
                    for(size_t J=0;J<Roots.Num();++J)
                    {
                        const auto Root=Roots.GetView(J).GetString();
                        Require(Root=="/usr/lib/" || Root=="/System/Library/","Unsupported macOS system root");
                        if(Import.lexically_normal().string().starts_with(Root)) System=true;
                    }
                    if(!System)
                    {
                        Require(Import.parent_path()=="@rpath" || Import.parent_path()=="@loader_path",
                            "Non-relocatable Mach-O import: "+Import.string());
                        Result.push_back(Import.filename().string());
                    }
                }
                Cursor+=Command.cmdsize;
            }
            Require(Cursor==End,"Invalid Mach-O command table");
            return Result;
        }
#endif
        auto Imports(const Path& File, FJsonNodeView Policy, bool Mac, std::string& ImageUuid) -> std::vector<std::string>
        {
#if defined(__APPLE__)
            if (Mac) return MachImports(File,Policy,ImageUuid);
#else
            (void)Policy; (void)Mac; (void)ImageUuid;
#endif
            const auto Bytes=FFileHelper::LoadFileToArray(File); Require(Bytes.has_value(),"Cannot inspect PE: "+File.generic_string());
            const auto& B=*Bytes;
            const auto U16=[&](size_t O) { Require(O<=B.size() && B.size()-O>=2,"Truncated PE"); uint16 V; std::memcpy(&V,B.data()+O,2); return V; };
            const auto U32=[&](size_t O) { Require(O<=B.size() && B.size()-O>=4,"Truncated PE"); uint32 V; std::memcpy(&V,B.data()+O,4); return V; };
            const auto U64=[&](size_t O) { Require(O<=B.size() && B.size()-O>=8,"Truncated PE"); uint64 V; std::memcpy(&V,B.data()+O,8); return V; };
            Require(U16(0)==0x5a4d,"Not a PE binary"); const size_t PE=U32(0x3c); Require(U32(PE)==0x4550,"Invalid PE signature"); Require(U16(PE+4)==0x8664,"Only x64 PE machine staging is supported");
            const auto Count=U16(PE+6),Size=U16(PE+20); const size_t Opt=PE+24;
            const auto Magic=U16(Opt); Require(Magic==0x20b,"Only x64 PE staging is supported");
            const size_t Dirs=Opt+112,Sections=Opt+Size; Require(Size>=112+14*8,"Truncated PE directories");
            const auto Offset=[&](uint64 RVA) -> size_t {
                for (size_t I=0;I<Count;++I) { const size_t S=Sections+I*40; const uint64 Start=U32(S+12);
                    if (RVA>=Start && RVA<Start+std::max(U32(S+8),U32(S+16))) return static_cast<size_t>(U32(S+20)+RVA-Start); }
                throw std::runtime_error("Unmapped PE import RVA");
            };
            std::vector<std::string> Result;
            for (const auto& [Index,Stride]:{std::pair{1u,20u},std::pair{13u,32u}})
            {
                const auto RVA=U32(Dirs+Index*8),Length=U32(Dirs+Index*8+4); if (!RVA) continue;
                size_t Cursor=Offset(RVA); bool End=false;
                for (size_t I=0;I<std::min<size_t>(Length/Stride+1,65536);++I,Cursor+=Stride)
                {
                    bool Zero=true; for (size_t J=0;J<Stride;J+=4) Zero=Zero && U32(Cursor+J)==0;
                    if (Zero) { End=true; break; }
                    uint64 Name=U32(Cursor+(Index==1?12:4));
                    if (Index==13 && !(U32(Cursor)&1)) Name-=U64(Opt+24);
                    size_t Start=Offset(Name),Stop=Start;
                    while (Stop<B.size() && B[Stop]!=std::byte{0} && Stop-Start<4096) ++Stop;
                    Require(Stop<B.size() && Stop>Start && Stop-Start<4096,"Invalid PE library name");
                    std::string Library(reinterpret_cast<const char*>(B.data()+Start),Stop-Start);
                    Require(Library.find_first_of("/\\:")==std::string::npos,"Invalid PE library identity");
                    Result.push_back(StringUtils::FoldAscii(Library));
                }
                Require(End,"Unterminated PE imports");
            }
            return Result;
        }
        struct FGameCookInputs
        {
            FJsonDocument Snapshot,RuntimeSnapshot;
            FByteBuffer OriginalManifest;
            std::string OriginalEvidence;
        };
        struct FStagingPlan
        {
            FGameCookInputs Cook;
            FJsonDocument Selection,Descriptor;
            FNativeDeployment Native;
            FByteBuffer DeliveryManifest;
            std::set<std::string> NativeBinaries,NativeLibraries,RequiredFiles;
            std::map<std::string,Path> Files;
            std::map<std::string,std::string> Hashes,ImageUuids;
            std::string SelectedReceiptJson,AvailabilityReceiptJson,AvailabilityHash,Executable;
        };
        // Delivery may rename DurinGame. Select symbols by the validated input UUID
        // and original file name. The copy loop checks the delivered bytes by hash.
        auto PublishSymbols(const FStagingPlan& Plan,const Path& Archive,const Path& Evidence) -> void
        {
            FJsonDocument Manifest;
            auto Images=Manifest.GetMutableRoot();
            Images.EnsureArray();
            for(const auto& [Relative,Uuid]:Plan.ImageUuids)
            {
                const auto Bundle=Plan.Files.at(Relative).filename().string()+".dSYM";
                const auto Source=Archive/Uuid/Bundle;
                const bool Present=!Uuid.empty() && std::filesystem::is_directory(Source);
                auto Entry=Images.AppendObject();
                Entry.SetChildValue("Image",Relative);
                Entry.SetChildValue("Uuid",Uuid);
                Entry.SetChildValue("Architecture","arm64");
                Entry.SetChildValue("Available",Present);
                if(Present)
                {
                    const auto Destination=Evidence/Uuid;
                    std::filesystem::create_directories(Destination);
                    std::filesystem::copy(Source,Destination/Bundle,
                        std::filesystem::copy_options::recursive | std::filesystem::copy_options::skip_symlinks);
                }
            }
            Save(Evidence/"Symbols.json",Manifest.ToString());
        }
        auto AsText(FByteView Bytes) -> std::string_view
        {
            return {reinterpret_cast<const char*>(Bytes.data()),Bytes.size()};
        }

        // The callback consumes only bytes verified against this exact manifest.
        template<typename Visitor>
        auto AdmitGameCook(const Path& Root,FGameCookInputs& P,Visitor&& Visit) -> FCookManifest
        {
            auto Bytes=FFileHelper::LoadFileToArray(Root/"CookManifest.bin",{.MaximumBytes=256ull*1024*1024+48});
            FCookManifest Manifest;
            Require(Bytes && DecodeCookManifest(*Bytes,Manifest) && Manifest.Layout==ECookLayout::Workspace
                && Manifest.TargetProfile==ECookTargetProfile::Game,"Expected a committed Game workspace. Recook into a fresh root.");
            P.OriginalManifest=std::move(*Bytes);
            for (const auto& Entry:Manifest.Entries)
            {
                const auto Source=ResolveDeploymentPath(Root,Entry.RelativePath);
                if (Entry.Kind==ECookManifestEntryKind::CookedPackage)
                    Require(!PackageFiles::CheckAlternate(Source),"Invalid or conflicting cooked package: "+Entry.RelativePath);
                const auto Data=FFileHelper::LoadFileToArray(Source,{.MaximumBytes=Entry.FileSize});
                Require(Data && Data->size()==Entry.FileSize && FXxHash128::HashBuffer(*Data)==FXxHash128{Entry.HashLow,Entry.HashHigh},
                    "Cook output missing/corrupt: "+Entry.RelativePath);
                const FByteView Payload(*Data);
                if (Entry.RelativePath==CookLayout::Evidence)
                {
                    P.OriginalEvidence=AsText(Payload);
                    Require(P.Snapshot.Parse(P.OriginalEvidence).has_value(),"Invalid Cook evidence");
                }
                if (Entry.RelativePath==CookLayout::Snapshot)
                    Require(P.RuntimeSnapshot.Parse(AsText(Payload)).has_value(),"Invalid runtime snapshot");
                Visit(Entry,Payload);
            }
            Require(P.Snapshot.IsValid() && P.RuntimeSnapshot.IsValid(),"Runtime snapshot/evidence missing; recook before staging");
            FJsonDocument Projection;
            std::string ProjectionError;
            if (!MakeRuntimeCookSnapshot(P.Snapshot.GetRootView(),Projection,ProjectionError))
                throw std::runtime_error(ProjectionError);
            Require(Projection.ToString(EJsonFormat::Compact)==P.RuntimeSnapshot.ToString(EJsonFormat::Compact),"Cook runtime/evidence drift; recook");
            const auto S=P.Snapshot.GetRootView();
            Require(GetTargetPlatformName(Manifest.TargetPlatform)==Text(S,"Platform"),"Mismatched Cook platform");
            Require(std::ranges::any_of(Manifest.Entries,[](const auto& Entry) {
                return Entry.Kind==ECookManifestEntryKind::ShaderLibrary;
            }),"Cooked Shader library missing; recook");
            return Manifest;
        }

        auto MakePlan(const FExportTarget& Target,const std::function<bool()>& Cancel,std::string& Category) -> FStagingPlan
        {
            FStagingPlan P;
            const auto Check=[&] { if (Cancel && Cancel()) throw std::runtime_error("cancelled"); };
            const auto Add=[&](const Path& Source,const std::string& Relative,std::string Expected="") {
                Check(); (void)ResolveDeploymentPath(Target.Output.parent_path(),Relative);
                Require(std::filesystem::is_regular_file(Source),"Missing required runtime file: "+Source.generic_string());
                const auto Hash=FileSha256(Source); Require(Expected.empty() || Hash==Expected,"Cook/native input changed: "+Source.generic_string());
                const auto Key=StringUtils::FoldAscii(Relative);
                if (P.Hashes.contains(Key)) Require(P.Hashes.at(Key)==Hash,"Conflicting runtime files: "+Relative);
                P.Hashes[Key]=Hash; P.Files[Relative]=std::filesystem::canonical(Source);
            };
            Category="identity";
            std::map<std::string,std::string> CookHashes;
            auto CM=AdmitGameCook(Target.Cook,P.Cook,[&](const FCookManifestEntry& Entry,FByteView Bytes) {
                Check();
                CookHashes.emplace(Entry.RelativePath,BytesSha256(Bytes));
            });
            const auto S=P.Cook.Snapshot.GetRootView();
            Require(Text(S,"Platform")==Target.Platform,"Unsupported/mismatched Cook platform");
            Require(Text(S,"Configuration")==Target.Configuration,"Cook/Game configuration differs");
            Require(P.Selection.Parse(Text(S,"Selection")).has_value() && P.Descriptor.Parse(Text(S,"ProjectDescriptor")).has_value(),"Invalid frozen Cook selection");
            Require(Target.ProjectDescriptorJson==P.Descriptor.ToString(EJsonFormat::Compact),"Project changed since Cook; recook");
            const auto Startup=ReadPluginStartupSnapshot(Target.Project);
            Require(Startup.has_value(),Startup?"":Startup.error());
            Require(Text(S,"PluginStartupConfig")== (Startup->empty()?std::string("{}"):*Startup),
                "Plugin startup configuration differs from Cook; recook");
            FPluginResolveRequest Resolve; Resolve.EngineRoot=Target.Engine; Resolve.ProjectFile=Target.Project; Resolve.Platform=Target.Platform; Resolve.RuntimeVariant="DurinGame";
            const auto WorkspaceRoot=Target.Engine.parent_path();
            auto Workspace=Read(WorkspaceRoot/"Durin.dworkspace"); const auto Projects=Workspace.GetRootView().GetView("Projects");
            for (size_t I=0;I<Projects.Num();++I) {
                const auto File=ResolveDeploymentPath(WorkspaceRoot,Projects.GetView(I).GetString());
                Resolve.ProjectFiles.push_back(Text(Read(File).GetRootView(),"ProjectName")==Target.ProjectName?Target.Project:File);
            }
            auto Current=ResolvePlugins(Resolve); Require(Current.has_value(),Current?"":Current.error());
            FJsonDocument CurrentJson; Require(CurrentJson.Parse(Current->ManifestJson).has_value(),"Invalid resolved selection");
            Require(CurrentJson.ToString(EJsonFormat::Compact)==P.Selection.ToString(EJsonFormat::Compact),"Selection changed since Cook; recook");
            const auto Receipt=ReadNativeReceipt(Target.Receipt,{Target.Engine,
                Target.ProjectProducts.empty()?Target.Project.parent_path():Target.ProjectProducts,
                Target.Artifacts,Target.Dependencies},P.Cook.RuntimeSnapshot.GetRootView(),P.Selection.GetRootView());
            P.Native=SelectNativeDeployment(Receipt,P.Cook.RuntimeSnapshot.GetRootView(),*Current);
            ValidateNativeDeployment(P.Native,P.Cook.RuntimeSnapshot.GetRootView());
            P.AvailabilityReceiptJson=Receipt.Bytes;
            P.AvailabilityHash=BytesSha256(std::as_bytes(std::span(Receipt.Bytes)));
            if (Target.Prebuilt)
                Require(P.AvailabilityHash==Target.BundledReceiptHash,"Prebuilt receipt changed; rebundle");
            P.SelectedReceiptJson=P.Native.SelectedReceipt.ToString(EJsonFormat::Compact);
            for(const auto& Product:P.Native.Products)
            {
                if(Product.Kind=="NativeLibrary" || Product.Kind=="Executable") P.NativeBinaries.insert(Product.Destination);
                if(Product.Kind=="NativeLibrary") P.NativeLibraries.insert(Product.Destination);
                if(Product.Kind=="Executable") P.Executable=Product.Destination;
                Add(Product.Source,Product.Destination,Product.Sha256);
            }
            auto System=Read(Target.Policy); std::set<std::string> SystemNames;
            for (const auto* Key:{"SystemLibraries","ApiSetContracts",Text(S,"Configuration")=="Debug"?"DebugCRTLibraries":"ReleaseCRTLibraries"})
            { const auto List=System.GetRootView().GetView(Key); for (size_t I=0;I<List.Num();++I) SystemNames.insert(List.GetView(I).GetString()); }
            const auto External=System.GetRootView().GetView("ExternalPrerequisites");
            for (size_t I=0;I<External.Num();++I) SystemNames.insert(Text(External.GetView(I),"Library"));
            std::map<std::string,std::string> NativeNames; std::vector<std::string> Queue;
            for (const auto& Relative:P.NativeBinaries)
            { const auto Name=StringUtils::FoldAscii(Path(Relative).filename().generic_string()); Require(NativeNames.emplace(Name,Relative).second,"Duplicate native loader identity: "+Name); Queue.push_back(Relative); }
            for (size_t I=0;I<Queue.size();++I)
            {
                Check(); for (const auto& Name:Imports(P.Files.at(Queue[I]),System.GetRootView(),Target.Platform=="MacOS",P.ImageUuids[Queue[I]]))
                {
                    if (Target.Platform=="MacOS")
                    {
                        Require(P.NativeLibraries.contains("Binaries/MacOS/"+Name),"Missing declared dylib: "+Name+" imported by "+Queue[I]);
                        continue;
                    }
                    if (NativeNames.contains(Name)) continue;
                    Require(SystemNames.contains(Name),"Missing declared native dependency: "+Name+" imported by "+Queue[I]);
                }
            }
            for (const auto& [Relative,Source]:P.Files)
            {
                Require(Relative!="CookManifest.bin","Colliding delivery destination: "+Relative);
                P.RequiredFiles.insert(Relative);
            }
            for (const auto& [Relative,Hash]:CookHashes)
            {
                Require(!P.Hashes.contains(StringUtils::FoldAscii(Relative)),"Colliding delivery destination: "+Relative);
                Add(ResolveDeploymentPath(Target.Cook,Relative),Relative,Hash);
            }
            const auto ManifestHash=BytesSha256(P.Cook.OriginalManifest);
            Require(Target.BundledManifestHash.empty() || ManifestHash==Target.BundledManifestHash,"Bundled Cook changed; rebundle");
            Add(Target.Cook/"CookManifest.bin","CookManifest.bin",ManifestHash);
            std::erase_if(CM.Entries,[](const auto& Entry){return Entry.RelativePath==CookLayout::Evidence;});
            CM.Layout=ECookLayout::Delivery;
            for (auto& Entry:CM.Entries) Entry.RelativePath.erase(0,std::string_view(CookLayout::Prefix).size());
            Require(static_cast<bool>(EncodeCookManifest(CM,P.DeliveryManifest)),"Cannot project runtime Cook manifest");
            P.RequiredFiles.insert({"Content/CookManifest.bin","Content/RuntimeCook.json","Content/Shaders/ShaderLibrary.dslb","Config/PrerequisitePolicy.json","Config/Defaults/DurinGame.yaml","Config/Project.yaml","Config/DurinGame.yaml"});
            std::set<std::string> DeliveryPaths{"runtime.json","rungame.bat","content/cookmanifest.bin","config/prerequisitepolicy.json","config/defaults/duringame.yaml","config/project.yaml","config/duringame.yaml"};
            for(const auto& [Relative,Source]:P.Files)
                if(Relative!=CookLayout::Evidence && Relative!="CookManifest.bin")
                    Require(DeliveryPaths.insert(StringUtils::FoldAscii(Relative)).second,"Colliding delivery destination: "+Relative);
            return P;
        }
    }

    auto CopyPrebuiltCook(const Path& Root,const Path& Receipt,const Path& Destination) -> std::expected<void,std::string>
    {
        try
        {
            Require(Root.is_absolute() && Receipt.is_absolute() && Destination.is_absolute() && std::filesystem::create_directory(Destination),
                "Prebuilt Cook requires absolute paths and a fresh destination");
            FGameCookInputs Plan;
            AdmitGameCook(Root,Plan,[&](const FCookManifestEntry& Entry,FByteView Bytes) {
                const auto File=ResolveDeploymentPath(Destination,Entry.RelativePath);
                Require(!std::filesystem::exists(File),"Colliding prebuilt Cook destination: "+Entry.RelativePath);
                Save(File,AsText(Bytes));
            });
            (void)ReadCookReceipt(Receipt,Plan.RuntimeSnapshot.GetRootView());
            Save(Destination/"CookManifest.bin",AsText(Plan.OriginalManifest));
            return {};
        }
        catch (const std::exception& Error) { return std::unexpected(Error.what()); }
    }

    void StageGame(const FExportTarget& Target,const std::function<bool()>& IsCancelled,
        const FStageProgress& Progress,std::string& Category,std::string& Fingerprint)
    {
        auto Plan=MakePlan(Target,IsCancelled,Category); Category="stage";
        const auto Snapshot=Plan.Cook.Snapshot.GetRootView();
        // Content fingerprint is independent of output/correlation paths.
        std::string DigestInput; for (const auto& [Relative,Source]:Plan.Files) DigestInput+=Relative+":"+Plan.Hashes.at(StringUtils::FoldAscii(Relative))+"\n";
        // Bind the selected input bytes in the completed product fingerprint.
        DigestInput+="AvailabilityReceipt:"+Plan.AvailabilityHash+"\n";
        DigestInput+="NativeReceipt:"+BytesSha256(std::as_bytes(std::span(Plan.SelectedReceiptJson.data(),Plan.SelectedReceiptJson.size())))+"\n";
        DigestInput+="PrerequisitePolicy:"+FileSha256(Target.Policy)+"\n";
        Fingerprint=BytesSha256(std::as_bytes(std::span(DigestInput.data(),DigestInput.size())));
        const auto Check=[&] { if (IsCancelled && IsCancelled()) throw std::runtime_error("cancelled"); };
        Check();
        std::filesystem::create_directories(Target.Output.parent_path());
        Require(std::filesystem::create_directory(Target.Output),"Stage destination already exists; choose a fresh directory");
        const auto Runtime=Target.Output;
        const auto Name=Text(Plan.Descriptor.GetRootView(),"ProjectName");

        uint64 Copied=0;
        for (const auto& [Relative,Source]:Plan.Files)
        {
            Progress("stage",Relative,Copied++,static_cast<uint64>(Plan.Files.size()));
            Check();
            Require(FileSha256(Source)==Plan.Hashes.at(StringUtils::FoldAscii(Relative)),"Input changed during Stage: "+Relative);
            if (Relative==CookLayout::Evidence || Relative=="CookManifest.bin") continue;
            const auto Target=ResolveDeploymentPath(Runtime,Relative); std::filesystem::create_directories(Target.parent_path());
            std::filesystem::copy_file(Source,Target); Require(FileSha256(Target)==Plan.Hashes.at(StringUtils::FoldAscii(Relative)),"Copied file differs: "+Relative);
        }
        Save(Runtime/"Content/CookManifest.bin",std::string_view(reinterpret_cast<const char*>(Plan.DeliveryManifest.data()),Plan.DeliveryManifest.size()));
        Save(Runtime/"Config/Defaults/DurinGame.yaml",Text(Snapshot,"EngineGameDefaults"));
        Save(Runtime/"Config/Project.yaml",Text(Snapshot,"Project.yaml")); Save(Runtime/"Config/DurinGame.yaml",Text(Snapshot,"DurinGame.yaml"));
        FJsonDocument Manifest; auto M=Manifest.GetMutableRoot(); M.EnsureObject(); M.SetChildValue("SchemaVersion",2);
        auto Identity=M.AddObject("Identity"); Identity.SetChildValue("EngineBuild",Plan.Native.EngineBuild); Identity.SetChildValue("RuntimeVariant","DurinGame");
        for (const auto* Key:{"Platform","Configuration","ToolchainABI"}) Identity.SetChildValue(Key,Text(Snapshot,Key));
        const bool Mac=Target.Platform=="MacOS";
        const auto BinariesDir="Binaries/"+Target.Platform;
        Identity.SetChildValue("Architecture",Mac?"arm64":"x64"); Identity.SetChildValue("Target","DurinLauncher"); Identity.SetChildValue("Project",Name);

        M.SetChildValue("ApplicationId",Text(Plan.Cook.RuntimeSnapshot.GetRootView(),"ApplicationId")); M.SetChildValue("Executable",Plan.Executable);
        auto Paths=M.AddObject("Paths"); Paths.SetChildValue("Engine","."); Paths.SetChildValue("Project",".");
        Paths.SetChildValue("EngineContent","Content/Engine"); Paths.SetChildValue("ProjectContent","Content/Game"); Paths.SetChildValue("Binaries",BinariesDir); Paths.SetChildValue("ThirdParty",BinariesDir); Paths.SetChildValue("Config","Config"); Paths.SetChildValue("Cook","Content");
        auto Project=M.AddObject("Project"); Project.SetChildValue("Name",Name); auto Roots=Project.AddArray("BaseModules");
        const auto Base=Plan.Descriptor.GetRootView().GetView("BaseModules");
        if (Base.IsArray()) CopyJson(Roots,Base); else Plan.Descriptor.GetRootView().GetView("ModuleDirs").ForEachObjectMember([&](std::string_view K,FJsonNodeView){Roots.AppendValue(K);});
        auto Extra=Plan.Descriptor.GetRootView().GetView("ExtraModules").GetView("DurinGame"); if (Extra.IsObject()) Extra=Extra.GetView("Modules"); for (size_t I=0;I<Extra.Num();++I) Roots.AppendValue(Extra.GetView(I).GetString());
        auto User=M.AddObject("UserData"); User.SetChildValue("Policy",Mac?"ApplicationSupport":"LocalAppData"); User.SetChildValue("Namespace","Durin");
        CopyJson(M.AddObject("Prerequisites"),Plan.Native.SelectedReceipt.GetRootView().GetView("Prerequisites"));
        const auto HashEntry=[&](FJsonNodeRef Item,const std::string& Relative) { Item.SetChildValue("Path",Relative); Item.SetChildValue("Sha256",FileSha256(Runtime/Relative)); };
        auto Cook=M.AddObject("Cook"); HashEntry(Cook.AddObject("Manifest"),"Content/CookManifest.bin"); HashEntry(Cook.AddObject("Snapshot"),"Content/RuntimeCook.json"); HashEntry(Cook.AddObject("ShaderLibrary"),"Content/Shaders/ShaderLibrary.dslb");
        Cook.SetChildValue("SelectionFingerprint",Text(Plan.Cook.RuntimeSnapshot.GetRootView(),"SelectionFingerprint"));
        // Full source/backend/native provenance is an external immutable generation.
        const auto Evidence=Path(Target.Output.generic_string()+".evidence");
        Require(std::filesystem::create_directory(Evidence),"Stage evidence directory already exists");
        if(Mac && !Target.Prebuilt)
            PublishSymbols(Plan,Target.Artifacts.parent_path()/"Symbols"/"MacOS",Evidence/"Symbols");
        Save(Evidence/"TargetReceipt.json",Plan.SelectedReceiptJson); M.SetChildValue("NativeReceiptSha256",FileSha256(Evidence/"TargetReceipt.json"));
        Save(Evidence/"AvailabilityReceipt.json",Plan.AvailabilityReceiptJson);
        Save(Evidence/"ExportEvidence.json",Plan.Cook.OriginalEvidence); Save(Evidence/"Backend.json",Target.BackendJson);
        FJsonDocument Sources; auto Inputs=Sources.GetMutableRoot(); Inputs.EnsureArray();
        for (const auto& [Relative,Source]:Plan.Files) {auto I=Inputs.AppendObject(); I.SetChildValue("Source",Source.generic_string()); I.SetChildValue("Logical",Relative); I.SetChildValue("Sha256",Plan.Hashes.at(StringUtils::FoldAscii(Relative)));}
        Save(Evidence/"Sources.json",Sources.ToString());
        Save(Evidence/"CookManifest.bin",AsText(Plan.Cook.OriginalManifest));
        std::filesystem::create_directories(Runtime/"Config"); std::filesystem::copy_file(Target.Policy,Runtime/"Config/PrerequisitePolicy.json");
        auto NativeLibraries=M.AddArray("NativeLibraries");
        for(const auto& Relative:Plan.NativeLibraries) NativeLibraries.AppendValue(Relative);
        auto Plugins=M.AddArray("Plugins"); const auto Frozen=Plan.Selection.GetRootView(); const auto Selected=Frozen.GetView("Plugins"); for (size_t I=0;I<Selected.Num();++I) Plugins.AppendValue(Text(Selected.GetView(I),"Id"));
        auto Binaries=M.AddArray("Binaries");
        for (const auto& Binary:Plan.Native.Plugins) { auto Item=Binaries.AppendObject(); Item.SetChildValue("Module",Binary.Module.Name); Item.SetChildValue("Owner",Binary.Module.Owner); Item.SetChildValue("Phase",Binary.Module.Phase); Item.SetChildValue("Path",Binary.Binary); auto Deps=Item.AddArray("RuntimeDependencies"); for (const auto& File:Binary.Dependencies) Deps.AppendValue(File); }
        auto Mounts=M.AddArray("Mounts");
        const auto Mount=[&](std::string_view Virtual,std::string_view Relative) { auto Item=Mounts.AppendObject(); Item.SetChildValue("VirtualRoot",Virtual); Item.SetChildValue("Path","Content/"+std::string(Relative)); return Item.AddArray("CanReference"); };
        Mount("/Engine/","Engine"); Mount("/Game/","Game").AppendValue("/Engine/"); const auto PluginMounts=Snapshot.GetView("Mounts");
        for (size_t I=0;I<PluginMounts.Num();++I) { const auto V=Text(PluginMounts.GetView(I),"VirtualRoot"); auto Refs=Mount(V,V.substr(1,V.size()-2)); CopyJson(Refs,PluginMounts.GetView(I).GetView("CanReference")); }
        auto Config=M.AddObject("ConfigurationFiles"); Config.SetChildValue("Project","Config/Project.yaml"); Config.SetChildValue("Application","Config/DurinGame.yaml"); Config.SetChildValue("Defaults","Config/Defaults/DurinGame.yaml");
        auto Files=M.AddArray("Files");
        // CookManifest alone catalogs assets; runtime Files binds native/config/snapshot/Shader inputs.
        for (const auto& Relative:Plan.RequiredFiles) HashEntry(Files.AppendObject(),Relative);
        Save(Runtime/"Runtime.json",Manifest.ToString());
        if(!Mac) Save(Runtime/"RunGame.bat","@echo off\r\n\"%~dp0"+Plan.Executable+"\" --runtime-manifest=\"%~dp0Runtime.json\" %*\r\n");
        auto Valid=ReadRuntimePathContext(Runtime/"Runtime.json",Runtime/Plan.Executable,false); Require(Valid.has_value(),Valid?"":Valid.error());
        FPluginResolution AdmittedSelection; std::vector<FAdmittedPluginBinary> Admitted; FPluginResources Resources; std::string Reason;
        const FPluginBuildIdentity TargetIdentity{Plan.Native.EngineBuild,Target.Platform,Mac?"arm64":"x64",Text(Snapshot,"Configuration"),"DurinGame",Text(Snapshot,"ToolchainABI")};
        const auto AdmittedOk=ReadPluginRuntimeInventory(Runtime/"Runtime.json","",TargetIdentity,AdmittedSelection,Admitted,Resources,Reason);
        Require(AdmittedOk,"Delivery admission failed: "+Reason);
        Check();
        Require(FileSha256(Target.Receipt)==Plan.AvailabilityHash,
            "Availability receipt changed during Stage");
    }
}
