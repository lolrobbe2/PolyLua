#include "luarocks_environment.hpp"

#include <cstdlib>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#if defined(_WIN32)
    #include <cstdlib>
#else
    #include <cerrno>
    #include <unistd.h>
#endif

namespace polylua::runtime::packages
{
namespace
{
[[nodiscard]] std::string environment_value(const char* name)
{
    const char* const value = std::getenv(name);
    return value == nullptr ? std::string{} : std::string(value);
}

[[nodiscard]] std::vector<std::filesystem::path> split_tree_list(std::string_view value)
{
    std::vector<std::filesystem::path> result;
#if defined(_WIN32)
    constexpr char separator = ';';
#else
    constexpr char separator = ':';
#endif
    std::size_t begin = 0;
    while (begin <= value.size())
    {
        const std::size_t end = value.find(separator, begin);
        const std::string_view item = value.substr(
            begin, end == std::string_view::npos ? value.size() - begin : end - begin);
        if (!item.empty())
            result.emplace_back(item);
        if (end == std::string_view::npos)
            break;
        begin = end + 1;
    }
    return result;
}

[[nodiscard]] std::filesystem::path normalized_path(const std::filesystem::path& path)
{
    std::error_code error;
    std::filesystem::path absolute = std::filesystem::absolute(path, error);
    if (error)
        absolute = path;
    return absolute.lexically_normal();
}

void append_unique_tree(
    std::vector<std::filesystem::path>& trees,
    const std::filesystem::path& candidate)
{
    if (candidate.empty())
        return;

    const std::filesystem::path normalized = normalized_path(candidate);
    for (const std::filesystem::path& existing : trees)
    {
        if (existing == normalized)
            return;
    }
    trees.push_back(normalized);
}

void append_patterns(
    std::vector<std::string>& lua_patterns,
    std::vector<std::string>& c_patterns,
    const std::filesystem::path& tree,
    std::string_view lua_rocks_version,
    std::string_view lua_module_directory,
    std::string_view native_module_directory,
    std::string_view native_module_version)
{
    const std::filesystem::path lua_root =
        tree / std::filesystem::path(std::string(lua_module_directory)) /
        std::string(lua_rocks_version);
    const std::filesystem::path native_root =
        tree / std::filesystem::path(std::string(native_module_directory)) /
        std::string(native_module_version);

lua_patterns.push_back((lua_root / "?.lua").generic_string());
    lua_patterns.push_back((lua_root / "?" / "init.lua").generic_string());

#if defined(_WIN32)
    c_patterns.push_back((native_root / "?.dll").generic_string());
#elif defined(__APPLE__)
    c_patterns.push_back((native_root / "?.dylib").generic_string());
    c_patterns.push_back((native_root / "?.so").generic_string());
#else
    c_patterns.push_back((native_root / "?.so").generic_string());
#endif
}

[[nodiscard]] std::string join_patterns(const std::vector<std::string>& patterns)
{
    std::ostringstream stream;
    bool first = true;
    for (const std::string& pattern : patterns)
    {
        if (!first)
            stream << ';';
        stream << pattern;
        first = false;
    }
    return stream.str();
}

[[nodiscard]] std::string combine_with_existing(
    const std::vector<std::string>& patterns,
    const std::string& variable_name)
{
    const std::string prefix = join_patterns(patterns);
    const std::string existing = environment_value(variable_name.c_str());
    if (prefix.empty())
        return existing;
    if (existing.empty())
        return prefix + ";;";
    return prefix + ';' + existing;
}

void set_environment_value(const std::string& name, const std::string& value)
{
#if defined(_WIN32)
    const int result = _putenv_s(name.c_str(), value.c_str());
    if (result != 0)
        throw std::runtime_error("Failed to set environment variable " + name);
#else
    if (::setenv(name.c_str(), value.c_str(), 1) != 0)
        throw std::runtime_error("Failed to set environment variable " + name);
#endif
}

void validate_lua_rocks_version(std::string_view version)
{
    if (version.empty())
        throw std::invalid_argument("LuaRocks version cannot be empty");

    for (const char character : version)
    {
        const bool accepted = (character >= '0' && character <= '9') || character == '.';
        if (!accepted)
            throw std::invalid_argument("LuaRocks version must contain only digits and dots");
    }
}

void validate_native_module_version(std::string_view version)
{
    if (version.empty())
        throw std::invalid_argument("Native module version cannot be empty");

    for (const char character : version)
    {
        const bool accepted =
            (character >= 'A' && character <= 'Z') ||
            (character >= 'a' && character <= 'z') ||
            (character >= '0' && character <= '9') ||
            character == '.' || character == '_' || character == '-';
        if (!accepted)
            throw std::invalid_argument("Native module version contains an invalid character");
    }
    if (version == "." || version == "..")
        throw std::invalid_argument("Native module version cannot be a relative path component");
}

void validate_relative_directory(std::string_view directory)
{
    if (directory.empty())
        throw std::invalid_argument("LuaRocks module directory cannot be empty");

    const std::filesystem::path relative{std::string(directory)};
    if (relative.is_absolute() || relative.has_root_name() || relative.has_root_directory())
        throw std::invalid_argument("LuaRocks module directory must be relative to its tree");

    for (const std::filesystem::path& component : relative)
    {
        if (component == "..")
            throw std::invalid_argument("LuaRocks module directory cannot contain '..'");
    }
}

void validate_environment_name(std::string_view name)
{
    if (name.empty())
        throw std::invalid_argument("Lua package environment variable name cannot be empty");
    for (const char character : name)
    {
        const bool accepted =
            (character >= 'A' && character <= 'Z') ||
            (character >= '0' && character <= '9') || character == '_';
        if (!accepted)
            throw std::invalid_argument("Invalid Lua package environment variable name");
    }
}
} // namespace

LuaRocksEnvironment LuaRocksEnvironment::discover(
    const std::filesystem::path& project_directory,
    std::string_view lua_rocks_version,
    const std::vector<std::filesystem::path>& explicit_trees,
    const std::filesystem::path& embedded_tree,
    std::string_view lua_path_variable,
    std::string_view c_path_variable,
    std::string_view lua_module_directory,
    std::string_view native_module_directory,
    std::string_view native_module_version)
{
    validate_lua_rocks_version(lua_rocks_version);
    validate_environment_name(lua_path_variable);
    validate_environment_name(c_path_variable);
    validate_relative_directory(lua_module_directory);
    validate_relative_directory(native_module_directory);
    if (native_module_version.empty())
        native_module_version = lua_rocks_version;
    validate_native_module_version(native_module_version);

    LuaRocksEnvironment result;
    result.paths_.lua_rocks_version = lua_rocks_version;
    result.paths_.lua_path_variable = lua_path_variable;
    result.paths_.c_path_variable = c_path_variable;
    result.paths_.lua_module_directory = lua_module_directory;
    result.paths_.native_module_directory = native_module_directory;
    result.paths_.native_module_version = native_module_version;

    for (const std::filesystem::path& tree : explicit_trees)
        append_unique_tree(result.paths_.trees, tree);

    append_unique_tree(result.paths_.trees, embedded_tree);

    const std::string configured_trees = environment_value("POLYLUA_ROCKS_TREE");
    for (const std::filesystem::path& tree : split_tree_list(configured_trees))
        append_unique_tree(result.paths_.trees, tree);

    if (!project_directory.empty())
        append_unique_tree(result.paths_.trees, project_directory / ".luarocks");

#if defined(_WIN32)
    std::string home = environment_value("USERPROFILE");
    if (home.empty())
        home = environment_value("APPDATA");
#else
    const std::string home = environment_value("HOME");
#endif
    if (!home.empty())
        append_unique_tree(result.paths_.trees, std::filesystem::path(home) / ".luarocks");

    std::vector<std::string> lua_patterns;
    std::vector<std::string> c_patterns;
    for (const std::filesystem::path& tree : result.paths_.trees)
    {
        append_patterns(
            lua_patterns,
            c_patterns,
            tree,
            result.paths_.lua_rocks_version,
            result.paths_.lua_module_directory,
            result.paths_.native_module_directory,
            result.paths_.native_module_version);
    }

    result.paths_.lua_path = combine_with_existing(lua_patterns, result.paths_.lua_path_variable);
    result.paths_.c_path = combine_with_existing(c_patterns, result.paths_.c_path_variable);
    return result;
}

const LuaPackagePaths& LuaRocksEnvironment::paths() const noexcept
{
    return paths_;
}

void LuaRocksEnvironment::apply_to_process() const
{
    if (!paths_.lua_path.empty())
        set_environment_value(paths_.lua_path_variable, paths_.lua_path);
    if (!paths_.c_path.empty())
        set_environment_value(paths_.c_path_variable, paths_.c_path);
}
} // namespace polylua::runtime::packages
