#include "ShaderFormat.h"
#include "ShaderCore.h"
#include "RHIResources.h"
#include "MetalShaderFormat.h"
#include "VulkanShaderFormat.h"
#include "Hash/CanonicalHash.h"

namespace Durin
{
	class FShaderCodePublisher
	{
	public:
		static auto Publish(FShaderCodeBuilder Input, FXxHash128 Hash, FXxHash128 Identity) -> FShaderCode
		{
			return {Input.Target, Hash, Identity,
				std::make_shared<const FShaderMetadata>(std::move(static_cast<FShaderMetadata&>(Input))), std::move(Input.Code)};
		}

		static auto WithCode(const FShaderCode& Stage, FSharedByteBuffer Code) -> FShaderCode
		{
			return {Stage.Target, Stage.CodeHash, Stage.ShaderIdentity, Stage.Metadata, std::move(Code)};
		}

		static auto MetalLibrary(const FShaderCode& Source, FSharedByteBuffer Code,
			FXxHash128 Hash, FXxHash128 Identity) -> FShaderCode
		{
			return {MetalLibraryShaderTarget, Hash, Identity, Source.Metadata, std::move(Code)};
		}
	};
}

namespace Durin::ShaderFormat
{
	namespace
	{
		auto IsValidFrequency(EShaderFrequency Frequency) -> bool
		{ return uint32(Frequency) < uint32(EShaderFrequency::Count); }

		auto ValidateLogicalInterface(EShaderFrequency Frequency,
			std::span<const FShaderResourceBinding> Bindings) -> bool
		{
			if (!IsValidFrequency(Frequency) || Bindings.size() > 65536) return false;
			const auto Stage = Frequency == EShaderFrequency::Vertex ? EShaderStageFlags::Vertex
				: Frequency == EShaderFrequency::Fragment ? EShaderStageFlags::Fragment
				: Frequency == EShaderFrequency::Compute ? EShaderStageFlags::Compute : EShaderStageFlags::None;
			// Current logical visibility has no ray-stage vocabulary.
			if (Stage == EShaderStageFlags::None) return Bindings.empty();
			std::vector<uint64> Addresses;
			Addresses.reserve(Bindings.size());
			for (const auto& Binding : Bindings)
			{
				if (Binding.SetIndex > 65535 || Binding.BindingIndex > 65535 || Binding.ArraySize == 0 || Binding.ArraySize > 65536
					|| !IsValidBindingType(Binding.Type) || Binding.StageFlags != Stage) return false;
				Addresses.push_back((uint64(Binding.SetIndex) << 32) | Binding.BindingIndex);
			}
			std::ranges::sort(Addresses);
			return std::ranges::adjacent_find(Addresses) == Addresses.end();
		}
	}

	static auto ValidateExecutionMetadata(const FShaderTargetIdentity& Target,
		EShaderFrequency Frequency, const std::array<uint32, 3>& GroupSize) -> bool
	{
		if (!IsValidFrequency(Frequency) || (Target != VulkanShaderTarget && !ResolveMetalCompileSettings(Target))) return false;
		if (Frequency != EShaderFrequency::Compute) return GroupSize == std::array<uint32, 3>{};
		return Target == VulkanShaderTarget || IsValidComputeThreadGroupSize(GroupSize);
	}

	static auto ValidateCode(const FShaderTargetIdentity& Target, FByteView Code) -> bool
	{
		if (Target == VulkanShaderTarget)
			return ValidateVulkanCode(Code);
		if (!ResolveMetalCompileSettings(Target)) return false;
		return Target.OutputFormat == EShaderCodeFormat::MetalLibrary ? ValidateMetalLibrary(Code) : ValidateMetalCode(Code);
	}

	static auto ComputeShaderIdentity(const FShaderMetadata& Shader, const FShaderTargetIdentity& Target,
		const FSharedByteBuffer& Code) -> FXxHash128
	{
		// Canonical identity includes the compiler's resource and constant layout.
		std::vector<const FShaderResourceBinding*> Bindings;
		Bindings.reserve(Shader.Reflection.ResourceBindings.size());
		for (const auto& Binding : Shader.Reflection.ResourceBindings)
			Bindings.push_back(&Binding);
		std::ranges::sort(Bindings, [](const auto* A, const auto* B) {
			return std::tie(A->SetIndex, A->BindingIndex, A->Name) < std::tie(B->SetIndex, B->BindingIndex, B->Name);
		});
		FXxHash128Builder Names;
		UpdateCanonicalHashString(Names, "Durin.Shader.InterfaceNames.v1");
		UpdateCanonicalHash(Names, uint64(Bindings.size()));
		for (const auto* Binding : Bindings)
		{
			UpdateCanonicalHash(Names, Binding->SetIndex); UpdateCanonicalHash(Names, Binding->BindingIndex);
			UpdateCanonicalHashString(Names, Binding->Name);
		}
		FXxHash128Builder Hash;
		UpdateCanonicalHashString(Hash, "Durin.Shader.Artifact.v5");
		UpdateCanonicalHash(Hash, Target.Platform);
		UpdateCanonicalHash(Hash, Target.Backend);
		UpdateCanonicalHash(Hash, Target.IntermediateFormat);
		UpdateCanonicalHash(Hash, Target.OutputFormat);
		UpdateCanonicalHash(Hash, Target.SettingsDigest);
		UpdateCanonicalHash(Hash, Target.OutputFormat);
		UpdateCanonicalHash(Hash, Shader.PlatformDataVersion);
		if (Shader.Reflection.StaticSlotLayoutId) UpdateCanonicalHash(Hash, Shader.Reflection.StaticSlotLayoutId);
		UpdateCanonicalHash(Hash, Shader.Frequency);
		for (const auto Size : Shader.ComputeThreadGroupSize) UpdateCanonicalHash(Hash, Size);
		UpdateCanonicalHashString(Hash, Shader.BinaryEntryPoint);
		UpdateCanonicalHash(Hash, Names.Finalize());
		UpdateCanonicalHash(Hash, Code.GetSize()); Hash.Update(Code.GetBytes());
		UpdateCanonicalHash(Hash, Shader.PlatformData.GetSize()); Hash.Update(Shader.PlatformData.GetBytes());
		UpdateCanonicalHash(Hash, uint64(Bindings.size()));
		for (const auto* Binding : Bindings)
		{
			UpdateCanonicalHash(Hash, Binding->SetIndex);
			UpdateCanonicalHash(Hash, Binding->BindingIndex);
			UpdateCanonicalHash(Hash, Binding->StageFlags);
			UpdateCanonicalHash(Hash, Binding->Type);
			UpdateCanonicalHash(Hash, Binding->ArraySize);
			UpdateCanonicalHash(Hash, Binding->StaticUniform.Slot);
			UpdateCanonicalHash(Hash, Binding->StaticUniform.ResourceIndex);
			UpdateCanonicalHash(Hash, Binding->ResourceShape);
			UpdateCanonicalHash(Hash, Binding->ConstantBufferSize);
			UpdateCanonicalHash(Hash, uint64(Binding->ConstantMembers.size()));
			for (const auto& Member : Binding->ConstantMembers)
			{
				UpdateCanonicalHashString(Hash, Member.Name);
				UpdateCanonicalHash(Hash, Member.Offset);
				UpdateCanonicalHash(Hash, Member.Size);
			}
		}
		return Hash.Finalize();
	}

	static auto ValidateShaderMetadata(const FShaderCodeBuilder& Shader) -> bool
	{
		if (Shader.Reflection.StaticSlotLayoutId != FRHIShaderStaticSlotLayout::ExpectedIdForReflection(Shader.Reflection)) return false;
		if (!ValidateExecutionMetadata(Shader.Target, Shader.Frequency, Shader.ComputeThreadGroupSize)
			|| Shader.CodeFormat != Shader.Target.OutputFormat
			|| Shader.PlatformDataVersion != ShaderMetadataVersion || Shader.PlatformData.size() > MaximumMetadataBytes
			|| Shader.BinaryEntryPoint.empty() || Shader.BinaryEntryPoint.contains('\0')
			|| !ValidateLogicalInterface(Shader.Frequency, Shader.Reflection.ResourceBindings)) return false;
		for (const auto& Binding : Shader.Reflection.ResourceBindings) {
			if (!IsValidReflectedShape(Binding.Type, uint32(Binding.ResourceShape)) || Binding.ConstantBufferSize > 16 * 1024 * 1024
				|| Binding.ConstantMembers.size() > 2048) return false;
			const auto [Slot, Index] = Binding.StaticUniform;
			if (Slot > ERHIUniformBufferStaticSlot::Count) return false;
			if (Slot == ERHIUniformBufferStaticSlot::Count)
			{
				if (Index != INDEX_NONE_U32) return false;
			}
			else if (Binding.ArraySize != 1 || (Binding.Type == ERHIBindingType::UniformBuffer) != (Index == INDEX_NONE_U32)
				|| (Index != INDEX_NONE_U32 && Index >= 65536)
				|| (Slot == ERHIUniformBufferStaticSlot::InstanceCulling && Index != INDEX_NONE_U32
					&& (Binding.Type != ERHIBindingType::BufferSRV || Index != 0))) return false;
			std::set<std::string_view> Names;
			uint32 End = 0;
			for (const auto& M : Binding.ConstantMembers) {
				if (M.Name.empty() || M.Name.size() > 256 || !Names.insert(M.Name).second || !M.Size || M.Offset < End
					|| M.Offset > Binding.ConstantBufferSize || M.Size > Binding.ConstantBufferSize - M.Offset) return false;
				End = M.Offset + M.Size;
			}
		}
		return true;
		}

	static auto ValidateStage(const FShaderMetadata& Shader, const FShaderTargetIdentity& Target,
		const FSharedByteBuffer& Code) -> bool
	{
		if (!ValidateCode(Target, Code.GetBytes())) return false;
		if (Target == VulkanShaderTarget) return Shader.PlatformData.IsEmpty();
		if (Target.OutputFormat == EShaderCodeFormat::MslSource)
		{
			const std::string_view Source(reinterpret_cast<const char*>(Code.data()), Code.size());
			if (!Source.contains(Shader.BinaryEntryPoint)) return false;
		}
		const auto Map = DecodeMetalMetadata(Shader.Frequency, Shader.PlatformData.GetBytes());
		const auto Expected = BuildMetalBindingMap(Shader.Frequency, Shader.Reflection.ResourceBindings);
		return Map && Expected && Map->Bindings == Expected->Bindings && Map->Identity == Expected->Identity;
	}

	auto FinalizeShaderCode(FShaderCodeBuilder Input) -> std::expected<FShaderCode, std::string>
	{
		if (!ValidateShaderMetadata(Input) || !ValidateStage(Input, Input.Target, Input.Code))
			return std::unexpected("Invalid compiled shader stage.");
		const auto Hash = FXxHash128::HashBuffer(Input.Code);
		const auto Identity = ComputeShaderIdentity(Input, Input.Target, Input.Code);
		if (Hash.IsZero() || Identity.IsZero()) return std::unexpected("Invalid shader identity.");
		return FShaderCodePublisher::Publish(std::move(Input), Hash, Identity);
	}

	auto FinalizeMetalLibrary(const FShaderCode& Source, FSharedByteBuffer Code) -> std::expected<FShaderCode, std::string>
	{
		if (!Source || Source.GetTarget() != MetalShaderTarget || Source.GetCode().IsEmpty())
			return std::unexpected("Expected a Metal source stage.");
		if (!ValidateMetalLibrary(Code.GetBytes())) return std::unexpected("Invalid Metal library.");
		const auto Hash = FXxHash128::HashBuffer(Code);
		const auto Identity = ComputeShaderIdentity(Source.GetMetadata(), MetalLibraryShaderTarget, Code);
		if (Hash.IsZero() || Identity.IsZero()) return std::unexpected("Invalid shader identity.");
		return FShaderCodePublisher::MetalLibrary(Source, std::move(Code), Hash, Identity);
	}

	auto DecodeShaderCode(FShaderCodeBuilder Input, FXxHash128 CodeHash, FXxHash128 Identity)
		-> std::expected<FShaderCode, std::string>
	{
		auto Result = FinalizeShaderCode(std::move(Input));
		if (!Result || Result.value().GetCodeHash() != CodeHash || Result.value().GetShaderIdentity() != Identity)
			return std::unexpected("Invalid shader payload or identity.");
		return Result;
	}

	auto DecodeShaderMetadata(FShaderCodeBuilder Input, FXxHash128 CodeHash, FXxHash128 Identity)
		-> std::expected<FShaderCode, std::string>
	{
		if (!Input.Code.IsEmpty() || CodeHash.IsZero() || Identity.IsZero() || !ValidateShaderMetadata(Input))
			return std::unexpected("Invalid shared shader metadata.");
		return FShaderCodePublisher::Publish(std::move(Input), CodeHash, Identity);
	}

	auto ResolveSharedShaderCode(const FShaderCode& Stage, FSharedByteBuffer Code) -> FShaderCode
	{
		if (!Stage || !Stage.GetCode().IsEmpty() || !ValidateStage(Stage.GetMetadata(), Stage.GetTarget(), Code)
			|| Stage.GetShaderIdentity() != ComputeShaderIdentity(Stage.GetMetadata(), Stage.GetTarget(), Code)) return {};
		return FShaderCodePublisher::WithCode(Stage, std::move(Code));
	}

}
