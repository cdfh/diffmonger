// Checks the codecs of src/Formats.hpp (design.md §3): each record decodes
// to what was encoded; a record cut short, or with a byte left over, is
// refused (decodeExactly()); and the refusals each codec makes of its own
// (another export protocol, a node above the export's N, a backend version
// longer than an id may hold).
//
// The layout of each record is checked where design.md states it as an
// argument depends on it: the breadcrumb's 32 bytes, untrusted_begin first,
// little-endian (§3.4; reproducing.md's helper edits those bytes), and the
// export header's identifier first, so that another version is refused
// before anything else is read (§8.5). Otherwise the codec is the
// definition, and nothing here guards against an accidental change of it.
//
// Shown to fail: with the identifier's check
// removed from Codec<ExportHeader>, "export header: another protocol" fails;
// with the node > N check removed, "export header: node above N" fails; with
// Breadcrumb's two fields swapped in its codec, "breadcrumb: layout" fails.
// The stream's messages (design.md §9.6), with the identity's order check
// removed, "identity: out of order" and "identity: repeated" fail; with the
// fingerprint's canonical check removed, "identity: last 3 bits not clear"
// fails.
//
// Built by CMake as formats-test.

#include "Formats.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace diffmonger;
using namespace diffmonger::serialisation;
using namespace std::chrono_literals;

namespace {

int failures = 0;

void check(bool const ok, std::string const &what)
{
    if (!ok)
    {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++failures;
    }
}

template <typename T>
bool refused(std::vector<std::byte> const &bytes)
{
    try
    {
        (void) decodeExactly<T>(bytes);
    } catch (std::runtime_error const &)
    {
        return true;
    }
    return false;
}

// The value decodes from its encoding; every proper prefix of it, and it
// with a byte appended, is refused.
template <typename T>
void round_trip(T const &value, std::string const &what)
{
    auto const bytes = encode(value);
    check(decodeExactly<T>(bytes) == value, what + ": round trip");

    for (size_t n = 0; n != bytes.size(); ++n)
        check(refused<T>({bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(n)}),
              what + ": cut short at " + std::to_string(n));

    auto longer = bytes;
    longer.push_back(std::byte{0});
    check(refused<T>(longer), what + ": a byte left over");
}

std::vector<std::byte> bytes_of(std::string const &s)
{
    auto const b = std::as_bytes(std::span(s));
    return {b.begin(), b.end()};
}

}

int main()
{
    timestamp_t const t{1'764'460'800'123'456'789ns};

    {
        NodeEntry x{
            .node = Node{42},
            .timestamp = t,
            .snapshotId = {bytes_of("snapshot")},
            .backendVersion = bytes_of("a version and its tag"),
            .sealedSessionKey = NodeEntry::SealedSessionKey{},
            .checksum = {},
            .parentIdChecksum = NodeEntry::IdChecksum{}};
        x.checksum[0] = std::byte{1};
        x.checksum[31] = std::byte{2};
        round_trip(x, "id");
        x.sealedSessionKey->back() = std::byte{9};
        round_trip(x, "id");
        auto const bytes = encode(x);
        // node, timestamp, snapshot id ("snapshot"), backend version
        auto const session_key_at = [&] { return 8 + 8 + 4 + 8 + 4 + x.backendVersion.size(); };
        auto at = session_key_at();
        check(bytes[at] == std::byte{1} && bytes.size() == at + 1 + 1120 + 32 + 1 + 16,
              "id: optional(bytes[1120]) present");
        auto two = bytes;
        two[at] = std::byte{2};
        check(refused<NodeEntry>(two), "id: optional's first byte 2");

        // The backend's version (design.md §3.2): at most 64 KiB of text,
        // and with a session key its 16-byte tag, never less.
        constexpr size_t max = NodeEntry::maxBackendVersionSize, tag = 16;
        static_assert(max == 65536 && NodeEntry::backendVersionTagSize == tag);
        auto const with_version = [&] (size_t const n)
        {
            x.backendVersion.assign(n, std::byte{'v'});
            return encode(x);
        };
        check(refused<NodeEntry>(with_version(tag - 1)), "id: an encrypted version without its tag");
        check(!refused<NodeEntry>(with_version(tag)), "id: an encrypted empty version");
        check(!refused<NodeEntry>(with_version(max + tag)), "id: the longest encrypted version");
        check(refused<NodeEntry>(with_version(max + tag + 1)), "id: an encrypted version too long");
        x.sealedSessionKey.reset();
        check(!refused<NodeEntry>(with_version(0)), "id: an empty version");
        check(!refused<NodeEntry>(with_version(max)), "id: the longest version");
        check(refused<NodeEntry>(with_version(max + 1)), "id: a version too long");
        x.backendVersion = bytes_of("a version");
        round_trip(x, "id without encryption");

        // The parent's checksum, last, exactly when there is a parent.
        x.parentIdChecksum->back() = std::byte{7};
        check(encode(x).back() == std::byte{7}, "id: the parent's checksum is last");
        x.parentIdChecksum.reset();
        check(refused<NodeEntry>(encode(x)), "id: a node other than 0 with no parent's checksum");
        x.node = Node{0};
        round_trip(x, "id of node 0");
        x.parentIdChecksum.emplace();
        check(refused<NodeEntry>(encode(x)), "id: node 0 with a parent's checksum");
        at = session_key_at();
        check(encode(x).size() == at + 1 + 32 + 1 + 16 && encode(x)[at] == std::byte{0},
              "id: optional(bytes[1120]) absent");
    }

    round_trip(InitArgs{Uuid::random(), Uuid::random(), {"encryption=false", "raw=true", ""}},
               "initargs");
    round_trip(MirrorConfig{Uuid::random(), {"min-duration-between-snapshots=1h", ""}},
               "mirror-config");
    round_trip(RepositoryVersion{protocolVersion, Uuid::random()}, "diffmonger-version");
    check(encode(RepositoryVersion{protocolVersion, Uuid::random()}).size()
          == RepositoryVersion::size, "diffmonger-version: 32 bytes");

    {
        Uuid::array_type tag{};
        tag[0] = std::byte{7};
        tag[15] = std::byte{9};
        TaggedBreadcrumb const b{{Node{0x0102030405060708}, timestamp_t{-2ns}}, Uuid{tag}};
        round_trip(b, "breadcrumb");
        auto const bytes = encode(b);
        check(bytes.size() == TaggedBreadcrumb::encodedSize && bytes.size() == 32,
              "breadcrumb: 32 bytes");
        check(bytes[0] == std::byte{8} && bytes[7] == std::byte{1}
              && bytes[8] == std::byte{0xfe} && bytes[15] == std::byte{0xff}
              && bytes[16] == std::byte{7} && bytes[31] == std::byte{9},
              "breadcrumb: layout");
        check(decodeExactly<TaggedBreadcrumb>(encode(TaggedBreadcrumb{{Node{0}, t}, Uuid{tag}}))
                  .breadcrumb.untrusted_begin
              == Node{0}, "breadcrumb: untrusted_begin 0 decodes");
    }

    round_trip(IncompleteRepository{Node{50}, "tank/new"}, "incomplete-repository");

    {
        auto const driver = Uuid::random();
        ExportHeader const h{driver, Node{50}, Node{48}, t, {bytes_of("snapshot")}};
        round_trip(h, "export header");
        round_trip(ExportHeader{driver, Node{0}, Node{0}, t, {}}, "export header at 0");

        auto bytes = encode(h);
        check(Uuid::deserialise(std::span<std::byte const, 16>(bytes.data(), 16))
              == ExportHeader::protocol, "export header: identifier first");
        bytes[15] ^= std::byte{1};
        check(refused<ExportHeader>(bytes), "export header: another protocol");

        check(refused<ExportHeader>(encode(ExportHeader{driver, Node{3}, Node{4}, t, {}})),
              "export header: node above N");
    }

    // The stream between send and receive (design.md §9.6).
    check(std::ranges::equal(protocolVersion.serialised(),
                             std::vector<std::byte>{
                                 std::byte{0x7f}, std::byte{0x32}, std::byte{0x21},
                                 std::byte{0x53}, std::byte{0x35}, std::byte{0x9e},
                                 std::byte{0x40}, std::byte{0xe3}, std::byte{0xa9},
                                 std::byte{0x73}, std::byte{0x42}, std::byte{0x4d},
                                 std::byte{0x52}, std::byte{0x19}, std::byte{0x7d},
                                 std::byte{0x12}}),
          "protocol version: 7f322153-359e-40e3-a973-424d52197d12");
    {
        auto const u = Uuid::random();
        round_trip(MirrorReport{u, Node{7}}, "report");
        round_trip(MirrorReport{}, "report, empty");
        check(encode(MirrorReport{}) == std::vector<std::byte>{std::byte{0}, std::byte{0}},
              "report: two absent optionals");
        auto const bytes = encode(MirrorReport{std::nullopt, Node{0x0102}});
        check(bytes.size() == 1 + 1 + 8 && bytes[1] == std::byte{1} && bytes[2] == std::byte{2}
              && bytes[3] == std::byte{1}, "report: optional(u64) G");
    }
    {
        Fingerprint a{}, b{};
        a.bytes[0] = std::byte{1};
        b.bytes[0] = std::byte{2};
        SenderIdentity x{Uuid::random(), bytes_of("initargs"), bytes_of("public"),
                         {{a, bytes_of("slot")}, {b, bytes_of("tombstone")}},
                         NodeVersion{Node{9}, {std::byte{3}}}};
        round_trip(x, "identity");
        x.publicKeys.reset();
        x.keyEntries.clear();
        x.newest.reset();
        round_trip(x, "identity, no keys and no node");

        auto const entry = encode(SentKeyEntry{a, bytes_of("x")});
        check(entry.size() == 6 + 4 + 1 && entry[0] == std::byte{1},
              "key entry: bytes[6], then bytes");

        auto with = [&] (std::vector<SentKeyEntry> entries)
        {
            return encode(SenderIdentity{Uuid::random(), {}, {}, std::move(entries), {}});
        };
        check(refused<SenderIdentity>(with({{b, {}}, {a, {}}})), "identity: out of order");
        check(refused<SenderIdentity>(with({{a, {}}, {a, {}}})), "identity: repeated");
        Fingerprint odd = a;
        odd.bytes[5] = std::byte{1};
        check(refused<SenderIdentity>(with({{odd, {}}})), "identity: last 3 bits not clear");
    }
    {
        round_trip(std::optional<SentNode>{SentNode{bytes_of("id"), 12345}}, "node");
        round_trip(std::optional<SentNode>{}, "end marker");
        check(encode(std::optional<SentNode>{}) == std::vector<std::byte>{std::byte{0}},
              "end marker: one byte 0");
    }

    if (failures)
    {
        std::fprintf(stderr, "%d failure(s)\n", failures);
        return EXIT_FAILURE;
    }
    std::puts("PASS");
}
