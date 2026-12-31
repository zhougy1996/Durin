#include "Asset/Cook.h"
#include "AssetPackageTaggedCodec.h"
#include "Misc/FilePath.h"
#include "Misc/PackageFilePath.h"
#include "DObject/PackageLinker.h"
#include "HAL/PlatformFile.h"
#include "Misc/PackageWriter.h"
#include "PackageLoadTransaction.h"
#include "CookDependencyDiscovery.h"
#include "AssetPackageLinkerSchema.h"
#include "CookMemoryBudget.h"
#include "Engine/AssetManager.h"
#include "DObject/DObjectArray.h"
#include "DObject/Package.h"
#include "Asset/RegistryOperations.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/DObjectGlobals.h"
#include "Misc/FileHelper.h"
#include "Serialization/MemoryArchive.h"
#include "Serialization/CustomVersion.h"
#if DURIN_WITH_EDITOR
#include "Shader/IShaderBuildModule.h"
#include "TargetPlatform.h"
#endif

namespace Durin
{
	auto FormatCookInputError(const FCookInputFailure& Failure) -> std::string
	{
		switch (Failure.Error)
		{
		case ECookInputError::None: return {};
		case ECookInputError::ShaderInput: return Failure.ShaderDiagnostic;
		case ECookInputError::Cancelled: return "Cook cancelled.";
		case ECookInputError::WriteConflict: return std::format("Cook input is being written: {}", Failure.File.string());
		case ECookInputError::FileIo: return Failure.FileCause ? Failure.FileCause->GetMessage() : "Cook input IO failed.";
		case ECookInputError::ByteLimit: return std::format("Cook input byte limit exceeded: file={}, size={}, maximum={}, retained={}, maximum retained={}", Failure.File.string(), Failure.Actual, Failure.Maximum, Failure.Retained, Failure.MaximumRetained);
		case ECookInputError::PackageLimit: return std::format("Cook input package limit exceeded: count={}, maximum={}", Failure.Actual, Failure.Maximum);
		case ECookInputError::UnknownPackage: return std::format("Cook input not found: {}", Failure.Package.ToString());
		case ECookInputError::DeclarationCount: return std::format("Cook declaration limit exceeded: package={}, count={}, maximum={}", Failure.Package.ToString(), Failure.Actual, Failure.Maximum);
		case ECookInputError::DeclarationName: return std::format("Invalid Cook declaration name: package={}, name={}, bytes={}, maximum={}", Failure.Package.ToString(), Failure.Name, Failure.Actual, Failure.Maximum);
		case ECookInputError::DuplicateDeclaration: return std::format("Duplicate Cook declaration: package={}, kind={}, name={}", Failure.Package.ToString(), static_cast<uint32>(Failure.Kind), Failure.Name);
		case ECookInputError::PackageDeclaration: return std::format("Invalid declared build package '{}': {}", Failure.Name, Failure.PathCause ? ToString(*Failure.PathCause) : "Unexpected file or value payload");
		case ECookInputError::ExternalDeclaration: return std::format("Invalid external file declaration '{}': file={}, value bytes={}", Failure.Name, Failure.File.string(), Failure.Actual);
		case ECookInputError::ValueDeclaration: return std::format("Invalid Cook value declaration '{}': file={}, value bytes={}, maximum={}", Failure.Name, Failure.File.string(), Failure.Actual, Failure.Maximum);
		case ECookInputError::ReservedKind: return std::format("Object declared reserved Cook dependency kind {}: {}", static_cast<uint32>(Failure.Kind), Failure.Name);
		case ECookInputError::BulkIdentity: return std::format("Cook bulk segment identity is invalid: package={}, expected bytes={}, actual bytes={}", Failure.Package.ToString(), Failure.Expected, Failure.Actual);
		case ECookInputError::SchemaClass: return std::format("Cook schema unavailable: {}", Failure.Name);
		case ECookInputError::SchemaDepth: return std::format("Cook schema depth limit exceeded: class={}, member={}, depth={}, maximum={}", Failure.Name, Failure.Member, Failure.Actual, Failure.Maximum);
		case ECookInputError::SchemaFields: return std::format("Cook schema field limit exceeded: class={}, fields={}, maximum={}", Failure.Name, Failure.Actual, Failure.Maximum);
		case ECookInputError::SchemaField: return std::format("Cook schema contains a missing field: {}", Failure.Name);
		case ECookInputError::SchemaType: return std::format("Cook schema field type unavailable: class={}, member={}", Failure.Name, Failure.Member);
		case ECookInputError::SchemaEncoding: return std::format("Cook schema encoding limit exceeded: class={}, bytes={}, maximum={}", Failure.Name, Failure.Actual, Failure.Maximum);
		case ECookInputError::SchemaStorage: return std::format("Cook schema storage limit exceeded: class={}, requested={}, retained={}, maximum={}", Failure.Name, Failure.Actual, Failure.Retained, Failure.MaximumRetained);
		case ECookInputError::RootLimit: return std::format("Cook root limit exceeded: count={}, maximum={}", Failure.Actual, Failure.Maximum);
		case ECookInputError::RuntimeEdgeLimit: return std::format("Cook runtime edge limit exceeded: package={}, edges={}, maximum={}", Failure.Package.ToString(), Failure.Actual, Failure.Maximum);
		case ECookInputError::ReferenceClass: return std::format("Cook reference class unavailable: package={}, class={}, member={}", Failure.Package.ToString(), Failure.Name, Failure.Member);
		case ECookInputError::DependencyStorage: return std::format("Cook retained dependency limit exceeded: package={}, name={}, requested={}, retained={}, maximum={}", Failure.Package.ToString(), Failure.Name, Failure.Actual, Failure.Retained, Failure.MaximumRetained);
		}
		return "Unknown Cook input error.";
	}

	auto FCookInputFailure::ToInputResult() const -> FCookInputResult
	{
		if (Error == ECookInputError::None) return {};
		const auto Status = Error == ECookInputError::Cancelled ? ECookInputStatus::Cancelled
			: Error == ECookInputError::FileIo ? ECookInputStatus::IoError
			: Error == ECookInputError::ByteLimit || Error == ECookInputError::PackageLimit
				|| Error == ECookInputError::SchemaDepth || Error == ECookInputError::SchemaFields
				|| Error == ECookInputError::SchemaField || Error == ECookInputError::SchemaType
				|| Error == ECookInputError::SchemaEncoding || Error == ECookInputError::SchemaStorage
				|| Error == ECookInputError::RootLimit || Error == ECookInputError::RuntimeEdgeLimit
				|| Error == ECookInputError::DependencyStorage ? ECookInputStatus::LimitExceeded
			: ECookInputStatus::InvalidDependency;
		return {Status, std::make_shared<const FCookInputFailure>(*this)};
	}

}

#if DURIN_WITH_EDITOR
namespace Durin::AssetPrivate
{

	namespace
	{
		constexpr uint64 MaximumDiscoveryBytes = 1024ull * 1024 * 1024;
		constexpr uint64 MaximumDiscoveryFileBytes = 256ull * 1024 * 1024;
		auto DigestValue(FXxHash128 Digest) -> FByteBuffer
		{
			FByteBuffer WriterBuffer;
			FMemoryWriter Writer(WriterBuffer);
			Writer.WriteHash128(Digest);
			return WriterBuffer;
		}
	}

	FCookDependencyDiscovery::FCookDependencyDiscovery(const FCookRequest& InRequest,
		FAssetCatalogSnapshot InCatalog, FPackageLoadTransaction& InLoadScope, std::span<FCookInputProjection> Previous)
		: Request(InRequest), Catalog(std::move(InCatalog)), LoadScope(InLoadScope),
		Schema(FReflectionSchemaCatalog::Capture())
	{
#if DURIN_WITH_EDITOR
		Platform = ResolveTargetPlatform(Request.TargetPlatform);
#endif
		for (auto& Input : Previous)
			PreviousProjections.emplace(Input.VirtualPackagePath, &Input);
	}

	auto FCookDependencyDiscovery::Fail(FCookInputFailure Cause) -> FCookInputResult
	{
		if (!Failure) return Failure;
		Failure = Cause.ToInputResult();

		return Failure;
	}

	auto FCookDependencyDiscovery::MakeContext(const FPackagePath& Path) -> FObjectCookContext
	{
		FObjectCookContext Context;
		Context.Target = {std::string(GetTargetPlatformName(Request.TargetPlatform)), std::string(GetTargetProfileName(Request.TargetProfile))};
		Context.Package = Path.ToString();
		Context.bCooking = true;
		Context.bRetainEditorOnlyData = Request.bRetainEditorOnlyData;
		Context.IsCancelled = Request.IsCancelled;
		Context.RequestReader = [this](std::string_view Name) -> std::expected<FByteBuffer, FObjectCookResult> {
			if (Name != "shader-build") return std::unexpected(FObjectCookResult{EObjectCookError::InvalidInput, "Unknown Cook request value: " + std::string(Name)});
			if (ShaderBuildIdentity.empty())
			{
				const auto Read = GetShaderCookInputIdentity(ShaderBuildIdentity, Request.IsCancelled);
				if (!Read) return std::unexpected(FObjectCookResult{
					Read.Status == EShaderBuildStatus::Canceled ? EObjectCookError::Cancelled : EObjectCookError::InvalidInput, std::string(Read.Error)});
				if (Request.TargetPlatform == ECookTargetPlatform::MacOS)
				{
					auto* Module = IShaderBuildModule::Get();
					const auto Producer = Module ? Module->GetTargetProducerIdentity(MetalLibraryShaderTarget)
						: std::expected<std::string, std::string>{std::unexpected("ShaderBuild is unavailable.")};
					if (!Producer) { ShaderBuildIdentity.clear(); return std::unexpected(FObjectCookResult{EObjectCookError::InvalidInput, Producer.error()}); }
					ShaderBuildIdentity += ";metal-library-v1=" + *Producer;
				}
			}
			const auto Bytes = std::as_bytes(std::span(ShaderBuildIdentity));
			return FByteBuffer(Bytes.begin(), Bytes.end());
		};
		return Context;
	}

	auto FCookDependencyDiscovery::CaptureClass(const FPackagePath& Path, const std::string& Name, FClassInputs& Out) -> FCookInputResult
	{
		auto* Class = FindClassByQualifiedName(FName(Name));
		if (!Class) return Fail(FCookInputFailure{.Error = ECookInputError::SchemaClass, .Package = Path, .Name = Name});
		auto Context = MakeContext(Path);
		Context.Package.clear(); // Class schema values cannot depend on the first package encountered.
		Class->AppendCookSchema(Context);
		if (!Context.Result) return Fail(FCookInputResult{
			Context.Result.Error == EObjectCookError::Cancelled ? ECookInputStatus::Cancelled
				: Context.Result.Error == EObjectCookError::Limit ? ECookInputStatus::LimitExceeded : ECookInputStatus::InvalidDependency,
			Context.Result.Diagnostic});
		if (!Context.RuntimeReferences.empty())
			return Fail(FCookInputResult{ECookInputStatus::InvalidDependency, "Runtime references require an object instance."});
		if (Context.Dependencies.size() > MaximumCookDependencyRecords)
			return Fail(FCookInputFailure{.Error = ECookInputError::DeclarationCount, .Package = Path,
				.Actual = Context.Dependencies.size(), .Maximum = MaximumCookDependencyRecords});
		for (const auto& Declaration : Context.Dependencies)
			if (!Declaration.FilePath.empty() || (Declaration.Kind != ECookBuildDependencyKind::ConfigurationValue
				&& Declaration.Kind != ECookBuildDependencyKind::SchemaProducerVersion))
				return Fail(FCookInputResult{ECookInputStatus::InvalidDependency,
					"Class Cook schemas accept only shared values; declare package/file dependencies in OnCookEvent: " + Name});
		if (Context.UsedCustomVersions.size() > MaximumCookDependencyRecords
			|| Context.VersionCoveredClasses.size() > MaximumCookDependencyRecords)
			return Fail(FCookInputResult{ECookInputStatus::LimitExceeded, "Cook class metadata exceeds its record bound."});
		uint64 SchemaBytes = Context.UsedCustomVersions.size() * sizeof(FGuid) + sizeof(FXxHash128);
		for (const auto& Entry : Context.VersionCoveredClasses)
		{
			if (Entry.empty() || Entry.size() > 4096 || Entry.find('\0') != std::string::npos)
				return Fail(FCookInputResult{ECookInputStatus::InvalidDependency, "Invalid Cook class metadata name."});
			SchemaBytes += Entry.size();
		}
		for (const auto& Declaration : Context.Dependencies)
			SchemaBytes += Declaration.LogicalName.size() + Declaration.Value.size()
				+ Declaration.FilePath.native().size() * sizeof(std::filesystem::path::value_type);
		if (!TryRetainCookBytes(SchemaBytes, RetainedBytes, MaximumDiscoveryBytes))
			return Fail(FCookInputFailure{.Error = ECookInputError::DependencyStorage, .Package = Path, .Name = Name,
				.Actual = SchemaBytes, .Maximum = MaximumDiscoveryBytes, .Retained = RetainedBytes});
		std::vector<FCookBuildDependency> Identity;
		for (const auto& Declaration : Context.Dependencies)
			Identity.push_back({Declaration.Kind, Declaration.LogicalName, Declaration.Value});
		FXxHash128 Digest;
		if (auto Result = FingerprintCookBuildDependencies(Identity, Digest); !Result)
			return Fail(FCookInputFailure{.Error = Result.Error == ECookDependencyCodecError::Duplicate ? ECookInputError::DuplicateDeclaration : ECookInputError::ValueDeclaration,
				.Package = Path, .Kind = Result.Kind, .Name = Result.LogicalName, .Actual = Result.Actual, .Maximum = Result.Maximum});
		Out.NativeDigest = DigestValue(Digest);
		Out.Declarations = std::move(Context.Dependencies);
		Out.UsedVersions = std::move(Context.UsedCustomVersions);
		Out.bComplete = Context.bDependenciesComplete;
		Out.bPreciseVersions = Context.VersionCoveredClasses.contains(Name);
		// Lazy registration can extend the run's original reflection snapshot.
		if (!Schema.FindClass(Name)) Schema = FReflectionSchemaCatalog::Capture();
		return CaptureSchema(Path, Name, Class, Out.ReflectedDigest);
	}

	auto FCookDependencyDiscovery::MergeDeclarations(const FPackagePath& Path, FInput& Input,
		std::span<const FCookDependencyDeclaration> Declarations, bool bInstance) -> FCookInputResult
	{
		if (Declarations.size() > MaximumCookDependencyRecords)
			return Fail(FCookInputFailure{.Error = ECookInputError::DeclarationCount, .Package = Path,
				.Actual = Declarations.size(), .Maximum = MaximumCookDependencyRecords});
		std::set<std::pair<ECookBuildDependencyKind, std::string>> Unique;
		for (const auto& Declaration : Declarations)
		{
			auto Reject = [&](ECookInputError Error) -> FCookInputFailure {
				return {.Error = Error, .Package = Path, .Kind = Declaration.Kind, .Name = Declaration.LogicalName,
					.File = Declaration.FilePath, .Actual = Declaration.Value.size(), .Maximum = MaximumCookDependencyValueBytes,
					.Retained = RetainedBytes, .MaximumRetained = MaximumDiscoveryBytes};
			};
			if (Declaration.LogicalName.empty() || Declaration.LogicalName.size() > 4096
				|| Declaration.LogicalName.find('\0') != std::string::npos)
			{
				auto Cause = Reject(ECookInputError::DeclarationName);
				Cause.Actual = Declaration.LogicalName.size();
				Cause.Maximum = 4096;
				return Fail(std::move(Cause));
			}
			// Even a value identical to a class declaration must be reevaluated next run.
			if (bInstance && (Declaration.Kind == ECookBuildDependencyKind::ConfigurationValue
				|| Declaration.Kind == ECookBuildDependencyKind::SchemaProducerVersion))
				Input.bCanReuseWithoutLoading = false;
			if (bInstance && !Unique.emplace(Declaration.Kind, Declaration.LogicalName).second)
				return Fail(Reject(ECookInputError::DuplicateDeclaration));
			const auto Key = std::pair(Declaration.Kind, Declaration.LogicalName);
			const auto [Existing, Fresh] = Input.Declarations.try_emplace(Key, Declaration);
			if (!Fresh)
			{
				if (Existing->second.FilePath != Declaration.FilePath || Existing->second.Value != Declaration.Value)
					return Fail(Reject(ECookInputError::DuplicateDeclaration));
				continue;
			}
			if (Input.Declarations.size() > MaximumCookDependencyRecords)
				return Fail(FCookInputFailure{.Error = ECookInputError::DeclarationCount, .Package = Path,
					.Actual = Input.Declarations.size(), .Maximum = MaximumCookDependencyRecords});
			if (!bInstance || !Input.bCanReuseWithoutLoading) continue;
			if (Declaration.Kind == ECookBuildDependencyKind::SourcePackage || Declaration.Kind == ECookBuildDependencyKind::OwnedBulk)
				return Fail(Reject(ECookInputError::ReservedKind));
			FCookBuildDependency Record{Declaration.Kind, Declaration.LogicalName};
			if (Declaration.Kind == ECookBuildDependencyKind::ExternalFile)
			{
				const auto Locator = Declaration.FilePath.generic_u8string();
				const auto Bytes = std::as_bytes(std::span(Locator));
				Record.Value.assign(Bytes.begin(), Bytes.end());
			}
			Input.Projection.Records.push_back(std::move(Record));
		}
		return {};
	}

	auto FCookDependencyDiscovery::CaptureDigest(const FPackagePath& Path, FInput& Input,
		const FPackageSourceMetadata& Metadata) -> FCookInputResult
	{
		std::set<FGuid> UsedVersions;
		for (const auto& Version : Metadata.CustomVersions) UsedVersions.insert(Version.Guid);
		bool PreciseVersions = true;
		for (const auto& Name : Metadata.ExportClasses)
		{
			auto [It, Fresh] = ClassInputs.try_emplace(Name);
			auto& Class = It->second;
			if (Fresh)
			{
				if (auto Result = CaptureClass(Path, Name, Class); !Result) return Result;
			}
			PreciseVersions &= Class.bPreciseVersions;
			Input.bDependenciesComplete &= Class.bComplete;
			UsedVersions.insert(Class.UsedVersions.begin(), Class.UsedVersions.end());
			if (auto Result = MergeDeclarations(Path, Input, Class.Declarations, false); !Result) return Result;
			Input.BuildInputs.push_back({ECookBuildDependencyKind::SchemaProducerVersion, "schema/" + Name, Class.ReflectedDigest});
		}
		for (const auto& Version : FCustomVersionRegistry::GetAll())
		{
			if (PreciseVersions && !UsedVersions.contains(Version.Guid)) continue;
			FByteBuffer ValueStorage;
			FMemoryWriter Value(ValueStorage);
			Value.WriteInteger(static_cast<uint32>(Version.CurrentVersion));
			Input.BuildInputs.push_back({ECookBuildDependencyKind::SchemaProducerVersion,
				"custom-version/" + Version.Guid.ToString(), std::move(ValueStorage)});
			UsedVersions.erase(Version.Guid);
		}
		if (!UsedVersions.empty()) return Fail(FCookInputResult{ECookInputStatus::InvalidDependency, "Unknown declared Cook custom version: " + UsedVersions.begin()->ToString()});
		FByteBuffer SettingsStorage;
		FMemoryWriter Settings(SettingsStorage);
		Settings.WriteInteger(static_cast<uint32>(Request.TargetPlatform));
		Settings.WriteInteger(static_cast<uint32>(Request.TargetProfile));
		Settings.WriteInteger<uint8>(Request.bRetainEditorOnlyData);
		Input.BuildInputs.push_back({ECookBuildDependencyKind::ConfigurationValue, "cook/target", std::move(SettingsStorage)});
		// Native values enter the build graph individually. Only the projection needs their class digest.
		const auto BuildCount = Input.BuildInputs.size();
		for (const auto& Name : Metadata.ExportClasses)
			Input.BuildInputs.push_back({ECookBuildDependencyKind::SchemaProducerVersion, "native-schema/" + Name, ClassInputs.at(Name).NativeDigest});
		if (auto Result = FingerprintCookBuildDependencies(Input.BuildInputs, Input.Projection.Digest.Schema); !Result)
			return Fail(FCookInputResult{ECookInputStatus::InvalidDependency, FormatCookDependencyCodecError(Result)});
		Input.BuildInputs.resize(BuildCount);
		return {};
	}

	auto FCookDependencyDiscovery::CaptureProjection(const FPackagePath& Path, FInput& Input,
		const FCookInputProjection* Previous) -> FCookInputResult
	{
		if (Previous)
		{
			std::vector<FCookDependencyDeclaration> InstanceDeclarations;
			for (const auto& Record : Previous->Records)
			{
				FCookDependencyDeclaration Declaration{Record.Kind, Record.LogicalName};
				if (Record.Kind == ECookBuildDependencyKind::ExternalFile)
				{
					const std::string Locator(reinterpret_cast<const char*>(Record.Value.data()), Record.Value.size());
					if (Locator.empty() || Locator.find('\0') != std::string::npos) return Fail(FCookInputFailure{.Error = ECookInputError::ExternalDeclaration, .Package = Path, .Name = Record.LogicalName});
					Declaration.FilePath = FilePathFromUtf8(Locator);
				}
				else Declaration.Value = Record.Value;
				InstanceDeclarations.push_back(std::move(Declaration));
			}
			if (auto Result = MergeDeclarations(Path, Input, InstanceDeclarations, true); !Result) return Result;
		}
		else
		{
			const auto Loaded = LoadScope.LoadPackageDetailed(Path);
			if (!Loaded) return Fail(Loaded.error());
			std::map<std::string, DObject*> Objects;
			std::vector<std::pair<std::string, DObject*>> Pending;
			for (auto* Asset : (*Loaded)->GetTopLevelAssets()) Pending.emplace_back(Asset->GetName(), Asset);
			for (size_t Index = 0; Index < Pending.size(); ++Index)
			{
				if (Pending.size() > MaximumCookDependencyRecords) return Fail(FCookInputFailure{.Error = ECookInputError::PackageLimit, .Package = Path, .Actual = Pending.size(), .Maximum = MaximumCookDependencyRecords});
				const auto [RelativePath, Object] = Pending[Index];
				Objects.emplace(RelativePath, Object);
				for (auto* Child : GDObjectArray.GetObjectsWithOuter(Object, EObjectQueryScope::LiveOnly)) Pending.emplace_back(RelativePath + "/" + Child->GetName(), Child);
			}
			auto& Source = Input.Projection.Source;
			for (size_t Index = 0; Index < Source.Exports.size(); ++Index)
			{
				auto& Export = Source.Exports[Index];
				if (auto Result = CheckCancellation(); !Result) return Result;
				const auto& ObjectPath = Export.Path;
				const auto Found = Objects.find(ObjectPath);
				if (Found == Objects.end()) return Fail(FCookInputFailure{.Error = ECookInputError::SchemaClass, .Package = Path, .Name = ObjectPath});
				auto Context = MakeContext(Path);
				auto* Object = Found->second;
				Export.bIncluded = IsObjectIncludedForCook(Object, Platform);
				Object->OnCookEvent(ECookEvent::PlatformCookDependencies, Context);
				Input.bDependenciesComplete &= Context.bDependenciesComplete;
				if (!Context.Result) return Fail(FCookInputResult{Context.Result.Error == EObjectCookError::Cancelled ? ECookInputStatus::Cancelled : ECookInputStatus::InvalidDependency, Context.Result.Diagnostic});
				if (auto Result = MergeDeclarations(Path, Input, Context.Dependencies, true); !Result) return Result;
				if (!Export.bIncluded || Context.RuntimeReferences.empty()) continue;
				// Generated references may depend on other packages. Reevaluate the hook
				// before deciding whether the cooked output can be reused.
				Input.bCanReuseWithoutLoading = false;
				for (const auto* Target : Context.RuntimeReferences)
				{
					if (Source.References.size() >= MaximumCookDependencyRecords)
						return Fail(FCookInputFailure{.Error = ECookInputError::RuntimeEdgeLimit, .Package = Path,
							.Actual = Source.References.size() + 1, .Maximum = MaximumCookDependencyRecords});
					FSoftObjectPath Reference;
					if (!IsValid(Target) || !FSoftObjectPath::TryCreate(Target->GetObjectPath(), Reference))
						return Fail(FCookInputResult{ECookInputStatus::InvalidDependency, "Invalid cooked reference from " + Object->GetObjectPath()});
					if (Reference.GetPackagePath() == Path) continue;
					Source.References.push_back({.SourceObjectId = static_cast<uint32>(Index + 1),
						.TargetPath = std::move(Reference), .ExpectedClass = Target->GetClass()->GetQualifiedName().ToString(),
						.DisplayRoute = "cooked serialization"});
				}
			}
		}
		Input.bCanReuseWithoutLoading &= Input.bDependenciesComplete;
		if (!Input.bCanReuseWithoutLoading) Input.Projection.Records = {};
		const auto& Source = Input.Projection.Source;
		uint64 Bytes = Source.Exports.size() * sizeof(FCookSource::FExport) + Source.References.size() * sizeof(FCookSource::FReference);
		for (const auto& Export : Source.Exports)
		{
			Bytes += Export.Path.size();
			if (!Export.bIncluded) Input.ExcludedObjects.insert(Export.Path);
		}
		for (const auto& Edge : Source.References)
			Bytes += Edge.TargetPath.ToString().size() + Edge.ExpectedClass.size() + Edge.FieldName.size() + Edge.DisplayRoute.size();
		for (const auto& Package : Source.BuildPackages) Bytes += Package.GetView().size();
		if (Input.Projection.Records.size() > MaximumCookDependencyRecords)
			return Fail(FCookInputFailure{.Error = ECookInputError::DeclarationCount, .Package = Path, .Actual = Input.Projection.Records.size(), .Maximum = MaximumCookDependencyRecords});
		for (const auto& [Key, Declaration] : Input.Declarations)
			Bytes += Declaration.LogicalName.size() + Declaration.Value.size() + Declaration.FilePath.native().size() * sizeof(std::filesystem::path::value_type);
		for (const auto& Record : Input.Projection.Records) Bytes += Record.LogicalName.size() + Record.Value.size();
		if (!TryRetainCookBytes(Bytes, RetainedBytes, MaximumDiscoveryBytes)) return Fail(FCookInputFailure{.Error = ECookInputError::DependencyStorage, .Package = Path, .Actual = Bytes, .Maximum = MaximumDiscoveryBytes, .Retained = RetainedBytes});
		return {};
	}

	auto FCookDependencyDiscovery::TakeProjections() -> std::vector<FCookInputProjection>
	{
		std::vector<FCookInputProjection> Result;
		for (auto& [Path, Input] : Inputs)
		{
			if (Input.bCanReuseWithoutLoading) Result.push_back(std::move(Input.Projection));
		}
		return Result;
	}

	auto FCookDependencyDiscovery::Fail(const FCookInputResult& Result) -> FCookInputResult
	{
		if (!Failure) return Failure;
		Failure = Result;
		return Failure;
	}

	auto FCookDependencyDiscovery::CheckCancellation() -> FCookInputResult
	{
		if (!Failure) return Failure;
		if (Request.IsCancelled && Request.IsCancelled())
			return Fail(FCookInputFailure{.Error = ECookInputError::Cancelled});
		return {};
	}

	auto FCookDependencyDiscovery::ReadFile(const std::filesystem::path& Path,
		auto& Out, uint64& Size) -> FCookInputResult
	{
		const std::array Paths{Path};
		auto Access = FPackageFileAccess::TryAcquire(Paths, false);
		if (!Access) return Fail(FCookInputFailure{.Error = ECookInputError::WriteConflict, .File = Path});
		auto File = IPlatformFile::GetPlatformPhysical().OpenRead(Path, IPlatformFile::EOpenReadFlags::AllowWrite | IPlatformFile::EOpenReadFlags::AllowDelete);
		if (!File) return Fail(FCookInputFailure{.Error = ECookInputError::FileIo, .FileCause = File.error()});
		Size = (*File)->Size();
		if (Size > MaximumDiscoveryFileBytes || Size > MaximumDiscoveryBytes - RetainedBytes)
			return Fail(FCookInputFailure{.Error = ECookInputError::ByteLimit, .File = Path, .Actual = Size, .Maximum = MaximumDiscoveryFileBytes, .Retained = RetainedBytes, .MaximumRetained = MaximumDiscoveryBytes});
		constexpr size_t Chunk = 1024 * 1024;
		constexpr bool HashOnly = std::is_same_v<decltype(Out), FXxHash128&>;
		FByteBuffer Candidate(HashOnly ? std::min<uint64>(Size, Chunk) : Size);
		FXxHash128Builder Builder;
		for (uint64 Offset = 0; Offset < Size; Offset += Chunk)
		{
			if (auto Result = CheckCancellation(); !Result) return Result;
			const auto Buffer = std::span(Candidate).subspan(HashOnly ? 0 : Offset, std::min<uint64>(Chunk, Size - Offset));
			if (auto Read = (*File)->ReadAt(reinterpret_cast<uint8*>(Buffer.data()), Buffer.size(), Offset); !Read)
				return Fail(FCookInputFailure{.Error = ECookInputError::FileIo, .FileCause = FFileSystemError{std::format("Cannot read cook input: {} at offset {}.", Path.generic_string(), Offset), std::make_error_code(std::errc::io_error)}});
			if constexpr (HashOnly) Builder.Update(Buffer);
		}
		if constexpr (HashOnly) Out = Builder.Finalize();
		else Out = std::move(Candidate);
		return {};
	}

	auto FCookDependencyDiscovery::AcquirePackage(const FPackagePath& Path) -> FCookInputResult
	{
		if (Inputs.contains(Path)) return {};
		if (Inputs.size() >= MaximumCookDependencyRecords)
			return Fail(FCookInputFailure{.Error = ECookInputError::PackageLimit, .Package = Path, .Actual = Inputs.size(), .Maximum = MaximumCookDependencyRecords});
		if (Request.ReportProgress) Request.ReportProgress({ECookOperationStage::Discovery, Path, Inputs.size(), 0});
		if (auto Result = CheckCancellation(); !Result) return Result;
		auto& Input = Inputs.try_emplace(Path).first->second;
		const FCookInputProjection* Previous = nullptr;
		if (auto Result = ReadSource(Path, Input, Previous); !Result) return Result;
		return CaptureProjection(Path, Input, Previous);
	}

	// Release the main file before loading objects. Bulk is never materialized here.
	auto FCookDependencyDiscovery::ReadSource(const FPackagePath& Path, FInput& Input,
		const FCookInputProjection*& Previous) -> FCookInputResult
	{
		const auto* Data = Catalog.FindExact(Path);
		if (!Data) return Fail(FCookInputFailure{.Error = ECookInputError::UnknownPackage, .Package = Path});
		FByteBuffer Main;
		uint64 Size = 0;
		if (auto Result = ReadFile(Data->PhysicalPath, Main, Size); !Result) return Result;
		ObjectPackage::FPackageFileSummary Summary;
		if (auto Result = Summary.Read(Main, Size); !Result)
			return Fail({ECookInputStatus::InvalidDependency, ObjectPackage::FormatPackageError(Result)});
		if (Summary.bCooked) return Fail({ECookInputStatus::InvalidDependency, "Expected authored Cook source: " + Path.ToString()});
		if (!Summary.VerifyHeader(FByteView(Main).first(Summary.ImportOffset)))
			return Fail({ECookInputStatus::InvalidDependency, "Cook source digest mismatch: " + Path.ToString()});

		auto& Projection = Input.Projection;
		Projection.VirtualPackagePath = Path.ToString();
		Projection.Digest.Source = Summary.SavedHash;
		uint64 BulkSize = 0;
		if (Summary.BulkDataSize)
		{
			if (auto Result = ReadFile(PackageFiles::Bulk(Data->PhysicalPath), Projection.Digest.Bulk, BulkSize); !Result) return Result;
			if (Summary.BulkDataSize != BulkSize || Summary.BulkDataHash != Projection.Digest.Bulk)
				return Fail(FCookInputFailure{.Error = ECookInputError::BulkIdentity, .Package = Path,
					.Actual = BulkSize, .Expected = Summary.BulkDataSize,
					.ExpectedDigest = Summary.BulkDataHash, .ActualDigest = Projection.Digest.Bulk});
		}

		// A same-size edit can preserve the filesystem timestamp and bypass a registry rescan.
		const bool Current = Data->SourceMetadata.SavedHash == Summary.SavedHash;
		if (Current)
		{
			if (auto Result = CaptureDigest(Path, Input, Data->SourceMetadata); !Result) return Result;
			const auto It = PreviousProjections.find(Projection.VirtualPackagePath);
			if (It != PreviousProjections.end() && Input.bDependenciesComplete && It->second->Digest == Projection.Digest
				&& It->second->Source.Exports.size() == Summary.ExportCount)
			{
				if (!Summary.VerifySavedHash(Main))
					return Fail({ECookInputStatus::InvalidDependency, "Cook source digest mismatch: " + Path.ToString()});
				Previous = It->second;
				Projection.Source = std::move(It->second->Source);
				++ReusedSourceProjections;
				return {};
			}
		}
		else
		{
			ObjectPackage::FPackageMetadata Metadata;
			if (auto Result = ObjectPackage::ReadPackageRegistry(FByteView(Main).first(Summary.ImportOffset),
				Size, BulkSize, Path, Metadata); !Result)
				return Fail({ECookInputStatus::InvalidDependency, ObjectPackage::FormatPackageError(Result)});
			if (auto Result = CaptureDigest(Path, Input, {Summary.SavedHash, std::move(Metadata.ExportClasses),
				std::move(Metadata.CustomVersions)}); !Result) return Result;
		}
		if (auto Result = TaggedPackage::ReadCookSource({.PackageBytes = Main, .PackagePath = Path,
			.PhysicalBulkBytes = BulkSize, .bResourceBackedBulk = true}, Projection.Source); !Result) return Fail(Result.error());
		return {};
	}

	auto FCookDependencyDiscovery::Resolve(const FPackagePath& Requested, FPackagePath& Final) -> FCookInputResult
	{
		const auto Resolution = Catalog.ResolvePackagePath(Requested);
		if (Resolution.State == EAssetPathResolveState::ProjectionPending)
			return Fail(FCookInputResult{ECookInputStatus::ProjectionPending, "Registry projection is pending synchronization."});
		if (auto Result = ValidateResolvedAssetForOperation(Catalog, Resolution); !Result) return Fail(Result.error());
		for (const auto& Alias : Resolution.RedirectChain)
			if (auto Result = AcquirePackage(Alias); !Result) return Result;
		Final = Resolution.FinalPath;
		return AcquirePackage(Final);
	}

	auto FCookDependencyDiscovery::CaptureSchema(const FPackagePath& Path, const std::string& Name,
		DClass* LiveClass, FByteBuffer& Out) -> FCookInputResult
	{
		const auto* Class = Schema.FindClass(Name);
		if (!Class) return Fail(FCookInputFailure{.Error = ECookInputError::SchemaClass, .Package = Path, .Name = Name});
		FByteBuffer WriterStorage;
		FMemoryWriter Writer(WriterStorage, {MaximumCookDependencyValueBytes, 4096});
		Writer.WriteString(Class->QualifiedName);
		Writer.WriteInteger<uint64>(static_cast<uint64>(LiveClass->GetClassFlags()));
		Writer.WriteInteger<uint8>(Class->bConstructible);
		Writer.WriteInteger<uint32>(static_cast<uint32>(Class->Ancestry.size()));
		std::unordered_set<std::string> SeenTypes{Name};
		for (const auto& Parent : Class->Ancestry) { Writer.WriteString(Parent); SeenTypes.insert(Parent); }
		FCookInputFailure SchemaFailure;
		auto RejectSchema = [&](ECookInputError Code, uint64 Actual, uint64 Maximum, const FProperty* Field = nullptr) {
			if (SchemaFailure.Error != ECookInputError::None) return;
			SchemaFailure = {.Error = Code, .Package = Path, .Name = Name, .Actual = Actual, .Maximum = Maximum,
				.Member = Field ? Field->NamePrivate.ToString() : std::string{}};
		};
		uint64 Fields = 0;
		auto DeclaringType = [](const FProperty* Field) -> std::string {
			auto Owner = Field->GetOwnerVariant();
			while (auto* Parent = Owner.ToField()) Owner = Parent->GetOwnerVariant();
			const auto* Object = Owner.ToDObject();
			return Object ? Object->GetObjectPath() : std::string{};
		};
		std::function<void(FProperty*, uint32)> Property;
		std::function<void(DStructBase*, uint32)> Struct;
		Struct = [&](DStructBase* Type, uint32 Depth) {
			if (Depth > 64) { RejectSchema(ECookInputError::SchemaDepth, Depth, 64); return; }
			std::vector<FProperty*> Properties;
			Type->ForEachProperty([&](FProperty* Field) { Properties.push_back(Field); });
			std::ranges::sort(Properties, [&](const auto* A, const auto* B) {
				return std::pair(DeclaringType(A), A->NamePrivate.ToString()) < std::pair(DeclaringType(B), B->NamePrivate.ToString());
			});
			Writer.WriteInteger<uint32>(static_cast<uint32>(Properties.size()));
			for (auto* Field : Properties) Property(Field, Depth + 1);
		};
		Property = [&](FProperty* Field, uint32 Depth) {
			if (!Field) { RejectSchema(ECookInputError::SchemaField, 0, 0); return; }
			if (Depth > 64) { RejectSchema(ECookInputError::SchemaDepth, Depth, 64, Field); return; }
			if (++Fields > MaximumCookDependencyRecords) { RejectSchema(ECookInputError::SchemaFields, Fields, MaximumCookDependencyRecords, Field); return; }
			using K = DurinCodeGen::EPropertyGenFlags;
			Writer.WriteString(DeclaringType(Field));
			Writer.WriteString(Field->NamePrivate.ToString());
			Writer.WriteInteger<uint32>(static_cast<uint32>(Field->GetKind()));
			Writer.WriteInteger<uint64>(static_cast<uint64>(Field->GetPropertyFlags()));
			Writer.WriteInteger<uint16>(Field->GetArrayDim());
			if (Field->GetKind() == K::Struct)
			{
				auto* Type = static_cast<FStructProperty*>(Field)->GetStruct();
				if (!Type) { RejectSchema(ECookInputError::SchemaType, 0, 0, Field); return; }
				const auto TypeName = Type->GetQualifiedName().ToString();
				Writer.WriteString(TypeName);
				const bool Fresh = SeenTypes.insert(TypeName).second;
				Writer.WriteInteger<uint8>(Fresh);
				if (Fresh)
				{
					// Capture the type's behavior once, independent of the in-process ops layout.
					for (bool Supported : {Type->CanDefaultConstruct(), Type->CanDestroy(), Type->NeedsDestroy(),
						Type->CanCopyConstruct(), Type->CanCopyAssign(), Type->CanZeroConstruct(), Type->HasIdentical(),
						Type->HasSerializer(), Type->HasPostDeserialize(), Type->HasReferenceCollector(),
						Type->HasCompleteAuthoredFields()})
						Writer.WriteInteger<uint8>(Supported);
					Struct(Type, Depth + 1);
				}
			}
			else if (Field->GetKind() == K::Array) Property(static_cast<FArrayProperty*>(Field)->GetInner(), Depth + 1);
			else if (Field->GetKind() == K::Map)
			{
				auto* Map = static_cast<FMapProperty*>(Field);
				Property(Map->GetKeyProp(), Depth + 1); Property(Map->GetValueProp(), Depth + 1);
			}
			else if (Field->GetKind() == K::Enum)
			{
				const auto* Enum = static_cast<FEnumProperty*>(Field)->GetEnum();
				if (!Enum) { RejectSchema(ECookInputError::SchemaType, 0, 0, Field); return; }
				Writer.WriteString(Enum->GetQualifiedName().ToString());
				Writer.WriteInteger<uint32>(static_cast<uint32>(Enum->GetUnderlyingType()));
				Writer.WriteInteger<uint32>(static_cast<uint32>(Enum->GetValues().size()));
				for (const auto& Value : Enum->GetValues()) { Writer.WriteString(Value.Name.ToString()); Writer.WriteInteger<uint64>(Value.Value); }
				SeenTypes.insert(Enum->GetQualifiedName().ToString());
			}
			else if (const auto* Reference = CastField<FObjectPropertyBase>(Field); Reference && !Reference->IsA<FWeakObjectProperty>())
			{
				const auto* Expected = Reference->GetReferencedClass();
				Writer.WriteString(Expected ? Expected->GetQualifiedName().ToString() : "");
			}
		};
		Struct(LiveClass, 0);
		std::vector<const FReflectionSerializedAlias*> Aliases;
		for (const auto& Alias : Schema.GetSerializedAliases()) if (SeenTypes.contains(Alias.CurrentIdentity)) Aliases.push_back(&Alias);
		Writer.WriteInteger<uint32>(static_cast<uint32>(Aliases.size()));
		for (const auto* Alias : Aliases) { Writer.WriteString(Alias->StoredIdentity); Writer.WriteString(Alias->CurrentIdentity); Writer.WriteInteger(static_cast<uint8>(Alias->Kind)); }
		std::vector<const FReflectionSerializedPropertyAlias*> PropertyAliases;
		for (const auto& Alias : Schema.GetSerializedPropertyAliases()) if (SeenTypes.contains(Alias.DeclaringType)) PropertyAliases.push_back(&Alias);
		Writer.WriteInteger<uint32>(static_cast<uint32>(PropertyAliases.size()));
		for (const auto* Alias : PropertyAliases) { Writer.WriteString(Alias->DeclaringType); Writer.WriteString(Alias->StoredName); Writer.WriteString(Alias->CurrentName); }
		std::vector<const FReflectionDeprecatedPropertyRoute*> Routes;
		for (const auto& Route : Schema.GetDeprecatedPropertyRoutes()) if (SeenTypes.contains(Route.DeclaringType)) Routes.push_back(&Route);
		Writer.WriteInteger<uint32>(static_cast<uint32>(Routes.size()));
		for (const auto* Route : Routes)
		{
			Writer.WriteString(Route->DeclaringType);
			Writer.WriteString(Route->StoredName);
			Writer.WriteString(Route->DeprecatedPropertyName);
			Writer.WriteInteger<uint32>(static_cast<uint32>(LinkerSchema::TypeKind(Route->Type)));
			Writer.WriteString(LinkerSchema::TypeSignature(Route->Type));
		}
		if (SchemaFailure.Error != ECookInputError::None) return Fail(std::move(SchemaFailure));
		if (Writer.IsError()) return Fail(FCookInputFailure{.Error = ECookInputError::SchemaEncoding,
			.Package = Path, .Name = Name, .Actual = Writer.Tell(), .Maximum = MaximumCookDependencyValueBytes, .Expected = 4096});
		Out = DigestValue(FXxHash128::HashBuffer(WriterStorage));
		if (!TryRetainCookBytes(Out.size(), RetainedBytes, MaximumDiscoveryBytes))
			return Fail(FCookInputFailure{.Error = ECookInputError::SchemaStorage, .Package = Path, .Name = Name, .Actual = Out.size(), .Retained = RetainedBytes, .MaximumRetained = MaximumDiscoveryBytes});
		return {};
	}

	auto FCookDependencyDiscovery::Acquire(std::span<const FPackagePath> Roots,
		DAssetManager& AssetManager,
		std::span<const FPackagePath> PackagesToNeverCook, FCookDiscoveryTrace* Trace) -> FCookInputResult
	{
		const std::unordered_set<FPackagePath> NeverCook(PackagesToNeverCook.begin(), PackagesToNeverCook.end());
		if (Roots.size() > MaximumCookDependencyRecords)
			return Fail(FCookInputFailure{.Error = ECookInputError::RootLimit, .Actual = Roots.size(), .Maximum = MaximumCookDependencyRecords});
		std::vector<FPackagePath> Pending(Roots.begin(), Roots.end());
		std::unordered_set<FPackagePath> Runtime;
		uint64 RuntimeEdges = 0;
		while (!Pending.empty())
		{
			const auto Requested = Pending.back(); Pending.pop_back();
			FPackagePath Path;
			if (auto Result = Resolve(Requested, Path); !Result) return Result;
			if (Trace && Path != Requested)
			{
				Trace->Parents.try_emplace(Path, Requested, "redirect");
				if (Requested == Trace->Result.Package) Trace->Select(Requested, "redirect to " + Path.ToString());
			}
			if (NeverCook.contains(Path))
			{
				if (Trace && Path == Trace->Result.Package) Trace->Select(Path, "required package conflicts with NeverCook");
				return Fail({ECookInputStatus::InvalidDependency,
					"NeverCook package is required by a Cook root or hard dependency: " + Path.ToString()});
			}
			if (Runtime.contains(Path)) continue;
			auto& Input = Inputs.at(Path);
			const bool HasRuntime = std::ranges::any_of(Input.Projection.Source.Exports, [&](const auto& Export) {
				return Export.bTopLevel && Export.bIncluded;
			});
			if (!Failure) return Failure;
			if (!HasRuntime) {
				if (Trace && Path == Trace->Result.Package) Trace->Select(Path, "no included top-level object for target");
				OmittedPackages.push_back(Path);
				continue;
			}
			Runtime.insert(Path);
			if (Trace && Path == Trace->Result.Package) Trace->Select(Path, "included");
			std::vector<FPackagePath> BundlePackages;
			AssetManager.ModifyCookReferences(Path, BundlePackages);
			RuntimeEdges += Input.Projection.Source.References.size() + BundlePackages.size();
			if (RuntimeEdges > MaximumCookDependencyRecords)
				return Fail(FCookInputFailure{.Error = ECookInputError::RuntimeEdgeLimit, .Package = Path, .Actual = RuntimeEdges, .Maximum = MaximumCookDependencyRecords});
			std::unordered_map<FPackagePath, std::string> BundleRoutes;
			if (Trace && !BundlePackages.empty())
				for (const auto& Asset : Catalog.FindExact(Path)->TopLevelAssets)
					for (const auto& Bundle : Asset.AssetBundleData.Bundles)
						for (const auto& Object : Bundle.BundleAssets)
							BundleRoutes.try_emplace(Object.GetPackagePath(), std::format("bundle {} on {} -> {}",
								Bundle.BundleName.ToString(), Asset.AssetPath.ToString(), Object.ToString()));
			for (const auto& BundlePackage : BundlePackages)
			{
				const auto Resolution = Catalog.ResolvePackagePath(BundlePackage);
				const auto& Final = Resolution ? Resolution.FinalPath : BundlePackage;
				auto DescribeManagedEdge = [&]() -> std::string {
					if (auto It = BundleRoutes.find(BundlePackage); It != BundleRoutes.end()) return It->second;
					return "AssetManager.ModifyCookReferences: " + BundlePackage.ToString();
				};
				if (NeverCook.contains(Final))
				{
					if (Trace && Trace->Result.Package == Final) Trace->Exclude(Final, Path, "NeverCook", DescribeManagedEdge());
					continue;
				}
				if (Trace && !Trace->Parents.contains(BundlePackage))
					Trace->Parents.try_emplace(BundlePackage, Path, DescribeManagedEdge());
				Pending.push_back(BundlePackage);
			}
			std::unordered_set<FPackagePath> SoftAliases;
			for (const auto& Reference : Input.Projection.Source.References)
			{
				if (Reference.Kind == EAssetReferenceKind::Redirect) continue;
				const auto Resolution = Catalog.ResolveAssetObjectPath(Reference.TargetPath);
				auto DescribeReference = [&] {
					return std::format("{} export #{} {} -> {}", Reference.Kind == EAssetReferenceKind::SoftObject ? "soft" : "hard",
						Reference.SourceObjectId, Reference.DisplayRoute, Reference.TargetPath.ToString());
				};
				const auto& Final = Resolution ? Resolution.FinalPath.GetPackagePath() : Reference.TargetPath.GetPackagePath();
				// The linker rewrites soft aliases. Observe only the mapping, never target content.
				const auto& Source = Reference.TargetPath.GetPackagePath();
				if (Reference.Kind == EAssetReferenceKind::SoftObject && Source != Final && SoftAliases.insert(Source).second)
				{
					const auto Bytes = std::as_bytes(std::span(Final.GetView()));
					Input.BuildInputs.push_back({ECookBuildDependencyKind::ConfigurationValue,
						"redirect/" + Source.ToString(), DigestValue(FXxHash128::HashBuffer(Bytes))});
				}
				if (Reference.Kind == EAssetReferenceKind::SoftObject && NeverCook.contains(Final))
				{
					if (Trace && Trace->Result.Package == Final) Trace->Exclude(Final, Path, "NeverCook", DescribeReference());
					continue;
				}
				const DClass* Expected = Reference.ExpectedClass.empty() ? nullptr : FindClassByQualifiedName(FName(Reference.ExpectedClass));
				if (!Reference.ExpectedClass.empty() && !Expected) return Fail(FCookInputFailure{.Error = ECookInputError::ReferenceClass, .Package = Path, .Name = Reference.ExpectedClass, .Member = Reference.FieldName});
				if (Resolution.State == EAssetPathResolveState::ProjectionPending)
					return Fail(FCookInputResult{ECookInputStatus::ProjectionPending, "Registry projection is pending synchronization."});
				if (auto Result = ValidateResolvedAssetForOperation(Catalog, Resolution, Expected); !Result)
					return Fail(Result.error());
				for (const auto& Alias : Resolution.RedirectChain)
					if (auto Result = AcquirePackage(Alias.GetPackagePath()); !Result) return Result;
				if (auto Result = AcquirePackage(Resolution.FinalPath.GetPackagePath()); !Result) return Result;
				const auto& Target = Inputs.at(Resolution.FinalPath.GetPackagePath());
				std::string RelativeTarget(Resolution.FinalPath.GetAssetPath().GetAssetName());
				for (const auto Name : Resolution.FinalPath.GetSubobjectNames()) { RelativeTarget += '/'; RelativeTarget += Name; }
				const bool ExcludedTarget = Target.ExcludedObjects.contains(RelativeTarget);
				const bool ExcludedSource = !Input.Projection.Source.Exports.at(Reference.SourceObjectId - 1).bIncluded;
				if (!Failure) return Failure;
				if (!ExcludedTarget && !ExcludedSource && (Request.bRetainEditorOnlyData || !Reference.bEditorOnly))
				{
					if (Trace && !Trace->Parents.contains(Final)) Trace->Parents.try_emplace(Final, Path, DescribeReference());
					Pending.push_back(Final);
				}
				else if (Trace && Trace->Result.Package == Final)
					Trace->Exclude(Final, Path, ExcludedTarget ? "target object excluded for platform"
						: ExcludedSource ? "source object excluded for platform" : "EditorOnly field", DescribeReference());
			}
		}
		RuntimePackages.assign(Runtime.begin(), Runtime.end());
		std::ranges::sort(RuntimePackages, [](const auto& A, const auto& B) { return A.GetView() < B.GetView(); });
		std::ranges::sort(OmittedPackages);
		OmittedPackages.erase(std::unique(OmittedPackages.begin(), OmittedPackages.end()), OmittedPackages.end());

		std::vector<FCookPackageBuildInputs> Graph;
		std::unordered_set<FPackagePath> Declared;
		while (Declared.size() < Inputs.size())
		{
			std::vector<FPackagePath> Batch;
			for (const auto& [Path, Input] : Inputs) if (!Declared.contains(Path)) Batch.push_back(Path);
			std::ranges::sort(Batch, [](const auto& A, const auto& B) { return A.GetView() < B.GetView(); });
			for (const auto& Path : Batch)
			{
				if (auto Result = CheckCancellation(); !Result) return Result;
				Declared.insert(Path);
				auto& Input = Inputs.at(Path);
				FCookPackageBuildInputs Node{.Package = Path};
				Node.bComplete = Input.bDependenciesComplete;
				Node.Inputs = std::move(Input.BuildInputs);
				Node.Inputs.push_back({ECookBuildDependencyKind::SourcePackage, Path.ToString(), DigestValue(Input.Projection.Digest.Source)});
				Node.Inputs.push_back({ECookBuildDependencyKind::OwnedBulk, Path.ToString(), DigestValue(Input.Projection.Digest.Bulk)});
				for (const auto& Reference : Input.Projection.Source.References)
				{
					const auto& Dependency = Reference.TargetPath.GetPackagePath();
					if (Reference.Kind == EAssetReferenceKind::SoftObject || Dependency == Path) continue;
					FPackagePath Final;
					if (auto Result = Resolve(Dependency, Final); !Result) return Result;
					// Keep aliases in the build graph so their actual bytes invalidate dependents.
					Node.Packages.push_back({Dependency, true});
				}

				for (auto& [Key, Declaration] : Input.Declarations)
				{
					auto Reject = [&](ECookInputError Error) -> FCookInputFailure {
						return {.Error = Error, .Package = Path, .Kind = Declaration.Kind, .Name = Declaration.LogicalName,
							.File = Declaration.FilePath, .Actual = Declaration.Value.size(), .Maximum = MaximumCookDependencyValueBytes,
							.Retained = RetainedBytes, .MaximumRetained = MaximumDiscoveryBytes};
					};
					if (Declaration.Kind == ECookBuildDependencyKind::DirectPackage
						|| Declaration.Kind == ECookBuildDependencyKind::TransitivePackage)
					{
						FPackagePath Dependency, Final;
						if (!Declaration.FilePath.empty() || !Declaration.Value.empty())
							return Fail(Reject(ECookInputError::PackageDeclaration));
						if (const auto Validated = FPackagePath::TryCreateWithDiagnostic(Declaration.LogicalName, Dependency); !Validated)
						{
							auto Cause = Reject(ECookInputError::PackageDeclaration);
							Cause.PathCause = std::make_shared<FObjectPathError>(Validated.error());
							return Fail(std::move(Cause));
						}
						if (auto Result = Resolve(Dependency, Final); !Result) return Result;
						if (Declaration.Kind == ECookBuildDependencyKind::TransitivePackage)
							Node.Packages.push_back({Dependency, true});
						else
						{
							const auto Resolution = Catalog.ResolvePackagePath(Dependency);
							for (const auto& Alias : Resolution.RedirectChain) Node.Packages.push_back({Alias, false});
							Node.Packages.push_back({Final, false});
						}
						continue;
					}
					if (Declaration.Kind == ECookBuildDependencyKind::ExternalFile)
					{
						if (!Declaration.Value.empty() || Declaration.FilePath.empty()) return Fail(Reject(ECookInputError::ExternalDeclaration));
						FXxHash128 Digest;
						uint64 Size;
						if (auto Result = ReadFile(Declaration.FilePath, Digest, Size); !Result) return Result;
						Node.Inputs.push_back({Declaration.Kind, Declaration.LogicalName, DigestValue(Digest)});
						continue;
					}
					else if (Declaration.Kind == ECookBuildDependencyKind::ConfigurationValue
						|| Declaration.Kind == ECookBuildDependencyKind::SchemaProducerVersion)
					{
						if (!Declaration.FilePath.empty() || Declaration.Value.size() > MaximumCookDependencyValueBytes)
							return Fail(Reject(ECookInputError::ValueDeclaration));
						Node.Inputs.push_back({Declaration.Kind, Declaration.LogicalName, std::move(Declaration.Value)});
					}
					else return Fail(Reject(ECookInputError::ReservedKind));
				}

				for (const auto& Dependency : Input.Projection.Source.BuildPackages)
				{
					// Authored metadata is a scheduling aid. A Cook declaration owns
					// direct/transitive semantics; metadata alone observes source/bulk.
					if (Input.Declarations.contains({ECookBuildDependencyKind::DirectPackage, Dependency.ToString()})
						|| Input.Declarations.contains({ECookBuildDependencyKind::TransitivePackage, Dependency.ToString()})) continue;
					FPackagePath Final;
					if (auto Result = Resolve(Dependency, Final); !Result) return Result;
					Node.Packages.push_back({Dependency, false});
				}
				Input.Declarations.clear();
				// Resolution may make distinct declarations share an observed participant.
				std::ranges::sort(Node.Packages, [](const auto& A, const auto& B) {
					return std::pair(A.Package.GetView(), !A.bTransitive) < std::pair(B.Package.GetView(), !B.bTransitive);
				});
				Node.Packages.erase(std::unique(Node.Packages.begin(), Node.Packages.end(), [](const auto& A, const auto& B) {
					return A.Package == B.Package;
				}), Node.Packages.end());
				Graph.push_back(std::move(Node));
			}
		}
		FCookBuildDependencyGraph Dependencies;
		if (const auto Initialized = Dependencies.Initialize(std::move(Graph)); !Initialized)
			return Fail(Initialized.ToInputResult());
		for (const auto& Path : RuntimePackages)
		{
			if (auto Result = CheckCancellation(); !Result) return Result;
			if (const auto Expanded = Dependencies.Expand(Path, Inputs.at(Path).Dependencies); !Expanded)
				return Fail(Expanded.ToInputResult());
			for (const auto& Record : Inputs.at(Path).Dependencies.Records)
			{
				if (Trace && Trace->Result.Selection == "not-evaluated" && !NeverCook.contains(Trace->Result.Package)
					&& (Record.Kind == ECookBuildDependencyKind::DirectPackage || Record.Kind == ECookBuildDependencyKind::TransitivePackage)
					&& Record.LogicalName == Trace->Result.Package.GetView())
					Trace->Exclude(Trace->Result.Package, Path, "build input only", "expanded build dependency");
				const uint64 Size = Record.LogicalName.size() + Record.Value.size() + 9;
				if (!TryRetainCookBytes(Size, RetainedBytes, MaximumDiscoveryBytes)) return Fail(FCookInputFailure{.Error = ECookInputError::DependencyStorage, .Package = Path, .Kind = Record.Kind, .Name = Record.LogicalName, .Actual = Size, .Retained = RetainedBytes, .MaximumRetained = MaximumDiscoveryBytes});
			}
		}
		if (auto Result = CheckCancellation(); !Result) return Result;
		return {};
	}
}

#endif
