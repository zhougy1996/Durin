#pragma once

#include "CoreMinimal.h"
#include "DerivedDataBuildScheduler.h"
#include "DerivedDataBuildExecution.h"
#include "DerivedDataRequestOwner.h"

namespace Durin::DerivedData
{
	namespace Private { class FBuild; struct FBuildRequestState; struct FBuildSessionState; }

	using FBuildCompletionCallback = TMoveOnlyFunction<void(FBuildCompleteParams&&)>;

	// Prepare successful, immutable outputs before acceptance or storage. An empty diagnostic
	// accepts the product. Rejected hits follow miss policy, invalid local products fail once.
	// The callback must support concurrent requests and must not publish the product.
	enum class EBuildOutputSource : uint8 { Cache, Local };
	using FBuildOutputValidator = std::function<std::string(const FBuildAction&, const FBuildOutput&, EBuildOutputSource)>;

	struct FBuildSessionOptions
	{
		std::optional<FBuildRequestLimits> BuildLimits;
		std::shared_ptr<ICache> Cache;
		FBuildOutputValidator ValidateOutput;
	};

	class FBuildSession
	{
	public:
		DERIVEDDATACACHE_API ~FBuildSession();
		FBuildSession(const FBuildSession&) = delete;
		FBuildSession(FBuildSession&&) noexcept = default;
		auto operator=(const FBuildSession&) -> FBuildSession& = delete;
		auto operator=(FBuildSession&&) noexcept -> FBuildSession& = default;
		// Completes once after execution and any cache-store response, including admission failure.
		// A failed or canceled store preserves a valid local output. Owner cancellation discards it.
		// Callbacks may run inline. Owner waits also include callback completion and capture release.
		DERIVEDDATACACHE_API auto Build(const FBuildDefinition& Definition, const FBuildInputs& Inputs, const FBuildPolicy& Policy, IRequestOwner& Owner, FBuildCompletionCallback&& Completion) -> void;
		DERIVEDDATACACHE_API auto Build(const FBuildAction& Action, const FBuildInputs& Inputs, const FBuildPolicy& Policy, IRequestOwner& Owner, FBuildCompletionCallback&& Completion) -> void;
		DERIVEDDATACACHE_API auto GetName() const -> std::string_view;
	private:
		friend class Private::FBuild;
		explicit FBuildSession(std::shared_ptr<Private::FBuildSessionState> State);
		auto BuildImpl(std::variant<FBuildDefinition, FBuildAction> Request, FBuildCompletionCallback Completion, FBuildInputs Inputs, FBuildPolicy Policy, IRequestOwner& RequestOwner)
			-> void;
		std::shared_ptr<Private::FBuildSessionState> State;
	};

	// Sessions share one lazy cache dispatcher and the module registry. Each submission
	// binds its own resolver and keeps the cache it acquired across Reset().
	class FBuildSessionFactory
	{
	public:
		explicit FBuildSessionFactory(FBuildRequestLimits Limits, FCacheDispatchLimits Dispatch = {})
			: Limits(Limits), Dispatch(Dispatch) {}
		DERIVEDDATACACHE_API auto CreateSession(std::string Name, std::shared_ptr<const IBuildInputResolver> Resolver = {},
			FBuildOutputValidator ValidateOutput = {}) -> FBuildSession;
		// A custom cache supplies its own dispatch limits. Product limits always apply.
		DERIVEDDATACACHE_API auto Reset(std::shared_ptr<ICache> Replacement = {}) -> void;
	private:
		const FBuildRequestLimits Limits;
		const FCacheDispatchLimits Dispatch;
		std::mutex Mutex;
		std::shared_ptr<ICache> Cache;
	};

	class IBuild
	{
	public:
		virtual ~IBuild() = default;
		virtual auto Register(std::shared_ptr<const IBuildFunction> Function)
			-> std::expected<void, std::string> = 0;
		// Binds resolved identities to the currently registered function without submitting work.
		virtual auto CreateAction(const FBuildDefinition& Definition, std::span<const FBuildInputReference> Identities)
			-> std::expected<FBuildAction, std::string> = 0;
		// The session groups named builds with a resolver and producer scheduler.
		// Sessions without an explicit scheduler share this build system's default.
		virtual auto CreateSession(std::string Name, std::shared_ptr<const IBuildInputResolver> Resolver = {},
			std::shared_ptr<IBuildScheduler> Scheduler = {}, FBuildSessionOptions Options = {})
			-> FBuildSession = 0;
	};

	DERIVEDDATACACHE_API auto CreateBuild(FBuildServiceOptions Options = {}) -> std::shared_ptr<IBuild>;
	// Module-wide build system for registered production functions.
	DERIVEDDATACACHE_API auto GetBuild() -> IBuild&;
}
