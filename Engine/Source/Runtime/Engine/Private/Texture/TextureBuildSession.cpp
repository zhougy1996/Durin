#include "TextureDerivedDataBuild.h"
#if DURIN_WITH_EDITOR

	#include "Asset/ResourceBuildDiagnostic.h"
	#include "Texture/Texture2DCompilationTestSupport.h"
	#include "Texture2DSharedOutput.h"
	#include "TexturePlatformSharedOutput.h"

namespace Durin::TexturePrivate
{
	namespace
	{
		DerivedData::FBuildSessionFactory Sessions({
			.Input = {.MaximumTotalBytes = MaximumTextureSourceBytes + 16},
			.Output = {.MaximumTotalBytes = MaximumTexturePayloadBytes},
		});
	}

	auto FailedBuild(std::string Diagnostic) -> FTextureBuildCompletion
	{
		return {DerivedData::FBuildCompleteParams{.Output = DerivedData::FBuildOutput::MakeError(std::move(Diagnostic)), .Status = DerivedData::EStatus::Error}};
	}

	auto CanceledBuild() -> FTextureBuildCompletion
	{
		return {DerivedData::FBuildCompleteParams{.Output = DerivedData::FBuildOutput::MakeError("Build was canceled."), .Status = DerivedData::EStatus::Canceled}};
	}

	auto GetBuildDiagnostic(const FTextureBuildCompletion& Build) -> std::string
	{
		require(Build.Ddc.Status == DerivedData::EStatus::Error);
		return AssetPrivate::GetBuildFailureDiagnostic(Build.Ddc, "Texture derived-data build failed.");
	}

	auto GetBuildError(const FTextureBuildCompletion& Build) -> FTextureBuildError
	{
		if (Build.Ddc.Status == DerivedData::EStatus::Canceled)
			return {ETextureBuildFailure::Canceled, ETextureBuildStage::Build, "Texture build was cancelled."};
		return {ETextureBuildFailure::BuildFailed, ETextureBuildStage::Build, GetBuildDiagnostic(Build)};
	}

	static auto PrepareTextureOutput(const DerivedData::FBuildAction& Action, const DerivedData::FBuildOutput& Output,
		FTextureLayout& Layout) -> std::string
	{
		const auto* Platform = Action.FindConstant<uint64>("TargetPlatform");
		const auto* Profile = Action.FindConstant<uint64>("TargetProfile");
		if (!Platform || !Profile) return "Texture build target is missing.";
		const auto Target = ECookTargetPlatform(*Platform);
		const auto Usage = ECookTargetProfile(*Profile);
		if (Output.GetSchema() == "Texture2D.Output")
			return ReadTexture2DOutputLayout(Output, Target, Usage, Layout);
		return ReadTexturePlatformOutputLayout(Output, Target, Usage, Layout);
	}

	auto BuildAsync(DerivedData::FBuildDefinition Definition,
		std::shared_ptr<const DerivedData::IBuildInputResolver> Resolver,
		DerivedData::IRequestOwner& Owner,
		FTextureBuildCompletion::FCallback Completion,
		DerivedData::FBuildPolicy Policy) -> void
	{
		FTextureBuildCompletion::Submit(Sessions, "Texture", std::move(Resolver), Definition, Policy, Owner,
			PrepareTextureOutput, std::move(Completion));
	}

	auto ShutdownBuildSessions() -> void
	{ Sessions.Reset(); }

	auto Build(DerivedData::FBuildDefinition Definition,
		std::shared_ptr<const DerivedData::IBuildInputResolver> Resolver,
		DerivedData::FBuildPolicy Policy, DerivedData::FRequestOwner* RequestOwner)
		-> FTextureBuildCompletion
	{
		std::optional<DerivedData::FRequestOwner> LocalOwner;
		auto& Owner = RequestOwner ? *RequestOwner : LocalOwner.emplace();
		std::optional<FTextureBuildCompletion> Result;
		BuildAsync(std::move(Definition), std::move(Resolver), Owner,
			[&](auto&& Value) { Result.emplace(std::move(Value)); }, Policy);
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
