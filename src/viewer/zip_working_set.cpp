#include <viewer/zip_working_set.hpp>

#include <detail/file_io.hpp>

#include <miniz.h>

#include <algorithm>
#include <cstring>
#include <ctime>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nodehammer::viewer {

namespace {

/// The instant that lands on 1980-01-01T00:00:00 *local* time.
///
/// `serialize()` pins entry mtimes so that identical content serializes to
/// identical bytes, and 1980-01-01 is the earliest a DOS timestamp can hold. But
/// miniz converts the `time_t` it is given through `localtime`, so pinning the
/// obvious constant (315532800, midnight UTC) pins the *instant* and leaves the
/// stored DOS field varying by timezone -- the same content packed in Zurich and
/// in Tokyo produced different archives, which is exactly the property the
/// pinning exists to remove.
///
/// `mktime` is the inverse of that conversion: it reads a broken-down time as
/// local and returns the instant. Handing miniz *its* answer means the field
/// miniz writes is the same everywhere, which is the half that ends up in the
/// bytes.
MZ_TIME_T zipEpoch() {
    std::tm midnight1980{};
    midnight1980.tm_year = 80; // 1900-based
    midnight1980.tm_mon = 0;
    midnight1980.tm_mday = 1;
    midnight1980.tm_isdst = -1;
    return std::mktime(&midnight1980);
}

/// Normalise a directory prefix to the "" (root) or "dir/subdir/" form used to
/// match entry keys. Empty and "/" both mean root.
std::string dirBase(std::string_view prefix) {
    if (prefix.empty() || prefix == "/") {
        return {};
    }
    std::string base{prefix};
    if (base.back() != '/') {
        base.push_back('/');
    }
    return base;
}

} // namespace

struct ZipWorkingSet::Impl {
    /// Backing store for the reader: mz_zip_reader_init_mem does not copy, so
    /// these bytes must outlive `reader`.
    std::vector<std::byte> archive_bytes;
    mz_zip_archive reader{};
    bool reader_ok{false};

    struct OriginalEntry {
        mz_uint file_index{0};
        std::uint64_t size{0};
    };
    /// File entries present in the archive (directory records excluded), keyed
    /// by their forward-slash name, plus a stable file-index order for
    /// serialize() passthrough.
    std::unordered_map<std::string, OriginalEntry> originals;
    std::vector<std::string> original_order;

    /// Edit overlay.
    std::unordered_map<std::string, ByteBuffer> overrides;
    std::unordered_set<std::string> tombstones;
    /// Decompressed originals, cached on first read.
    std::unordered_map<std::string, ByteBuffer> decompressed;

    bool dirty{false};

    ~Impl() {
        if (reader_ok) {
            mz_zip_reader_end(&reader);
        }
    }
    Impl() = default;
    Impl(const Impl &) = delete;
    Impl &operator=(const Impl &) = delete;

    bool hasOriginal(const std::string &key) const {
        return originals.find(key) != originals.end();
    }
};

ZipWorkingSet::ZipWorkingSet(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
ZipWorkingSet::~ZipWorkingSet() = default;
ZipWorkingSet::ZipWorkingSet(ZipWorkingSet &&) noexcept = default;
ZipWorkingSet &ZipWorkingSet::operator=(ZipWorkingSet &&) noexcept = default;

ZipWorkingSet ZipWorkingSet::create() {
    // No backing archive: the reader stays uninitialised (reader_ok=false) and
    // the originals maps stay empty. read/contains/listAtPrefix/serialize only
    // touch the reader inside the (empty) original_order loops, so a from-scratch
    // set works entirely off its overrides.
    return ZipWorkingSet{std::make_unique<Impl>()};
}

ZipWorkingSet ZipWorkingSet::openFromBytes(std::span<const std::byte> bytes) {
    auto impl = std::make_unique<Impl>();
    impl->archive_bytes.assign(bytes.begin(), bytes.end());

    std::memset(&impl->reader, 0, sizeof(impl->reader));
    if (!mz_zip_reader_init_mem(&impl->reader, impl->archive_bytes.data(),
                                impl->archive_bytes.size(), 0)) {
        throw std::runtime_error("ZipWorkingSet: not a readable ZIP archive");
    }
    impl->reader_ok = true;

    const mz_uint count = mz_zip_reader_get_num_files(&impl->reader);
    impl->original_order.reserve(count);
    for (mz_uint i = 0; i < count; ++i) {
        if (mz_zip_reader_is_file_a_directory(&impl->reader, i)) {
            continue;
        }
        mz_zip_archive_file_stat stat;
        if (!mz_zip_reader_file_stat(&impl->reader, i, &stat)) {
            continue;
        }
        std::string name{stat.m_filename};
        // Guard against a corrupt archive listing the same name twice: keep the
        // first occurrence (that is what mz_zip_reader_locate_file would find).
        if (impl->originals.emplace(name, Impl::OriginalEntry{i, stat.m_uncomp_size}).second) {
            impl->original_order.push_back(std::move(name));
        }
    }

    return ZipWorkingSet{std::move(impl)};
}

ZipWorkingSet ZipWorkingSet::openFromFile(const std::filesystem::path &path) {
    // Throws std::runtime_error on open failure, matching file_io's contract.
    std::vector<std::byte> bytes = detail::file_io::readFile(path);
    return openFromBytes(bytes);
}

bool ZipWorkingSet::contains(std::string_view key) const { return entrySize(key).has_value(); }

std::optional<std::uint64_t> ZipWorkingSet::entrySize(std::string_view key) const {
    const std::string name{key};
    if (const auto entry = impl_->overrides.find(name); entry != impl_->overrides.end()) {
        return entry->second.size();
    }
    if (!impl_->tombstones.contains(name) && impl_->hasOriginal(name)) {
        return impl_->originals.at(name).size;
    }
    return std::nullopt;
}

std::optional<ByteBuffer> ZipWorkingSet::read(std::string_view key) {
    std::string k{key};

    if (auto it = impl_->overrides.find(k); it != impl_->overrides.end()) {
        return it->second;
    }
    if (impl_->tombstones.find(k) != impl_->tombstones.end()) {
        return std::nullopt;
    }
    if (auto it = impl_->decompressed.find(k); it != impl_->decompressed.end()) {
        return it->second;
    }

    auto it = impl_->originals.find(k);
    if (it == impl_->originals.end()) {
        return std::nullopt;
    }

    std::size_t out_size = 0;
    void *raw = mz_zip_reader_extract_to_heap(&impl_->reader, it->second.file_index, &out_size, 0);
    if (raw == nullptr) {
        // Decompression failure on a listed entry: surface as absent rather
        // than crashing; the caller reports Missing/Error at its layer.
        return std::nullopt;
    }
    std::vector<std::byte> bytes(out_size);
    if (out_size > 0) {
        std::memcpy(bytes.data(), raw, out_size);
    }
    mz_free(raw);

    ByteBuffer buf{std::move(bytes)};
    impl_->decompressed.emplace(std::move(k), buf);
    return buf;
}

void ZipWorkingSet::writeEntry(std::string_view key, std::vector<std::byte> bytes) {
    std::string k{key};
    impl_->tombstones.erase(k);
    impl_->overrides.insert_or_assign(k, ByteBuffer{std::move(bytes)});
    impl_->dirty = true;
}

void ZipWorkingSet::removeEntry(std::string_view key) {
    std::string k{key};
    const bool had_override = impl_->overrides.erase(k) > 0;
    if (impl_->hasOriginal(k)) {
        impl_->tombstones.insert(k);
        impl_->dirty = true;
    } else if (had_override) {
        impl_->dirty = true;
    }
}

std::vector<std::string> ZipWorkingSet::fileKeys() const {
    std::vector<std::string> keys;
    for (const auto &key : impl_->original_order) {
        if (!impl_->tombstones.contains(key) && !impl_->overrides.contains(key)) {
            keys.push_back(key);
        }
    }
    for (const auto &entry : impl_->overrides) {
        keys.push_back(entry.first);
    }
    std::ranges::sort(keys);
    return keys;
}

std::vector<ZipDirEntry> ZipWorkingSet::listAtPrefix(std::string_view prefix) const {
    const std::string base = dirBase(prefix);

    // Effective key set: originals not tombstoned, plus overrides. Overrides
    // may add keys not present originally.
    std::unordered_map<std::string, std::uint64_t> effective; // key -> size
    for (const auto &name : impl_->original_order) {
        if (impl_->tombstones.find(name) != impl_->tombstones.end()) {
            continue;
        }
        if (impl_->overrides.find(name) != impl_->overrides.end()) {
            continue; // counted via the override pass below
        }
        effective.emplace(name, impl_->originals.at(name).size);
    }
    for (const auto &[name, buf] : impl_->overrides) {
        effective[name] = buf.size();
    }

    std::vector<ZipDirEntry> out;
    std::unordered_set<std::string> seen_dirs;

    for (const auto &[key, size] : effective) {
        if (!base.empty()) {
            if (key.size() <= base.size() || key.compare(0, base.size(), base) != 0) {
                continue;
            }
        }
        const std::string_view remainder{key.data() + base.size(), key.size() - base.size()};
        if (remainder.empty()) {
            continue;
        }
        const auto slash = remainder.find('/');
        if (slash == std::string_view::npos) {
            out.push_back(ZipDirEntry{std::string{remainder}, key, false, size});
        } else {
            std::string dir_name{remainder.substr(0, slash)};
            // `/file` and `dir//file` are legal ZIP entry names that name no
            // directory: the segment before the slash is empty, so the key this
            // would build is the prefix being listed -- a directory holding
            // itself, which walks forever. Reported as a leaf at the level it
            // was found instead, under its own key, because an entry an archive
            // really contains should not vanish from a listing of it.
            if (dir_name.empty()) {
                out.push_back(ZipDirEntry{std::string{remainder}, key, false, size});
                continue;
            }
            std::string dir_key = base + dir_name;
            if (seen_dirs.insert(dir_key).second) {
                out.push_back(ZipDirEntry{std::move(dir_name), std::move(dir_key), true, 0});
            }
        }
    }

    std::sort(out.begin(), out.end(),
              [](const ZipDirEntry &a, const ZipDirEntry &b) { return a.name < b.name; });
    return out;
}

std::vector<std::byte> ZipWorkingSet::serialize() const {
    mz_zip_archive writer;
    std::memset(&writer, 0, sizeof(writer));
    if (!mz_zip_writer_init_heap(&writer, 0, 0)) {
        throw std::runtime_error("ZipWorkingSet: failed to init ZIP writer");
    }

    // Originals first (stable file-index order), skipping removed/overridden.
    for (const auto &name : impl_->original_order) {
        if (impl_->tombstones.find(name) != impl_->tombstones.end()) {
            continue;
        }
        if (impl_->overrides.find(name) != impl_->overrides.end()) {
            continue;
        }
        const auto &orig = impl_->originals.at(name);
        if (!mz_zip_writer_add_from_zip_reader(&writer, &impl_->reader, orig.file_index)) {
            mz_zip_writer_end(&writer);
            throw std::runtime_error("ZipWorkingSet: failed to copy ZIP entry '" + name + "'");
        }
    }

    // Then overrides (added or replacing an original), in key order.
    //
    // **Sorted, and stamped with a fixed time.** `overrides` is an
    // `unordered_map`, so iterating it straight into the writer ordered the
    // entries by hash bucket -- stable for one build of one library, and not a
    // property anything may rely on. `mz_zip_writer_add_mem` additionally
    // stamps `time(NULL)` into each local header. Together those made two
    // serializations of identical content differ byte for byte, which is enough
    // to break the one thing the bytes are hashed for: `publish` names the
    // archive `project.<hash>.nhproj` so that republishing cache-busts and an
    // unchanged publication keeps its URL. A hash that changes every run makes
    // both halves of that false. `scripts/make_nhproj.py` pins the same two
    // things for the same reason.
    //
    // 1980-01-01 is not an arbitrary sentinel: it is the earliest instant a DOS
    // timestamp can represent, so it is the one value guaranteed to survive the
    // conversion unchanged.
    std::vector<const std::string *> names;
    names.reserve(impl_->overrides.size());
    for (const auto &[name, buf] : impl_->overrides) {
        (void)buf;
        names.push_back(&name);
    }
    std::sort(names.begin(), names.end(),
              [](const std::string *a, const std::string *b) { return *a < *b; });

    MZ_TIME_T pinned = zipEpoch();
    for (const auto *name : names) {
        const auto sp = impl_->overrides.at(*name).span();
        if (!mz_zip_writer_add_mem_ex_v2(&writer, name->c_str(), sp.data(), sp.size(), nullptr, 0,
                                         static_cast<mz_uint>(MZ_DEFAULT_COMPRESSION), 0, 0,
                                         &pinned, nullptr, 0, nullptr, 0)) {
            mz_zip_writer_end(&writer);
            throw std::runtime_error("ZipWorkingSet: failed to write ZIP entry '" + *name + "'");
        }
    }

    void *out_ptr = nullptr;
    std::size_t out_size = 0;
    if (!mz_zip_writer_finalize_heap_archive(&writer, &out_ptr, &out_size)) {
        mz_zip_writer_end(&writer);
        throw std::runtime_error("ZipWorkingSet: failed to finalize ZIP archive");
    }

    std::vector<std::byte> result(out_size);
    if (out_size > 0) {
        std::memcpy(result.data(), out_ptr, out_size);
    }
    mz_zip_writer_end(&writer); // frees the heap buffer behind out_ptr
    return result;
}

bool ZipWorkingSet::dirty() const { return impl_->dirty; }

void ZipWorkingSet::clearDirty() { impl_->dirty = false; }

} // namespace nodehammer::viewer
