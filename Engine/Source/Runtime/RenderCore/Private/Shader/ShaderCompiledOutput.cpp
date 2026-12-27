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
		constexpr uint32 GMaximumReflectionEntries = 65536;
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

		auto WriteInterface(FBinaryWriter& Writer, const FShaderCode& Shader) -> FShaderOperationResult
		{
			Writer.WriteU32(static_cast<uint32>(
				Shader->Reflection.ResourceBindings.size()));
			for (const FShaderResourceBinding& Binding
				: Shader->Reflection.ResourceBindings)
			{
				const uint32 Flags = static_cast<uint32>(Binding.StageFlags);
				const uint32 Type = static_cast<uint32>(Binding.Type);
				if (Binding.Name.size() > GMaximumStringBytes)
					return std::unexpected(std::string("Shader payload resource reflection is invalid."));
				Writer.WriteString(Binding.Name);
				Writer.WriteU32(Flags);
				Writer.WriteU32(Binding.SetIndex);
				Writer.WriteU32(Binding.BindingIndex);
				Writer.WriteU32(Type);
				Writer.WriteU32(Binding.ArraySize);
				Writer.WriteU32(static_cast<uint32>(Binding.ResourceShape)); Writer.WriteU32(Binding.ConstantBufferSize);
				Writer.WriteU32(uint32(Binding.StaticUniform.Slot)); Writer.WriteU32(Binding.StaticUniform.ResourceIndex);
				Writer.WriteU32(static_cast<uint32>(Binding.ConstantMembers.size()));
				for (const auto& M : Binding.ConstantMembers) {
					Writer.WriteString(M.Name); Writer.WriteU32(M.Offset); Writer.WriteU32(M.Size);
				}
			}
			Writer.WriteU32(Shader->PlatformDataVersion);
			Writer.WriteU64(Shader->PlatformData.GetSize());
			Writer.WriteBytes(Shader->PlatformData.GetBytes());
			Writer.WriteU64(Shader.GetShaderIdentity().HashLow); Writer.WriteU64(Shader.GetShaderIdentity().HashHigh);
			return {};
		}

		auto ReadInterface(FBinaryReader& Reader, FShaderCodeBuilder& Shader,
			auto&& OnBinding) -> std::expected<FXxHash128, std::string>
		{
			uint32 BindingCount = 0;
			if (!Reader.ReadU32(BindingCount)
				|| BindingCount > GMaximumReflectionEntries)
				return std::unexpected(std::string("Shader payload binding count is invalid."));
			Shader.Reflection.ResourceBindings.reserve(BindingCount);
			for (uint32 BindingIndex = 0; BindingIndex < BindingCount;
				++BindingIndex)
			{
				FShaderResourceBinding Binding;
				uint32 Flags = 0;
				uint32 Type = 0;
				if (!Reader.ReadString(Binding.Name, GMaximumStringBytes)
					|| !Reader.ReadU32(Flags)
					|| !Reader.ReadU32(Binding.SetIndex)
					|| !Reader.ReadU32(Binding.BindingIndex)
					|| !Reader.ReadU32(Type)
					|| !Reader.ReadU32(Binding.ArraySize)
					|| !IsValidStageFlags(Flags)
					|| !IsValidBindingType(Type))
					return std::unexpected(std::string("Shader payload resource reflection is invalid."));
				Binding.StageFlags = static_cast<EShaderStageFlags>(Flags);
				Binding.Type = static_cast<ERHIBindingType>(Type);
				uint32 StaticSlot = 0, Shape = 0, Count = 0;
				if (!Reader.ReadU32(Shape) || !IsValidReflectedShape(Binding.Type, Shape)
					|| !Reader.ReadU32(Binding.ConstantBufferSize)
					|| !Reader.ReadU32(StaticSlot) || StaticSlot > uint32(ERHIUniformBufferStaticSlot::Count)
					|| !Reader.ReadU32(Binding.StaticUniform.ResourceIndex) || Binding.ConstantBufferSize > 16 * 1024 * 1024
					|| !Reader.ReadU32(Count) || Count > 2048) return std::unexpected("Invalid reflected resource shape or constant layout");
				Binding.StaticUniform.Slot = ERHIUniformBufferStaticSlot(StaticSlot);
				Binding.ResourceShape = static_cast<EShaderResourceShape>(Shape);
				for (uint32 I = 0; I < Count; ++I) {
					FShaderConstantMember M;
					if (!Reader.ReadString(M.Name, 256) || !Reader.ReadU32(M.Offset) || !Reader.ReadU32(M.Size)
						|| M.Offset > Binding.ConstantBufferSize || M.Size > Binding.ConstantBufferSize - M.Offset)
						return std::unexpected("Invalid reflected constant member");
					Binding.ConstantMembers.push_back(std::move(M));
				}
				if (auto Result = OnBinding(Binding); !Result) return std::unexpected(Result.error());
				Shader.Reflection.ResourceBindings.push_back(std::move(Binding));
			}

			uint64 MetadataSize = 0; FByteBuffer Metadata; FXxHash128 ShaderIdentity{};
			if (!Reader.ReadU32(Shader.PlatformDataVersion) || !Reader.ReadU64(MetadataSize)
				|| !Reader.ReadBytes(Metadata, MetadataSize, ShaderFormat::MaximumMetadataBytes)
				|| !Reader.ReadU64(ShaderIdentity.HashLow) || !Reader.ReadU64(ShaderIdentity.HashHigh))
				return std::unexpected(std::string("Shader payload resource reflection is invalid."));
			Shader.PlatformData = FSharedByteBuffer::Take(std::move(Metadata));
			return ShaderIdentity;
		}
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
				|| Shader->Reflection.ResourceBindings.size() > GMaximumReflectionEntries)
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
			else if (auto Result = WriteInterface(Writer, Shader); !Result) return Result;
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
			FShaderCodeBuilder Shader;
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
				auto Identity = ReadInterface(Reader, Shader, [](const auto&) { return FShaderOperationResult{}; });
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
		UpdateCanonicalHash(Hash, uint32(Parameters->GetParameterAllocations().size()));
		for (const auto& [Name, Allocation] : Parameters->GetParameterAllocations())
		{
			UpdateCanonicalHashString(Hash, Name);
			UpdateCanonicalHash(Hash, Allocation.SetIndex);
			UpdateCanonicalHash(Hash, Allocation.BaseIndex);
			UpdateCanonicalHash(Hash, Allocation.Size);
			UpdateCanonicalHash(Hash, Allocation.Type);
		}
		OutputHash = Hash.Finalize();
	}

	auto FShaderCompilerOutput::Finalize(FShaderCodeBuilder Input)
		-> std::expected<FShaderCompilerOutput, std::string>
	{
		if (Input.SourceEntryPoint.empty()) return std::unexpected("Missing shader entry point");
		auto Map = FShaderParameterMap::FromReflection(Input.Reflection);
		if (!Map) return std::unexpected(Map.error());
		auto Stage = ShaderFormat::FinalizeShaderCode(std::move(Input));
		if (!Stage) return std::unexpected(Stage.error());
		return FShaderCompilerOutput(std::move(*Stage), std::make_shared<const FShaderParameterMap>(std::move(*Map)));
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
		if (auto Result = ShaderCompiledOutput::WriteInterface(Writer, Shader); !Result) return Result;
		Writer.WriteU64(OutputHash.HashLow);
		Writer.WriteU64(OutputHash.HashHigh);
		if (Writer.HasError()) return std::unexpected("Shader output exceeds the descriptor limit");
		return {};
	}

	auto FShaderCompilerOutput::ReadDescriptor(FBinaryReader& Reader, FShaderCodeBuilder Input, FXxHash128 CodeHash)
		-> std::expected<FShaderCompilerOutput, std::string>
	{
		auto Map = std::make_shared<FShaderParameterMap>();
		auto Identity = ShaderCompiledOutput::ReadInterface(Reader, Input, [&](const auto& Binding) {
			return Map->AddParameterAllocation(Binding);
		});
		if (!Identity) return std::unexpected(Identity.error());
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
