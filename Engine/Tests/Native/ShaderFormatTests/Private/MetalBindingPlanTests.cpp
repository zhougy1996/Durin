#include "MetalBindingPlan.h"
#include "RHIResources.h"
#include "MetalShaderFixture.h"
#include <gtest/gtest.h>

namespace Durin
{
	namespace
	{
		struct FFixture
		{
			std::array<ShaderFormat::FMetalBindingMap, 2> Maps;
			std::shared_ptr<const FMetalBindingPlan> Plan;
			FFixture()
			{
				const std::array Logical{
					FShaderResourceBinding{"", EShaderStageFlags::Vertex | EShaderStageFlags::Fragment, 7, 65000, ERHIBindingType::UniformBuffer, 2},
					FShaderResourceBinding{"", EShaderStageFlags::Fragment, 7, 65535, ERHIBindingType::Sampler}};
				Maps[0] = *ShaderFormat::BuildMetalBindingMap(EShaderFrequency::Vertex, std::span(Logical).first(1));
				Maps[1] = *ShaderFormat::BuildMetalBindingMap(EShaderFrequency::Fragment, Logical);
				Plan = Prepare();
			}
			auto Prepare() const -> std::shared_ptr<const FMetalBindingPlan>
			{
				return PrepareMetalBindings({EShaderStageFlags::Vertex, Maps[0].Bindings},
					{EShaderStageFlags::Fragment, Maps[1].Bindings});
			}
		};
	}

	TEST(FMetalBindingPlanTests, SharedAddressRequiresMatchingDescriptorTypeAndCount)
	{
		FFixture Fixture;
		auto& Shared = Fixture.Maps[1].Bindings.front();
		Shared.Count = 1;
		EXPECT_FALSE(Fixture.Prepare());
		Shared.Count = 2;
		Shared.Type = ERHIBindingType::BufferSRV;
		EXPECT_FALSE(Fixture.Prepare());
	}

	TEST(FMetalBindingPlanTests, SparseArraysFanOutToCompilerAgreedStageSlots)
	{
		FFixture Fixture;
		ASSERT_TRUE(Fixture.Plan);
		using EStage = EShaderStageFlags;
		using FMapping = std::tuple<uint32, uint32, uint32, EStage, uint32>;
		std::vector<FMapping> Actual;
		for (const auto& Op : Fixture.Plan->Operations)
		{
			ASSERT_LT(Op.ParameterIndex, Fixture.Plan->Parameters.size());
			const auto& Slot = Fixture.Plan->Parameters[Op.ParameterIndex];
			Actual.emplace_back(Slot.SetIndex, Slot.BindingIndex, Slot.ArrayElement, Op.Stage, Op.NativeSlot);
		}
		const std::array<FMapping, 5> Expected{{
			{7, 65000, 0, EStage::Vertex, 16}, {7, 65000, 1, EStage::Vertex, 17},
			{7, 65000, 0, EStage::Fragment, 0}, {7, 65000, 1, EStage::Fragment, 1},
			{7, 65535, 0, EStage::Fragment, 0}}};
		EXPECT_TRUE(std::ranges::is_permutation(Actual, Expected));
	}

	TEST(FMetalBindingPlanTests, LookupRejectsWrongStageTypeAndArrayElement)
	{
		FFixture Fixture;
		ASSERT_TRUE(Fixture.Plan);
		FRHIShaderParameterResource Parameter{.SetIndex = 7, .BindingIndex = 65535, .Type = ERHIBindingType::Sampler};
		EXPECT_TRUE(Fixture.Plan->Find(Parameter, EShaderStageFlags::Fragment));
		EXPECT_FALSE(Fixture.Plan->Find(Parameter, EShaderStageFlags::Vertex));
		Parameter.Type = ERHIBindingType::Texture;
		EXPECT_FALSE(Fixture.Plan->Find(Parameter, EShaderStageFlags::Fragment));
		Parameter.Type = ERHIBindingType::Sampler;
		Parameter.ArrayElement = 1;
		EXPECT_FALSE(Fixture.Plan->Find(Parameter, EShaderStageFlags::Fragment));
	}

	TEST(FMetalBindingPlanTests, ComputeStorageArraysMapElementsToNativeSlots)
	{
		const std::array Logical{FShaderResourceBinding{"", EShaderStageFlags::Compute, 1, 65535, ERHIBindingType::StorageImage, 2}};
		const auto Map = ShaderFormat::BuildMetalBindingMap(EShaderFrequency::Compute, Logical);
		ASSERT_TRUE(Map);
		const auto Plan = PrepareMetalBindings({EShaderStageFlags::Compute, Map->Bindings});
		ASSERT_TRUE(Plan);
		ASSERT_EQ(Plan->Operations.size(), 2u);
		std::array<bool, 2> Seen{};
		for (const auto& Operation : Plan->Operations)
		{
			EXPECT_EQ(Operation.Stage, EShaderStageFlags::Compute);
			ASSERT_LT(Operation.NativeSlot, Seen.size());
			Seen[Operation.NativeSlot] = true;
			ASSERT_LT(Operation.ParameterIndex, Plan->Parameters.size());
			EXPECT_EQ(Plan->Parameters[Operation.ParameterIndex].ArrayElement, Operation.NativeSlot);
		}
		EXPECT_TRUE(Seen[0] && Seen[1]);
	}

	TEST(FMetalBindingPlanTests, NativeFixtureFinalizesOwnedArtifactsAndRejectsCorruptMaps)
	{
		const std::string Source = "kernel void mainA() {}";
		const auto Code = std::as_bytes(std::span(Source));
		auto Fixture = FMetalShaderFixture::Create("Fixture", EShaderFrequency::Compute, Code);
		Fixture.Target = MetalShaderTarget; Fixture.CodeFormat = EShaderCodeFormat::MslSource;
		Fixture.ComputeThreadGroupSize = {1, 1, 1}; Fixture.SetEntryPoint("mainA");
		Fixture.RemapIdentity = ComputeMetalBindingRemapIdentity(Fixture.Frequency, {});
		auto Desc = FinalizeMetalFixture(Fixture);
		ASSERT_TRUE(Desc);
		Fixture.RemapIdentity.HashLow ^= 1;
		EXPECT_FALSE(FinalizeMetalFixture(Fixture));
		Fixture.ComputeThreadGroupSize = {};
		EXPECT_FALSE(FinalizeMetalFixture(Fixture));
		EXPECT_FALSE(Desc.value().GetShaderIdentity().IsZero());
	}
}
