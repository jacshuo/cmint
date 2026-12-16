#pragma once

#include "cmint/scaffold.hpp"

#include <map>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace cmint::vendor_detail {

const std::regex& vendor_name_regex();
const std::regex& vendor_cmake_target_regex();
const std::regex& vendor_package_regex();
bool is_valid_vendor_cmake_target(const std::string& s);

struct ConditionedPath {
    std::string platform; // optional: win, macos, linux, unix
    std::string config;   // optional: debug, release, relwithdebinfo, minsizerel
    std::string path;

    std::string prefix() const {
        std::string p;
        if (!platform.empty()) p += platform + ":";
        if (!config.empty()) p += config + ":";
        return p;
    }
    std::string canonical() const { return prefix() + path; }
};

struct ParsedVendorDefine {
    std::string platform;
    std::string config;
    std::string name;
    std::string tail; // empty or "=..."
};

ConditionedPath parse_conditioned_path(const std::string& raw);
ParsedVendorDefine parse_vendor_define(const std::string& raw);
void emit_platform_guard_begin(std::ostringstream& out, const std::string& platform);

int find_vendor_index(const Json& config, const std::string& name);
bool kit_has_vendor(const Json& kit, const std::string& vname);
std::string target_vendor_scope(const Json& target, const std::string& cmake_target);
bool target_links_vendor(const Json& target, const std::string& cmake_target);

bool is_lexically_within(const fs::path& base, const fs::path& candidate);
bool path_is_inside_project(const fs::path& root, const std::string& raw_path);
std::string normalize_stored_path(const fs::path& root, const std::string& raw_path);
void copy_into_project(const fs::path& root, const fs::path& src, const std::string& dst_rel,
                       bool expect_regular_file, bool dry_run);
bool vendor_dir_referenced_by_other_vendors(const Json& config, const fs::path& root,
                                            const std::string& exclude_name, const std::string& dir_rel);

} // namespace cmint::vendor_detail
