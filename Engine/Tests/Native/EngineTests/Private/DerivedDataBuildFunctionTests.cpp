#include "DerivedDataBuildSession.h"

#include <gtest/gtest.h>

namespace
{
	using namespace Durin;
	using namespace Durin::DerivedData;
	auto Identity() -> FBuildInputReference
	{ return {"Source", FXxHash128::HashBuffer("source"), "Fixture", 1, "Bytes", 1}; }
	struct FCopy final : IBuildFunction
	{
		bool Error = false;
		auto GetName() const -> std::string_view override { return "Fixture.Copy"; }
		auto GetVersion() const -> uint32 override { return 1; }
		auto Configure(FBuildConfigContext& C) const -> void override
		{ C.SetConstantsSchema(1); C.SetOutput("Fixture.Output", 1); C.SetCacheBucket(FCacheBucket::FromString("Fixture")); }
		auto Build(FBuildContext& C) const -> void override
		{
			const auto* Input = C.FindInput("Source");
			if (!Input || Input->Values.size() != 1) return C.AddError("missing input"), void();
			C.AddValue(FValueId::FromName("Data"), Input->Values[0].Data);
			C.AddWarning("fixture warning");
			if (Error) C.AddError("deterministic failure");
		}
	};
}

TEST(FBuildFunctionTests, ContextPublishesValueWarningAndDeterministicError)
{
	auto Function = std::make_shared<FCopy>();
	auto Service = CreateBuild();
	ASSERT_TRUE(Service->Register(Function));
	auto Session = Service->CreateSession("Fixture");
	auto Definition = std::move(FBuildDefinitionBuilder("Fixture.Copy").AddInput("Source", "Capture")).Build().value();
	FBuildInputsBuilder Builder;
	Builder.AddInput({.Identity = Identity(), .Values = {{"Data", FSharedByteBuffer::Take(FByteBuffer(8, std::byte{7}))}}});
	const auto Inputs = std::move(Builder).Build();
	for (bool Fail : {false, true})
	{
		Function->Error = Fail;
		FRequestOwner Owner;
		std::optional<FBuildCompleteParams> Result;
		Session.Build(Definition, Inputs, EBuildPolicy::Build, Owner, [&](auto Value) { Result = std::move(Value); });
		Owner.Wait();
		ASSERT_TRUE(Result);
		EXPECT_EQ(Result->Status, Fail ? EStatus::Error : EStatus::Ok);
		ASSERT_TRUE(Result->Output.IsValid());
		EXPECT_EQ(Result->Output.HasError(), Fail);
		EXPECT_EQ(Result->Output.GetValues().empty(), Fail);
		ASSERT_FALSE(Result->Output.GetMessages().empty());
		EXPECT_EQ(Result->Output.GetMessages().front().Severity, EBuildMessageSeverity::Warning);
	}
}
