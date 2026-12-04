#include "compile/compile_internal.h"
#include "nodes/custom_function.h"
#include "sg/concretize.h"
#include "sg/node_library.h"
#include "sg/serialize.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace {

sg::detail::EmittedGraph emitGraph(const sg::NodeRegistry& registry, sg::Graph& graph) {
    REQUIRE(sg::concretize(graph, registry).ok);
    const sg::detail::TargetSpec* target = sg::detail::findTarget("lit");
    REQUIRE(target != nullptr);
    sg::detail::ActiveGraph active = sg::detail::collectActiveNodes(graph, registry, *target);
    sg::detail::PropertySet properties = sg::detail::collectProperties(graph, active, *target);
    REQUIRE(properties.ok);
    sg::detail::KeywordSet keywords =
        sg::detail::collectKeywords(graph, *target, sg::VariantPolicy::Used, 64);
    REQUIRE(keywords.ok);
    REQUIRE(keywords.variants.size() == 1);
    return sg::detail::emitSurface(graph, registry, active, *target, properties, keywords,
                                   keywords.variants[0]);
}

sg::Graph makeGraph() {
    sg::Graph graph;
    graph.kind = sg::GraphKind::Graph;
    graph.target.id = "lit";
    return graph;
}

sg::NodeInstance floatNode(const sg::NodeRegistry& registry, sg::NodeId id, float value) {
    sg::NodeInstance node = registry.instantiate("Float", id);
    node.settings["value"] = sg::Value::makeFloat(value);
    return node;
}

sg::NodeInstance customNode(const sg::NodeRegistry& registry, sg::NodeId id) {
    sg::NodeInstance node = registry.instantiate("Custom Function", id);
    node.settings["sourceType"] = sg::Value::makeString(sg::ValueType::String, "string");
    node.settings["functionName"] = sg::Value::makeString(sg::ValueType::String, "HbgCustomAdd");
    node.settings["functionBody"] =
        sg::Value::makeString(sg::ValueType::String, "Out = vec3(A + B, 0.0, 0.0);");
    node.settings["inputSlots"] =
        sg::Value::makeString(sg::ValueType::String, "A|float;B|float");
    node.settings["outputSlots"] =
        sg::Value::makeString(sg::ValueType::String, "Out|vector3");
    return node;
}

sg::Property textureProperty(sg::ValueType type, const char* refName) {
    sg::Property property;
    property.name = refName;
    property.refName = refName;
    property.type = type;
    property.defaultValue = sg::Value::makeString(type, "tex.png");
    return property;
}

} // namespace

TEST_CASE("Custom Function exposes Unity Utility metadata and placeholder slots") {
    sg::NodeRegistry registry = sg::makeBuiltinNodeRegistry();
    const sg::NodeDef* definition = registry.find("Custom Function");
    REQUIRE(definition != nullptr);
    CHECK(definition->category == "Utility");
    CHECK(definition->title == "Custom Function");
    CHECK(definition->allowInMainGraph);
    CHECK(definition->allowInSubGraph);
    CHECK(definition->hasPreview);
    CHECK(definition->settings ==
          std::vector<std::string>{"sourceType", "functionName", "functionSource", "functionBody",
                                   "inputSlots", "outputSlots", "functionSourceUsePragmas"});
    CHECK(definition->synonyms == std::vector<std::string>{"code", "hlsl", "custom"});
    CHECK(static_cast<bool>(definition->updateSlots));
    REQUIRE(definition->slots.size() == 32);
    CHECK(definition->slots.front().id == 0);
    CHECK(definition->slots.front().hidden);
    CHECK(definition->slots[16].id == 100);
    CHECK(static_cast<int>(definition->slots[16].direction) ==
          static_cast<int>(sg::SlotDirection::Output));
    CHECK(registry.find("CustomFunction") != nullptr);
}

TEST_CASE("Custom Function emits a generated function and calls it with slot arguments") {
    const std::vector<sg::CustomFunctionSlotSpec> parsed =
        sg::parseCustomFunctionSlots("Out|vector3");
    REQUIRE(parsed.size() == 1);
    CHECK(static_cast<int>(parsed.front().type) == static_cast<int>(sg::ValueType::Vector3));
    sg::NodeRegistry registry = sg::makeBuiltinNodeRegistry();
    sg::Graph graph = makeGraph();
    REQUIRE(graph.addNode(customNode(registry, 1)));
    REQUIRE(graph.addNode(floatNode(registry, 2, 0.1f)));
    REQUIRE(graph.addNode(floatNode(registry, 3, 0.2f)));
    REQUIRE(graph.addNode(registry.instantiate("BlockBaseColor", 100)));
    REQUIRE(graph.addEdge({2, 0, 1, 0}));
    REQUIRE(graph.addEdge({3, 0, 1, 1}));
    REQUIRE(graph.addEdge({1, 100, 100, 0}));

    const sg::detail::EmittedGraph emitted = emitGraph(registry, graph);
    REQUIRE(emitted.ok);
    CHECK(emitted.source.find("void HbgCustomAdd(float A, float B, out vec3 Out)") !=
          std::string::npos);
    CHECK(emitted.source.find("Out = vec3(A + B, 0.0, 0.0);") != std::string::npos);
    CHECK(emitted.source.find("HbgCustomAdd(n2_s0, n3_s0, n1_s100);") != std::string::npos);

    const sg::NodeInstance* node = graph.findNode(1);
    REQUIRE(node != nullptr);
    REQUIRE(node->slots.size() == 3);
    CHECK(node->findSlot(0)->spec.name == "A");
    CHECK(node->findSlot(1)->spec.name == "B");
    CHECK(node->findSlot(100)->spec.name == "Out");
    CHECK(static_cast<int>(node->findSlot(100)->concreteType) ==
          static_cast<int>(sg::ConcreteValueType::Vector3));
}

TEST_CASE("Custom Function passes a texture property sampler to its generated function") {
    sg::NodeRegistry registry = sg::makeBuiltinNodeRegistry();
    sg::Graph graph = makeGraph();
    graph.properties.push_back(textureProperty(sg::ValueType::Texture2D, "_MainTex"));

    sg::NodeInstance node = registry.instantiate("Custom Function", 1);
    node.settings["sourceType"] = sg::Value::makeString(sg::ValueType::String, "string");
    node.settings["functionName"] =
        sg::Value::makeString(sg::ValueType::String, "HbgCustomTexture");
    node.settings["functionBody"] =
        sg::Value::makeString(sg::ValueType::String,
                              "Out = texture2D(Tex, vec2(0.5, 0.5)).r;");
    node.settings["inputSlots"] =
        sg::Value::makeString(sg::ValueType::String, "Tex|texture2d");
    node.settings["outputSlots"] =
        sg::Value::makeString(sg::ValueType::String, "Out|float");
    REQUIRE(graph.addNode(std::move(node)));

    sg::NodeInstance property = registry.instantiate("Property", 2);
    property.settings["property"] =
        sg::Value::makeString(sg::ValueType::String, "_MainTex");
    REQUIRE(graph.addNode(std::move(property)));
    REQUIRE(graph.addNode(registry.instantiate("BlockBaseColor", 100)));
    REQUIRE(graph.addEdge({2, 0, 1, 0}));
    REQUIRE(graph.addEdge({1, 100, 100, 0}));

    const sg::detail::EmittedGraph emitted = emitGraph(registry, graph);
    REQUIRE(emitted.ok);
    CHECK(emitted.source.find("void HbgCustomTexture(sampler2D Tex, out float Out)") !=
          std::string::npos);
    CHECK(emitted.source.find("Out = texture2D(Tex, vec2(0.5, 0.5)).r;") !=
          std::string::npos);
    CHECK(emitted.source.find("HbgCustomTexture(s_sg__MainTex, n1_s100);") !=
          std::string::npos);
}

TEST_CASE("Custom Function maps texture slot types to sampler parameters") {
    const struct {
        sg::ValueType type;
        const char* slotType;
        const char* parameterType;
    } cases[] = {
        {sg::ValueType::Texture2D, "texture2d", "sampler2D"},
        {sg::ValueType::Texture2DArray, "texture2darray", "sampler2DArray"},
        {sg::ValueType::Texture3D, "texture3d", "sampler3D"},
        {sg::ValueType::Cubemap, "cubemap", "samplerCube"},
    };

    for (const auto& test : cases) {
        CAPTURE(std::string(test.slotType));
        sg::NodeRegistry registry = sg::makeBuiltinNodeRegistry();
        sg::Graph graph = makeGraph();
        graph.properties.push_back(textureProperty(test.type, "_MainTex"));

        sg::NodeInstance node = registry.instantiate("Custom Function", 1);
        node.settings["sourceType"] = sg::Value::makeString(sg::ValueType::String, "string");
        node.settings["functionName"] =
            sg::Value::makeString(sg::ValueType::String, "HbgCustomTexture");
        node.settings["functionBody"] =
            sg::Value::makeString(sg::ValueType::String, "Out = 1.0;");
        node.settings["inputSlots"] = sg::Value::makeString(
            sg::ValueType::String, std::string("Tex|") + test.slotType);
        node.settings["outputSlots"] =
            sg::Value::makeString(sg::ValueType::String, "Out|float");
        REQUIRE(graph.addNode(std::move(node)));

        sg::NodeInstance property = registry.instantiate("Property", 2);
        property.settings["property"] =
            sg::Value::makeString(sg::ValueType::String, "_MainTex");
        REQUIRE(graph.addNode(std::move(property)));
        REQUIRE(graph.addNode(registry.instantiate("BlockBaseColor", 100)));
        REQUIRE(graph.addEdge({2, 0, 1, 0}));
        REQUIRE(graph.addEdge({1, 100, 100, 0}));

        const sg::detail::EmittedGraph emitted = emitGraph(registry, graph);
        REQUIRE(emitted.ok);
        const std::string signature =
            std::string("void HbgCustomTexture(") + test.parameterType + " Tex, out float Out)";
        CHECK(emitted.source.find(signature) != std::string::npos);
    }
}

TEST_CASE("Custom Function passes a paired sampler to its generated function") {
    sg::NodeRegistry registry = sg::makeBuiltinNodeRegistry();
    sg::Graph graph = makeGraph();
    graph.properties.push_back(textureProperty(sg::ValueType::Texture2D, "_MainTex"));

    sg::NodeInstance node = registry.instantiate("Custom Function", 1);
    node.settings["sourceType"] = sg::Value::makeString(sg::ValueType::String, "string");
    node.settings["functionName"] =
        sg::Value::makeString(sg::ValueType::String, "HbgCustomSampler");
    node.settings["functionBody"] =
        sg::Value::makeString(sg::ValueType::String,
                              "Out = texture2D(Sampler, vec2(0.5, 0.5)).r;");
    node.settings["inputSlots"] = sg::Value::makeString(
        sg::ValueType::String, "Tex|texture2d;Sampler|samplerstate");
    node.settings["outputSlots"] = sg::Value::makeString(sg::ValueType::String, "Out|float");
    REQUIRE(graph.addNode(std::move(node)));

    sg::NodeInstance property = registry.instantiate("Property", 2);
    property.settings["property"] =
        sg::Value::makeString(sg::ValueType::String, "_MainTex");
    REQUIRE(graph.addNode(std::move(property)));
    REQUIRE(graph.addNode(registry.instantiate("Sampler State", 3)));
    REQUIRE(graph.addNode(registry.instantiate("BlockBaseColor", 100)));
    REQUIRE(graph.addEdge({2, 0, 1, 0}));
    REQUIRE(graph.addEdge({3, 0, 1, 1}));
    REQUIRE(graph.addEdge({1, 100, 100, 0}));

    const sg::detail::EmittedGraph emitted = emitGraph(registry, graph);
    REQUIRE(emitted.ok);
    CHECK(emitted.source.find("void HbgCustomSampler(sampler2D Tex, sampler2D Sampler, out float Out)") !=
          std::string::npos);
    CHECK(emitted.source.find("HbgCustomSampler(s_sg__MainTex, s_sg__MainTex, n1_s100);") !=
          std::string::npos);
}

TEST_CASE("Custom Function rejects unsupported texture and sampler slots") {
    sg::NodeRegistry registry = sg::makeBuiltinNodeRegistry();

    {
        sg::Graph graph = makeGraph();
        sg::NodeInstance node = registry.instantiate("Custom Function", 1);
        node.settings["sourceType"] = sg::Value::makeString(sg::ValueType::String, "string");
        node.settings["functionName"] =
            sg::Value::makeString(sg::ValueType::String, "HbgCustomTexture");
        node.settings["functionBody"] =
            sg::Value::makeString(sg::ValueType::String, "Out = 1.0;");
        node.settings["inputSlots"] =
            sg::Value::makeString(sg::ValueType::String, "Tex|texture2d");
        node.settings["outputSlots"] =
            sg::Value::makeString(sg::ValueType::String, "Out|float");
        REQUIRE(graph.addNode(std::move(node)));
        REQUIRE(graph.addNode(registry.instantiate("BlockBaseColor", 100)));
        REQUIRE(graph.addEdge({1, 100, 100, 0}));

        const sg::detail::EmittedGraph emitted = emitGraph(registry, graph);
        CHECK_FALSE(emitted.ok);
        CHECK(std::any_of(emitted.diagnostics.begin(), emitted.diagnostics.end(),
                          [](const sg::Diagnostic& diagnostic) {
                              return diagnostic.message.find("must be connected") !=
                                     std::string::npos;
                          }));
    }

    {
        sg::Graph graph = makeGraph();
        sg::NodeInstance node = registry.instantiate("Custom Function", 1);
        node.settings["sourceType"] = sg::Value::makeString(sg::ValueType::String, "string");
        node.settings["functionName"] =
            sg::Value::makeString(sg::ValueType::String, "HbgCustomTexture");
        node.settings["functionBody"] =
            sg::Value::makeString(sg::ValueType::String, "Out = 1.0;");
        node.settings["inputSlots"] =
            sg::Value::makeString(sg::ValueType::String, "Sampler|samplerstate");
        node.settings["outputSlots"] =
            sg::Value::makeString(sg::ValueType::String, "Out|float");
        REQUIRE(graph.addNode(std::move(node)));
        REQUIRE(graph.addNode(registry.instantiate("BlockBaseColor", 100)));
        REQUIRE(graph.addEdge({1, 100, 100, 0}));

        const sg::detail::EmittedGraph emitted = emitGraph(registry, graph);
        CHECK_FALSE(emitted.ok);
        CHECK(std::any_of(emitted.diagnostics.begin(), emitted.diagnostics.end(),
                          [](const sg::Diagnostic& diagnostic) {
                              return diagnostic.message.find("SamplerState") !=
                                     std::string::npos;
                          }));
    }

    {
        sg::Graph graph = makeGraph();
        sg::NodeInstance node = registry.instantiate("Custom Function", 1);
        node.settings["sourceType"] = sg::Value::makeString(sg::ValueType::String, "string");
        node.settings["functionName"] =
            sg::Value::makeString(sg::ValueType::String, "HbgCustomTexture");
        node.settings["functionBody"] =
            sg::Value::makeString(sg::ValueType::String, "");
        node.settings["inputSlots"] =
            sg::Value::makeString(sg::ValueType::String, "A|float");
        node.settings["outputSlots"] =
            sg::Value::makeString(sg::ValueType::String, "Tex|texture2d");
        REQUIRE(graph.addNode(std::move(node)));
        REQUIRE(graph.addNode(registry.instantiate("BlockBaseColor", 100)));
        REQUIRE(graph.addEdge({1, 100, 100, 0}));

        const sg::detail::EmittedGraph emitted = emitGraph(registry, graph);
        CHECK_FALSE(emitted.ok);
        CHECK(std::any_of(emitted.diagnostics.begin(), emitted.diagnostics.end(),
                          [](const sg::Diagnostic& diagnostic) {
                              return diagnostic.message.find("texture and sampler outputs") !=
                                     std::string::npos;
                          }));
    }
}

TEST_CASE("Custom Function supports an included HLSL file source") {
    sg::NodeRegistry registry = sg::makeBuiltinNodeRegistry();
    sg::Graph graph = makeGraph();
    sg::NodeInstance node = registry.instantiate("Custom Function", 1);
    node.settings["sourceType"] = sg::Value::makeString(sg::ValueType::String, "file");
    node.settings["functionName"] = sg::Value::makeString(sg::ValueType::String, "HbgCustomFile");
    node.settings["functionSource"] =
        sg::Value::makeString(sg::ValueType::String, "shadergraph/custom_function_test.hlsl");
    node.settings["inputSlots"] =
        sg::Value::makeString(sg::ValueType::String, "A|float");
    node.settings["outputSlots"] =
        sg::Value::makeString(sg::ValueType::String, "Out|vector3");
    REQUIRE(graph.addNode(std::move(node)));
    REQUIRE(graph.addNode(floatNode(registry, 2, 0.5f)));
    REQUIRE(graph.addNode(registry.instantiate("BlockBaseColor", 100)));
    REQUIRE(graph.addEdge({2, 0, 1, 0}));
    REQUIRE(graph.addEdge({1, 100, 100, 0}));

    const sg::detail::EmittedGraph emitted = emitGraph(registry, graph);
    REQUIRE(emitted.ok);
    CHECK(emitted.source.find("#include \"shadergraph/custom_function_test.hlsl\"") !=
          std::string::npos);
    CHECK(emitted.source.find("HbgCustomFile(n2_s0, n1_s100);") != std::string::npos);
}

TEST_CASE("Custom Function emits the checked-in string and file fixtures") {
    const std::filesystem::path root(SG_ROOT);
    const std::vector<std::pair<std::string, std::string>> fixtures = {
        {"custom_function", "HbgCustomAdd"},
        {"custom_function_file", "HbgCustomFile"},
        {"custom_function_texture", "HbgCustomTexture"},
    };
    for (const auto& [name, function] : fixtures) {
        sg::NodeRegistry registry = sg::makeBuiltinNodeRegistry();
        sg::GraphLoadResult loaded = sg::loadGraph(
            root / ("tests/shadergraph/assets/" + name + ".sgraph.json"), registry);
        REQUIRE(loaded.ok);
        const sg::detail::EmittedGraph emitted = emitGraph(registry, loaded.graph);
        REQUIRE(emitted.ok);
        CHECK(emitted.source.find(function + "(") != std::string::npos);
    }
}

TEST_CASE("Custom Function file includes use the shaders whitelist") {
    const std::filesystem::path root(SG_ROOT);
    std::string error;
    CHECK(sg::detail::validateCustomFunctionInclude(
        root, "shadergraph/custom_function_test.hlsl", &error));
    CHECK_FALSE(sg::detail::validateCustomFunctionInclude(root, "../outside.hlsl", &error));
    CHECK_FALSE(sg::detail::validateCustomFunctionInclude(root, "shadergraph/missing.hlsl", &error));
    CHECK_FALSE(sg::detail::validateCustomFunctionInclude(
        root, (root / "shaders/shadergraph/custom_function_test.hlsl").string(), &error));

    sg::NodeRegistry registry = sg::makeBuiltinNodeRegistry();
    sg::Graph graph = makeGraph();
    sg::NodeInstance node = registry.instantiate("Custom Function", 1);
    node.settings["sourceType"] = sg::Value::makeString(sg::ValueType::String, "file");
    node.settings["functionName"] = sg::Value::makeString(sg::ValueType::String, "HbgCustomFile");
    node.settings["functionSource"] =
        sg::Value::makeString(sg::ValueType::String, "shadergraph/custom_function_test.hlsl");
    node.settings["inputSlots"] =
        sg::Value::makeString(sg::ValueType::String, "A|float");
    node.settings["outputSlots"] =
        sg::Value::makeString(sg::ValueType::String, "Out|vector3");
    REQUIRE(graph.addNode(std::move(node)));

    sg::detail::ActiveGraph active;
    active.order.push_back(1);
    std::vector<sg::Diagnostic> diagnostics;
    CHECK(sg::detail::validateCustomFunctionIncludes(graph, active, root, diagnostics));
    CHECK(diagnostics.empty());

    graph.findNode(1)->setSetting(
        "functionSource", sg::Value::makeString(sg::ValueType::String, "../outside.hlsl"));
    diagnostics.clear();
    CHECK_FALSE(sg::detail::validateCustomFunctionIncludes(graph, active, root, diagnostics));
    REQUIRE(diagnostics.size() == 1);
    CHECK(diagnostics.front().code == sg::kErrorTemplate);
    CHECK(diagnostics.front().node == 1);
}

TEST_CASE("Custom Function rejects an unset function name") {
    sg::NodeRegistry registry = sg::makeBuiltinNodeRegistry();
    sg::Graph graph = makeGraph();
    sg::NodeInstance node = customNode(registry, 1);
    node.settings.erase("functionName");
    REQUIRE(graph.addNode(std::move(node)));
    REQUIRE(graph.addNode(floatNode(registry, 2, 0.1f)));
    REQUIRE(graph.addNode(floatNode(registry, 3, 0.2f)));
    REQUIRE(graph.addNode(registry.instantiate("BlockBaseColor", 100)));
    REQUIRE(graph.addEdge({2, 0, 1, 0}));
    REQUIRE(graph.addEdge({3, 0, 1, 1}));
    REQUIRE(graph.addEdge({1, 100, 100, 0}));

    const sg::detail::EmittedGraph emitted = emitGraph(registry, graph);
    CHECK_FALSE(emitted.ok);
    CHECK(std::any_of(emitted.diagnostics.begin(), emitted.diagnostics.end(),
                      [](const sg::Diagnostic& diagnostic) {
                          return diagnostic.code == sg::kErrorInvalidValue &&
                                 diagnostic.message.find("function name") != std::string::npos;
                      }));
}
