#include "event/event_data.hpp"
#include <nodehammer/edm4hep_json.hpp>
#include <nodehammer/phoenix_json.hpp>

#include <iostream>
#include <stdexcept>

namespace {
using namespace nodehammer;
using namespace nodehammer::detail;

// Deliberately put links before their targets. Source IDs are sparse, can
// exceed INT32_MAX and have different meanings in the next event.
constexpr std::string_view fixture = R"({
  "Event 12":{
    "edm4hepVersion":"0.99.99", "podioVersion":"1.4.0",
    "Primary":{"collType":"edm4hep::VertexCollection","collID":4,"collection":[
      {"position":{"x":1,"y":2,"z":3},"particles":[{"collectionID":15,"index":0}],"covMatrix":{"values":[1,0,2]}},
      {"position":{"x":3,"y":2,"z":1},"associatedParticle":{"collectionID":15,"index":0}}
    ]},
    "Selected":{"collType":"edm4hep::ReconstructedParticleCollection","collID":20,
      "isSubsetColl":true,"collection":[{"collectionID":15,"index":0}]},
    "Reco":{"collType":"edm4hep::ReconstructedParticleCollection","collID":15,"collection":[
      {"PDG":11,"energy":16,"charge":-1,"mass":0.000511,"momentum":{"x":2,"y":0,"z":1},
       "decayVertex":[{"collectionID":4,"index":0}],"startVertex":[{"collectionID":4294967295,"index":-1}],
       "tracks":[{"collectionID":42,"index":0}],"clusters":[{"collectionID":23,"index":1}]}
    ]},
    "Fitted":{"collType":"edm4hep::TrackCollection","collID":42,"collection":[
      {"trackerHits":[{"collectionID":4118038771,"index":1},{"collectionID":14,"index":0}],
       "trackStates":[{"D0":0,"Z0":-2,"omega":-0.01,"tanLambda":1.5,"phi":0.123,"time":0,
         "referencePoint":{"x":6,"y":7,"z":8},"location":1,"covMatrix":[0,1,2]}],"chi2":1.23},
      {"trackStates":[{"omega":0,"phi":0,"location":3,"referencePoint":{"x":0,"y":0,"z":0}}],
       "tracks":[{"collectionID":42,"index":0}]}
    ]},
    "Showers":{"collType":"edm4hep::ClusterCollection","collID":23,"collection":[
      {"energy":1,"position":{"x":0,"y":0,"z":0},"hits":[],"phi":0.4,"iTheta":0.3},
      {"energy":12,"position":{"x":-10,"y":20,"z":40},"iTheta":1.5,"iPhi":0.75,
       "hits":[{"collectionID":3212003393,"index":1},{"collectionID":3212003393,"index":0}],
       "clusters":[{"collectionID":23,"index":0}],"shapeParameters":[0.5,0.6]},
      {"energy":2,"position":{"x":1,"y":2,"z":3}}
    ]},
    "ECAL":{"collType":"edm4hep::CalorimeterHitCollection","collID":3212003393,"collSchemaVersion":4,
      "collection":[{"cellID":18446744073709551615,"energy":-0.5,"time":4,"position":{"x":10,"y":20,"z":30}},
                    {"cellID":"9007199254740993","energy":5,"time":0,"position":{"x":40,"y":50,"z":60}}]},
    "Sim":{"collType":"edm4hep::SimCalorimeterHitCollection","collID":3,"collection":[
      {"energy":0.1,"cellID":0,"position":{"x":0,"y":0,"z":0},"contributions":[{"collectionID":16,"index":0}]}]},
    "Steps":{"collType":"edm4hep::CaloHitContributionCollection","collID":16,"collection":[
      {"energy":0.1,"PDG":22,"time":12,"stepLength":0.4,"stepPosition":{"x":1,"y":2,"z":3},
       "particle":[{"collectionID":5,"index":1}]}]},
    "Pixel":{"collType":"edm4hep::TrackerHitPlaneCollection","collID":4118038771,"collection":[
      {"cellID":0,"position":{"x":0,"y":0,"z":0}},
      {"cellID":9007199254740993,"time":0,"eDep":0.05,"position":{"x":25,"y":3,"z":11},"quality":7}
    ]},
    "Wire":{"collType":"edm4hep::SenseWireHitCollection","collID":14,"collection":[
      {"cellID":"0004","position":{"x":30,"y":5,"z":20},"distanceToWire":0.5}
    ]},
    "MC":{"collType":"edm4hep::MCParticleCollection","collID":5,"collection":[
      {"PDG":23,"mass":91,"parents":[],"daughters":[{"collectionID":5,"index":1}]},
      {"PDG":13,"charge":-1,"parents":[{"collectionID":5,"index":0}],"daughters":[]}
    ]},
    "Meta":{"collType":"edm4hep::EventHeaderCollection","collID":1,"collection":[
      {"runNumber":0,"eventNumber":18446744073709551615,"timeStamp":9007199254740993,"weight":1}
    ]},
    "Weights":{"collType":"podio::UserDataCollection<float>","collID":0,"collection":[0,0.8]}
  },
  "Event 3":{
    "Filtered":{"collType":"edm4hep::TrackCollection","collID":7,"collection":[
      {"trackerHits":[{"collectionID":42,"index":0},{"collectionID":14,"index":0},{"collectionID":42,"index":1}]},
      {"trackerHits":[{"collectionID":42,"index":999}]}
    ]},
    "Actual":{"collType":"edm4hep::SimTrackerHitCollection","collID":42,"collection":[
      {"cellID":10,"position":{"x":1,"y":2,"z":3}},{"cellID":11,"position":{"x":4,"y":5,"z":6}}
    ]},
    "Empty":{"collType":"edm4hep::TrackerHit3DCollection","collID":43,"collection":[]}
  }
})";

void check(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void verify(const EventScene &scene) {
    const auto &e = EventAccess::get(scene);
    check(scene.key() == "Event 12" && scene.runNumber() == "0" &&
              scene.eventNumber() == "18446744073709551615" && e.timeStamp == 9007199254740993ULL,
          "exact header");
    check(e.attributes.size() == 2 && e.headerAttributes.front().first == "weight",
          "event metadata");
    const auto &hit = e.hits.front().rows.at(1);
    check(hit.channelId.number() == 9007199254740993ULL && !hit.element &&
              hit.energyDeposit == 0.05 && hit.time == 0 &&
              hit.attributes.front().first == "quality",
          "tracker hit");
    const auto *wire = e.hits.at(1).rows.front().channelId.text();
    check(wire && *wire == "0004", "padded tracker cell ID");
    const auto &track = e.tracks.front().rows.front();
    const auto &row = track.states->front();
    const auto &state = std::get<HelixParameters>(row.parameters);
    check(std::holds_alternative<std::monostate>(track.reference) && track.chi2 == 1.23 &&
              row.location == StateLocation::InteractionPoint && state.time == 0 && !row.hit &&
              state.d0 == 0 && state.omega == -0.01 && state.tanLambda == 1.5 &&
              state.referencePoint->at(0) == 6 && row.attributes.front().first == "covMatrix",
          "helix state");
    check(resolve(e.hits, track.hits->front()) == &hit && track.trajectory.empty() &&
              resolve(e.hits, track.hits->back()) == &e.hits.at(1).rows.front(),
          "ordered measurements without fabricated trajectory");
    const auto &other = e.tracks.front().rows.back();
    check(other.trajectory.empty() && !other.hits &&
              std::get<HelixParameters>(other.states->front().parameters).omega == 0,
          "state only track");
    const auto &cells = e.caloCells.front().rows;
    check(cells.front().cellId.number() == 18446744073709551615ULL && cells.front().time == 4 &&
              cells.front().position->at(1) == 20 && cells.front().energy == -0.5 &&
              cells.back().cellId.number() == 9007199254740993ULL && cells.back().time == 0,
          "calorimeter measurements");
    const auto &sim = e.caloCells.back().rows.front();
    check(sim.cellId.number() == 0u, "simulated cell");
    const auto *step = resolve(e.caloContributions, sim.contributions->front());
    check(step && step->pdg == 22 && step->stepLength == 0.4 && step->energy == 0.1 &&
              resolve(e.mcParticles, *step->particle) == &e.mcParticles.front().rows.back(),
          "simulated cell contribution and particle");
    check(resolve(e.tracks, other.segments->front()) == &track, "track segments");
    const auto &clusters = e.caloClusters.front().rows;
    const auto &cluster = clusters.at(1);
    check(cluster.energy == 12 && cluster.intrinsicTheta == 1.5 && cluster.intrinsicPhi == 0.75 &&
              !cluster.direction.eta && !cluster.direction.theta && cluster.position->at(0) == -10,
          "centroid, shower axis and calibrated energy");
    check(resolve(e.caloCells, cluster.hits->front()) == &cells.back() &&
              resolve(e.caloClusters, cluster.clusters->front()) == &clusters.front(),
          "cluster constituents");
    check(clusters.front().intrinsicPhi == 0.4 && clusters.front().hits->empty() &&
              !clusters.back().hits,
          "legacy phi and absent versus empty membership");
    const auto &vertex = e.vertices.front().rows.front();
    const auto &particle = e.reconstructedParticles.front().rows.front();
    check(resolve(e.reconstructedParticles, vertex.particles->front()) == &particle &&
              resolve(e.reconstructedParticles,
                      *e.vertices.front().rows.back().associatedParticle) == &particle &&
              resolve(e.vertices, *particle.decayVertex) == &vertex && !particle.startVertex,
          "vertex links");
    check(particle.pdg == 11 && resolve(e.tracks, particle.tracks->front()) == &track &&
              resolve(e.caloClusters, particle.clusters->front()) == &cluster,
          "particle links");
    const auto &mc = e.mcParticles.front().rows;
    check(resolve(e.mcParticles, mc.front().daughters->front()) == &mc.back(), "MC links");
    const auto &subset = e.sourceCollections.at(1);
    check(e.reconstructedParticles.size() == 1 && subset.name == "Selected" &&
              subset.subset->front().collectionId == 15 && subset.subset->front().index == 0,
          "subset");
    check(e.sourceCollections.at(5).schemaVersion == 4U &&
              e.sourceCollections.back().untypedRows->size() == 2,
          "source schema and user data");
    try {
        (void)toPhoenixJson(scene);
    } catch (const Error &ex) {
        check(ex.code() == "NH1401", "Phoenix export error");
        return;
    }
    throw std::runtime_error("lossy Phoenix export");
}

void filtered(const EventScene &scene) {
    const auto &e = EventAccess::get(scene);
    check(e.key == "Event 3" && !e.runNumber && e.hits.back().rows.empty(), "event isolation");
    const auto &tracks = e.tracks.front().rows;
    const auto &refs = *tracks.front().hits;
    check(resolve(e.hits, refs.front()) == &e.hits.front().rows.front() &&
              refs.at(1).unresolvedCollectionId == 14U && !resolve(e.hits, refs.at(1)) &&
              tracks.front().trajectory.empty(),
          "missing hit must not create a false segment");
    check(tracks.back().hits->front().row == 999 &&
              tracks.back().hits->front().collection == "Actual",
          "missing row");
}

void unavailableRelations() {
    // A slimmed podio file can supply makeEmpty() entries even in a
    // one-to-many relation or a subset of the omitted collection.
    const auto result = fromEdm4hepJson(R"({
      "Event 0": {
        "C":{"collID":1,"collType":"edm4hep::SimCalorimeterHitCollection","collection":[
          {"energy":1,"cellID":10,"contributions":[{"collectionID":4294967295,"index":-1}]},
          {"energy":2,"cellID":11,"contributions":[]},
          {"energy":3,"cellID":12,"contributions":[{"collectionID":2,"index":1},
            {"collectionID":4294967295,"index":-2},{"collectionID":2,"index":0}]}
        ]},
        "Steps":{"collID":2,"collType":"edm4hep::CaloHitContributionCollection","collection":[
          {"energy":4,"particle":{"collectionID":4294967295,"index":-2}},{"energy":5}
        ]},
        "Filtered":{"collID":3,"collType":"edm4hep::SimCalorimeterHitCollection",
          "isSubsetColl":true,"collection":[{"collectionID":4294967295,"index":-1},
            {"collectionID":4294967295,"index":-2},{"collectionID":1,"index":2}]}
      },
      "Event 1": {}
    })");
    check(result.events.size() == 2, "a dropped target must not discard later events");
    const auto &event = EventAccess::get(result.events.front());
    const auto &cells = event.caloCells.front().rows;
    check(!cells.front().contributions && cells.at(1).contributions &&
              cells.at(1).contributions->empty(),
          "unavailable versus known empty relations");
    const auto &steps = event.caloContributions.front().rows;
    const auto &mixed = cells.back().contributions;
    check(mixed && mixed->size() == 2 &&
              resolve(event.caloContributions, mixed->front()) == &steps.at(1) &&
              resolve(event.caloContributions, mixed->back()) == &steps.front() &&
              !steps.front().particle,
          "skip unavailable objects without reordering remaining links");
    const auto &subset = event.sourceCollections.back().subset;
    check(subset && subset->size() == 3 && subset->front().index == -1 &&
              subset->at(1).index == -2 && subset->at(2).index == 2 &&
              subset->at(2).collectionId == 1,
          "subset preserves row identity across missing targets");
    check(result.diags.size() == 2, "one warning per affected collection and relation");
    for (const auto &d : result.diags) {
        check(d.code == "NH1403" && d.message.starts_with("2 ") &&
                  d.message.find("4294967295:-1") != std::string::npos,
              "count and first missing object ID");
    }
}

void repeatedMissingLinks() {
    const auto result = fromEdm4hepJson(R"({
      "e":{"Truth":{"collID":1,"collType":"edm4hep::MCParticleCollection","collection":[
        {"parents":[{"collectionID":9,"index":12},{"collectionID":9,"index":13}]},
        {"parents":[{"collectionID":9,"index":14},{"collectionID":10,"index":12}],
         "daughters":[{"collectionID":9,"index":12}]}
      ]}}
    })");
    check(result.diags.size() == 3, "group by relation and target collection");
    bool sawRepeated = false;
    for (const auto &d : result.diags) {
        check(d.code == "NH1403", "unresolved link warning");
        if (d.message.starts_with("3 ")) {
            sawRepeated = d.context == "e/Truth[0]" &&
                          d.message.find("parents") != std::string::npos &&
                          d.message.find("9:12") != std::string::npos;
        }
    }
    check(sawRepeated, "aggregate repeated filtered links across source rows");
    const auto &rows = EventAccess::get(result.events.front()).mcParticles.front().rows;
    check(rows.front().parents->size() == 2 && rows.back().parents->front().row == 14 &&
              rows.back().parents->back().unresolvedCollectionId == 10U,
          "aggregation keeps every numeric reference");
}

void rejects(std::string_view text) {
    try {
        (void)fromEdm4hepJson(text);
    } catch (const Error &e) {
        check(e.code() == "NH1404" && !e.context().empty(), "malformed data diagnostic");
        return;
    }
    throw std::runtime_error("invalid input accepted");
}

void nullMeasurements() {
    const auto result = fromEdm4hepJson(R"({
        "e":{"T":{"collID":1,"collType":"edm4hep::TrackCollection",
              "collection":[{"chi2":null,"trackStates":[{"time":null,"location":null,"omega":0}]}]}},
        "next":{}
    })");
    const auto &track = EventAccess::get(result.events.front()).tracks.front().rows.front();
    const auto &state = std::get<HelixParameters>(track.states->front().parameters);
    check(result.events.size() == 2 && !track.chi2 && !state.time && !state.location &&
              state.omega == 0 && result.diags.size() == 3,
          "missing optional values");
    for (const auto &diag : result.diags) {
        check(diag.code == "NH1408" && !diag.context.empty(), "null value diagnostic");
    }
}

void invalid() {
    rejects(
        R"({"e":{"A":{"collID":1,"collType":"edm4hep::CalorimeterHitCollection","collection":[{"energy":null}]}}})");
    rejects("[]");
    rejects("{");
    rejects(R"({"e":{},"e":{}})");
    rejects(
        R"({"e":{"A":{"collID":1,"collType":"T","collection":[]},"B":{"collID":1,"collType":"X","collection":[]}}})");
    rejects(R"({"e":{"A":{"collID":4294967296,"collType":"T","collection":[]}}})");
    rejects(R"({"e":{"A":{"collID":1,"collType":"T","collection":{}}}})");
    rejects(
        R"({"e":{"A":{"collID":1,"collType":"edm4hep::TrackerHitCollection","collection":[{"position":{"x":0,"y":1}}]}}})");
    rejects(
        R"({"e":{"A":{"collID":1,"collType":"edm4hep::CalorimeterHitCollection","collection":[{"energy":1,"cellID":18446744073709551616}]}}})");
    rejects(
        R"({"e":{"A":{"collID":1,"collType":"edm4hep::ClusterCollection","collection":[{"energy":1,"hits":[{"index":-3,"collectionID":2}]}]}}})");
    rejects(
        R"({"e":{"A":{"collID":1,"collType":"T","isSubsetColl":true,"collection":[{"index":-3,"collectionID":2}]}}})");
    rejects(
        R"({"e":{"A":{"collID":1,"collType":"edm4hep::TrackCollection","collection":[{"trackerHits":[{"index":-1}]}]}}})");
}
} // namespace

int main() {
    try {
        const auto result = nodehammer::fromEdm4hepJson(fixture);
        check(result.events.size() == 2, "event count");
        verify(result.events.front());
        filtered(result.events.back());
        std::size_t unsampled = 0, missing = 0, untyped = 0;
        for (const auto &d : result.diags) {
            if (d.code == "NH1402") {
                ++unsampled;
            } else if (d.code == "NH1403") {
                ++missing;
            } else if (d.code == "NH1405") {
                ++untyped;
            }
        }
        check(unsampled == 0, "independent relations have no trajectory requirement");
        check(untyped == 1, "untyped collection diagnostic");
        check(missing == 2 && !result.diags.hasErrors(), "partial event diagnostics");
        unavailableRelations();
        repeatedMissingLinks();
        nullMeasurements();
        invalid();
    } catch (const nodehammer::Error &e) {
        std::cerr << e.code() << " at " << e.context() << ": " << e.what() << '\n';
        return 1;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
