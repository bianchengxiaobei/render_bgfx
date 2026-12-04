#include "editor_internal.h"

#include "nodes/switch_cases.h"
#include "sg/subgraph.h"
#include "sg/validate.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>

namespace sg::editor {
namespace {

inline constexpr const char* kEditorNotFound = "SG_NOT_FOUND";

bool fail(CommandResult& result, std::string_view code, std::string message) {
    result.ok = false;
    result.code = std::string(code);
    result.message = std::move(message);
    return false;
}

bool getString(const Json& object, const char* key, std::string& value, CommandResult& result,
               bool required = true) {
    if (!object.contains(key)) {
        if (required) {
            return fail(result, kErrorInvalidJson, std::string("missing field: ") + key);
        }
        return true;
    }
    if (!object[key].is_string()) {
        return fail(result, kErrorInvalidJson, std::string("field must be a string: ") + key);
    }
    value = object[key].get<std::string>();
    return true;
}

bool getInteger(const Json& object, const char* key, int& value, CommandResult& result,
                bool required = true) {
    if (!object.contains(key)) {
        if (required) {
            return fail(result, kErrorInvalidJson, std::string("missing field: ") + key);
        }
        return true;
    }
    if (!object[key].is_number_integer() && !object[key].is_number_unsigned()) {
        return fail(result, kErrorInvalidJson, std::string("field must be an integer: ") + key);
    }
    value = object[key].get<int>();
    return true;
}

bool getFloat(const Json& object, const char* key, float& value, CommandResult& result,
              bool required = true) {
    if (!object.contains(key)) {
        if (required) {
            return fail(result, kErrorInvalidJson, std::string("missing field: ") + key);
        }
        return true;
    }
    if (!object[key].is_number()) {
        return fail(result, kErrorInvalidJson, std::string("field must be a number: ") + key);
    }
    value = object[key].get<float>();
    return true;
}

bool getVec2(const Json& object, const char* key, Vec2& value, CommandResult& result,
             bool required = true) {
    if (!object.contains(key)) {
        if (required) {
            return fail(result, kErrorInvalidJson, std::string("missing field: ") + key);
        }
        return true;
    }
    const Json& array = object[key];
    if (!array.is_array() || array.size() != 2 || !array[0].is_number() || !array[1].is_number()) {
        return fail(result, kErrorInvalidJson, std::string("field must be a two-number array: ") + key);
    }
    value = {array[0].get<float>(), array[1].get<float>()};
    return true;
}

bool getColor(const Json& object, const char* key, Vec4& value, CommandResult& result) {
    if (!object.contains(key)) {
        return true;
    }
    const Json& array = object[key];
    if (!array.is_array() || array.size() != 4) {
        return fail(result, kErrorInvalidJson, std::string("field must be a four-number array: ") + key);
    }
    for (const Json& item : array) {
        if (!item.is_number()) {
            return fail(result, kErrorInvalidJson, std::string("field must be a four-number array: ") + key);
        }
    }
    value = {array[0].get<float>(), array[1].get<float>(), array[2].get<float>(),
             array[3].get<float>()};
    return true;
}

bool readNodeId(const Json& object, const char* key, NodeId& value, CommandResult& result) {
    int parsed = 0;
    if (!getInteger(object, key, parsed, result)) {
        return false;
    }
    if (parsed < 0) {
        return fail(result, kErrorInvalidValue, std::string("node id must be non-negative: ") + key);
    }
    value = static_cast<NodeId>(parsed);
    return true;
}

bool readSlotId(const Json& object, const char* key, SlotId& value, CommandResult& result) {
    int parsed = 0;
    if (!getInteger(object, key, parsed, result)) {
        return false;
    }
    if (parsed < 0) {
        return fail(result, kErrorInvalidValue, std::string("slot id must be non-negative: ") + key);
    }
    value = static_cast<SlotId>(parsed);
    return true;
}

struct Endpoint {
    NodeId node = kInvalidNode;
    SlotId slot = kInvalidSlot;
};

bool readEndpoint(const Json& object, const char* key, Endpoint& endpoint, CommandResult& result) {
    if (!object.contains(key) || !object[key].is_object()) {
        return fail(result, kErrorInvalidJson, std::string("missing endpoint object: ") + key);
    }
    return readNodeId(object[key], "node", endpoint.node, result) &&
           readSlotId(object[key], "slot", endpoint.slot, result);
}

NodeInstance* findNode(DocumentState& state, NodeId id, CommandResult& result) {
    NodeInstance* node = state.graph.findNode(id);
    if (node == nullptr) {
        fail(result, kEditorNotFound, "node not found: " + std::to_string(id));
    }
    return node;
}

SlotInstance* findSlot(NodeInstance& node, SlotId id, CommandResult& result) {
    SlotInstance* slot = node.findSlot(id);
    if (slot == nullptr) {
        fail(result, kEditorNotFound, "slot not found: " + std::to_string(id));
    }
    return slot;
}

bool hasIncoming(const Graph& graph, NodeId node, SlotId slot) {
    return graph.incomingEdge(node, slot) != nullptr;
}

bool reaches(const Graph& graph, NodeId from, NodeId target) {
    std::vector<NodeId> stack{from};
    std::set<NodeId> visited;
    while (!stack.empty()) {
        const NodeId node = stack.back();
        stack.pop_back();
        if (node == target) {
            return true;
        }
        if (!visited.insert(node).second) {
            continue;
        }
        for (const Edge& edge : graph.edges) {
            if (edge.fromNode == node) {
                stack.push_back(edge.toNode);
            }
        }
    }
    return false;
}

std::optional<Value> defaultValueFor(ValueType type) {
    switch (type) {
    case ValueType::Float:
        return Value::makeFloat(0.0f);
    case ValueType::Integer:
        return Value::makeInteger(0);
    case ValueType::Boolean:
        return Value::makeBool(false);
    case ValueType::Vector2:
        return Value::makeVector2({0.0f, 0.0f});
    case ValueType::Vector3:
        return Value::makeVector3({0.0f, 0.0f, 0.0f});
    case ValueType::Vector4:
        return Value::makeVector4({0.0f, 0.0f, 0.0f, 0.0f});
    case ValueType::Color:
        return Value::makeColor({1.0f, 1.0f, 1.0f, 1.0f});
    case ValueType::Matrix2:
        return Value::makeMatrix2(Mat2::identity());
    case ValueType::Matrix3:
        return Value::makeMatrix3(Mat3::identity());
    case ValueType::Matrix4:
        return Value::makeMatrix4(Mat4::identity());
    case ValueType::Gradient:
        return Value::makeGradient(Gradient{});
    case ValueType::Texture2D:
    case ValueType::Texture2DArray:
    case ValueType::Texture3D:
    case ValueType::Cubemap:
    case ValueType::VirtualTexture:
    case ValueType::SamplerState:
    case ValueType::String:
        return Value::makeString(type, {});
    default:
        return std::nullopt;
    }
}

bool normalizeRefName(std::string name, bool prefixUnderscore, std::string& result,
                      CommandResult& commandResult) {
    if (name.empty()) {
        return fail(commandResult, kErrorInvalidValue, "name must not be empty");
    }
    for (char& character : name) {
        const unsigned char value = static_cast<unsigned char>(character);
        if (!(std::isalnum(value) || character == '_')) {
            character = '_';
        }
    }
    if (prefixUnderscore && !name.empty() && name.front() != '_') {
        name.insert(name.begin(), '_');
    }
    if (!isIdentifier(name)) {
        return fail(commandResult, kErrorInvalidValue, "name is not a valid identifier");
    }
    result = std::move(name);
    return true;
}

bool parseValue(const Json& value, ValueType type, Value& result, CommandResult& commandResult) {
    std::string error;
    auto parsed = detail::parseValue(value, type, &error);
    if (!parsed) {
        return fail(commandResult, kErrorTypeMismatch, "invalid value: " + error);
    }
    result = std::move(*parsed);
    return true;
}

bool nodeTargetAllowed(const Graph& graph, const NodeDef& definition) {
    if (definition.allowedTargets.empty()) {
        return true;
    }
    return std::find(definition.allowedTargets.begin(), definition.allowedTargets.end(),
                     graph.target.id) != definition.allowedTargets.end();
}

std::string switchCaseComparisonText(const Json& value) {
    if (value.is_string()) {
        return normalizeSwitchComparison(value.get<std::string>());
    }
    if (value.is_number_integer() || value.is_number_unsigned()) {
        switch (value.get<int>()) {
        case 1:
            return "notEqual";
        case 2:
            return "less";
        case 3:
            return "lessOrEqual";
        case 4:
            return "greater";
        case 5:
            return "greaterOrEqual";
        default:
            return "equal";
        }
    }
    if (value.is_object() && value.contains("m_Value")) {
        return switchCaseComparisonText(value["m_Value"]);
    }
    return "equal";
}

bool encodeSwitchCasesJson(const Json& value, std::string& encoded, std::string& error) {
    const Json* cases = &value;
    if (value.is_object() && value.contains("m_Cases")) {
        cases = &value["m_Cases"];
    }
    if (!cases->is_array()) {
        error = "Switch cases must be an array";
        return false;
    }
    std::ostringstream output;
    bool first = true;
    for (const Json& item : *cases) {
        if (!item.is_object()) {
            error = "Switch case must be an object";
            return false;
        }
        std::string name;
        for (const char* key : {"name", "displayName", "m_Name"}) {
            if (item.contains(key) && item[key].is_string()) {
                name = item[key].get<std::string>();
                break;
            }
        }
        std::string comparison = "equal";
        for (const char* key : {"comparison", "m_Comparison"}) {
            if (item.contains(key)) {
                comparison = switchCaseComparisonText(item[key]);
                break;
            }
        }
        double threshold = 0.0;
        for (const char* key : {"threshold", "m_Threshold"}) {
            if (!item.contains(key)) {
                continue;
            }
            if (item[key].is_number()) {
                threshold = item[key].get<double>();
            } else if (item[key].is_string()) {
                threshold = std::strtod(item[key].get_ref<const std::string&>().c_str(), nullptr);
            }
            break;
        }
        if (!first) {
            output << ';';
        }
        first = false;
        output << name << '|' << comparison << '|' << threshold;
    }
    encoded = output.str();
    return true;
}

bool applyNodeSettings(NodeInstance& node, const Json& settings, CommandResult& result) {
    if (!settings.is_object()) {
        return fail(result, kErrorInvalidJson, "settings must be an object");
    }
    for (const auto& [key, value] : settings.items()) {
        if (key == "precision") {
            if (!value.is_string()) {
                return fail(result, kErrorInvalidJson, "node precision must be a string");
            }
            const auto parsed = precisionFromString(value.get<std::string>());
            if (!parsed) {
                return fail(result, kErrorInvalidValue, "unknown node precision");
            }
            node.precision = *parsed;
            continue;
        }
        if (key == "cases" && (value.is_array() || value.is_object())) {
            std::string encoded;
            std::string error;
            if (!encodeSwitchCasesJson(value, encoded, error)) {
                return fail(result, kErrorInvalidJson, error);
            }
            node.settings.insert_or_assign(
                key, Value::makeString(ValueType::String, std::move(encoded)));
            continue;
        }
        const Value* existing = node.setting(key);
        std::string error;
        auto parsed = detail::parseValue(value, existing == nullptr ? std::nullopt : std::optional<ValueType>{existing->type}, &error);
        if (!parsed) {
            return fail(result, kErrorTypeMismatch, "invalid node setting " + key + ": " + error);
        }
        node.settings.insert_or_assign(key, std::move(*parsed));
    }
    return true;
}

void eraseLayoutNode(DocumentState& state, NodeId id) {
    state.layout.nodes.erase(std::remove_if(state.layout.nodes.begin(), state.layout.nodes.end(),
                                            [id](const NodeLayout& node) { return node.id == id; }),
                             state.layout.nodes.end());
}

void eraseLayoutGroup(DocumentState& state, int id) {
    state.layout.groups.erase(std::remove_if(state.layout.groups.begin(), state.layout.groups.end(),
                                             [id](const GroupLayout& group) { return group.id == id; }),
                              state.layout.groups.end());
}

void eraseLayoutNote(DocumentState& state, int id) {
    state.layout.notes.erase(std::remove_if(state.layout.notes.begin(), state.layout.notes.end(),
                                            [id](const NoteLayout& note) { return note.id == id; }),
                             state.layout.notes.end());
}

std::string propertyRef(const NodeInstance& node) {
    for (const char* key : {"property", "propertyRef", "refName"}) {
        if (const Value* value = node.setting(key); value != nullptr) {
            if (const std::string* text = value->asString(); text != nullptr && !text->empty()) {
                return *text;
            }
        }
    }
    return {};
}

bool validAssetName(const std::string& name) {
    if (name.empty() || name == "." || name == "..") {
        return false;
    }
    for (unsigned char character : name) {
        if (character < 0x20 || character == '/' || character == '\\' || character == ':' ||
            character == '*' || character == '?' || character == '"' || character == '<' ||
            character == '>' || character == '|') {
            return false;
        }
    }
    return true;
}

bool parseSelection(const Json& command, const Graph& graph, const NodeRegistry& registry,
                    std::vector<NodeId>& selection, CommandResult& result) {
    if (command.contains("selection")) {
        if (!command["selection"].is_array()) {
            return fail(result, kErrorInvalidJson, "selection must be an array");
        }
        for (const Json& value : command["selection"]) {
            if (!value.is_number_integer() && !value.is_number_unsigned()) {
                return fail(result, kErrorInvalidJson, "selection must contain integers");
            }
            const NodeId id = value.get<NodeId>();
            if (id < 0) {
                return fail(result, kErrorInvalidValue, "selection node ids must be non-negative");
            }
            selection.push_back(id);
        }
    } else {
        for (const NodeInstance& node : graph.nodes) {
            const NodeDef* definition = registry.find(node.type);
            if (definition != nullptr && !definition->blockNode && node.type != "SubGraphOutput") {
                selection.push_back(node.id);
            }
        }
    }
    if (selection.empty()) {
        return fail(result, kErrorInvalidValue, "selection must contain at least one node");
    }
    std::set<NodeId> unique;
    for (NodeId id : selection) {
        const NodeInstance* node = graph.findNode(id);
        if (node == nullptr) {
            return fail(result, kEditorNotFound, "node not found: " + std::to_string(id));
        }
        const NodeDef* definition = registry.find(node->type);
        if (definition != nullptr && definition->blockNode) {
            return fail(result, kErrorTargetUnsupported, "block nodes cannot be moved into a subgraph");
        }
        if (node->type == "SubGraphOutput") {
            return fail(result, kErrorTargetUnsupported,
                        "SubGraphOutput nodes cannot be nested in a subgraph selection");
        }
        if (!unique.insert(id).second) {
            return fail(result, kErrorInvalidValue, "selection contains a duplicate node");
        }
    }
    return true;
}

std::string uniquePropertyRef(const Graph& graph, int index) {
    std::string ref = "_Input" + std::to_string(index);
    while (graph.findProperty(ref) != nullptr) {
        ref += "_";
    }
    return ref;
}

std::string uniquePropertyName(const Graph& graph, int index) {
    std::string name = "Input " + std::to_string(index);
    for (const Property& property : graph.properties) {
        if (property.name == name) {
            name += "_";
        }
    }
    return name;
}

std::string uniqueOutputName(const Graph& graph, int index) {
    std::string name = "Out " + std::to_string(index);
    for (const SubGraphOutput& output : graph.outputs) {
        if (output.name == name) {
            name += "_";
        }
    }
    return name;
}

bool refreshSubGraphNode(DocumentState& state, NodeInstance& node);

bool createSubgraphFromSelection(DocumentState& state, const Json& command, CommandResult& result,
                                 bool& structural, Json& extra, std::set<NodeId>& affected) {
    std::string name;
    if (!getString(command, "name", name, result)) {
        return false;
    }
    if (!validAssetName(name)) {
        return fail(result, kErrorInvalidValue, "subgraph name is not a valid asset name");
    }

    std::vector<NodeId> selection;
    if (!parseSelection(command, state.graph, state.registry, selection, result)) {
        return false;
    }

    std::set<NodeId> selected(selection.begin(), selection.end());
    Graph subgraph;
    subgraph.kind = GraphKind::SubGraph;
    subgraph.name = name;
    subgraph.defaultGraphPrecision = state.graph.defaultGraphPrecision;
    subgraph.defaultPrecision = state.graph.defaultPrecision;

    std::set<std::string> copiedProperties;
    for (NodeId id : selection) {
        const NodeInstance* node = state.graph.findNode(id);
        const std::string ref = propertyRef(*node);
        if (!ref.empty() && copiedProperties.insert(ref).second) {
            if (const Property* property = state.graph.findProperty(ref)) {
                subgraph.properties.push_back(*property);
            }
        }
    }

    std::set<std::string> copiedCategories;
    const auto copyCategory = [&](const std::string& categoryName) {
        std::vector<std::string> pending{categoryName};
        while (!pending.empty()) {
            std::string name = std::move(pending.back());
            pending.pop_back();
            if (name.empty() || !copiedCategories.insert(name).second) {
                continue;
            }
            if (const Category* category = state.graph.findCategory(name)) {
                subgraph.categories.push_back(*category);
                for (const std::string& child : category->children) {
                    pending.push_back(child);
                }
            }
        }
    };
    for (const Property& property : subgraph.properties) {
        copyCategory(property.category);
    }

    std::set<std::string> copiedDropdowns;
    for (NodeId id : selection) {
        const NodeInstance* node = state.graph.findNode(id);
        for (const auto& [key, value] : node->settings) {
            std::string ref;
            if (key == "dropdown" || key == "dropdownRef") {
                if (const std::string* text = value.asString()) {
                    ref = *text;
                }
            } else if (key.starts_with("dropdown.")) {
                ref = key.substr(std::string("dropdown.").size());
            }
            if (!ref.empty() && copiedDropdowns.insert(ref).second) {
                if (const Dropdown* dropdown = state.graph.findDropdown(ref)) {
                    subgraph.dropdowns.push_back(*dropdown);
                    copyCategory(dropdown->category);
                }
            }
        }
    }

    std::set<std::string> copiedKeywords;
    for (NodeId id : selection) {
        const NodeInstance* node = state.graph.findNode(id);
        if (node->type != "Keyword") {
            continue;
        }
        std::string ref;
        for (const char* key : {"keyword", "keywordRef", "refName"}) {
            if (const Value* value = node->setting(key)) {
                if (const std::string* text = value->asString(); text != nullptr && !text->empty()) {
                    ref = *text;
                    break;
                }
            }
        }
        if (!ref.empty() && copiedKeywords.insert(ref).second) {
            if (const Keyword* keyword = state.graph.findKeyword(ref)) {
                subgraph.keywords.push_back(*keyword);
                copyCategory(keyword->category);
            }
        }
    }

    for (NodeId id : selection) {
        NodeInstance copy = *state.graph.findNode(id);
        for (SlotInstance& slot : copy.slots) {
            if (!slot.isInput()) {
                continue;
            }
            slot.connected = false;
            if (slot.state.mode == SlotMode::Connected) {
                slot.state.mode = slot.state.value ? SlotMode::Literal : SlotMode::Default;
            }
        }
        std::string error;
        if (!subgraph.addNode(std::move(copy), &error)) {
            return fail(result, kErrorInvalidValue, "cannot create subgraph node: " + error);
        }
    }

    struct BoundaryInput {
        Edge edge;
        std::string name;
    };
    struct BoundaryOutput {
        NodeId sourceNode = kInvalidNode;
        SlotId sourceSlot = kInvalidSlot;
        std::vector<Edge> consumers;
        SubGraphOutput output;
    };

    std::vector<BoundaryInput> inputs;
    std::vector<BoundaryOutput> outputs;
    std::map<std::pair<NodeId, SlotId>, std::size_t> outputIndex;
    constexpr std::size_t kMaxBoundary = 16;

    for (const Edge& edge : state.graph.edges) {
        const bool fromSelected = selected.contains(edge.fromNode);
        const bool toSelected = selected.contains(edge.toNode);
        if (fromSelected && toSelected) {
            std::string error;
            if (!subgraph.addEdge(edge, &error)) {
                return fail(result, kErrorInvalidEdge, "cannot copy subgraph edge: " + error);
            }
            continue;
        }
        if (!fromSelected && toSelected) {
            if (inputs.size() >= kMaxBoundary) {
                return fail(result, kErrorTargetUnsupported,
                            "selection exposes more than sixteen subgraph inputs");
            }
            const SlotInstance* sourceSlot = state.graph.findSlot(edge.fromNode, edge.fromSlot);
            const SlotInstance* destinationSlot = state.graph.findSlot(edge.toNode, edge.toSlot);
            if (sourceSlot == nullptr || destinationSlot == nullptr) {
                return fail(result, kErrorInvalidEdge, "boundary edge slot not found");
            }
            BoundaryInput input;
            input.edge = edge;
            input.name = uniquePropertyName(subgraph, static_cast<int>(inputs.size()) + 1);
            const std::string ref =
                uniquePropertyRef(subgraph, static_cast<int>(inputs.size()) + 1);
            Property property;
            property.name = input.name;
            property.refName = ref;
            property.type = valueTypeOf(sourceSlot->concreteType);
            if (const auto fallback = defaultValueFor(property.type)) {
                property.defaultValue = *fallback;
            }
            std::string error;
            if (!subgraph.addProperty(property, &error)) {
                return fail(result, kErrorInvalidValue, "cannot create subgraph input: " + error);
            }
            const NodeId propertyNodeId = subgraph.nextNodeId();
            NodeInstance propertyNode = state.registry.instantiate("Property", propertyNodeId);
            propertyNode.setSetting("property", Value::makeString(ValueType::String, ref));
            if (!subgraph.addNode(std::move(propertyNode), &error)) {
                return fail(result, kErrorInvalidValue, "cannot create subgraph input node: " + error);
            }
            if (!subgraph.addEdge({propertyNodeId, 0, edge.toNode, edge.toSlot}, &error)) {
                return fail(result, kErrorInvalidEdge, "cannot connect subgraph input: " + error);
            }
            inputs.push_back(std::move(input));
            continue;
        }
        if (fromSelected && !toSelected) {
            const std::pair<NodeId, SlotId> key{edge.fromNode, edge.fromSlot};
            auto found = outputIndex.find(key);
            if (found == outputIndex.end()) {
                if (outputs.size() >= kMaxBoundary) {
                    return fail(result, kErrorTargetUnsupported,
                                "selection exposes more than sixteen subgraph outputs");
                }
                const SlotInstance* sourceSlot = state.graph.findSlot(edge.fromNode, edge.fromSlot);
                if (sourceSlot == nullptr) {
                    return fail(result, kErrorInvalidEdge, "boundary edge slot not found");
                }
                BoundaryOutput output;
                output.sourceNode = edge.fromNode;
                output.sourceSlot = edge.fromSlot;
                output.output.name = uniqueOutputName(subgraph, static_cast<int>(outputs.size()) + 1);
                output.output.type = valueTypeOf(sourceSlot->concreteType);
                output.output.slot = static_cast<SlotId>(outputs.size());
                outputIndex.emplace(key, outputs.size());
                outputs.push_back(std::move(output));
                found = outputIndex.find(key);
            }
            outputs[found->second].consumers.push_back(edge);
        }
    }

    if (outputs.empty()) {
        return fail(result, kErrorInvalidValue,
                    "selection must expose at least one output for a subgraph");
    }

    const NodeId outputNodeId = subgraph.nextNodeId();
    NodeInstance outputNode = state.registry.instantiate("SubGraphOutput", outputNodeId);
    std::string outputError;
    if (!subgraph.addNode(std::move(outputNode), &outputError)) {
        return fail(result, kErrorInvalidValue, "cannot create subgraph output node: " + outputError);
    }
    for (std::size_t index = 0; index < outputs.size(); ++index) {
        if (!subgraph.addEdge({outputs[index].sourceNode, outputs[index].sourceSlot, outputNodeId,
                               static_cast<SlotId>(index)},
                              &outputError)) {
            return fail(result, kErrorInvalidEdge, "cannot connect subgraph output: " + outputError);
        }
        subgraph.outputs.push_back(outputs[index].output);
    }

    const std::filesystem::path directory = state.assetPath.parent_path() / "subgraphs";
    const std::filesystem::path path = directory / (name + ".ssubgraph.json");
    std::error_code fileError;
    if (std::filesystem::exists(path, fileError)) {
        return fail(result, kErrorInvalidValue, "subgraph asset already exists: " + path.string());
    }
    std::filesystem::create_directories(directory, fileError);
    if (fileError) {
        return fail(result, "SG_IO", "cannot create subgraph directory: " + fileError.message());
    }
    std::string saveError;
    if (!saveGraph(path, subgraph, {}, &saveError)) {
        return fail(result, "SG_IO", "cannot save subgraph: " + saveError);
    }

    Vec2 position;
    for (NodeId id : selection) {
        position.x += state.graph.findNode(id)->position.x;
        position.y += state.graph.findNode(id)->position.y;
    }
    position.x /= static_cast<float>(selection.size());
    position.y /= static_cast<float>(selection.size());

    for (NodeId id : selection) {
        state.graph.removeNode(id);
        eraseLayoutNode(state, id);
        affected.insert(id);
    }

    const NodeId subNodeId = state.graph.nextNodeId();
    NodeInstance subNode = state.registry.instantiate("Sub-graph", subNodeId);
    subNode.position = position;
    subNode.setSetting("subgraph", Value::makeString(ValueType::String, name));
    if (!refreshSubGraphNode(state, subNode)) {
        return fail(result, kErrorInvalidValue,
                    "cannot configure subgraph node from created asset");
    }
    std::vector<SlotInstance*> subInputs = subNode.inputSlots();
    std::sort(subInputs.begin(), subInputs.end(), [](const SlotInstance* lhs, const SlotInstance* rhs) {
        return lhs->spec.id < rhs->spec.id;
    });
    if (subInputs.size() < inputs.size()) {
        return fail(result, kErrorInvalidValue,
                    "created subgraph does not expose all boundary inputs");
    }
    std::vector<SlotId> subInputIds;
    for (std::size_t index = 0; index < inputs.size(); ++index) {
        subInputs[index]->spec.name = inputs[index].name;
        subInputs[index]->spec.displayName = inputs[index].name;
        subInputIds.push_back(subInputs[index]->spec.id);
    }
    std::vector<SlotInstance*> subOutputs = subNode.outputSlots();
    std::sort(subOutputs.begin(), subOutputs.end(),
              [](const SlotInstance* lhs, const SlotInstance* rhs) {
                  return lhs->spec.id < rhs->spec.id;
              });
    if (subOutputs.size() < outputs.size()) {
        return fail(result, kErrorInvalidValue,
                    "created subgraph does not expose all boundary outputs");
    }
    std::vector<SlotId> subOutputIds;
    for (std::size_t index = 0; index < outputs.size(); ++index) {
        subOutputs[index]->spec.name = outputs[index].output.name;
        subOutputs[index]->spec.displayName = outputs[index].output.name;
        subOutputIds.push_back(subOutputs[index]->spec.id);
    }
    std::string error;
    if (!state.graph.addNode(std::move(subNode), &error)) {
        return fail(result, kErrorInvalidValue, "cannot add subgraph node: " + error);
    }
    for (std::size_t index = 0; index < inputs.size(); ++index) {
        const Edge& edge = inputs[index].edge;
        if (!state.graph.addEdge({edge.fromNode, edge.fromSlot, subNodeId, subInputIds[index]},
                                 &error)) {
            return fail(result, kErrorInvalidEdge, "cannot connect subgraph input: " + error);
        }
    }
    for (std::size_t index = 0; index < outputs.size(); ++index) {
        for (const Edge& consumer : outputs[index].consumers) {
            if (!state.graph.addEdge({subNodeId, subOutputIds[index], consumer.toNode,
                                      consumer.toSlot},
                                     &error)) {
                return fail(result, kErrorInvalidEdge, "cannot connect subgraph output: " + error);
            }
        }
    }
    addMissingLayoutEntries(state);
    affected.insert(subNodeId);
    extra["node"] = subNodeId;
    extra["path"] = path.string();
    structural = true;
    return true;
}



struct InferredCustomFunctionSlot {
    std::string name;
    ValueType type = ValueType::Float;
};

bool isHlslIdentifierStart(char character) {
    const unsigned char value = static_cast<unsigned char>(character);
    return std::isalpha(value) != 0 || character == '_';
}

bool isHlslIdentifierPart(char character) {
    const unsigned char value = static_cast<unsigned char>(character);
    return std::isalnum(value) != 0 || character == '_';
}

std::string_view trimHlslText(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())) != 0) {
        text.remove_prefix(1);
    }
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())) != 0) {
        text.remove_suffix(1);
    }
    return text;
}

std::optional<ValueType> hlslTypeToSlotType(std::string_view type) {
    std::string lower;
    lower.reserve(type.size());
    for (char character : type) {
        lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
    }
    if (lower == "void") {
        return std::nullopt;
    }
    if (lower == "float" || lower == "half" || lower == "fixed" || lower == "double") {
        return ValueType::Float;
    }
    if (lower == "int" || lower == "uint" || lower == "dword") {
        return ValueType::Integer;
    }
    if (lower == "bool") {
        return ValueType::Boolean;
    }
    if (lower == "float2" || lower == "half2" || lower == "fixed2" || lower == "int2" ||
        lower == "uint2" || lower == "bool2") {
        return ValueType::Vector2;
    }
    if (lower == "float3" || lower == "half3" || lower == "fixed3" || lower == "int3" ||
        lower == "uint3" || lower == "bool3") {
        return ValueType::Vector3;
    }
    if (lower == "float4" || lower == "half4" || lower == "fixed4" || lower == "int4" ||
        lower == "uint4" || lower == "bool4") {
        return ValueType::Vector4;
    }
    if (lower == "float2x2" || lower == "half2x2" || lower == "mat2") {
        return ValueType::Matrix2;
    }
    if (lower == "float3x3" || lower == "half3x3" || lower == "mat3") {
        return ValueType::Matrix3;
    }
    if (lower == "float4x4" || lower == "half4x4" || lower == "mat4") {
        return ValueType::Matrix4;
    }
    if (lower == "sampler2d" || lower == "texture2d") {
        return ValueType::Texture2D;
    }
    if (lower == "sampler2darray" || lower == "texture2darray") {
        return ValueType::Texture2DArray;
    }
    if (lower == "sampler3d" || lower == "texture3d") {
        return ValueType::Texture3D;
    }
    if (lower == "samplercube" || lower == "texturecube") {
        return ValueType::Cubemap;
    }
    return std::nullopt;
}

std::optional<InferredCustomFunctionSlot> parseHlslParameter(std::string_view parameter,
                                                             bool& isOutput) {
    isOutput = false;
    const std::size_t equals = parameter.find('=');
    if (equals != std::string_view::npos) {
        parameter = parameter.substr(0, equals);
    }
    parameter = trimHlslText(parameter);
    if (parameter.empty()) {
        return std::nullopt;
    }

    std::vector<std::string_view> tokens;
    std::size_t begin = 0;
    while (begin < parameter.size()) {
        while (begin < parameter.size() &&
               std::isspace(static_cast<unsigned char>(parameter[begin])) != 0) {
            ++begin;
        }
        if (begin >= parameter.size()) {
            break;
        }
        std::size_t end = begin;
        while (end < parameter.size() &&
               std::isspace(static_cast<unsigned char>(parameter[end])) == 0) {
            ++end;
        }
        tokens.push_back(parameter.substr(begin, end - begin));
        begin = end;
    }
    if (tokens.size() < 2) {
        return std::nullopt;
    }
    for (std::size_t index = 0; index + 1 < tokens.size(); ++index) {
        if (tokens[index] == "out" || tokens[index] == "inout") {
            isOutput = true;
        }
    }
    const std::string_view name = tokens.back();
    if (name.empty() || !isHlslIdentifierStart(name.front())) {
        return std::nullopt;
    }
    for (char character : name) {
        if (!isHlslIdentifierPart(character)) {
            return std::nullopt;
        }
    }
    const auto type = hlslTypeToSlotType(tokens[tokens.size() - 2]);
    if (!type) {
        return std::nullopt;
    }
    return InferredCustomFunctionSlot{std::string(name), *type};
}

std::optional<std::pair<std::string, std::string>> inferCustomFunctionSlots(
    std::string_view hlsl, const std::string& functionName) {
    std::size_t search = 0;
    while (search < hlsl.size()) {
        const std::size_t position = hlsl.find(functionName, search);
        if (position == std::string_view::npos) {
            return std::nullopt;
        }
        const bool validBefore =
            position == 0 || !isHlslIdentifierPart(hlsl[position - 1]);
        std::size_t open = position + functionName.size();
        while (open < hlsl.size() &&
               std::isspace(static_cast<unsigned char>(hlsl[open])) != 0) {
            ++open;
        }
        if (!validBefore || open >= hlsl.size() || hlsl[open] != '(') {
            search = position + functionName.size();
            continue;
        }

        int depth = 0;
        std::size_t close = open;
        for (; close < hlsl.size(); ++close) {
            if (hlsl[close] == '(') {
                ++depth;
            } else if (hlsl[close] == ')') {
                --depth;
                if (depth == 0) {
                    break;
                }
            }
        }
        if (close >= hlsl.size()) {
            return std::nullopt;
        }

        std::vector<InferredCustomFunctionSlot> inputs;
        std::vector<InferredCustomFunctionSlot> outputs;
        std::string_view parameters = hlsl.substr(open + 1, close - open - 1);
        std::size_t parameterBegin = 0;
        int parameterDepth = 0;
        for (std::size_t index = 0; index <= parameters.size(); ++index) {
            const bool atEnd = index == parameters.size();
            if (!atEnd && parameters[index] == '(') {
                ++parameterDepth;
            } else if (!atEnd && parameters[index] == ')') {
                --parameterDepth;
            }
            if (!atEnd && (parameters[index] != ',' || parameterDepth != 0)) {
                continue;
            }
            bool isOutput = false;
            const auto parsed =
                parseHlslParameter(parameters.substr(parameterBegin, index - parameterBegin),
                                   isOutput);
            if (parsed) {
                if (isOutput) {
                    outputs.push_back(*parsed);
                } else {
                    inputs.push_back(*parsed);
                }
            }
            parameterBegin = index + 1;
        }
        if (outputs.empty()) {
            return std::nullopt;
        }
        const auto encode = [](const std::vector<InferredCustomFunctionSlot>& slots) {
            std::string result;
            for (const InferredCustomFunctionSlot& slot : slots) {
                if (!result.empty()) {
                    result += ';';
                }
                result += slot.name;
                result += '|';
                result += toString(slot.type);
            }
            return result;
        };
        return std::make_pair(encode(inputs), encode(outputs));
    }
    return std::nullopt;
}

std::filesystem::path findShadersRoot(std::filesystem::path start) {
    while (!start.empty()) {
        std::error_code error;
        if (std::filesystem::is_directory(start / "shaders", error)) {
            return start;
        }
        const std::filesystem::path parent = start.parent_path();
        if (parent == start) {
            break;
        }
        start = parent;
    }
    return {};
}

bool createCustomFunctionAsset(DocumentState& state, const Json& command, CommandResult& result,
                               bool& structural, Json& extra, std::set<NodeId>& affected) {
    std::string name;
    std::string hlsl;
    if (!getString(command, "name", name, result) ||
        !getString(command, "hlsl", hlsl, result)) {
        return false;
    }
    if (!validAssetName(name) || !isIdentifier(name)) {
        return fail(result, kErrorInvalidValue, "custom function name is not a valid identifier");
    }
    if (hlsl.empty()) {
        return fail(result, kErrorInvalidValue, "custom function hlsl must not be empty");
    }

    const std::filesystem::path root = findShadersRoot(state.assetPath.parent_path());
    if (root.empty()) {
        return fail(result, kEditorNotFound, "cannot locate a shaders directory for custom functions");
    }
    const std::filesystem::path relative = std::filesystem::path("custom-functions") / (name + ".hlsl");
    const std::filesystem::path path = root / "shaders" / relative;
    std::error_code fileError;
    if (std::filesystem::exists(path, fileError)) {
        return fail(result, kErrorInvalidValue,
                    "custom function asset already exists: " + path.string());
    }
    std::filesystem::create_directories(path.parent_path(), fileError);
    if (fileError) {
        return fail(result, "SG_IO", "cannot create custom function directory: " + fileError.message());
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        return fail(result, "SG_IO", "cannot open custom function asset for writing");
    }
    file.write(hlsl.data(), static_cast<std::streamsize>(hlsl.size()));
    if (!file) {
        return fail(result, "SG_IO", "cannot write custom function asset");
    }
    Vec2 position;
    if (!getVec2(command, "position", position, result, false)) {
        return false;
    }
    if (!command.contains("position")) {
        position = {80.0f, 80.0f};
        for (const NodeInstance& node : state.graph.nodes) {
            position.x = std::max(position.x, node.position.x + 320.0f);
        }
    }
    const NodeId nodeId = state.graph.nextNodeId();
    NodeInstance node = state.registry.instantiate("Custom Function", nodeId, position);
    node.setSetting("sourceType", Value::makeString(ValueType::String, "file"));
    node.setSetting("functionName", Value::makeString(ValueType::String, name));
    node.setSetting("functionSource",
                   Value::makeString(ValueType::String, relative.generic_string()));
    const auto inferred = inferCustomFunctionSlots(hlsl, name);
    node.setSetting("inputSlots",
                   Value::makeString(ValueType::String, inferred ? inferred->first : ""));
    node.setSetting("outputSlots",
                   Value::makeString(ValueType::String, inferred ? inferred->second : "Out|vector4"));
    if (const NodeDef* definition = state.registry.find("Custom Function");
        definition != nullptr && definition->updateSlots &&
        !definition->updateSlots(state.graph, node)) {
        return fail(result, kErrorInvalidValue, "cannot configure custom function node");
    }
    std::string nodeError;
    if (!state.graph.addNode(std::move(node), &nodeError)) {
        return fail(result, kErrorInvalidValue, "cannot add custom function node: " + nodeError);
    }
    addMissingLayoutEntries(state);
    structural = true;
    affected.insert(nodeId);
    extra["path"] = path.string();
    extra["functionSource"] = relative.generic_string();
    extra["node"] = nodeId;
    return true;
}


bool syncSubGraphOutputs(Graph& graph) {
    if (graph.kind != GraphKind::SubGraph) {
        return false;
    }

    std::map<SlotId, std::string> existingNames;
    for (const SubGraphOutput& output : graph.outputs) {
        if (!output.name.empty()) {
            existingNames.emplace(output.slot, output.name);
        }
    }

    std::vector<SubGraphOutput> outputs;
    const NodeInstance* outputNode = nullptr;
    for (const NodeInstance& node : graph.nodes) {
        if (node.type == "SubGraphOutput") {
            outputNode = &node;
            break;
        }
    }
    if (outputNode != nullptr) {
        std::vector<const SlotInstance*> slots;
        for (const SlotInstance& slot : outputNode->slots) {
            if (slot.isInput()) {
                slots.push_back(&slot);
            }
        }
        std::sort(slots.begin(), slots.end(), [](const SlotInstance* lhs, const SlotInstance* rhs) {
            return lhs->spec.id < rhs->spec.id;
        });
        for (std::size_t index = 0; index < slots.size(); ++index) {
            const SlotInstance* slot = slots[index];
            const Edge* edge = graph.incomingEdge(outputNode->id, slot->spec.id);
            if (edge == nullptr) {
                continue;
            }
            const SlotInstance* source = graph.findSlot(edge->fromNode, edge->fromSlot);
            if (source == nullptr) {
                continue;
            }
            SubGraphOutput output;
            output.slot = slot->spec.id;
            const auto existing = existingNames.find(output.slot);
            output.name = existing != existingNames.end()
                              ? existing->second
                              : "Out " + std::to_string(index + 1);
            const ConcreteValueType sourceType =
                source->concreteType == ConcreteValueType::External ? slot->concreteType
                                                                    : source->concreteType;
            output.type = valueTypeOf(sourceType);
            outputs.push_back(std::move(output));
        }
    }

    if (outputs.size() == graph.outputs.size()) {
        bool same = true;
        for (std::size_t index = 0; index < outputs.size(); ++index) {
            if (outputs[index].name != graph.outputs[index].name ||
                outputs[index].type != graph.outputs[index].type ||
                outputs[index].slot != graph.outputs[index].slot) {
                same = false;
                break;
            }
        }
        if (same) {
            return false;
        }
    }
    graph.outputs = std::move(outputs);
    return true;
}

bool isSubGraphNodeType(std::string_view type) {
    return type == "Sub-graph" || type == "SubGraph" || type == "Sub Graph" ||
           type == "SubGraphNode" || type == "Subgraph";
}

bool refreshSubGraphNode(DocumentState& state, NodeInstance& node) {
    if (!isSubGraphNodeType(node.type)) {
        return false;
    }
    const Value* setting = node.setting("subgraph");
    if (setting == nullptr || setting->asString() == nullptr || setting->asString()->empty()) {
        return false;
    }
    const std::string name = *setting->asString();
    const std::filesystem::path directory = state.assetPath.parent_path();
    if (directory.empty()) {
        return false;
    }
    sg::SubGraphLibrary library;
    std::string error;
    if (!sg::loadSubGraphs(directory, state.registry, library, &error)) {
        return false;
    }
    const Graph* asset = library.find(name);
    if (asset == nullptr) {
        return false;
    }

    std::vector<const SlotInstance*> oldInputs;
    std::vector<const SlotInstance*> oldOutputs;
    std::set<SlotId> reserved;
    for (const SlotInstance& slot : node.slots) {
        reserved.insert(slot.spec.id);
        if (slot.isInput()) {
            oldInputs.push_back(&slot);
        } else {
            oldOutputs.push_back(&slot);
        }
    }
    const auto byId = [](const SlotInstance* lhs, const SlotInstance* rhs) {
        return lhs->spec.id < rhs->spec.id;
    };
    std::sort(oldInputs.begin(), oldInputs.end(), byId);
    std::sort(oldOutputs.begin(), oldOutputs.end(), byId);
    std::map<std::string, SlotId, std::less<>> oldInputIds;
    for (const SlotInstance* slot : oldInputs) {
        oldInputIds.emplace(slot->spec.name, slot->spec.id);
    }
    std::map<std::string, SlotId, std::less<>> oldOutputIds;
    for (const SlotInstance* slot : oldOutputs) {
        oldOutputIds.emplace(slot->spec.name, slot->spec.id);
    }

    std::vector<SlotInstance> slots;
    std::set<SlotId> used;
    const auto allocateId = [&](SlotId start) {
        SlotId id = start;
        while (reserved.contains(id) || used.contains(id)) {
            ++id;
        }
        used.insert(id);
        return id;
    };

    for (std::size_t index = 0; index < asset->properties.size(); ++index) {
        const Property& property = asset->properties[index];
        SlotSpec spec;
        spec.name = property.name.empty() ? property.refName : property.name;
        SlotId id = kInvalidSlot;
        const auto oldInput = oldInputIds.find(spec.name);
        if (oldInput != oldInputIds.end()) {
            id = oldInput->second;
            oldInputIds.erase(oldInput);
        } else {
            id = allocateId(0);
        }
        used.insert(id);
        spec.id = id;
        spec.displayName = spec.name;
        spec.direction = SlotDirection::Input;
        spec.type = property.type;
        spec.defaultValue = property.defaultValue;
        SlotInstance slot;
        const auto old = std::find_if(oldInputs.begin(), oldInputs.end(),
                                      [id](const SlotInstance* item) {
                                          return item->spec.id == id;
                                      });
        if (old != oldInputs.end()) {
            slot = **old;
        } else {
            slot = makeSlotInstance(spec);
        }
        slot.spec = spec;
        slot.connected = state.graph.incomingEdge(node.id, id) != nullptr;
        if (!slot.connected && slot.state.mode == SlotMode::Connected) {
            slot.state.mode = slot.state.value ? SlotMode::Literal : SlotMode::Default;
        }
        slots.push_back(std::move(slot));
    }

    for (std::size_t index = 0; index < asset->outputs.size(); ++index) {
        const SubGraphOutput& output = asset->outputs[index];
        SlotSpec spec;
        spec.name = output.name.empty() ? "Out " + std::to_string(index + 1) : output.name;
        SlotId id = kInvalidSlot;
        const auto oldOutput = oldOutputIds.find(spec.name);
        if (oldOutput != oldOutputIds.end()) {
            id = oldOutput->second;
            oldOutputIds.erase(oldOutput);
        } else {
            id = allocateId(100);
        }
        used.insert(id);
        spec.id = id;
        spec.displayName = spec.name;
        spec.direction = SlotDirection::Output;
        spec.type = output.type;
        SlotInstance slot;
        const auto old = std::find_if(oldOutputs.begin(), oldOutputs.end(),
                                      [id](const SlotInstance* item) {
                                          return item->spec.id == id;
                                      });
        if (old != oldOutputs.end()) {
            slot = **old;
        } else {
            slot = makeSlotInstance(spec);
        }
        slot.spec = spec;
        slot.connected = false;
        slots.push_back(std::move(slot));
    }

    bool changed = true;
    if (slots.size() == node.slots.size()) {
        bool same = true;
        for (std::size_t index = 0; index < slots.size(); ++index) {
            const SlotSpec& lhs = slots[index].spec;
            const SlotSpec& rhs = node.slots[index].spec;
            if (lhs.id != rhs.id || lhs.name != rhs.name || lhs.direction != rhs.direction ||
                lhs.type != rhs.type || lhs.defaultValue != rhs.defaultValue) {
                same = false;
                break;
            }
        }
        if (same) {
            changed = false;
        }
    }

    std::set<SlotId> validInputs;
    std::set<SlotId> validOutputs;
    for (const SlotInstance& slot : slots) {
        if (slot.isInput()) {
            validInputs.insert(slot.spec.id);
        } else {
            validOutputs.insert(slot.spec.id);
        }
    }
    std::vector<Edge> invalidEdges;
    for (const Edge& edge : state.graph.edges) {
        if ((edge.toNode == node.id && !validInputs.contains(edge.toSlot)) ||
            (edge.fromNode == node.id && !validOutputs.contains(edge.fromSlot))) {
            invalidEdges.push_back(edge);
        }
    }
    for (const Edge& edge : invalidEdges) {
        state.graph.removeEdge(edge);
        changed = true;
    }

    node.slots = std::move(slots);
    return changed;
}

void refreshKeywordNodes(DocumentState& state, std::string_view refName,
                         std::set<NodeId>& affected) {
    const NodeDef* definition = state.registry.find("Keyword");
    if (definition == nullptr || definition->updateSlots == nullptr) {
        return;
    }
    for (NodeInstance& node : state.graph.nodes) {
        if (node.type != "Keyword") {
            continue;
        }
        std::string ref;
        for (const char* key : {"keyword", "keywordRef", "refName"}) {
            if (const Value* value = node.setting(key)) {
                if (const std::string* text = value->asString();
                    text != nullptr && !text->empty()) {
                    ref = *text;
                    break;
                }
            }
        }
        if (ref == refName && definition->updateSlots(state.graph, node)) {
            affected.insert(node.id);
        }
    }
}

bool applyOne(DocumentState& state, const Json& command, CommandResult& result, bool& structural,
              bool& layoutChanged, Json& extra, std::set<NodeId>& affected);

} // namespace

#include "editor_commands.inl"

void refreshSubGraphNodes(DocumentState& state) {
    for (NodeInstance& node : state.graph.nodes) {
        refreshSubGraphNode(state, node);
    }
    syncSubGraphOutputs(state.graph);
}

bool applyCommands(DocumentState& state, std::string_view requestJson, CommandResult& result) {
    Json request;
    try {
        request = Json::parse(requestJson.begin(), requestJson.end());
    } catch (const std::exception& exception) {
        return fail(result, kErrorInvalidJson, exception.what());
    }
    if (!request.is_object()) {
        return fail(result, kErrorInvalidJson, "request must be an object");
    }
    if (request.contains("baseRevision")) {
        int baseRevision = 0;
        if (!getInteger(request, "baseRevision", baseRevision, result)) {
            return false;
        }
        if (baseRevision < 0 || static_cast<std::uint64_t>(baseRevision) != state.revision) {
            result.code = "SG_STALE_REVISION";
            result.message = "baseRevision does not match the current revision";
            return false;
        }
    }
    if (!request.contains("commands") || !request["commands"].is_array()) {
        return fail(result, kErrorInvalidJson, "commands must be an array");
    }
    const Json& commands = request["commands"];
    if (commands.size() > 512) {
        return fail(result, kErrorInvalidValue, "command batch exceeds 512 commands");
    }
    bool atomic = true;
    if (request.contains("atomic")) {
        if (!request["atomic"].is_boolean()) {
            return fail(result, kErrorInvalidJson, "atomic must be a boolean");
        }
        atomic = request["atomic"].get<bool>();
    }

    Snapshot backup;
    backup.graph = state.graph;
    backup.layout = state.layout;
    const bool dirtyStructural = state.structuralDirty;
    const bool dirtyLayout = state.layoutDirty;

    int applied = 0;
    bool structural = false;
    bool layoutChanged = false;
    Json extra = Json::object();
    std::set<NodeId> affected;
    for (const Json& command : commands) {
        if (!command.is_object()) {
            if (atomic) {
                state.graph = backup.graph;
                state.layout = backup.layout;
                state.structuralDirty = dirtyStructural;
                state.layoutDirty = dirtyLayout;
                validateState(state);
                result.applied = 0;
            }
            return fail(result, kErrorInvalidJson, "command must be an object");
        }
        bool commandStructural = false;
        bool commandLayout = false;
        Json commandExtra = Json::object();
        std::set<NodeId> commandAffected;
        if (!applyOne(state, command, result, commandStructural, commandLayout, commandExtra,
                      commandAffected)) {
            if (atomic) {
                state.graph = backup.graph;
                state.layout = backup.layout;
                state.structuralDirty = dirtyStructural;
                state.layoutDirty = dirtyLayout;
                validateState(state);
                result.applied = 0;
                result.diagnostics = state.diagnostics;
            } else {
                if (structural) {
                    syncSubGraphOutputs(state.graph);
                    if (state.history.size() >= 200) {
                        state.history.erase(state.history.begin());
                    }
                    state.history.push_back(std::move(backup));
                    state.redo.clear();
                    state.structuralDirty = true;
                }
                if (layoutChanged) {
                    state.layoutDirty = true;
                }
                if (structural || layoutChanged) {
                    ++state.revision;
                    state.layout.revision = state.revision;
                    validateState(state);
                }
                result.applied = applied;
                result.diagnostics = state.diagnostics;
            }
            return false;
        }
        structural = structural || commandStructural;
        layoutChanged = layoutChanged || commandLayout;
        affected.insert(commandAffected.begin(), commandAffected.end());
        for (const auto& [key, value] : commandExtra.items()) {
            extra[key] = value;
        }
        ++applied;
    }

    if (structural) {
        syncSubGraphOutputs(state.graph);
        if (state.history.size() >= 200) {
            state.history.erase(state.history.begin());
        }
        state.history.push_back(std::move(backup));
        state.redo.clear();
        state.structuralDirty = true;
    }
    if (layoutChanged) {
        state.layoutDirty = true;
    }
    if (structural || layoutChanged) {
        ++state.revision;
        state.layout.revision = state.revision;
        validateState(state);
    }

    Json data;
    data["applied"] = applied;
    data["dirty"] = state.structuralDirty || state.layoutDirty;
    data["affected"] = Json::array();
    for (NodeId id : affected) {
        data["affected"].push_back(id);
    }
    data["diagnostics"] = Json::parse(serializeDiagnostics(state.diagnostics));
    for (const auto& [key, value] : extra.items()) {
        data[key] = value;
    }
    result.ok = true;
    result.code.clear();
    result.message.clear();
    result.applied = applied;
    result.diagnostics = state.diagnostics;
    result.dataJson = data.dump();
    return true;
}

} // namespace sg::editor
