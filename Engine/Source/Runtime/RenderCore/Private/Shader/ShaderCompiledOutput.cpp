#include "ShaderFormat.h"
#include "ShaderCore.h"
#include "Shader/ShaderCompiledOutput.h"
#include "ShaderLibraryMetadata.h"

#include "Hash/XxHash.h"
#include "Hash/CanonicalHash.h"
#include "Serialization/BinaryFormat.h"
#include "Serialization/MemoryArchive.h"

namespace Durin::ShaderCompiledOutput
{
	namespace
	{
		constexpr uint32 SharedCodeStorage = 1;
		constexpr uint32 GMaximumDescriptors = 65536;
		constexpr uint64 GMaximumStringBytes = 32768;
		auto IsValidFrequency(uint32 Value) -> bool
		{
			return Value < static_cast<uint32>(EShaderFrequency::Count);
		}

		auto IsValidStageFlags(uint32 Value) -> bool
		{
			constexpr uint32 Mask = static_cast<uint32>(EShaderStageFlags::Vertex)
				| static_cast<uint32>(EShaderStageFlags::Fragment)
				| static_cast<uint32>(EShaderStageFlags::Compute)
				| static_cast<uint32>(EShaderStageFlags::Geometry);
			return (Value & ~Mask) == 0;
		}

	}

#if DURIN_WITH_EDITOR
	// Session options, shared outputs and cooked payloads share this field order.
	auto WriteTarget(FMemoryWriter& Writer, const FShaderTargetIdentity& Target) -> void
	{
		Writer.WriteInteger(uint32(Target.Platform));
		Writer.WriteInteger(uint32(Target.Backend));
		Writer.WriteInteger(uint32(Target.IntermediateFormat));
		Writer.WriteInteger(uint32(Target.OutputFormat));
		Writer.WriteInteger<uint64>(Target.SettingsDigest.HashLow);
		Writer.WriteInteger<uint64>(Target.SettingsDigest.HashHigh);
	}
#endif

	auto WriteInterface(FMemoryWriter& Writer, const FShaderCode& Shader) -> void
	{
		Writer.WriteInteger<uint32>(static_cast<uint32>(Shader->Descriptors.size()));
		for (const auto& Binding : Shader->Descriptors)
		{
			const uint32 Flags = static_cast<uint32>(Binding.StageFlags);
			const uint32 Type = static_cast<uint32>(Binding.Type);
			Writer.WriteInteger<uint32>(Flags);
			Writer.WriteInteger<uint32>(Binding.SetIndex);
			Writer.WriteInteger<uint32>(Binding.BindingIndex);
			Writer.WriteInteger<uint32>(Type);
			Writer.WriteInteger<uint32>(Binding.ArraySize);
			Writer.WriteInteger(static_cast<uint32>(Binding.ResourceShape)); Writer.WriteInteger<uint32>(Binding.ConstantBufferSize);
			Writer.WriteInteger(uint32(Binding.StaticUniform.Slot)); Writer.WriteInteger<uint32>(Binding.StaticUniform.ResourceIndex);
			Writer.WriteInteger<uint64>(Binding.LayoutHash);
		}
		Writer.WriteInteger<uint32>(Shader->PlatformDataVersion);
		Writer.WriteInteger<uint64>(Shader->PlatformData.GetSize());
		Writer.WriteBytes(Shader->PlatformData.GetBytes());
		Writer.WriteInteger<uint64>(Shader.GetShaderIdentity().HashLow); Writer.WriteInteger<uint64>(Shader.GetShaderIdentity().HashHigh);
	}

	auto ReadInterface(FMemoryReader& Reader, FShaderStageBuilder& Shader) -> std::expected<FXxHash128, std::string>
	{
		uint32 BindingCount = 0;
		if (!Reader.ReadInteger<uint32>(BindingCount)
			|| BindingCount > GMaximumDescriptors)
			return std::unexpected(std::string("Shader payload binding count is invalid."));
		if (BindingCount > Reader.GetRemainingPayloadBytes() / (9 * sizeof(uint32) + sizeof(uint64))) return std::unexpected("Truncated shader interface");
		Shader.Descriptors.reserve(BindingCount);
		for (uint32 BindingIndex = 0; BindingIndex < BindingCount;
			++BindingIndex)
		{
			FShaderDescriptor Binding;
			uint32 Flags = 0;
			uint32 Type = 0;
			if (!Reader.ReadInteger<uint32>(Flags)
				|| !Reader.ReadInteger<uint32>(Binding.SetIndex)
				|| !Reader.ReadInteger<uint32>(Binding.BindingIndex)
				|| !Reader.ReadInteger<uint32>(Type)
				|| !Reader.ReadInteger<uint32>(Binding.ArraySize)
				|| !IsValidStageFlags(Flags)
				|| !IsValidBindingType(Type))
				return std::unexpected(std::string("Shader payload physical interface is invalid."));
			Binding.StageFlags = static_cast<EShaderStageFlags>(Flags);
			Binding.Type = static_cast<ERHIBindingType>(Type);
			uint32 StaticSlot = 0, Shape = 0;
			if (!Reader.ReadInteger<uint32>(Shape) || !IsValidDescriptorShape(Binding.Type, Shape)
				|| !Reader.ReadInteger<uint32>(Binding.ConstantBufferSize)
				|| !Reader.ReadInteger<uint32>(StaticSlot) || StaticSlot > uint32(ERHIUniformBufferStaticSlot::Count)
				|| !Reader.ReadInteger<uint32>(Binding.StaticUniform.ResourceIndex) || Binding.ConstantBufferSize > 16 * 1024 * 1024
				|| !Reader.ReadInteger<uint64>(Binding.LayoutHash)) return std::unexpected("Invalid physical descriptor");
			Binding.StaticUniform.Slot = ERHIUniformBufferStaticSlot(StaticSlot);
			Binding.ResourceShape = static_cast<EShaderResourceShape>(Shape);
			Shader.Descriptors.push_back(std::move(Binding));
		}

		uint64 MetadataSize = 0; FByteBuffer Metadata; FXxHash128 ShaderIdentity{};
		if (!Reader.ReadInteger<uint32>(Shader.PlatformDataVersion) || !Reader.ReadInteger<uint64>(MetadataSize)
			|| !Reader.ReadBuffer(Metadata, MetadataSize, ShaderFormat::MaximumMetadataBytes)
			|| !Reader.ReadInteger<uint64>(ShaderIdentity.HashLow) || !Reader.ReadInteger<uint64>(ShaderIdentity.HashHigh))
			return std::unexpected(std::string("Shader payload physical interface is invalid."));
		Shader.PlatformData = FSharedByteBuffer::Take(std::move(Metadata));
		return ShaderIdentity;
	}

	auto ReadTarget(FMemoryReader& Reader, FShaderTargetIdentity& Target) -> bool
	{
		uint32 Platform, Backend, Intermediate, Output;
		FXxHash128 Digest;
		if (!Reader.ReadInteger<uint32>(Platform) || !Reader.ReadInteger<uint32>(Backend)
			|| !Reader.ReadInteger<uint32>(Intermediate) || !Reader.ReadInteger<uint32>(Output)
			|| !Reader.ReadInteger<uint64>(Digest.HashLow) || !Reader.ReadInteger<uint64>(Digest.HashHigh)) return false;
		Target = {EShaderTargetPlatform(Platform), EShaderRuntimeBackend(Backend),
			EShaderCodeFormat(Intermediate), EShaderCodeFormat(Output), Digest};
		return true;
	}

#if DURIN_WITH_EDITOR
	auto EncodeMetadata(const FShaderTargetIdentity& Target, std::span<const FShaderCode> Resources,
		FByteBuffer& OutBytes) -> FShaderOperationResult
	{
		OutBytes.clear();
		if (Resources.empty() || Resources.size() > MaximumEntryPoints)
			return std::unexpected(std::string("Shader payload request or output count is invalid."));

		FByteBuffer WriterStorage;
		FMemoryWriter Writer(WriterStorage);
		Writer.WriteInteger<uint32>(PayloadMagic);
		Writer.WriteInteger<uint32>(PayloadSchemaVersion);
		Writer.WriteInteger<uint32>(BinaryFormatMarker);
		Writer.WriteInteger<uint32>(SharedCodeStorage);
		WriteTarget(Writer, Target);
		Writer.WriteInteger<uint32>(static_cast<uint32>(Resources.size()));
		for (const FShaderCode& Shader : Resources)
		{
			if (!Shader || Shader.GetCode().IsEmpty() || Shader.GetTarget() != Target
				|| Shader->SourceEntryPoint.empty()
				|| Shader->BinaryEntryPoint.empty()
				|| Shader->SourceEntryPoint.size() > GMaximumStringBytes
				|| Shader->BinaryEntryPoint.size() > GMaximumStringBytes
				|| Shader->DebugName.size() > GMaximumStringBytes
				|| Shader->Descriptors.size() > GMaximumDescriptors)
				return std::unexpected(std::string("Shader payload contains invalid compiled output."));

			Writer.WriteString(Shader->SourceEntryPoint);
			Writer.WriteString(Shader->BinaryEntryPoint);
			Writer.WriteInteger(static_cast<uint32>(Shader->Frequency));
			Writer.WriteInteger<uint32>(uint32(Shader.GetCodeFormat()));
			for (uint32 Axis : Shader->ComputeThreadGroupSize) Writer.WriteInteger<uint32>(Axis);
			Writer.WriteString(Shader->DebugName);
			Writer.WriteInteger<uint64>(Shader.GetCodeHash().HashLow);
			Writer.WriteInteger<uint64>(Shader.GetCodeHash().HashHigh);
			WriteInterface(Writer, Shader);
		}
		if (WriterStorage.size() > MaximumValueBytes)
			return std::unexpected(std::string("Shader payload exceeds its size limit."));
		OutBytes = std::move(WriterStorage);
		return {};
	}
#endif

	auto DecodeMetadata(FByteView Bytes, const FShaderTargetIdentity& ExpectedTarget,
		std::vector<FShaderCode>& OutStages) -> FShaderOperationResult
	{
		OutStages.clear();
		if (Bytes.empty() || Bytes.size() > MaximumValueBytes)
			return std::unexpected(std::string("Shader payload request or byte count is invalid."));

		FMemoryReader Reader(Bytes);
		uint32 Storage = 0;
		uint32 EntryCount = 0;
		FShaderTargetIdentity Target;
		uint32 Magic = 0, Schema = 0, Marker = 0;
		if (!Reader.ReadInteger<uint32>(Magic) || !Reader.ReadInteger<uint32>(Schema)
			|| !Reader.ReadInteger<uint32>(Marker)
			|| Magic != PayloadMagic || Schema != PayloadSchemaVersion
			|| Marker != BinaryFormatMarker
			|| !Reader.ReadInteger<uint32>(Storage) || Storage != SharedCodeStorage
			|| !ReadTarget(Reader, Target) || Target != ExpectedTarget
			|| !Reader.ReadInteger<uint32>(EntryCount)
			|| !EntryCount
			|| EntryCount > MaximumEntryPoints)
			return std::unexpected(std::string("Shader payload header is incompatible or malformed."));

		std::vector<FShaderCode> Candidate;
		Candidate.reserve(EntryCount);
		for (uint32 Index = 0; Index < EntryCount; ++Index)
		{
			FShaderStageBuilder Shader;
			uint32 Frequency = 0;
			uint32 Format = 0;
			uint64 HashLow = 0;
			uint64 HashHigh = 0;
			if (!Reader.ReadString(Shader.SourceEntryPoint, GMaximumStringBytes)
				|| !Reader.ReadString(Shader.BinaryEntryPoint, GMaximumStringBytes)
				|| !Reader.ReadInteger<uint32>(Frequency) || !Reader.ReadInteger<uint32>(Format)
				|| !Reader.ReadInteger<uint32>(Shader.ComputeThreadGroupSize[0])
				|| !Reader.ReadInteger<uint32>(Shader.ComputeThreadGroupSize[1])
				|| !Reader.ReadInteger<uint32>(Shader.ComputeThreadGroupSize[2])
				|| Format != uint32(Target.OutputFormat)
				|| !Reader.ReadString(Shader.DebugName, GMaximumStringBytes)
				|| !Reader.ReadInteger<uint64>(HashLow) || !Reader.ReadInteger<uint64>(HashHigh)
				|| !IsValidFrequency(Frequency)
				|| Shader.SourceEntryPoint.empty()
				|| Shader.BinaryEntryPoint.empty())
				return std::unexpected(std::string("Shader payload entry identity is invalid."));
			Shader.Frequency = static_cast<EShaderFrequency>(Frequency);
			Shader.Target = Target;
			Shader.CodeFormat = EShaderCodeFormat(Format);
			auto Identity = ReadInterface(Reader, Shader);
			if (!Identity) return std::unexpected(Identity.error());
			auto Stage = ShaderFormat::DecodeShaderMetadata(std::move(Shader), {HashLow, HashHigh}, *Identity);
			if (!Stage) return std::unexpected(Stage.error());
			Candidate.push_back(std::move(*Stage));
		}
		if (!Reader.IsAtEnd())
			return std::unexpected(std::string("Shader payload contains trailing bytes."));
		OutStages = std::move(Candidate);
		return {};
	}
}

namespace Durin
{
	auto FShaderParameterField::MatchesLayout(const FShaderDescriptor& Descriptor) const -> bool
	{
		return StaticUniform == Descriptor.StaticUniform
			&& (ResourceShape == EShaderResourceShape::Unknown || ResourceShape == Descriptor.ResourceShape)
			&& (!ConstantBufferSize || (ConstantBufferSize == Descriptor.ConstantBufferSize
				&& Descriptor.LayoutHash == ShaderFormat::ConstantLayoutHash(ConstantBufferSize, ConstantMembers)));
	}

#if DURIN_WITH_EDITOR
	FShaderCompilerOutput::FShaderCompilerOutput(FShaderCode Code, std::shared_ptr<const FShaderParameterMap> Map)
		: Shader(std::move(Code)), Parameters(std::move(Map))
	{
		FXxHash128Builder Hash;
		UpdateCanonicalHash(Hash, Shader.GetCodeHash());
		UpdateCanonicalHash(Hash, Shader.GetTarget().OutputFormat);
		UpdateCanonicalHash(Hash, Shader->Frequency);
		UpdateCanonicalHashString(Hash, Shader->SourceEntryPoint);
		UpdateCanonicalHash(Hash, uint32(Parameters->ParameterMap.size()));
		Parameters->ForEachParameter([&](const auto& Name, const auto& Allocation) {
			UpdateCanonicalHashString(Hash, Name);
			UpdateCanonicalHash(Hash, Allocation.SetIndex);
			UpdateCanonicalHash(Hash, Allocation.BaseIndex);
			UpdateCanonicalHash(Hash, Allocation.Size);
			UpdateCanonicalHash(Hash, Allocation.Type);
		});
		OutputHash = Hash.Finalize();
	}

	auto FShaderCompilerOutput::BindParameters(FShaderBindingOwners Owners) const
		-> std::expected<std::vector<FShaderBindingContent::FMember>, std::string>
	{
		const auto& Map = Parameters->ParameterMap;
		const auto& Facts = Shader->Descriptors;
		std::vector<FShaderBindingContent::FMember> Matches;
		Matches.reserve(Map.size());
		std::vector<bool> Claimed(Map.size());
		uint32 Next = 0;
		for (const auto* Fields : Owners.InOrder())
		{
			for (const auto& Field : *Fields)
			{
				const auto Index = Next++;
				const auto It = Map.find(Field.ShaderName);
				if (It == Map.end())
				{
					if (Field.bOptional) continue;
					return std::unexpected("Missing required shader parameter " + Field.QualifiedName);
				}
				const auto& [Allocation, FactIndex] = It->second;
				if (Allocation.Type != GetBindingType(Field.Type) || Allocation.Size != Field.ArraySize)
					return std::unexpected("Incompatible shader parameter " + Field.QualifiedName);
				if (Claimed[FactIndex]) return std::unexpected("Duplicate shader parameter " + Field.ShaderName);
				Claimed[FactIndex] = true;
				const auto& Fact = Facts[FactIndex];
				if (!Field.MatchesLayout(Fact))
					return std::unexpected("Incompatible shader resource layout " + Field.QualifiedName);
				Matches.push_back({Index, Field.Type, Allocation.SetIndex, Allocation.BaseIndex, Allocation.Size});
			}
		}
		if (Matches.size() != Map.size()) return std::unexpected("Unclaimed shader parameter allocation");
		return Matches;
	}

	auto FShaderCompilerOutput::Finalize(FShaderCodeBuilder Input)
		-> std::expected<FShaderCompilerOutput, std::string>
	{
		if (Input.SourceEntryPoint.empty()) return std::unexpected("Missing shader entry point");
		auto Map = std::make_shared<FShaderParameterMap>();
		auto Names = std::move(Input.ParameterNames);
		if (Names.size() != Input.Descriptors.size()) return std::unexpected("Missing shader parameter names");
		auto Stage = ShaderFormat::FinalizeShaderCode(std::move(Input));
		if (!Stage) return std::unexpected(Stage.error());
		for (size_t I = 0; I < Names.size(); ++I)
			if (auto Result = Map->AddParameterAllocation(Names[I], (*Stage)->Descriptors[I]); !Result)
				return std::unexpected(Result.error());
		return FShaderCompilerOutput(std::move(*Stage), std::move(Map));
	}

	auto FShaderCompilerOutput::FinalizeMetalLibrary(FSharedByteBuffer Library) const
		-> std::expected<FShaderCompilerOutput, std::string>
	{
		auto Stage = ShaderFormat::FinalizeMetalLibrary(Shader, std::move(Library));
		if (!Stage) return std::unexpected(Stage.error());
		return FShaderCompilerOutput(std::move(*Stage), Parameters);
	}

	auto FShaderCompilerOutput::WriteDescriptor(FMemoryWriter& Writer) const -> FShaderOperationResult
	{
		ShaderCompiledOutput::WriteInterface(Writer, Shader);
		std::vector<std::string_view> Names(Shader->Descriptors.size());
		for (const auto& [Name, Entry] : Parameters->ParameterMap) Names[Entry.FactIndex] = Name;
		for (const auto Name : Names) Writer.WriteString(Name);
		Writer.WriteInteger<uint64>(OutputHash.HashLow);
		Writer.WriteInteger<uint64>(OutputHash.HashHigh);
		if (Writer.IsError()) return std::unexpected("Shader output exceeds the descriptor limit");
		return {};
	}

	auto FShaderCompilerOutput::ReadDescriptor(FMemoryReader& Reader, FShaderStageBuilder Input, FXxHash128 CodeHash)
		-> std::expected<FShaderCompilerOutput, std::string>
	{
		auto Map = std::make_shared<FShaderParameterMap>();
		auto Identity = ShaderCompiledOutput::ReadInterface(Reader, Input);
		if (!Identity) return std::unexpected(Identity.error());
		for (const auto& Descriptor : Input.Descriptors)
		{
			std::string Name;
			if (!Reader.ReadString(Name, ShaderCompiledOutput::GMaximumStringBytes)) return std::unexpected("Invalid parameter name");
			if (auto Result = Map->AddParameterAllocation(Name, Descriptor); !Result) return std::unexpected(Result.error());
		}
		FXxHash128 Expected;
		if (!Reader.ReadInteger<uint64>(Expected.HashLow) || !Reader.ReadInteger<uint64>(Expected.HashHigh))
			return std::unexpected("Missing shader output hash");
		auto Stage = ShaderFormat::DecodeShaderCode(std::move(Input), CodeHash, *Identity);
		if (!Stage) return std::unexpected(Stage.error());
		FShaderCompilerOutput Output(std::move(*Stage), std::move(Map));
		if (Output.OutputHash != Expected) return std::unexpected("Shader output hash mismatch");
		return Output;
	}
#endif
}
