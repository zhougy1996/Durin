#include "WaterSubsystem.h"
#include "WaterZone.h"

#include "CoreGlobals.h"
#include "Misc/Time.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	DWaterSubsystem::DWaterSubsystem(const FObjectInitializer& Initializer) : Super(Initializer) {}

	auto DWaterSubsystem::GetWaterTimeSeconds() const -> double { return FTime::Seconds() - GStartTime; }

	auto DWaterSubsystem::RegisterBody(DWaterBodyComponent& Body) -> void
	{
		CheckGameThread();
		if (std::ranges::none_of(Bodies, [&](const auto& Entry) { return Entry.Get() == &Body; })) Bodies.emplace_back(&Body);
		InvalidateZones();
	}

	auto DWaterSubsystem::UnregisterBody(DWaterBodyComponent& Body) -> void
	{
		CheckGameThread();
		std::erase_if(Bodies, [&](const auto& Entry) { const auto* Value = Entry.Get(); return !Value || Value == &Body; });
		InvalidateZones();
	}

	auto DWaterSubsystem::GetSortedBodies() const -> std::vector<const DWaterBodyComponent*>
	{
		std::vector<const DWaterBodyComponent*> Sorted;
		Sorted.reserve(Bodies.size());
		for (const auto& Entry : Bodies)
			if (const auto* Body = Entry.Get()) Sorted.push_back(Body);
		std::ranges::sort(Sorted, [](const auto* A, const auto* B) {
			if (A->GetPriority() != B->GetPriority()) return A->GetPriority() > B->GetPriority();
			return A->GetObjectPath() < B->GetObjectPath();
		});
		return Sorted;
	}

	auto DWaterSubsystem::QueryWater(FVector3 WorldPoint, std::optional<double> Seconds) const -> std::optional<FWaterBodySample>
	{
		CheckGameThread();
		const double Time = Seconds ? *Seconds : GetWaterTimeSeconds();
		for (const auto* Body : GetSortedBodies())
			if (auto Sample = Body->QueryWater(WorldPoint, Time)) return Sample;
		return {};
	}

	auto DWaterSubsystem::RegisterZone(DWaterZoneComponent& NewZone) -> bool
	{
		if (Zone.Get() && Zone.Get() != &NewZone) return false;
		Zone = &NewZone;
		return true;
	}

	auto DWaterSubsystem::UnregisterZone(DWaterZoneComponent& Removed) -> void
	{
		if (Zone.Get() == &Removed) Zone = nullptr;
	}

	auto DWaterSubsystem::InvalidateZones() -> void
	{
		if (auto* Active = Zone.Get()) Active->Invalidate();
	}

	auto DWaterSubsystem::OnRenderSceneChanged(FSceneInterface*, FSceneInterface*) noexcept -> void
	{
		InvalidateZones();
	}

	auto DWaterSubsystem::Tick(float DeltaSeconds) noexcept -> void
	{
		Super::Tick(DeltaSeconds);
		if (auto* Active = Zone.Get()) Active->Refresh();
	}

	auto DWaterSubsystem::Deinitialize() noexcept -> void
	{
		Bodies.clear();
		Zone = nullptr;
		Super::Deinitialize();
	}
}
