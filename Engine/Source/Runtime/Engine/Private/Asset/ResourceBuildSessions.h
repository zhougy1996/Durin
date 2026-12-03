#pragma once

#include "CoreMinimal.h"
#if DURIN_WITH_EDITOR
#include "CacheDispatchPrivate.h"
#include "DerivedDataBuildSession.h"

namespace Durin::AssetPrivate
{
	// Convert the terminal build diagnostic once at the asset-family boundary.
	inline auto GetBuildFailureDiagnostic(const DerivedData::FBuildCompleteParams& Completion, std::string_view Fallback) -> std::string
	{
		for (const auto& Message : Completion.Output.GetMessages())
			if (Message.Severity == DerivedData::EBuildMessageSeverity::Error) return Message.Text;
		for (const auto& Log : Completion.Output.GetLogs())
			if (Log.Severity == DerivedData::EBuildLogSeverity::Error) return Log.Text;
		return std::string(Fallback);
	}
	// Asset managers retire their request owners before releasing session resources.
	class FResourceBuildSessions
	{
	public:
		explicit FResourceBuildSessions(DerivedData::FBuildRequestLimits InBuildLimits,
			DerivedData::FCacheDispatchLimits InDispatchLimits = {})
			: BuildLimits(InBuildLimits), DispatchLimits(InDispatchLimits) {}
		auto Get(std::shared_ptr<const DerivedData::IBuildInputResolver> Resolver = {}) -> DerivedData::FBuildSession
		{
			std::shared_ptr<DerivedData::IBuild> BuildOverride;
			std::shared_ptr<DerivedData::ICache> SessionCache;
			{
				std::lock_guard Lock(Mutex);
				BuildOverride = TestBuild;
				if (!BuildOverride)
				{
					if (!Cache) Cache = DerivedData::Private::CreateCacheForBackend({}, DerivedData::CreateTaskCacheScheduler(), DispatchLimits);
					SessionCache = Cache;
				}
			}
			if (BuildOverride) return BuildOverride->CreateSession("AssetBuild", std::move(Resolver));
			return DerivedData::GetBuild().CreateSession("AssetBuild", std::move(Resolver), {},
				{.BuildLimits = BuildLimits, .Cache = std::move(SessionCache)});
		}
		auto SetBuildForTests(std::shared_ptr<DerivedData::IBuild> Value) -> void
		{
			std::shared_ptr<DerivedData::IBuild> RetiredBuild;
			std::shared_ptr<DerivedData::ICache> RetiredCache;
			{
				std::lock_guard Lock(Mutex);
				RetiredBuild = std::exchange(TestBuild, std::move(Value));
				RetiredCache = std::move(Cache);
			}
		}
		auto Reset() -> void { SetBuildForTests({}); }
		auto Build(DerivedData::FBuildDefinition Definition,
			std::shared_ptr<const DerivedData::IBuildInputResolver> Resolver,
			DerivedData::FBuildPolicy Policy = {}, DerivedData::FRequestOwner* RequestOwner = nullptr) -> DerivedData::FBuildCompleteParams
		{
			auto Session = Get(std::move(Resolver));
			std::optional<DerivedData::FRequestOwner> LocalOwner;
			if (!RequestOwner) RequestOwner = &LocalOwner.emplace();
			auto& Owner = *RequestOwner;
			std::optional<DerivedData::FBuildCompleteParams> Completion;
			Session.Build(std::move(Definition), {}, Policy, Owner, [&](auto Value) { Completion = std::move(Value); });
			Owner.Wait();
			require(Completion.has_value());
			return std::move(*Completion);
		}
	private:
		std::mutex Mutex;
		const DerivedData::FBuildRequestLimits BuildLimits;
		const DerivedData::FCacheDispatchLimits DispatchLimits;
		std::shared_ptr<DerivedData::ICache> Cache;
		std::shared_ptr<DerivedData::IBuild> TestBuild;
	};
}
#endif
