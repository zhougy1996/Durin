#include "AssetDeleteModel.h"
#include "AssetDeleteModelPrivate.h"
#include "Asset/Load.h"
#include "Asset/PackageEditing.h"
#include "Asset/References.h"
#include "Templates/GuardValue.h"
#include "AssetRegistry/References.h"
#include "DObject/Package.h"
#include "DObject/DObjectArray.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Level.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	auto FAssetDeleteModel::FImpl::HasDeletionBlocker(DObject* Root) -> bool
	{
		// Keep the live-scope scan's coverage of objects awaiting physical removal.
		for (auto* Object : GDObjectArray.GetObjectHierarchy(Root, EObjectQueryScope::LiveOnly, true))
		{
			if (Object->HasAnyInternalFlags(EObjectInternalFlags::RootSet)) return true;
			if (const auto* Level = Cast<DLevel>(Object); Level && Level->GetWorld()) return true;
		}
		return false;
	}

	auto FAssetDeleteModel::FImpl::RefreshRoots() -> bool
	{
		Roots.clear();
		for (const auto& Item : Pending)
			if (auto* Object = Item->GetObject()) Roots.push_back(Object);
		return Roots.size() == Pending.size();
	}

	AssetToolsPrivate::FDeleteReferenceScan::FDeleteReferenceScan(std::span<DObject* const> Roots,
		const FAssetReferencerQuery& References)
		: Snapshot(References)
	{
		for (auto* Root : Roots)
		{
			if (!IsValid(Root) || !Root->GetPackage()) continue;
			FTopLevelAssetPath Owner;
			if (FTopLevelAssetPath::TryCreate(Root->GetPackage()->GetPackagePathIdentity(), Root->GetName(), Owner))
				ExcludedOwners.insert(std::move(Owner));
		}
	}

	auto AssetToolsPrivate::FDeleteReferenceScan::References(const FPackagePath& Source,
		const FTopLevelAssetPath& Target) -> bool
	{
		const auto* Entry = Snapshot.FindExact(Source);
		if (!Entry) return false;
		auto [It, Added] = Targets.try_emplace(Source);
		if (Added) It->second = ReadAssetPackageHardTargets(Entry->PhysicalPath, Source, ExcludedOwners);
		// An unreadable package blocks all its candidate targets in this pass.
		return !It->second || It->second->contains(Target);
	}

	FPendingDelete::FPendingDelete(DObject* InObject) : Object(InObject) {}
	auto FPendingDelete::CheckForReferences(std::span<DObject* const> Roots,
		std::span<const TStrongObjectPtr<DObject>* const> Owners) -> void
	{
		const std::array DefaultRoots{GetObject()};
		const std::array<const TStrongObjectPtr<DObject>*, 1> DefaultOwners{&Object};
		if (Roots.empty()) Roots = DefaultRoots;
		if (Owners.empty()) Owners = DefaultOwners;
		const auto* Target = GetObject();
		const auto Path = Target && Target->GetPackage() ? Target->GetPackage()->GetPackagePathIdentity() : FPackagePath{};
		const auto Snapshot = CaptureAssetReferencers(std::array{Path}, EAssetReferencerRecords::TargetsAndNonSoftSources);
		AssetToolsPrivate::FDeleteReferenceScan Scan(Roots, Snapshot);
		CheckForReferences(Roots, Owners, Scan);
	}

	auto FPendingDelete::CheckForReferences(std::span<DObject* const> Roots,
		std::span<const TStrongObjectPtr<DObject>* const> Owners, AssetToolsPrivate::FDeleteReferenceScan& Scan) -> void
	{
		DiskReferences.clear();
		RemainingDiskReferences = RemainingMemoryReferences = 0;
		auto* Target = GetObject();
		if (!IsValid(Target)) { bNativeOwner = true; return; }
		bNativeOwner = FindObjectReferencers(Target, Roots, MemoryReferences, Owners);
		for (const auto& Ref : MemoryReferences.ExternalReferences) RemainingMemoryReferences += Ref.TotalReferences;
		auto* Package = Target->GetPackage();
		if (!Package) { bNativeOwner = true; return; }
		FTopLevelAssetPath TargetPath;
		if (!FTopLevelAssetPath::TryCreate(Package->GetPackagePathIdentity(), Target->GetName(), TargetPath))
		{ bNativeOwner = true; return; }
		const auto Incoming = Scan.Snapshot.Incoming.find(Package->GetPackagePathIdentity());
		if (Incoming == Scan.Snapshot.Incoming.end()) { bNativeOwner = true; return; }
		const auto& Self = Package->GetPackagePathIdentity();
		if (Scan.References(Self, TargetPath)) DiskReferences.push_back(Self);
		// The registry orders edges by source and kind. Inspect each source once,
		// even when a package has both hard and redirect edges.
		FPackagePath Previous;
		for (const auto& Edge : Incoming->second)
		{
			if (Edge.Kind == EAssetReferenceKind::SoftObject || Edge.SourcePackage == Self
				|| Edge.SourcePackage == Previous) continue;
			Previous = Edge.SourcePackage;
			if (Scan.References(Previous, TargetPath)) DiskReferences.push_back(Previous);
		}
		RemainingDiskReferences = static_cast<int32>(DiskReferences.size());
	}

	FAssetDeleteModel::FAssetDeleteModel(std::span<DObject* const> Objects) : Impl(std::make_unique<FImpl>())
	{ for (auto* Object : Objects) AddObjectToDelete(Object); }
	FAssetDeleteModel::~FAssetDeleteModel() = default;
	auto FAssetDeleteModel::AddObjectToDelete(DObject* Object) -> void
	{
		CheckGameThread();
		if (Impl->bAttempted || Impl->bBusy || !IsValid(Object) || !Object->GetPackage()
			|| Object->GetOuter() != Object->GetPackage()) return;
		if (std::ranges::any_of(Impl->Pending, [Object](const auto& P) { return P->GetObject() == Object; })) return;
		Impl->Pending.push_back(std::make_unique<FPendingDelete>(Object));
		Impl->Scanned = 0;
		Impl->ReferenceScan.reset();
		Impl->bAllowed = false;
		SetState(EState::Waiting);
	}
	auto FAssetDeleteModel::SetState(EState State) -> void
	{
		if (Impl->State == State) return;
		Impl->State = State;
		TGuardValue Busy(Impl->bBusy, true);
		StateChanged.Broadcast(State);
	}
	auto FAssetDeleteModel::Tick(float) -> void
	{
		CheckGameThread();
		if (Impl->bBusy || Impl->bAttempted) return;
		if (Impl->State == EState::Scanning || Impl->State == EState::UpdateActions)
			Impl->bAllowed &= Impl->RefreshRoots();
		auto& S = *Impl;
		if (S.State == EState::Waiting) { SetState(EState::StartScanning); return; }
		if (S.State == EState::StartScanning)
		{
			S.Owners.clear(); S.Partial.clear(); S.Shapes.clear(); S.Diagnostic.clear();
			S.ConfirmationWarnings.clear();
			for (const auto& Pending : S.Pending) S.Owners.push_back(&Pending->Object);
			S.bAllowed = !S.Pending.empty() && S.RefreshRoots() && bool(CheckAssetPackageMutationAllowed());
			std::vector<FPackagePath> Paths;
			for (auto* Object : S.Roots)
			{
				auto* Package = Object ? Object->GetPackage() : nullptr;
				if (!Package) continue;
				const auto& Path = Package->GetPackagePathIdentity();
				if (S.Shapes.try_emplace(Path, Package).second) Paths.push_back(Path);
			}
			S.PreparedReferences = CaptureAssetReferencers(Paths, EAssetReferencerRecords::TargetsAndNonSoftSources);
			S.ReferenceScan.emplace(S.Roots, S.PreparedReferences);
			SetState(EState::Scanning); return;
		}
		if (S.State == EState::Scanning)
		{
			if (S.Scanned < S.Pending.size())
			{
				auto& Pending = *S.Pending[S.Scanned++];
				Pending.CheckForReferences(S.Roots, S.Owners, *S.ReferenceScan);
				auto* Object = Pending.GetObject();
				S.bAllowed &= IsValid(Object) && !Pending.bNativeOwner && Pending.RemainingMemoryReferences == 0 && Pending.RemainingDiskReferences == 0;
				if (IsValid(Object))
				{
					if (Pending.bNativeOwner) S.Diagnostic += Object->GetObjectPath() + " is retained by an active native owner.\n";
					for (const auto& Path : Pending.DiskReferences) S.Diagnostic += Object->GetObjectPath() + " is referenced by " + Path.ToString() + ".\n";
					for (const auto& Ref : Pending.MemoryReferences.ExternalReferences)
						if (auto* Owner = Ref.Referencer.Get()) S.Diagnostic += Object->GetObjectPath() + " is referenced by live object " + Owner->GetObjectPath() + ".\n";
					S.bAllowed &= Object->GetPackage()->IsAssetPackage() && !Object->GetPackage()->HasAnyInternalFlags(EObjectInternalFlags::RootSet);
					S.bAllowed &= !IsPackageLoading(Object->GetPackage()->GetPackagePathIdentity());
					S.bAllowed &= !FImpl::HasDeletionBlocker(Object);
				}
				return;
			}
			SetState(EState::UpdateActions); return;
		}
		if (S.State == EState::UpdateActions)
		{
			std::vector<FPackagePath> AssetPaths;
			for (const auto& [Path, Shape] : S.Shapes)
			{
				auto* Package = Shape.Resolve(Path);
				if (!Package) { S.bAllowed = false; continue; }
				FImpl::FPartial Selection{.Path = Path};
				for (const auto& Item : S.Pending)
					if (auto* Object = Item->GetObject(); Object && Object->GetPackage() == Package)
						Selection.Objects.push_back(Item.get());
				const auto* Entry = S.PreparedReferences.FindExact(Path);
				if (Entry && Selection.Objects.size() == Shape.Exports.size()) AssetPaths.push_back(Path);
				else
				{
					if (Entry) S.bAllowed &= Selection.CaptureFiles(*Entry);
					S.Partial.push_back(std::move(Selection));
				}
			}
			FFeedbackContext Feedback({}, [&](ELogLevel Level, std::string_view Message) {
				if (Level >= ELogLevel::Error) S.Diagnostic += std::string(Message) + "\n";
				else if (Level == ELogLevel::Warn) FFeedbackContext::Get().Warning(Message);
			});
			S.bAllowed &= S.PreparePackages(std::move(AssetPaths), &Feedback);
			S.ReferenceScan.reset();
			if (!S.bAllowed && S.Diagnostic.empty()) S.Diagnostic = "Deletion is blocked by a reference, active native owner, loading state or file protection.";
			SetState(EState::Finished);
		}
	}
	auto FAssetDeleteModel::CanDelete() const -> bool
	{ return Impl->State == EState::Finished && Impl->bAllowed && !Impl->bAttempted; }
	auto FAssetDeleteModel::DoDelete() -> bool
	{
		CheckGameThread();
		if (!CanDelete() || Impl->bBusy) return false;
		auto& S = *Impl;
		// Freeze the attempt before invoking extensible admission callbacks.
		S.bAttempted = true;
		if (!S.RefreshRoots() || !S.ShapesMatch()) return false;
		if (!CheckAssetPackageMutationAllowed()) return false;
		// Keep only the checked registry data across confirmation. Exact disk
		// occurrences, exclusions and live owners must be checked again.
		if (auto Error = S.RevalidateSelection())
		{
			FFeedbackContext::Get().Error(Error->ToString());
			return false;
		}
		{
			AssetToolsPrivate::FDeleteReferenceScan CommitScan(S.Roots, S.PreparedReferences);
			for (const auto& Pending : S.Pending)
			{
				Pending->CheckForReferences(S.Roots, S.Owners, CommitScan);
				if (Pending->bNativeOwner || Pending->RemainingDiskReferences || Pending->RemainingMemoryReferences) return false;
			}
		}
		if (!S.RefreshRoots() || std::ranges::any_of(S.Roots, FImpl::HasDeletionBlocker)) return false;
		const auto Removal = S.DeletePackages();
		if (Removal.Error) FFeedbackContext::Get().Error(Removal.Error->ToString());
		if (Removal.bAccepted) S.DeletePartialPackages();

		for (const auto& Pending : S.Pending)
		{
			if (Pending->GetObject()) continue;
			Pending->Object.Reset();
			++S.Deleted;
		}
		if (Removal.bAccepted || S.Deleted) RequestGarbageCollection();
		return Removal.bAccepted;
	}
	auto FAssetDeleteModel::GetPendingDeletedAssets() const -> const std::vector<std::unique_ptr<FPendingDelete>>& { return Impl->Pending; }
	auto FAssetDeleteModel::GetDeletedObjectCount() const -> int32
	{
		return Impl->Deleted;
	}
	auto FAssetDeleteModel::GetProgress() const -> float
	{ return Impl->State == EState::Finished ? 1.f : Impl->Pending.empty() ? 0.f : float(Impl->Scanned) / float(Impl->Pending.size() + 1); }
	auto FAssetDeleteModel::GetProgressText() const -> std::string
	{
		std::string Text = Impl->Diagnostic.empty() ? std::format("{} of {} objects analyzed. Selected unsaved changes will be discarded.", Impl->Scanned, Impl->Pending.size()) : Impl->Diagnostic;
		Text += Impl->ConfirmationWarnings;
		return Text;
	}
	auto FAssetDeleteModel::GetState() const -> EState { return Impl->State; }
}
