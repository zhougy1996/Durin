#include "Materials/MaterialCookedProgram.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialRenderTypes.h"

#include "Serialization/Archive.h"
#include "MaterialCompilationOutputSerialization.h"

namespace Durin
{

	namespace
	{
		auto SerializeFieldName(FArchive& Ar, FMaterialFieldKey& Key) -> void
		{
			std::string Name;
			if (!Ar.IsLoading() && Key.GetName()) Name = *Key.GetName();
			SerializeBoundedString(Ar, Name, MaterialMaxParameterTextBytes);
			if (Ar.IsLoading()) Key = std::move(Name);
			if (!Key.GetName() || !Key.IsValid()) Ar.Fail(EArchiveFailureCode::InvalidData, "Invalid material parameter name.");
		}

		struct FEntryArchiveTransfer
		{
			FArchive& Ar;
			auto IsLoading() const -> bool { return Ar.IsLoading(); }
			auto Check(bool Condition) -> void { if (!Condition) Ar.Fail(EArchiveFailureCode::InvalidData, "Invalid typed material entry."); }
			template<class T> auto Value(T& V) -> void { Ar << V; }
			auto Value(FMaterialFieldKey& V) -> void { SerializeFieldName(Ar, V); }
			auto Value(FXxHash128& V) -> void { Ar << V.HashLow << V.HashHigh; }
			auto String(std::string& V, uint32 Limit) -> void { SerializeBoundedString(Ar, V, Limit); }
			template<class T, class F> auto Sequence(T& V, uint32 Limit, F&& Visit) -> void
			{ SerializeBoundedSequence(Ar, V, Limit, [&](FArchive&, auto& Item) { Visit(Item); }); }
		};
		constexpr uint32 MaterialCookedProgramMagic = 0x54414d44; // DMAT
		constexpr uint64 MaterialCookedProgramMaxStringBytes = 4096;
		constexpr uint64 MaterialCookedProgramMaxBindingsPerStage = 128;
		constexpr uint64 MaterialCookedProgramMaxPushRangesPerStage = 16;

		auto SerializeHash(FArchive& Ar, FXxHash128& Hash) -> void
		{
			Ar << Hash.HashLow << Hash.HashHigh;
		}

		auto SerializeStaticProperties(
			FArchive& Ar, FMaterialStaticProperties& Properties) -> void
		{
			FMaterialStaticProperties Shader = CanonicalizeMaterialShaderProperties(Properties);
			Ar << Shader.GeometryUsage << Shader.PassUsage << Shader.BlendMode << Shader.ShadingModel << Shader.OpacityMaskThreshold;
			Ar << Shader.RefractionMethod << Shader.RefractionDepthBias;
			if (Ar.IsLoading())
			{
				if (!ValidateMaterialStaticProperties(Shader)
					|| Shader != CanonicalizeMaterialShaderProperties(Shader))
				{
					Ar.Fail(EArchiveFailureCode::InvalidData, "Noncanonical cooked material shader properties.");
					return;
				}
				Properties = Shader;
			}
			Ar << Properties.bTwoSided << Properties.DepthWritePolicy;
		}

		auto SerializeDependency(
			FArchive& Ar, FMaterialCompilerDependency& Dependency) -> void
		{
			SerializeBoundedString(
				Ar, Dependency.VirtualPath, MaterialCookedProgramMaxStringBytes);
			SerializeHash(Ar, Dependency.ContentHash);
		}

		auto SerializeBinding(FArchive& Ar, FShaderResourceBinding& Binding)
			-> void
		{
			SerializeBoundedString(
				Ar, Binding.Name, MaterialCookedProgramMaxStringBytes);
			Ar << Binding.StageFlags << Binding.SetIndex << Binding.BindingIndex
				<< Binding.Type << Binding.ArraySize;
            Ar << Binding.ResourceShape << Binding.ConstantBufferSize;
            SerializeBoundedSequence(Ar, Binding.ConstantMembers, 2048, [&](FArchive& A, auto& M) {
                SerializeBoundedString(A, M.Name, 256); A << M.Offset << M.Size;
                if (M.Offset > Binding.ConstantBufferSize || M.Size > Binding.ConstantBufferSize - M.Offset)
                    A.Fail(EArchiveFailureCode::InvalidData, "Invalid constant member allocation");
            });
		}

		auto SerializePushRange(FArchive& Ar, FPushConstantRange& Range) -> void
		{
			Ar << Range.StageFlags << Range.Offset << Range.Size;
		}

		auto SerializeShader(FArchive& Ar, FShaderCode& Shader) -> void
		{
			Ar << Shader.Target.Platform << Shader.Target.Backend
				<< Shader.Target.IntermediateFormat << Shader.Target.OutputFormat
				<< Shader.Target.SettingsDigest.HashLow << Shader.Target.SettingsDigest.HashHigh
				<< Shader.CodeFormat;
			Ar << Shader.Frequency;
			for (uint32& Axis : Shader.ComputeThreadGroupSize) Ar << Axis;
			SerializeBoundedString(
				Ar, Shader.SourceEntryPoint, MaterialCookedProgramMaxStringBytes);
			SerializeBoundedString(
				Ar, Shader.BinaryEntryPoint, MaterialCookedProgramMaxStringBytes);
			SerializeBoundedString(
				Ar, Shader.DebugName, MaterialCookedProgramMaxStringBytes);
			FByteBuffer Code = Ar.IsSaving() && !Shader.Code.IsEmpty() ? FByteBuffer(Shader.Code.begin(), Shader.Code.end()) : FByteBuffer{};
			SerializeByteBuffer(Ar, Code, MaterialCookedProgramMaxPayloadBytes);
			SerializeHash(Ar, Shader.CodeHash);
			SerializeBoundedSequence(
				Ar, Shader.Reflection.ResourceBindings,
				MaterialCookedProgramMaxBindingsPerStage,
				[](FArchive& Inner, FShaderResourceBinding& Binding) {
					SerializeBinding(Inner, Binding);
				});
			SerializeBoundedSequence(
				Ar, Shader.Reflection.PushConstantRanges,
				MaterialCookedProgramMaxPushRangesPerStage,
				[](FArchive& Inner, FPushConstantRange& Range) {
					SerializePushRange(Inner, Range);
				});
			Ar << Shader.PlatformDataVersion;
			FByteBuffer Metadata = Ar.IsSaving() ? FByteBuffer(Shader.PlatformData.begin(), Shader.PlatformData.end()) : FByteBuffer{};
			SerializeByteBuffer(Ar, Metadata, 4096);
			FXxHash128 Identity{};
			if (Ar.IsSaving())
			{
				const auto IdentityValue = ShaderFormat::ComputeShaderIdentity(Shader);
				if (!ShaderFormat::ValidateShaderCode(Shader)) { Ar.Fail(EArchiveFailureCode::InvalidData, "Invalid target shader artifact."); return; }
				Identity = IdentityValue;
			}
			SerializeHash(Ar, Identity);
			if (Ar.IsLoading() && !Ar.IsError())
			{
				Shader.PlatformData = FSharedByteBuffer::Take(std::move(Metadata));
				Shader.Code = FSharedByteBuffer::Take(std::move(Code));
				const auto IdentityValue = ShaderFormat::ComputeShaderIdentity(Shader);
				if (!ShaderFormat::ValidateShaderCode(Shader) || IdentityValue != Identity) Ar.Fail(EArchiveFailureCode::InvalidData, "Target shader artifact mismatch; recook required.");
			}
		}

		auto SerializeLayout(FArchive& Ar, FMaterialRenderLayout& Layout, bool bCollection = false) -> void
		{
			Ar << Layout.Identity.Version << Layout.Identity.Id << Layout.UniformPayloadSize
				<< Layout.UniformFieldCount << Layout.ResourceFieldCount;
			SerializeBoundedSequence(Ar, Layout.Fields, MaterialRenderMaxFieldCount,
				[bCollection](FArchive& Inner, FMaterialRenderField& Field) {
					if (bCollection)
					{
						auto Id = Field.ParameterId.GetCollectionMemberId();
						Inner << Id;
						if (Inner.IsLoading()) Field.ParameterId = Id;
					}
					else SerializeFieldName(Inner, Field.ParameterId);
					Inner << Field.Storage << Field.Type
						<< Field.CompactIndex << Field.Offset << Field.Size;
				});
		}

		auto SerializeCollectionLayout(FArchive& Ar,
			FMaterialParameterCollectionLayout& Collection) -> void
		{
			SerializeBoundedString(Ar, Collection.AssetPath,
				MaterialCookedProgramMaxStringBytes);
			Ar << Collection.CollectionId << Collection.SchemaVersion;
			SerializeLayout(Ar, Collection.UniformLayout, true);
			SerializeByteBuffer(Ar, Collection.DefaultPayload,
				MaterialRenderMaxUniformPayloadBytes);
		}

		auto SerializeProgramConfiguration(FArchive& Ar,
			FMaterialProgram& Program) -> void
		{
			Ar << Program.Quality << Program.FeatureLevel;
			SerializeBoundedSequence(Ar, Program.StaticBools,
				MaterialMaxStaticBoolDeclarations,
				[](FArchive& Inner, FMaterialCompilerEnvironment::FStaticBoolValue& Value) {
					Inner << Value.DeclarationId << Value.Value;
				});
		}

		auto SerializeRequirements(FArchive& Ar,
			FMaterialProgramRequirements& Requirements) -> void
		{
			Ar << Requirements.bMaterialView << Requirements.bMaterialPrimitive
				<< Requirements.bCameraPosition << Requirements.bViewport
				<< Requirements.bViewTransforms << Requirements.bObjectTransforms
				<< Requirements.bBoundsCenter << Requirements.bTangentFrame
				<< Requirements.bVertexNormal;
		}

		auto SerializePayload(
			FArchive& Ar,
			FMaterialProgram& Program,
			FMaterialShaderMap& Artifact,
			FMaterialStaticProperties& StaticProperties,
			ECookTargetPlatform& TargetPlatform,
			ECookTargetProfile& TargetProfile) -> void
		{
			uint32 Magic = MaterialCookedProgramMagic;
			uint32 SchemaVersion = MaterialCookedProgramPayloadSchemaVersion;
			Ar << Magic << SchemaVersion << Artifact.PassContractVersion << TargetPlatform << TargetProfile;
			if (Ar.IsLoading() && !Ar.IsError()
				&& (Magic != MaterialCookedProgramMagic
					|| SchemaVersion != MaterialCookedProgramPayloadSchemaVersion
					|| Artifact.PassContractVersion
						!= CurrentMaterialPassContractVersion))
			{
				Ar.Fail(EArchiveFailureCode::UnsupportedVersion,
					"Material cooked program versions are incompatible.");
				return;
			}

			FEntryArchiveTransfer Entries{Ar};
			MaterialBuildPrivate::TransferMaterialEntrySet(Entries, Artifact.RequiredEntries);
			MaterialBuildPrivate::TransferMaterialCompilationEntries(Entries, Artifact);

			SerializeHash(Ar, Artifact.ShaderMapId.Digest);
			SerializeBoundedString(
				Ar, Artifact.CompilerIdentity, MaterialCookedProgramMaxStringBytes);
			SerializeBoundedString(
				Ar, Artifact.Target, MaterialCookedProgramMaxStringBytes);
			SerializeStaticProperties(Ar, StaticProperties);
			Artifact.StaticProperties = CanonicalizeMaterialShaderProperties(StaticProperties);
			SerializeProgramConfiguration(Ar, Program);
			SerializeLayout(Ar, Artifact.Layout);
			SerializeRequirements(Ar, Artifact.Requirements);
			SerializeBoundedSequence(
				Ar, Artifact.ActiveParameters, MaterialProgramMaxReferencedParameterCount,
				[](FArchive& Inner, FMaterialCompilerParameterDeclaration& Parameter) {
					SerializeFieldName(Inner, Parameter.Id);
					Inner << Parameter.Type << Parameter.TextureDimension;
				});
			SerializeBoundedSequence(Ar, Program.ActiveCollections,
				MaterialParameterCollectionMaxPerMaterial,
				[](FArchive& Inner, FMaterialParameterCollectionLayout& Collection) {
					SerializeCollectionLayout(Inner, Collection);
				});
			SerializeBoundedSequence(
				Ar, Artifact.Dependencies, 64,
				[](FArchive& Inner, FMaterialCompilerDependency& Dependency) {
					SerializeDependency(Inner, Dependency);
				});
			SerializeBoundedSequence(
				Ar, Artifact.CompiledShaders, MaterialProgramMaxShaderEntries,
				[](FArchive& Inner, FShaderCode& Shader) {
					SerializeShader(Inner, Shader);
				});
			if (Ar.IsLoading() && Artifact.Entries.size() == Artifact.CompiledShaders.size())
				for (size_t Index = 0; Index < Artifact.Entries.size(); ++Index)
					Artifact.CompiledShaders[Index].ShaderType = Artifact.Entries[Index].Shader.ShaderType;
		}

		auto ValidateDecodedProgram(
			const FMaterialProgram& Program,
			const FMaterialStaticProperties& StaticProperties,
			ECookTargetPlatform TargetPlatform,
			bool bRequireTarget) -> std::expected<void, std::string>
		{
			const bool bMetal = TargetPlatform == ECookTargetPlatform::MacOS;
			const FShaderTargetIdentity ExpectedTarget = bMetal
				? MetalLibraryShaderTarget : VulkanShaderTarget;
			const std::string_view ExpectedName = bMetal
				? "metal-library-1" : "vulkan-spirv-1.5";
			if (!Program.GetShaderMap().ShaderMapId.IsValid() || Program.GetShaderMap().CompilerIdentity.empty()
				|| Program.GetShaderMap().Target.empty()
				|| Program.GetShaderMap().PassContractVersion
					!= CurrentMaterialPassContractVersion)
				return std::unexpected("Material cooked program identity or environment is invalid.");
			if (!IsSupportedMaterialQualityLevel(Program.Quality)
				|| !IsSupportedMaterialFeatureLevel(Program.FeatureLevel)
				|| Program.StaticBools.size() > MaterialMaxStaticBoolDeclarations
				|| !std::ranges::is_sorted(Program.StaticBools, {},
					&FMaterialCompilerEnvironment::FStaticBoolValue::DeclarationId))
				return std::unexpected("Material cooked program identity or environment is invalid.");
			for (size_t Index = 0; Index < Program.StaticBools.size(); ++Index)
				if (!Program.StaticBools[Index].DeclarationId.IsValid()
					|| (Index && Program.StaticBools[Index - 1].DeclarationId
						== Program.StaticBools[Index].DeclarationId))
					return std::unexpected("Material cooked program identity or environment is invalid.");
			if (bRequireTarget && Program.GetShaderMap().Target != ExpectedName)
				return std::unexpected("Material cooked program target is incompatible; recook for this runtime.");
			// Producer identity is provenance. Target, pass ABI, layouts and code hashes
			// determine compatibility even when an editor compiler is available.
			if (const auto Validation = ValidateMaterialStaticProperties(StaticProperties); !Validation) return std::unexpected(Validation.error());
			if (Program.GetShaderMap().ActiveParameters.size() > MaterialProgramMaxReferencedParameterCount)
				return std::unexpected("Material active parameter count exceeds its limit.");
			FMaterialFieldKey PreviousId;
			for (const auto& Parameter : Program.GetShaderMap().ActiveParameters)
			{

				if (!Parameter.Id.IsValid()
					|| (PreviousId.IsValid() && !(PreviousId < Parameter.Id)))
					return std::unexpected("Material active parameter contract is invalid.");
				PreviousId = Parameter.Id;
			}
			FGuid PreviousCollection;
			for (const auto& Collection : Program.ActiveCollections)
			{
				FSoftObjectPath AssetPath;
				if ((!Collection.AssetPath.empty()
						&& (!FSoftObjectPath::TryCreate(Collection.AssetPath, AssetPath)
							|| !AssetPath.IsTopLevelAsset()))
					|| !Collection.CollectionId.IsValid()
					|| (PreviousCollection.IsValid()
						&& !(PreviousCollection < Collection.CollectionId))
					|| Collection.SchemaVersion
						!= CurrentMaterialParameterCollectionSchemaVersion
					|| !ValidateCompiledMaterialLayout(Collection.UniformLayout)
					|| Collection.DefaultPayload.size()
						!= Collection.UniformLayout.UniformPayloadSize)
					return std::unexpected("Material active parameter contract is invalid.");
				PreviousCollection = Collection.CollectionId;
			}
			for (const FShaderCode& Shader : Program.GetShaderMap().CompiledShaders)
			{
				if (Shader.BinaryEntryPoint.empty()
					|| !ShaderFormat::ValidateCodeHash(Shader.Code, Shader.CodeHash))
					return std::unexpected("Material cooked shader code hash is invalid.");
				if (Shader.Target != ExpectedTarget
					|| Shader.CodeFormat != ExpectedTarget.OutputFormat)
					return std::unexpected("Material cooked program target is incompatible; recook for this runtime.");
				if (!ShaderFormat::ValidateShaderCode(Shader))
					return std::unexpected("Material cooked program target is incompatible; recook for this runtime.");
			}
			const auto Contract = ValidateMaterialProgram(Program);
			if (!Contract) return std::unexpected(std::format("{}{} [index {}]", GetMaterialLayoutErrorText(Contract.Error),
				Contract.ParameterId.IsValid() ? std::format(" [parameter {}]", Contract.ParameterId.ToString()) : "", Contract.FieldIndex));
			return {};
		}
	}

	namespace
	{
		auto EncodeMaterialCookedProgram(
		const FMaterialProgram& Program,
		const FMaterialStaticProperties& StaticProperties,
		ECookTargetPlatform TargetPlatform,
		ECookTargetProfile TargetProfile,
		FByteBuffer& OutBytes) -> std::expected<void, std::string>
	{
		OutBytes.clear();
		if ((TargetPlatform != ECookTargetPlatform::Win64
				&& TargetPlatform != ECookTargetPlatform::MacOS)
			|| TargetProfile != ECookTargetProfile::Game)
			return std::unexpected("Material cooked program target is unsupported.");
		if (!Program.HasShaderMap()) return std::unexpected("Material cooked program is unavailable.");
		if (const auto Validation = ValidateDecodedProgram(
				Program, StaticProperties, TargetPlatform, false); !Validation) return Validation;
		FMaterialProgram Copy = Program;
		FMaterialShaderMap Artifact = Program.GetShaderMap();
		FMaterialStaticProperties PropertyCopy = StaticProperties;
		FCanonicalMemoryWriter Ar(OutBytes, EArchivePurpose::CookedPayload);
		SerializePayload(
			Ar, Copy, Artifact, PropertyCopy, TargetPlatform, TargetProfile);
		if (Ar.IsError())
		{
			const auto Error = std::format("{} [archive path {}] [archive code {}]", Ar.GetFailure()->Message, Ar.GetFailure()->Path, static_cast<uint8>(Ar.GetFailure()->Code));
			OutBytes.clear();
			return std::unexpected(Error);
		}
		if (!Ar.IsError())
		{
			auto Checksum = FXxHash128::HashBuffer(OutBytes);
			SerializeHash(Ar, Checksum);
		}
		if (Ar.IsError() || OutBytes.size() > MaterialCookedProgramMaxPayloadBytes)
		{
			OutBytes.clear();
			return std::unexpected("Material cooked program exceeds its payload byte limit.");
		}
		return {};
	}

		auto DecodeMaterialCookedProgram(
		FByteView Bytes,
		ECookTargetPlatform ExpectedPlatform,
		ECookTargetProfile ExpectedProfile,
		FMaterialStaticProperties& OutStaticProperties,
		std::shared_ptr<const FMaterialProgram>& OutProgram) -> std::expected<void, std::string>
	{
		if (Bytes.size() < 24 || Bytes.size() > MaterialCookedProgramMaxPayloadBytes)
			return std::unexpected("Material cooked program byte extent is invalid.");
		FCanonicalMemoryReader Header(Bytes.first(8), EArchivePurpose::CookedPayload);
		uint32 Magic = 0, Version = 0;
		Header << Magic << Version;
		if (Header.IsError() || Magic != MaterialCookedProgramMagic || Version != MaterialCookedProgramPayloadSchemaVersion)
			return std::unexpected("Material cooked program format is incompatible; recook from authored assets.");
		const FByteView Payload = Bytes.first(Bytes.size() - 16);
		FCanonicalMemoryReader ChecksumReader(Bytes.last(16), EArchivePurpose::CookedPayload);
		FXxHash128 StoredChecksum;
		SerializeHash(ChecksumReader, StoredChecksum);
		if (ChecksumReader.IsError() || StoredChecksum != FXxHash128::HashBuffer(Payload))
			return std::unexpected("Material cooked program checksum is invalid.");
		FMaterialProgram Candidate;
		auto Artifact = std::make_shared<FMaterialShaderMap>();
		Candidate.ShaderMap = Artifact;
		FMaterialStaticProperties CandidateProperties;
		ECookTargetPlatform Platform = ECookTargetPlatform::Invalid;
		ECookTargetProfile Profile = ECookTargetProfile::Invalid;
		FCanonicalMemoryReader Ar(Payload, EArchivePurpose::CookedPayload);
		SerializePayload(Ar, Candidate, *Artifact, CandidateProperties, Platform, Profile);
		if (Ar.IsError() || !RequireArchiveEnd(Ar))
		{
			return std::unexpected(std::format("{} [archive path {}] [archive code {}]", Ar.GetFailure()->Message, Ar.GetFailure()->Path, static_cast<uint8>(Ar.GetFailure()->Code)));
		}
		if (Platform != ExpectedPlatform || Profile != ExpectedProfile)
			return std::unexpected("Material cooked program target is incompatible; recook for this runtime.");
		Artifact->SetCollectionLayouts(Candidate.ActiveCollections);
		if (const auto Validation = ValidateDecodedProgram(
				Candidate, CandidateProperties, Platform, true); !Validation) return Validation;
		OutStaticProperties = CandidateProperties;
		OutProgram = std::make_shared<const FMaterialProgram>(
			std::move(Candidate));
		return {};
	}
	}

	namespace
	{
		constexpr uint32 MaterialCookedProgramFamilyMagic = 0x464d4444; // DDMF

		struct FCookedConfigurationRecord
		{
			EMaterialQualityLevel Quality = EMaterialQualityLevel::High;
			ERHIFeatureLevel FeatureLevel = ERHIFeatureLevel::SM5;
			std::vector<FMaterialCompilerEnvironment::FStaticBoolValue> StaticBools;
			uint32 ArtifactIndex = 0;
		};

		auto SerializeConfigurationRecord(FArchive& Ar,
			FCookedConfigurationRecord& Record) -> void
		{
			Ar << Record.Quality << Record.FeatureLevel;
			SerializeBoundedSequence(Ar, Record.StaticBools,
				MaterialMaxStaticBoolDeclarations,
				[](FArchive& Inner,
					FMaterialCompilerEnvironment::FStaticBoolValue& Value) {
					Inner << Value.DeclarationId << Value.Value;
				});
			Ar << Record.ArtifactIndex;
		}

		auto IsValidConfiguration(const FCookedConfigurationRecord& Record) -> bool
		{
			if (!IsSupportedMaterialQualityLevel(Record.Quality)
				|| !IsSupportedMaterialFeatureLevel(Record.FeatureLevel)
				|| !std::ranges::is_sorted(Record.StaticBools, {},
					&FMaterialCompilerEnvironment::FStaticBoolValue::DeclarationId)) return false;
			for (size_t Index = 0; Index < Record.StaticBools.size(); ++Index)
				if (!Record.StaticBools[Index].DeclarationId.IsValid()
					|| (Index && Record.StaticBools[Index - 1].DeclarationId
						== Record.StaticBools[Index].DeclarationId)) return false;
			return true;
		}
	}

	auto EncodeMaterialCookedProgramFamily(
		std::span<const FMaterialProgram* const> Programs,
		const FMaterialStaticProperties& StaticProperties,
		ECookTargetPlatform TargetPlatform,
		ECookTargetProfile TargetProfile,
		FByteBuffer& OutBytes) -> std::expected<void, std::string>
	{
		OutBytes.clear();
		if (Programs.empty() || Programs.size() > MaterialCookedProgramMaxConfigurations)
			return std::unexpected("Material cooked program is unavailable.");
		std::vector<FCookedConfigurationRecord> Configurations;
		std::vector<FByteBuffer> Artifacts;
		std::vector<FMaterialProgramIdentity> ArtifactIdentities;
		for (const auto* Program : Programs)
		{
			if (!Program) return std::unexpected("Material cooked program is unavailable.");
			FCookedConfigurationRecord Configuration{
				.Quality = Program->Quality,
				.FeatureLevel = Program->FeatureLevel,
				.StaticBools = Program->StaticBools};
			if (!IsValidConfiguration(Configuration))
				return std::unexpected("Material cooked program identity or environment is invalid.");
			if (std::ranges::any_of(Configurations, [&](const auto& Existing) {
				return Existing.Quality == Configuration.Quality
					&& Existing.FeatureLevel == Configuration.FeatureLevel
					&& Existing.StaticBools == Configuration.StaticBools;
			})) return std::unexpected("Material cooked program identity or environment is invalid.");
			const auto Existing = std::ranges::find(ArtifactIdentities, Program->GetShaderMap().ShaderMapId);
			if (Existing == ArtifactIdentities.end())
			{
				FByteBuffer Artifact;
				if (auto Encoded = EncodeMaterialCookedProgram(*Program, StaticProperties,
					TargetPlatform, TargetProfile, Artifact); !Encoded) return Encoded;
				Configuration.ArtifactIndex = static_cast<uint32>(Artifacts.size());
				ArtifactIdentities.push_back(Program->GetShaderMap().ShaderMapId);
				Artifacts.push_back(std::move(Artifact));
			}
			else Configuration.ArtifactIndex = static_cast<uint32>(Existing - ArtifactIdentities.begin());
			Configurations.push_back(std::move(Configuration));
		}
		std::ranges::sort(Configurations, [](const auto& Left, const auto& Right) {
			if (Left.Quality != Right.Quality) return Left.Quality < Right.Quality;
			if (Left.FeatureLevel != Right.FeatureLevel) return Left.FeatureLevel < Right.FeatureLevel;
			return Left.StaticBools < Right.StaticBools;
		});
		FCanonicalMemoryWriter Ar(OutBytes, EArchivePurpose::CookedPayload);
		uint32 Magic = MaterialCookedProgramFamilyMagic;
		uint32 Version = MaterialCookedProgramPayloadSchemaVersion;
		Ar << Magic << Version << TargetPlatform << TargetProfile;
		SerializeBoundedSequence(Ar, Configurations,
			MaterialCookedProgramMaxConfigurations, SerializeConfigurationRecord);
		SerializeBoundedSequence(Ar, Artifacts,
			MaterialCookedProgramMaxConfigurations,
			[](FArchive& Inner, FByteBuffer& Artifact) {
				SerializeByteBuffer(Inner, Artifact, MaterialCookedProgramMaxPayloadBytes);
			});
		if (!Ar.IsError())
		{
			auto Checksum = FXxHash128::HashBuffer(OutBytes);
			SerializeHash(Ar, Checksum);
		}
		if (Ar.IsError() || OutBytes.size() > MaterialCookedProgramMaxPayloadBytes)
		{
			OutBytes.clear();
			return std::unexpected("Material cooked program exceeds its payload byte limit.");
		}
		return {};
	}

	auto DecodeMaterialCookedProgramFamily(
		FByteView Bytes,
		ECookTargetPlatform ExpectedPlatform,
		ECookTargetProfile ExpectedProfile,
		EMaterialQualityLevel Quality,
		ERHIFeatureLevel FeatureLevel,
		std::span<const FMaterialCompilerEnvironment::FStaticBoolValue> StaticBools,
		FMaterialStaticProperties& OutStaticProperties,
		std::shared_ptr<const FMaterialProgram>& OutProgram) -> std::expected<void, std::string>
	{
		if (Bytes.size() < 32 || Bytes.size() > MaterialCookedProgramMaxPayloadBytes)
			return std::unexpected("Material cooked program byte extent is invalid.");
		const FByteView Payload = Bytes.first(Bytes.size() - 16);
		FCanonicalMemoryReader ChecksumReader(Bytes.last(16), EArchivePurpose::CookedPayload);
		FXxHash128 StoredChecksum;
		SerializeHash(ChecksumReader, StoredChecksum);
		if (ChecksumReader.IsError() || StoredChecksum != FXxHash128::HashBuffer(Payload))
			return std::unexpected("Material cooked program checksum is invalid.");
		uint32 Magic = 0, Version = 0;
		ECookTargetPlatform Platform = ECookTargetPlatform::Invalid;
		ECookTargetProfile Profile = ECookTargetProfile::Invalid;
		std::vector<FCookedConfigurationRecord> Configurations;
		std::vector<FByteBuffer> Artifacts;
		FCanonicalMemoryReader Ar(Payload, EArchivePurpose::CookedPayload);
		Ar << Magic << Version << Platform << Profile;
		if (Magic != MaterialCookedProgramFamilyMagic
			|| Version != MaterialCookedProgramPayloadSchemaVersion)
			return std::unexpected("Material cooked program format is incompatible; recook from authored assets.");
		SerializeBoundedSequence(Ar, Configurations,
			MaterialCookedProgramMaxConfigurations, SerializeConfigurationRecord);
		SerializeBoundedSequence(Ar, Artifacts,
			MaterialCookedProgramMaxConfigurations,
			[](FArchive& Inner, FByteBuffer& Artifact) {
				SerializeByteBuffer(Inner, Artifact, MaterialCookedProgramMaxPayloadBytes);
			});
		if (Ar.IsError() || !RequireArchiveEnd(Ar))
			return std::unexpected(std::format("{} [archive path {}] [archive code {}]", Ar.GetFailure()->Message, Ar.GetFailure()->Path, static_cast<uint8>(Ar.GetFailure()->Code)));
		if (Platform != ExpectedPlatform || Profile != ExpectedProfile)
			return std::unexpected("Material cooked program target is incompatible; recook for this runtime.");
		if (Configurations.empty() || Artifacts.empty())
			return std::unexpected("Material cooked program is unavailable.");
		std::vector<std::shared_ptr<const FMaterialProgram>> DecodedArtifacts;
		DecodedArtifacts.reserve(Artifacts.size());
		std::optional<FMaterialStaticProperties> CommonProperties;
		for (const auto& Artifact : Artifacts)
		{
			FMaterialStaticProperties Properties;
			std::shared_ptr<const FMaterialProgram> Program;
			if (auto Decoded = DecodeMaterialCookedProgram(Artifact, ExpectedPlatform,
				ExpectedProfile, Properties, Program); !Decoded) return Decoded;
			if (CommonProperties && *CommonProperties != Properties)
				return std::unexpected("payload static properties do not match package metadata.");
			CommonProperties = Properties;
			DecodedArtifacts.push_back(std::move(Program));
		}
		const FCookedConfigurationRecord* Selected = nullptr;
		for (const auto& Configuration : Configurations)
		{
			if (!IsValidConfiguration(Configuration)
				|| Configuration.ArtifactIndex >= DecodedArtifacts.size())
				return std::unexpected("Material cooked program identity or environment is invalid.");
			if (Configuration.Quality == Quality
				&& Configuration.FeatureLevel == FeatureLevel
				&& (StaticBools.empty()
					|| std::ranges::equal(Configuration.StaticBools, StaticBools)))
			{
				if (Selected && StaticBools.empty()
					&& Selected->StaticBools != Configuration.StaticBools)
					return std::unexpected("Material cooked program identity or environment is invalid.");
				Selected = &Configuration;
			}
		}
		if (!Selected) return std::unexpected("The exact cooked material quality, feature, and static configuration is missing.");
		auto Configured = std::make_shared<FMaterialProgram>(
			*DecodedArtifacts[Selected->ArtifactIndex]);
		Configured->Quality = Quality;
		Configured->FeatureLevel = FeatureLevel;
		Configured->StaticBools = Selected->StaticBools;
		OutStaticProperties = *CommonProperties;
		OutProgram = std::move(Configured);
		return {};
	}
}
