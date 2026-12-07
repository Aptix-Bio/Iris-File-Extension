/**
 * @file ife_v11_fixture.cpp
 * @brief Loads the 1.1 witness.
 *
 * The bytes are written by tests/ife_corpus_writer_11.cpp, hosted on
 * examples.iris.aptix.bio, pinned by digest in tests/corpus/manifest.json and
 * fetched into .deps/corpus/ at configure time — the same delivery as the
 * 1.0 snapshot. The loader is plain data movement; it knows nothing of
 * either the generated or the retired layer.
 */
#include "ife_v11_fixture.hpp"
#include "ife_corpus_path.hpp"   // ife_read_file

#include <vector>

namespace v11_fixture {

std::vector<unsigned char> load_snapshot(const std::string& __path, Expected& __expected) {
    __expected = expectations();
    std::vector<unsigned char> bytes = ife_read_file(__path);   // empty: it has said why
    if (!bytes.empty()) __expected.file_size = bytes.size();
    return bytes;
}

}  // namespace v11_fixture
