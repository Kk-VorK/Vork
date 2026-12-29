#include "runner.hpp"

#include "vork/core/memguard.hpp"
#include "vork/core/vor.hpp"
#include "vork/math/space.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

using namespace vork;

VORK_TEST("vor/seal_roundtrip_and_telemetry") {
    const std::vector<uint8_t> original{1, 2, 3, 4, 5};
    VorData<std::vector<uint8_t>> vor;

    CHECK(vor.currentNode() == BipyramidNode::Constructor);
    CHECK(!vor.isValid());
    CHECK(vor.bytesInRAM() == 0);

    REQUIRE(vor.setter(original));
    CHECK(vor.isValid());
    CHECK(vor.currentNode() == BipyramidNode::Customs);
    CHECK(vor.bytesInRAM() == original.size());

    std::vector<uint8_t> output;
    REQUIRE(vor.getter(output));
    CHECK(output == original);
    CHECK(vor.currentNode() == BipyramidNode::Getter);
    CHECK(vor.exportBinary() == original);

    const auto& tel = vor.boardTelemetry();
    CHECK(tel[4] >= 1); // Center cell (1,1): Core
    CHECK(tel[static_cast<std::size_t>(InputPort::Digitizer)] >= 1);
    CHECK(tel[static_cast<std::size_t>(OutputPort::Viewer)] >= 1);
    CHECK(tel[static_cast<std::size_t>(OutputPort::PythonOut)] >= 1);
}

VORK_TEST("vor/fnv1a_integrity") {
    const std::vector<uint8_t> empty{};
    const std::vector<uint8_t> a{'a'};
    const std::vector<uint8_t> foobar{'f', 'o', 'o', 'b', 'a', 'r'};
    const std::vector<uint8_t> five{1, 2, 3, 4, 5};

    // Known 64-bit FNV-1a vectors
    CHECK(security::computeIntegrity(empty) == 0xcbf29ce484222325ULL);
    CHECK(security::computeIntegrity(a) == 0xaf63dc4c8601ec8cULL);
    CHECK(security::computeIntegrity(foobar) == 0x85944171f73967e8ULL);
    CHECK(security::computeIntegrity(five) == 0xf66dcbf4f6b7d88ULL);

    auto mutated = foobar;
    mutated[0] = 'X';
    CHECK(security::computeIntegrity(mutated) != security::computeIntegrity(foobar));

    // Payload integrity is preserved through Customs -> Getter
    VorData<std::vector<uint8_t>> vor(five);
    REQUIRE(vor.isValid());
    std::vector<uint8_t> output;
    REQUIRE(vor.getter(output));
    CHECK(security::computeIntegrity(output) == security::computeIntegrity(five));
}

VORK_TEST("vor/rejection_nulling_and_movement") {
    VorData<std::vector<uint8_t>> vor;
    CHECK(!vor.setter({})); // Customs rejects empty payload
    CHECK(!vor.isValid());
    CHECK(vor.currentNode() == BipyramidNode::Nuller);

    REQUIRE(vor.setter(std::vector<uint8_t>{9, 8, 7}));
    CHECK(vor.isValid());

    VorData<std::vector<uint8_t>> destination(std::move(vor));
    CHECK(destination.isValid());
    CHECK(!vor.isValid());
    CHECK(vor.bytesInRAM() == 0);

    std::vector<uint8_t> output;
    REQUIRE(destination.getter(output));
    CHECK(output == (std::vector<uint8_t>{9, 8, 7}));

    destination.clearCore();
    CHECK(!destination.isValid());
    CHECK(destination.bytesInRAM() == 0);
    CHECK(destination.currentNode() == BipyramidNode::Nuller);

    destination.safeDestructor();
    CHECK(destination.currentNode() == BipyramidNode::Destructor);
    for (uint64_t counter : destination.boardTelemetry()) {
        CHECK(counter == 0);
    }
}

VORK_TEST("vor/typed_traits_and_ports") {
    VorData<std::string> text;
    REQUIRE(text.ingestBinary({'v', 'o', 'r', 'k'}, InputPort::PythonIn));
    std::string output;
    REQUIRE(text.getter(output, OutputPort::PythonOut));
    CHECK(output == "vork");
    CHECK(text.boardTelemetry()[static_cast<std::size_t>(InputPort::PythonIn)] == 1);
    CHECK(text.boardTelemetry()[static_cast<std::size_t>(OutputPort::PythonOut)] == 1);

    VorData<R3> vector3d;
    REQUIRE(vector3d.setter(R3{1.5, -2.0, 9.81}));
    R3 recovered;
    REQUIRE(vector3d.getter(recovered));
    CHECK(recovered.x().approxEqual(1.5));
    CHECK(recovered.y().approxEqual(-2.0));
    CHECK(recovered.z().approxEqual(9.81));

    const auto tel = security::getMemoryTelemetry();
    CHECK(tel.page_size_bytes > 0);
    CHECK(tel.posix_support_active);
}

VORK_TEST("vor/ingest_binary_span_and_compatibility") {
    const std::array<uint8_t, 4> raw{'k', 'l', 'i', 'b'};

    VorData<std::vector<uint8_t>> from_span;
    REQUIRE(from_span.ingestBinary(std::span<const uint8_t>(raw), InputPort::IngestBinary));
    CHECK(from_span.isValid());
    CHECK(from_span.boardTelemetry()[static_cast<std::size_t>(InputPort::IngestBinary)] == 1);
    std::vector<uint8_t> output;
    REQUIRE(from_span.getter(output));
    CHECK(output == std::vector<uint8_t>(raw.begin(), raw.end()));

    // Vector overload remains source-compatible and must replace the prior payload
    VorData<std::vector<uint8_t>> from_vector;
    REQUIRE(from_vector.ingestBinary(std::vector<uint8_t>{1, 2, 3}));
    REQUIRE(from_vector.ingestBinary(std::vector<uint8_t>{4, 5, 6, 7}));
    REQUIRE(from_vector.getter(output));
    CHECK(output == (std::vector<uint8_t>{4, 5, 6, 7}));

    // Empty span is rejected by Customs and nulls the core
    CHECK(!from_vector.ingestBinary(std::span<const uint8_t>{}));
    CHECK(!from_vector.isValid());
    CHECK(from_vector.currentNode() == BipyramidNode::Nuller);

    // Span checksum matches the vector overload
    CHECK(security::computeIntegrity(std::span<const uint8_t>(raw)) ==
          security::computeIntegrity(std::vector<uint8_t>(raw.begin(), raw.end())));
}
