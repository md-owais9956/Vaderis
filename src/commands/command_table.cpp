#include "commands/command_table.hpp"

#include <algorithm>
#include <stdexcept>

#include "command_utils.hpp"

namespace vaderis::commands {

void CommandTable::add(CommandSpec spec) {
    const std::string name = spec.name;
    if (!commands_.emplace(name, std::move(spec)).second) {
        throw std::logic_error("duplicate command registration: " + name);
    }
}

const CommandSpec* CommandTable::find(std::string_view upperName) const {
    const auto it = commands_.find(std::string(upperName));
    return it == commands_.end() ? nullptr : &it->second;
}

std::vector<std::string> CommandTable::names() const {
    std::vector<std::string> result;
    result.reserve(commands_.size());
    for (const auto& entry : commands_) {
        result.push_back(entry.first);
    }
    std::sort(result.begin(), result.end());
    return result;
}

CommandTable buildCommandTable() {
    CommandTable table;
    registerServerCommands(table);
    registerKeyCommands(table);
    registerStringCommands(table);
    registerListCommands(table);
    registerSetCommands(table);
    registerHashCommands(table);
    return table;
}

} // namespace vaderis::commands
