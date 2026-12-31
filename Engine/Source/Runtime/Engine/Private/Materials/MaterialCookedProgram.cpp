#include "MaterialCookedProgram.h"
#include "Materials/MaterialShared.h"
#include "DObject/Archive.h"
#include "MaterialPreshaderSerialization.h"
#if DURIN_WITH_EDITOR
#include "Asset/CookedPreparation.h"
#include "Asset/Cook.h"
#include "MaterialShaderMapInputs.h"
#endif
#include "Misc/TargetIdentity.h"
#include "MaterialShaderSelection.h"
#include "Serialization/MemoryArchive.h"
#include "MaterialPreshaderValidation.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"
#include "Shader/MaterialShader.h"
#include "ShaderCore.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/Shader.h"
#include "Shader/ShaderCookedLibrary.h"
#include "Shader/ShaderData.h"
#include "Materials/MaterialRenderTypes.h"

#include "Serialization/Archive.h"

namespace Durin
{

	auto DMaterialInterface::SerializeCooked(FStructuredArchive::FRecord& Record) -> void
	{
		auto& Ar = Record.GetArchive();
		Super::SerializeCooked(Record);
		if (Ar.IsError() || IsDynamicInstance()) return;
		if (!ParseTargetPlatform(Ar.GetTarget().Platform) || Ar.GetTarget().Profile != "Game")
		{
			Ar.Fail(EArchiveFailureCode::UnsupportedTarget, "Material cooked program target is unsupported.");
			return;
		}
		FBulkData* Data = &CookedProgramData;
		if (Ar.IsSaving())
		{
#if DURIN_WITH_EDITOR
			auto* Prepared = FCookedPlatformData::Find(*this, Ar.GetTarget());
			if (!Prepared)
			{
				Ar.Fail(EArchiveFailureCode::InvalidData, "Material serialization requires current prepared Cook data.");
				return;
			}
			if (Prepared->RegisterCookedReferences)
			{
				if (auto Result = Prepared->RegisterCookedReferences(Prepared->Package); !Result)
				{
					Ar.Fail(EArchiveFailureCode::InvalidData, Result.error());
					return;
				}
			}
			Data = &Prepared->Primary;
#else
			Ar.Fail(EArchiveFailureCode::UnsupportedTarget, "Cooked material packages are read-only in Game.");
			return;
#endif
		}
		SerializeBulkField(Record, {FName("Durin::DMaterialInterface"),
			FName("ProgramData"), FPropertyTypeName::TryIntern(Durin::EPropertyTypeKind::BulkData)}, *Data, {.Alignment = EditorBulkDataExternalAlignment,
			.StoragePolicy = EArchiveBulkDataStoragePolicy::AllowExternal});
	}

	using MaterialCookedPrivate::SerializeRecord;
	using MaterialCookedPrivate::SerializeValues;

	namespace
	{
		template<class T, class F>
		auto SerializeRecords(FArchive& Ar, T& Records, uint64 Limit, F Visit) -> void
		{
			if constexpr (std::is_const_v<T>)
			{
				uint64 Count = Records.size();
				if (Count > Limit)
				{
					Ar.Fail(EArchiveFailureCode::LimitExceeded, "Oversized cooked material sequence.");
					return;
				}
				Ar << Count;
				for (const auto& Record : Records)
				{
					if (Ar.IsError()) return;
					SerializeRecord(Ar, Record, Visit);
				}
			}
			else SerializeBoundedSequence(Ar, Records, Limit, Visit);
		}

		auto SerializeFieldName(FArchive& Ar, FMaterialFieldKey& Key) -> void
		{
			std::string Name;
			if (!Ar.IsLoading() && Key.GetName()) Name = *Key.GetName();
			SerializeBoundedString(Ar, Name, MaterialMaxParameterTextBytes);
			if (Ar.IsLoading()) Key = std::move(Name);
			if (!Key.GetName() || !Key.IsValid()) Ar.Fail(EArchiveFailureCode::InvalidData, "Invalid material parameter name.");
		}

		constexpr uint64 MaterialCookedProgramMaxPayloadBytes = 64ull << 20;
		constexpr uint32 MaterialCookedProgramMagic = 0x4d534d44; // DMSM
		constexpr uint64 MaterialCookedProgramMaxStringBytes = 4096;

		auto SerializeHash(FArchive& Ar, FXxHash128& Hash) -> void
		{
			Ar << Hash.HashLow << Hash.HashHigh;
		}

		auto SerializeStaticProperties(FArchive& Ar, FMaterialStaticProperties& Properties) -> void
		{
			Ar << Properties.GeometryUsage << Properties.PassUsage << Properties.BlendMode << Properties.ShadingModel
				<< Properties.OpacityMaskThreshold << Properties.RefractionMethod << Properties.RefractionDepthBias
				<< Properties.bTwoSided << Properties.bBlendableOutputAlpha << Properties.DepthWritePolicy;
		}

		auto SerializeCollectionLayout(FArchive& Ar,
			FMaterialParameterCollectionLayout& Collection) -> void
		{
			SerializeBoundedString(Ar, Collection.AssetPath,
				MaterialCookedProgramMaxStringBytes);
			Ar << Collection.CollectionId << Collection.SchemaVersion;
			auto& Layout = Collection.UniformLayout;
			Ar << Layout.Identity.Version << Layout.Identity.Id << Layout.UniformPayloadSize;
			SerializeBoundedSequence(Ar, Layout.Fields, MaterialMaxParameterDefinitionCount,
				[](FArchive& Inner, FMaterialCollectionField& Field) {
					Inner << Field.ParameterId << Field.Type << Field.CompactIndex << Field.Offset << Field.Size;
				});
			SerializeByteBuffer(Ar, Collection.DefaultPayload,
				MaterialRenderMaxUniformPayloadBytes);
		}

		auto SerializeUniforms(FArchive& Ar, auto& Uniforms) -> void
		{
			auto& Layout = Uniforms.Layout;
			SerializeValues(Ar, Layout.Identity.Version, Layout.Identity.Id, Layout.UniformPayloadSize);
			SerializeRecords(Ar, Layout.Resources, MaterialRenderMaxResourceCount,
				[](FArchive& Field, auto& Dimension) { Field << Dimension; });
			SerializeRecords(Ar, Uniforms.NumericParameters, MaterialMaxParameterDefinitionCount,
				[](FArchive& Field, auto& Parameter) {
					SerializeFieldName(Field, Parameter.Id);
					Field << Parameter.Type;
				});
			SerializeRecords(Ar, Uniforms.TextureParameters, MaterialRenderMaxResourceCount,
				[](FArchive& Field, auto& Parameter) {
					SerializeFieldName(Field, Parameter.Id);
					Field << Parameter.ResourceIndex;
				});
			MaterialCookedPrivate::SerializePreshader(Ar, Uniforms.Preshader);
		}
	}

	auto FMaterialCookedMapCodec::SerializeMaterial(FArchive& Ar, auto& Map, auto& Collections) -> void
	{
		constexpr bool Saving = std::is_const_v<std::remove_reference_t<decltype(Map)>>;
		check(Ar.IsSaving() == Saving);
		auto& Output = Map.CompilationOutput;
		SerializeRecord(Ar, Map.ShaderMapId.Digest, SerializeHash);
		uint32 PassVersion = MaterialPassContractVersion;
		Ar << PassVersion;
		if (PassVersion != MaterialPassContractVersion)
		{
			Ar.Fail(EArchiveFailureCode::InvalidData, "Incompatible material pass contract.");
			return;
		}
		SerializeRecord(Ar, Output.StaticProperties, SerializeStaticProperties);
		SerializeValues(Ar, Output.Domain, Output.bModifiesMeshPosition);
		SerializeRecords(Ar, Output.SceneTextures, 2 * std::size(MaterialSceneTextures),
			[](FArchive& Field, FMaterialSceneTextureRequirement& Read) { Field << Read.InputId << Read.Filter; });
		FUniformExpressionData Decoded;
		if constexpr (Saving)
			SerializeUniforms(Ar, Map.GetUniformExpressionSet());
		else SerializeUniforms(Ar, Decoded);
		SerializeRecords(Ar, Collections, MaterialParameterCollectionMaxPerMaterial, SerializeCollectionLayout);
		if constexpr (!Saving)
		{
			if (Ar.IsError()) return;
			const auto Limits = GetMaterialResourceLimits(GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr);
			auto Program = FUniformProgramAdmission::Admit(std::move(Decoded), Limits);
			if (!Program)
			{
				Ar.Fail(EArchiveFailureCode::InvalidData, "Invalid cooked material uniform program.");
				return;
			}
			Map.UniformProgram = std::move(*Program);
			Output.CollectionLayouts = BuildCollectionSchemas(Collections);
		}
	}

#if DURIN_WITH_EDITOR
	auto FMaterialCookedMapCodec::Encode(const DMaterialInterface& Owner,
		std::span<const std::shared_ptr<FMaterialResource>> Resources, ECookTargetPlatform Platform,
		std::span<FShaderMapResourceCode> Codes, FByteBuffer& Bytes) -> std::expected<void, std::string>
	{
		if (Resources.size() != MaterialCookedConfigurations.size() || Codes.size() != Resources.size())
			return std::unexpected("Incomplete cooked material configuration set.");
		FMemoryWriter Ar(Bytes, EArchivePurpose::CookedPayload);
		uint32 Magic = MaterialCookedProgramMagic, Version = MaterialCookedMapSchemaVersion;
		Ar << Magic << Version << Platform;
		for (size_t Index = 0; Index < Resources.size(); ++Index)
		{
			const auto& Program = Resources[Index]->GetGameThreadShaderMap();
			if (!Program || !Program->GetUniformProgram()) return std::unexpected("Missing cooked material shader map.");
			const auto& Output = Program->GetCompilationOutput();
			if (MaterialCookedConfigurations[Index] != std::pair{Output.FeatureLevel, Output.Quality})
				return std::unexpected("Unexpected cooked material configuration.");
			FByteBuffer Payload;
			FMemoryWriter Writer(Payload, EArchivePurpose::CookedPayload);
			std::vector<FMaterialParameterCollectionLayout> Collections;
			for (const auto& Schema : Output.CollectionLayouts)
			{
				auto Input = ResolveMaterialCollection(Owner, Schema);
				if (!Input) return std::unexpected(std::move(Input.error()));
				Collections.push_back(std::move(*Input));
			}
			if (Output.bIncludeEditorPasses) return std::unexpected("Cannot cook editor shaders.");
			SerializeMaterial(Writer, *Program, std::as_const(Collections));
			if (Writer.IsError()) return std::unexpected(Writer.GetFailure()->Message);
			const uint64 MaterialSize = Payload.size();
			if (auto Result = Program->SaveArchive(Writer, Codes[Index]); !Result)
				return std::unexpected(std::move(Result.error()));
			SerializeValues(Ar, Output.FeatureLevel, Output.Quality, MaterialSize);
			SerializeByteBuffer(Ar, Payload, MaterialCookedProgramMaxPayloadBytes);
		}
		if (Ar.IsError()) return std::unexpected(Ar.GetFailure()->Message);
		auto Checksum = FXxHash128::HashBuffer(Bytes);
		SerializeHash(Ar, Checksum);
		return {};
	}
#endif

	auto FMaterialCookedMapCodec::Open(FByteView Bytes, ECookTargetPlatform Platform)
		-> std::expected<FMaterialCookedMapCodec, std::string>
	{
		constexpr size_t ChecksumBytes = 2 * sizeof(uint64);
		if (Bytes.size() < ChecksumBytes) return std::unexpected("Incomplete material payload.");
		const auto Payload = Bytes.first(Bytes.size() - ChecksumBytes);
		FMemoryReader Trailer(Bytes.last(ChecksumBytes));
		FXxHash128 Checksum;
		SerializeHash(Trailer, Checksum);
		if (Checksum != FXxHash128::HashBuffer(Payload)) return std::unexpected("Material payload checksum mismatch.");
		FMemoryReader Ar(Payload, EArchivePurpose::CookedPayload);
		uint32 Magic{}, Version{};
		ECookTargetPlatform StoredPlatform{};
		Ar << Magic << Version << StoredPlatform;
		if (Ar.IsError() || Magic != MaterialCookedProgramMagic || Version != MaterialCookedMapSchemaVersion
			|| StoredPlatform != Platform || (Platform != ECookTargetPlatform::Win64 && Platform != ECookTargetPlatform::MacOS))
			return std::unexpected("Incompatible material payload. Recook the material.");
		FMaterialCookedMapCodec Program;
		Program.Platform = Platform;
		for (size_t Index = 0; Index < Program.Sections.size(); ++Index)
		{
			ERHIFeatureLevel Level{};
			EMaterialQualityLevel Quality{};
			uint64 MaterialSize{}, Size{};
			Ar << Level << Quality << MaterialSize << Size;
			if (Ar.IsError() || MaterialCookedConfigurations[Index] != std::pair{Level, Quality}
				|| !MaterialSize || MaterialSize >= Size || Size > MaterialCookedProgramMaxPayloadBytes
				|| !Ar.ReadRegion(MaterialSize, Program.Sections[Index].Material)
				|| !Ar.ReadRegion(Size - MaterialSize, Program.Sections[Index].ShaderMap))
				return std::unexpected("Invalid cooked material configuration record.");
		}
		if (!RequireArchiveEnd(Ar)) return std::unexpected(Ar.GetFailure()->Message);
		return Program;
	}

	auto FMaterialCookedMapCodec::Decode(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const
		-> std::expected<FDecodedMaterialMap, std::string>
	{
		const auto It = std::ranges::find(MaterialCookedConfigurations, std::pair{Level, Quality});
		if (It == MaterialCookedConfigurations.end()) return std::unexpected("Unsupported cooked material configuration.");
		const auto& Section = Sections[It - MaterialCookedConfigurations.begin()];
		FMemoryReader Reader(Section.Material, EArchivePurpose::CookedPayload);
		auto Map = std::shared_ptr<FMaterialShaderMap>(new FMaterialShaderMap);
		std::vector<FMaterialParameterCollectionLayout> Collections;
		Map->CompilationOutput.Quality = Quality;
		Map->CompilationOutput.FeatureLevel = Level;
		Map->CompilationOutput.bIncludeEditorPasses = false;
		SerializeMaterial(Reader, *Map, Collections);
		if (!RequireArchiveEnd(Reader)) return std::unexpected(Reader.GetFailure()->Message);
		Map->Target = Platform == ECookTargetPlatform::MacOS ? MetalLibraryShaderTarget : VulkanShaderTarget;
		if (!std::ranges::all_of(Collections, [](const auto& Collection) {
				return Collection.DefaultPayload.size() == Collection.UniformLayout.UniformPayloadSize;
			}) || !ValidateCookedMaterial(*Map))
			return std::unexpected("Invalid cooked material shader map or binding contract.");
		const auto Library = GetCookedShaderLibrary();
		if (!Library) return std::unexpected(Library.error());
		if (Library->GetTarget() != Map->Target) return std::unexpected("Wrong cooked shader library target.");
		FMemoryReader Archive(Section.ShaderMap, EArchivePurpose::CookedPayload);
		if (auto Result = Map->LoadCookedShaders(Archive, *Library); !Result)
			return std::unexpected(std::move(Result.error()));
		return FDecodedMaterialMap{std::move(Map), std::move(Collections)};
	}
}
