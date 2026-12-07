#ifndef IFE_corpus_path_hpp
#define IFE_corpus_path_hpp

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <span>
#include <string>
#include <system_error>
#include <vector>

#include "IrisMemory.hpp"   // priv: Iris::Memory, how a test opens a file

// Bazel runs Windows tests in manifest-only mode (RUNFILES_MANIFEST_ONLY=1,
// see bazel's launcher.cc): there is NO runfiles tree, so cwd-relative paths
// fail there while working on POSIX. Resolve through the runfiles library
// instead — it reads the manifest on Windows and the tree on POSIX.
#ifdef IFE_BAZEL_RUNFILES
#include <memory>
#include "rules_cc/cc/runfiles/runfiles.h"
#endif

/// Resolve a test's corpus argument to a DIRECTORY, whichever form it came
/// in. CMake/CTest passes the corpus directory itself; Bazel passes the
/// manifest-style runfiles path of one corpus FILE (BUILD.bazel:
/// "_main/tests/corpus/v1_0_witness.test_slide"), which is resolved through
/// the runfiles library — required on Windows. The directory is the resolved
/// file's parent (both corpus files sit in the same runfiles directory). The
/// directory case is unchanged behaviour for CTest.
inline std::string ife_corpus_dir(const char* __arg) {
    std::string __p = __arg;
#ifdef IFE_BAZEL_RUNFILES
    // CreateForTest reads RUNFILES_MANIFEST_FILE / TEST_SRCDIR. Rlocation
    // returns empty for paths it does not know (e.g. CMake's absolute
    // directory argument, never reached in Bazel builds), in which case the
    // argument is used as-is.
    std::string error;
    const std::unique_ptr<rules_cc::cc::runfiles::Runfiles> rf(
        rules_cc::cc::runfiles::Runfiles::CreateForTest(&error));
    if (rf) {
        const std::string rloc = rf->Rlocation(__p);
        if (!rloc.empty()) __p = rloc;
    }
#endif
    const std::filesystem::path __path(__p);
    return std::filesystem::is_directory(__path) ? __path.string()
                                                 : __path.parent_path().string();
}

// ---------------------------------------------------------------------------
// Whole-file bytes — the ONE reader and the ONE writer every test and fixture
// writer shares.
//
// A test keeps at most a three-line wrapper, and only where it must charge a
// failure counter of its own. Files are opened through Iris::Memory, as
// create_parser opens a slide, so the library and its tests have one way into
// a file and take its length from the OS rather than from ftell's `long`,
// which is 32 bits on Windows.
// ---------------------------------------------------------------------------

/// Read a file whole into a mutable byte buffer: mapped read-only, copied out,
/// unmapped. On any failure — a missing or empty file, a failed map — prints
/// why to stderr and returns an EMPTY vector; a fixture is never legitimately
/// empty, so empty is the caller's failure signal. Never throws. (`Iris::BYTE`
/// is `std::uint8_t`, so the return type is the callers' `std::vector<BYTE>`.)
[[nodiscard]] inline std::vector<std::uint8_t> ife_read_file(const std::string& __path) {
    ::Iris::Memory __file;
    const ::Iris::Result __mapped = ::Iris::create_memory(
        ::Iris::MemoryCreateInfo{.filepath = __path, .read_only = true}, __file);
    if (__mapped.failed()) {
        std::fprintf(stderr, "FAIL: cannot map %s (%s)\n", __path.c_str(),
                     __mapped.message.c_str());
        return {};
    }
    // A read-only arena's capacity is the file's own size.
    return std::vector<std::uint8_t>(__file.base(), __file.base() + __file.capacity());
}

/// Write @p __bytes to @p __path, replacing any file there: mapped writable at
/// exactly their size, copied in, closed. Any file already at the path is
/// removed first, because a writable arena keeps existing content and only
/// grows the file, so a longer one would keep its tail. On any failure prints
/// why to stderr and returns false. Never throws.
[[nodiscard]] inline bool ife_write_file(const std::filesystem::path& __path,
                                         std::span<const std::uint8_t> __bytes) {
    std::error_code __removed;
    std::filesystem::remove(__path, __removed);   // false, no error, when absent
    if (__removed) {
        std::fprintf(stderr, "FAIL: cannot replace %s (%s)\n", __path.string().c_str(),
                     __removed.message().c_str());
        return false;
    }
    ::Iris::Memory __file;
    const ::Iris::Result __mapped = ::Iris::create_memory(
        ::Iris::MemoryCreateInfo{.capacity = __bytes.size(), .filepath = __path}, __file);
    if (__mapped.failed()) {
        std::fprintf(stderr, "FAIL: cannot map %s for writing (%s)\n", __path.string().c_str(),
                     __mapped.message.c_str());
        return false;
    }
    std::memcpy(__file.base(), __bytes.data(), __bytes.size());
    __file.close();   // Windows holds a mapped file open: release it for the next opener
    return true;
}

/// Read the corpus fixture @p __name from directory @p __dir. Same failure
/// contract as ife_read_file.
[[nodiscard]] inline std::vector<std::uint8_t> ife_load_fixture(const std::string& __dir,
                                                                const char* __name) {
    return ife_read_file(__dir + "/" + __name);
}

#endif  // IFE_corpus_path_hpp
