#include <ir/semantic/element_catalog.hpp>

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace nodehammer::ir::semantic {

ElementCatalog::ElementCatalog(std::shared_ptr<const Scene> scene) : scene_(std::move(scene)) {
    if (!scene_ || !scene_->detector) {
        throw std::invalid_argument("detector element catalog requires an annotated scene");
    }
    (void)scene_->validate();
    childOffsets_ = SourceOccurrenceIndex{*scene_, scene_->root.logVolId}.childOffsets;
}

ElementCatalog::ElementCatalog(std::shared_ptr<const Scene> scene,
                               std::vector<ElementBinding> bindings)
    : scene_(std::move(scene)), overrides_(std::in_place) {
    if (!scene_) {
        throw std::invalid_argument("detector element catalog requires a source scene");
    }
    const auto count = scene_->validate();
    if (bindings.empty()) {
        return;
    }
    for (auto &[key, ordinal] : bindings) {
        if (key.readout.empty()) {
            throw std::invalid_argument("detector element requires a readout");
        }
        if (ordinal >= count) {
            throw std::invalid_argument("detector element ordinal outside source scene");
        }
        (*overrides_)[std::move(key.readout)].push_back({key.id, ordinal});
    }
    for (auto &[name, entries] : *overrides_) {
        std::ranges::sort(entries, {}, &Entry::id);
        if (std::ranges::adjacent_find(entries, {}, &Entry::id) != entries.end()) {
            throw std::invalid_argument("duplicate detector element ID in readout " + name);
        }
    }

    // Drop subtree counts and postorder once the daughter offsets are ready.
    childOffsets_ = SourceOccurrenceIndex{*scene_, scene_->root.logVolId}.childOffsets;
}

std::optional<ElementPlacement> ElementCatalog::resolve(const DetectorElementKey &key) const {
    const auto &readouts = overrides_ ? *overrides_ : scene_->detector->readouts;
    const auto readout = readouts.find(key.readout);
    if (readout == readouts.end()) {
        return std::nullopt;
    }
    const auto &entries = readout->second;
    const auto entry = std::ranges::lower_bound(entries, key.id, {}, &Entry::id);
    if (entry == entries.end() || entry->id != key.id) {
        return std::nullopt;
    }

    // Descend only the branch containing the ordinal. The offsets begin
    // at one, so a positive relative ordinal always has a predecessor.
    auto volume = scene_->root.logVolId;
    auto world = scene_->root.localTransform;
    auto relative = entry->ordinal;
    while (relative != 0) {
        const auto &offsets = childOffsets_.at(volume);
        const auto start = std::ranges::upper_bound(offsets, relative) - 1;
        const auto index = static_cast<std::size_t>(start - offsets.begin());
        const auto &daughter = scene_->logVols.at(volume).daughters.at(index);
        relative -= *start;
        world *= daughter.localTransform;
        volume = daughter.logVolId;
    }
    return ElementPlacement{entry->ordinal, scene_->logVols.at(volume).shapeId, world};
}

} // namespace nodehammer::ir::semantic
