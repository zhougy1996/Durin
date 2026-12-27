#if DURIN_WITH_EDITOR
#include "MaterialShaderReload.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Plugins/PluginResources.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Asset/Load.h"
#include "MaterialTranslatedProgram.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/IShaderBuildModule.h"

#include "Materials/ObjectCacheContext.h"
#include "Materials/MaterialRenderProxy.h"

namespace Durin
{
	auto DMaterialInterface::GetActiveRenderConfigurations() const -> std::vector<FMaterialCompilationConfiguration>
	{
		std::vector<FMaterialCompilationConfiguration> Result;
		if (ResolveShaderResourceOwner() != this) return Result;
		const auto Active = GetRenderingConfiguration();
		// An instance can bind a parent's program without acquiring a proxy on the parent.
		FObjectCacheContext Objects;
		for (auto* Owner : Objects.GetMaterialsAffectedByMaterial(this))
		{
			if (Owner->RenderProxies.empty() || Owner->ResolveShaderResourceOwner() != this) continue;
			for (const auto& [Pinned, Entry] : Owner->RenderProxies)
			{
				if (!Entry.Proxy->ActiveBindings.load(std::memory_order_relaxed)) continue;
				const auto Key = Pinned.value_or(Active);
				if (Key.Backend == Active.Backend && !std::ranges::contains(Result, Key)) Result.push_back(Key);
			}
		}
		return Result;
	}

	auto DMaterialInterface::ReloadResourceShaders(const std::shared_ptr<FMaterial>& Resource,
		EMaterialShaderReloadScope Scope, FObjectCacheContext& Objects) -> void
	{
		if (IsTemplateObject()) return;
		if (Scope == EMaterialShaderReloadScope::Changed)
		{
			if (!Resource->HasPendingPreparation()
				&& !std::ranges::contains(GetActiveRenderConfigurations(), Resource->Configuration)) return;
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
		std::filesystem::path Directory;
		if (Found != Roots.end()) Directory = Found->SourceDirectory;
		else if (Roots.empty() && !GetAssetRuntimeConfiguration().RequiresCookedPayload())
		{
			// Direct native tests load engine plugins without project admission.
			Directory = std::filesystem::path(FPaths::RootDir()) / "Engine/Plugins"
				/ Path.substr(Prefix.size(), Split - Prefix.size()) / "Shaders";
		}
		else return std::unexpected(std::format("Unregistered material shader root {}", Root));
		const auto File = Directory / Path.substr(Split + 1);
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
		// Accepted programs and in-flight requests can reference different versions of the same tree.
		struct FRootKey
		{
			std::string Path;
			FShaderTargetIdentity Target;
			uint64 Low, High;
			auto operator<(const FRootKey& Other) const -> bool
			{
				const auto Key = [](const FRootKey& Root) {
					return std::tuple(std::string_view(Root.Path), GetMaterialTargetLabel(Root.Target), Root.Low, Root.High);
				};
				return Key(*this) < Key(Other);
			}
		};
		struct FRoot
		{
			std::vector<std::string> Files;
			std::map<FMaterial*, std::weak_ptr<FMaterial>> Subscribers;
			std::optional<FXxHash128> LastHash;
		};
		struct FIndex
		{
			uint64 Generation = 0;
			std::map<FRootKey, FRoot> Roots;
			std::map<std::string, std::set<FRootKey>> ByFile;
			std::map<FMaterial*, std::set<FRootKey>> ByResource;
			std::set<FRootKey> Unresolved;
			std::map<FMaterial*, std::weak_ptr<FMaterial>> FailedEnvironments;
			std::map<FMaterial*, std::weak_ptr<FMaterial>> Affected;
		};
		auto Index() -> FIndex& { static FIndex State; return State; }

		auto Options(const FRootKey& Key) -> FShaderCompileOptions
		{
			return MakeMaterialShaderCompileOptions(Key.Target, {.OpacityMaskThreshold = 0.5f});
		}

		auto SetRootFiles(FIndex& State, const FRootKey& Key, FRoot& Root, std::vector<std::string> Files) -> void
		{
			if (Files == Root.Files) return;
			for (const auto& File : Root.Files)
			{
				auto Found = State.ByFile.find(File);
				Found->second.erase(Key);
				if (Found->second.empty()) State.ByFile.erase(Found);
			}
			for (const auto& File : Files) State.ByFile[File].insert(Key);
			Root.Files = std::move(Files);
		}

		auto ResolveRoot(FIndex& State, const FRootKey& Key, FRoot& Root, IShaderBuildModule* Module) -> std::optional<FXxHash128>
		{
			if (Key.Path.starts_with("/Plugins/") && Key.Path.ends_with(".slang"))
			{
				SetRootFiles(State, Key, Root, {Key.Path.substr(0, Key.Path.size() - 6), Key.Path});
				if (const auto Body = LoadFunctionBody(Key.Path))
				{
					State.Unresolved.erase(Key);
					return FXxHash128::HashBuffer(*Body);
				}
				State.Unresolved.insert(Key);
				return {};
			}
			if (Module)
			{
				if (auto Tree = Module->BuildSourceTree(Key.Path, Options(Key)); Tree)
				{
					auto Files = (*Tree)->DependencyPaths;
					const auto Place = std::ranges::lower_bound(Files, Key.Path);
					if (Place == Files.end() || *Place != Key.Path) Files.insert(Place, Key.Path);
					SetRootFiles(State, Key, Root, std::move(Files));
					State.Unresolved.erase(Key);
					return (*Tree)->Fingerprint.ContentHash;
				}
			}
			if (Root.Files.empty()) SetRootFiles(State, Key, Root, {Key.Path});
			State.Unresolved.insert(Key);
			return {};
		}

		auto Unsubscribe(FIndex& State, FMaterial& Resource, const FRootKey& Key) -> void
		{
			const auto It = State.Roots.find(Key);
			auto& Root = It->second;
			Root.Subscribers.erase(&Resource);
			if (!Root.Subscribers.empty()) return;
			SetRootFiles(State, Key, Root, {});
			State.Unresolved.erase(Key);
			State.Roots.erase(It);
		}
	}

	auto Forget(FMaterial& Resource) -> void
	{
		auto& State = Index();
		State.Affected.erase(&Resource);
		State.FailedEnvironments.erase(&Resource);
		if (auto It = State.ByResource.find(&Resource); It != State.ByResource.end())
		{
			for (const auto& Key : It->second) Unsubscribe(State, Resource, Key);
			State.ByResource.erase(It);
		}
	}

	// With a missing import there may be no complete manifest until the next source edit.
	auto TrackFailedEnvironment(const std::shared_ptr<FMaterial>& Resource) -> void
	{
		Index().FailedEnvironments.insert_or_assign(Resource.get(), Resource);
	}

	auto Track(const std::shared_ptr<FMaterial>& Resource, const FMaterialCompilerEnvironment* Pending) -> void
	{
		if (GetAssetRuntimeConfiguration().RequiresCookedPayload()) { Forget(*Resource); return; }
		auto& State = Index();
		State.FailedEnvironments.erase(Resource.get());
		std::set<FRootKey> Keys;
		const auto Add = [&](const auto& Target, const auto& Dependencies) {
			for (const auto& D : Dependencies)
				Keys.insert({D.VirtualPath, Target, D.ContentHash.HashLow, D.ContentHash.HashHigh});
		};
		if (Resource->GetGameThreadShaderMap())
		{
			const auto& Map = *Resource->GetGameThreadShaderMap();
			Add(Map.Target, Map.Dependencies);
		}
		if (Pending) Add(Pending->Target, Pending->Dependencies);

		if (Keys.empty()) { Forget(*Resource); return; }
		auto& Previous = State.ByResource[Resource.get()];
		for (const auto& Key : Previous)
			if (!Keys.contains(Key)) Unsubscribe(State, *Resource, Key);
		for (const auto& Key : Keys)
		{
			if (Previous.contains(Key)) continue;
			auto [It, New] = State.Roots.try_emplace(Key);
			auto& Root = It->second;
			if (New)
				Root.LastHash = ResolveRoot(State, Key, Root, IShaderBuildModule::Get()).value_or(FXxHash128{Key.Low, Key.High});
			Root.Subscribers.emplace(Resource.get(), Resource);
		}
		Previous = std::move(Keys);
	}

	auto AreCurrent(const FShaderTargetIdentity& Target, std::span<const FMaterialCompilerDependency> Dependencies) -> bool
	{
		Discover();
		const auto& Roots = Index().Roots;
		return std::ranges::all_of(Dependencies, [&](const auto& D) {
			const auto It = Roots.find({D.VirtualPath, Target, D.ContentHash.HashLow, D.ContentHash.HashHigh});
			return It != Roots.end() && It->second.LastHash == D.ContentHash;
		});
	}

	auto Discover() -> void
	{
		auto& State = Index();
		const auto Generation = GetShaderReloadGeneration();
		if (State.Generation == Generation) return;
		State.Generation = Generation;
		auto* Module = IShaderBuildModule::Get();
		const auto Changes = Module ? Module->TakeSourceChanges() : FShaderSourceChangeBatch{};
		if (State.Roots.empty() && State.FailedEnvironments.empty()) return;
		const auto MarkAffected = [&](const auto& Subscribers) {
			for (const auto& [Ptr, Weak] : Subscribers)
				if (auto Resource = Weak.lock())
				{
					State.Affected.insert_or_assign(Ptr, Weak);
				}
		};
		if (!Changes.bComplete || !Changes.bContentOnly || !Changes.Paths.empty()) MarkAffected(State.FailedEnvironments);
		std::set<FRootKey> Candidates = State.Unresolved;
		if (Changes.bComplete && Changes.bContentOnly)
		{
			// Direct module loads have no plugin mount in the shader directory watcher.
			if (GetActivePluginResources().ShaderRoots.empty())
				for (const auto& [Key, Root] : State.Roots)
					if (Key.Path.starts_with("/Plugins/") && Key.Path.ends_with(".slang")) Candidates.insert(Key);
			for (const auto& Path : Changes.Paths)
			{
				if (auto It = State.ByFile.find(Path); It != State.ByFile.end())
					Candidates.insert(It->second.begin(), It->second.end());
				// Directory rename/removal can arrive as one event for its subtree.
				const auto Prefix = Path + "/";
				for (auto It = State.ByFile.lower_bound(Prefix); It != State.ByFile.end() && It->first.starts_with(Prefix); ++It)
					Candidates.insert(It->second.begin(), It->second.end());
			}
		}
		else
		{
			// A new path or rename can shadow an existing import without being in the old file index.
			for (const auto& [Key, Root] : State.Roots) Candidates.insert(Key);
		}

		for (const auto& Key : Candidates)
		{
			auto& Root = State.Roots.at(Key);
			const auto Hash = ResolveRoot(State, Key, Root, Module);
			if (Hash == Root.LastHash) continue;
			Root.LastHash = Hash;
			MarkAffected(Root.Subscribers);
		}
	}

	auto TakeAffected() -> std::vector<std::weak_ptr<FMaterial>>
	{
		Discover();
		std::vector<std::weak_ptr<FMaterial>> Result;
		for (const auto& [Ptr, Weak] : Index().Affected) Result.push_back(Weak);
		Index().Affected.clear();
		return Result;
	}
}
#endif
