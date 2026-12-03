#include "MaterialShaderReload.h"
#include "MaterialCompileTypes.h"
#include "Asset/Load.h"
#include "MaterialTranslatedProgram.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/IShaderBuildModule.h"

namespace Durin::MaterialReload
{
	namespace
	{
		// Accepted programs and in-flight requests can reference different versions of the same tree.
		struct FRootKey
		{
			std::string Path, Target;
			uint64 Low, High;
			auto operator<=>(const FRootKey&) const = default;
		};
		struct FRoot
		{
			std::vector<std::string> Files;
			std::map<FMaterialResource*, std::weak_ptr<FMaterialResource>> Subscribers;
			std::optional<FXxHash128> LastHash;
		};
		struct FIndex
		{
			uint64 Generation = 0;
			std::map<FRootKey, FRoot> Roots;
			std::map<std::string, std::set<FRootKey>> ByFile;
			std::map<FMaterialResource*, std::set<FRootKey>> ByResource;
			std::set<FRootKey> Unresolved;
			std::map<FMaterialResource*, std::weak_ptr<FMaterialResource>> FailedEnvironments;
			std::map<FMaterialResource*, std::weak_ptr<FMaterialResource>> Affected;
		};
		auto Index() -> FIndex& { static FIndex State; return State; }

		auto Options(const FRootKey& Key) -> FShaderCompileOptions
		{
			const auto Target = Key.Target == "metal-library-1" ? MetalLibraryShaderTarget
				: Key.Target == "metal-msl-2.0" ? MetalShaderTarget : VulkanShaderTarget;
			return MakeMaterialShaderCompileOptions(Target, {.OpacityMaskThreshold = 0.5f});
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

		auto Unsubscribe(FIndex& State, FMaterialResource& Resource, const FRootKey& Key) -> void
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

	auto Forget(FMaterialResource& Resource) -> void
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
	auto TrackFailedEnvironment(const std::shared_ptr<FMaterialResource>& Resource) -> void
	{
		Index().FailedEnvironments.insert_or_assign(Resource.get(), Resource);
	}

	auto Track(const std::shared_ptr<FMaterialResource>& Resource) -> void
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
		if (auto Pending = Resource->Compilation.lock(); Pending && Pending->Selection)
		{
			Add(Pending->CompilerInput->Environment.Target, Pending->Selection->Dependencies);
		}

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

	auto AreCurrent(const std::string& Target, std::span<const FMaterialCompilerDependency> Dependencies) -> bool
	{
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
					Resource->ShaderDependencyGeneration = Generation;
					State.Affected.insert_or_assign(Ptr, Weak);
				}
		};
		if (!Changes.bComplete || !Changes.bContentOnly || !Changes.Paths.empty()) MarkAffected(State.FailedEnvironments);
		std::set<FRootKey> Candidates = State.Unresolved;
		if (Changes.bComplete && Changes.bContentOnly)
		{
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

	auto TakeAffected() -> std::vector<std::weak_ptr<FMaterialResource>>
	{
		Discover();
		std::vector<std::weak_ptr<FMaterialResource>> Result;
		for (const auto& [Ptr, Weak] : Index().Affected) Result.push_back(Weak);
		Index().Affected.clear();
		return Result;
	}

	auto IsSourcePathIndexedForTests(std::string_view Path) -> bool
	{
		return Index().ByFile.contains(std::string(Path));
	}
}
