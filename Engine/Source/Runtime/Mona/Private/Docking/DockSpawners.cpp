#include "Docking/DockSpawners.h"

#include "Widgets/MWidget.h"

namespace Durin
{
	struct FDockSpawners::FRegistration
	{
		std::string Scope;
		Dock::FPanel Panel;
		std::shared_ptr<FFactory> Factory;
		std::map<std::string, std::weak_ptr<MWidget>> Instances;
		bool bSpawning = false;
	};

	auto FDockSpawners::Register(std::string Scope, Dock::FPanel Panel, FFactory Factory)
		-> std::shared_ptr<FRegistration>
	{
		if (!Factory || Scope.empty() || Panel.Id.empty()) return {};
		std::erase_if(Entries, [](const auto& Entry) { return Entry.expired(); });
		for (auto& Weak : Entries)
			if (auto Entry = Weak.lock(); Entry && Entry->Scope == Scope && Entry->Panel.Id == Panel.Id)
				return {};
		auto Entry = std::make_shared<FRegistration>();
		Entry->Scope = std::move(Scope);
		Entry->Panel = std::move(Panel);
		Entry->Factory = std::make_shared<FFactory>(std::move(Factory));
		Entries.push_back(Entry);
		return Entry;
	}

	auto FDockSpawners::Find(const Dock::FKey& Key) const -> std::weak_ptr<FRegistration>
	{
		for (const auto& Weak : Entries)
			if (auto Entry = Weak.lock(); Entry && Entry->Scope == Key.Scope && Entry->Panel.Accepts(Key)) return Weak;
		return {};
	}

	auto FDockSpawners::GetOrSpawn(const Dock::FKey& Key) -> std::shared_ptr<MWidget>
	{
		auto Weak = Find(Key);
		auto Entry = Weak.lock();
		if (!Entry || Entry->bSpawning) return {};
		auto& Instances = Entry->Instances;
		if (auto Live = Instances[Key.Instance].lock()) return Live;
		std::erase_if(Instances, [](const auto& Pair) { return Pair.second.expired(); });

		// Do not pin the registration across user code. It may replace itself.
		auto Factory = Entry->Factory;
		Entry->bSpawning = true;
		Entry.reset();
		struct FSpawnGuard
		{
			std::weak_ptr<FRegistration> Owner;
			~FSpawnGuard() { if (auto Pinned = Owner.lock()) Pinned->bSpawning = false; }
		} Guard{Weak};
		auto Widget = (*Factory)(Key);
		Entry = Weak.lock();
		if (!Entry || !Widget) return {};
		Entry->Instances[Key.Instance] = Widget;
		return Widget;
	}
}
