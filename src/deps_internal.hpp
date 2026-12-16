#pragma once

#include "cmint/scaffold.hpp"

#include <ostream>
#include <string>
#include <utility>
#include <vector>

namespace cmint::deps_detail {

std::pair<std::string, std::vector<std::string>> parse_port_spec(const std::string& spec);
const Json* find_dep(const Json& config, const std::string& port);
int find_dep_index(const Json& config, const std::string& port);
bool kit_has_package(const Json& kit, const std::string& port);
bool target_links_dep(const Json& t, const Json& dep);
std::string target_dep_scope(const Json& t, const Json& dep);
std::vector<std::string> linked_targets_for_dep(const Json& config, const Json& dep);
std::vector<std::string> linked_kits_for_dep(const Json& config, const std::string& port,
                                             const std::string& owner_target = "");

std::string target_paths_summary(const Json& t);
std::string kit_path_summary(const Json& t, const Json& k);
std::vector<std::string> build_uml_box(const std::vector<std::string>& lines, std::size_t min_width = 48);
bool dep_is_exported(const Json& config, const Json& dep);
std::string render_single_dep_tree(const Json& config, const Json& dep, const std::string& prefix = "");

} // namespace cmint::deps_detail
