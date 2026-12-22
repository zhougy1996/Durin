#include "WorldPartition/WorldPartition.h"

#if DURIN_WITH_EDITOR
#include "Engine/World.h"
#include "Rendering/PrimitiveDrawInterface.h"
#include "SceneView.h"
#include "WorldPartition/RuntimeHashSet/RuntimePartition.h"

namespace Durin
{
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
			if (Min == Max)
			{
				Draw.DrawPoint(Min, Color, 6.f, ESceneDepthPriorityGroup::Foreground);
				continue;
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
}
#endif
