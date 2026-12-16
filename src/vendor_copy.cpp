#include "cmint/scaffold.hpp"
#include "internal.hpp"
#include "vendor_internal.hpp"

#include <algorithm>
#include <iostream>
#include <string>

namespace cmint::vendor_detail {
using detail::require;

bool is_lexically_within(const fs::path& base, const fs::path& candidate) {
    std::error_code ec1, ec2;
    const auto cbase = fs::weakly_canonical(base, ec1);
    const auto ccand = fs::weakly_canonical(candidate, ec2);
    if (ec1 || ec2) return false;
    const auto rel = fs::relative(ccand, cbase, ec1);
    if (ec1) return false;
    const auto s = rel.generic_string();
    return !s.empty() && s != ".." && !s.starts_with("../");
}

bool path_is_inside_project(const fs::path& root, const std::string& raw_path) {
    if (!detail::is_any_absolute_path(raw_path)) {
        std::string norm = raw_path;
        std::replace(norm.begin(), norm.end(), '\\', '/');
        const auto s = fs::path(norm).lexically_normal().generic_string();
        return !s.empty() && s != ".." && !s.starts_with("../");
    }
    const fs::path p(raw_path);
    if (!p.is_absolute()) return false;
    std::error_code ec;
    const auto rel = fs::relative(p, root, ec);
    if (ec) return false;
    const auto s = rel.generic_string();
    return !s.empty() && s != ".." && !s.starts_with("../");
}

std::string normalize_stored_path(const fs::path& root, const std::string& raw_path) {
    std::string cleaned = raw_path;
    std::replace(cleaned.begin(), cleaned.end(), '\\', '/');
    if (!detail::is_any_absolute_path(cleaned)) {
        std::string s = fs::path(cleaned).lexically_normal().generic_string();
        while (s.size() > 1 && s.back() == '/') s.pop_back();
        if (s.starts_with("./")) s.erase(0, 2);
        return s;
    }
    const fs::path p(cleaned);
    if (p.is_absolute()) {
        std::error_code ec;
        const auto rel = fs::relative(p, root, ec);
        if (!ec) {
            const auto s = rel.generic_string();
            if (!s.empty() && s != ".." && !s.starts_with("../")) return s;
        }
        return p.lexically_normal().generic_string();
    }
    // Foreign-OS absolute path (e.g. C:/SDK/... on Unix or /opt/... on Windows): keep clean slashes.
    while (cleaned.size() > 3 && cleaned.back() == '/') cleaned.pop_back();
    return cleaned;
}

namespace {
bool is_same_or_within_dir(const fs::path& dir, const fs::path& candidate) {
    std::error_code ec1, ec2;
    const auto cdir = fs::weakly_canonical(dir, ec1);
    const auto ccand = fs::weakly_canonical(candidate, ec2);
    if (ec1 || ec2) return false;
    if (cdir == ccand) return true;
    const auto rel = fs::relative(ccand, cdir, ec1);
    if (ec1) return false;
    const auto s = rel.generic_string();
    return s == "." || (!s.empty() && s != ".." && !s.starts_with("../"));
}

void copy_tree_safe(const fs::path& src_root, const fs::path& cur_src, const fs::path& cur_dst,
                    const fs::path& dst_root) {
    const auto st = fs::symlink_status(cur_src);
    if (fs::is_symlink(st)) {
        const auto target = fs::read_symlink(cur_src);
        const auto resolved = target.is_absolute() ? target : (cur_src.parent_path() / target);
        require(is_same_or_within_dir(src_root, resolved),
                "Refusing external symlink inside vendor directory: " + cur_src.string(),
                ErrorCode::IoError);
        fs::create_directories(cur_dst.parent_path());
        std::error_code rm_ec;
        if (fs::exists(fs::symlink_status(cur_dst, rm_ec))) fs::remove_all(cur_dst, rm_ec);
        if (target.is_absolute()) {
            std::error_code ec;
            const auto csrc_root = fs::weakly_canonical(src_root, ec);
            const auto cresolved = fs::weakly_canonical(resolved, ec);
            const auto rel_in_src = fs::relative(cresolved, csrc_root, ec);
            if (!ec && !rel_in_src.empty() && rel_in_src != ".." && !rel_in_src.generic_string().starts_with("../")) {
                const auto dst_target = dst_root / rel_in_src;
                const auto rel_link = fs::relative(dst_target, cur_dst.parent_path(), ec);
                if (!ec && !rel_link.empty()) {
                    if (fs::is_directory(cresolved, ec)) {
                        fs::create_directory_symlink(rel_link, cur_dst);
                    } else {
                        fs::create_symlink(rel_link, cur_dst);
                    }
                    return;
                }
            }
            // Fallback: copy target file rather than keeping a non-portable absolute symlink.
            if (fs::is_regular_file(resolved, ec)) {
                fs::copy_file(resolved, cur_dst, fs::copy_options::overwrite_existing);
                return;
            }
        }
        fs::copy_symlink(cur_src, cur_dst);
        return;
    }
    if (fs::is_directory(st)) {
        fs::create_directories(cur_dst);
        for (const auto& entry : fs::directory_iterator(cur_src)) {
            copy_tree_safe(src_root, entry.path(), cur_dst / entry.path().filename(), dst_root);
        }
        return;
    }
    if (fs::is_regular_file(st)) {
        fs::create_directories(cur_dst.parent_path());
        fs::copy_file(cur_src, cur_dst, fs::copy_options::overwrite_existing);
    }
}
} // namespace

void copy_into_project(const fs::path& root, const fs::path& src, const std::string& dst_rel,
                       bool expect_regular_file, bool dry_run) {
    const auto dst = project_path(root, dst_rel);
    require(fs::exists(src), "Cannot copy vendor path (does not exist): " + src.string(),
            ErrorCode::NotFound);
    if (expect_regular_file) {
        require(fs::is_regular_file(src),
                "Expected a regular library file (not a directory): " + src.string());
    } else {
        require(!is_lexically_within(src, dst),
                "Destination '" + dst_rel + "' is inside source directory: " + src.string());
    }
    record_changed_file(dst_rel);
    if (dry_run) {
        std::cout << "[dry-run] copy   " << src.string() << " -> " << dst.string() << '\n';
        return;
    }
    if (fs::is_directory(src)) {
        copy_tree_safe(src, src, dst, dst);
    } else {
        fs::create_directories(dst.parent_path());
        fs::copy_file(src, dst, fs::copy_options::overwrite_existing);
    }
}

bool vendor_dir_referenced_by_other_vendors(const Json& config, const fs::path& root,
                                            const std::string& exclude_name, const std::string& dir_rel) {
    const auto norm_dir = normalize_stored_path(root, dir_rel);
    const std::string prefix = norm_dir + "/";
    auto refs = [&](const std::string& raw) -> bool {
        if (raw.empty()) return false;
        const auto cp = parse_conditioned_path(raw);
        const auto norm = normalize_stored_path(root, cp.path);
        return norm == norm_dir || norm.starts_with(prefix);
    };
    for (const auto& v : config.value("vendors", Json::array())) {
        if (v.at("name") == exclude_name) continue;
        if (v.contains("sourceDir") && v.at("sourceDir").is_string() && refs(v.at("sourceDir").get<std::string>()))
            return true;
        if (v.contains("prefixDir") && v.at("prefixDir").is_string() && refs(v.at("prefixDir").get<std::string>()))
            return true;
        for (const auto& item : v.value("include", Json::array()))
            if (refs(item.get<std::string>())) return true;
        for (const auto& item : v.value("libs", Json::array()))
            if (refs(item.get<std::string>())) return true;
        for (const auto& item : v.value("runtime", Json::array()))
            if (refs(item.get<std::string>())) return true;
    }
    return false;
}
} // namespace cmint::vendor_detail
