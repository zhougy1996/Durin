"""Write Make-style dependencies for CMake build commands."""


def write_depfile(depfile, output, dependencies):
    def escape(path):
        return (path.as_posix().replace("$", "$$")
                .replace("#", "\\#").replace(" ", "\\ "))

    paths = " ".join(escape(path) for path in sorted(dependencies))
    depfile.write_text(f"{escape(output)}: {paths}\n", encoding="utf-8")
