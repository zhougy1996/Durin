#include "TextureDerivedDataBuild.h"
#if DURIN_WITH_EDITOR

	#include "Texture/Texture2DCompilationTestSupport.h"
	#include "Texture2DSharedOutput.h"
	#include "TexturePlatformSharedOutput.h"

namespace Durin::TexturePrivate
{
	namespace
	{
		auto ValidateTextureHit(const DerivedData::FBuildAction& Action, const DerivedData::FBuildOutput& Output) -> bool
		{
			const auto* Platform = Action.FindConstant<uint64>("TargetPlatform");
			const auto* Profile = Action.FindConstant<uint64>("TargetProfile");
			if (!Platform || !Profile) return false;
			const auto Target = ECookTargetPlatform(*Platform);
			const auto Usage = ECookTargetProfile(*Profile);
			if (Output.GetSchema() == "Texture2D.Output")
				return ReadTexture2DOutputLayout(Output, Target, Usage).has_value();
			return ReadTexturePlatformOutputLayout(Output, Output.GetSchema() == "TextureCube.Output", Target, Usage).has_value();
		}

		DerivedData::FBuildSessionFactory Sessions({
			.Input = {.MaximumTotalBytes = MaximumTextureSourceBytes + 16},
			.Output = {.MaximumTotalBytes = MaximumTexturePayloadBytes},
		}, TextureCacheDispatchLimits);
	}

	auto BuildAsync(DerivedData::FBuildDefinition Definition,
		std::shared_ptr<const DerivedData::IBuildInputResolver> Resolver,
		DerivedData::IRequestOwner& Owner,
		DerivedData::FBuildCompletionCallback Completion,
		DerivedData::FBuildPolicy Policy) -> void
	{
		auto Session = Sessions.CreateSession("Texture", std::move(Resolver), ValidateTextureHit);
		Session.Build(std::move(Definition), {}, Policy, Owner, std::move(Completion));
	}

	auto ShutdownBuildSessions() -> void
	{ Sessions.Reset(); }

	auto Build(DerivedData::FBuildDefinition Definition,
		std::shared_ptr<const DerivedData::IBuildInputResolver> Resolver,
		DerivedData::FBuildPolicy Policy, DerivedData::FRequestOwner* RequestOwner)
		-> DerivedData::FBuildCompleteParams
	{
		std::optional<DerivedData::FRequestOwner> LocalOwner;
		auto& Owner = RequestOwner ? *RequestOwner : LocalOwner.emplace();
		std::optional<DerivedData::FBuildCompleteParams> Result;
		BuildAsync(std::move(Definition), std::move(Resolver), Owner,
			[&](auto Value) { Result.emplace(std::move(Value)); }, Policy);
		Owner.Wait();
		require(Result.has_value());
		return std::move(*Result);
	}
}

namespace Durin::AssetPrivate
{
	auto SetTextureAsyncCacheForTests(std::shared_ptr<DerivedData::ICache> Cache) -> void
	{
		TexturePrivate::Sessions.Reset(std::move(Cache));
	}
}
#endif
