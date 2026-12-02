/**
 * @file test_archive_safety.cpp
 * @brief Unit tests for the pure 3MF archive preflight helpers.
 *
 * The engine rejects unsafe archive paths and decompression bombs before
 * libslic3r reads the container (SliceEngine::validate_archive_safety). These
 * tests pin the pure predicates so a future simplification cannot silently
 * reopen the B5 zip-slip or S4 bomb paths.
 *
 * Tag: [unit][archive].
 */

#include <catch_amalgamated.hpp>

#include "ArchiveSafety.hpp"

TEST_CASE("Archive path safety accepts ordinary member paths", "[unit][archive]")
{
    using orca::is_safe_archive_path;
    CHECK(is_safe_archive_path("3D/3dmodel.model"));
    CHECK(is_safe_archive_path("Metadata/plate_1.png"));
    CHECK(is_safe_archive_path("Auxiliaries/模型/图片.png"));
    CHECK(is_safe_archive_path("a..b/c"));
    CHECK(is_safe_archive_path("./Metadata/x"));
}

TEST_CASE("Archive path safety rejects traversal and absolute paths", "[unit][archive]")
{
    using orca::is_safe_archive_path;
    CHECK_FALSE(is_safe_archive_path(""));
    CHECK_FALSE(is_safe_archive_path("../evil"));
    CHECK_FALSE(is_safe_archive_path("Auxiliaries/../../evil"));
    CHECK_FALSE(is_safe_archive_path("Auxiliaries/.."));
    CHECK_FALSE(is_safe_archive_path("Auxiliaries\\..\\..\\evil"));
    CHECK_FALSE(is_safe_archive_path("/etc/passwd"));
    CHECK_FALSE(is_safe_archive_path("\\evil"));
    CHECK_FALSE(is_safe_archive_path("C:/evil"));
    CHECK_FALSE(is_safe_archive_path(std::string_view("a\0../evil", 9)));
}

TEST_CASE("Archive decompression budget is enforced per member and in total", "[unit][archive]")
{
    using namespace orca;
    CHECK_FALSE(exceeds_archive_budget(0, 0));
    CHECK_FALSE(exceeds_archive_budget(kMaxArchiveMemberUncompressed, 0));
    CHECK(exceeds_archive_budget(kMaxArchiveMemberUncompressed + 1, 0));
    CHECK_FALSE(exceeds_archive_budget(1, kMaxArchiveTotalUncompressed - 1));
    CHECK(exceeds_archive_budget(2, kMaxArchiveTotalUncompressed - 1));
}
