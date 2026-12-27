#include "MaterialCookedProgram.h"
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
		auto TransferMaterialVariant(FEntryArchiveTransfer& Transfer, FMaterialShaderVariant& Variant) -> void
		{
			Transfer.String(Variant.ShaderType, 128);
			Transfer.Value(Variant.PermutationId);
			Transfer.String(Variant.VertexFactoryType, 128);
		}
		auto TransferMaterialEntrySet(FEntryArchiveTransfer& Transfer, FMaterialShaderEntrySet& Entries) -> void
		{
			Transfer.Sequence(Entries, MaterialProgramMaxShaderEntries, [&](auto& Entry) {
				TransferMaterialVariant(Transfer, Entry);
				Transfer.Check(FindMaterialShaderEntry(Entry.ShaderType) != nullptr);
			});
		}
		auto TransferMaterialCompilationEntries(FEntryArchiveTransfer& Transfer, FMaterialCompilationOutput& Output) -> void
		{
			Transfer.Value(Output.BindingSchemaVersion);
			Transfer.Check(Output.BindingSchemaVersion == MaterialBindingSchemaVersion);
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
				Transfer.Sequence(Entry.Bindings, 256, [&](auto& Binding) {
					Transfer.String(Binding.Name, 256); Transfer.String(Binding.QualifiedName, 1024);
					Transfer.String(Binding.OwnerName, 128); Transfer.Value(Binding.ResourceIndex);
					Transfer.Value(Binding.SetIndex); Transfer.Value(Binding.BindingIndex);
					Transfer.Value(Binding.Type); Transfer.Value(Binding.ArraySize);
					Transfer.Value(Binding.Scope);
					Transfer.Value(Binding.ResourceShape); Transfer.Value(Binding.ConstantBufferSize);
					Transfer.Check(!Binding.Name.empty() && !Binding.QualifiedName.empty() && !Binding.OwnerName.empty());
					Transfer.Check(IsValidBindingType(Binding.Type)
						&& Binding.Scope <= EShaderParameterBindingScope::Pass && Binding.ArraySize > 0 && Binding.ArraySize <= 1024);
					Transfer.Check(Binding.ResourceShape <= EShaderResourceShape::Last && Binding.ConstantBufferSize <= 16 * 1024 * 1024);
				});
				Transfer.Value(Entry.ParameterSchemaIdentity); Transfer.Value(Entry.ParameterMapIdentity);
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
		constexpr uint64 MaterialCookedProgramMaxBindingsPerStage = 128;

		auto SerializeHash(FArchive& Ar, FXxHash128& Hash) -> void
		{
			Ar << Hash.HashLow << Hash.HashHigh;
		}

		auto SerializeStaticProperties(
			FArchive& Ar, FMaterialStaticProperties& Properties) -> void
		{
			FMaterialStaticProperties Shader = CanonicalizeMaterialShaderProperties(Properties);
			Ar << Shader.GeometryUsage << Shader.PassUsage << Shader.BlendMode << Shader.ShadingModel << Shader.OpacityMaskThreshold;
			Ar << Shader.RefractionMethod << Shader.RefractionDepthBias << Shader.bTwoSided << Shader.bBlendableOutputAlpha;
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
			Ar << Properties.DepthWritePolicy;
		}

		auto TransferShaderReflection(FEntryArchiveTransfer& Transfer, auto& Reflection) -> void
		{
			Transfer.Sequence(Reflection.ResourceBindings, MaterialCookedProgramMaxBindingsPerStage, [&](auto& Binding) {
				Transfer.String(Binding.Name, MaterialCookedProgramMaxStringBytes);
				Transfer.Value(Binding.StageFlags);
				Transfer.Value(Binding.SetIndex);
				Transfer.Value(Binding.BindingIndex);
				Transfer.Value(Binding.Type);
				Transfer.Value(Binding.ArraySize);
				Transfer.Value(Binding.ResourceShape);
				Transfer.Value(Binding.ConstantBufferSize);
				Transfer.Value(Binding.StaticUniform.Slot);
				Transfer.Value(Binding.StaticUniform.ResourceIndex);
				Transfer.Sequence(Binding.ConstantMembers, 2048, [&](auto& Member) {
					Transfer.String(Member.Name, 256);
					Transfer.Value(Member.Offset);
					Transfer.Value(Member.Size);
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
				static_cast<FShaderStageInfo&>(Shader) = Stage.GetMetadata();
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
			FEntryArchiveTransfer Transfer{Ar};
			if (Ar.IsSaving()) TransferShaderReflection(Transfer, Stage->Reflection);
			else TransferShaderReflection(Transfer, Shader.Reflection);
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

		auto SerializeRequirements(FArchive& Ar,
			FMaterialProgramRequirements& Requirements) -> void
		{
			Ar << Requirements.bMaterialView << Requirements.bMaterialPrimitive
				<< Requirements.bCameraPosition << Requirements.bViewport
				<< Requirements.bViewTransforms << Requirements.bObjectTransforms
				<< Requirements.bBoundsCenter << Requirements.bTangentFrame
				<< Requirements.bVertexNormal;
		}

	}

	struct FMaterialCookedMapCodec
	{
		static auto SerializeMap(FArchive& Ar, FMaterialShaderMap& Map, std::vector<FMaterialParameterCollectionLayout>& Collections) -> void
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
			TransferMaterialEntrySet(Transfer, Map.RequiredEntries);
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
			SerializeBoundedSequence(Ar, Map.CompiledShaders, MaterialProgramMaxShaderEntries,
				[](FArchive& Stage, FMaterialCompiledShader& Shader) {
					FEntryArchiveTransfer Transfer{Stage};
					TransferMaterialVariant(Transfer, Shader.Variant);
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
	};

	auto EncodeMaterialCookedMaps(std::span<const std::shared_ptr<FMaterialResource>> Resources, ECookTargetPlatform Platform,
		FByteBuffer& Bytes) -> std::expected<void, std::string>
	{
		FCanonicalMemoryWriter Ar(Bytes, EArchivePurpose::CookedPayload);
		uint32 Magic = MaterialCookedProgramMagic, Version = MaterialCookedMapSchemaVersion;
		Ar << Magic << Version << Platform;
		for (const auto& Resource : Resources)
		{
			const auto& Program = Resource->GetGameThreadShaderMap();
			if (!Program || !Program->GetUniformProgram()) return std::unexpected("Missing cooked material shader map.");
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

	auto DecodeMaterialCookedMap(FByteView Bytes, ECookTargetPlatform Platform, const FMaterialCompilationConfiguration& Key,
		std::vector<FMaterialParameterCollectionLayout>& OutCollections, std::string& OutError) -> std::shared_ptr<const FMaterialShaderMap>
	{
		OutCollections.clear();
		OutError.clear();
		const auto Fail = [&](std::string Message) -> std::shared_ptr<const FMaterialShaderMap> {
			OutError = std::move(Message);
			return {};
		};
		if (Bytes.size() < 24) return Fail("Incomplete material payload.");
		const auto Payload = Bytes.first(Bytes.size() - 16);
		FCanonicalMemoryReader Trailer(Bytes.last(16));
		FXxHash128 Checksum;
		SerializeHash(Trailer, Checksum);
		if (Checksum != FXxHash128::HashBuffer(Payload)) return Fail("Material payload checksum mismatch.");
		FCanonicalMemoryReader Ar(Payload, EArchivePurpose::CookedPayload);
		uint32 Magic{}, Version{};
		ECookTargetPlatform StoredPlatform{};
		Ar << Magic << Version << StoredPlatform;
		if (Magic != MaterialCookedProgramMagic || Version != MaterialCookedMapSchemaVersion || StoredPlatform != Platform)
			return Fail("Incompatible material payload. Recook the material.");
		const auto Target = Platform == ECookTargetPlatform::MacOS ? MetalLibraryShaderTarget : VulkanShaderTarget;
		std::shared_ptr<const FMaterialShaderMap> DecodedMap;
		std::vector<FMaterialParameterCollectionLayout> Collections;
		for (auto Level : SupportedMaterialFeatureLevels)
			for (auto Quality : SupportedMaterialQualityLevels)
			{
				ERHIFeatureLevel StoredLevel{};
				EMaterialQualityLevel StoredQuality{};
				uint64 Size{};
				Ar << StoredLevel << StoredQuality << Size;
				FByteView Section;
				if (Ar.IsError() || StoredLevel != Level || StoredQuality != Quality || Size > MaterialCookedProgramMaxPayloadBytes || !Ar.ReadRegion(Size, Section))
					return Fail("Invalid cooked material configuration record.");
				if (Level != Key.FeatureLevel || Quality != Key.Quality) continue;
				auto Map = std::make_shared<FMaterialShaderMap>();
				FCanonicalMemoryReader Reader(Section, EArchivePurpose::CookedPayload);
				FMaterialCookedMapCodec::SerializeMap(Reader, *Map, Collections);
				if (Reader.IsError()) return Fail(Reader.GetFailure()->Message);
				if (Map->CompilationOutput.bIncludeEditorPasses
					|| Map->CompilationOutput.FeatureLevel != Level || Map->CompilationOutput.Quality != Quality
					|| Map->Target != Target
					|| !std::ranges::all_of(Collections, [](const auto& Collection) {
						return Collection.DefaultPayload.size() == Collection.UniformLayout.UniformPayloadSize;
					})
					|| !std::ranges::all_of(Map->CompiledShaders, [&](const auto& Shader) { return Shader.Stage && Shader.Stage.GetTarget() == Target; })
					|| !ValidateMaterialShaderMap(*Map))
					return Fail("Invalid cooked material shader map or binding contract.");
				const auto Library = GetCookedShaderLibrary();
				if (!Library) return Fail(Library.error());
				if (auto Result = Map->BuildShaderContent(nullptr, &*Library); !Result) return Fail(std::move(Result.error()));
				DecodedMap = std::move(Map);
			}
		if (!RequireArchiveEnd(Ar) || !DecodedMap) return Fail("Missing cooked material configuration.");
		OutCollections = std::move(Collections);
		return DecodedMap;
	}
}
