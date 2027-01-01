#pragma once

#include <ir/render.hpp>
#include <tessellation/occurrence_nodes.hpp>
#include <viewer/detector_inspector.hpp>
#include <viewer/outline_data.hpp>
#include <viewer/scene_visibility.hpp>

#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace nodehammer::viewer {

enum class PickMode { Auto, Detector, Sensitive };
enum class GeometryAction { Select, Reveal, Clear, Frame, Toggle, Isolate, ShowAll };

/// Rows are in source preorder, including the ancestors of hoisted placements.
/// A row index belongs to one base build. Original ordinals join the base,
/// Boolean-cut, merged and event representations of the same placement.
class DetectorTree {
  public:
    static constexpr std::size_t none = std::numeric_limits<std::size_t>::max();
    struct Row {
        std::string_view name;
        std::uint64_t ordinal{};
        std::size_t parent{none}, end{}, owner{none};
        std::size_t total{}, visible{};
        bool sensitive{}, merged{}, drawable{}, hidden{}, expanded{};
    };
    struct Line {
        std::size_t index{}, depth{};
    };
    DetectorTree(std::shared_ptr<const ir::render::Scene> rendered,
                 std::shared_ptr<const ir::semantic::Scene> source);
    [[nodiscard]] const auto &rows() const { return rows_; }
    [[nodiscard]] const auto &source() const { return source_; }
    [[nodiscard]] const auto &nodes() const { return nodes_; }
    [[nodiscard]] std::size_t find(std::uint64_t ordinal) const;
    [[nodiscard]] std::size_t find(const ir::render::Node &node) const;
    [[nodiscard]] bool sensitive(std::uint64_t ordinal) const;
    /// Sensitive descendants of a visible merge, including unmeshed readout volumes.
    [[nodiscard]] std::span<const std::uint64_t> mergedSensors(std::uint64_t owner) const;
    [[nodiscard]] bool hasSensitive() const { return has_sensitive_; }
    [[nodiscard]] bool hidden(const ir::render::Node &node) const;
    [[nodiscard]] bool highlighted(const ir::render::Node &node) const;
    [[nodiscard]] std::size_t selection() const { return selection_; }
    [[nodiscard]] const DetectorDetails &details() const { return details_; }
    [[nodiscard]] std::optional<MeshBounds> bounds() const;
    [[nodiscard]] bool hasOutline() const { return !outline.edges.empty(); }
    OutlineMesh outline;
    OutlineInstance instance{};

    void select(std::size_t index, bool reveal = false);
    /// Carry view state across a new rendering of the same semantic source.
    void restore(const DetectorTree &previous);
    void toggle(std::size_t index);
    void isolate(std::size_t index);
    void showAll();
    void expand(std::size_t index);
    void collapseAll();
    /// Only rebuilt on expansion, reveal or a search edit. The UI clips this list.
    [[nodiscard]] const std::vector<Line> &lines(std::string_view search);
    bool revealSelection{}, resetInspector{};

  private:
    std::shared_ptr<const ir::render::Scene> rendered_;
    std::shared_ptr<const ir::semantic::Scene> source_;
    std::unique_ptr<tessellation::OccurrenceNodes> nodes_;
    std::vector<Row> rows_;
    std::vector<Line> lines_;
    std::string search_;
    bool dirty_{true}, has_sensitive_{};
    std::size_t selection_{none};
    DetectorDetails details_;
    ankerl::unordered_dense::map<ir::render::NodeId, std::size_t> fallback_;
    ankerl::unordered_dense::map<std::uint64_t, std::vector<std::uint64_t>> merged_sensors_;
    void buildSource();
    void buildRender();
    void recount();
};

} // namespace nodehammer::viewer
