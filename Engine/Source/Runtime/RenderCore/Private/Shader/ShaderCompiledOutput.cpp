#include "ShaderFormat.h"
#include "ShaderCore.h"
#include "Shader/ShaderCompiledOutput.h"
#include "Shader/ShaderParameterMap.h"
#if DURIN_WITH_EDITOR
#include "Shader/ShaderCompilerCore.h"
#endif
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

	static auto WriteInterface(FMemoryWriter& Writer, const FShaderCode& Shader) -> void
	{
		Writer.WriteInteger<uint32>(static_cast<uint32>(Shader->Descriptors.size()));
		for (const auto& Binding : Shader->Descriptors)
		{
			const uint32 Type = static_cast<uint32>(Binding.Type);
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

#endif

	static auto ReadInterface(FMemoryReader& Reader, FShaderStageBuilder& Shader, uint32 MaxDescriptors = GMaximumDescriptors) -> std::expected<FXxHash128, std::string>
	{
		uint32 BindingCount = 0;
		if (!Reader.ReadInteger<uint32>(BindingCount)
			|| BindingCount > std::min(MaxDescriptors, GMaximumDescriptors))
			return std::unexpected(std::string("Shader payload binding count is invalid."));
		if (BindingCount > Reader.GetRemainingPayloadBytes() / (8 * sizeof(uint32) + sizeof(uint64))) return std::unexpected("Truncated shader interface");
		Shader.Descriptors.reserve(BindingCount);
		for (uint32 BindingIndex = 0; BindingIndex < BindingCount;
			++BindingIndex)
		{
			FShaderDescriptor Binding;
			uint32 Type = 0;
			if (!Reader.ReadInteger<uint32>(Binding.SetIndex)
				|| !Reader.ReadInteger<uint32>(Binding.BindingIndex)
				|| !Reader.ReadInteger<uint32>(Type)
				|| !Reader.ReadInteger<uint32>(Binding.ArraySize)
				|| !IsValidBindingType(Type))
				return std::unexpected(std::string("Shader payload physical interface is invalid."));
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
		FMemoryWriter& Writer) -> FShaderOperationResult
	{
		if (Resources.empty() || Resources.size() > MaximumMapShaders)
			return std::unexpected("Invalid shader resource count");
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
			for (uint32 Axis : Shader->ComputeThreadGroupSize) Writer.WriteInteger<uint32>(Axis);
			Writer.WriteString(Shader->DebugName);
			Writer.WriteInteger<uint64>(Shader.GetCodeHash().HashLow);
			Writer.WriteInteger<uint64>(Shader.GetCodeHash().HashHigh);
			WriteInterface(Writer, Shader);
		}
		if (Writer.IsError()) return std::unexpected("Cannot write shader metadata");
		return {};
	}
#endif

	auto DecodeMetadata(FMemoryReader& Reader, const FShaderTargetIdentity& ExpectedTarget,
		std::vector<FShaderCode>& OutStages, uint32 MaxDescriptors) -> FShaderOperationResult
	{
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
			|| EntryCount > MaximumMapShaders)
			return std::unexpected(std::string("Shader payload header is incompatible or malformed."));

		OutStages.reserve(EntryCount);
		for (uint32 Index = 0; Index < EntryCount; ++Index)
		{
			FShaderStageBuilder Shader;
			uint32 Frequency = 0;
			uint64 HashLow = 0;
			uint64 HashHigh = 0;
			if (!Reader.ReadString(Shader.SourceEntryPoint, GMaximumStringBytes)
				|| !Reader.ReadString(Shader.BinaryEntryPoint, GMaximumStringBytes)
				|| !Reader.ReadInteger<uint32>(Frequency)
				|| !Reader.ReadInteger<uint32>(Shader.ComputeThreadGroupSize[0])
				|| !Reader.ReadInteger<uint32>(Shader.ComputeThreadGroupSize[1])
				|| !Reader.ReadInteger<uint32>(Shader.ComputeThreadGroupSize[2])
				|| !Reader.ReadString(Shader.DebugName, GMaximumStringBytes)
				|| !Reader.ReadInteger<uint64>(HashLow) || !Reader.ReadInteger<uint64>(HashHigh)
				|| !IsValidFrequency(Frequency)
				|| Shader.SourceEntryPoint.empty()
				|| Shader.BinaryEntryPoint.empty())
				return std::unexpected(std::string("Shader payload entry identity is invalid."));
			Shader.Frequency = static_cast<EShaderFrequency>(Frequency);
			Shader.Target = Target;
			Shader.CodeFormat = Target.OutputFormat;
			auto Identity = ReadInterface(Reader, Shader, MaxDescriptors);
			if (!Identity) return std::unexpected(Identity.error());
			auto Stage = ShaderFormat::DecodeShaderMetadata(std::move(Shader), {HashLow, HashHigh}, *Identity);
			if (!Stage) return std::unexpected(Stage.error());
			OutStages.push_back(std::move(*Stage));
		}
		return {};
	}
}

namespace Durin
{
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

	auto FShaderCompilerOutput::GetDescriptor(const FParameterAllocation& Allocation) const -> const FShaderDescriptor&
	{
		const auto& Descriptors = Shader->Descriptors;
		const auto Address = std::pair{Allocation.SetIndex, Allocation.BaseIndex};
		const auto It = std::ranges::lower_bound(Descriptors, Address, {}, &FShaderDescriptor::Address);
		require(It != Descriptors.end() && It->Address() == Address);
		return *It;
	}

	auto FShaderCompilerOutput::Finalize(FShaderCodeBuilder Input)
		-> std::expected<FShaderCompilerOutput, std::string>
	{
		if (Input.SourceEntryPoint.empty()) return std::unexpected("Missing shader entry point");
		auto Map = std::make_shared<FShaderParameterMap>();
		auto Names = std::move(Input.ParameterNames);
		if (Names.size() != Input.Descriptors.size()) return std::unexpected("Missing shader parameter names");
		auto Stage = ShaderFormat::FinalizeShaderCode(std::move(Input), Names);
		if (!Stage) return std::unexpected(Stage.error());
		for (size_t I = 0; I < Names.size(); ++I)
		{
			const auto& D = (*Stage)->Descriptors[I];
			FParameterAllocation Allocation{D.SetIndex, D.BindingIndex, D.ArraySize, GetShaderResourceClass(D.Type)};
			if (auto Result = Map->AddParameterAllocation(std::move(Names[I]), Allocation); !Result)
				return std::unexpected(Result.error());
		}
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
		Parameters->ForEachParameter([&](const auto& Name, const auto& Allocation) {
			Names[&GetDescriptor(Allocation) - Shader->Descriptors.data()] = Name;
		});
		for (const auto Name : Names) Writer.WriteString(Name);
		Writer.WriteInteger<uint64>(OutputHash.HashLow);
		Writer.WriteInteger<uint64>(OutputHash.HashHigh);
		if (Writer.IsError()) return std::unexpected("Shader output exceeds the descriptor limit");
		return {};
	}

	auto FShaderCompilerOutput::ReadDescriptor(FMemoryReader& Reader, FShaderCodeBuilder Input, FXxHash128 CodeHash)
		-> std::expected<FShaderCompilerOutput, std::string>
	{
		auto Identity = ShaderCompiledOutput::ReadInterface(Reader, Input);
		if (!Identity) return std::unexpected(Identity.error());
		Input.ParameterNames.resize(Input.Descriptors.size());
		for (auto& Name : Input.ParameterNames)
			if (!Reader.ReadString(Name, ShaderCompiledOutput::GMaximumStringBytes)) return std::unexpected("Invalid parameter name");
		FXxHash128 Expected;
		if (!Reader.ReadInteger<uint64>(Expected.HashLow) || !Reader.ReadInteger<uint64>(Expected.HashHigh))
			return std::unexpected("Missing shader output hash");
		auto Output = Finalize(std::move(Input));
		if (!Output) return std::unexpected(Output.error());
		if (Output->Shader.GetCodeHash() != CodeHash || Output->Shader.GetShaderIdentity() != *Identity
			|| Output->OutputHash != Expected) return std::unexpected("Shader output hash mismatch");
		return Output;
	}
#endif
}
