#include "MaterialCookedProgram.h"
#if DURIN_WITH_EDITOR
#include "Asset/CookedPreparation.h"
#endif
#include "Misc/TargetIdentity.h"
#include "MaterialPreshaderValidation.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"
#include "Shader/MaterialShader.h"
#include "ShaderFormat.h"
#include "ShaderCore.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/ShaderData.h"
#include "Materials/MaterialRenderTypes.h"

#include "Serialization/Archive.h"

namespace Durin
{

	auto DMaterialInterface::SerializeCooked(FArchive& Ar) -> void
	{
		Super::SerializeCooked(Ar);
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
		auto Field = EnterArchiveField(Ar, {FName("Durin::DMaterialInterface"),
			FName("ProgramData"), FArchiveLogicalTypeDescriptor::BulkData()});
		Data->Serialize(Ar, {.Alignment = EditorBulkDataExternalAlignment,
			.StoragePolicy = EArchiveBulkDataStoragePolicy::AllowExternal});
	}

	auto FMaterialPreshader::Serialize(FArchive& Ar) -> void
	{
		if (Ar.IsSaving() && !Fits(Loads.size(), Constants.size(), Instructions.size(), ScratchSlots, OutputWidths.size()))
		{
			Ar.Fail(EArchiveFailureCode::LimitExceeded, "Oversized material preshader.");
			return;
		}
		uint16 Inputs = static_cast<uint16>(Loads.size()), Literals = static_cast<uint16>(Constants.size());
		uint16 Ops = static_cast<uint16>(Instructions.size());
		uint16 Outputs = static_cast<uint16>(OutputWidths.size());
		Ar << Inputs << Literals << Ops << ScratchSlots << Outputs;
		if (Ar.IsError()) return;
		if (!Fits(Inputs, Literals, Ops, ScratchSlots, Outputs))
		{
			Ar.Fail(EArchiveFailureCode::LimitExceeded, "Oversized cooked material preshader.");
			return;
		}
		if (Ar.IsLoading())
		{
			if (RecordBytes(Inputs, Literals, Ops, Outputs) > Ar.GetRemainingPayloadBytes())
			{
				Ar.Fail(EArchiveFailureCode::InvalidData, "Truncated cooked material preshader.");
				return;
			}
			Loads.resize(Inputs);
			Constants.resize(Literals);
			Instructions.resize(Ops);
			OutputWidths.resize(Outputs);
		}
		for (auto& Width : OutputWidths) Ar << Width;
		for (auto& Load : Loads) Ar << Load.InputIndex << Load.Destination << Load.FirstLane << Load.Width;
		for (auto& C : Constants)
		{
			Ar << C.Destination << C.Width;
			for (auto& Lane : C.Value) Ar << Lane;
		}
		for (auto& I : Instructions)
		{
			Ar << I.Op << I.Width << I.Destination;
			for (auto& Source : I.Sources) Ar << Source.Offset << Source.Width;
			Ar << I.Arity << I.Swizzle;
		}
	}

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

		auto SerializeRequirements(FArchive& Ar,
			FMaterialProgramRequirements& Requirements) -> void
		{
			Ar << Requirements.bMaterialView << Requirements.bMaterialPrimitive
				<< Requirements.bCameraPosition << Requirements.bViewport
				<< Requirements.bViewTransforms << Requirements.bObjectTransforms
				<< Requirements.bBoundsCenter << Requirements.bTangentFrame
				<< Requirements.bVertexNormal;
		}

		auto SerializeVariant(FArchive& Ar, FMaterialShaderVariant& Variant) -> void
		{
			SerializeBoundedString(Ar, Variant.ShaderType, 128);
			Ar << Variant.PermutationId;
			SerializeBoundedString(Ar, Variant.VertexFactoryType, 128);
		}

		constexpr uint64 MaterialCookedProgramMaxPayloadBytes = 64ull << 20;
		constexpr uint32 MaterialCookedProgramMagic = 0x4d534d44; // DMSM
		constexpr uint64 MaterialCookedProgramMaxStringBytes = 4096;
		constexpr uint64 MaterialCookedProgramMaxBindingsPerStage = 128;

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

		auto SerializeEntry(FArchive& Ar, FMaterialShaderEntryRequest& Entry) -> void
		{
			auto& Key = Entry.Shader;
			SerializeBoundedString(Ar, Key.ShaderType, 128);
			SerializeBoundedString(Ar, Key.EntryPoint, 128);
			SerializeMaterialTarget(Ar, Key.Target);
			Ar << Key.PermutationId << Key.Frequency << Key.PassContractVersion << Key.OutputLayout.Version << Key.OutputLayout.Id;
			bool Mesh = Entry.Mesh.has_value();
			Ar << Mesh;
			if (Mesh)
			{
				if (Ar.IsLoading()) Entry.Mesh.emplace();
				SerializeBoundedString(Ar, Entry.Mesh->VertexFactoryType, 128);
				Ar << Entry.Mesh->MeshPassKey << Entry.Mesh->MeshPermutationId;
			}
			SerializeBoundedSequence(Ar, Entry.Bindings, 256, [](FArchive& Field, auto& Binding) {
				SerializeBoundedString(Field, Binding.Name, 256);
				SerializeBoundedString(Field, Binding.QualifiedName, 1024);
				SerializeBoundedString(Field, Binding.OwnerName, 128);
				Field << Binding.ResourceIndex << Binding.SetIndex << Binding.BindingIndex << Binding.Type
					<< Binding.ArraySize << Binding.Scope << Binding.ResourceShape << Binding.ConstantBufferSize;
			});
			SerializeHash(Ar, Entry.ParameterSchemaIdentity);
			SerializeHash(Ar, Entry.ParameterMapIdentity);
			auto& Requirements = Entry.Requirements;
			const auto Scalar = [](FArchive& Field, auto& Value) { Field << Value; };
			SerializeBoundedSequence(Ar, Requirements.AttributeIDs, 64, Scalar);
			SerializeBoundedSequence(Ar, Requirements.ResourceIndices, MaterialRenderMaxResourceCount, Scalar);
			SerializeBoundedSequence(Ar, Requirements.CollectionIDs, MaterialParameterCollectionMaxPerMaterial, Scalar);
			SerializeBoundedSequence(Ar, Requirements.SceneTextures, 2 * std::size(MaterialSceneTextures),
				[](FArchive& Field, auto& Read) { Field << Read.InputId << Read.Filter << Read.bRequired; });
			SerializeBoundedSequence(Ar, Requirements.Interpolators, MaterialProgramMaxVertexInterpolators,
				[](FArchive& Field, auto& Value) { Field << Value.Type << Value.Stages; });
			Ar << Requirements.bUsesWPO << Requirements.bUsesMask;
			SerializeRequirements(Ar, Requirements.Context);
		}

		auto SerializeShaderReflection(FArchive& Ar, FShaderReflectionData& Reflection) -> void
		{
			SerializeBoundedSequence(Ar, Reflection.ResourceBindings, MaterialCookedProgramMaxBindingsPerStage,
				[](FArchive& Field, auto& Binding) {
					SerializeBoundedString(Field, Binding.Name, MaterialCookedProgramMaxStringBytes);
					Field << Binding.StageFlags << Binding.SetIndex << Binding.BindingIndex << Binding.Type
						<< Binding.ArraySize << Binding.ResourceShape << Binding.ConstantBufferSize
						<< Binding.StaticUniform.Slot << Binding.StaticUniform.ResourceIndex;
					SerializeBoundedSequence(Field, Binding.ConstantMembers, 2048, [](FArchive& Inner, auto& Member) {
						SerializeBoundedString(Inner, Member.Name, 256);
						Inner << Member.Offset << Member.Size;
					});
				});
		}

		auto SerializeShader(FArchive& Ar, FShaderCode& Stage) -> void
		{
			FShaderCodeBuilder Shader;
			FXxHash128 CodeHash{}, Identity{};
			if (Ar.IsSaving())
			{
				if (!Stage) { Ar.Fail(EArchiveFailureCode::InvalidData, "Missing shader stage."); return; }
				static_cast<FShaderMetadata&>(Shader) = Stage.GetMetadata();
				Shader.Target = Stage.GetTarget();
				Shader.CodeFormat = Stage.GetCodeFormat();
				CodeHash = Stage.GetCodeHash();
				Identity = Stage.GetShaderIdentity();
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
			SerializeShaderReflection(Ar, Shader.Reflection);
			Ar << Shader.PlatformDataVersion;
			FByteBuffer Metadata = Ar.IsSaving() ? FByteBuffer(Shader.PlatformData.begin(), Shader.PlatformData.end()) : FByteBuffer{};
			SerializeByteBuffer(Ar, Metadata, 4096);
			SerializeHash(Ar, Identity);
			if (Ar.IsLoading() && !Ar.IsError())
			{
				Shader.PlatformData = FSharedByteBuffer::Take(std::move(Metadata));
				auto Result = ShaderFormat::DecodeShaderMetadata(std::move(Shader), CodeHash, Identity);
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
	}

	auto FMaterialCookedMapCodec::SerializeMap(FArchive& Ar, FMaterialShaderMap& Map, std::vector<FMaterialParameterCollectionLayout>& Collections) -> void
	{
		auto& Output = Map.CompilationOutput;
		FUniformExpressionBuilder Builder;
		if (Ar.IsSaving()) Builder = FUniformExpressionBuilder(Map.GetUniformExpressionSet());
		auto& Uniforms = Builder.Data;
		SerializeHash(Ar, Map.ShaderMapId.Digest);
		Ar << Map.PassContractVersion;
		SerializeMaterialTarget(Ar, Map.Target);
		SerializeStaticProperties(Ar, Output.StaticProperties);
		SerializeBoundedSequence(Ar, Map.RequiredEntries, MaterialProgramMaxShaderEntries, SerializeVariant);
		Ar << Output.BindingSchemaVersion << Output.Domain << Output.Quality << Output.FeatureLevel << Output.bIncludeEditorPasses;
		SerializeBoundedSequence(Ar, Output.Entries, MaterialProgramMaxShaderEntries, SerializeEntry);
		SerializeRequirements(Ar, Output.Requirements);
		auto& Layout = Uniforms.Layout;
		Ar << Layout.Identity.Version << Layout.Identity.Id << Layout.UniformPayloadSize;
		SerializeBoundedSequence(Ar, Layout.Resources, MaterialRenderMaxResourceCount,
			[](FArchive& Field, auto& Dimension) { Field << Dimension; });
		SerializeBoundedSequence(Ar, Uniforms.NumericParameters, MaterialProgramMaxReferencedParameterCount,
			[](FArchive& Field, auto& Parameter) {
				SerializeFieldName(Field, Parameter.Id);
				Field << Parameter.Type;
			});
		SerializeBoundedSequence(Ar, Uniforms.TextureParameters, MaterialRenderMaxResourceCount,
			[](FArchive& Field, auto& Parameter) {
				SerializeFieldName(Field, Parameter.Id);
				Field << Parameter.ResourceIndex;
			});
		Uniforms.Preshader.Serialize(Ar);
		SerializeBoundedSequence(Ar, Collections, MaterialParameterCollectionMaxPerMaterial, SerializeCollectionLayout);
		SerializeBoundedSequence(Ar, Map.CompiledShaders, MaterialProgramMaxShaderEntries,
			[](FArchive& Stage, FMaterialCompiledShader& Shader) {
				SerializeVariant(Stage, Shader.Variant);
				SerializeShader(Stage, Shader.Stage);
			});
		if (Ar.IsLoading() && !Ar.IsError())
		{
			if (!RequireArchiveEnd(Ar)) return;
			const auto Limits = GetMaterialResourceLimits(GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr);
			auto Program = std::move(Builder).FinalizeDecoded(Limits);
			if (!Program)
			{
				Ar.Fail(EArchiveFailureCode::InvalidData, "Invalid cooked material uniform program.");
				return;
			}
			Map.UniformProgram = std::move(*Program);
			Map.SetCollectionLayouts(Collections);
		}
	}

#if DURIN_WITH_EDITOR
	auto FMaterialCookedMapCodec::Encode(std::span<const std::shared_ptr<FMaterialResource>> Resources, ECookTargetPlatform Platform,
		FByteBuffer& Bytes) -> std::expected<void, std::string>
	{
		if (Resources.size() != MaterialCookedConfigurations.size())
			return std::unexpected("Incomplete cooked material configuration set.");
		FCanonicalMemoryWriter Ar(Bytes, EArchivePurpose::CookedPayload);
		uint32 Magic = MaterialCookedProgramMagic, Version = MaterialCookedMapSchemaVersion;
		Ar << Magic << Version << Platform;
		for (size_t Index = 0; Index < Resources.size(); ++Index)
		{
			const auto& Resource = Resources[Index];
			const auto& Program = Resource->GetGameThreadShaderMap();
			if (!Program || !Program->GetUniformProgram()) return std::unexpected("Missing cooked material shader map.");
			const auto& Output = Program->GetCompilationOutput();
			if (MaterialCookedConfigurations[Index] != std::pair{Output.FeatureLevel, Output.Quality})
				return std::unexpected("Unexpected cooked material configuration.");
			FMaterialShaderMap Map(*Program);
			std::vector<FMaterialParameterCollectionLayout> Collections;
			if (const auto& Bound = Resource->GetCollectionBindings()) Collections = *Bound;
			FByteBuffer Payload;
			FCanonicalMemoryWriter Writer(Payload, EArchivePurpose::CookedPayload);
			FMaterialCookedMapCodec::SerializeMap(Writer, Map, Collections);
			if (Writer.IsError()) return std::unexpected(Writer.GetFailure()->Message);
			Ar << Map.CompilationOutput.FeatureLevel << Map.CompilationOutput.Quality;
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
		FCanonicalMemoryReader Trailer(Bytes.last(ChecksumBytes));
		FXxHash128 Checksum;
		SerializeHash(Trailer, Checksum);
		if (Checksum != FXxHash128::HashBuffer(Payload)) return std::unexpected("Material payload checksum mismatch.");
		FCanonicalMemoryReader Ar(Payload, EArchivePurpose::CookedPayload);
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
		FCanonicalMemoryReader Reader(Sections[It - MaterialCookedConfigurations.begin()], EArchivePurpose::CookedPayload);
		auto Map = std::make_shared<FMaterialShaderMap>();
		std::vector<FMaterialParameterCollectionLayout> Collections;
		FMaterialCookedMapCodec::SerializeMap(Reader, *Map, Collections);
		if (Reader.IsError()) return std::unexpected(Reader.GetFailure()->Message);
		const auto& Output = Map->GetCompilationOutput();
		const auto Target = Platform == ECookTargetPlatform::MacOS ? MetalLibraryShaderTarget : VulkanShaderTarget;
		if (Output.bIncludeEditorPasses || Output.FeatureLevel != Level || Output.Quality != Quality || Map->Target != Target
			|| !std::ranges::all_of(Collections, [](const auto& Collection) {
				return Collection.DefaultPayload.size() == Collection.UniformLayout.UniformPayloadSize;
			}) || !ValidateMaterialShaderMap(*Map))
			return std::unexpected("Invalid cooked material shader map or binding contract.");
		const auto Library = GetCookedShaderLibrary();
		if (!Library) return std::unexpected(Library.error());
		if (auto Result = Map->FinalizeContent(nullptr, &*Library); !Result) return std::unexpected(std::move(Result.error()));
		return FDecodedMaterialMap{std::move(Map), std::move(Collections)};
	}
}
