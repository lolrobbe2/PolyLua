#pragma once

#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace polylua {

enum class LuaVersion { Lua50 };

class ILuaHost {
public:
  virtual ~ILuaHost() = default;
  virtual std::vector<uint32_t> get_bytecode(std::string_view code) = 0;
};
std::unique_ptr<ILuaHost> create_host(LuaVersion version);

} // namespace polylua