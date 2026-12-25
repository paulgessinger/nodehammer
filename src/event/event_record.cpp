#include <nodehammer/event_record.hpp>

#include "diagnostic_codes.hpp"
#include "event_crc.hpp"
#include "event_data.hpp"
#include "event_identity.hpp"

#include <zstd.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <type_traits>

namespace nodehammer {
namespace {

using namespace detail;

constexpr auto maxPayload = maxEventRecordSize - eventRecordHeaderSize;
constexpr std::size_t sceneBudget = 256u << 20;
constexpr std::size_t maxDepth = 128;
constexpr std::string_view magic = "NHE1";

// These tag values are part of NHE1. Adding a new in-memory choice must
// trigger an explicit compatibility decision before it reaches the wire.
static_assert(std::is_same_v<decltype(EventValue::value),
                             std::variant<std::nullptr_t, bool, std::int64_t, std::uint64_t, double,
                                          std::string, EventValue::Array, EventValue::Object>>);
static_assert(std::is_same_v<decltype(EventHit::shape),
                             std::variant<std::monostate, Vec3, EventSegment, EventBox>>);
static_assert(
    std::is_same_v<decltype(EventTrack::reference),
                   std::variant<std::monostate, TrackParameters, PhoenixTrackParameters>>);
static_assert(std::is_same_v<decltype(EventTrackState::parameters),
                             std::variant<std::monostate, TrackParameters, HelixParameters>>);
static_assert(static_cast<int>(StateLocation::Unspecified) == 0 &&
              static_cast<int>(StateLocation::Perigee) == 1 &&
              static_cast<int>(StateLocation::InteractionPoint) == 2 &&
              static_cast<int>(StateLocation::FirstHit) == 3 &&
              static_cast<int>(StateLocation::LastHit) == 4 &&
              static_cast<int>(StateLocation::Calorimeter) == 5 &&
              static_cast<int>(StateLocation::Vertex) == 6);

[[noreturn]] void malformed(std::string_view message) {
    throw Error(codes::kFatalEventRecord, message, "NHE1");
}

[[noreturn]] void unsupported(std::string_view message) {
    throw Error(codes::kFatalEventRecordVersion, message, "NHE1");
}

template <class T> void littleEndian(T &bytes) {
    static_assert(std::endian::native == std::endian::little ||
                  std::endian::native == std::endian::big);
    if constexpr (std::endian::native == std::endian::big) {
        std::reverse(bytes.begin(), bytes.end());
    }
}

class Writer {
  public:
    std::vector<std::byte> bytes;

    void append(std::span<const std::byte> data) {
        if (data.size() > maxEventRecordSize - bytes.size()) {
            malformed("Event record exceeds the size limit");
        }
        bytes.insert(bytes.end(), data.begin(), data.end());
    }

    template <class T> void scalar(T value) {
        auto raw = std::bit_cast<std::array<std::byte, sizeof(T)>>(value);
        littleEndian(raw);
        append(raw);
    }
};

class Reader {
  public:
    std::span<const std::byte> bytes;

    std::span<const std::byte> take(std::size_t n) {
        if (n > bytes.size()) {
            malformed("Truncated event record");
        }
        const auto data = bytes.first(n);
        bytes = bytes.subspan(n);
        return data;
    }

    template <class T> void scalar(T &value) {
        std::array<std::byte, sizeof(T)> raw;
        std::memcpy(raw.data(), take(raw.size()).data(), raw.size());
        littleEndian(raw);
        value = std::bit_cast<T>(raw);
    }
};

struct Header {
    std::uint8_t codec{};
    std::uint64_t stored{}, decoded{};
    std::uint32_t crc{};
};

Header parseHeader(std::span<const std::byte> bytes) {
    Reader reader{bytes};
    const auto tag = reader.take(magic.size());
    if (std::memcmp(tag.data(), magic.data(), magic.size()) != 0) {
        if (std::memcmp(tag.data(), "NHE", 3) == 0) {
            unsupported("Unsupported event record version");
        }
        malformed("Missing event record signature");
    }
    Header h;
    reader.scalar(h.codec);
    if (h.codec > 1 ||
        !std::ranges::all_of(reader.take(3), [](std::byte b) { return b == std::byte{}; })) {
        unsupported("Unsupported event record encoding or flags");
    }
    reader.scalar(h.stored);
    reader.scalar(h.decoded);
    reader.scalar(h.crc);
    if (!h.stored || !h.decoded || h.stored > maxPayload || h.decoded > maxPayload ||
        (h.codec == 0 && h.stored != h.decoded)) {
        malformed("Invalid event record lengths");
    }
    return h;
}

template <class T, template <class...> class Family> constexpr bool instanceOf = false;
template <template <class...> class Family, class... Args>
constexpr bool instanceOf<Family<Args...>, Family> = true;

// NHE1 charges the same number of bytes on wasm32, LP64 and Windows.
// Include margin for container layout and temporary collection indexes.
template <class T> constexpr std::size_t rowCost() {
    if constexpr (std::is_same_v<T, char>) {
        return 1;
    } else if constexpr (std::is_same_v<T, std::size_t> || std::is_same_v<T, EventObjectId>) {
        return 8;
    } else if constexpr (std::is_same_v<T, std::optional<double>>) {
        return 16;
    } else if constexpr (std::is_same_v<T, Vec3>) {
        return 24;
    } else if constexpr (std::is_same_v<T, EventValue> || instanceOf<T, EventRef> ||
                         std::is_same_v<T, EventMissingEnergy>) {
        return 64;
    } else if constexpr (instanceOf<T, EventCollection> || instanceOf<T, std::pair> ||
                         std::is_same_v<T, EventVertex::TrackGroup>) {
        return 96;
    } else if constexpr (std::is_same_v<T, EventCaloDeposit> || std::is_same_v<T, EventHit> ||
                         std::is_same_v<T, EventTrackState>) {
        return 352;
    } else {
        return 512;
    }
}

constexpr std::size_t eventCost = 1024;
static_assert(sizeof(EventData) <= eventCost);

// Keep the field order in one place. Reading allocates only after checking
// sizes against both the remaining bytes and the expanded scene budget.
// No C++ object layout or host-sized integer is copied into the record.
template <class IO> class Payload {
    static constexpr bool reading = std::is_same_v<IO, Reader>;
    template <class T> using Field = std::conditional_t<reading, T, const T>;
    IO &io_;
    std::size_t remaining_;
    std::size_t depth_{};

    template <class Container> void count(Container &items, std::size_t minWidth = 1) {
        if (items.size() > std::numeric_limits<std::uint32_t>::max()) {
            malformed("Event array too large");
        }
        auto n = static_cast<std::uint32_t>(items.size());
        io_.scalar(n);
        using Row = typename Container::value_type;
        constexpr auto width = rowCost<Row>();
        static_assert(sizeof(Row) <= width);
        if (n > remaining_ / width || n > items.max_size()) {
            malformed("Event exceeds the scene allocation limit");
        }
        remaining_ -= n * width;
        if constexpr (reading) {
            if (n > io_.bytes.size() / minWidth) {
                malformed("Invalid event array length");
            }
            items.resize(n);
        }
    }

    void index(Field<std::size_t> &row) {
        auto value = static_cast<std::uint64_t>(row);
        io_.scalar(value);
        if constexpr (reading) {
            if (value > std::numeric_limits<std::size_t>::max()) {
                malformed("Event row index exceeds the platform limit");
            }
            row = static_cast<std::size_t>(value);
        }
    }

    template <class Variant, std::size_t... I>
    void select(Variant &value, std::uint8_t tag, std::index_sequence<I...>) {
        if (!((tag == I && (value.template emplace<I>(), true)) || ...)) {
            malformed("Invalid event variant");
        }
    }

    template <class T> void item(T &value) {
        using V = std::remove_const_t<T>;
        if constexpr (std::is_same_v<V, std::nullptr_t> || std::is_same_v<V, std::monostate>) {
            return;
        } else if constexpr (std::is_same_v<V, bool>) {
            auto tag = static_cast<std::uint8_t>(value);
            io_.scalar(tag);
            if (tag > 1) {
                malformed("Invalid event flag");
            }
            if constexpr (reading) {
                value = tag != 0;
            }
        } else if constexpr (std::is_same_v<V, double>) {
            static_assert(sizeof(double) == 8 && std::numeric_limits<double>::is_iec559);
            io_.scalar(value);
            // Metadata doubles keep their original bit patterns.
            if (!depth_ && !std::isfinite(value)) {
                malformed("Non-finite measurement");
            }
        } else if constexpr (std::is_integral_v<V>) {
            io_.scalar(value);
        } else if constexpr (std::is_same_v<V, std::string>) {
            count(value);
            if constexpr (reading) {
                if (!value.empty()) {
                    std::memcpy(value.data(), io_.take(value.size()).data(), value.size());
                }
            } else {
                io_.append(std::as_bytes(std::span{value}));
            }
        } else if constexpr (instanceOf<V, std::optional>) {
            bool present = value.has_value();
            item(present);
            if (present) {
                if constexpr (reading) {
                    value.emplace();
                }
                item(*value);
            }
        } else if constexpr (instanceOf<V, std::variant>) {
            auto tag = static_cast<std::uint8_t>(value.index());
            io_.scalar(tag);
            if constexpr (reading) {
                select(value, tag, std::make_index_sequence<std::variant_size_v<V>>{});
            }
            std::visit([&](auto &v) { item(v); }, value);
        } else if constexpr (std::is_same_v<V, std::vector<EventCaloDeposit>>) {
            cells(value);
        } else if constexpr (instanceOf<V, std::vector>) {
            // Validate a lower bound before expanding a row count. The two
            // shortest sequences are attributes (4-byte key length + tag)
            // and arbitrary metadata values or optional weights (one tag).
            // All other row types in this schema use at least eight bytes.
            using Row = typename V::value_type;
            constexpr auto minWidth =
                std::is_same_v<Row, EventValue> || instanceOf<Row, std::optional>
                    ? 1u
                    : (instanceOf<Row, std::pair> ? 5u : 8u);
            count(value, minWidth);
            for (auto &row : value) {
                item(row);
            }
        } else if constexpr (instanceOf<V, std::pair>) {
            fields(value.first, value.second);
        } else if constexpr (instanceOf<V, EventCollection>) {
            fields(value.name, value.rows);
        } else if constexpr (instanceOf<V, EventRef>) {
            item(value.collection);
            index(value.row);
            item(value.unresolvedCollectionId);
            if (value.unresolvedCollectionId && !value.collection.empty()) {
                malformed("Reference has both a collection name and an unresolved ID");
            }
        } else if constexpr (std::is_array_v<V> || requires {
                                 value.begin();
                                 value.end();
                             }) {
            for (auto &x : value) {
                item(x);
            }
        } else {
            visit(value);
        }
    }

    template <class... T> void fields(T &...values) { (item(values), ...); }

    void visit(Field<EventValue> &v) {
        if (++depth_ > maxDepth) {
            malformed("Event attribute nesting exceeds the limit");
        }
        item(v.value);
        --depth_;
    }

    void visit(Field<DetectorElementKey> &key) {
        fields(key.readout, key.id);
        if (key.readout.empty()) {
            malformed("A detector element needs a readout name");
        }
    }

    void visit(Field<EventSegment> &s) { fields(s.start, s.end); }
    void visit(Field<EventBox> &b) { fields(b.center, b.dimensions); }

    void visit(Field<EventHit> &h) {
        fields(h.shape, h.channelId, h.element, h.sourceId, h.time, h.energyDeposit, h.particle,
               h.circular, h.attributes);
        if ((!h.element && std::holds_alternative<std::monostate>(h.shape)) ||
            (h.circular && !std::holds_alternative<Vec3>(h.shape))) {
            malformed("Invalid hit shape");
        }
    }

    void visit(Field<TrackParameters> &p) {
        fields(p.position, p.momentum, p.direction, p.time);
        if (p.direction) {
            const auto &[x, y, z] = *p.direction;
            if (p.momentum || std::abs(std::hypot(x, y, z) - 1.) > 1e-12) {
                malformed("Expected a unit track direction without momentum");
            }
        }
    }

    void visit(Field<HelixParameters> &p) {
        fields(p.location, p.referencePoint, p.d0, p.z0, p.phi, p.omega, p.tanLambda, p.time);
    }

    void visit(Field<EventTrackState> &s) {
        fields(s.parameters, s.flags.measurement, s.flags.outlier, s.flags.hole, s.flags.material);
        auto location = static_cast<std::uint8_t>(s.location);
        io_.scalar(location);
        if constexpr (reading) {
            s.location = static_cast<StateLocation>(location);
        }
        if (s.location < StateLocation::Unspecified || s.location > StateLocation::Vertex) {
            malformed("Unknown track state location");
        }
        fields(s.hit, s.element, s.attributes);
        if (s.flags.hole && (s.hit || s.flags.measurement || s.flags.outlier)) {
            malformed("Invalid track hole");
        }
    }

    void visit(Field<PhoenixTrackParameters> &p) { fields(p.d0, p.z0, p.phi, p.theta, p.qOverP); }

    void visit(Field<EventTrack> &t) {
        fields(t.charge, t.chi2, t.ndof, t.momentum, t.pt, t.d0, t.z0, t.dca, t.attributes,
               t.trajectory, t.reference, t.states, t.hits, t.segments);
    }

    void visit(Field<EventVertex::TrackGroup> &group) {
        item(group.collection);
        count(group.rows, 8);
        for (auto &row : group.rows) {
            index(row);
        }
    }

    void visit(Field<EventVertex> &v) {
        fields(v.position, v.attributes, v.tracks, v.particles, v.associatedParticle);
    }

    static void validate(const EventDirection &d) {
        if (d.phi.has_value() != (d.eta || d.theta)) {
            malformed("Invalid event direction");
        }
    }

    void visit(Field<EventDirection> &d) {
        fields(d.phi, d.eta, d.theta);
        validate(d);
    }

    void visit(Field<CaloDisplay> &v) { fields(v.radius, v.z, v.side, v.length); }

    void visit(Field<EventCaloContribution> &v) {
        fields(v.energy, v.time, v.stepLength, v.stepPosition, v.pdg, v.attributes, v.particle);
    }

    // A dense AllCalo collection needs exactly three contiguous double
    // columns. Additional per-cell fields use omitted, dense or sparse
    // columns. Sparse values are preceded by a bitmap per block of eight.
    template <class Access> void column(Field<std::vector<EventCaloDeposit>> &rows, Access access) {
        using Entry = std::remove_cvref_t<decltype(access(rows.front()))>;
        constexpr bool optional = instanceOf<Entry, std::optional>;
        const auto present = [&](const auto &row) {
            if constexpr (optional) {
                return access(row).has_value();
            } else {
                return !access(row).empty();
            }
        };
        std::uint8_t mode{};
        if constexpr (!reading) {
            if (std::ranges::any_of(rows, present)) {
                mode = std::ranges::all_of(rows, present) ? 1 : 2;
            }
        }
        io_.scalar(mode);
        if (mode == 0) {
            return;
        }
        if (mode > 2) {
            malformed("Invalid calorimeter column");
        }
        for (std::size_t i = 0; i < rows.size(); i += 8) {
            const auto n = std::min<std::size_t>(8, rows.size() - i);
            std::uint8_t mask{0xff};
            if (mode == 2) {
                if constexpr (!reading) {
                    mask = 0;
                    for (std::size_t j = 0; j < n; ++j) {
                        if (present(rows[i + j])) {
                            mask |= static_cast<std::uint8_t>(1u << j);
                        }
                    }
                }
                io_.scalar(mask);
                if (mask >> n) {
                    malformed("Invalid calorimeter column bitmap");
                }
            }
            for (std::size_t j = 0; j < n; ++j) {
                if ((mask & (1u << j)) == 0) {
                    continue;
                }
                auto &entry = access(rows[i + j]);
                if constexpr (optional) {
                    if constexpr (reading) {
                        entry.emplace();
                    }
                    item(*entry);
                } else {
                    item(entry);
                }
            }
        }
    }

    void cells(Field<std::vector<EventCaloDeposit>> &rows) {
        count(rows, sizeof(double));
        for (auto &row : rows) {
            item(row.energy);
        }
        column(rows, [](auto &r) -> auto & { return r.direction.eta; });
        column(rows, [](auto &r) -> auto & { return r.direction.phi; });
        column(rows, [](auto &r) -> auto & { return r.direction.theta; });
        column(rows, [](auto &r) -> auto & { return r.display.radius; });
        column(rows, [](auto &r) -> auto & { return r.display.z; });
        column(rows, [](auto &r) -> auto & { return r.display.side; });
        column(rows, [](auto &r) -> auto & { return r.display.length; });
        column(rows, [](auto &r) -> auto & { return r.cellId; });
        column(rows, [](auto &r) -> auto & { return r.position; });
        column(rows, [](auto &r) -> auto & { return r.time; });
        column(rows, [](auto &r) -> auto & { return r.element; });
        column(rows, [](auto &r) -> auto & { return r.attributes; });
        column(rows, [](auto &r) -> auto & { return r.contributions; });
        for (const auto &row : rows) {
            validate(row.direction);
            if (!row.position && !row.cellId && !row.direction.phi && !row.element) {
                malformed("Missing calorimeter cell location");
            }
        }
    }

    void visit(Field<EventCaloCluster> &c) {
        fields(c.energy, c.direction, c.display, c.cellId, c.position, c.time, c.intrinsicTheta,
               c.intrinsicPhi, c.attributes, c.hits, c.weights, c.clusters);
        if (!c.weights.empty() && (!c.hits || c.weights.size() != c.hits->size())) {
            malformed("Mismatched calorimeter cluster weights");
        }
    }

    void visit(Field<EventCaloPlane> &p) {
        fields(p.name, p.normal, p.distance, p.attributes, p.cells);
        if (p.normal == Vec3{}) {
            malformed("Invalid calorimeter plane normal");
        }
    }

    void visit(Field<EventPlanarCell> &c) {
        fields(c.position, c.cellSize, c.energy, c.cellId, c.attributes);
    }

    void visit(Field<EventIrregularCell> &c) {
        fields(c.corners, c.energy, c.cellId, c.attributes);
    }

    void visit(Field<EventJet> &j) {
        fields(j.direction, j.energy, j.et, j.pt, j.originX, j.originY, j.originZ, j.attributes);
        if (!j.direction.phi) {
            malformed("Missing jet direction");
        }
    }

    void visit(Field<EventMissingEnergy> &m) { fields(m.etx, m.ety, m.attributes); }

    void visit(Field<EventParticle> &p) {
        fields(p.energy, p.eta, p.phi, p.pt, p.attributes, p.tracks, p.clusters);
    }

    void visit(Field<EventReconstructedParticle> &p) {
        fields(p.pdg, p.mass, p.charge, p.energy, p.momentum, p.referencePoint, p.attributes,
               p.tracks, p.clusters, p.startVertex, p.decayVertex, p.particles);
    }

    void visit(Field<EventMCParticle> &p) {
        fields(p.pdg, p.mass, p.charge, p.time, p.momentum, p.vertex, p.endpoint, p.attributes,
               p.parents, p.daughters);
    }

    void visit(Field<EventObjectId> &id) {
        fields(id.collectionId, id.index);
        if (id.index < -2) {
            malformed("Invalid source subset index");
        }
    }

    void visit(Field<EventSourceCollection> &c) {
        fields(c.name, c.type, c.id, c.schemaVersion, c.subset, c.untypedRows, c.attributes);
        if (c.type.empty() || (c.untypedRows && c.subset)) {
            malformed("Invalid source collection");
        }
    }

    template <class Group> void collections(Group &group) {
        item(group);
        std::vector<std::string_view> names;
        names.reserve(group.size());
        for (const auto &c : group) {
            names.push_back(c.name);
        }
        std::ranges::sort(names);
        if (std::adjacent_find(names.begin(), names.end()) != names.end()) {
            malformed("Duplicate event collection name");
        }
    }

  public:
    explicit Payload(IO &io, std::size_t budget = sceneBudget)
        : io_(io), remaining_(std::min(budget, sceneBudget)) {
        if (remaining_ < eventCost) {
            malformed("Event exceeds the scene allocation limit");
        }
        remaining_ -= eventCost;
    }

    [[nodiscard]] std::size_t remaining() const { return remaining_; }

    void event(Field<EventData> &v) {
        fields(v.key, v.runNumber, v.eventNumber);
        if (v.key.empty() || !validEventIdentity(v.key) ||
            (v.runNumber && !validEventIdentity(*v.runNumber)) ||
            (v.eventNumber && !validEventIdentity(*v.eventNumber))) {
            malformed("Invalid event identity");
        }
        fields(v.timeStamp, v.detectorRevision, v.headerAttributes, v.attributes);
        if (v.detectorRevision && v.detectorRevision->empty()) {
            malformed("Missing detector revision");
        }
        collections(v.sourceCollections);
        std::vector<std::uint32_t> ids;
        ids.reserve(v.sourceCollections.size());
        for (const auto &c : v.sourceCollections) {
            ids.push_back(c.id);
        }
        std::ranges::sort(ids);
        if (std::adjacent_find(ids.begin(), ids.end()) != ids.end()) {
            malformed("Duplicate source collection ID");
        }
        collections(v.hits);
        collections(v.tracks);
        collections(v.vertices);
        collections(v.caloClusters);
        collections(v.caloCells);
        collections(v.caloContributions);
        collections(v.planarCaloCells);
        collections(v.irregularCaloCells);
        collections(v.jets);
        collections(v.missingEnergy);
        collections(v.muons);
        collections(v.electrons);
        collections(v.photons);
        collections(v.reconstructedParticles);
        collections(v.mcParticles);
    }
};

} // namespace

std::size_t eventRecordSize(std::span<const std::byte> header) {
    return eventRecordHeaderSize + static_cast<std::size_t>(parseHeader(header).stored);
}

std::vector<std::byte> encodeEventRecord(const EventScene &scene, bool compress) {
    if (!scene.valid()) {
        throw Error(codes::kFatalEmptyEventScene, "Cannot encode an empty EventScene", "NHE1");
    }
    Writer payload;
    Payload{payload}.event(EventAccess::get(scene));
    auto &data = payload.bytes;
    if (data.size() > maxPayload) {
        malformed("Event payload exceeds the size limit");
    }
    const auto decoded = static_cast<std::uint64_t>(data.size());
    if (compress) {
        std::vector<std::byte> compressed(std::min(maxPayload, ZSTD_compressBound(data.size())));
        const auto n =
            ZSTD_compress(compressed.data(), compressed.size(), data.data(), data.size(), 3);
        if (ZSTD_isError(n)) {
            malformed("Cannot compress event record within the size limit");
        }
        compressed.resize(n);
        data = std::move(compressed);
    }
    Writer record;
    record.bytes.reserve(eventRecordHeaderSize + data.size());
    record.append(std::as_bytes(std::span{magic}));
    record.scalar(static_cast<std::uint32_t>(compress));
    record.scalar(static_cast<std::uint64_t>(data.size()));
    record.scalar(decoded);
    record.scalar(eventCrc32(data));
    record.append(data);
    return std::move(record.bytes);
}

EventScene detail::decodeBudgetedEvent(std::span<const std::byte> record, std::size_t &remaining) {
    const auto h = parseHeader(record);
    auto bytes = record.subspan(eventRecordHeaderSize);
    if (bytes.size() != h.stored || eventCrc32(bytes) != h.crc) {
        malformed("Event record length or checksum mismatch");
    }
    Reader reader{bytes};
    Payload payload{reader, remaining};
    std::vector<std::byte> decompressed;
    if (h.codec == 1) {
        if (ZSTD_getFrameContentSize(bytes.data(), bytes.size()) != h.decoded ||
            ZSTD_findFrameCompressedSize(bytes.data(), bytes.size()) != bytes.size()) {
            malformed("Expected a single zstd frame of the declared size");
        }
        decompressed.resize(static_cast<std::size_t>(h.decoded));
        const auto n =
            ZSTD_decompress(decompressed.data(), decompressed.size(), bytes.data(), bytes.size());
        if (ZSTD_isError(n) || n != decompressed.size()) {
            malformed("Cannot decompress event record");
        }
        reader.bytes = decompressed;
    }
    auto data = std::make_shared<EventData>();
    payload.event(*data);
    if (!reader.bytes.empty()) {
        malformed("Unexpected trailing event data");
    }
    remaining -= std::min(remaining, sceneBudget) - payload.remaining();
    return EventAccess::freeze(std::move(data));
}

EventScene decodeEventRecord(std::span<const std::byte> record) {
    auto remaining = sceneBudget;
    return detail::decodeBudgetedEvent(record, remaining);
}

} // namespace nodehammer
