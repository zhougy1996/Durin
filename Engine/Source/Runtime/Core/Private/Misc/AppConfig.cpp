#include "Misc/AppConfig.h"

#include "Yaml/Yaml.h"
#include "Json/Json.h"

namespace Durin
{
	namespace
	{
		auto GetAppConfigDocument() -> FYamlDocument&
		{
			static FYamlDocument AppConfigDocument;
			return AppConfigDocument;
		}

        auto CopyConfigValue(FYamlNodeView Source, FJsonNodeRef Target, bool bMerge) -> void
        {
            if (Source.IsMap())
            {
                if (!bMerge || !Target.IsObject()) Target.EnsureObject();
                for (size_t I = 0; I < Source.Num(); ++I)
                {
                    const auto Child = Source.GetView(I);
                    const auto Key = Child.GetKey();
                    auto Destination = Target.GetRef(Key);
                    if (!Destination.IsValid()) Destination = Target.AddObject(Key);
                    CopyConfigValue(Child, Destination, bMerge);
                }
            }
            else if (Source.IsSequence())
            {
                Target.SetValue(""); // Sequences replace rather than append to lower layers.
                Target.EnsureArray();
                for (size_t I = 0; I < Source.Num(); ++I)
                    CopyConfigValue(Source.GetView(I), Target.AppendObject(), false);
            }
            else Target.SetValue(Source.GetString());
        }
    }
    auto LoadConfigLayers(std::span<const std::filesystem::path> Files)
        -> std::expected<FYamlDocument, FConfigLoadError>
    {
        // Normalize even single layers so empty YAML fields remain explicit empty overrides.
        FJsonDocument Merged;
        if (!Merged.Parse("{}"))
            return std::unexpected(FConfigLoadError{EConfigLoadError::MalformedYaml, "Cannot initialize configuration"});
        for (const auto& File : Files)
        {
            FYamlDocument Layer;
            if (const auto Loaded = Layer.LoadFromFile(File); !Loaded)
            {
                const auto* Error = std::get_if<FFileSystemError>(&Loaded.error().Cause);
                if (Error && Error->NativeError == std::errc::no_such_file_or_directory) continue;
                return std::unexpected(FConfigLoadError{
                    Error ? EConfigLoadError::IoError : EConfigLoadError::MalformedYaml,
                    File.generic_string() + ": " + Loaded.error().ToString()});
            }
            if (!Layer.GetRootView().IsMap())
                return std::unexpected(FConfigLoadError{EConfigLoadError::InvalidRoot,
                    File.generic_string() + ": configuration root must be a map"});
            try { CopyConfigValue(Layer.GetRootView(), Merged.GetMutableRoot(), true); }
            catch (const std::exception& Error)
            {
                return std::unexpected(FConfigLoadError{EConfigLoadError::MalformedYaml,
                    File.generic_string() + ": " + Error.what()});
            }
        }
        FYamlDocument Candidate;
        if (const auto Parsed = Candidate.Parse(Merged.ToString()); !Parsed)
            return std::unexpected(FConfigLoadError{EConfigLoadError::MalformedYaml, Parsed.error().Message});
        return Candidate;
    }

    auto LoadConfigLayers(std::span<const std::filesystem::path> Files,
        FYamlDocument& OutDocument, std::string& OutReason) -> bool
    {
        auto Loaded = LoadConfigLayers(Files);
        if (!Loaded) { OutReason = std::move(Loaded.error().Message); return false; }
        OutDocument = std::move(*Loaded);
        OutReason.clear();
        return true;
    }

    auto LoadAppConfigLayers(std::span<const std::filesystem::path> Files, std::string& OutReason) -> bool
    {
        return LoadConfigLayers(Files, GetAppConfigDocument(), OutReason);
    }

	auto GetModuleConfig(std::string_view ModuleName) -> FYamlNodeView
	{
		return GetAppConfigDocument().GetRootView().GetView(ModuleName);
	}
}
