#include "MetalBindingPlan.h"
#include "RHIResources.h"
#include "MetalShaderFixture.h"
#include <gtest/gtest.h>

namespace Durin
{
	namespace
	{
		class FBindingTestResource final : public FRHIResource
		{
		public:
			FBindingTestResource() : FRHIResource(ERHIResourceType::Sampler) {}
			std::shared_ptr<int> Lifetime = std::make_shared<int>();
		};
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

	TEST(FMetalBindingPlanTests, DenseUpdatesRetainOwnersAndResetOnPipelineReplacement)
	{
		FFixture Fixture;
		FMetalParameterState State;
		ASSERT_TRUE(Fixture.Plan);
		State.Reset(Fixture.Plan);
		EXPECT_FALSE(State.IsComplete());
		auto Resource = MakeRefCount<FBindingTestResource>();
		auto Other = MakeRefCount<FBindingTestResource>();
		FRHIShaderParameterResource Parameter{Resource.GetReference(), 7, 65000, 0, ERHIBindingType::UniformBuffer, 256, 64};
		const auto Index = State.Find(Parameter, EShaderStageFlags::Vertex);
		ASSERT_TRUE(Index);
		State.Write(*Index, Parameter);
		const auto Drain = [] {
			std::vector<FRHIResource*> Pending;
			FRHIResource::GatherResourcesToDelete(Pending);
			FRHIResource::DeleteResources(Pending);
		};
		const std::weak_ptr<int> FirstLifetime = Resource->Lifetime;
		const std::weak_ptr<int> OtherLifetime = Other->Lifetime;
		Resource = nullptr;
		Drain();
		EXPECT_FALSE(FirstLifetime.expired());
		Parameter.Offset = 512; Parameter.Resource = Other.GetReference();
		State.Write(*Index, Parameter);
		Drain();
		EXPECT_TRUE(FirstLifetime.expired());
		EXPECT_FALSE(State.IsComplete());
		EXPECT_EQ(State.Get(*Index).Offset, 512u);
		Parameter.ArrayElement = 1;
		State.Write(*State.Find(Parameter, EShaderStageFlags::Fragment), Parameter);
		Parameter.Type = ERHIBindingType::Sampler; Parameter.ArrayElement = 0; Parameter.BindingIndex = 65535;
		EXPECT_FALSE(State.Find(Parameter, EShaderStageFlags::Vertex));
		State.Write(*State.Find(Parameter, EShaderStageFlags::Fragment), Parameter);
		EXPECT_TRUE(State.IsComplete());
		Parameter.ArrayElement = 1;
		EXPECT_FALSE(State.Find(Parameter, EShaderStageFlags::Fragment));
		Other = nullptr;
		Drain();
		EXPECT_FALSE(OtherLifetime.expired());
		State.Reset(Fixture.Prepare());
		EXPECT_FALSE(State.IsComplete());
		Drain();
		EXPECT_TRUE(OtherLifetime.expired());
		State.Reset();
		EXPECT_FALSE(State.IsComplete());
	}

	TEST(FMetalBindingPlanTests, ComputeStorageArraysMapElementsToNativeSlots)
	{
		const std::array Logical{FShaderResourceBinding{"", EShaderStageFlags::Compute, 1, 65535, ERHIBindingType::StorageImage, 2}};
		const auto Map = ShaderFormat::BuildMetalBindingMap(EShaderFrequency::Compute, Logical);
		ASSERT_TRUE(Map);
		const auto Plan = PrepareMetalBindings({EShaderStageFlags::Compute, Map->Bindings});
		ASSERT_TRUE(Plan);
		ASSERT_EQ(Plan->Operations.size(), 2u);
		FMetalParameterState State;
		State.Reset(Plan);
		auto Resource = MakeRefCount<FBindingTestResource>();
		FRHIShaderParameterResource Value{Resource.GetReference(), 1, 65535, 0, ERHIBindingType::StorageImage};
		for (uint32 Element = 0; Element < 2; ++Element)
		{
			Value.ArrayElement = Element;
			EXPECT_FALSE(State.Find(Value, EShaderStageFlags::Fragment));
			State.Write(*State.Find(Value, EShaderStageFlags::Compute), Value);
		}
		ASSERT_TRUE(State.IsComplete());
		std::array<bool, 2> Seen{};
		for (const auto& Operation : State.OperationsForSubmission())
		{
			EXPECT_EQ(Operation.Stage, EShaderStageFlags::Compute);
			ASSERT_LT(Operation.NativeSlot, Seen.size());
			Seen[Operation.NativeSlot] = true;
			EXPECT_EQ(State.Get(Operation.ParameterIndex).ArrayElement, Operation.NativeSlot);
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
