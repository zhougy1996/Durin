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
		FShaderCodeBuilder Shader;
		Shader.Target = MetalLibraryShaderTarget;
		Shader.CodeFormat = EShaderCodeFormat::MetalLibrary;
		Shader.Frequency = EShaderFrequency::Fragment;
		// An opaque library need not contain the entry name as plain text.
		Shader.BinaryEntryPoint = "fragment_entry_not_in_bytes";
		Shader.Code = FSharedByteBuffer::Copy(Bytes);
		Shader.Reflection.ResourceBindings.push_back({.Name = "Texture", .StageFlags = EShaderStageFlags::Fragment,
			.SetIndex = 2, .BindingIndex = 31, .Type = ERHIBindingType::Texture, .ArraySize = 2});
		const auto Bindings = Shader.Reflection.ResourceBindings;
		const auto Map = ShaderFormat::BuildMetalBindingMap(Shader.Frequency, Bindings);
		ASSERT_TRUE(Map);
		const auto Metadata = ShaderFormat::EncodeMetalMetadata(Shader.Frequency, *Map);
		ASSERT_TRUE(Metadata);
		Shader.PlatformData = *Metadata;
		auto Binary = ShaderFormat::FinalizeShaderCode(Shader);
		ASSERT_TRUE(Binary);
		FShaderCodeBuilder Msl = Shader;
		Msl.Target = MetalShaderTarget;
		Msl.CodeFormat = EShaderCodeFormat::MslSource;
		const std::string Source = "#include <metal_stdlib>\nfragment void fragment_entry_not_in_bytes() {}\n";
		Msl.Code = FSharedByteBuffer::Copy(std::as_bytes(std::span(Source)));
		auto Published = ShaderFormat::FinalizeShaderCode(std::move(Msl));
		ASSERT_TRUE(Published);
		auto Library = ShaderFormat::FinalizeMetalLibrary(*Published, Shader.Code);
		ASSERT_TRUE(Library);
		EXPECT_EQ(Published.value().GetTarget(), MetalShaderTarget);
		EXPECT_NE(Published.value().GetShaderIdentity(), Library.value().GetShaderIdentity());
		EXPECT_EQ(Binary.value().GetShaderIdentity(), Library.value().GetShaderIdentity());
		EXPECT_EQ(Library.value()->Reflection.ResourceBindings, Bindings);
		EXPECT_EQ(Library.value()->Reflection.StaticSlotLayoutId, Published.value()->Reflection.StaticSlotLayoutId);
		Shader.CodeFormat = EShaderCodeFormat::MslSource;
		EXPECT_FALSE(ShaderFormat::FinalizeShaderCode(Shader));
		Shader.CodeFormat = EShaderCodeFormat::MetalLibrary;
		Shader.Target = MetalShaderTarget;
		EXPECT_FALSE(ShaderFormat::FinalizeShaderCode(Shader));
		Shader.Target = MetalLibraryShaderTarget;
		Shader.Reflection.ResourceBindings[0].ArraySize = 3;
		EXPECT_FALSE(ShaderFormat::FinalizeShaderCode(Shader));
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
		FShaderCodeBuilder Input;
		Input.Target = MetalShaderTarget;
		Input.CodeFormat = EShaderCodeFormat::MslSource;
		Input.Frequency = EShaderFrequency::Compute;
		Input.ComputeThreadGroupSize = {1, 1, 1};
		Input.BinaryEntryPoint = "main0";
		Input.Code = FSharedByteBuffer::Copy(Code);
		Input.PlatformData = *Bytes;
		Input.Reflection.ResourceBindings = Bindings;
		auto Stage = ShaderFormat::FinalizeShaderCode(Input);
		ASSERT_TRUE(Stage);
		Input.Reflection.ResourceBindings[0].ArraySize = 2;
		EXPECT_FALSE(ShaderFormat::FinalizeShaderCode(Input));
		Input.Reflection.ResourceBindings = Bindings;
		Input.PlatformDataVersion = 99;
		EXPECT_FALSE(ShaderFormat::FinalizeShaderCode(Input));
	}

	TEST(FShaderFormatTests, PublishedIdentityCoversExecutionDataAndRejectsDivergence)
	{
		const std::array<uint32, 5> Words{0x07230203u, 0x00010500u, 0, 1, 0};
		FShaderCodeBuilder Value;
		Value.BinaryEntryPoint = "main";
		Value.Code = FSharedByteBuffer::Copy(std::as_bytes(std::span(Words)));

		auto Main = ShaderFormat::FinalizeShaderCode(Value);
		ASSERT_TRUE(Main);
		Value.BinaryEntryPoint = "alternate";
		auto Alternate = ShaderFormat::FinalizeShaderCode(Value);
		ASSERT_TRUE(Alternate);
		EXPECT_NE(Main.value().GetShaderIdentity(), Alternate.value().GetShaderIdentity());
		EXPECT_EQ(Main.value()->BinaryEntryPoint, "main");
		Value.PlatformDataVersion = 2;
		EXPECT_FALSE(ShaderFormat::FinalizeShaderCode(Value));
		auto UnknownTarget = MetalShaderTarget;
		UnknownTarget.SettingsDigest.HashHigh ^= 1;
		EXPECT_FALSE(ShaderFormat::ResolveMetalCompileSettings(UnknownTarget));
		const auto Settings = ShaderFormat::ResolveMetalCompileSettings(MetalShaderTarget);
		ASSERT_TRUE(Settings);
		EXPECT_EQ(Settings->MslLanguageVersion, 210u);
	}

	TEST(FShaderFormatTests, RejectsInvalidLogicalInterfaces)
	{
		const std::array<uint32, 5> Words{0x07230203u, 0x00010500u, 0, 1, 0};
		FShaderCodeBuilder Value;
		Value.BinaryEntryPoint = "main"; Value.Frequency = EShaderFrequency::Fragment;
		Value.Code = FSharedByteBuffer::Copy(std::as_bytes(std::span(Words)));

		Value.Reflection.ResourceBindings.push_back({"", EShaderStageFlags::Fragment, 0, 65000, ERHIBindingType::Texture, 2});
		ASSERT_TRUE(ShaderFormat::FinalizeShaderCode(Value));
		const auto Reject = [&](const auto& Mutate) {
			auto Invalid = Value; Mutate(Invalid.Reflection.ResourceBindings);
			EXPECT_FALSE(ShaderFormat::FinalizeShaderCode(Invalid));
		};
		Reject([](auto& L) { L.front().Type = ERHIBindingType(UINT32_MAX); });
		Reject([](auto& L) { L.front().StageFlags = EShaderStageFlags::None; });
		Reject([](auto& L) { L.front().StageFlags = EShaderStageFlags::Vertex; });
		Reject([](auto& L) { L.front().ArraySize = 0; });
		Reject([](auto& L) { L.front().BindingIndex = 65536; });
		Reject([](auto& Bindings) { Bindings.push_back(Bindings.front()); });
		Value.BinaryEntryPoint = std::string("main\0hidden", 11);
		EXPECT_FALSE(ShaderFormat::FinalizeShaderCode(Value));
	}
}
