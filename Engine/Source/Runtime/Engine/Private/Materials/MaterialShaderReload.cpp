#include "MaterialShaderReload.h"
#include "MaterialCompileTypes.h"
#include "Asset/Load.h"
#include "MaterialPreparedProgram.h"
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
			bool HasManifest = false;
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

		auto Unsubscribe(FIndex& State, FMaterialResource& Resource, const FRootKey& Key) -> void
		{
			const auto It = State.Roots.find(Key);
			auto& Root = It->second;
			Root.Subscribers.erase(&Resource);
			if (!Root.Subscribers.empty()) return;
			for (const auto& File : Root.Files)
			{
				auto Found = State.ByFile.find(File);
				Found->second.erase(Key);
				if (Found->second.empty()) State.ByFile.erase(Found);
			}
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
		if (Resource->CompiledProgram)
		{
			const auto& Map = Resource->CompiledProgram->GetShaderMap();
			Add(Map.Target, Map.Dependencies);
		}
		if (auto Pending = Resource->Compilation.lock(); Pending && Pending->CompilerInput)
		{
			const auto& Env = Pending->CompilerInput->Environment;
			Add(Env.Target, Pending->Selection->Dependencies);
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
			{
				Root.LastHash = FXxHash128{Key.Low, Key.High};
				std::vector<FShaderSourceDependencyFingerprint> Manifest;
				Root.HasManifest = bool(BuildShaderSourceDependencyManifest(Key.Path, Options(Key), Manifest));
				if (!Root.HasManifest)
					State.Unresolved.insert(Key);
				Root.Files.push_back(Key.Path);
				for (auto& File : Manifest) Root.Files.push_back(std::move(File.VirtualPath));
				std::ranges::sort(Root.Files);
				Root.Files.erase(std::unique(Root.Files.begin(), Root.Files.end()), Root.Files.end());
				for (const auto& File : Root.Files) State.ByFile[File].insert(Key);
			}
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
		if (State.Roots.empty() && State.FailedEnvironments.empty()) return;
		auto* Module = IShaderBuildModule::Get();
		const auto Paths = Module ? Module->TakeChangedSourcePaths() : std::nullopt;
		const auto MarkAffected = [&](const auto& Subscribers) {
			for (const auto& [Ptr, Weak] : Subscribers)
				if (auto Resource = Weak.lock())
				{
					Resource->ShaderDependencyGeneration = Generation;
					State.Affected.insert_or_assign(Ptr, Weak);
				}
		};
		if (!Paths || !Paths->empty()) MarkAffected(State.FailedEnvironments);
		std::set<FRootKey> Candidates = State.Unresolved;
		if (Paths)
		{
			for (const auto& Path : *Paths)
			{
				if (auto It = State.ByFile.find(Path); It != State.ByFile.end())
					Candidates.insert(It->second.begin(), It->second.end());
				// Directory rename/removal can arrive as one event for its subtree.
				const auto Prefix = Path + "/";
				for (auto It = State.ByFile.lower_bound(Prefix); It != State.ByFile.end() && It->first.starts_with(Prefix); ++It)
					Candidates.insert(It->second.begin(), It->second.end());
			}
		}
		else for (const auto& [Key, Root] : State.Roots) Candidates.insert(Key);

		for (const auto& Key : Candidates)
		{
			auto& Root = State.Roots.at(Key);
			FShaderSourceDependencyFingerprint Fingerprint;
			std::optional<FXxHash128> Hash;
			if (BuildShaderSourceTreeFingerprint(Key.Path, Options(Key), Fingerprint))
			{
				Hash = Fingerprint.ContentHash;
				if (Root.HasManifest) State.Unresolved.erase(Key);
			}
			else State.Unresolved.insert(Key);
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
}
