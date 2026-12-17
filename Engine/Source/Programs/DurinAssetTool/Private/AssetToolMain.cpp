#include "PackageTools.h"
#include "Tasks/TaskScheduler.h"
#include "Async/AsyncFileHandle.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Misc/FeedbackContext.h"
#include "HAL/PlatformLibrary.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "HAL/PlatformProcess.h"
#include "Profiling/Profiling.h"
#include "Asset/PackageSerialization.h"
#if DURIN_WITH_EDITOR
#include "DerivedDataCache/DerivedDataCacheDiagnostics.h"
#include "AssetTools/IAssetTools.h"
#include "AssetForge/Builtins/StandardMaterialFunctions.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#endif
#include "AssetRegistry/Scan.h"
#include "Asset/Mutation.h"
#include "Asset/Load.h"
#include "Asset/Asset.h"
#include "Asset/AssetCook.h"
#include "AssetMaintenance/CanonicalResave.h"
#include "AssetMaintenance/CompatibilityAudit.h"
#include "Asset/AssetSaveReadiness.h"

#include "Asset/AssetCompilingManager.h"
#include "Asset/PackageInventory.h"
#include "Asset/References.h"
#include "Asset/Cook.h"

#include "CoreGlobals.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/Package.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Level.h"
#include "HAL/PlatformMisc.h"
#include "Json/Json.h"
#include "Logging/Logger.h"
#include "Misc/FileHelper.h"
#include "Misc/Name.h"
#include "Misc/Paths.h"
#include "Misc/MountPaths.h"
#include "Project/Project.h"
#include "Project/GameProduct.h"
#include "ProjectDescriptor.h"
#include "Interfaces/IProjectManager.h"
#include "Plugins/PluginResources.h"
#include "Collision/CollisionTypes.h"
#include "Plugins/PluginCook.h"
#include "Plugins/PluginManagement.h"
#include "Misc/AppConfig.h"
#include "Misc/TargetIdentity.h"
#include "Modules/ModuleManager.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialFunction.h"
#include "StaticMesh/StaticMesh.h"
#include "Texture/Texture2D.h"
#include "Texture/TextureCube.h"
#include "Texture/VolumeTexture.h"
#include <csignal>

namespace
{
	std::atomic_bool GCancelled = false;
	auto HandleInterrupt(int) -> void { GCancelled.store(true, std::memory_order_relaxed); }

	auto PrepareCanonicalResaveAsset(
		const Durin::FPackagePath& Path, Durin::DObject* Asset
	)
		-> std::expected<void, Durin::UnifiedError::FError>
	{
		if (GCancelled.load(std::memory_order_relaxed))
			return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::Cancelled, "Canonical resave was cancelled before asset compilation completed."});
		(void)Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Asset);
		return Durin::ValidateAssetSaveReadiness(Asset);
	}

	enum class EOperation : uint8
	{
		Check,
		Resave,
		StorageInventory,
		IdentityAudit,
		MaterialFunctions,
		MaterialFoundation,
		MaterialRust,
		MaterialTemplate,
		Cook,
        StageInfo,
	};

	enum class EOutputFormat : uint8
	{
		Json,
		Human
	};

	enum class EOption : uint32
	{
		Project = 1 << 0,
		Json = 1 << 1,
		All = 1 << 2,
		Apply = 1 << 3,
		Scope = 1 << 4,
		Output = 1 << 5,
		Target = 1 << 6,
		Profile = 1 << 7,
		Root = 1 << 8,
		NoIncremental = 1 << 9,
		DryRun = 1 << 10,
		RecompressTextures = 1 << 11,
        TargetReceipt = 1 << 12,
		PluginContent = 1 << 13,
		ExplainPackage = 1 << 14,
		BackendMetadata = 1 << 15,
		Configuration = 1 << 16,
		AllowedPreset = 1 << 17,
	};

	constexpr auto OptionBit(EOption Option) -> uint32
	{
		return static_cast<uint32>(Option);
	}

	auto OperationName(EOperation Operation) -> std::string_view
	{
		switch (Operation)
		{
		case EOperation::Check: return "check";
		case EOperation::Resave: return "resave";
		case EOperation::StorageInventory: return "storage-inventory";
		case EOperation::IdentityAudit: return "identity-audit";
		case EOperation::MaterialFunctions: return "material-functions";
		case EOperation::MaterialFoundation: return "material-foundation";
		case EOperation::MaterialRust: return "material-rust";
		case EOperation::MaterialTemplate: return "material-template";
		case EOperation::Cook: return "cook";
        case EOperation::StageInfo: return "stage-info";
		}
		return "check";
	}

	auto OptionName(EOption Option) -> std::string_view
	{
		switch (Option)
		{
		case EOption::Project: return "--project";
		case EOption::Json: return "--json";
		case EOption::All: return "--all";
		case EOption::Apply: return "--apply";
		case EOption::Scope: return "scope";
		case EOption::Output: return "--output";
		case EOption::Target: return "--target";
        case EOption::TargetReceipt: return "--target-receipt";
		case EOption::BackendMetadata: return "--backend-metadata";
		case EOption::Configuration: return "--configuration";
		case EOption::AllowedPreset: return "--allowed-preset";
		case EOption::Profile: return "--profile";
		case EOption::Root: return "--root";
		case EOption::ExplainPackage: return "--explain-package";
		case EOption::NoIncremental: return "--no-incremental";
		case EOption::DryRun: return "--dry-run";
		case EOption::RecompressTextures: return "--recompress-texture-sources";
		case EOption::PluginContent: return "--plugin-content";
		}
		return "option";
	}

	struct FOptions
	{
		std::string Project;
		std::string PluginContent;
		EOperation Operation = EOperation::Check;
		EOutputFormat Format = EOutputFormat::Human;
		bool bHelp = false;
		bool bWholeProject = false;
		bool bApply = false;
		bool bRecompressTextures = false;
		bool bIncremental = true;
		bool bDryRun = false;
		std::filesystem::path OutputRoot;
		std::filesystem::path TargetReceipt;
		std::filesystem::path BackendMetadata;
		std::string Configuration;
		std::vector<std::string> AllowedPresets;
		std::string Target;
		std::string TargetProfile;
		std::vector<std::string> CookRoots;
		std::optional<std::string> ExplainPackage;
		std::vector<std::string> Scopes;
		uint32 SpecifiedOptions = 0;
	};

	auto PrintUsage() -> void
	{
		std::cout
			<< "Usage:\n"
			<< "  DurinAssetTool check --project=<project.dproject> [--json]\n"
			<< "  DurinAssetTool resave --project=<project.dproject> <scope>... [--apply] [--json]\n"
			<< "  DurinAssetTool resave --project=<project.dproject> --all [--apply] [--json]\n"
			<< "  resave option: --recompress-texture-sources (includes current packages)\n"
			<< "  resave option: --plugin-content=<id> (only scopes inside the named active plugin)\n"
			<< "  DurinAssetTool storage-inventory --project=<project.dproject>\n"
			<< "  DurinAssetTool identity-audit --project=<project.dproject>\n"
			<< "  DurinAssetTool material-template --project=<project.dproject> <package-path> [--apply]\n"
			<< "  DurinAssetTool material-functions --project=<project.dproject> [--apply]\n"
			<< "  DurinAssetTool material-foundation --project=<project.dproject> [--apply]\n"
			<< "  DurinAssetTool material-rust --project=<Sandbox.dproject> [--apply]\n"
			<< "  DurinAssetTool cook --project=<project.dproject> --output=<absolute-path> "
			<< "--target=win64|macos --profile=game (--target-receipt=<absolute-Game-receipt> | --backend-metadata=<absolute-path> --configuration=Debug|Release [--allowed-preset=NAME]...) [--root=/Game/Path]... [--explain-package=/Game/Path] "
			<< "[--no-incremental] [--dry-run] [--json]\n";
	}

	auto MarkOptionOnce(FOptions& Options, EOption Option, std::string& OutError) -> bool
	{
		const uint32 Bit = OptionBit(Option);
		if ((Options.SpecifiedOptions & Bit) != 0)
		{
			OutError = std::format("{} may be specified only once.", OptionName(Option));
			return false;
		}
		Options.SpecifiedOptions |= Bit;
		return true;
	}

	auto ValidateOptions(const FOptions& Options, std::string& OutError) -> bool
	{
		if (Options.bHelp) return true;
		if (Options.Project.empty())
		{
			OutError = "--project=<path-to-project.dproject> is required.";
			return false;
		}

		constexpr uint32 Check = OptionBit(EOption::Project) | OptionBit(EOption::Json);
		constexpr uint32 Resave = Check | OptionBit(EOption::All)
								  | OptionBit(EOption::Apply) | OptionBit(EOption::Scope) | OptionBit(EOption::RecompressTextures)
								  | OptionBit(EOption::PluginContent);
		constexpr uint32 Storage = OptionBit(EOption::Project);
		constexpr uint32 Cook = Check | OptionBit(EOption::Output)
								| OptionBit(EOption::Target) | OptionBit(EOption::Profile)
								| OptionBit(EOption::Root) | OptionBit(EOption::NoIncremental)
								| OptionBit(EOption::DryRun) | OptionBit(EOption::TargetReceipt) | OptionBit(EOption::ExplainPackage)
								| OptionBit(EOption::BackendMetadata) | OptionBit(EOption::Configuration) | OptionBit(EOption::AllowedPreset);
		const uint32 Allowed = Options.Operation == EOperation::MaterialTemplate
			? Storage | OptionBit(EOption::Apply) | OptionBit(EOption::Scope)
			: (Options.Operation == EOperation::MaterialFunctions || Options.Operation == EOperation::MaterialFoundation || Options.Operation == EOperation::MaterialRust) ? Storage | OptionBit(EOption::Apply) : Options.Operation == EOperation::Resave ? Resave : Options.Operation == EOperation::Check ? Check :
															  Options.Operation == EOperation::Cook ? Cook : Options.Operation == EOperation::StageInfo ? Check | OptionBit(EOption::Output) : Storage;
		const uint32 Unexpected = Options.SpecifiedOptions & ~Allowed;
		constexpr EOption OrderedOptions[] = {
			EOption::Json, EOption::All, EOption::Apply, EOption::Scope,
			EOption::Output, EOption::Target, EOption::Profile, EOption::Root,
			EOption::NoIncremental, EOption::DryRun, EOption::RecompressTextures, EOption::ExplainPackage,
			EOption::TargetReceipt, EOption::BackendMetadata, EOption::Configuration, EOption::AllowedPreset
		};
		for (const EOption Option : OrderedOptions)
			if ((Unexpected & OptionBit(Option)) != 0)
			{
				OutError = std::format("{} is not valid for operation {}.", OptionName(Option), OperationName(Options.Operation));
				return false;
			}
		if (Options.Operation == EOperation::Cook)
		{
			if (Options.SpecifiedOptions & OptionBit(EOption::TargetReceipt))
			{
				if (!Options.TargetReceipt.is_absolute() || (Options.SpecifiedOptions &
					(OptionBit(EOption::BackendMetadata) | OptionBit(EOption::Configuration) | OptionBit(EOption::AllowedPreset))))
				{
					OutError = "cook requires an absolute --target-receipt without backend selectors.";
					return false;
				}
			}
			else if (!Options.BackendMetadata.is_absolute() ||
				(Options.Configuration != "Debug" && Options.Configuration != "Release"))
			{
				OutError = "cook requires --target-receipt or absolute --backend-metadata with --configuration=Debug|Release.";
				return false;
			}
			if (Options.OutputRoot.empty())
			{
				OutError = "cook requires --output=<absolute-path>.";
				return false;
			}
			if (!Options.OutputRoot.is_absolute())
			{
				OutError = "cook --output must be absolute.";
				return false;
			}
			if (!Durin::ParseTargetPlatform(Options.Target)
				|| Durin::ParseTargetProfile(Options.TargetProfile) != Durin::ECookTargetProfile::Game)
			{
				OutError = "cook requires --target=win64|macos --profile=game.";
				return false;
			}
			if (Durin::ParseTargetPlatform(Options.Target) != Durin::GetHostCookPlatform())
			{
				OutError = "Game Cook requires a native host for the requested target platform.";
				return false;
			}
			return true;
		}
		if (Options.Operation == EOperation::MaterialTemplate)
		{
			if (Options.Scopes.size() != 1)
			{
				OutError = "material-template requires exactly one destination package path.";
				return false;
			}
			return true;
		}
		if (Options.Operation != EOperation::Resave) return true;
		if ((Options.SpecifiedOptions & OptionBit(EOption::PluginContent)) != 0)
		{
			const auto Root = std::format("/Plugins/{}", Options.PluginContent);
			if (Options.PluginContent.empty() || Options.bWholeProject || Options.Scopes.empty()
				|| !std::ranges::all_of(Options.Scopes, [&](const std::string& Scope) {
					return Scope == Root || Scope.starts_with(Root + "/");
				}))
			{
				OutError = "--plugin-content requires explicit scopes inside the named plugin.";
				return false;
			}
		}
		if (Options.Scopes.empty() && !Options.bWholeProject)
		{
			OutError = std::format("{} requires at least one scope or --all.",
				OperationName(Options.Operation));
			return false;
		}
		if (Options.bWholeProject && !Options.Scopes.empty())
		{
			OutError = std::format("{} accepts either scopes or --all, not both.",
				OperationName(Options.Operation));
			return false;
		}
		return true;
	}

	auto ParseOptions(int ArgC, char** ArgV, FOptions& OutOptions, std::string& OutError) -> bool
	{
		if (ArgC < 2)
		{
			OutError = "a command is required; use --help for usage.";
			return false;
		}
		const std::string_view Command = ArgV[1];
		if (Command == "--help" || Command == "-h")
		{
			OutOptions.bHelp = true;
			return true;
		}
		if (Command == "check")
			OutOptions.Operation = EOperation::Check;
		else if (Command == "resave")
			OutOptions.Operation = EOperation::Resave;
		else if (Command == "storage-inventory")
			OutOptions.Operation = EOperation::StorageInventory;
		else if (Command == "identity-audit")
			OutOptions.Operation = EOperation::IdentityAudit;
		else if (Command == "material-functions")
			OutOptions.Operation = EOperation::MaterialFunctions;
		else if (Command == "material-foundation")
			OutOptions.Operation = EOperation::MaterialFoundation;
		else if (Command == "material-rust")
			OutOptions.Operation = EOperation::MaterialRust;
		else if (Command == "material-template")
			OutOptions.Operation = EOperation::MaterialTemplate;
		else if (Command == "stage-info")
            OutOptions.Operation = EOperation::StageInfo;
		else if (Command == "cook")
			OutOptions.Operation = EOperation::Cook;
		else
		{
			OutError = std::format("unknown command: {}", Command);
			return false;
		}

		for (int Index = 2; Index < ArgC; ++Index)
		{
			const std::string_view Argument = ArgV[Index];
			if (Argument == "--help" || Argument == "-h")
			{
				OutOptions.bHelp = true;
				continue;
			}
			if (Argument.starts_with("--project="))
			{
				if (!MarkOptionOnce(OutOptions, EOption::Project, OutError)) return false;
				OutOptions.Project = Argument.substr(std::string_view("--project=").size());
			}
			else if (Argument == "--all")
			{
				if (!MarkOptionOnce(OutOptions, EOption::All, OutError)) return false;
				OutOptions.bWholeProject = true;
			}
			else if (Argument == "--apply")
			{
				if (!MarkOptionOnce(OutOptions, EOption::Apply, OutError)) return false;
				OutOptions.bApply = true;
			}
			else if (Argument == "--recompress-texture-sources")
			{
				if (!MarkOptionOnce(OutOptions, EOption::RecompressTextures, OutError)) return false;
				OutOptions.bRecompressTextures = true;
			}
			else if (const std::string_view Prefix = "--plugin-content="; Argument.starts_with(Prefix))
			{
				if (!MarkOptionOnce(OutOptions, EOption::PluginContent, OutError)) return false;
				OutOptions.PluginContent = Argument.substr(Prefix.size());
			}
			else if (Argument == "--json")
			{
				if (!MarkOptionOnce(OutOptions, EOption::Json, OutError)) return false;
				OutOptions.Format = EOutputFormat::Json;
			}
			else if (Argument.starts_with("--output="))
			{
				if (!MarkOptionOnce(OutOptions, EOption::Output, OutError)) return false;
				OutOptions.OutputRoot = Argument.substr(std::string_view("--output=").size());
			}
			else if (Argument.starts_with("--target-receipt="))
            {
                if (!MarkOptionOnce(OutOptions,EOption::TargetReceipt,OutError)) return false;
                OutOptions.TargetReceipt=Argument.substr(std::string_view("--target-receipt=").size());
            }
			else if (const std::string_view Prefix = "--backend-metadata="; Argument.starts_with(Prefix))
			{
				if (!MarkOptionOnce(OutOptions, EOption::BackendMetadata, OutError)) return false;
				OutOptions.BackendMetadata = Argument.substr(Prefix.size());
			}
			else if (const std::string_view Prefix = "--configuration="; Argument.starts_with(Prefix))
			{
				if (!MarkOptionOnce(OutOptions, EOption::Configuration, OutError)) return false;
				OutOptions.Configuration = Argument.substr(Prefix.size());
			}
			else if (const std::string_view Prefix = "--allowed-preset="; Argument.starts_with(Prefix))
			{
				if (Argument.size() == Prefix.size()) { OutError = "Empty allowed preset."; return false; }
				OutOptions.SpecifiedOptions |= OptionBit(EOption::AllowedPreset);
				OutOptions.AllowedPresets.emplace_back(Argument.substr(Prefix.size()));
			}
			else if (Argument.starts_with("--target="))
			{
				if (!MarkOptionOnce(OutOptions, EOption::Target, OutError)) return false;
				OutOptions.Target = Argument.substr(std::string_view("--target=").size());
			}
			else if (Argument.starts_with("--profile="))
			{
				if (!MarkOptionOnce(OutOptions, EOption::Profile, OutError)) return false;
				OutOptions.TargetProfile = Argument.substr(std::string_view("--profile=").size());
			}
			else if (Argument.starts_with("--explain-package="))
			{
				if (!MarkOptionOnce(OutOptions, EOption::ExplainPackage, OutError)) return false;
				OutOptions.ExplainPackage = Argument.substr(std::string_view("--explain-package=").size());
			}
			else if (Argument.starts_with("--root="))
			{
				OutOptions.SpecifiedOptions |= OptionBit(EOption::Root);
				OutOptions.CookRoots.emplace_back(
					Argument.substr(std::string_view("--root=").size())
				);
			}
			else if (Argument == "--no-incremental")
			{
				if (!MarkOptionOnce(OutOptions, EOption::NoIncremental, OutError)) return false;
				OutOptions.bIncremental = false;
			}
			else if (Argument == "--dry-run")
			{
				if (!MarkOptionOnce(OutOptions, EOption::DryRun, OutError)) return false;
				OutOptions.bDryRun = true;
			}
			else if (!Argument.starts_with("-"))
			{
				OutOptions.SpecifiedOptions |= OptionBit(EOption::Scope);
				OutOptions.Scopes.emplace_back(Argument);
			}
			else
			{
				OutError = std::format("Unknown argument: {}", Argument);
				return false;
			}
		}
		return ValidateOptions(OutOptions, OutError);
	}

	auto EnablePluginContentResave(std::string_view Plugin, std::string& OutError) -> bool
	{
		const auto Root = std::format("/Plugins/{}/", Plugin);
		auto PluginMounts = Durin::GetActivePluginResources().ContentMounts;
		const auto Mount = std::ranges::find(PluginMounts, Root, &Durin::FMountPoint::VirtualRoot);
		if (Mount == PluginMounts.end())
		{
			OutError = std::format("Active plugin '{}' has no content mount.", Plugin);
			return false;
		}
		Mount->bContentWritable = true;
		auto Mounts = Durin::IProjectManager::Get().GetCurrentProject()->Mounts;
		Mounts.insert(Mounts.end(), PluginMounts.begin(), PluginMounts.end());
		Durin::FMountPaths::SetProjectMountDefinitions(std::move(Mounts));
		return true;
	}

	struct FQualificationDescriptor
	{
		Durin::FPackageBulkStorageDescriptor Descriptor;
		std::filesystem::path CompanionPath;
		Durin::FSharedByteBuffer ExternalBytes;
		uint64 ExactDuplicateGroup = 0;
	};

	auto SerializeStorageQualificationInventory(
		std::span<const Durin::FAssetPackageCompatibilityProbeInput> Inputs
	)
		-> std::string
	{
		using namespace Durin;
		struct FPackage
		{
			const FAssetPackageCompatibilityProbeInput* Input = nullptr;
			uint32 FormatVersion = 0;
			std::expected<void, Durin::UnifiedError::FError> Result;
			std::vector<uint64> InspectionNanoseconds;
			std::vector<FQualificationDescriptor> Descriptors;
			std::vector<std::filesystem::path> Orphans;
			std::string DescriptorDiagnostic;
		};

		std::vector<FPackage> Packages;
		Packages.reserve(Inputs.size());
		for (const FAssetPackageCompatibilityProbeInput& Input : Inputs)
		{
			FPackage Package;
			Package.Input = &Input;
			std::vector<FPackageBulkStoragePayload> Storage;
			for (size_t Repeat = 0; Repeat < 5; ++Repeat)
			{
				const auto Start = std::chrono::steady_clock::now();
				auto Header = ReadValidatedAssetPackageHeader(Input.PhysicalPath, Input.PackagePath, &Storage);
				const auto End = std::chrono::steady_clock::now();
				Package.InspectionNanoseconds.push_back(static_cast<uint64>(std::chrono::duration_cast<std::chrono::nanoseconds>(End - Start).count()));
				if (!Header)
				{
					Package.Result = std::unexpected(std::move(Header.error()));
					break;
				}
				Package.FormatVersion = Header->FormatVersion;
			}
			if (Package.Result)
			{
				std::filesystem::path Companion(Input.PhysicalPath);
				Companion.replace_extension(".dbulk");
				bool UsesCompanion = false;
				for (auto& Payload : Storage)
				{
					FQualificationDescriptor Item{.Descriptor = Payload.Descriptor};
					if (Payload.Descriptor.StorageKind == EPackageBulkStorageKind::External)
					{
						UsesCompanion = true;
						Item.CompanionPath = Companion;
						Item.ExternalBytes = std::move(Payload.Buffer);
					}
					Package.Descriptors.push_back(std::move(Item));
				}
				if (!UsesCompanion)
				{
					std::error_code Error;
					if (std::filesystem::is_regular_file(Companion, Error)) Package.Orphans.push_back(Companion);
					if (Error && Error != std::errc::no_such_file_or_directory)
						Package.DescriptorDiagnostic = "Editor bulk companion could not be inspected.";
				}
			}
			Packages.push_back(std::move(Package));
		}

		// Keep first-occurrence group numbering even when duplicate pairs interleave.
		std::unordered_map<FXxHash128, std::vector<FQualificationDescriptor*>> Candidates;
		for (auto& Package : Packages)
			for (auto& Item : Package.Descriptors)
				if (!Item.ExternalBytes.IsEmpty())
					Candidates[Item.Descriptor.ContentHash].push_back(&Item);

		uint64 NextDuplicateGroup = 1;
		for (auto& Package : Packages)
			for (auto& Item : Package.Descriptors)
			{
				if (Item.ExternalBytes.IsEmpty() || Item.ExactDuplicateGroup) continue;
				for (auto* Other : Candidates.at(Item.Descriptor.ContentHash))
				{
					if (Other == &Item || Other->ExactDuplicateGroup
						|| Item.ExternalBytes.GetSize() != Other->ExternalBytes.GetSize()
						|| !std::ranges::equal(Item.ExternalBytes.GetBytes(), Other->ExternalBytes.GetBytes()))
						continue;
					if (!Item.ExactDuplicateGroup) Item.ExactDuplicateGroup = NextDuplicateGroup++;
					Other->ExactDuplicateGroup = Item.ExactDuplicateGroup;
				}
			}

		FJsonDocument Document;
		FJsonNodeRef Root = Document.GetMutableRoot();
		Root.EnsureObject();
		Root.SetChildValue("schemaVersion", 2);
		Root.SetChildValue("inspectionRepeatCount", 5);
		FJsonNodeRef PackageArray = Root.AddArray("packages");
		for (const FPackage& Package : Packages)
		{
			FJsonNodeRef PackageNode = PackageArray.AppendObject();
			PackageNode.SetChildValue("packagePath", Package.Input->PackagePath.GetView());
			PackageNode.SetChildValue("physicalPath", Package.Input->PhysicalPath);
			PackageNode.SetChildValue("fileSize", static_cast<uint64>(Package.Input->ExpectedFileSize));
			PackageNode.SetChildValue("inspection", Package.Result ? "Ready" : "Failed");
			PackageNode.SetChildValue("diagnostic", (Package.Result ? std::string{} : Package.Result.error().ToString()));
			PackageNode.SetChildValue("formatVersion", Package.FormatVersion);
			PackageNode.SetChildValue("fileBytesRead", static_cast<uint64>(Package.Input->ExpectedFileSize));

			FJsonNodeRef InspectionTimes = PackageNode.AddArray("inspectionNanoseconds");
			for (const uint64 Nanoseconds : Package.InspectionNanoseconds)
				InspectionTimes.AppendValue(Nanoseconds);

			FJsonNodeRef DescriptorArray = PackageNode.AddArray("descriptors");
			for (const FQualificationDescriptor& Item : Package.Descriptors)
			{
				const auto& Descriptor = Item.Descriptor;
				FJsonNodeRef DescriptorNode = DescriptorArray.AppendObject();
				DescriptorNode.SetChildValue("payloadId", Descriptor.PayloadId.ToString());
				DescriptorNode.SetChildValue("logicalBytes", Descriptor.LogicalByteCount);
				DescriptorNode.SetChildValue("storedBytes", Descriptor.StoredByteCount);
				DescriptorNode.SetChildValue("contentHash", Descriptor.ContentHash.ToString());
				// Schema 2 reserves this field. DAST stores a segment digest on the package.
				DescriptorNode.SetChildValue("containerHash", FXxHash128{}.ToString());
				DescriptorNode.SetChildValue("storage",
					Descriptor.StorageKind == EPackageBulkStorageKind::Inline ? "Inline" : "External");
				DescriptorNode.SetChildValue("companionPath", Item.CompanionPath.generic_string());
				DescriptorNode.SetChildValue("reachable", true);
				DescriptorNode.SetChildValue("diagnostic", std::string{});
				DescriptorNode.SetChildValue("exactDuplicateGroup", Item.ExactDuplicateGroup);
			}

			FJsonNodeRef OrphanArray = PackageNode.AddArray("orphanCompanions");
			for (const std::filesystem::path& Orphan : Package.Orphans)
				OrphanArray.AppendValue(Orphan.generic_string());
			PackageNode.SetChildValue("descriptorDiagnostic", Package.DescriptorDiagnostic);
		}
		return Document.ToString();
	}

	auto SerializeIdentityAudit(
		std::span<const Durin::FAssetPackageCompatibilityProbeInput> Inputs
	) -> std::string
	{
		using namespace Durin;
		FJsonDocument Document;
		FJsonNodeRef Root = Document.GetMutableRoot();
		Root.EnsureObject();
		Root.SetChildValue("schemaVersion", 2);
		FJsonNodeRef Packages = Root.AddArray("packages");
		for (const FAssetPackageCompatibilityProbeInput& Input : Inputs)
		{
			FJsonNodeRef PackageNode = Packages.AppendObject();
			PackageNode.SetChildValue("packagePath", Input.PackagePath.GetView());
			const auto Result = ReadAssetPackageInventory(Input.PhysicalPath, Input.PackagePath);
			PackageNode.SetChildValue("inspection", Result ? "Ready" : "Failed");
			PackageNode.SetChildValue("diagnostic", (Result ? std::string{} : Result.error().ToString()));
			if (!Result) continue;
			PackageNode.SetChildValue("formatVersion", Result->Header.FormatVersion);
			FJsonNodeRef Assets = PackageNode.AddArray("assets");
			for (const FAssetData& Asset : Result->Header.TopLevelAssets)
			{
				FJsonNodeRef AssetNode = Assets.AppendObject();
				AssetNode.SetChildValue("path", Asset.AssetPath.ToString());
				AssetNode.SetChildValue("class", Asset.AssetClassName);
				AssetNode.SetChildValue("redirectDestination", Asset.RedirectDestination.ToString());
			}

			FJsonNodeRef Objects = PackageNode.AddArray("objects");
			for (size_t Index = 0; Index < Result->Exports.size(); ++Index)
			{
				const auto& Object = Result->Exports[Index];
				FJsonNodeRef ObjectNode = Objects.AppendObject();
				ObjectNode.SetChildValue("id", static_cast<uint64>(Index + 1));
				ObjectNode.SetChildValue("outerId", Object.OuterId);
				ObjectNode.SetChildValue("name", Object.ObjectName);
				ObjectNode.SetChildValue("class", Object.ClassName);
				ObjectNode.SetChildValue("path", Object.ObjectPath);
			}

			const auto& ReferenceError = Result->ReferenceError;
			PackageNode.SetChildValue("referenceInspection",
				ReferenceError ? "Failed" : "Ready");
			PackageNode.SetChildValue("referenceDiagnostic", ReferenceError ? ReferenceError->ToString() : std::string{});
			FJsonNodeRef ReferenceArray = PackageNode.AddArray("references");
			for (const FAssetReferenceEdge& Reference : Result->References)
			{
				FJsonNodeRef ReferenceNode = ReferenceArray.AppendObject();
				ReferenceNode.SetChildValue("kind",
					Reference.Kind == EAssetReferenceKind::HardObject ? "Hard"
					: Reference.Kind == EAssetReferenceKind::SoftObject ? "Soft" : "Redirect");
				ReferenceNode.SetChildValue("sourceObjectId", Reference.SourceObjectId);
				ReferenceNode.SetChildValue("route", Reference.DisplayRoute);
				ReferenceNode.SetChildValue("target", Reference.TargetPath.ToString());
			}
		}
		return Document.ToString();
	}

	auto IsValidVirtualPrefix(std::string_view Value) -> bool
	{
		return Value.size() >= 2 && Value.front() == '/' && Value.back() != '/'
			   && Value.find("//") == std::string_view::npos
			   && Value.find('\\') == std::string_view::npos;
	}

	auto MatchesVirtualPrefix(
		const Durin::FAssetPackageCompatibilityRecord& Record,
		std::string_view Prefix
	) -> bool
	{
		const std::string_view Path = Record.PackagePath.GetView();
		return Path.starts_with(Prefix) && Path.size() > Prefix.size()
			   && Path[Prefix.size()] == '/';
	}

	auto MakeCanonicalResaveSelection(
		const FOptions& Options,
		std::span<const Durin::FAssetPackageCompatibilityRecord> Records,
		Durin::FAssetCanonicalResaveSelection& OutSelection,
		std::string& OutError
	) -> int
	{
		OutSelection = {
			.bWholeProject = Options.bWholeProject,
			.bAllowPlainResave = true
		};
		for (const std::string& Value : Options.Scopes)
		{
			if (!IsValidVirtualPrefix(Value))
			{
				OutError = std::format("invalid scope '{}'.", Value);
				return 2;
			}
			const bool bExact = std::ranges::any_of(Records, [&](const auto& Record) {
				return Record.PackagePath.ToString() == Value;
			});
			const bool bDescendant = std::ranges::any_of(Records, [&](const auto& Record) {
				return MatchesVirtualPrefix(Record, Value);
			});
			if (!bExact && !bDescendant)
			{
				OutError = std::format("scope '{}' matched no discovered package.", Value);
				return 1;
			}
			if (bExact)
			{
				Durin::FPackagePath Path;
				if (const auto PathValidation = Durin::FPackagePath::TryCreateWithDiagnostic(Value, Path); !PathValidation)
				{
					OutError = Durin::ToString(PathValidation.error());
					OutError = std::format("invalid scope '{}': {}", Value, OutError);
					return 2;
				}
				OutSelection.Packages.push_back(std::move(Path));
			}
			if (bDescendant) OutSelection.Folders.push_back(Value);
		}
		return 0;
	}

	auto RunCanonicalResave(
		const FOptions& Options,
		std::span<const Durin::FAssetPackageCompatibilityRecord> Records,
		const Durin::FReflectionCompatibilityCatalog& Catalog
	) -> int
	{
		std::string Error;
		Durin::FAssetCanonicalResaveSelection Selection;
		if (const int Result = MakeCanonicalResaveSelection(
				Options, Records, Selection, Error
			))
		{
			std::cerr << "Error: " << Error << '\n';
			return Result;
		}
		Selection.bRecompressTextureSources = Options.bRecompressTextures;
		const auto Plan = Durin::PlanAssetCanonicalResaves(
			Records, Selection, [] { return GCancelled.load(std::memory_order_relaxed); }
		);
		if (Plan.Status == Durin::EAssetCanonicalResavePlanStatus::Cancelled)
			return 130;
		if (Options.bApply || Options.bRecompressTextures)
		{
			auto Applied = Durin::ApplyAssetCanonicalResaves(
				Plan, Catalog,
				{.bPreview = !Options.bApply, .PrepareLoadedAsset = PrepareCanonicalResaveAsset},
				[] { return GCancelled.load(std::memory_order_relaxed); }
			);
			if (Options.Format == EOutputFormat::Human)
			{
				std::cout << "canonical-resave " << (Options.bApply ? "apply" : "preview")
					<< ": " << Applied.ChangedPaths.size() << " changed file(s); " << Applied.Diagnostic << '\n';
				for (const auto& Package : Applied.Plan.Packages)
					for (const auto& Source : Package.TextureSources)
						std::cout << "  " << Source.ObjectPath << ": " << Source.StoredBytesBefore
							<< " -> " << Source.StoredBytesAfter << " bytes"
							<< (Source.bChanged ? "" : " (unchanged)") << '\n';
			}
			else
				std::cout << (Options.bApply ? Durin::SerializeAssetCanonicalResaveApplyReport(Applied)
					: Durin::SerializeAssetCanonicalResavePlanReport(Applied.Plan))
						  << '\n';
			std::cout.flush();
			if (Applied.Status == Durin::EAssetCanonicalResaveApplyStatus::Cancelled)
				return 130;
			return Applied.Status == Durin::EAssetCanonicalResaveApplyStatus::Succeeded ? 0 : 1;
		}
		if (Options.Format == EOutputFormat::Human)
		{
			const auto Ready = std::ranges::count(Plan.Packages, Durin::EAssetCanonicalResavePackageStatus::Ready, &Durin::FAssetCanonicalResavePackagePlan::Status);
			const auto Blocked = std::ranges::count(Plan.Packages, Durin::EAssetCanonicalResavePackageStatus::Blocked, &Durin::FAssetCanonicalResavePackagePlan::Status);
			const auto Skipped = std::ranges::count(Plan.Packages, Durin::EAssetCanonicalResavePackageStatus::Skipped, &Durin::FAssetCanonicalResavePackagePlan::Status);
			std::cout << "canonical-resave plan: " << Ready << " ready, "
					  << Blocked << " blocked, " << Skipped << " skipped, "
					  << Plan.Packages.size() << " selected\n";
			for (const auto& Package : Plan.Packages)
				if (Package.Status == Durin::EAssetCanonicalResavePackageStatus::Blocked)
				{
					std::cout << "  " << Package.PackagePath.ToString() << '\n';
					for (const std::string& Diagnostic : Package.Diagnostics)
						std::cout << "    " << Diagnostic << '\n';
				}
		}
		else
			std::cout << Durin::SerializeAssetCanonicalResavePlanReport(Plan) << '\n';
		return 0;
	}

	auto PrintCompatibilityCheck(
		std::span<const Durin::FAssetPackageCompatibilityRecord> Records
	) -> void
	{
		using namespace Durin;
		const auto Compatible = std::ranges::count(Records, EAssetPackageCompatibility::Compatible, &FAssetPackageCompatibilityRecord::Compatibility);
		const auto Incompatible = std::ranges::count(Records, EAssetPackageCompatibility::Incompatible, &FAssetPackageCompatibilityRecord::Compatibility);
		const auto Unsupported = std::ranges::count(Records, EAssetPackageCompatibility::Unsupported, &FAssetPackageCompatibilityRecord::Compatibility);
		const auto Failed = std::ranges::count(Records, EAssetCompatibilityInspection::Failed, &FAssetPackageCompatibilityRecord::Inspection);
		const auto Stale = std::ranges::count(Records, EAssetCompatibilityFreshness::Stale, &FAssetPackageCompatibilityRecord::Freshness);
		const auto ResaveRecommended = std::ranges::count_if(Records, [](const auto& Record) {
			return !Record.CanonicalizationEvidence.empty()
				   || !Record.DeprecatedRouteEvidence.empty();
		});
		std::cout << "asset check: " << Records.size() << " package(s); "
				  << Compatible << " compatible, " << Incompatible << " incompatible, "
				  << Unsupported << " unsupported, " << Failed << " failed, "
				  << Stale << " stale, " << ResaveRecommended << " resave recommended.\n";
		for (const FAssetPackageCompatibilityRecord& Record : Records)
		{
			const bool bNeedsAttention = Record.Compatibility != EAssetPackageCompatibility::Compatible
										 || Record.Inspection == EAssetCompatibilityInspection::Failed
										 || Record.Freshness == EAssetCompatibilityFreshness::Stale
										 || !Record.CanonicalizationEvidence.empty()
										 || !Record.DeprecatedRouteEvidence.empty();
			if (!bNeedsAttention) continue;
			std::cout << "  " << Record.PackagePath.ToString() << '\n';
			for (const FAssetCompatibilityFinding& Finding : Record.Findings)
				std::cout << "    " << Finding.Diagnostic << '\n';
			if (!Record.CanonicalizationEvidence.empty()
				|| !Record.DeprecatedRouteEvidence.empty())
				std::cout << "    canonical resave recommended\n";
		}
	}

	auto SerializeCookRunResult(const Durin::FCookRunResult& Result)
		-> std::string
	{
		using namespace Durin;
		using namespace Durin;
		FJsonDocument Document;
		FJsonNodeRef Root = Document.GetMutableRoot();
		Root.EnsureObject();
		Root.SetChildValue("schemaVersion", 2);
		Root.SetChildValue("status", CookRunStatusName(Result.Status));
		Root.SetChildValue("code", Durin::CookRunCodeName(Result));
		Root.SetChildValue("diagnostic", Durin::FormatCookRunError(Result));
		Root.SetChildValue("target", Result.TargetPlatform == ECookTargetPlatform::MacOS
			? "macos" : "win64");
		Root.SetChildValue("profile", "game");
		Root.SetChildValue("changedBytes", Result.ChangedBytes);
		Root.SetChildValue("reusedBytes", Result.ReusedBytes);
		Root.SetChildValue("peakCapturedBytes", Result.PeakRetainedBytes);
		// Schema v1 compatibility: private resource range reads are no longer tracked.
		Root.SetChildValue("rangeReadCount", uint64{0});
		Root.SetChildValue("wallTimeNanoseconds", Result.WallTimeNanoseconds);
		Root.SetChildValue("commitTimeNanoseconds", Result.CommitTimeNanoseconds);
		Root.SetChildValue("rollbackTimeNanoseconds", Result.RollbackTimeNanoseconds);
		if (Result.Explanation)
		{
			const auto& Why = *Result.Explanation;
			auto Node = Root.AddObject("explanation");
			Node.SetChildValue("package", Why.Package.ToString());
			Node.SetChildValue("selection", Why.Selection);
			Node.SetChildValue("policyRule", Why.PolicyRule);
			Node.SetChildValue("reuseDecision", Why.ReuseDecision);
			auto Chain = Node.AddArray("chain");
			for (const auto& Step : Why.Chain)
			{
				auto Row = Chain.AppendObject();
				Row.SetChildValue("package", Step.Package.ToString());
				Row.SetChildValue("via", Step.Via);
			}
			auto Changes = Node.AddArray("changedInputs");
			for (const auto& Input : Why.ChangedInputs) Changes.AppendValue(Input);
		}
		FJsonNodeRef PackageArray = Root.AddArray("packages");
		for (const FCookPackageResult& Package : Result.Packages)
		{
			FJsonNodeRef PackageNode = PackageArray.AppendObject();
			PackageNode.SetChildValue("packagePath", Package.PackagePath.GetView());
			PackageNode.SetChildValue("serializer", Package.Serializer);
			PackageNode.SetChildValue("status", CookPackageStatusName(Package.Status));
			PackageNode.SetChildValue("stage", CookOperationStageName(Package.Stage));
			PackageNode.SetChildValue("code", CookPackageStatusName(Package.Status));
			PackageNode.SetChildValue("diagnostic", FormatCookPackageResult(Package));
			PackageNode.SetChildValue("packageBytes", Package.PackageBytes);
			PackageNode.SetChildValue("segmentBytes", Package.SegmentBytes);
		}
		return Document.ToString();
	}

	auto RunCook(const FOptions& Options) -> int
	{
		using namespace Durin;
		using namespace Durin;
		std::vector<FPackagePath> Roots;
		FPackagePath ExplainPackage;
		if (Options.ExplainPackage)
		{
			if (const auto Valid = FPackagePath::TryCreateWithDiagnostic(*Options.ExplainPackage, ExplainPackage); !Valid)
			{
				FCookRunResult Invalid;
				Invalid.TargetPlatform = ParseTargetPlatform(Options.Target).value();
				Invalid.TargetProfile = ECookTargetProfile::Game;
				Invalid.Error = ECookRunError::InputFailed;
				Invalid.InputFailure = {ECookInputStatus::InvalidDependency, "Invalid --explain-package: " + Durin::ToString(Valid.error())};
				if (Options.Format == EOutputFormat::Json) std::cout << SerializeCookRunResult(Invalid) << '\n';
				else std::cerr << FormatCookRunError(Invalid) << '\n';
				return 2;
			}
		}
		for (const std::string& Value : Options.CookRoots)
		{
			FPackagePath Path;
			std::string Error;
			if (const auto PathValidation = FPackagePath::TryCreateWithDiagnostic(Value, Path); !PathValidation)
			{
				Error = Durin::ToString(PathValidation.error());
				std::cerr << "Error: invalid Cook root '" << Value << "': " << Error << '\n';
				return 2;
			}
			Roots.push_back(std::move(Path));
		}
        FGameCookTarget GameTarget; std::string TargetError;
        const auto Platform=ParseTargetPlatform(Options.Target).value();
		auto Receipt = Options.TargetReceipt;
		if (Receipt.empty())
		{
			FJsonDocument Backend;
			if (!Backend.LoadFromFile(Options.BackendMetadata)
				|| Backend.GetRootView().GetView("SchemaVersion").GetInt() != 1
				|| Backend.GetRootView().GetView("Kind").GetString() != "source-stage")
				TargetError = "Missing or invalid Game backend: " + Options.BackendMetadata.generic_string();
			else
			{
				const auto Product = SelectGameProduct(Backend.GetRootView(), GetCurrentProject()->Name,
					Options.Target, Options.Configuration, {}, Options.AllowedPresets);
				if (!Product) TargetError = Product.error();
				else if (const auto Path = Product->GetView("TargetReceipt").GetString(); !Path.empty())
					Receipt = (Options.BackendMetadata.parent_path() / std::filesystem::u8path(Path)).lexically_normal();
				else TargetError = "Game product has no target receipt";
			}
		}
		if (!TargetError.empty() || !ReadGameCookTarget(Receipt, GetTargetPlatformName(Platform), GameTarget, TargetError))
        {
            FCookRunResult Result; Result.TargetPlatform=Platform; Result.TargetProfile=ECookTargetProfile::Game;
            Result.Error=ECookRunError::InputFailed; Result.InputFailure={ECookInputStatus::InvalidDependency,std::move(TargetError)};
            if(Options.Format==EOutputFormat::Json) std::cout<<SerializeCookRunResult(Result)<<'\n'; else std::cerr<<FormatCookRunError(Result)<<'\n';
            return 1;
        }
		const FAssetCatalogRefreshResult Refresh = RefreshAssetRegistry(
			EAssetRegistryScanMode::FullValidation
		);
		if (!Refresh || !Refresh.bPublished)
		{
            std::string Diagnostic="Cook requires a complete published asset registry.";
            for (const auto& Failure:Refresh.Errors) Diagnostic+=" "+FormatAssetRegistryError(Failure);
            FPluginManagementContext Context; std::string Reason;
            if (MakePluginManagementContext(Context,Reason))
                if (const auto Selection=ResolvePlugins(Context.Request); Selection)
                {
                    FJsonDocument Manifest;
                    if (Manifest.Parse(Selection->ManifestJson))
                    {
                        const auto Inactive=Manifest.GetRootView().GetView("InactivePlugins");
                        for (size_t I=0;I<Inactive.Num();++I)
                            Diagnostic+=" Plugin "+Inactive.GetView(I).GetView("Id").GetString()+": "+Inactive.GetView(I).GetView("Reason").GetString()+".";
                    }
                }
            FCookRunResult Result;
            Result.TargetPlatform=ParseTargetPlatform(Options.Target).value(); Result.TargetProfile=ECookTargetProfile::Game;
            Result.Error=ECookRunError::InputFailed;
            Result.InputFailure={ECookInputStatus::InvalidDependency,std::move(Diagnostic)};
            if (Options.Format==EOutputFormat::Json) std::cout<<SerializeCookRunResult(Result)<<'\n';
            else std::cerr<<"Error: "<<FormatCookRunError(Result)<<'\n';
			return 1;
		}
		FCookCoordinator Coordinator;
		FCookRunResult Result;
		const FCookRequest Request{
			.OutputRoot = Options.OutputRoot,
			.TargetPlatform = ParseTargetPlatform(Options.Target).value(),
			.TargetProfile = ECookTargetProfile::Game,
			.ExplicitRoots = std::move(Roots),
			.IncrementalPolicy = Options.bIncremental ? ECookIncrementalPolicy::Enabled : ECookIncrementalPolicy::Disabled,
			.bDryRun = Options.bDryRun,
			.IsCancelled = [] { return GCancelled.load(std::memory_order_relaxed); },
            .bCapturePluginSnapshot = true,
            .TargetGame = std::move(GameTarget),
			.ExplainPackage = ExplainPackage
		};
		(void)Coordinator.Run(Request, Result);
		if (Options.Format == EOutputFormat::Json)
			std::cout << SerializeCookRunResult(Result) << '\n';
		else
		{
			const auto Hits = std::ranges::count(Result.Packages, ECookPackageStatus::CookHit, &FCookPackageResult::Status);
			std::cout << "cook " << CookRunStatusName(Result.Status) << ": "
					  << Result.Packages.size() << " package(s), " << Hits
					  << " Cook hit(s), " << Result.ChangedBytes << " changed byte(s), "
					  << Result.ReusedBytes << " reused byte(s).\n";
			if (!Durin::FormatCookRunError(Result).empty())
				std::cout << "  " << Durin::CookRunCodeName(Result) << ": " << Durin::FormatCookRunError(Result) << '\n';
			if (Result.Explanation)
			{
				const auto& Why = *Result.Explanation;
				std::cout << Why.Package.ToString() << "  " << Why.Selection << '\n';
				if (!Why.PolicyRule.empty()) std::cout << "  " << Why.PolicyRule << '\n';
				for (const auto& Step : Why.Chain) std::cout << "  " << Step.Via << "  " << Step.Package.ToString() << '\n';
				if (!Why.ReuseDecision.empty()) std::cout << "  " << Why.ReuseDecision << '\n';
				for (const auto& Input : Why.ChangedInputs) std::cout << "  " << Input << '\n';
			}
		}
		if (Result.Status == ECookRunStatus::Cancelled) return 130;
		return Result.Status == ECookRunStatus::Succeeded ? 0 : 1;
	}
    auto RunStageInfo(const FOptions& Options) -> int
    {
        using namespace Durin;
        try
        {
            const auto Base=std::filesystem::canonical(Options.OutputRoot);
            const auto Bytes=FFileHelper::LoadFileToArray(Base/"CookManifest.bin");
            FCookManifest Manifest;
            if (!Bytes || !DecodeCookManifest(*Bytes,Manifest) || Manifest.TargetProfile!=ECookTargetProfile::Game)
                throw std::runtime_error("Invalid Game Cook manifest");
            FJsonDocument Report; auto Root=Report.GetMutableRoot(); Root.EnsureObject();
            Root.SetChildValue("Platform",GetTargetPlatformName(Manifest.TargetPlatform));
            auto Files=Root.AddArray("Files"); bool HasSnapshot=false;
            for (const auto& Entry:Manifest.Entries)
            {
                const auto File=std::filesystem::canonical(Base/std::filesystem::u8path(Entry.RelativePath));
                const auto Relative=File.lexically_relative(Base);
                if (Relative.empty() || *Relative.begin()=="..") throw std::runtime_error("Cook output escapes its root");
                const auto Data=FFileHelper::LoadFileToArray(File);
                if (!Data || Data->size()!=Entry.FileSize || FXxHash128::HashBuffer(*Data)!=FXxHash128{Entry.HashLow,Entry.HashHigh})
                    throw std::runtime_error("Missing or corrupt Cook output: "+Entry.RelativePath);
                auto Item=Files.AppendObject(); Item.SetChildValue("Path",Entry.RelativePath);
                Item.SetChildValue("Sha256",PluginFileSha256(File));
                if (Entry.Kind==ECookManifestEntryKind::PluginSnapshot)
                {
                    if (Entry.RelativePath=="RuntimeCook.json") continue;
                    if (HasSnapshot || Entry.RelativePath!="ExportEvidence.json") throw std::runtime_error("Unsupported Cook snapshot; recook");
                    HasSnapshot=true;
                    Root.SetChildValue("Snapshot",std::string(reinterpret_cast<const char*>(Data->data()),Data->size()));
                }
            }
            if (!HasSnapshot) throw std::runtime_error("Cook plugin snapshot is missing; recook with the current tool");
            Root.SetChildValue("CookManifestSha256",PluginFileSha256(Base/"CookManifest.bin"));
            std::cout<<Report.ToString()<<'\n'; return 0;
        }
        catch (const std::exception& Error) { std::cerr<<"Stage preflight failed: "<<Error.what()<<'\n'; return 1; }
    }

} // namespace

int main(int ArgC, char** ArgV)
{
	Durin::Profiling::FProcessSession ProfilingSession;
	std::signal(SIGINT, HandleInterrupt);
	FOptions Options;
	std::string Error;
	if (!ParseOptions(ArgC, ArgV, Options, Error))
	{
		std::cerr << "Error: " << Error << '\n';
		return 2;
	}
	if (Options.bHelp)
	{
		PrintUsage();
		return 0;
	}

    if (Options.Operation==EOperation::StageInfo) return RunStageInfo(Options);

	Durin::GGameThreadId = Durin::FPlatformLTS::GetCurrentThreadId();
	Durin::GIsGameThreadIdInitialized = true;
	Durin::FPlatformMisc::EnableUserBinaryDirectoriesSearch();
	Durin::FNameInit();
	const auto InitializeCurrentProjectResult = Durin::InitializeCurrentProject({.RequestedProjectFile = Options.Project});
	Error = InitializeCurrentProjectResult ? std::string{} : InitializeCurrentProjectResult.error().ToString();
	if (!InitializeCurrentProjectResult.has_value())
	{
		std::cerr << "Error: " << Error << '\n';
		return 1;
	}
	Durin::FPlatformMisc::EnableUserBinaryDirectoriesSearch();
	Durin::FPlatformMisc::AddRuntimeBinaryDirectory(
		Durin::FPaths::EngineThirdPartyRuntimeBinariesDir().c_str()
	);
	// Mount discovery logs must not precede the machine-readable report on stdout.
	if (Options.Operation != EOperation::Cook)
	{
		Durin::LoggerInit();
	}
    Durin::FLogger::Get().SetConsoleLogLevel(Durin::ELogLevel::Fatal);
    if (!Durin::IProjectManager::Get().PreparePluginStartup())
    {
        std::cerr << "Error: " << Durin::IProjectManager::Get().GetLastError() << '\n';
        return 1;
    }
    const auto VariantConfig = std::string(DURIN_RUNTIME_VARIANT) + ".yaml";
    std::vector<std::filesystem::path> ConfigLayers{
        std::filesystem::path(Durin::FPaths::LaunchDir()) / "Templates" / ("TP_" + VariantConfig)};
    for (const auto& Directory : Durin::GetActivePluginResources().ConfigDirectories) ConfigLayers.push_back(Directory / VariantConfig);
    if (const auto* Project = Durin::GetCurrentProject()) ConfigLayers.emplace_back(std::filesystem::path(Project->ProjectDir) / "Configs" / VariantConfig);
    ConfigLayers.emplace_back(std::filesystem::path(Durin::FPaths::LaunchConfigsDir()) / VariantConfig);
    if (!Durin::LoadAppConfigLayers(ConfigLayers, Error)) { std::cerr << "Error: " << Error << '\n'; return 1; }
	if (!Durin::CollisionProfile::LoadDefaultResponses(Durin::GetCurrentProject(), Error))
	{
		std::cerr << Error << '\n'; return 1;
	}
	if ((!Options.PluginContent.empty() && !EnablePluginContentResave(Options.PluginContent, Error))
		|| !Durin::FMountPaths::InitDefaultMountPoints(&Error, Options.Operation != EOperation::Cook))
	{
		std::cerr << "Error: " << Error << '\n';
		return 1;
	}
	if (Options.Operation == EOperation::Cook)
	{
		// Validate all host-owned writable roots before starting the logger or caches.
		for (const auto& Destination : {Options.OutputRoot,
			Options.OutputRoot / "DerivedDataCache", Options.OutputRoot / "Logs"})
			if (const auto Validated = Durin::ValidateCookOutputRoot(Destination); !Validated)
			{
				Error = Durin::FormatCookOutputRootError(Validated);
				Durin::FCookRunResult Result;
				Result.Status = Durin::ECookRunStatus::Failed;
				Result.TargetPlatform = Durin::ParseTargetPlatform(Options.Target).value();
				Result.Error = Durin::ECookRunError::InvalidOutputRoot;
				Result.OutputRootCause = std::make_shared<Durin::FCookOutputRootResult>(Validated);
				if (Options.Format == EOutputFormat::Json)
					std::cout << SerializeCookRunResult(Result) << '\n';
				else std::cerr << "Error: " << Error << '\n';
				return 1;
			}
		Durin::FPaths::SetDerivedDataCacheDir((Options.OutputRoot / "DerivedDataCache").generic_string());
		Durin::FLogSettings Settings;
		Settings.ConsoleLevel = Durin::ELogLevel::Fatal;
		Settings.LogDirectory = (Options.OutputRoot / "Logs").generic_string();
		if (!Durin::FLogger::Get().Initialize(Settings))
		{
			std::cerr << "Error: Cook logger initialization failed.\n";
			return 1;
		}
	}
	struct FScopedLoggerShutdown final
	{
		~FScopedLoggerShutdown() { Durin::LoggerShutdown(); }
	} ScopedLoggerShutdown;
	Durin::FLogger::Get().SetConsoleLogLevel(Durin::ELogLevel::Fatal);
	struct FScopedShaderInventoryModule final
	{
		Durin::FModuleHandle Handle = nullptr;
		~FScopedShaderInventoryModule()
		{
			if (Handle)
			{
				const auto Released = Durin::FPlatformLibrary::Unload(Handle);
				if (!Released) std::cerr << Released.error().ToString() << '\n';
			}
		}
	} ShaderInventoryModule;
	struct FScopedEditorServices final
	{
		bool bStarted = false;
		~FScopedEditorServices()
		{
			if (!bStarted) return;
			Durin::ShutdownAssetCompilingManager();
			Durin::ShutdownAssetRuntime();
			Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
            Durin::FModuleManager::Get().ShutdownModulesAtExit();
			Durin::ShutdownAsyncFileIOThreadPool();
			Durin::ShutdownTaskSystem();
#if DURIN_WITH_EDITOR
			Durin::DerivedData::LogCacheDiagnostics();
#endif
		}
	} EditorServices;
#if DURIN_WITH_EDITOR
	if (!Durin::InitializeTaskScheduler(2)
		|| !Durin::InitializeGameThreadTaskExecutor())
	{
		std::cerr << "Error: asset inspection could not initialize editor task services.\n";
		return 1;
	}
	Durin::InitializeAssetCompilingManager();
	EditorServices.bStarted = true;
#endif
	Durin::InitDObject();
#if DURIN_WITH_EDITOR
	Durin::FModuleManager::Get().LoadModuleChecked("DerivedDataCache");
#endif
	if (const auto Result = Durin::InitializeAssetRuntime(); !Result)
	{
		std::cerr << "Error: asset runtime initialization failed: " << (Result ? std::string{} : Result.error().ToString()) << '\n';
		return 1;
	}
	EditorServices.bStarted = true;
	Durin::InitializeDObjectClasses();
#if DURIN_WITH_EDITOR
	{
		Durin::FModuleManager::Get().LoadModuleChecked("MeshBuilder");
		Durin::FModuleManager::Get().LoadModuleChecked("TextureCompressor");
		Durin::FModuleManager::Get().LoadModuleChecked("AssetForgeBuiltins");
		// Load Shader type registrations for all material-aware authoring and Cook operations.
		{
			Durin::FModuleManager::Get().LoadModuleChecked("RenderCore");
			const auto RendererPath = std::filesystem::u8path(Durin::FPlatformProcess::ExecutablePath()).parent_path()
				/ std::format("{}{}-Renderer{}", Durin::FPlatformMisc::FLibraryPrefix,
					DURIN_RUNTIME_VARIANT, Durin::FPlatformMisc::FLibraryExtension);
			const auto Loaded = Durin::FPlatformLibrary::Load(RendererPath);
			if (!Loaded)
			{
				std::cerr << "Error: Renderer Shader inventory could not load: "
					<< Loaded.error().ToString() << '\n';
				return 1;
			}
			ShaderInventoryModule.Handle = *Loaded;
			if (Options.Operation == EOperation::Cook) Durin::FModuleManager::Get().LoadModuleChecked("ShaderBuild");
		}
	}
#endif
	// Project asset classes must be registered before inspection captures the schema.
	if (!Durin::IProjectManager::Get().LoadModulesForProject()
        || !Durin::IProjectManager::Get().LoadModulesForProject(Durin::ELoadingPhase::EngineReady))
	{
		std::cerr << Durin::IProjectManager::Get().GetLastError() << '\n';
		return 1;
	}
	(void)Durin::DLevel::StaticClass(); // Force the Engine reflection module into this process.
	if (Options.Operation == EOperation::Cook) return RunCook(Options);
	if (Options.Operation == EOperation::MaterialTemplate)
	{
#if DURIN_WITH_EDITOR
		Durin::FPackagePath Path;
		std::string Error;
		if (const auto PathValidation = Durin::FPackagePath::TryCreateWithDiagnostic(Options.Scopes.front(), Path); !PathValidation)
		{
			Error = Durin::ToString(PathValidation.error());
			std::cerr << Error << '\n';
			return 1;
		}
		const auto Refresh = Durin::RefreshAssetRegistry(Durin::EAssetRegistryScanMode::FullValidation);
		if (!Refresh || !Refresh.bPublished) return 1;
		Durin::FTopLevelAssetPath AssetPath;
		if (!Durin::FTopLevelAssetPath::TryCreate(Path, Path.GetPackageName(), AssetPath)) return 1;
		const auto Destination = Durin::FMountPaths::ResolveAssetPath(Path.GetView());
		if (!Destination || !Destination->Mount->bContentWritable)
		{
			std::cerr << "Template destination must resolve to a writable content mount: " << (Destination ? std::string{} : Durin::ToString(Destination.error())) << '\n';
			return 1;
		}
		std::error_code ExistsError;
		const bool bFileExists = std::filesystem::exists(Destination->PhysicalPath.string() + ".dasset", ExistsError);
		if (ExistsError || bFileExists || Durin::FindPackageExact(Path) || Durin::FindResidentPackage(Path))
		{
			std::cerr << "Template destination is occupied or cannot be inspected: " << Path.ToString() << '\n';
			return 1;
		}
		std::cout << "Create PBRSurfaceMaterial_MR at " << Path.ToString() << '\n';
		if (!Options.bApply) return 0;
		Durin::FModuleManager::Get().LoadModuleChecked("ShaderBuild");
		std::string CreatedError;
		Durin::FFeedbackContext CreatedFeedback({}, [&](Durin::ELogLevel Level, std::string_view Message) {
			if (Level >= Durin::ELogLevel::Error)
			{
				if (!CreatedError.empty()) CreatedError += "\n";
				CreatedError += Message;
			}
		});
		Durin::FScopedFeedbackContext CreationFeedbackScope(CreatedFeedback);
			const auto Created = Durin::IAssetTools::Get().CreateAsset((AssetPath).GetAssetName(), (AssetPath).GetPackagePath().ToString().substr(0, (AssetPath).GetPackagePath().ToString().find_last_of('/')), Durin::DMaterial::StaticClass(), nullptr);
		auto* Material = Durin::Cast<Durin::DMaterial>(Created);
		if (!Created || !Material) { std::cerr << CreatedError << '\n'; return 1; }
		Material->SetEditCompileMode(Durin::EMaterialEditCompileMode::Manual);
		const auto Recipe = Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions();
		const auto Valid = Recipe.Apply(*Material);
		if (!Valid)
		{
			std::cerr << "PBRSurfaceMaterial_MR graph validation failed.\n";
			([&] { std::string Error; return Durin::DPackageTools::UnloadPackages(std::array{Material->GetPackage()}, Error, true) && Error.empty(); }());
			return 1;
		}
		const auto Saved = Durin::SavePackageDetailed(Material->GetPackage());
		if (!Saved)
		{
			std::cerr << (Saved.Error ? Saved.Error->ToString() : std::string{}) << '\n';
			([&] { std::string Error; return Durin::DPackageTools::UnloadPackages(std::array{Material->GetPackage()}, Error, true) && Error.empty(); }());
			return 1;
		}
		std::cout << "Created PBRSurfaceMaterial_MR; existing materials are never replaced.\n";
		return 0;
#else
		std::cerr << "Material template creation requires the editor asset host.\n";
		return 1;
#endif
	}
	if (Options.Operation == EOperation::MaterialRust)
	{
#if DURIN_WITH_EDITOR
		using namespace Durin;
		using namespace Durin::AssetForge::Builtins;
		constexpr std::string_view Destination = "/Game/Materials/Metal/M_MetalRust";
		const auto Resolved = FMountPaths::ResolveAssetPath(Destination);
		if (!Resolved || !Resolved->Mount->bContentWritable) return 1;
		const auto File = std::filesystem::path(Resolved->PhysicalPath.string() + ".dasset");
		std::cout << "Recreate four-map DefaultLit sample at " << Destination << '\n';
		if (!Options.bApply) return 0;
		FModuleManager::Get().LoadModuleChecked("ShaderBuild");
		if (!RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation)) return 1;
		const std::array Properties{EMaterialProperty::MP_BaseColor, EMaterialProperty::MP_Normal,
			EMaterialProperty::MP_Metallic, EMaterialProperty::MP_Roughness};
		const std::array Suffixes{"Color", "NormalDX", "Metalness", "Roughness"};
		const std::array Names{"BaseColorTexture", "NormalTexture", "MetallicTexture", "RoughnessTexture"};
		std::vector<TStrongObjectPtr<DMaterialExpression>> Nodes;
		FMaterialRootInputs Outputs;
		for (uint32 I = 0; I < Properties.size(); ++I)
		{
			const auto Name = std::string("Metal053C_1K-JPG_") + Suffixes[I];
			FSoftObjectPath TexturePath;
			if (!FSoftObjectPath::TryCreate("/Game/Materials/Metal/" + Name + "." + Name, TexturePath)) return 1;
			auto* Texture = LoadObject<DTexture2D>(TexturePath);
			if (!Texture) { std::cerr << "Required rust sample texture is missing: " << TexturePath.ToString() << '\n'; return 1; }
			auto* Sample = NewObject<DMaterialExpressionTextureSampleParameter2D>();
			Sample->Id = {0x53544735, 0x52555354, 0, I+1};
			Sample->Metadata = {.Id = GetMaterialSurfaceParameterId(Properties[I], MaterialParameters::EMaterialBuiltinParameterKind::Texture), .Name = Names[I]};
			Sample->DefaultValue = FMaterialParameterValue::MakeTexture(Texture, {}, I == 1 ? EMaterialTextureFallback::FlatRGNormal : EMaterialTextureFallback::White).GetTexture();
			Sample->TextureUsage = I == 0 ? ETextureUsage::Color : I == 1 ? ETextureUsage::Normal : ETextureUsage::DataMask;
			Nodes.emplace_back(Sample);
			Outputs.Get(Properties[I]) = {Sample, uint8(I < 2 ? 1 : 2)};
		}
		FPackagePath Path; if (!FPackagePath::TryCreate(Destination, Path)) return 1;
		auto* Package = FindPackage(Path.GetView()) ? nullptr : CreatePackage(Path);
		if (!Package) return 1;
		auto* Material = NewObject<DMaterial>(Package, "M_MetalRust", EObjectFlags::Public);
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		std::vector<DMaterialExpression*> Expressions; for (const auto& E : Nodes) Expressions.push_back(E.Get());
		if (!Material->SetMaterialExpressions(Expressions, std::move(Outputs)) || !Material->CompileEdits()) return 1;
		FMaterialGraphPresentation Layout;
		for (uint32 I=0; I<4; ++I) Layout.Nodes.push_back({Nodes[I]->Id, 0, int32(I)*240});
		Material->SetRootPosition(600, 240);
		Material->SetMaterialGraphPresentation(std::move(Layout));
		FByteBuffer Bytes; if (!SerializeAssetPackageBytes(Material->GetPackage(), Bytes)) return 1;
		if (!FFileHelper::SaveArrayToFileAtomically(Bytes, File)) return 1;
		std::cout << "Recreated current-format rust material; logical path and texture references retained.\n";
		return 0;
#else
		std::cerr << "Rust sample recreation requires the editor asset host.\n"; return 1;
#endif
	}
	if (Options.Operation == EOperation::MaterialFoundation)
	{
#if DURIN_WITH_EDITOR
		using namespace Durin;
		using namespace Durin::AssetForge::Builtins;
		const std::array Names{"DefaultMaterial", "UVTransform", "SampleNormal", "SampleORM"};
		if (!Options.bApply)
		{
			for (const auto* Name : Names) std::cout << "Recreate Engine material foundation: " << Name << '\n';
			return 0;
		}
		FModuleManager::Get().LoadModuleChecked("ShaderBuild");
		std::vector<std::pair<std::filesystem::path, FByteBuffer>> Writes;
		for (uint32 Index = 0; Index < Names.size(); ++Index)
		{
			const auto Relative = Index == 0 ? std::string("Materials/DefaultMaterial")
				: std::format("Materials/Functions/{}", Names[Index]);
			FPackagePath Path;
			if (!FPackagePath::TryCreate("/Engine/" + Relative, Path)) return 1;
			auto* Package = FindPackage(Path.GetView()) ? nullptr : CreatePackage(Path);
			if (!Package) return 1;
			if (Index == 0)
			{
				auto* Material = NewObject<DMaterial>(Package, Names[Index], EObjectFlags::Public);
				Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
				const auto Result = Material->SetMaterialExpressions(std::span<DMaterialExpression* const>{}, FMaterialRootInputs{});
				if (!Result) return 1;
				Material->SetRootPosition(1600, 400);
			}
			else
			{
				auto* Function = NewObject<DMaterialFunction>(Package, Names[Index], EObjectFlags::Public);
				const auto Recipe = MakeStandardMaterialFunctionExpressions(static_cast<EStandardMaterialFunction>(Index));
				const auto Result = Recipe.Apply(*Function);
				if (!Result) return 1;
			}
			FByteBuffer Bytes;
			if (!SerializeAssetPackageBytes(Package, Bytes)) return 1;
			Writes.emplace_back(std::filesystem::path(FPaths::EngineContentDir()) / (Relative + ".dasset"), std::move(Bytes));
		}
		for (const auto& [Path, Bytes] : Writes)
		{
			std::filesystem::create_directories(Path.parent_path());
			if (!FFileHelper::SaveArrayToFileAtomically(Bytes, Path)) return 1;
			std::cout << "Recreated " << Path.generic_string() << '\n';
		}
		return 0;
#else
		return 1;
#endif
	}
	if (Options.Operation == EOperation::MaterialFunctions)
	{
#if DURIN_WITH_EDITOR
		const auto Refresh = Durin::RefreshAssetRegistry(Durin::EAssetRegistryScanMode::FullValidation);
		if (!Refresh || !Refresh.bPublished) return 1;
		Durin::FModuleManager::Get().LoadModuleChecked("ShaderBuild");
		// Runtime inventory is collected before any library or template write.
		const auto Inventory = Durin::CaptureMountedAssetPackageSnapshot([] { return GCancelled.load(); });
		if (Inventory.Status != Durin::EAssetPackageSnapshotStatus::Completed) return 1;
		Durin::FJsonDocument Report;
		auto Root = Report.GetMutableRoot();
		Root.EnsureObject();
		Root.SetChildValue("operation", Options.bApply ? "material-functions apply preflight" : "material-functions preview");
		auto Assets = Root.AddArray("assets");
		bool bInventoryValid = true;
		Durin::AssetForge::Builtins::FStandardMaterialFunctions Functions;
		const std::array FunctionNames{"UVTransform", "SampleNormal", "SampleORM"};
		const std::array FunctionSlots{&Functions.UVTransform, &Functions.SampleNormal, &Functions.SampleORM};
		bool bExactDependencies = true;
		for (uint32 Index = 0; Index < FunctionSlots.size(); ++Index)
		{
			Durin::FPackagePath PackagePath;
			Durin::FPackagePath::TryCreate(std::format("/Engine/Materials/Functions/{}", FunctionNames[Index]), PackagePath);
			if (!Durin::FindPackageExact(PackagePath))
			{
				std::cerr << "Missing standard function " << PackagePath.ToString()
					<< "; restore the shipped Engine content.\n";
				bInventoryValid = false;
				continue;
			}
			Durin::FSoftObjectPath Path;
			Durin::FSoftObjectPath::TryCreate(std::format("{}.{}", PackagePath.ToString(), FunctionNames[Index]), Path);
			Durin::DMaterialFunction* Function = nullptr;
			if (!(Function = Durin::LoadObject<Durin::DMaterialFunction>(Path))) { bInventoryValid = false; continue; }
			*FunctionSlots[Index] = Function;
			bExactDependencies &= Durin::AssetForge::Builtins::MakeStandardMaterialFunctionExpressions(
				static_cast<Durin::AssetForge::Builtins::EStandardMaterialFunction>(Index + 1)).Matches(*Function);
		}
		Root.SetChildValue("existingBuiltinDependenciesMatch", bExactDependencies);
		for (const auto& Package : Inventory.Packages)
		{
			const auto Header = Durin::ReadValidatedAssetPackageHeader(Package.PhysicalPath, Package.PackagePath);
			if (!Header) { bInventoryValid = false; continue; }
			for (const Durin::FAssetData& Asset : Header->TopLevelAssets)
			{
				if (Asset.AssetClassName.find("Material") == std::string::npos) continue;
				auto Row = Assets.AppendObject();
				Row.SetChildValue("package", Package.PackagePath.ToString());
				Row.SetChildValue("asset", Asset.AssetPath.ToString());
				Row.SetChildValue("class", Asset.AssetClassName);
				auto* Object = Durin::LoadObject<Durin::DObject>(Durin::FSoftObjectPath(Asset.AssetPath));
				if (!Object)
				{
					Row.SetChildValue("status", "Load failed; rebuild required before writes");
					bInventoryValid = false;
					continue;
				}
				if (const auto* Material = Durin::Cast<Durin::DMaterial>(Object))
				{
					const auto& Expressions = Material->GetExpressionCollection().Expressions;
					Row.SetChildValue("expressions", static_cast<uint32>(Expressions.size()));
					Row.SetChildValue("calls", static_cast<uint32>(std::ranges::count_if(Expressions,
						[](const auto& Expression) { return Durin::Cast<Durin::DMaterialExpressionFunctionCall>(Expression.Get()) != nullptr; })));
					Row.SetChildValue("status", "Preserved: existing material");
					auto Definitions = Row.AddArray("parameters");
					for (const auto& Definition : Material->GetParameterDefinitions())
					{
						auto Parameter = Definitions.AppendObject();
						Parameter.SetChildValue("id", Definition.Id.ToString());
						Parameter.SetChildValue("name", Definition.Name.ToString());
						Parameter.SetChildValue("type", static_cast<uint32>(Definition.Type));
					}
				}
				else if (const auto* Instance = Durin::Cast<Durin::DMaterialInstance>(Object))
				{
					Row.SetChildValue("parent", Instance->GetParent() ? Instance->GetParent()->GetObjectPath() : "");
					Row.SetChildValue("status", "Preserved: instance override identities and values");
					auto Overrides = Row.AddArray("overrides");
					Instance->VisitLocalParameterOverrides([&](const auto& Info, const Durin::FGuid& Id, const Durin::FMaterialParameterValue& OverrideValue) {
						auto Value = Overrides.AppendObject();
						Value.SetChildValue("id", Id.ToString());
						Value.SetChildValue("type", static_cast<uint32>(OverrideValue.GetType()));
						Value.SetChildValue("orphan", !Info.IsGlobal() || Instance->IsParameterValueOrphanByInfo(Info));
						if (OverrideValue.GetType() == Durin::EMaterialParameterType::Scalar) Value.SetChildValue("scalar", OverrideValue.GetScalar());
						if (OverrideValue.GetType() == Durin::EMaterialParameterType::Vector4) Value.SetChildValue("vector", std::format("{},{},{},{}", OverrideValue.GetVector4().x, OverrideValue.GetVector4().y, OverrideValue.GetVector4().z, OverrideValue.GetVector4().w));
						if (OverrideValue.GetType() == Durin::EMaterialParameterType::Vector2) Value.SetChildValue("vector2", std::format("{},{}", OverrideValue.GetVector2().x, OverrideValue.GetVector2().y));
						if (OverrideValue.GetType() == Durin::EMaterialParameterType::Vector) Value.SetChildValue("vector3", std::format("{},{},{}", OverrideValue.GetVector().x, OverrideValue.GetVector().y, OverrideValue.GetVector().z));
						if (OverrideValue.GetType() == Durin::EMaterialParameterType::Texture) Value.SetChildValue("texture", OverrideValue.GetTexture().Texture.IsValid() ? OverrideValue.GetTexture().Texture->GetObjectPath() : "");
					});
				}
				else if (const auto* Function = Durin::Cast<Durin::DMaterialFunction>(Object))
				{
					Row.SetChildValue("expressions", static_cast<uint32>(Function->GetExpressionCollection().Expressions.size()));
					Row.SetChildValue("status", "Preserved: existing function implementation");
				}
			}
		}
		std::cout << Report.ToString() << '\n';
		if (!bInventoryValid) return 1;
		if (!Options.bApply) return 0;
		std::string Error;
		if (!Durin::AssetForge::Builtins::LoadStandardMaterialFunctions(Functions, Error))
		{
			std::cerr << "Standard material function loading failed: " << Error << '\n';
			return 1;
		}
		Durin::FPackagePath DefaultPath;
		if (!Durin::FPackagePath::TryCreate(Durin::DMaterial::DefaultMaterialPackagePath, DefaultPath)) return 1;
		if (!Durin::FindPackageExact(DefaultPath))
		{
			Durin::FTopLevelAssetPath AssetPath;
			if (!Durin::FTopLevelAssetPath::TryCreate(DefaultPath, DefaultPath.GetPackageName(), AssetPath)) return 1;
			std::string CreatedError;
			Durin::FFeedbackContext CreatedFeedback({}, [&](Durin::ELogLevel Level, std::string_view Message) {
				if (Level >= Durin::ELogLevel::Error)
				{
					if (!CreatedError.empty()) CreatedError += "\n";
					CreatedError += Message;
				}
			});
			Durin::FScopedFeedbackContext CreationFeedbackScope(CreatedFeedback);
			const auto Created = Durin::IAssetTools::Get().CreateAsset((AssetPath).GetAssetName(), (AssetPath).GetPackagePath().ToString().substr(0, (AssetPath).GetPackagePath().ToString().find_last_of('/')), Durin::DMaterial::StaticClass(), nullptr);
			auto* Material = Durin::Cast<Durin::DMaterial>(Created);
			if (!Created || !Material) { std::cerr << CreatedError << '\n'; return 1; }
			const auto Saved = Durin::SavePackageDetailed(Material->GetPackage());
			if (!Saved) { std::cerr << (Saved.Error ? Saved.Error->ToString() : std::string{}) << '\n'; return 1; }
		}
		std::cout << "Standard material functions and DefaultMaterial are current.\n";
		return 0;
#else
		std::cerr << "Material recipe initialization requires the editor asset host.\n";
		return 1;
#endif
	}
	const Durin::FReflectionCompatibilityCatalog Catalog =
		Durin::FReflectionCompatibilityCatalog::Capture();
	Durin::FAssetPackageDiscoverySnapshot Snapshot =
		Durin::CaptureMountedAssetPackageSnapshot(
			[] { return GCancelled.load(std::memory_order_relaxed); }
		);
	if (Snapshot.Status == Durin::EAssetPackageSnapshotStatus::Cancelled) return 130;
	if (Snapshot.Status == Durin::EAssetPackageSnapshotStatus::Failed)
	{
		std::cerr << "Error: " << Snapshot.Error << '\n';
		return 1;
	}
	if (Options.Operation == EOperation::StorageInventory)
	{
		std::cout << SerializeStorageQualificationInventory(Snapshot.Packages) << '\n';
		return 0;
	}
	if (Options.Operation == EOperation::IdentityAudit)
	{
		std::cout << SerializeIdentityAudit(Snapshot.Packages) << '\n';
		return 0;
	}
	if (Options.Operation == EOperation::Resave && (Options.bApply || Options.bRecompressTextures))
	{
		Durin::FModuleManager::Get().LoadModuleChecked("ShaderBuild");
		const Durin::FAssetCatalogRefreshResult Refresh =
			Durin::RefreshAssetRegistry(
				Durin::EAssetRegistryScanMode::FullValidation
			);
		if (!Refresh || !Refresh.bPublished)
		{
			std::cerr << "Error: canonical-resave requires a complete published asset catalog.\n";
			return 1;
		}
	}
	if (Options.Operation == EOperation::Resave)
		for (auto& Input : Snapshot.Packages)
			Input.bIncludeNestedMigrationEvidence = true;

	auto Audit = Durin::RunAssetCompatibilityAudit(
		Snapshot.Packages, Catalog,
		[] { return GCancelled.load(std::memory_order_relaxed); });
	if (Audit.Status == Durin::EAssetCompatibilityAuditStatus::Cancelled) return 130;
	auto& Records = Audit.Records;
	if (Options.Operation == EOperation::Check)
	{
		if (Options.Format == EOutputFormat::Json)
			std::cout << Durin::SerializeAssetCompatibilityReport(Records) << '\n';
		else
			PrintCompatibilityCheck(Records);
		return 0;
	}

	return RunCanonicalResave(Options, Records, Catalog);
}
