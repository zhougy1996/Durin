#include "MaterialCookedProgram.h"
#include "Materials/MaterialShared.h"
#include "DObject/Archive.h"
#include "MaterialPreshaderSerialization.h"
#if DURIN_WITH_EDITOR
#include "Asset/CookedPreparation.h"
#include "MaterialShaderMapInputs.h"
#endif
#include "Misc/TargetIdentity.h"
#include "MaterialShaderSelection.h"
#include "Serialization/MemoryArchive.h"
#include "MaterialPreshaderValidation.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"
#include "Shader/MaterialShader.h"
#include "ShaderFormat.h"
#include "Shader/ShaderCompiledOutput.h"
#include "ShaderCore.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/Shader.h"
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
			Data = &Prepared->Primary;
#else
			Ar.Fail(EArchiveFailureCode::UnsupportedTarget, "Cooked material packages are read-only in Game.");
			return;
#endif
		}
		SerializeBulkField(Record, {FName("Durin::DMaterialInterface"),
			FName("ProgramData"), FArchiveLogicalTypeDescriptor::BulkData()}, *Data, {.Alignment = EditorBulkDataExternalAlignment,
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

		auto SerializeMaterialTarget(FArchive& Ar, FShaderTargetIdentity& Target) -> void
		{
			std::string Label;
			if (!Ar.IsLoading()) Label = GetMaterialTargetLabel(Target);
			SerializeBoundedString(Ar, Label, 128);
			if (Ar.IsLoading())
			{
				if (const auto Profile = ParseMaterialTargetLabel(Label)) { Target = *Profile; return; }
			}
			else if (!Label.empty()) return;
			Ar.Fail(EArchiveFailureCode::InvalidData, "Unknown material shader target profile.");
		}

		constexpr uint64 MaterialCookedProgramMaxPayloadBytes = 64ull << 20;
		constexpr uint32 MaterialCookedProgramMagic = 0x4d534d44; // DMSM
		constexpr uint64 MaterialCookedProgramMaxStringBytes = 4096;
		constexpr uint64 MaterialCookedProgramMaxBindingsPerStage = 256;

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

		auto SerializeShader(FArchive& Ar, FShaderCode& Stage) -> void
		{
			FShaderStageBuilder Shader;
			FXxHash128 CodeHash{};
			if (Ar.IsSaving())
			{
				if (!Stage || Stage->Descriptors.size() > MaterialCookedProgramMaxBindingsPerStage)
				{
					Ar.Fail(EArchiveFailureCode::InvalidData, "Invalid material shader stage.");
					return;
				}
				static_cast<FShaderStageInfo&>(Shader) = Stage.GetMetadata();
				Shader.Target = Stage.GetTarget();
				Shader.CodeFormat = Stage.GetCodeFormat();
				CodeHash = Stage.GetCodeHash();
			}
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
			SerializeHash(Ar, CodeHash);
			FByteBuffer Interface;
			if (Ar.IsSaving())
			{
				FByteBuffer WriterBuffer;
				FMemoryWriter Writer(WriterBuffer);
				ShaderCompiledOutput::WriteInterface(Writer, Stage);
				Interface = std::move(WriterBuffer);
			}
			SerializeByteBuffer(Ar, Interface, 16384);
			if (Ar.IsLoading() && !Ar.IsError())
			{
				FMemoryReader Reader(Interface);
				auto Identity = ShaderCompiledOutput::ReadInterface(Reader, Shader);
				if (!Identity || !Reader.IsAtEnd() || Shader.Descriptors.size() > MaterialCookedProgramMaxBindingsPerStage)
				{
					Ar.Fail(EArchiveFailureCode::InvalidData, "Invalid material stage interface.");
					return;
				}
				auto Result = ShaderFormat::DecodeShaderMetadata(std::move(Shader), CodeHash, *Identity);
				if (!Result) Ar.Fail(EArchiveFailureCode::InvalidData, "Invalid cooked shader metadata.");
				else Stage = std::move(*Result);
			}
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

	auto FMaterialCookedMapCodec::SerializeMap(FArchive& Ar, auto& Map, auto& Collections, auto& Shaders, auto& Stages) -> void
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
		SerializeRecord(Ar, Map.Target, SerializeMaterialTarget);
		SerializeRecord(Ar, Output.StaticProperties, SerializeStaticProperties);
		SerializeValues(Ar, Output.Domain, Output.bModifiesMeshPosition);
		SerializeRecords(Ar, Output.SceneTextures, 2 * std::size(MaterialSceneTextures),
			[](FArchive& Field, FMaterialSceneTextureRequirement& Read) { Field << Read.InputId << Read.Filter; });
		FUniformExpressionData Decoded;
		if constexpr (Saving)
			SerializeUniforms(Ar, Map.GetUniformExpressionSet());
		else SerializeUniforms(Ar, Decoded);
		SerializeRecords(Ar, Collections, MaterialParameterCollectionMaxPerMaterial, SerializeCollectionLayout);
		const auto& Layout = Saving ? Map.GetUniformExpressionSet().Layout : Decoded.Layout;
		SerializeRecords(Ar, Shaders, MaterialProgramMaxShaderEntries, [&](FArchive& Field, FMaterialShaderRecord& Entry) {
			auto& Key = Entry.Variant;
			SerializeBoundedString(Field, Key.ShaderType, 128);
			SerializeBoundedString(Field, Key.VertexFactoryType, 128);
			Field << Key.PermutationId << Entry.ResourceIndex;
			if (Field.IsError()) return;
			const auto Descriptor = ResolveMaterialShaderEntry(Key);
			if (!Descriptor || Descriptor->ParameterSignature.IsZero())
			{
				Field.Fail(EArchiveFailureCode::InvalidData, "Unknown material shader.");
				return;
			}
			const auto Signature = MaterialBindingSignature(*Descriptor, Layout, Collections);
			FByteBuffer Bytes;
			if constexpr (Saving)
			{
				FByteBuffer WriterStorage;
				FMemoryWriter Writer(WriterStorage);
				Writer.WriteInteger<uint32>(FShaderBindingContent::Version);
				Entry.Bindings.Write(Writer);
				if (Writer.IsError() || Entry.Bindings.SchemaIdentity != Signature)
				{
					Field.Fail(EArchiveFailureCode::InvalidData, "Invalid material shader bindings.");
					return;
				}
				Bytes = std::move(WriterStorage);
			}
			SerializeByteBuffer(Field, Bytes, 8192);
			if constexpr (!Saving)
			{
				if (Field.IsError()) return;
				FMemoryReader Reader(Bytes);
				uint32 Version;
				if (!Reader.ReadInteger<uint32>(Version) || Version != FShaderBindingContent::Version)
				{
					Field.Fail(EArchiveFailureCode::InvalidData, "Unsupported shader binding version.");
					return;
				}
				auto Content = FShaderBindingContent::Read(Reader, Signature);
				if (!Content || !Reader.IsAtEnd() || Content->Members.size() > 256)
				{
					Field.Fail(EArchiveFailureCode::InvalidData, "Invalid material shader bindings.");
					return;
				}
				Entry.Bindings = std::move(*Content);
			}
		});
		SerializeRecords(Ar, Stages, MaterialProgramMaxShaderEntries, SerializeShader);
		if constexpr (!Saving)
		{
			if (Ar.IsError() || !RequireArchiveEnd(Ar)) return;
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
		FByteBuffer& Bytes) -> std::expected<void, std::string>
	{
		if (Resources.size() != MaterialCookedConfigurations.size())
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
			const auto Stages = Program->GetResource()->GetStages();
			if (Output.bIncludeEditorPasses || Program->CookShaders.empty())
				return std::unexpected("Missing material Cook shaders.");
			SerializeMap(Writer, *Program, std::as_const(Collections), Program->CookShaders, Stages);
			if (Writer.IsError()) return std::unexpected(Writer.GetFailure()->Message);
			SerializeValues(Ar, Output.FeatureLevel, Output.Quality);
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
			uint64 Size{};
			Ar << Level << Quality << Size;
			if (Ar.IsError() || MaterialCookedConfigurations[Index] != std::pair{Level, Quality}
				|| !Size || Size > MaterialCookedProgramMaxPayloadBytes || !Ar.ReadRegion(Size, Program.Sections[Index]))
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
		FMemoryReader Reader(Sections[It - MaterialCookedConfigurations.begin()], EArchivePurpose::CookedPayload);
		auto Map = std::shared_ptr<FMaterialShaderMap>(new FMaterialShaderMap);
		std::vector<FMaterialParameterCollectionLayout> Collections;
		std::vector<FShaderCode> Stages;
		std::vector<FMaterialShaderRecord> Shaders;
		Map->CompilationOutput.Quality = Quality;
		Map->CompilationOutput.FeatureLevel = Level;
		Map->CompilationOutput.bIncludeEditorPasses = false;
		SerializeMap(Reader, *Map, Collections, Shaders, Stages);
		if (Reader.IsError()) return std::unexpected(Reader.GetFailure()->Message);
		const auto Target = Platform == ECookTargetPlatform::MacOS ? MetalLibraryShaderTarget : VulkanShaderTarget;
		if (Map->Target != Target
			|| !std::ranges::all_of(Collections, [](const auto& Collection) {
				return Collection.DefaultPayload.size() == Collection.UniformLayout.UniformPayloadSize;
			}) || !ValidateCookedMaterial(*Map, Shaders, Stages.size()))
			return std::unexpected("Invalid cooked material shader map or binding contract.");
		const auto Library = GetCookedShaderLibrary();
		if (!Library) return std::unexpected(Library.error());
		if (auto Result = Map->Finalize(std::move(Shaders), std::move(Stages), &*Library); !Result)
			return std::unexpected(std::move(Result.error()));
		// ValidateCookedMaterial matched every required variant before initialization.
		return FDecodedMaterialMap{std::move(Map), std::move(Collections)};
	}
}
