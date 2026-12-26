#include "MetalShaderFormat.h"
#include "RHIResources.h"
#include "ShaderCore.h"
#include "VulkanShaderFormat.h"
#include <gtest/gtest.h>

namespace Durin
{
	TEST(FShaderFormatTests, BinaryMetalProfileRequiresLibraryAndPreservesBindingContract)
	{
		ASSERT_TRUE(IsMetalShaderTarget(MetalLibraryShaderTarget));
		EXPECT_NE(MetalLibraryShaderTarget, MetalShaderTarget);
		ASSERT_TRUE(ShaderFormat::ResolveMetalCompileSettings(MetalLibraryShaderTarget));
		auto Unknown = MetalLibraryShaderTarget;
		Unknown.SettingsDigest.HashLow ^= 1;
		EXPECT_FALSE(IsMetalShaderTarget(Unknown));

		FByteBuffer Bytes(88);
		Bytes[0] = std::byte{'M'}; Bytes[1] = std::byte{'T'};
		Bytes[2] = std::byte{'L'}; Bytes[3] = std::byte{'B'};
		Bytes[16] = std::byte{88};
		FShaderCode Shader;
		Shader.Target = MetalLibraryShaderTarget;
		Shader.CodeFormat = EShaderCodeFormat::MetalLibrary;
		Shader.Frequency = EShaderFrequency::Fragment;
		// An opaque library need not contain the entry name as plain text.
		Shader.BinaryEntryPoint = "fragment_entry_not_in_bytes";
		Shader.Code = FSharedByteBuffer::Copy(Bytes);
		Shader.CodeHash = FXxHash128::HashBuffer(Shader.Code);
		Shader.Reflection.ResourceBindings.push_back({.Name = "Texture", .StageFlags = EShaderStageFlags::Fragment,
			.SetIndex = 2, .BindingIndex = 31, .Type = ERHIBindingType::Texture, .ArraySize = 2});
		const auto Bindings = Shader.Reflection.ResourceBindings;
		const auto Map = ShaderFormat::BuildMetalBindingMap(Shader.Frequency, Bindings);
		ASSERT_TRUE(Map);
		const auto Metadata = ShaderFormat::EncodeMetalMetadata(Shader.Frequency, *Map);
		ASSERT_TRUE(Metadata);
		Shader.PlatformData = *Metadata;
		ASSERT_TRUE(ShaderFormat::ValidateShaderCode(Shader));
		const auto Identity = ShaderFormat::ComputeShaderIdentity(Shader);
		Shader.CodeFormat = EShaderCodeFormat::MslSource;
		EXPECT_FALSE(ShaderFormat::ValidateShaderCode(Shader));
		EXPECT_NE(ShaderFormat::ComputeShaderIdentity(Shader), Identity);
		Shader.CodeFormat = EShaderCodeFormat::MetalLibrary;
		Shader.Target = MetalShaderTarget;
		EXPECT_FALSE(ShaderFormat::ValidateShaderCode(Shader));
		Shader.Target = MetalLibraryShaderTarget;
		Shader.Reflection.ResourceBindings[0].ArraySize = 3;
		EXPECT_FALSE(ShaderFormat::ValidateShaderCode(Shader));
		for (size_t Size = 0; Size < Bytes.size(); ++Size)
			EXPECT_FALSE(ShaderFormat::ValidateMetalLibrary(FByteView(Bytes).first(Size)));
		Bytes[16] = std::byte{87};
		EXPECT_FALSE(ShaderFormat::ValidateMetalLibrary(Bytes));
		Bytes[16] = std::byte{88}; Bytes[0] = std::byte{0};
		EXPECT_FALSE(ShaderFormat::ValidateMetalLibrary(Bytes));
	}

	TEST(FShaderFormatTests, CanonicalMetalCodecRoundTripsSparseArraysForEveryStage)
	{
		for (const auto Frequency : {EShaderFrequency::Vertex, EShaderFrequency::Fragment, EShaderFrequency::Compute})
		{
			std::vector<FShaderResourceBinding> Bindings{
				{"", EShaderStageFlags::None, 7, 65000, ERHIBindingType::Texture, 2},
				{"", EShaderStageFlags::None, 0, 99, ERHIBindingType::UniformBuffer},
				{"", EShaderStageFlags::None, 7, 65535, ERHIBindingType::Sampler, 2}};
			const auto Map = ShaderFormat::BuildMetalBindingMap(Frequency, Bindings);
			ASSERT_TRUE(Map);
			EXPECT_EQ(Map->Bindings[0].Slot, Frequency == EShaderFrequency::Vertex ? 16u : 0u);
			EXPECT_EQ(Map->Bindings[1].Slot, 0u);
			EXPECT_EQ(Map->Bindings[2].Slot, 0u);
			std::ranges::reverse(Bindings);
			const auto Reordered = ShaderFormat::BuildMetalBindingMap(Frequency, Bindings);
			ASSERT_TRUE(Reordered);
			EXPECT_EQ(Map->Bindings, Reordered->Bindings);
			EXPECT_EQ(Map->Identity, Reordered->Identity);
			const auto Bytes = ShaderFormat::EncodeMetalMetadata(Frequency, *Map);
			ASSERT_TRUE(Bytes);
			const auto Decoded = ShaderFormat::DecodeMetalMetadata(Frequency, Bytes->GetBytes());
			ASSERT_TRUE(Decoded);
			EXPECT_EQ(Decoded->Bindings, Map->Bindings);
			EXPECT_EQ(Decoded->Identity, Map->Identity);
			const auto EncodedAgain = ShaderFormat::EncodeMetalMetadata(Frequency, *Decoded);
			ASSERT_TRUE(EncodedAgain);
			EXPECT_TRUE(std::ranges::equal(Bytes->GetBytes(), EncodedAgain->GetBytes()));
		}
	}

	TEST(FShaderFormatTests, RejectsEveryTruncationCorruptFieldAndWrongStage)
	{
		const std::array Bindings{FShaderResourceBinding{"", EShaderStageFlags::Compute, 0, 8, ERHIBindingType::BufferSRV}};
		const auto Map = ShaderFormat::BuildMetalBindingMap(EShaderFrequency::Compute, Bindings);
		ASSERT_TRUE(Map);
		const auto Encoded = ShaderFormat::EncodeMetalMetadata(EShaderFrequency::Compute, *Map);
		ASSERT_TRUE(Encoded);
		FByteBuffer Legacy(Encoded->begin(), Encoded->end());
		Legacy[0] = std::byte{2};
		EXPECT_FALSE(ShaderFormat::DecodeMetalMetadata(EShaderFrequency::Compute, Legacy));
		auto Writable = Bindings;
		Writable[0].Type = ERHIBindingType::BufferUAV;
		const auto UAVMap = ShaderFormat::BuildMetalBindingMap(EShaderFrequency::Compute, Writable);
		ASSERT_TRUE(UAVMap);
		EXPECT_EQ(Map->Bindings.front().Slot, UAVMap->Bindings.front().Slot);
		EXPECT_NE(Map->Identity, UAVMap->Identity);
		for (auto Type : {ERHIBindingType::TexelBufferSRV, ERHIBindingType::TexelBufferUAV})
		{
			Writable[0].Type = Type;
			const auto Typed = ShaderFormat::BuildMetalBindingMap(EShaderFrequency::Compute, Writable);
			ASSERT_TRUE(Typed);
			EXPECT_EQ(Typed->Bindings.front().Type, Type);
			EXPECT_EQ(Typed->Bindings.front().Slot, 0u);
			EXPECT_NE(Typed->Identity, UAVMap->Identity);
		}
		for (size_t Size = 0; Size < Encoded->size(); ++Size)
			EXPECT_FALSE(ShaderFormat::DecodeMetalMetadata(EShaderFrequency::Compute, Encoded->GetBytes().first(Size)));
		for (const size_t Offset : {0u, 4u, 8u, 12u, 16u, 20u, 24u, 28u, 32u, 36u})
		{
			FByteBuffer Corrupt(Encoded->begin(), Encoded->end());
			Corrupt[Offset] ^= std::byte{0x80};
			EXPECT_FALSE(ShaderFormat::DecodeMetalMetadata(EShaderFrequency::Compute, Corrupt));
		}
		FByteBuffer Trailing(Encoded->begin(), Encoded->end()); Trailing.push_back(std::byte{0});
		EXPECT_FALSE(ShaderFormat::DecodeMetalMetadata(EShaderFrequency::Compute, Trailing));
		EXPECT_FALSE(ShaderFormat::DecodeMetalMetadata(EShaderFrequency::Vertex, Encoded->GetBytes()));
	}

	TEST(FShaderFormatTests, RejectsLogicalCollisionsOverflowAndArtifactInterfaceMismatch)
	{
		std::vector<FShaderResourceBinding> Bindings{
			{"", EShaderStageFlags::Compute, 0, 65535, ERHIBindingType::Texture, 128}};
		EXPECT_TRUE(ShaderFormat::BuildMetalBindingMap(EShaderFrequency::Compute, Bindings));
		Bindings[0].ArraySize = 129;
		EXPECT_FALSE(ShaderFormat::BuildMetalBindingMap(EShaderFrequency::Compute, Bindings));
		Bindings[0].ArraySize = 1;
		Bindings.push_back({"", EShaderStageFlags::Compute, 0, 65535, ERHIBindingType::Sampler});
		EXPECT_FALSE(ShaderFormat::BuildMetalBindingMap(EShaderFrequency::Compute, Bindings));
		Bindings.pop_back();
		const auto Map = ShaderFormat::BuildMetalBindingMap(EShaderFrequency::Compute, Bindings);
		ASSERT_TRUE(Map);
		const auto Bytes = ShaderFormat::EncodeMetalMetadata(EShaderFrequency::Compute, *Map);
		ASSERT_TRUE(Bytes);
		const std::string Source = "#include <metal_stdlib>\nkernel void main0() {}\n";
		const auto Code = std::as_bytes(std::span(Source));
		EXPECT_TRUE(ShaderFormat::ValidateShaderCodeParts(MetalShaderTarget, EShaderCodeFormat::MslSource, 1,
			EShaderFrequency::Compute, Code, "main0", Bytes->GetBytes(), Bindings));
		Bindings[0].ArraySize = 2;
		EXPECT_FALSE(ShaderFormat::ValidateShaderCodeParts(MetalShaderTarget, EShaderCodeFormat::MslSource, 1,
			EShaderFrequency::Compute, Code, "main0", Bytes->GetBytes(), Bindings));
		EXPECT_FALSE(ShaderFormat::ValidateShaderCodeParts(MetalShaderTarget, EShaderCodeFormat::MslSource, 99,
			EShaderFrequency::Compute, Code, "main0", Bytes->GetBytes(), Bindings));
	}

	TEST(FShaderFormatTests, IdentityCoversExecutionDataAndOwnedCreationRejectsDivergence)
	{
		const std::array<uint32, 5> Words{0x07230203u, 0x00010500u, 0, 1, 0};
		FShaderCode Value;
		Value.BinaryEntryPoint = "main";
		Value.Code = FSharedByteBuffer::Copy(std::as_bytes(std::span(Words)));
		Value.CodeHash = FXxHash128::HashBuffer(Value.Code);
		Value.ShaderIdentity = ShaderFormat::ComputeShaderIdentity(Value);
		const auto Identity = Value.ShaderIdentity;
		Value.BinaryEntryPoint = "alternate";
		EXPECT_NE(ShaderFormat::ComputeShaderIdentity(Value), Identity);
		Value.BinaryEntryPoint = "main";
		Value.PlatformDataVersion = 2;
		EXPECT_NE(ShaderFormat::ComputeShaderIdentity(Value), Identity);
		Value.PlatformDataVersion = 1;
		Value.PlatformData = FSharedByteBuffer::Copy(std::as_bytes(std::span(Words)).first(4));
		EXPECT_NE(ShaderFormat::ComputeShaderIdentity(Value), Identity);
		Value.PlatformData = {};
		auto Artifact = std::make_shared<const FShaderCode>(std::move(Value));
		FRHIShaderCreateDesc Desc{Artifact};
		Artifact.reset();
		EXPECT_TRUE(ShaderFormat::ValidateShaderCreateDesc(Desc));
		auto CorruptOwner = *Desc.CodeOwner;
		CorruptOwner.CodeHash.HashLow ^= 1;
		const FRHIShaderCreateDesc Corrupt{std::make_shared<const FShaderCode>(std::move(CorruptOwner))};
		EXPECT_FALSE(ShaderFormat::ValidateShaderCreateDesc(Corrupt));
		auto LegacySource = MetalShaderTarget;
		LegacySource.SettingsDigest = FXxHash128::HashBuffer("Durin.ShaderTargetProfile.2.1", 29);
		EXPECT_FALSE(ShaderFormat::ResolveMetalCompileSettings(LegacySource));
		auto LegacyLibrary = MetalLibraryShaderTarget;
		LegacyLibrary.SettingsDigest = FXxHash128::HashBuffer("Durin.ShaderTargetProfile.MetalLibrary.1",
			sizeof("Durin.ShaderTargetProfile.MetalLibrary.1") - 1);
		EXPECT_FALSE(ShaderFormat::ResolveMetalCompileSettings(LegacyLibrary));
		auto UnknownTarget = MetalShaderTarget;
		UnknownTarget.SettingsDigest.HashHigh ^= 1;
		EXPECT_FALSE(ShaderFormat::ResolveMetalCompileSettings(UnknownTarget));
		const auto Settings = ShaderFormat::ResolveMetalCompileSettings(MetalShaderTarget);
		ASSERT_TRUE(Settings);
		EXPECT_EQ(Settings->MslLanguageVersion, 210u);
	}

	TEST(FShaderFormatTests, RehashedArtifactsStillRejectInvalidLogicalInterfaces)
	{
		const std::array<uint32, 5> Words{0x07230203u, 0x00010500u, 0, 1, 0};
		FShaderCode Value;
		Value.BinaryEntryPoint = "main"; Value.Frequency = EShaderFrequency::Fragment;
		Value.Code = FSharedByteBuffer::Copy(std::as_bytes(std::span(Words)));
		Value.CodeHash = FXxHash128::HashBuffer(Value.Code);
		Value.Reflection.ResourceBindings.push_back({"", EShaderStageFlags::Fragment, 0, 65000, ERHIBindingType::Texture, 2});
		const auto Create = [](FShaderCode Copy) {
			Copy.ShaderIdentity = ShaderFormat::ComputeShaderIdentity(Copy);
			return FRHIShaderCreateDesc{std::make_shared<const FShaderCode>(std::move(Copy))};
		};
		ASSERT_TRUE(ShaderFormat::ValidateShaderCreateDesc(Create(Value)));
		const auto Reject = [&](const auto& Mutate) {
			auto Invalid = Value; Mutate(Invalid.Reflection.ResourceBindings);
			EXPECT_FALSE(ShaderFormat::ValidateShaderCreateDesc(Create(Invalid)));
		};
		Reject([](auto& L) { L.front().Type = ERHIBindingType(UINT32_MAX); });
		Reject([](auto& L) { L.front().StageFlags = EShaderStageFlags::None; });
		Reject([](auto& L) { L.front().StageFlags = EShaderStageFlags::Vertex; });
		Reject([](auto& L) { L.front().ArraySize = 0; });
		Reject([](auto& L) { L.front().BindingIndex = 65536; });
		Reject([](auto& Bindings) { Bindings.push_back(Bindings.front()); });
		auto Desc = Create(Value);
		auto Changed = *Desc.CodeOwner;
		Changed.ShaderIdentity.HashLow ^= 1;
		const FRHIShaderCreateDesc Stale{std::make_shared<const FShaderCode>(std::move(Changed))};
		EXPECT_FALSE(ShaderFormat::ValidateShaderCreateDesc(Stale));
		Value.BinaryEntryPoint = std::string("main\0hidden", 11);
		EXPECT_FALSE(ShaderFormat::ValidateShaderCreateDesc(Create(Value)));
	}
}
