#include "Misc/Build.h"
#if DURIN_WITH_EDITORONLY_DATA
#include "Materials/MaterialGraphChanges.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunction.h"
#include "Threading/RunnableThread.h"
#include "Templates/GuardValue.h"

namespace Durin
{
	struct FMaterialGraphChangeSource::FImpl
	{
		TMulticastDelegate<void(EMaterialGraphChange)> Changed;
		std::vector<std::pair<FDelegateHandle, std::shared_ptr<bool>>> Listeners;
		uint64 EditRevision = 0;
		uint32 BatchDepth = 0;
		std::optional<EMaterialGraphChange> Pending;
		bool bDispatching = false;
	};
	FMaterialGraphChangeSource::FMaterialGraphChangeSource() = default;
	FMaterialGraphChangeSource::~FMaterialGraphChangeSource() = default;
	auto FMaterialGraphChangeSource::Subscribe(
		std::function<void(EMaterialGraphChange)> Callback) -> FDelegateHandle
	{
		check(IsInGameThread());
		if (!Impl) Impl = std::make_unique<FImpl>();
		auto Active = std::make_shared<bool>(true);
		const auto Handle = Impl->Changed.AddLambda([Active, Callback = std::move(Callback)](const auto& Changes) {
			if (*Active) Callback(Changes);
		});
		Impl->Listeners.emplace_back(Handle, std::move(Active));
		return Handle;
	}
	auto FMaterialGraphChangeSource::Unsubscribe(FDelegateHandle Handle) -> void
	{
		check(IsInGameThread());
		if (!Impl) return;
		// The delegate takes a listener snapshot. Disable detached callbacks in that
		// snapshot too, so closing another observer during publication is safe.
		std::erase_if(Impl->Listeners, [&](const auto& Listener) {
			if (Listener.first != Handle) return false;
			*Listener.second = false;
			return true;
		});
		Impl->Changed.Remove(Handle);
	}
	auto FMaterialGraphChangeSource::GetEditRevision() -> uint64
	{
		check(IsInGameThread());
		if (!Impl) Impl = std::make_unique<FImpl>();
		return Impl->EditRevision;
	}
	auto FMaterialGraphChangeSource::Publish(EMaterialGraphChange Change) -> void
	{
		check(IsInGameThread());
		if (!Impl) return;
		++Impl->EditRevision;
		if (!Impl->Changed.IsBound()) return;
		if (!Impl->Pending || Change == EMaterialGraphChange::Graph) Impl->Pending = Change;
		Flush();
	}
	auto FMaterialGraphChangeSource::Flush() -> void
	{
		if (Impl->BatchDepth || Impl->bDispatching) return;
		const TGuardValue Dispatching(Impl->bDispatching, true);
		while (Impl->Pending)
		{
			const auto Change = *Impl->Pending;
			Impl->Pending.reset();
			Impl->Changed.Broadcast(Change);
		}
	}
	auto FMaterialGraphChangeSource::BeginBatch() -> void
	{
		check(IsInGameThread());
		if (!Impl) Impl = std::make_unique<FImpl>();
		++Impl->BatchDepth;
	}
	auto FMaterialGraphChangeSource::EndBatch() -> void
	{
		check(Impl && Impl->BatchDepth);
		if (--Impl->BatchDepth == 0 && Impl->Pending) Flush();
	}
	auto GetMaterialGraphChangeSource(DObject& Owner) -> FMaterialGraphChangeSource&
	{
		if (auto* Material = Cast<DMaterial>(&Owner)) return Material->GetGraphChanges();
		auto* Function = Cast<DMaterialFunction>(&Owner);
		check(Function);
		return Function->GetGraphChanges();
	}
	FScopedMaterialGraphChange::FScopedMaterialGraphChange(DObject& InOwner) : Source(GetMaterialGraphChangeSource(InOwner))
		{ Source.BeginBatch(); }
	FScopedMaterialGraphChange::~FScopedMaterialGraphChange()
		{ Source.EndBatch(); }
}

#endif
