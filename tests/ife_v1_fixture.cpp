/**
 * @file ife_v1_fixture.cpp
 * @brief Loads the snapshot the SHIPPED encoder wrote.
 *
 * This file used to build its bytes with v1's STORE_* functions. Those bytes
 * are now permanent evidence: hosted on examples.iris.aptix.bio, pinned by
 * digest in tests/corpus/manifest.json, fetched into .deps/corpus/ at
 * configure time. The loader stays free of both layers'
 * types — nothing here includes IFE_Runtime or the retired hand-written
 * layer — so any test in any TU can consume the snapshot.
 */
#include "ife_v1_fixture.hpp"
#include "ife_corpus_path.hpp"   // ife_read_file

#include <vector>

namespace v1_fixture {

std::vector<unsigned char> load_snapshot(const std::string& __path, Expected& __expected) {
    __expected = expectations();
    std::vector<unsigned char> bytes = ife_read_file(__path);   // empty: it has said why
    if (!bytes.empty()) __expected.file_size = bytes.size();
    return bytes;
}

}  // namespace v1_fixture
