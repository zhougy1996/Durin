#pragma once

#include "CoreMinimal.h"
#if DURIN_WITH_EDITOR
#include "DerivedDataBuildSession.h"

namespace Durin::AssetPrivate
{
	// One session per request. Keep validated output data until the asset worker can admit assembly.
	template<class T>
	struct TPreparedBuild
	{
		DerivedData::FBuildCompleteParams Ddc;
		std::shared_ptr<const T> Layout;
		using FCallback = TMoveOnlyFunction<void(TPreparedBuild&&)>;

		static auto Submit(DerivedData::FBuildSessionFactory& Sessions, std::string Name,
			std::shared_ptr<const DerivedData::IBuildInputResolver> Resolver,
			const DerivedData::FBuildDefinition& Definition, DerivedData::FBuildPolicy Policy,
			DerivedData::IRequestOwner& Owner, auto Prepare, FCallback Completion) -> void
		{
			static_assert(std::is_nothrow_move_constructible_v<TPreparedBuild>);
			auto Storage = std::make_shared<T>();
			auto Session = Sessions.CreateSession(std::move(Name), std::move(Resolver),
				[Storage, Prepare](const auto& Action, const auto& Output, DerivedData::EBuildOutputSource) {
					auto Error = Prepare(Action, Output, *Storage);
					// Release rejected buffers before the same request falls back to local build.
					if (!Error.empty()) *Storage = T{};
					return Error;
				});
			Session.Build(Definition, {}, Policy, Owner, [Storage = std::move(Storage), Completion = std::move(Completion)]
				(DerivedData::FBuildCompleteParams&& Result) mutable {
				if (Result.Status != DerivedData::EStatus::Ok) Storage.reset();
				Completion({std::move(Result), std::move(Storage)});
			});
		}
	};
}
#endif
