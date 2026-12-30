#if DURIN_WITH_EDITOR
#include "MaterialShaderReload.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Plugins/PluginResources.h"
#include "Misc/FileHelper.h"
#include "Asset/Load.h"
#include "MaterialTranslatedProgram.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/IShaderBuildModule.h"


namespace Durin
{
	auto DMaterialInterface::GetActiveRenderConfigurations() const -> std::vector<FMaterialCompilationConfiguration>
	{
		std::vector<FMaterialCompilationConfiguration> Result;
		if (ResolveShaderResourceOwner() != this) return Result;
		const auto Active = GetRenderingConfiguration();
		for (const auto& [Key, Demand] : RenderDemand)
			if (Key.Backend == Active.Backend && Demand->load(std::memory_order_relaxed))
				Result.push_back(Key);
		return Result;
	}

	auto DMaterialInterface::ReloadResourceShaders(const std::shared_ptr<FMaterial>& Resource,
		EMaterialShaderReloadScope Scope, FObjectCacheContext& Objects) -> void
	{
		if (IsTemplateObject()) return;
		if (Scope == EMaterialShaderReloadScope::Changed && !Resource->HasPendingCompilation())
		{
			const auto It = RenderDemand.find(Resource->Configuration);
			if (It == RenderDemand.end() || !It->second->load(std::memory_order_relaxed)
				|| Resource->Configuration.Backend != GetRenderingConfiguration().Backend) return;
		}
		Resource->BeginCacheShaders(EMaterialShaderPrecompileMode::Background, &Objects);
	}
}

namespace Durin::MaterialReload
{
	auto LoadFunctionBody(std::string_view Path) -> std::expected<std::string_view, std::string>
	{
		check(IsInGameThread());
		constexpr std::string_view Prefix = "/Plugins/";
		if (!Path.starts_with(Prefix) || !Path.ends_with(".slang") || Path.contains("..")
			|| Path.contains("//") || Path.find_first_of("\\:") != std::string_view::npos)
			return std::unexpected("Invalid material shader function path.");
		const auto Split = Path.find('/', Prefix.size());
		if (Split == std::string_view::npos) return std::unexpected("Missing plugin shader root.");
		const auto Root = Path.substr(0, Split + 1);
		const auto& Roots = GetActivePluginResources().ShaderRoots;
		const auto Found = std::ranges::find(Roots, Root, &FPluginShaderRoot::VirtualRoot);
		if (Found == Roots.end()) return std::unexpected(std::format("Unregistered material shader root {}", Root));
		const auto File = Found->SourceDirectory / Path.substr(Split + 1);
		static std::map<std::filesystem::path, std::string> Bodies;
		static uint64 Generation = 0;
		const auto Current = GetShaderReloadGeneration();
		if (Generation != Current) { Bodies.clear(); Generation = Current; }
		if (auto It = Bodies.find(File); It != Bodies.end()) return It->second;
		auto Body = FFileHelper::LoadFileToString(File);
		if (!Body || Body->empty() || Body->size() > MaterialProgramMaxStringBytes)
			return std::unexpected(std::format("Cannot read material shader function {}", Path));
		return Bodies.emplace(File, std::move(*Body)).first->second;
	}

	namespace
	{
		struct FRootKey
		{
			std::string Path;
			FShaderTargetIdentity Target;
			auto operator<(const FRootKey& Other) const -> bool
			{
				const auto Key = [](const FRootKey& Root) {
					return std::tuple(std::string_view(Root.Path), GetMaterialTargetLabel(Root.Target));
				};
				return Key(*this) < Key(Other);
			}
		};

		struct FSubscription
		{
			std::weak_ptr<FMaterial> Resource;
			std::set<FRootKey> Roots;
			bool Failed = false;
			bool Affected = false;
		};

		struct FIndex
		{
			uint64 Generation = 0;
			std::map<FRootKey, std::optional<FXxHash128>> Current;
			std::map<FMaterial*, FSubscription> Subscriptions;
		};
		auto Index() -> FIndex& { static FIndex State; return State; }

		auto ResolveRoot(const FRootKey& Key) -> std::optional<FXxHash128>
		{
			if (Key.Path.starts_with("/Plugins/") && Key.Path.ends_with(".slang"))
			{
				if (const auto Body = LoadFunctionBody(Key.Path)) return FXxHash128::HashBuffer(*Body);
				return {};
			}
			auto* Module = IShaderBuildModule::Get();
			if (!Module) return {};
			const auto Options = MakeMaterialManifestOptions(Key.Target);
			FShaderSourceDependencyFingerprint Root;
			if (!Module->BuildSourceTreeFingerprint(Key.Path, Options, Root)) return {};
			return Root.ContentHash;
		}
	}

	auto Forget(FMaterial& Resource) -> void
	{
		Index().Subscriptions.erase(&Resource);
	}

	auto TrackFailedEnvironment(const std::shared_ptr<FMaterial>& Resource) -> void
	{
		Index().Subscriptions[Resource.get()] = {.Resource = Resource, .Failed = true};
	}

	auto Track(const std::shared_ptr<FMaterial>& Resource, const FMaterialCompilerEnvironment* Pending) -> void
	{
		if (GetAssetRuntimeConfiguration().RequiresCookedPayload()) { Forget(*Resource); return; }
		auto& State = Index();
		auto& Subscription = State.Subscriptions[Resource.get()];
		Subscription.Resource = Resource;
		Subscription.Failed = false;
		Subscription.Roots.clear();
		const auto Add = [&](const auto& Inputs) {
			for (const auto& Dependency : Inputs.Dependencies)
			{
				const auto& Key = *Subscription.Roots.insert({Dependency.VirtualPath, Inputs.Target}).first;
				auto [It, New] = State.Current.try_emplace(Key);
				if (New) It->second = ResolveRoot(Key);
			}
		};
		if (const auto& Map = Resource->GetGameThreadShaderMap()) Add(*Map);
		if (Pending) Add(*Pending);
		if (Subscription.Roots.empty()) Forget(*Resource);
	}

	auto AreCurrent(const FShaderTargetIdentity& Target, std::span<const FMaterialCompilerDependency> Dependencies) -> bool
	{
		Discover();
		const auto& Current = Index().Current;
		return std::ranges::all_of(Dependencies, [&](const auto& D) {
			const auto It = Current.find({D.VirtualPath, Target});
			return It != Current.end() && It->second == D.ContentHash;
		});
	}

	auto Discover() -> void
	{
		auto& State = Index();
		const auto Generation = GetShaderReloadGeneration();
		if (State.Generation == Generation) return;
		State.Generation = Generation;
		// ShaderBuild invalidates source trees. Compare each subscribed root once per reload.
		auto* Module = IShaderBuildModule::Get();
		const auto Changes = Module ? Module->TakeSourceChanges() : FShaderSourceChangeBatch{};
		const bool RetryFailed = !Changes.bComplete || !Changes.bContentOnly || !Changes.Paths.empty();
		auto Previous = std::exchange(State.Current, {});
		std::erase_if(State.Subscriptions, [](const auto& Pair) { return Pair.second.Resource.expired(); });
		for (auto& [Resource, Subscription] : State.Subscriptions)
		{
			if (Subscription.Failed && RetryFailed) Subscription.Affected = true;
			for (const auto& Key : Subscription.Roots)
			{
				auto [It, New] = State.Current.try_emplace(Key);
				if (New) It->second = ResolveRoot(Key);
				if (It->second != Previous.at(Key)) Subscription.Affected = true;
			}
		}
	}

	auto TakeAffected() -> std::vector<std::weak_ptr<FMaterial>>
	{
		Discover();
		std::vector<std::weak_ptr<FMaterial>> Result;
		for (auto& [Resource, Subscription] : Index().Subscriptions)
			if (std::exchange(Subscription.Affected, false)) Result.push_back(Subscription.Resource);
		return Result;
	}
}
#endif
