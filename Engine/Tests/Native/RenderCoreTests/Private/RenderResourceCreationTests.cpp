#include "Shader/ShaderMapPreparation.h"
#include "Tasks/TaskScheduler.h"
#include <gtest/gtest.h>

#include "RenderResourceCreation.h"
#include "RenderResourcePreparation.h"
#include "Shader/Shader.h"
#include "DynamicRHI.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "Threading/ThreadEvent.h"
#include "RHICommandList.h"
#include "Threading/Runnable.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		using EDependency = ERenderResourceGenerationDependency;
		using FResult = TRenderResourceCreateResult<int>;
		using FSlot = TRenderResourceCreationSlot<int>;
		struct FTestPreparation final : FRenderPreparationDependency
		{
			bool bPending = false;
			auto IsPending() const -> bool override { return bPending; }
		};

		auto MakeError(
			EDependency RetryDependencies = EDependency::Shader,
			ERenderResourceCreateErrorReason Reason =
				ERenderResourceCreateErrorReason::Unspecified)
			-> FRenderResourceCreateError
		{
			return {
				.Category = ERenderResourceCreateErrorCategory::ShaderCompile,
				.Reason = Reason,
				.Context = "TestResource",
				.Identity = "variant=1",
				.Cause = std::string("Shader entry-point request is invalid."),
				.RetryDependencies = RetryDependencies,
			};
		}

		TEST(FRenderResourceCreationTests, UnpreparedShadersDeferOnlyTheirAttemptAndRetryWithoutGenerationChange)
		{
			FShaderType Type("PendingSlotShader", "/Unit/PendingSlot", EShaderFrequency::Vertex, "VertexMain");
			const FShaderType* Types[] = {&Type};
			FSlot Slot;
			FRenderResourceGeneration Generation;
			uint32 Diagnostics = 0;
			auto Report = [&](const FRenderResourceCreateDiagnostic&) { ++Diagnostics; };
			{
				FPreparedShaderMapScope Scope;
				EXPECT_EQ(Slot.Resolve(Generation, [&] {
					FShaderMapBase Map;
					const auto Completion = InitializeShaderMapFromTypes(Map, Types, FShaderCompileOptions(VulkanShaderTarget));
					EXPECT_FALSE(Completion);
					EXPECT_EQ(Completion.Status, ERenderResourceAvailability::Pending);
					EXPECT_TRUE(Completion.Error.empty());
					if (Completion.Status == ERenderResourceAvailability::Pending) return FResult::Pending();
					return FResult::Failure(MakeError());
				}, Report), nullptr);
				EXPECT_EQ(Slot.GetAvailability(), ERenderResourceAvailability::Pending);
				EXPECT_FALSE(Slot.GetFailure());
				EXPECT_EQ(Diagnostics, 0u);
				// An earlier pending shader must not hide an independent terminal error.
				FSlot FailedSlot;
				EXPECT_EQ(FailedSlot.Resolve(Generation, [] { return FResult::Failure(MakeError()); }, Report), nullptr);
				EXPECT_EQ(FailedSlot.GetAvailability(), ERenderResourceAvailability::Failed);
				EXPECT_EQ(Diagnostics, 1u);
			}
			FPreparedShaderMapScope NextCapture;
			const auto* Product = Slot.Resolve(Generation, [] { return FResult::Success(42); }, Report);
			ASSERT_NE(Product, nullptr);
			EXPECT_EQ(*Product, 42);
			EXPECT_EQ(Slot.GetAvailability(), ERenderResourceAvailability::Ready);
			EXPECT_EQ(Diagnostics, 1u);
		}

		TEST(FRenderResourceCreationTests, ExplicitPendingPropagatesThroughNestedSlotsWithoutHidingSiblingFailure)
		{
			FSlot Parent, Child, FailedSibling;
			uint32 Diagnostics = 0;
			auto Report = [&](const auto&) { ++Diagnostics; };
			{
				FRenderResourceAttemptState Attempt;
				FRenderPipelinePreparationScope Scope(Attempt, {});
				EXPECT_EQ(Parent.Resolve({}, [&] {
					EXPECT_EQ(Child.Resolve({}, [] { return FResult::Pending(); }, Report), nullptr);
					return FResult::Failure(MakeError());
				}, Report), nullptr);
				EXPECT_EQ(Parent.GetAvailability(), ERenderResourceAvailability::Pending);
				EXPECT_FALSE(Parent.GetFailure());
				EXPECT_TRUE(Scope.HasPending());
				EXPECT_EQ(Diagnostics, 0u);
				EXPECT_EQ(FailedSibling.Resolve({}, [] { return FResult::Failure(MakeError()); }, Report), nullptr);
				EXPECT_EQ(FailedSibling.GetAvailability(), ERenderResourceAvailability::Failed);
				EXPECT_EQ(Diagnostics, 1u);
			}
			EXPECT_NE(Parent.Resolve({}, [] { return FResult::Success(42); }, Report), nullptr);
			EXPECT_EQ(Parent.GetAvailability(), ERenderResourceAvailability::Ready);
			EXPECT_EQ(Diagnostics, 1u);
		}

		TEST(FRenderResourceCreationTests, PendingDependencyPollsWithoutRepeatingFactoryAndResumesOnCompletion)
		{
			FSlot Slot;
			auto Dependency = std::make_shared<FTestPreparation>();
			Dependency->bPending = true;
			uint32 Attempts = 0;
			auto Report = [](const auto&) { ADD_FAILURE() << "Pending is not a failure"; };
			auto Factory = [&] {
				++Attempts;
				FRenderPipelinePreparationScope::RetainPreparation(Dependency);
				return Dependency->bPending ? FResult::Pending() : FResult::Success(42);
			};
			for (int Index = 0; Index < 15; ++Index)
			{
				FRenderResourceAttemptState Attempt;
				FRenderPipelinePreparationScope Scope(Attempt, {});
				EXPECT_EQ(Slot.Resolve({}, Factory, Report), nullptr);
				EXPECT_TRUE(Scope.HasPending());
			}
			EXPECT_EQ(Attempts, 1u);
			Dependency->bPending = false;
			const auto* Result = Slot.Resolve({}, Factory, Report);
			ASSERT_NE(Result, nullptr);
			EXPECT_EQ(*Result, 42);
			EXPECT_EQ(Attempts, 2u);
		}

		TEST(FRenderResourceCreationTests, PartialDependencyProgressRetriesAndTerminalFailureIsNotHidden)
		{
			FSlot Slot;
			auto First = std::make_shared<FTestPreparation>();
			auto Second = std::make_shared<FTestPreparation>();
			First->bPending = Second->bPending = true;
			uint32 Attempts = 0, Diagnostics = 0;
			auto Factory = [&] {
				++Attempts;
				FRenderPipelinePreparationScope::RetainPreparation(First);
				FRenderPipelinePreparationScope::RetainPreparation(Second);
				return First->bPending || Second->bPending ? FResult::Pending() : FResult::Failure(MakeError());
			};
			auto Report = [&](const auto&) { ++Diagnostics; };
			EXPECT_EQ(Slot.Resolve({}, Factory, Report), nullptr);
			First->bPending = false;
			EXPECT_EQ(Slot.Resolve({}, Factory, Report), nullptr);
			EXPECT_EQ(Slot.Resolve({}, Factory, Report), nullptr);
			EXPECT_EQ(Attempts, 2u);
			Second->bPending = false;
			EXPECT_EQ(Slot.Resolve({}, Factory, Report), nullptr);
			EXPECT_EQ(Attempts, 3u);
			EXPECT_EQ(Diagnostics, 1u);
			EXPECT_EQ(Slot.GetAvailability(), ERenderResourceAvailability::Failed);
		}

		TEST(FRenderResourceCreationTests, PendingDependencyDoesNotSuppressGenerationChangeOrNestedPending)
		{
			FSlot Parent, Child;
			auto Dependency = std::make_shared<FTestPreparation>();
			Dependency->bPending = true;
			uint32 Attempts = 0;
			auto Report = [](const auto&) {};
			FRenderResourceGeneration Generation;
			auto Factory = [&] {
				++Attempts;
				FRenderPipelinePreparationScope::RetainPreparation(Dependency);
				return FResult::Pending();
			};
			EXPECT_EQ(Child.Resolve(Generation, Factory, Report), nullptr);
			{
				FRenderResourceAttemptState Attempt;
				FRenderPipelinePreparationScope Scope(Attempt, {});
				EXPECT_EQ(Parent.Resolve(Generation, [&] {
					EXPECT_EQ(Child.Resolve(Generation, Factory, Report), nullptr);
					return FResult::Success(42);
				}, Report), nullptr);
				EXPECT_TRUE(Scope.HasPending());
				EXPECT_EQ(Parent.GetAvailability(), ERenderResourceAvailability::Pending);
				EXPECT_EQ(Attempts, 1u);
			}
			++Generation.Shader;
			EXPECT_EQ(Child.Resolve(Generation, Factory, Report), nullptr);
			EXPECT_EQ(Attempts, 2u);
			Child.Reset();
			EXPECT_EQ(Child.Resolve(Generation, Factory, Report), nullptr);
			EXPECT_EQ(Attempts, 3u);
		}

		TEST(FRenderResourceCreationTests, PreparationLeasesAreReleasedOnPublicationFailureCancellationResetAndGenerationChange)
		{
			FSlot Slot;
			std::weak_ptr<const FTestPreparation> Lifetime;
			auto Report = [](const auto&) {};
			auto Pend = [&] {
				Slot.Reset();
				auto Lease = std::make_shared<FTestPreparation>();
				Lifetime = Lease;
				EXPECT_EQ(Slot.Resolve({}, [&] {
					FRenderPipelinePreparationScope::RetainPreparation(Lease);
					return FResult::Pending();
				}, Report), nullptr);
				Lease.reset();
				EXPECT_FALSE(Lifetime.expired());
			};
			Pend();
			EXPECT_NE(Slot.Resolve({}, [] { return FResult::Success(42); }, Report), nullptr);
			EXPECT_TRUE(Lifetime.expired());
			Pend();
			EXPECT_EQ(Slot.Resolve({}, [] { return FResult::Failure(MakeError()); }, Report), nullptr);
			EXPECT_TRUE(Lifetime.expired());
			Pend();
			EXPECT_EQ(Slot.Resolve({}, [] { return FResult::Canceled(); }, Report), nullptr);
			EXPECT_TRUE(Lifetime.expired());
			Pend();
			Slot.Reset();
			EXPECT_TRUE(Lifetime.expired());
			Pend();
			FRenderResourceGeneration Reloaded;
			++Reloaded.Shader;
			EXPECT_EQ(Slot.Resolve(Reloaded, [&] {
				EXPECT_TRUE(Lifetime.expired());
				return FResult::Pending();
			}, Report), nullptr);
		}

		TEST(FRenderResourceCreationTests, CancellationDoesNotReportFailureOrSuppressRetry)
		{
			FSlot Slot;
			FRenderResourceGeneration Generation;
			uint32 Diagnostics = 0;
			auto Report = [&](const FRenderResourceCreateDiagnostic&) { ++Diagnostics; };
			EXPECT_EQ(Slot.Resolve(Generation, [] { return FResult::Canceled(); }, Report), nullptr);
			EXPECT_EQ(Slot.GetAvailability(), ERenderResourceAvailability::Canceled);
			EXPECT_EQ(Diagnostics, 0u);
			const auto* Product = Slot.Resolve(Generation, [] { return FResult::Success(42); }, Report);
			ASSERT_NE(Product, nullptr);
			EXPECT_EQ(*Product, 42);
			EXPECT_EQ(Diagnostics, 0u);
		}

		TEST(FRenderResourceCreationTests, FingerprintsUseResourceIdentityAndIgnoreDiagnosticWording)
		{
			auto First = MakeError(); First.Cause = std::string("first wording");
			auto Second = First; Second.Cause = std::string("different wording"); Second.AttemptedGeneration.Shader = 99;
			EXPECT_EQ(First.GetFingerprint(), Second.GetFingerprint());
			Second.Identity = "/Other/Source"; EXPECT_NE(First.GetFingerprint(), Second.GetFingerprint());
			Second = First;
			Second.Reason = ERenderResourceCreateErrorReason::PipelinePreparationRejected;
			EXPECT_NE(First.GetFingerprint(), Second.GetFingerprint());
		}

		TEST(FRenderResourceCreationTests, StoredFailureOwnsCauseAfterProducerDestruction)
		{
			FSlot Slot; std::optional<FRenderResourceCreateDiagnostic> Report;
			Slot.Resolve({}, [] {
				auto Error = MakeError(); Error.Cause = std::string("Cannot read /Temporary/Source: permission denied");
				return FResult::Failure(std::move(Error));
			}, [&](auto Diagnostic) { Report = std::move(Diagnostic); });
			Slot.Reset(); ASSERT_TRUE(Report && Report->Error);
			EXPECT_EQ(FormatRenderResourceCreateError(*Report->Error), "Cannot read /Temporary/Source: permission denied");
		}

		TEST(
			FRenderResourceCreationTests,
			StructuredReasonParticipatesInFailureIdentity)
		{
			const FRenderResourceCreateError Generic = MakeError();
			const FRenderResourceCreateError FullscreenGeometryUnavailable = MakeError(
				EDependency::Shader,
				ERenderResourceCreateErrorReason::FullscreenGeometryUnavailable);
			EXPECT_NE(Generic.GetFingerprint(),
				FullscreenGeometryUnavailable.GetFingerprint());
		}

		TEST(
			FRenderResourceCreationTests,
			InitialFailureIsSuppressedUntilRelevantGenerationChanges)
		{
			FSlot Slot(EDependency::Shader | EDependency::Device);
			FRenderResourceGeneration Generation;
			int Attempts = 0;
			std::vector<FRenderResourceCreateDiagnostic> Diagnostics;
			auto Factory = [&]() {
				++Attempts;
				return Attempts == 1
					? FResult::Failure(MakeError())
					: FResult::Success(42);
			};
			auto Reporter = [&](FRenderResourceCreateDiagnostic Diagnostic) {
				Diagnostics.push_back(std::move(Diagnostic));
			};

			EXPECT_EQ(Slot.Resolve(Generation, Factory, Reporter), nullptr);
			EXPECT_EQ(Slot.Resolve(Generation, Factory, Reporter), nullptr);
			EXPECT_EQ(Attempts, 1);
			EXPECT_EQ(Diagnostics.size(), 1);

			++Generation.Manual;
			EXPECT_EQ(Slot.Resolve(Generation, Factory, Reporter), nullptr);
			EXPECT_EQ(Attempts, 1);

			++Generation.Shader;
			ASSERT_NE(Slot.Resolve(Generation, Factory, Reporter), nullptr);
			EXPECT_EQ(*Slot.GetPayload(), 42);
			EXPECT_EQ(Attempts, 2);
			ASSERT_EQ(Diagnostics.size(), 2);
			EXPECT_EQ(
				Diagnostics.back().Kind,
				ERenderResourceCreateDiagnosticKind::Recovery);
			ASSERT_TRUE(Diagnostics.back().Error.has_value());
			EXPECT_EQ(Diagnostics.back().Error->Context, "TestResource");
			EXPECT_EQ(Diagnostics.back().Error->Identity, "variant=1");
		}

		TEST(
			FRenderResourceCreationTests,
			LateFailureDoesNotPublishPartialCandidate)
		{
			struct FCandidate
			{
				int FirstStep = 0;
				int SecondStep = 0;
			};
			using FCandidateResult = TRenderResourceCreateResult<FCandidate>;
			TRenderResourceCreationSlot<FCandidate> Slot(EDependency::Device);
			FRenderResourceGeneration Generation;
			auto Reporter = [](const FRenderResourceCreateDiagnostic&) {};

			FCandidate Candidate{.FirstStep = 7};
			EXPECT_EQ(
				Slot.Resolve(
					Generation,
					[&]() {
						return FCandidateResult::Failure(
							MakeError(EDependency::Device));
					},
					Reporter),
				nullptr);
			EXPECT_EQ(Slot.GetPayload(), nullptr);
		}

		TEST(
			FRenderResourceCreationTests,
			FailedShaderRefreshExposesNoPayload)
		{
			FSlot Slot(EDependency::Shader | EDependency::Device);
			FRenderResourceGeneration Generation;
			int Attempts = 0;
			auto Reporter = [](const FRenderResourceCreateDiagnostic&) {};
			auto Factory = [&]() {
				++Attempts;
				if (Attempts == 2)
				{
					EXPECT_EQ(
						Slot.GetAvailability(),
						ERenderResourceAvailability::Pending);
					EXPECT_EQ(Slot.GetPayload(), nullptr);
				}
				return Attempts == 1
					? FResult::Success(11)
					: FResult::Failure(MakeError());
			};

			ASSERT_NE(Slot.Resolve(Generation, Factory, Reporter), nullptr);
			++Generation.Shader;
			EXPECT_EQ(Slot.Resolve(Generation, Factory, Reporter), nullptr);
			EXPECT_EQ(Slot.Resolve(Generation, Factory, Reporter), nullptr);
			EXPECT_EQ(Slot.GetPayload(), nullptr);
			EXPECT_EQ(
				Slot.GetAvailability(),
				ERenderResourceAvailability::Failed);
			ASSERT_NE(Slot.GetFailure(), nullptr);
			EXPECT_EQ(Attempts, 2);
		}

		TEST(
			FRenderResourceCreationTests,
			SuccessfulRefreshAtomicallyReplacesPayload)
		{
			FSlot Slot(EDependency::Shader);
			FRenderResourceGeneration Generation;
			int Attempts = 0;
			auto Reporter = [](const FRenderResourceCreateDiagnostic&) {};
			auto Factory = [&]() {
				++Attempts;
				if (Attempts == 2)
				{
					EXPECT_EQ(
						Slot.GetAvailability(),
						ERenderResourceAvailability::Pending);
					EXPECT_EQ(Slot.GetPayload(), nullptr);
				}
				return FResult::Success(Attempts == 1 ? 4 : 8);
			};

			ASSERT_NE(Slot.Resolve(Generation, Factory, Reporter), nullptr);
			EXPECT_EQ(*Slot.GetPayload(), 4);
			Generation.Advance(EDependency::Shader);
			ASSERT_NE(Slot.Resolve(Generation, Factory, Reporter), nullptr);
			EXPECT_EQ(*Slot.GetPayload(), 8);
			EXPECT_EQ(
				Slot.GetPayloadGeneration().Shader,
				Generation.Shader);
			EXPECT_EQ(
				Slot.GetAvailability(),
				ERenderResourceAvailability::Ready);
		}

		TEST(
			FRenderResourceCreationTests,
			DeviceGenerationClearsPayloadBeforeRetry)
		{
			FSlot Slot(EDependency::Shader | EDependency::Device);
			FRenderResourceGeneration Generation;
			int Attempts = 0;
			auto Reporter = [](const FRenderResourceCreateDiagnostic&) {};
			auto Factory = [&]() {
				++Attempts;
				return Attempts == 1
					? FResult::Success(9)
					: FResult::Failure(MakeError(EDependency::Device));
			};

			ASSERT_NE(Slot.Resolve(Generation, Factory, Reporter), nullptr);
			++Generation.Device;
			EXPECT_EQ(Slot.Resolve(Generation, Factory, Reporter), nullptr);
			EXPECT_EQ(Slot.GetPayload(), nullptr);
			EXPECT_EQ(
				Slot.GetAvailability(),
				ERenderResourceAvailability::Failed);
			ASSERT_NE(Slot.GetFailure(), nullptr);
		}

		TEST(
			FRenderResourceCreationTests,
			ReentrantResolveDoesNotInvokeFactoryTwiceOrExposePartialPayload)
		{
			FSlot Slot(EDependency::Shader);
			FRenderResourceGeneration Generation;
			int Attempts = 0;
			auto Reporter = [](const FRenderResourceCreateDiagnostic&) {};
			auto Factory = [&]() -> FResult {
				++Attempts;
				EXPECT_EQ(
					Slot.GetAvailability(),
					ERenderResourceAvailability::Pending);
				EXPECT_EQ(Slot.GetPayload(), nullptr);
				EXPECT_EQ(
					Slot.Resolve(
						Generation,
						[]() { return FResult::Success(99); },
						Reporter),
					nullptr);
				return FResult::Success(5);
			};

			ASSERT_NE(Slot.Resolve(Generation, Factory, Reporter), nullptr);
			EXPECT_EQ(Attempts, 1);
			EXPECT_EQ(*Slot.GetPayload(), 5);
		}

		TEST(
			FRenderResourceCreationTests,
			ReentrantRefreshExposesNoPayload)
		{
			FSlot Slot(EDependency::Shader);
			FRenderResourceGeneration Generation;
			auto Reporter = [](const FRenderResourceCreateDiagnostic&) {};
			ASSERT_NE(
				Slot.Resolve(
					Generation,
					[]() { return FResult::Success(6); },
					Reporter),
				nullptr);
			Generation.Advance(EDependency::Shader);
			int NestedFactoryCalls = 0;

			ASSERT_NE(
				Slot.Resolve(
					Generation,
					[&]() {
						EXPECT_EQ(
							Slot.GetAvailability(),
							ERenderResourceAvailability::Pending);
						int* Fallback = Slot.Resolve(
							Generation,
							[&]() {
								++NestedFactoryCalls;
								return FResult::Success(99);
							},
							Reporter);
						EXPECT_EQ(Fallback, nullptr);
						return FResult::Success(7);
					},
					Reporter),
				nullptr);
			EXPECT_EQ(NestedFactoryCalls, 0);
			EXPECT_EQ(*Slot.GetPayload(), 7);
		}

		TEST(
			FRenderResourceCreationTests,
			RepeatedFailureReportsOnceAndRecoveryReportsOnce)
		{
			FSlot Slot(EDependency::Manual);
			FRenderResourceGeneration Generation;
			int Attempts = 0;
			std::vector<FRenderResourceCreateDiagnostic> Diagnostics;
			auto Factory = [&]() {
				++Attempts;
				return Attempts == 1
					? FResult::Failure(MakeError(EDependency::Manual))
					: FResult::Success(3);
			};
			auto Reporter = [&](FRenderResourceCreateDiagnostic Diagnostic) {
				Diagnostics.push_back(std::move(Diagnostic));
			};

			EXPECT_EQ(Slot.Resolve(Generation, Factory, Reporter), nullptr);
			EXPECT_EQ(Slot.Resolve(Generation, Factory, Reporter), nullptr);
			ASSERT_EQ(Diagnostics.size(), 1);
			++Generation.Manual;
			ASSERT_NE(Slot.Resolve(Generation, Factory, Reporter), nullptr);
			ASSERT_EQ(Diagnostics.size(), 2);
			EXPECT_EQ(
				Diagnostics.back().Kind,
				ERenderResourceCreateDiagnosticKind::Recovery);
		}

		TEST(
			FRenderResourceCreationTests,
			FailureFingerprintTracksOwnedDiagnosticAndResetClearsState)
		{
			FSlot Slot(EDependency::Manual);
			FRenderResourceGeneration Generation;
			auto Reporter = [](const FRenderResourceCreateDiagnostic&) {};
			const FRenderResourceCreateError Error =
				MakeError(EDependency::Manual);

			EXPECT_EQ(
				Slot.Resolve(
					Generation,
					[&]() { return FResult::Failure(Error); },
					Reporter),
				nullptr);
			ASSERT_NE(Slot.GetFailure(), nullptr);
			ASSERT_TRUE(Slot.GetFailureFingerprint().has_value());
			EXPECT_EQ(
				*Slot.GetFailureFingerprint(),
				Slot.GetFailure()->GetFingerprint());
			EXPECT_EQ(
				Slot.GetAttemptedGeneration(),
				Generation);

			Slot.Reset();
			EXPECT_EQ(Slot.GetPayload(), nullptr);
			EXPECT_EQ(Slot.GetFailure(), nullptr);
			EXPECT_FALSE(Slot.GetFailureFingerprint().has_value());
			EXPECT_EQ(
				Slot.GetAvailability(),
				ERenderResourceAvailability::Uninitialized);
		}
	}
}
