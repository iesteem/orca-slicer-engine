#pragma once

// Archive (3MF/zip) preflight helpers. The engine validates the zip container
// before handing it to libslic3r because the fork's extractor trusts archive
// member paths in two places:
//   - ordinary names: guarded only by a "/../" substring check;
//   - the 0x7075 Unicode path extra field: not checked at all, and it is the
//     path actually used for Auxiliaries/ extraction (B5 zip-slip).
// The budgets bound decompression bombs: the engine's max_size_mb only
// measures the compressed file (S4).

#include <cctype>
#include <cstddef>
#include <string_view>

namespace orca {

// Per-member and whole-archive uncompressed limits. Budgets are deliberately
// generous: legitimate U1 projects are far below them, while they still stop
// a small archive from expanding without bound into memory or disk.
inline constexpr unsigned long long kMaxArchiveMemberUncompressed = 1ull << 30; // 1 GiB
inline constexpr unsigned long long kMaxArchiveTotalUncompressed  = 4ull << 30; // 4 GiB

// True when adding `member_bytes` to `accumulated_bytes` would exceed either
// budget. Callers must keep accumulated <= the total budget.
inline bool exceeds_archive_budget(unsigned long long member_bytes,
                                   unsigned long long accumulated_bytes)
{
    return member_bytes > kMaxArchiveMemberUncompressed ||
           member_bytes > kMaxArchiveTotalUncompressed - accumulated_bytes;
}

// True when a zip member path can be extracted without leaving its root.
// Rejects absolute paths, drive-letter paths, embedded NULs, and any ".."
// component. Backslash is treated as a separator for Windows-authored
// archives even though this engine extracts on Linux.
inline bool is_safe_archive_path(std::string_view path)
{
    if (path.empty())
        return false;
    if (path.front() == '/' || path.front() == '\\')
        return false;
    if (path.size() >= 2 &&
        std::isalpha(static_cast<unsigned char>(path[0])) && path[1] == ':')
        return false;
    if (path.find('\0') != std::string_view::npos)
        return false;

    size_t start = 0;
    while (start <= path.size())
    {
        const size_t end = path.find_first_of("/\\", start);
        const std::string_view component =
            path.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
        if (component == "..")
            return false;
        if (end == std::string_view::npos)
            break;
        start = end + 1;
    }
    return true;
}

} // namespace orca
