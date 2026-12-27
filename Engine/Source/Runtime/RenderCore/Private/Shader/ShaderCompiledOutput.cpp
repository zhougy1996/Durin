#include "ShaderFormat.h"
#include "ShaderCore.h"
#include "Shader/ShaderCompiledOutput.h"

#include "Hash/XxHash.h"
#include "Hash/CanonicalHash.h"
#include "Serialization/BinaryFormat.h"

namespace Durin::ShaderCompiledOutput
{
	namespace
	{
		constexpr uint64 GMaximumCodeBytes = 64ull * 1024ull * 1024ull;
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


		auto IsValidRequest(const FShaderCompileOptions& Options) -> bool
		{
			if ((Options.Target != VulkanShaderTarget && !IsMetalShaderTarget(Options.Target))
				|| Options.EntryPoints.empty()
				|| Options.EntryPoints.size() != Options.Frequencies.size()
				|| Options.EntryPoints.size() > MaximumEntryPoints) return false;
			std::set<std::pair<std::string_view, uint32>> Entries;
			for (size_t Index = 0; Index < Options.EntryPoints.size(); ++Index)
			{
				const std::string_view Name = Options.EntryPoints[Index];
				const uint32 Frequency =
					static_cast<uint32>(Options.Frequencies[Index]);
				if (Name.empty() || Name.size() > GMaximumStringBytes
					|| !IsValidFrequency(Frequency)
					|| !Entries.emplace(Name, Frequency).second) return false;
			}
			return true;
		}

	}

	auto WriteInterface(FBinaryWriter& Writer, const FShaderCode& Shader) -> void
	{
		Writer.WriteU32(static_cast<uint32>(Shader->Descriptors.size()));
		for (const auto& Binding : Shader->Descriptors)
		{
			const uint32 Flags = static_cast<uint32>(Binding.StageFlags);
			const uint32 Type = static_cast<uint32>(Binding.Type);
			Writer.WriteU32(Flags);
			Writer.WriteU32(Binding.SetIndex);
			Writer.WriteU32(Binding.BindingIndex);
			Writer.WriteU32(Type);
			Writer.WriteU32(Binding.ArraySize);
			Writer.WriteU32(static_cast<uint32>(Binding.ResourceShape)); Writer.WriteU32(Binding.ConstantBufferSize);
			Writer.WriteU32(uint32(Binding.StaticUniform.Slot)); Writer.WriteU32(Binding.StaticUniform.ResourceIndex);
			Writer.WriteU64(Binding.LayoutHash);
		}
		Writer.WriteU32(Shader->PlatformDataVersion);
		Writer.WriteU64(Shader->PlatformData.GetSize());
		Writer.WriteBytes(Shader->PlatformData.GetBytes());
		Writer.WriteU64(Shader.GetShaderIdentity().HashLow); Writer.WriteU64(Shader.GetShaderIdentity().HashHigh);
	}

	auto ReadInterface(FBinaryReader& Reader, FShaderStageBuilder& Shader) -> std::expected<FXxHash128, std::string>
	{
		uint32 BindingCount = 0;
		if (!Reader.ReadU32(BindingCount)
			|| BindingCount > GMaximumDescriptors)
			return std::unexpected(std::string("Shader payload binding count is invalid."));
		if (BindingCount > Reader.GetRemainingBytes() / (9 * sizeof(uint32) + sizeof(uint64))) return std::unexpected("Truncated shader interface");
		Shader.Descriptors.reserve(BindingCount);
		for (uint32 BindingIndex = 0; BindingIndex < BindingCount;
			++BindingIndex)
		{
			FShaderDescriptor Binding;
			uint32 Flags = 0;
			uint32 Type = 0;
			if (!Reader.ReadU32(Flags)
				|| !Reader.ReadU32(Binding.SetIndex)
				|| !Reader.ReadU32(Binding.BindingIndex)
				|| !Reader.ReadU32(Type)
				|| !Reader.ReadU32(Binding.ArraySize)
				|| !IsValidStageFlags(Flags)
				|| !IsValidBindingType(Type))
				return std::unexpected(std::string("Shader payload physical interface is invalid."));
			Binding.StageFlags = static_cast<EShaderStageFlags>(Flags);
			Binding.Type = static_cast<ERHIBindingType>(Type);
			uint32 StaticSlot = 0, Shape = 0;
			if (!Reader.ReadU32(Shape) || !IsValidDescriptorShape(Binding.Type, Shape)
				|| !Reader.ReadU32(Binding.ConstantBufferSize)
				|| !Reader.ReadU32(StaticSlot) || StaticSlot > uint32(ERHIUniformBufferStaticSlot::Count)
				|| !Reader.ReadU32(Binding.StaticUniform.ResourceIndex) || Binding.ConstantBufferSize > 16 * 1024 * 1024
				|| !Reader.ReadU64(Binding.LayoutHash)) return std::unexpected("Invalid physical descriptor");
			Binding.StaticUniform.Slot = ERHIUniformBufferStaticSlot(StaticSlot);
			Binding.ResourceShape = static_cast<EShaderResourceShape>(Shape);
			Shader.Descriptors.push_back(std::move(Binding));
		}

		uint64 MetadataSize = 0; FByteBuffer Metadata; FXxHash128 ShaderIdentity{};
		if (!Reader.ReadU32(Shader.PlatformDataVersion) || !Reader.ReadU64(MetadataSize)
			|| !Reader.ReadBytes(Metadata, MetadataSize, ShaderFormat::MaximumMetadataBytes)
			|| !Reader.ReadU64(ShaderIdentity.HashLow) || !Reader.ReadU64(ShaderIdentity.HashHigh))
			return std::unexpected(std::string("Shader payload physical interface is invalid."));
		Shader.PlatformData = FSharedByteBuffer::Take(std::move(Metadata));
		return ShaderIdentity;
	}

	auto ReadTarget(FBinaryReader& Reader, FShaderTargetIdentity& Target) -> bool
	{
		uint32 Platform, Backend, Intermediate, Output;
		FXxHash128 Digest;
		if (!Reader.ReadU32(Platform) || !Reader.ReadU32(Backend)
			|| !Reader.ReadU32(Intermediate) || !Reader.ReadU32(Output)
			|| !Reader.ReadU64(Digest.HashLow) || !Reader.ReadU64(Digest.HashHigh)) return false;
		Target = {EShaderTargetPlatform(Platform), EShaderRuntimeBackend(Backend),
			EShaderCodeFormat(Intermediate), EShaderCodeFormat(Output), Digest};
		return true;
	}
	auto Encode(
		const FShaderCompileOptions& Options,
		const FShaderCompilerResult& Output,
		FByteBuffer& OutBytes, ECodeStorage Storage) -> FShaderOperationResult
	{
		OutBytes.clear();
		if (!Output || !IsValidRequest(Options)
			|| Output.CompiledShaders.size() != Options.EntryPoints.size())
			return std::unexpected(std::string("Shader payload request or output count is invalid."));

		FBinaryWriter Writer;
		Writer.WriteU32(PayloadMagic);
		Writer.WriteU32(PayloadSchemaVersion);
		Writer.WriteU32(BinaryFormatMarker);
		Writer.WriteU32(uint32(Storage));
		WriteTarget(Writer, Options.Target);
		Writer.WriteU32(static_cast<uint32>(Output.CompiledShaders.size()));
		for (size_t Index = 0; Index < Output.CompiledShaders.size(); ++Index)
		{
			const FShaderCode& Shader = Output.CompiledShaders[Index].GetShaderCode();
			if (!Shader || Shader.GetCode().IsEmpty() || Shader.GetTarget() != Options.Target
				|| Shader->SourceEntryPoint != Options.EntryPoints[Index]
				|| Shader->Frequency != Options.Frequencies[Index]
				|| Shader->SourceEntryPoint.empty()
				|| Shader->BinaryEntryPoint.empty()
				|| Shader->SourceEntryPoint.size() > GMaximumStringBytes
				|| Shader->BinaryEntryPoint.size() > GMaximumStringBytes
				|| Shader->DebugName.size() > GMaximumStringBytes
				|| Shader->Descriptors.size() > GMaximumDescriptors)
				return std::unexpected(std::string("Shader payload contains invalid compiled output."));

			Writer.WriteString(Shader->SourceEntryPoint);
			Writer.WriteString(Shader->BinaryEntryPoint);
			Writer.WriteU32(static_cast<uint32>(Shader->Frequency));
			Writer.WriteU32(uint32(Shader.GetCodeFormat()));
			for (uint32 Axis : Shader->ComputeThreadGroupSize) Writer.WriteU32(Axis);
			Writer.WriteString(Shader->DebugName);
			Writer.WriteU64(Shader.GetCodeHash().HashLow);
			Writer.WriteU64(Shader.GetCodeHash().HashHigh);
			if (Storage == ECodeStorage::Inline)
			{
				Writer.WriteU64(static_cast<uint64>(Shader.GetCode().size()));
				Writer.WriteBytes(Shader.GetCode());
			}
			if (Storage == ECodeStorage::Inline)
			{
				if (auto Result = Output.CompiledShaders[Index].WriteDescriptor(Writer); !Result) return Result;
			}
			else WriteInterface(Writer, Shader);
		}
		if (Writer.GetBytes().size() > MaximumValueBytes)
			return std::unexpected(std::string("Shader payload exceeds its DDC value limit."));
		OutBytes = Writer.TakeBytes();
		return {};
	}

	template<bool bInlineCode, typename TStage>
	static auto DecodeStages(
		FByteView Bytes,
		const FShaderCompileOptions& Options,
		std::vector<TStage>& OutStages) -> FShaderOperationResult
	{
		OutStages.clear();
		if (Bytes.empty() || Bytes.size() > MaximumValueBytes
			|| !IsValidRequest(Options))
			return std::unexpected(std::string("Shader payload request or byte count is invalid."));

		FBinaryReader Reader(Bytes);
		uint32 Storage = 0;
		uint32 EntryCount = 0;
		FShaderTargetIdentity Target;
		uint32 Magic = 0, Schema = 0, Marker = 0;
		if (!Reader.ReadU32(Magic) || !Reader.ReadU32(Schema)
			|| !Reader.ReadU32(Marker)
			|| Magic != PayloadMagic || Schema != PayloadSchemaVersion
			|| Marker != BinaryFormatMarker
			|| !Reader.ReadU32(Storage) || Storage != uint32(bInlineCode ? ECodeStorage::Inline : ECodeStorage::Shared)
			|| !ReadTarget(Reader, Target) || Target != Options.Target
			|| !Reader.ReadU32(EntryCount)
			|| EntryCount != Options.EntryPoints.size()
			|| EntryCount > MaximumEntryPoints)
			return std::unexpected(std::string("Shader payload header is incompatible or malformed."));

		std::vector<TStage> Candidate;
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
				|| !Reader.ReadU32(Frequency) || !Reader.ReadU32(Format)
				|| !Reader.ReadU32(Shader.ComputeThreadGroupSize[0])
				|| !Reader.ReadU32(Shader.ComputeThreadGroupSize[1])
				|| !Reader.ReadU32(Shader.ComputeThreadGroupSize[2])
				|| Format != uint32(Target.OutputFormat)
				|| !Reader.ReadString(Shader.DebugName, GMaximumStringBytes)
				|| !Reader.ReadU64(HashLow) || !Reader.ReadU64(HashHigh)
				|| !IsValidFrequency(Frequency)
				|| Frequency != static_cast<uint32>(Options.Frequencies[Index])
				|| Shader.SourceEntryPoint != Options.EntryPoints[Index]
				|| Shader.BinaryEntryPoint.empty())
				return std::unexpected(std::string("Shader payload entry identity is invalid."));
			Shader.Frequency = static_cast<EShaderFrequency>(Frequency);
			Shader.Target = Target;
			Shader.CodeFormat = EShaderCodeFormat(Format);
			if constexpr (bInlineCode)
			{
				uint64 CodeBytes = 0;
				FByteBuffer Code;
				if (!Reader.ReadU64(CodeBytes) || !Reader.ReadBytes(Code, CodeBytes, GMaximumCodeBytes))
					return std::unexpected(std::string("Shader payload code is invalid."));
				Shader.Code = FSharedByteBuffer::Take(std::move(Code));
			}

			if constexpr (bInlineCode)
			{
				auto Stage = FShaderCompilerOutput::ReadDescriptor(Reader, std::move(Shader), {HashLow, HashHigh});
				if (!Stage) return std::unexpected(Stage.error());
				Candidate.push_back(std::move(*Stage));
			}
			else
			{
				auto Identity = ReadInterface(Reader, Shader);
				if (!Identity) return std::unexpected(Identity.error());
				auto Stage = ShaderFormat::DecodeShaderMetadata(std::move(Shader), {HashLow, HashHigh}, *Identity);
				if (!Stage) return std::unexpected(Stage.error());
				Candidate.push_back(std::move(*Stage));
			}
		}
		if (!Reader.IsAtEnd())
			return std::unexpected(std::string("Shader payload contains trailing bytes."));
		OutStages = std::move(Candidate);
		return {};
	}

	auto Decode(FByteView Bytes, const FShaderCompileOptions& Options, FShaderCompilerResult& OutOutput) -> FShaderOperationResult
	{
		OutOutput = {};
		auto Result = DecodeStages<true>(Bytes, Options, OutOutput.CompiledShaders);
		if (Result) OutOutput.Status = EShaderBuildStatus::Ok;
		return Result;
	}

	auto DecodeMetadata(FByteView Bytes, const FShaderCompileOptions& Options, std::vector<FShaderCode>& OutStages) -> FShaderOperationResult
	{
		return DecodeStages<false>(Bytes, Options, OutStages);
	}
}

namespace Durin
{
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

	auto FShaderCompilerOutput::BindParameters(std::initializer_list<std::span<const FShaderParameterField>> Owners) const
		-> std::expected<std::vector<FShaderParameterMatch>, std::string>
	{
		const auto& Map = Parameters->ParameterMap;
		const auto& Facts = Shader->Descriptors;
		std::vector<FShaderParameterMatch> Matches;
		Matches.reserve(Map.size());
		std::vector<bool> Claimed(Map.size());
		uint32 Next = 0;
		for (const auto& Field : Owners | std::views::join)
		{
			const auto Index = Next++;
			const auto It = Map.find(Field.ShaderName);
			if (It == Map.end())
			{
				if (Field.bOptional) continue;
				return std::unexpected("Missing required shader parameter " + Field.QualifiedName);
			}
			const auto& [Allocation, FactIndex] = It->second;
			if (Allocation.Type != Field.Type || Allocation.Size != Field.ArraySize)
				return std::unexpected("Incompatible shader parameter " + Field.QualifiedName);
			if (Claimed[FactIndex]) return std::unexpected("Duplicate shader parameter " + Field.ShaderName);
			Claimed[FactIndex] = true;
			const auto& Fact = Facts[FactIndex];
			if (Fact.StaticUniform != Field.StaticUniform
				|| (Field.ResourceShape != EShaderResourceShape::Unknown && Fact.ResourceShape != Field.ResourceShape)
				|| (Field.ConstantBufferSize && (Fact.ConstantBufferSize != Field.ConstantBufferSize
					|| Fact.LayoutHash != ShaderFormat::ConstantLayoutHash(Field.ConstantBufferSize, Field.ConstantMembers))))
				return std::unexpected("Incompatible shader resource layout " + Field.QualifiedName);
			Matches.push_back({Index, Allocation});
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

	auto FShaderCompilerOutput::WriteDescriptor(FBinaryWriter& Writer) const -> FShaderOperationResult
	{
		ShaderCompiledOutput::WriteInterface(Writer, Shader);
		std::vector<std::string_view> Names(Shader->Descriptors.size());
		for (const auto& [Name, Entry] : Parameters->ParameterMap) Names[Entry.FactIndex] = Name;
		for (const auto Name : Names) Writer.WriteString(Name);
		Writer.WriteU64(OutputHash.HashLow);
		Writer.WriteU64(OutputHash.HashHigh);
		if (Writer.HasError()) return std::unexpected("Shader output exceeds the descriptor limit");
		return {};
	}

	auto FShaderCompilerOutput::ReadDescriptor(FBinaryReader& Reader, FShaderStageBuilder Input, FXxHash128 CodeHash)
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
		if (!Reader.ReadU64(Expected.HashLow) || !Reader.ReadU64(Expected.HashHigh))
			return std::unexpected("Missing shader output hash");
		auto Stage = ShaderFormat::DecodeShaderCode(std::move(Input), CodeHash, *Identity);
		if (!Stage) return std::unexpected(Stage.error());
		FShaderCompilerOutput Output(std::move(*Stage), std::move(Map));
		if (Output.OutputHash != Expected) return std::unexpected("Shader output hash mismatch");
		return Output;
	}
}
