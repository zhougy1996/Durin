#include "MaterialUniformTestSupport.h"
#if DURIN_WITH_EDITOR
#include "../../../../../Source/Runtime/Engine/Private/Materials/MaterialPreshaderSerialization.h"
#endif

#include <gtest/gtest.h>

namespace
{
	auto MakeRenderFixture() -> Durin::FUniformProgram
	{
		using namespace Durin;
		FUniformExpressionData Data;
		Data.NumericParameters = {{FGuid{1,0,0,1}, EMaterialParameterType::Vector},
			{FGuid{2,0,0,1}, EMaterialParameterType::Scalar}};
		Data.Preshader.OutputWidths = {4};
		Data.Preshader.Loads = {{0, 0, 0, 3}, {1, 3, 0, 1}};
		return Testing::MakeUniformProgram(std::move(Data)).value();
	}

	auto ReadFloat(Durin::FByteView Bytes, uint32 Offset) -> float
	{
		float Value = 0.0f;
		std::memcpy(&Value, Bytes.data() + Offset, sizeof(Value));
		return Value;
	}

}

TEST(FMaterialRenderRepresentationTests, SelectedMaterialOutlivesPublicationAndFailedReplacement)
{
	using namespace Durin;
	FMaterialRenderRepresentation Retained;
	uint32 Offset = 0;
	{
		auto Uniforms = MakeRenderFixture();
		FMaterialRenderRepresentation Representation;
		ASSERT_TRUE(Testing::EvaluateTestUniforms(Uniforms, Representation, {
			{FGuid{1,0,0,1}, FMaterialParameterValue::MakeVector(FVector3(0.5))},
			{FGuid{2,0,0,1}, 1.0f}}));
		Offset = MaterialUniformHeaderBytes + Uniforms->Preshader.Loads[1].Destination * sizeof(float);
		Retained = Representation;
		FMaterialUniformInputs Missing(Uniforms);
		EXPECT_FALSE(FUniformExpressionSet::Evaluate(Uniforms, Missing, Representation));
		EXPECT_FALSE(Representation.GetProgram());
		EXPECT_TRUE(Representation.GetResources().empty());
	}
	const auto Copy = Retained;
	float Value = 0;
	std::thread Reader([Copy, Offset, &Value] {
		Value = ReadFloat(Copy.GetUniformPayload(), Offset);
	});
	Reader.join();
	EXPECT_FLOAT_EQ(Value, 1.0f);
}

TEST(FMaterialRenderRepresentationTests, DefaultLayoutHasStableIdentityAndPacking)
{
	using namespace Durin;
	const auto Admitted = Durin::Testing::MakeUniformProgram().value();
	const FMaterialRenderRepresentation Error;
	EXPECT_FALSE(Error.GetProgram());
	EXPECT_EQ(Error.GetLayout(), Admitted->Layout);
	EXPECT_TRUE(Error.GetLayout().Identity.Id.IsValid());
	EXPECT_EQ(Error.GetLayout().Identity.Version, CompiledMaterialRenderLayoutVersion);
	EXPECT_EQ(Error.GetLayout().OutputSlotCount(), 0u);
	EXPECT_TRUE(Error.GetLayout().Resources.empty());
	ASSERT_EQ(Error.GetUniformPayload().size(), Durin::MaterialUniformHeaderBytes);
	EXPECT_TRUE(std::ranges::all_of(Error.GetUniformPayload(),
		[](std::byte Byte) { return Byte == std::byte{0}; }));
	EXPECT_TRUE(Error.GetResources().empty());

}

TEST(FMaterialRenderRepresentationTests, RejectsMalformedLayoutsAtTheBoundary)
{
	using namespace Durin;
	static_assert(!std::is_default_constructible_v<FUniformExpressionSet>);
	static_assert(!std::is_copy_constructible_v<FUniformExpressionSet>);
	static_assert(!std::is_assignable_v<FMaterialShaderMapContent&, FMaterialShaderMapContent&&>);
	static_assert(!std::is_invocable_v<decltype(&FUniformExpressionSet::Evaluate),
		std::shared_ptr<const FUniformExpressionData>, const FMaterialUniformInputs&, FMaterialRenderRepresentation&>);
	FUniformExpressionData Candidate = *MakeRenderFixture();
	auto& Destination = Candidate.Preshader.Loads.front().Destination;
	const auto Program = FUniformProgramAdmission::Admit(Candidate).value();
	Destination = static_cast<uint16>(4 * Candidate.Layout.OutputSlotCount());
	EXPECT_NE(Destination, Program->Preshader.Loads.front().Destination);
	EXPECT_FALSE(FUniformProgramAdmission::Admit(Candidate));
	Candidate = *Program;
	Candidate.Layout.UniformPayloadSize += 16;
	Candidate.Layout.Identity = ComputeRenderLayoutIdentity(Candidate.Layout);
	EXPECT_FALSE(FUniformProgramAdmission::Admit(Candidate));
	Candidate = *Program;
	++Candidate.Layout.Identity.Version;
	EXPECT_FALSE(FUniformProgramAdmission::Admit(Candidate));
}

TEST(FMaterialRenderRepresentationTests, InputOrderAndLoadDestinationsAreIndependent)
{
	using namespace Durin;
	auto Uniforms = MakeRenderFixture();
	const auto Scalar = Uniforms->FindInput(FGuid{2,0,0,1}).value();
	const auto Vector = Uniforms->FindInput(FGuid{1,0,0,1}).value();
	FMaterialRenderRepresentation Data;
	FMaterialUniformInputs Values(Uniforms);
	Values.SetParameter(Vector, FVector3(.2, .4, .6));
	EXPECT_FALSE(FUniformExpressionSet::Evaluate(Uniforms, Values, Data));
	Values.SetParameter(Scalar, 0.f);
	ASSERT_TRUE(FUniformExpressionSet::Evaluate(Uniforms, Values, Data));
	Values.SetParameter(Scalar, .35f);
	FUniformExpressionData Candidate = *Uniforms;
	Candidate.Preshader.Loads[0].Destination = 1;
	Candidate.Preshader.Loads[1].Destination = 0;
	const auto Rebound = FUniformProgramAdmission::Admit(Candidate).value();
	EXPECT_FALSE(FUniformExpressionSet::Evaluate(Rebound, Values, Data));
	Values = FMaterialUniformInputs(Rebound);
	ASSERT_TRUE(Values.SetParameter(Scalar, .35f));
	ASSERT_TRUE(Values.SetParameter(Vector, FVector3(.2, .4, .6)));
	ASSERT_TRUE(FUniformExpressionSet::Evaluate(Rebound, Values, Data));
	EXPECT_FLOAT_EQ(ReadFloat(Data.GetUniformPayload(), MaterialUniformHeaderBytes), .35f);
	EXPECT_FLOAT_EQ(ReadFloat(Data.GetUniformPayload(), MaterialUniformHeaderBytes + 4), .2f);
	std::swap(Candidate.NumericParameters[0], Candidate.NumericParameters[1]);
	std::swap(Candidate.Preshader.Loads[0].InputIndex, Candidate.Preshader.Loads[1].InputIndex);
	const auto Reordered = FUniformProgramAdmission::Admit(Candidate).value();
	EXPECT_FALSE(FUniformExpressionSet::Evaluate(Reordered, Values, Data));
	EXPECT_TRUE(Testing::EvaluateTestUniforms(Reordered, Data, {{Scalar.Id, .25f}, {Vector.Id, FVector3(.5)}}));
	EXPECT_FLOAT_EQ(ReadFloat(Data.GetUniformPayload(), MaterialUniformHeaderBytes), .25f);
}

namespace
{
	auto MakeComputedCandidate() -> Durin::FUniformExpressionData
	{
		using enum Durin::EPreshaderOpcode;
		Durin::FUniformExpressionData Set = *MakeRenderFixture();
		auto& Program = Set.Preshader;
		Program.Loads = {{0, 4, 0, 3}, {1, 7, 0, 1}};
		Program.Constants = {{11, 1, {1.f}}};
		Program.Instructions = {
			{Swizzle, 3, 8, {{{7, 1}}}, 1},
			{Multiply, 3, 4, {{{4, 3}, {8, 3}}}, 2},
			{Make, 3, 8, {{{7, 1}, {11, 1}, {7, 1}}}, 3},
			{Swizzle, 3, 0, {{{4, 3}}}, 1, 6}, // zyx
			{Dot, 1, 3, {{{0, 3}, {8, 3}}}, 2}};
		Program.ScratchSlots = 2;
		return Set;
	}

	auto MakeComputedFixture() -> Durin::FUniformProgram
	{
		return Durin::FUniformProgramAdmission::Admit(MakeComputedCandidate()).value();
	}

	auto PreshaderInputs(const Durin::FUniformProgram& Set, float Scale) -> Durin::FMaterialUniformInputs
	{
		using namespace Durin;
		FMaterialUniformInputs Values(Set);
		Values.SetParameter(*Set->FindInput(FGuid{1,0,0,1}), FVector3(1, 2, 3));
		Values.SetParameter(*Set->FindInput(FGuid{2,0,0,1}), Scale);
		return Values;
	}
}

TEST(FMaterialRenderRepresentationTests, ComputedInstancesShareCodeButNeverScratch)
{
	using namespace Durin;
	const auto Set = MakeComputedFixture();
	auto Check = [&](float Scale) {
		FMaterialRenderRepresentation Result;
		const auto Values = PreshaderInputs(Set, Scale);
		for (int I = 0; I < 100; ++I)
		{
			ASSERT_TRUE(FUniformExpressionSet::Evaluate(Set, Values, Result));
			const auto Bytes = Result.GetUniformPayload();
			ASSERT_EQ(Bytes.size(), MaterialUniformHeaderBytes + 16);
			const std::array<float, 4> Expected{3 * Scale, 2 * Scale, Scale, 4 * Scale * Scale + 2 * Scale};
			EXPECT_EQ(0, std::memcmp(Bytes.data() + MaterialUniformHeaderBytes, Expected.data(), sizeof(Expected)));
		}
	};
	std::thread Other(Check, .5f);
	Check(2.f);
	Other.join();

	auto Candidate = MakeComputedCandidate();
	Candidate.Preshader.Instructions[1] = {EPreshaderOpcode::Lerp, 3, 4, {{{4, 3}, {8, 3}, {7, 1}}}, 3};
	Candidate.Preshader.Instructions[3] = {EPreshaderOpcode::Cross, 3, 0, {{{4, 3}, {8, 3}}}, 2};
	const auto Mixed = FUniformProgramAdmission::Admit(Candidate).value();
	FMaterialRenderRepresentation Result;
	ASSERT_TRUE(FUniformExpressionSet::Evaluate(Mixed, PreshaderInputs(Mixed, .5f), Result));
	EXPECT_FLOAT_EQ(ReadFloat(Result.GetUniformPayload(), MaterialUniformHeaderBytes), -1.125f);
	EXPECT_FLOAT_EQ(ReadFloat(Result.GetUniformPayload(), MaterialUniformHeaderBytes + 12), 0.f);
}

TEST(FMaterialRenderRepresentationTests, LongChainReusesScratchAcrossDisjointLifetimes)
{
	using namespace Durin;
	using enum EPreshaderOpcode;
	for (const uint16 Slots : std::array<uint16, 4>{2, 32, 33, FMaterialPreshader::MaxScratchSlots})
	{
		SCOPED_TRACE(Slots);
		FUniformExpressionData Candidate = *MakeRenderFixture();
		auto& P = Candidate.Preshader;
		P.ScratchSlots = Slots;
		const auto Last = static_cast<uint16>(Slots * 4); // One output slot precedes scratch.
		const auto Scalar = static_cast<uint16>(Last + 3);
		P.Loads = {{0, Last, 0, 3}, {1, Scalar, 0, 1}};
		P.Constants = {{4, 3, {1.f, 2.f, 3.f}}};
		P.Instructions.assign(1025, {Negate, 3, Last, {{{Last, 3}}}, 1});
		P.Instructions.push_back({Dot, 1, 3, {{{Last, 3}, {4, 3}}}, 2});
		// Reuse the retired vector without disturbing the adjacent scalar.
		P.Instructions.push_back({Swizzle, 3, Last, {{{Scalar, 1}}}, 1});
		P.Instructions.push_back({Multiply, 3, 0, {{{Last, 3}, {4, 3}}}, 2});
		const auto Program = FUniformProgramAdmission::Admit(Candidate);
		ASSERT_TRUE(Program);
		FMaterialRenderRepresentation Result;
		for (const float Scale : {2.f, -.5f})
		{
			ASSERT_TRUE(FUniformExpressionSet::Evaluate(*Program, PreshaderInputs(*Program, Scale), Result));
			EXPECT_EQ(Result.GetProgram(), Program->get());
			const std::array<float, 4> Expected{Scale, Scale * 2, Scale * 3, -14.f};
			const auto Payload = Result.GetUniformPayload();
			ASSERT_EQ(Payload.size(), MaterialUniformHeaderBytes + sizeof(Expected));
			EXPECT_EQ(std::memcmp(Payload.data() + MaterialUniformHeaderBytes, Expected.data(), sizeof(Expected)), 0);
		}
	}
}

TEST(FMaterialRenderRepresentationTests, EmptyAndDirectProgramsRejectInvalidValues)
{
	using namespace Durin;
	const auto Empty = std::make_shared<FMaterialShaderMap>(Durin::Testing::MakeUniformProgram().value());
	const auto Direct = std::make_shared<FMaterialShaderMap>(MakeRenderFixture());
	const auto& Program = Direct->GetUniformExpressionSet();
	const auto Scale = Program.FindInput(FGuid{2,0,0,1}).value();
	const auto Values = PreshaderInputs(Direct->GetUniformProgram(), .25f);
	FUniformExpressionCache Cache;
	ASSERT_TRUE(Cache.Evaluate(Empty, FMaterialUniformInputs(Empty->GetUniformProgram())));
	EXPECT_EQ(Cache.GetRepresentation().GetUniformPayload().size(), MaterialUniformHeaderBytes);
	ASSERT_TRUE(Cache.Evaluate(Direct, Values));
	const auto Retained = Cache.GetRepresentation();
	ASSERT_TRUE(Cache.Evaluate(Direct, Values));
	const std::array<float, 4> Expected{1.f, 2.f, 3.f, .25f};
	ASSERT_EQ(Retained.GetUniformPayload().size(), MaterialUniformHeaderBytes + sizeof(Expected));
	EXPECT_EQ(std::memcmp(Retained.GetUniformPayload().data() + MaterialUniformHeaderBytes, Expected.data(), sizeof(Expected)), 0);
	auto Invalid = Values;
	EXPECT_FALSE(Invalid.SetParameter(Scale, FVector3(1)));
	EXPECT_FALSE(Invalid.SetParameter(Scale, std::numeric_limits<float>::infinity()));
	EXPECT_EQ(Invalid, Values);
	EXPECT_FALSE(Cache.Evaluate(Direct, FMaterialUniformInputs(Direct->GetUniformProgram())));
	EXPECT_FALSE(Cache.IsEvaluatedFor(Direct.get()));
	EXPECT_FALSE(Cache.GetRetainedUniformRange(Direct.get()).Buffer);
	ASSERT_TRUE(Cache.Evaluate(Direct, Values));
	EXPECT_EQ(Cache.GetRepresentation(), Retained);
}

TEST(FMaterialRenderRepresentationTests, SnapshotsRetainProgramsAndCacheReuseRequiresTheSameMap)
{
	using namespace Durin;
	FMaterialRenderRepresentation Retained;
	std::weak_ptr<const FUniformExpressionSet> Program;
	{
		auto Map = std::make_shared<FMaterialShaderMap>(MakeRenderFixture());
		auto Copy = std::make_shared<FMaterialShaderMap>(*Map);
		const std::weak_ptr<const FMaterialShaderMap> Owner = Map;
		Program = Map->GetUniformProgram();
		const auto First = PreshaderInputs(Map->GetUniformProgram(), .25f);
		const auto Second = PreshaderInputs(Copy->GetUniformProgram(), .75f);
		FUniformExpressionCache Cache;
		ASSERT_TRUE(Cache.Evaluate(Map, First));
		Retained = Cache.GetRepresentation();
		EXPECT_EQ(Retained.GetProgram(), Map->GetUniformProgram().get());
		Cache.InvalidateResources();
		EXPECT_TRUE(Cache.IsEvaluatedFor(Map.get()));
		EXPECT_FALSE(Cache.IsEvaluatedFor(Copy.get()));
		ASSERT_TRUE(Cache.Evaluate(Map, First));
		EXPECT_EQ(Cache.GetRepresentation(), Retained);
		ASSERT_TRUE(Cache.Evaluate(Copy, Second));
		EXPECT_TRUE(Cache.IsEvaluatedFor(Copy.get()));
		EXPECT_FALSE(Cache.IsEvaluatedFor(Map.get()));
		EXPECT_FLOAT_EQ(ReadFloat(Cache.GetRepresentation().GetUniformPayload(), MaterialUniformHeaderBytes + 12), .75f);
		EXPECT_NE(Cache.GetRepresentation(), Retained);
		ASSERT_TRUE(Cache.Evaluate(Map, First));
		EXPECT_EQ(Cache.GetRepresentation(), Retained);
		Map.reset();
		EXPECT_TRUE(Owner.expired());
	}
	EXPECT_FALSE(Program.expired());
	EXPECT_FLOAT_EQ(ReadFloat(Retained.GetUniformPayload(), MaterialUniformHeaderBytes + 12), .25f);
	Retained = {};
	EXPECT_TRUE(Program.expired());
}

TEST(FMaterialRenderRepresentationTests, CacheTracksProgramAndRecoversAfterArithmeticFailure)
{
	using namespace Durin;
	auto Direct = std::make_shared<FMaterialShaderMap>(MakeRenderFixture());
	auto Computed = std::make_shared<FMaterialShaderMap>(MakeComputedFixture());
	ASSERT_EQ(Direct->GetUniformExpressionSet().Layout, Computed->GetUniformExpressionSet().Layout);
	const auto Values = PreshaderInputs(Direct->GetUniformProgram(), 2.f);
	FUniformExpressionCache Cache;
	ASSERT_TRUE(Cache.Evaluate(Direct, Values));
	const auto First = Cache.GetRepresentation();
	const auto Absent = std::make_shared<FMaterialShaderMap>();
	EXPECT_FALSE(Cache.Evaluate(Absent, Values));
	EXPECT_FALSE(Cache.IsEvaluatedFor(Direct.get()));
	EXPECT_FALSE(FMaterialShaderMap::Register(Absent));
	ASSERT_TRUE(Cache.Evaluate(Direct, Values));
	ASSERT_TRUE(Cache.Evaluate(Computed, PreshaderInputs(Computed->GetUniformProgram(), 2.f)));
	EXPECT_NE(First, Cache.GetRepresentation());
	EXPECT_TRUE(Cache.IsEvaluatedFor(Computed.get()));
	EXPECT_FALSE(Cache.IsUpToDate(Computed.get()));
	const auto Retained = Cache.GetRepresentation();
	Cache.InvalidateUniformExpressionCache();
	EXPECT_FALSE(Cache.Evaluate(Computed, PreshaderInputs(Computed->GetUniformProgram(), 1.e30f)));
	EXPECT_FALSE(Cache.IsEvaluatedFor(Computed.get()));
	EXPECT_FALSE(Cache.IsUpToDate(Computed.get()));
	EXPECT_FALSE(Cache.GetRetainedUniformRange(Computed.get()).Buffer);
	EXPECT_FALSE(Cache.GetRepresentation().GetProgram());
	EXPECT_FLOAT_EQ(ReadFloat(Retained.GetUniformPayload(), MaterialUniformHeaderBytes), 6.f);
	ASSERT_TRUE(Cache.Evaluate(Computed, PreshaderInputs(Computed->GetUniformProgram(), 2.f)));
	EXPECT_EQ(Retained, Cache.GetRepresentation());
}

TEST(FMaterialRenderRepresentationTests, RejectsInvalidPreshaderRecordsAndBounds)
{
	using namespace Durin;
	const auto Reject = [](auto Mutate) {
		auto Candidate = MakeComputedCandidate();
		Mutate(Candidate.Preshader);
		EXPECT_FALSE(FUniformProgramAdmission::Admit(Candidate));
	};
	Reject([](auto& P) { P.Loads[1].InputIndex = 0; });
	Reject([](auto& P) { P.Loads[0].FirstLane = 1; });
	Reject([](auto& P) { P.OutputWidths.clear(); });
	Reject([](auto& P) { P.OutputWidths.front() = 3; });
	Reject([](auto& P) { P.Instructions[0].Sources[0].Offset = 8; }); // unwritten
	Reject([](auto& P) { P.Instructions[1].Sources[0] = {5, 3}; }); // merges two owners
	Reject([](auto& P) { P.Instructions[1].Destination = 6; }); // crosses slot boundary
	Reject([](auto& P) { P.Instructions[2].Destination = 11; });
	Reject([](auto& P) { P.Constants[0].Destination = 4; });
	Reject([](auto& P) { P.Constants[0].Width = 5; });
	Reject([](auto& P) { P.Constants[0].Value[0] = std::numeric_limits<float>::infinity(); });
	Reject([](auto& P) { P.Constants[0].Value[2] = 3; });
	Reject([](auto& P) { P.Instructions[0].Swizzle = 1; });
	Reject([](auto& P) { P.Instructions[1].Op = static_cast<EPreshaderOpcode>(255); });
	Reject([](auto& P) { P.Instructions[1].Width = 2; });
	Reject([](auto& P) { P.Instructions[1].Arity = 4; });
	Reject([](auto& P) { P.Instructions[1].Sources[1].Offset = 7; });
	Reject([](auto& P) { P.Instructions[1].Sources[1].Offset = UINT16_MAX; });
	Reject([](auto& P) { P.Instructions[2].Sources[0].Offset = 2; });
	Reject([](auto& P) { P.Instructions.back().Destination = 0; });
	Reject([](auto& P) { P.Instructions.pop_back(); });
	Reject([](auto& P) { P.ScratchSlots = UINT16_MAX; });
	auto Large = MakeComputedCandidate();
	Large.Layout.UniformPayloadSize = MaterialRenderMaxUniformPayloadBytes + 16;
	EXPECT_FALSE(FUniformProgramAdmission::Admit(Large));
}

#if DURIN_WITH_EDITOR
TEST(FMaterialRenderRepresentationTests, PreshaderEnvelopeLimitsBeforeAllocation)
{
	using namespace Durin;
	using P = FMaterialPreshader;
	EXPECT_TRUE(P::Fits(MaterialMaxParameterDefinitionCount, 0, 0, 0, 0));
	EXPECT_FALSE(P::Fits(MaterialMaxParameterDefinitionCount + 1, 0, 0, 0, 0));
	EXPECT_TRUE(P::Fits(0, P::MaxConstants, 0, 0, 0));
	EXPECT_FALSE(P::Fits(0, P::MaxConstants + 1, 0, 0, 0));
	EXPECT_TRUE(P::Fits(0, 0, 0, P::MaxScratchSlots, 0));
	EXPECT_FALSE(P::Fits(0, 0, 0, P::MaxScratchSlots + 1, 0));
	EXPECT_TRUE(P::Fits(0, 0, 0, 0, P::MaxOutputs));
	EXPECT_FALSE(P::Fits(0, 0, 0, 0, P::MaxOutputs + 1));

	EXPECT_TRUE(P::Fits(0, 0, P::MaxInstructions, 0, 0));
	EXPECT_FALSE(P::Fits(0, 0, P::MaxInstructions + 1, 0, 0));
	constexpr size_t Ops = P::MaxInstructions;
	static_assert(10 + P::RecordBytes(1, 0, Ops, 0) == P::MaxSerializedBytes);
	EXPECT_TRUE(P::Fits(1, 0, Ops, 0, 0));
	EXPECT_FALSE(P::Fits(1, 0, Ops, 0, 1));
	P Program;
	Program.Loads.resize(1);
	Program.Instructions.resize(Ops);
	FByteBuffer Bytes;
	FCanonicalMemoryWriter Writer(Bytes, EArchivePurpose::CookedPayload);
	MaterialCookedPrivate::SerializePreshader(Writer, std::as_const(Program));
	ASSERT_FALSE(Writer.IsError());
	ASSERT_EQ(Bytes.size(), P::MaxSerializedBytes);
	FCanonicalMemoryReader Reader(Bytes, EArchivePurpose::CookedPayload);
	P Restored;
	MaterialCookedPrivate::SerializePreshader(Reader, Restored);
	ASSERT_TRUE(RequireArchiveEnd(Reader));
	EXPECT_EQ(Program, Restored);

	// One additional width byte, with a complete body, must fail on counts alone.
	Bytes[8] = std::byte{1};
	Bytes.push_back(std::byte{});
	FCanonicalMemoryReader Oversize(Bytes, EArchivePurpose::CookedPayload);
	P Rejected;
	MaterialCookedPrivate::SerializePreshader(Oversize, Rejected);
	EXPECT_TRUE(Oversize.IsError());
	EXPECT_TRUE(Rejected.Instructions.empty());
	EXPECT_TRUE(Rejected.Loads.empty());
	EXPECT_TRUE(Rejected.OutputWidths.empty());
}
#endif

TEST(FMaterialRenderRepresentationTests, AdmissionTracksOwnershipWithoutImposingAllocatorLiveness)
{
	using namespace Durin;
	auto Candidate = MakeComputedCandidate();
	auto& P = Candidate.Preshader;
	// The extra constant dies unread when its range is reused. The last slot stays unused.
	P.ScratchSlots = 4;
	P.Constants.push_back({12, 3, {1, 2, 3}});
	P.Instructions.insert(P.Instructions.begin(), {EPreshaderOpcode::Swizzle, 3, 12, {{{4, 3}}}, 1, 36});
	P.Instructions[2].Sources[0] = {12, 3};
	const auto Program = FUniformProgramAdmission::Admit(Candidate);
	ASSERT_TRUE(Program);
	FMaterialRenderRepresentation Actual, Reference;
	const auto Values = PreshaderInputs(*Program, 2.f);
	ASSERT_TRUE(FUniformExpressionSet::Evaluate(*Program, Values, Actual));
	const auto Default = MakeComputedFixture();
	ASSERT_TRUE(FUniformExpressionSet::Evaluate(Default, PreshaderInputs(Default, 2.f), Reference));
	EXPECT_EQ(Actual, Reference);

	// Overwriting lane 12 invalidates the whole old value, including lane 13.
	P.Constants.push_back({12, 1, {1.f}});
	P.Instructions.front().Sources[0] = {13, 1};
	P.Instructions.front().Swizzle = 0;
	EXPECT_FALSE(FUniformProgramAdmission::Admit(Candidate));
}

#if DURIN_WITH_EDITOR
TEST(FMaterialRenderRepresentationTests, CookedPreshaderRejectsEveryTruncatedPrefix)
{
	using namespace Durin;
	auto Fixture = MakeComputedCandidate();
	FByteBuffer Bytes;
	FCanonicalMemoryWriter Writer(Bytes, EArchivePurpose::CookedPayload);
	MaterialCookedPrivate::SerializePreshader(Writer, std::as_const(Fixture.Preshader));
	ASSERT_FALSE(Writer.IsError());
	ASSERT_EQ(Bytes.size(), 10 + 1 + 2 * 6 + 19 + 5 * 18);
	for (size_t End = 0; End < Bytes.size(); ++End)
	{
		FCanonicalMemoryReader Reader(FByteView(Bytes).first(End), EArchivePurpose::CookedPayload);
		FMaterialPreshader Partial;
		MaterialCookedPrivate::SerializePreshader(Reader, Partial);
		ASSERT_TRUE(Reader.IsError()) << End;
		EXPECT_TRUE(Partial.Loads.empty() && Partial.Constants.empty() && Partial.Instructions.empty()
			&& Partial.OutputWidths.empty()) << End;
	}
	FCanonicalMemoryReader Reader(Bytes, EArchivePurpose::CookedPayload);
	FUniformExpressionData Restored = *MakeRenderFixture();
	MaterialCookedPrivate::SerializePreshader(Reader, Restored.Preshader);
	ASSERT_TRUE(RequireArchiveEnd(Reader));
	ASSERT_TRUE(FUniformProgramAdmission::Admit(Restored));
	EXPECT_EQ(Restored.Preshader, Fixture.Preshader);
	for (size_t Field = 0; Field < 5; ++Field)
	{
		auto Bad = Bytes;
		Bad[Field * 2] = Bad[Field * 2 + 1] = std::byte{0xff};
		FCanonicalMemoryReader Invalid(Bad, EArchivePurpose::CookedPayload);
		FMaterialPreshader Program;
		MaterialCookedPrivate::SerializePreshader(Invalid, Program);
		EXPECT_TRUE(Invalid.IsError());
		EXPECT_TRUE(Program.Loads.empty());
		EXPECT_TRUE(Program.Constants.empty());
		EXPECT_TRUE(Program.Instructions.empty());
	}
}
#endif

TEST(FMaterialRenderRepresentationTests, CompiledLayoutPreservesTypedValuesAndSampling)
{
	using namespace Durin;
	const FGuid UV = FGuid::NewGuid(), Tint = FGuid::NewGuid(), Texture = FGuid::NewGuid();
	FUniformExpressionData Data;
	Data.NumericParameters = {{UV, EMaterialParameterType::Vector2}, {Tint, EMaterialParameterType::Vector4}};
	Data.TextureParameters = {{Texture, 0}};
	Data.Layout.Resources = {EMaterialTextureDimension::Texture2D};
	Data.Preshader.OutputWidths = {4, 2};
	Data.Preshader.Loads = {{1, 0, 0, 4}, {0, 4, 0, 2}};
	const auto Compiled = Testing::MakeUniformProgram(std::move(Data)).value();
	ASSERT_TRUE(Compiled);
	FMaterialRenderRepresentation Representation;
	ASSERT_TRUE(Testing::EvaluateTestUniforms(Compiled, Representation, {
		{UV, FMaterialParameterValue::MakeVector2(FVector2(2.0, 3.0))},
		{Tint, FMaterialParameterValue::MakeVector4(FVector4(0.1, 0.2, 0.3, 0.4))},
		{Texture, FMaterialParameterValue::MakeTexture(nullptr, ESamplerSourceMode::SharedClamp, EMaterialTextureFallback::FlatRGNormal)}}));
	EXPECT_EQ(Representation.GetLayout().Identity, Compiled->Layout.Identity);
	ASSERT_EQ(Representation.GetResources().size(), 1u);
	EXPECT_FALSE(Representation.GetResources()[0].Sampler);
	EXPECT_EQ(Representation.GetResources()[0].Fallback, EMaterialTextureFallback::FlatRGNormal);
	const auto UVOffset = MaterialUniformHeaderBytes + 16;
	const auto TintOffset = MaterialUniformHeaderBytes;
	EXPECT_FLOAT_EQ(ReadFloat(Representation.GetUniformPayload(), UVOffset), 2.0f);
	EXPECT_FLOAT_EQ(ReadFloat(Representation.GetUniformPayload(), UVOffset + 4), 3.0f);
	EXPECT_FLOAT_EQ(ReadFloat(Representation.GetUniformPayload(), UVOffset + 8), 0.0f);
	EXPECT_FLOAT_EQ(ReadFloat(Representation.GetUniformPayload(), TintOffset + 12), 0.4f);
	EXPECT_TRUE(std::ranges::all_of(Representation.GetUniformPayload().first(MaterialUniformHeaderBytes),
		[](std::byte Byte) { return Byte == std::byte{}; }));
	EXPECT_FALSE(Testing::EvaluateTestUniforms(Compiled, Representation, {
		{UV, FVector2(0)}, {Tint, FVector4(0)}, {Texture, FMaterialParameterValue::MakeTexture(nullptr, {}, static_cast<EMaterialTextureFallback>(255))}}));
	EXPECT_FALSE(Testing::EvaluateTestUniforms(Compiled, Representation, {
		{UV, FVector2(0)}, {Tint, FVector4(0)}, {Texture, FMaterialParameterValue::MakeTextureCube(nullptr)}}));
	FUniformExpressionData CubeData;
	CubeData.TextureParameters = {{Texture, 0}};
	CubeData.Layout.Resources = {EMaterialTextureDimension::TextureCube};
	const auto Cube = Testing::MakeUniformProgram(std::move(CubeData)).value();
	ASSERT_TRUE(Cube);
	ASSERT_TRUE(Testing::EvaluateTestUniforms(Cube, Representation, {}));
	ASSERT_EQ(Representation.GetResources().size(), 1u);
	EXPECT_EQ(Representation.GetResources()[0].Dimension, EMaterialTextureDimension::TextureCube);
	EXPECT_EQ(Representation.GetResources()[0].Fallback, EMaterialTextureFallback::White);
	const auto Empty = Durin::Testing::MakeUniformProgram().value();
	ASSERT_TRUE(Empty);
	ASSERT_TRUE(Testing::EvaluateTestUniforms(Empty, Representation, {}));
	EXPECT_TRUE(Representation.GetResources().empty());
	EXPECT_EQ(Representation.GetUniformPayload().size(), MaterialUniformHeaderBytes);
}
