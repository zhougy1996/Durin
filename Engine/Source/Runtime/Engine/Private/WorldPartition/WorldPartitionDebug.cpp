#include "WorldPartition/WorldPartition.h"

#if DURIN_WITH_EDITOR
#include "WorldPartition/WorldPartitionDebug.h"
#include "WorldPartitionStreamingGeneration.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Rendering/PrimitiveDrawInterface.h"
#include "SceneView.h"
#include "WorldPartition/RuntimeHashSet/RuntimePartition.h"

namespace Durin
{
	namespace
	{
		void DrawBounds(FPrimitiveDrawInterface& Draw, const FVector3& Min, const FVector3& Max,
			const FVector4f& Color, const FSimpleElementLineStyle& Style)
		{
			if (Min == Max)
			{
				Draw.DrawPoint(Min, Color, 6.f, ESceneDepthPriorityGroup::Foreground);
				return;
			}
			// Draw each non-degenerate edge once, including flat and linear bounds.
			for (int Axis = 0; Axis < 3; ++Axis)
			{
				if (Min[Axis] == Max[Axis]) continue;
				const int U = (Axis + 1) % 3, V = (Axis + 2) % 3;
				const int Rows = Min[U] == Max[U] ? 1 : 2;
				const int Columns = Min[V] == Max[V] ? 1 : 2;
				for (int I = 0; I < Rows; ++I)
					for (int J = 0; J < Columns; ++J)
					{
						auto Start = Min;
						if (I) Start[U] = Max[U];
						if (J) Start[V] = Max[V];
						auto End = Start;
						End[Axis] = Max[Axis];
						Draw.DrawLine(Start, End, Color, ESceneDepthPriorityGroup::Foreground, Style);
					}
			}
		}
	}

	auto FWorldPartitionPreview::Build(const DWorld& World, std::span<const TObjectPtr<AActor>> Selection)
		-> FWorldPartitionPreview
	{
		const auto* Partition = World.GetWorldPartition();
		const auto* Level = World.GetPersistentLevel();
		if (!Partition || !Level || Selection.empty()) return {};

		FWorldPartitionPreview Result;
		try
		{
			std::unordered_set<const DObject*> Spatial;
			for (const auto& Entry : Selection)
			{
				const auto* Actor = Entry.Get();
				if (!Actor || Actor->IsHidden() || Actor->GetOuter() != Level) continue;
				Result.ActorBounds.push_back(Actor->GetStreamingBounds());
				if (Actor->GetIsSpatiallyLoaded()) Spatial.insert(Actor);
			}
			if (Result.ActorBounds.empty()) return {};
			if (Spatial.empty())
			{
				Result.Label = "Always loaded";
				return Result;
			}

			// Resolve reference groups through the same generation pass as PIE.
			std::vector<TObjectPtr<AActor>> Persistent;
			const auto Cells = WorldPartition::GenerateStreaming(*Partition, *Level, nullptr, false, Persistent);
			const auto Grid = Partition->GetRuntimePartition()->GetGrid();
			for (const auto& [Coord, Cell] : Cells)
			{
				if (!std::ranges::any_of(Cell.Actors, [&](const auto* Actor) { return Spatial.contains(Actor); })) continue;
				const double Size = std::ldexp(Grid.Size, Coord.Level);
				const auto& [X, Y, Z] = Coord.Position;
				auto Min = Grid.Origin + FVector3(X, Y, Z) * Size;
				auto Max = Min + FVector3(Size);
				if (Grid.bIs2D) Min.z = Max.z = Cell.Bounds.GetCenter().z;
				Result.CellBounds.emplace_back(Min, Max);
				if (Result.Label.empty()) Result.Label = Cell.Name;
			}
			if (Result.CellBounds.empty()) Result.Label = "No generated cell";
			if (Result.CellBounds.size() > 1) Result.Label = std::format("{} cells", Result.CellBounds.size());
			if (const auto Count = Result.ActorBounds.size() - Spatial.size())
				Result.Label += std::format("  |  {} always loaded", Count);
		}
		catch (const std::exception& Error)
		{
			Result.CellBounds.clear();
			Result.Label = Error.what();
		}
		return Result;
	}

	void FWorldPartitionPreview::Draw(FSceneViewParameters& View) const
	{
		FViewPrimitiveDrawInterface PDI(View);
		for (const auto& Box : CellBounds)
			DrawBounds(PDI, Box.Min, Box.Max, {1.f, .55f, .04f, 1.f},
				{.WidthPixels = 2.f, .Pattern = ESimpleElementLinePattern::Dashed});
		for (const auto& Box : ActorBounds)
			if (Box.bIsValid) DrawBounds(PDI, Box.Min, Box.Max, {.05f, .9f, 1.f, 1.f}, {.WidthPixels = 2.f});
	}

	void DWorldPartition::DrawPlayCellBounds(const DWorld& World, FSceneViewInitOptions& View)
	{
		const auto* Partition = World.GetWorldPartition();
		if (World.GetWorldType() != EWorldType::PIE || !Partition || !Partition->bShowPlayCellBounds)
			return;
		using EState = DLevelStreaming::ECurrentState;
		const auto Grid = Partition->GetRuntimePartition()->GetGrid();
		FViewPrimitiveDrawInterface Draw(View);
		for (const auto& Entry : World.GetStreamingLevels())
		{
			const auto* Cell = Cast<DWorldPartitionCell>(Entry.Get());
			if (!Cell) continue;
			auto Min = Cell->BoundsMin;
			auto Max = Cell->BoundsMax;
			if (Grid.DistanceToBounds(View.ViewLocation, Min, Max) > View.ViewRenderDistance) continue;

			FVector4f Color{1.f};
			FSimpleElementLineStyle Style{.WidthPixels = 2.f};
			switch (Cell->GetCurrentState())
			{
			case EState::Unloaded: Color = {.55f, .55f, .55f, 1.f}; Style.Pattern = ESimpleElementLinePattern::Dashed; break;
			case EState::Loading: Color = {1.f, .55f, .04f, 1.f}; break;
			case EState::LoadedNotVisible: Color = {.05f, .65f, 1.f, 1.f}; break;
			case EState::MakingVisible: Color = {1.f, .95f, .05f, 1.f}; break;
			case EState::LoadedVisible: Color = {.1f, 1.f, .2f, 1.f}; break;
			case EState::MakingInvisible: Color = {.75f, .25f, 1.f, 1.f}; break;
			case EState::FailedToLoad: Color = {1.f, .05f, .05f, 1.f}; break;
			}
			if (Grid.bIs2D) Min.z = Max.z = .5 * Min.z + .5 * Max.z;
			DrawBounds(Draw, Min, Max, Color, Style);
		}
	}
}
#endif
