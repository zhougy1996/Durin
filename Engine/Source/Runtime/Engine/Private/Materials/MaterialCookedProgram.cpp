#include "MaterialCookedProgram.h"
#if DURIN_WITH_EDITOR
#include "Asset/CookedPreparation.h"
#endif
#include "Misc/TargetIdentity.h"
#include "MaterialShaderSelection.h"
#include "Serialization/BinaryFormat.h"
#include "MaterialPreshaderValidation.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"
#include "Shader/MaterialShader.h"
#include "ShaderFormat.h"
#include "Shader/ShaderCompiledOutput.h"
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

		struct FEntryArchiveTransfer
		{
			FArchive& Ar;
			auto IsLoading() const -> bool { return Ar.IsLoading(); }
			auto Check(bool Condition) -> void { if (!Condition) Ar.Fail(EArchiveFailureCode::InvalidData, "Invalid typed material entry."); }
			template<class T> auto Value(T& V) -> void { Ar << V; }
			template<class T> auto Value(const T& V) -> void { auto Scalar = V; Ar << Scalar; }
			auto Value(FXxHash128& V) -> void { Ar << V.HashLow << V.HashHigh; }
			auto String(std::string& V, uint32 Limit) -> void { SerializeBoundedString(Ar, V, Limit); }
			auto String(const std::string& V, uint32 Limit) -> void { auto Text = V; String(Text, Limit); }
			template<class T, class F> auto Sequence(const std::vector<T>& V, uint32 Limit, F&& Visit) -> void
			{
				Check(Ar.IsSaving() && V.size() <= Limit);
				uint64 Count = V.size();
				Ar << Count;
				for (const auto& Item : V)
				{
					if (Ar.IsError()) return;
					Visit(Item);
				}
			}
			template<class T, class F> auto Sequence(T& V, uint32 Limit, F&& Visit) -> void
			{ SerializeBoundedSequence(Ar, V, Limit, [&](FArchive&, auto& Item) { Visit(Item); }); }
		};
		auto TransferMaterialCompilationEntries(FEntryArchiveTransfer& Transfer, FMaterialCompilationOutput& Output) -> void
		{
			Transfer.Value(Output.Domain); Transfer.Value(Output.Quality); Transfer.Value(Output.FeatureLevel); Transfer.Value(Output.bIncludeEditorPasses);
			Transfer.Sequence(Output.Entries, MaterialProgramMaxShaderEntries, [&](auto& Entry) {
				auto& Key = Entry.Shader;
				Transfer.String(Key.ShaderType, 128); Transfer.String(Key.EntryPoint, 128); SerializeMaterialTarget(Transfer.Ar, Key.Target);
				Transfer.Value(Key.PermutationId); Transfer.Value(Key.Frequency); Transfer.Value(Key.PassContractVersion);
				Transfer.Value(Key.OutputLayout.Version); Transfer.Value(Key.OutputLayout.Id);
				bool Mesh = Entry.Mesh.has_value(); Transfer.Value(Mesh);
				if (Mesh)
				{
					if (!Entry.Mesh) Entry.Mesh.emplace();
					Transfer.String(Entry.Mesh->VertexFactoryType, 128);
					Transfer.Value(Entry.Mesh->MeshPassKey); Transfer.Value(Entry.Mesh->MeshPermutationId);
				}
				else Entry.Mesh.reset();
				auto& Requirements = Entry.Requirements;
				Transfer.Sequence(Requirements.AttributeIDs, 64, [&](auto& V) { Transfer.Value(V); });
				Transfer.Sequence(Requirements.ResourceIndices, MaterialRenderMaxResourceCount, [&](auto& V) { Transfer.Value(V); });
				Transfer.Sequence(Requirements.CollectionIDs, MaterialParameterCollectionMaxPerMaterial, [&](auto& V) { Transfer.Value(V); });
				Transfer.Sequence(Requirements.SceneTextures, 2 * std::size(MaterialSceneTextures),
					[&](auto& V) { Transfer.Value(V.InputId); Transfer.Value(V.Filter); Transfer.Value(V.bRequired); });
				Transfer.Sequence(Requirements.Interpolators, MaterialProgramMaxVertexInterpolators, [&](auto& V) {
					Transfer.Value(V.Type); Transfer.Value(V.Stages);
				});
				Transfer.Value(Requirements.bUsesWPO); Transfer.Value(Requirements.bUsesMask);
				auto& Q = Requirements.Context;
				Transfer.Value(Q.bMaterialView); Transfer.Value(Q.bMaterialPrimitive); Transfer.Value(Q.bCameraPosition);
				Transfer.Value(Q.bViewport); Transfer.Value(Q.bViewTransforms); Transfer.Value(Q.bObjectTransforms);
				Transfer.Value(Q.bBoundsCenter); Transfer.Value(Q.bTangentFrame); Transfer.Value(Q.bVertexNormal);
			});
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
				FBinaryWriter Writer;
				ShaderCompiledOutput::WriteInterface(Writer, Stage);
				Interface = Writer.TakeBytes();
			}
			SerializeByteBuffer(Ar, Interface, 16384);
			if (Ar.IsLoading() && !Ar.IsError())
			{
				FBinaryReader Reader(Interface);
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
		FEntryArchiveTransfer Transfer{Ar};
		TransferMaterialCompilationEntries(Transfer, Output);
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
		if (Ar.IsLoading()) Map.CompiledShaders.resize(Output.Entries.size());
		Transfer.Check(Map.CompiledShaders.size() == Output.Entries.size());
		for (size_t I = 0; I < Output.Entries.size(); ++I)
		{
			auto& Entry = Output.Entries[I];
			if (Ar.IsError()) return;
			const auto* Descriptor = FindMaterialShaderEntry(Entry.Shader.ShaderType);
			if (!Descriptor || Descriptor->ParameterSignature.IsZero())
			{
				Transfer.Check(false);
				return;
			}
			const auto Signature = MaterialBindingSignature(*Descriptor, Layout, Collections);
			FByteBuffer Bytes;
			if (Ar.IsSaving())
			{
				Transfer.Check(Entry.Content.SchemaIdentity == Signature);
				FBinaryWriter Writer;
				Writer.WriteU32(FShaderBindingContent::Version);
				Entry.Content.Write(Writer);
				Transfer.Check(!Writer.HasError());
				Bytes = Writer.TakeBytes();
			}
			SerializeByteBuffer(Ar, Bytes, 8192);
			if (Ar.IsLoading() && !Ar.IsError())
			{
				FBinaryReader Reader(Bytes);
				uint32 Version;
				if (!Reader.ReadU32(Version) || Version != FShaderBindingContent::Version)
				{
					Transfer.Check(false);
					return;
				}
				auto Content = FShaderBindingContent::Read(Reader, Signature);
				if (!Content || !Reader.IsAtEnd() || Content->Members.size() > 256)
				{
					Transfer.Check(false);
					return;
				}
				Entry.Content = std::move(*Content);
			}
			auto& Stage = Map.CompiledShaders[I];
			Transfer.Sequence(Stage.FactorySlots, MaterialProgramMaxShaderEntries, [&](uint32& Slot) {
				Transfer.Value(Slot);
				Transfer.Check(Slot < Output.Entries.size());
			});
			SerializeShader(Ar, Stage.Stage);
		}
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
			}) || !CheckCookedMaterialEntries(*Map))
			return std::unexpected("Invalid cooked material shader map or binding contract.");
		const auto Library = GetCookedShaderLibrary();
		if (!Library) return std::unexpected(Library.error());
		if (auto Result = Map->BuildShaderContent(&*Library); !Result) return std::unexpected(std::move(Result.error()));
		return FDecodedMaterialMap{std::move(Map), std::move(Collections)};
	}
}
