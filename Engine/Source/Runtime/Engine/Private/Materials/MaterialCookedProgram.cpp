#include "MaterialCookedProgram.h"
#include "MaterialPreshaderSerialization.h"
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
		auto TransferMaterialCompilationEntries(FEntryArchiveTransfer& Transfer, auto& Output) -> void
		{
			Transfer.Value(Output.Domain); Transfer.Value(Output.Quality); Transfer.Value(Output.FeatureLevel); Transfer.Value(Output.bIncludeEditorPasses);
			Transfer.Sequence(Output.Entries, MaterialProgramMaxShaderEntries, [&](auto& Entry) {
				auto& Key = Entry.Shader;
				Transfer.String(Key.ShaderType, 128); Transfer.String(Key.EntryPoint, 128); SerializeRecord(Transfer.Ar, Key.Target, SerializeMaterialTarget);
				Transfer.Value(Key.PermutationId); Transfer.Value(Key.Frequency); Transfer.Value(Key.PassContractVersion);
				Transfer.Value(Key.OutputLayout.Version); Transfer.Value(Key.OutputLayout.Id);
				bool Mesh = Entry.Mesh.has_value(); Transfer.Value(Mesh);
				if (Mesh)
				{
					if constexpr (!std::is_const_v<std::remove_reference_t<decltype(Entry)>>)
						Entry.Mesh.emplace();
					Transfer.String(Entry.Mesh->VertexFactoryType, 128);
					Transfer.Value(Entry.Mesh->MeshPassKey); Transfer.Value(Entry.Mesh->MeshPermutationId);
				}
				else if constexpr (!std::is_const_v<std::remove_reference_t<decltype(Entry)>>) Entry.Mesh.reset();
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

		auto SerializeUniforms(FArchive& Ar, auto& Uniforms) -> void
		{
			auto& Layout = Uniforms.Layout;
			SerializeValues(Ar, Layout.Identity.Version, Layout.Identity.Id, Layout.UniformPayloadSize);
			SerializeRecords(Ar, Layout.Resources, MaterialRenderMaxResourceCount,
				[](FArchive& Field, auto& Dimension) { Field << Dimension; });
			SerializeRecords(Ar, Uniforms.NumericParameters, MaterialProgramMaxReferencedParameterCount,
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

	auto FMaterialCookedMapCodec::SerializeMap(FArchive& Ar, auto& Map, auto& Collections) -> void
	{
		constexpr bool Saving = std::is_const_v<std::remove_reference_t<decltype(Map)>>;
		check(Ar.IsSaving() == Saving);
		auto& Output = Map.CompilationOutput;
		SerializeRecord(Ar, Map.ShaderMapId.Digest, SerializeHash);
		SerializeValues(Ar, Map.PassContractVersion);
		SerializeRecord(Ar, Map.Target, SerializeMaterialTarget);
		SerializeRecord(Ar, Output.StaticProperties, SerializeStaticProperties);
		FEntryArchiveTransfer Transfer{Ar};
		TransferMaterialCompilationEntries(Transfer, Output);
		SerializeRecord(Ar, Output.Requirements, SerializeRequirements);
		FUniformExpressionData Decoded;
		if constexpr (Saving)
			SerializeUniforms(Ar, Map.GetUniformExpressionSet());
		else SerializeUniforms(Ar, Decoded);
		SerializeRecords(Ar, Collections, MaterialParameterCollectionMaxPerMaterial, SerializeCollectionLayout);
		const auto& Layout = Saving ? Map.GetUniformExpressionSet().Layout : Decoded.Layout;
		if constexpr (!Saving) Map.CompiledShaders.resize(Output.Entries.size());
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
			if constexpr (Saving)
			{
				Transfer.Check(Entry.Content.SchemaIdentity == Signature);
				FBinaryWriter Writer;
				Writer.WriteU32(FShaderBindingContent::Version);
				Entry.Content.Write(Writer);
				Transfer.Check(!Writer.HasError());
				Bytes = Writer.TakeBytes();
			}
			SerializeByteBuffer(Ar, Bytes, 8192);
			if constexpr (!Saving)
			{
				if (Ar.IsError()) return;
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
			Transfer.Sequence(Stage.FactorySlots, MaterialProgramMaxShaderEntries, [&](auto& Slot) {
				Transfer.Value(Slot);
				Transfer.Check(Slot < Output.Entries.size());
			});
			SerializeRecord(Ar, Stage.Stage, SerializeShader);
		}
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
			FByteBuffer Payload;
			FCanonicalMemoryWriter Writer(Payload, EArchivePurpose::CookedPayload);
			const auto& Bound = Resource->GetCollectionBindings();
			const std::vector<FMaterialParameterCollectionLayout> Empty;
			SerializeMap(Writer, *Program, Bound ? *Bound : Empty);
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
