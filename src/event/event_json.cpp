#include "event_json.hpp"

#include <unordered_set>

namespace nodehammer::event_json {
namespace {
using OnEvent = std::function<void(std::string, Json)>;

// Keep only one event's intermediate JSON tree. The DOM parser's filter
// callback scans every preceding sibling after each object, which makes
// duplicate detection quadratic for long calorimeter arrays.
class EventParser final : public nlohmann::json_sax<Json> {
  public:
    EventParser(Context &reader, EventCount count, const OnEvent &onEvent)
        : reader_(reader), count_(count), onEvent_(onEvent), source_(reader.path) {}

    bool null() override { return value(nullptr); }
    bool boolean(bool v) override { return value(v); }
    bool number_integer(number_integer_t v) override { return value(v); }
    bool number_unsigned(number_unsigned_t v) override { return value(v); }
    bool number_float(number_float_t v, const string_t &) override { return value(v); }
    bool string(string_t &v) override { return value(std::move(v)); }
    bool binary(binary_t &) override { reader_.fail("Unexpected binary value in JSON"); }
    bool start_array(std::size_t) override { return start(Json::array()); }
    bool start_object(std::size_t) override { return start(Json::object()); }
    bool end_array() override { return finish(); }
    bool end_object() override { return finish(); }
    bool key(string_t &name) override {
        stack_.back().key = std::move(name);
        if (stack_.size() == 1) {
            reader_.path = stack_.back().key;
            if (count_ == EventCount::Single && !keys_.empty()) {
                throw Error(codes::kFatalEventJson, "Expected a single event", reader_.path);
            }
            if (!keys_.insert(reader_.path).second) {
                reader_.fail("Duplicate event key");
            }
        }
        return true;
    }
    bool parse_error(std::size_t, const string_t &, const Json::exception &e) override {
        reader_.fail(e.what());
    }

  private:
    struct Frame {
        Json data;
        std::string key;
    };
    Context &reader_;
    EventCount count_;
    const OnEvent &onEvent_;
    std::string source_;
    std::vector<Frame> stack_;
    std::unordered_set<std::string> keys_;

    bool start(Json data) {
        if (stack_.size() >= 128) {
            reader_.fail("Event JSON nesting is too deep");
        }
        if (stack_.size() < 2) {
            reader_.object(data);
        }
        stack_.push_back({std::move(data), {}});
        return true;
    }

    bool finish() {
        auto data = std::move(stack_.back().data);
        stack_.pop_back();
        return stack_.empty() || value(std::move(data));
    }

    bool value(Json j) {
        if (stack_.empty()) {
            reader_.fail("Expected an event map");
        }
        auto &[parent, name] = stack_.back();
        if (stack_.size() == 1) {
            reader_.object(j);
            onEvent_(std::move(name), std::move(j));
            reader_.path = source_;
        } else if (parent.is_array()) {
            parent.push_back(std::move(j));
        } else if (!parent.emplace(name, std::move(j)).second) {
            reader_.fail("Duplicate key '" + name + "'");
        }
        return true;
    }
};

void parse(std::string_view input, Context &context, EventCount count, const OnEvent &onEvent) {
    try {
        EventParser parser(context, count, onEvent);
        Json::sax_parse(input, &parser);
    } catch (const Json::exception &e) {
        context.fail(e.what());
    }
}

[[noreturn]] void unknownFormat(std::string_view key) {
    throw Error(codes::kFatalEventFormatUnknown,
                "Cannot determine event format. Specify --event-format phoenix or "
                "--event-format edm4hep",
                key);
}

// Count nodes, keys and string payloads only in undecided events. This bounds
// retained metadata without serializing it or re-parsing the input prefix.
void chargePrefix(const Json &value, std::size_t &remaining, std::string_view key) {
    auto charge = [&](std::size_t size) {
        if (size > remaining) {
            unknownFormat(key);
        }
        remaining -= size;
    };
    charge(sizeof(Json));
    if (value.is_string()) {
        charge(value.get_ref<const std::string &>().size());
    } else if (value.is_structured()) {
        for (const auto &[name, item] : value.items()) {
            if (value.is_object()) {
                charge(sizeof(std::string) + name.size());
            }
            chargePrefix(item, remaining, key);
        }
    }
}

} // namespace

void readEventMap(std::string_view input, Context &context, std::vector<EventScene> &events,
                  const ReadEvent &readEvent) {
    parse(input, context, EventCount::Map, [&](std::string name, Json j) {
        auto scene = std::make_shared<detail::EventData>();
        scene->key = std::move(name);
        readEvent(j, *scene);
        events.push_back(detail::EventAccess::freeze(std::move(scene)));
    });
}

void readEventFile(std::string_view input, std::string_view format,
                   std::optional<double> energyScale, std::vector<EventScene> &events,
                   DiagnosticList &diags, EventCount count) {
    if (format != "auto" && format != "phoenix" && format != "edm4hep") {
        throw Error(codes::kFatalImportFormatUnknown, "Unknown event format", format);
    }
    Context context{codes::kFatalEventJson, "Event JSON"};
    const bool automatic = format == "auto";
    std::vector<std::pair<std::string, Json>> pending;
    std::size_t remaining = 1 << 20;
    const auto decode = [&](std::string key, Json &j) {
        context.path = key;
        auto scene = std::make_shared<detail::EventData>();
        scene->key = std::move(key);
        if (format == "phoenix") {
            context.code = codes::kFatalPhoenixJson;
            readPhoenixEvent(j, *scene, diags, energyScale.value_or(1.));
        } else {
            context.code = codes::kFatalEdm4hepJson;
            if (energyScale) {
                context.fail("EDM4hep energies are already in GeV");
            }
            readEdm4hepEvent(j, *scene, diags);
        }
        events.push_back(detail::EventAccess::freeze(std::move(scene)));
    };
    parse(input, context, count, [&](std::string key, Json j) {
        for (const auto &[name, group] : j.items()) {
            std::string_view evidence;
            const auto edm = probeEdm4hepCollection(name, group);
            const auto phoenix = probePhoenixGroup(name, group);
            if (edm == Signature::Complete) {
                evidence = "edm4hep";
            } else if (phoenix == Signature::Complete) {
                evidence = "phoenix";
            } else if (automatic && format != "edm4hep" && edm == Signature::Incomplete) {
                // In auto mode, never silently consume a broken EDM4hep
                // collection as a Phoenix decoration, even in a later event.
                throw Error(codes::kFatalEdm4hepJson, "Malformed EDM4hep collection envelope",
                            key + "/" + name);
            } else if (format == "auto" && phoenix == Signature::Incomplete) {
                throw Error(codes::kFatalPhoenixJson, "Malformed Phoenix collection group",
                            key + "/" + name);
            } else {
                continue;
            }
            if (format != "auto" && evidence != format) {
                throw Error(codes::kFatalEventJson,
                            "Conflicting event format in '" + key + "': expected " +
                                std::string(format) + ", found " + std::string(evidence),
                            key);
            }
            format = evidence;
        }
        if (format == "auto") {
            if (pending.size() >= 32 || key.size() > remaining) {
                unknownFormat(key);
            }
            remaining -= key.size();
            chargePrefix(j, remaining, key);
            pending.emplace_back(std::move(key), std::move(j));
            return;
        }
        for (auto &[earlier, data] : pending) {
            decode(std::move(earlier), data);
        }
        pending.clear();
        decode(std::move(key), j);
    });
    if (!pending.empty()) {
        unknownFormat(pending.front().first);
    }
    if (events.empty()) {
        context.fail("No events in JSON");
    }
}

} // namespace nodehammer::event_json
