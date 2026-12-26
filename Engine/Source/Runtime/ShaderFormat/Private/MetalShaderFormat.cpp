#include "MetalShaderFormat.h"

#include "Hash/CanonicalHash.h"

namespace Durin
{
	auto ComputeMetalBindingRemapIdentity(EShaderFrequency Frequency,
		std::span<const FMetalShaderBinding> Bindings)
		-> FXxHash128
	{
		FXxHash128Builder Identity;
		UpdateCanonicalHashString(Identity, "Durin.Metal.BindingRemap.v2");
		UpdateCanonicalHash(Identity, uint32(Frequency));
		UpdateCanonicalHash(Identity, uint64(Bindings.size()));
		for (const auto& Binding : Bindings)
		{
			UpdateCanonicalHash(Identity, Binding.SetIndex);
			UpdateCanonicalHash(Identity, Binding.BindingIndex);
			UpdateCanonicalHash(Identity, uint32(Binding.Type));
			UpdateCanonicalHash(Identity, Binding.Slot);
			UpdateCanonicalHash(Identity, Binding.Count);
		}
		return Identity.Finalize();
	}

	auto ValidateMetalBindingRemap(EShaderFrequency Frequency,
		std::span<const FMetalShaderBinding> Bindings,
		FXxHash128 Identity) -> bool
	{
		if (Frequency != EShaderFrequency::Vertex
			&& Frequency != EShaderFrequency::Fragment
			&& Frequency != EShaderFrequency::Compute) return false;
		uint32 NextBuffer = Frequency == EShaderFrequency::Vertex ? ShaderFormat::FirstMetalVertexResourceBuffer : 0;
		uint32 NextTexture = 0;
		uint32 NextSampler = 0;
		uint32 PreviousSet = 0;
		uint32 PreviousBinding = 0;
		bool bFirst = true;
		for (const auto& Binding : Bindings)
		{
			if (!bFirst && std::tie(Binding.SetIndex, Binding.BindingIndex)
					<= std::tie(PreviousSet, PreviousBinding)) return false;
			bFirst = false;
			PreviousSet = Binding.SetIndex;
			PreviousBinding = Binding.BindingIndex;
			if (Binding.SetIndex > 65535 || Binding.BindingIndex > 65535
				|| Binding.Count == 0) return false;
			uint32* Next = nullptr;
			uint32 Limit = 0;
			switch (Binding.Type)
			{
			case ERHIBindingType::UniformBuffer:
			case ERHIBindingType::BufferSRV:
			case ERHIBindingType::BufferUAV:
				Next = &NextBuffer; Limit = ShaderFormat::MaximumMetalBuffers; break;
			case ERHIBindingType::Texture:
			case ERHIBindingType::StorageImage:
				Next = &NextTexture; Limit = ShaderFormat::MaximumMetalTextures; break;
			case ERHIBindingType::Sampler:
				Next = &NextSampler; Limit = ShaderFormat::MaximumMetalSamplers; break;
			default: return false;
			}
			if (*Next > Limit || Binding.Slot != *Next
				|| Binding.Count > Limit - *Next)
				return false;
			*Next += Binding.Count;
		}
		return Identity == ComputeMetalBindingRemapIdentity(
			Frequency, Bindings);
	}

}

namespace Durin::ShaderFormat
{
	auto GetMetalFormatWorkCounters() -> FMetalFormatWorkCounters&
	{
		thread_local FMetalFormatWorkCounters Counters;
		return Counters;
	}
	auto ResolveMetalCompileSettings(const FShaderTargetIdentity& Target) -> std::optional<FMetalCompileSettings>
	{
		if (!IsMetalShaderTarget(Target)) return {};
		return FMetalCompileSettings{.MinimumMacOSVersion = Target == MetalLibraryShaderTarget ? 140000u : 0u};
	}

	auto ValidateMetalCode(FByteView Code) -> bool
	{
		// Source formatting and language validity belong to the native compiler.
		// Headerless kernels and comments preceding includes are valid MSL inputs.
		return !Code.empty() && Code.size() <= 64ull * 1024 * 1024
			&& std::ranges::find(Code, std::byte{0}) == Code.end();
	}

	auto ValidateMetalLibrary(FByteView Code) -> bool
	{
		// Only structural admission is SDK-independent. The native loader validates
		// sections, platform compatibility and functions before device publication.
		if (Code.size() < 88 || Code.size() > 64ull * 1024 * 1024) return false;
		constexpr std::array Magic{std::byte{'M'}, std::byte{'T'}, std::byte{'L'}, std::byte{'B'}};
		if (!std::ranges::equal(Code.first(4), Magic)) return false;
		uint64 DeclaredSize = 0;
		for (uint32 Index = 0; Index < 8; ++Index)
			DeclaredSize |= uint64(std::to_integer<uint8>(Code[16 + Index])) << (Index * 8);
		return DeclaredSize == Code.size();
	}


	auto BuildMetalBindingMap(EShaderFrequency Frequency,
		std::span<const FShaderResourceBinding> Bindings)
		-> std::optional<FMetalBindingMap>
	{
		++GetMetalFormatWorkCounters().MapBuilds;
		if (Frequency != EShaderFrequency::Vertex
			&& Frequency != EShaderFrequency::Fragment
			&& Frequency != EShaderFrequency::Compute)
			return std::nullopt;
		std::vector<const FShaderResourceBinding*> Reflected;
		Reflected.reserve(Bindings.size());
		for (const auto& Binding : Bindings) Reflected.push_back(&Binding);
		std::ranges::sort(Reflected, {}, [](const auto* Binding) {
			return std::pair{Binding->SetIndex, Binding->BindingIndex};
		});
		FMetalBindingMap Result;
		Result.Bindings.reserve(Reflected.size());
		uint32 NextBuffer = Frequency == EShaderFrequency::Vertex
			? FirstMetalVertexResourceBuffer : 0;
		uint32 NextTexture = 0;
		uint32 NextSampler = 0;
		for (const auto* Source : Reflected)
		{
			const auto& Binding = *Source;
			if (Binding.ArraySize == 0 || Binding.SetIndex > 65535
				|| Binding.BindingIndex > 65535)
				return std::nullopt;
			if (!Result.Bindings.empty())
			{
				const auto& Previous = Result.Bindings.back();
				if (Previous.SetIndex == Binding.SetIndex
					&& Previous.BindingIndex == Binding.BindingIndex)
					return std::nullopt;
			}
			uint32* Next = nullptr;
			uint32 Limit = 0;
			switch (Binding.Type)
			{
			case ERHIBindingType::UniformBuffer:
			case ERHIBindingType::BufferSRV:
			case ERHIBindingType::BufferUAV:
				Next = &NextBuffer; Limit = MaximumMetalBuffers; break;
			case ERHIBindingType::Texture:
			case ERHIBindingType::StorageImage:
				Next = &NextTexture; Limit = MaximumMetalTextures; break;
			case ERHIBindingType::Sampler:
				Next = &NextSampler; Limit = MaximumMetalSamplers; break;
			default:
				return std::nullopt;
			}
			if (*Next > Limit || Binding.ArraySize > Limit - *Next)
				return std::nullopt;
			Result.Bindings.push_back({Binding.SetIndex, Binding.BindingIndex,
				Binding.Type,
				*Next, Binding.ArraySize});
			*Next += Binding.ArraySize;
		}
		Result.Identity = ComputeMetalBindingRemapIdentity(Frequency,
			Result.Bindings);
		return Result;
	}
}
