#include "sg/editor.h"
#include "sg/node_library.h"
#include "sg/serialize.h"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <string>

namespace {

std::filesystem::path testRoot() {
    static const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "hbg_sg_editor_tests";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root, error);
    return root;
}

std::filesystem::path sourceGraph() {
    return std::filesystem::path(SG_ROOT) / "tests/shadergraph/assets/smoke_lit.sgraph.json";
}

std::unique_ptr<sg::editor::Document> openSource(std::string& error) {
    sg::NodeRegistry registry = sg::makeBuiltinNodeRegistry();
    return sg::editor::Document::open(sourceGraph(), registry, error);
}

std::string command(std::uint64_t revision, std::string_view body) {
    return "{\"baseRevision\":" + std::to_string(revision) + ",\"commands\":[" +
           std::string(body) + "]}";
}

} // namespace

TEST_CASE("editor document opens and round-trips graph and layout") {
    std::string error;
    auto document = openSource(error);
    REQUIRE_MESSAGE(document != nullptr, error);
    CHECK(document->revision() == 1);
    CHECK_FALSE(document->dirty());
    CHECK(document->graph().nodes.size() > 0);
    CHECK(document->layout().nodes.size() == document->graph().nodes.size());
    REQUIRE(document->graph().nodes.size() > 1);
    CHECK(document->graph().nodes.front().position.x != document->graph().nodes.back().position.x);
    CHECK(sg::editor::defaultLayoutPath(document->assetPath()).filename().string() ==
          "smoke_lit.sgraph.editor.json");

    const std::filesystem::path saved = testRoot() / "roundtrip.sgraph.json";
    REQUIRE(document->saveAs(saved, error));
    CHECK_FALSE(document->dirty());
    CHECK(std::filesystem::exists(saved));
    CHECK(std::filesystem::exists(sg::editor::defaultLayoutPath(saved)));

    const sg::NodeRegistry registry = sg::makeBuiltinNodeRegistry();
    auto reopened = sg::editor::Document::open(saved, registry, error);
    REQUIRE_MESSAGE(reopened != nullptr, error);
    CHECK(reopened->revision() == 1);
    CHECK(reopened->graph().nodes.size() == document->graph().nodes.size());
    CHECK(reopened->layout().nodes.size() == document->layout().nodes.size());
}

TEST_CASE("editor commands are atomic, revisioned, and undoable") {
    std::string error;
    auto document = openSource(error);
    REQUIRE_MESSAGE(document != nullptr, error);
    const std::size_t initialNodes = document->graph().nodes.size();
    const std::size_t initialUndo = document->canUndo() ? 1 : 0;
    CHECK(initialUndo == 0);

    sg::editor::CommandResult result = document->applyCommands(command(
        1, R"({"op":"addNode","type":"Multiply","id":100,"position":[32,48]})"));
    REQUIRE(result.ok);
    CHECK(result.applied == 1);
    CHECK(document->revision() == 2);
    CHECK(document->dirty());
    CHECK(document->graph().nodes.size() == initialNodes + 1);
    REQUIRE(document->graph().findNode(100) != nullptr);
    CHECK(document->layout().nodes.size() == document->graph().nodes.size());
    CHECK(document->canUndo());

    result = document->applyCommands(command(
        1, R"({"op":"addNode","type":"Multiply","id":101})"));
    CHECK_FALSE(result.ok);
    CHECK(result.code == "SG_STALE_REVISION");
    CHECK(document->graph().findNode(101) == nullptr);
    CHECK(document->revision() == 2);

    result = document->applyCommands(command(
        2, R"({"op":"addNode","type":"Multiply","id":101},{"op":"connect","from":{"node":101,"slot":0},"to":{"node":100,"slot":0}})"));
    CHECK_FALSE(result.ok);
    CHECK(result.code == "SG_INVALID_EDGE");
    CHECK(document->graph().findNode(101) == nullptr);
    CHECK(document->revision() == 2);
    CHECK(document->graph().nodes.size() == initialNodes + 1);

    result = document->applyCommands(command(
        2, R"({"op":"connect","from":{"node":100,"slot":2},"to":{"node":100,"slot":0}})"));
    CHECK_FALSE(result.ok);
    CHECK(result.code == "SG_CYCLE");

    REQUIRE(document->undo(error));
    CHECK(document->graph().findNode(100) == nullptr);
    CHECK(document->revision() == 3);
    CHECK(document->canRedo());
    REQUIRE(document->redo(error));
    CHECK(document->graph().findNode(100) != nullptr);
    CHECK(document->revision() == 4);
}

TEST_CASE("editor connects and edits dynamic slots") {
    std::string error;
    auto document = openSource(error);
    REQUIRE_MESSAGE(document != nullptr, error);
    const std::uint64_t revision = document->revision();
    sg::editor::CommandResult result = document->applyCommands(command(
        revision,
        R"({"op":"addNode","type":"Multiply","id":300},{"op":"addNode","type":"Add","id":301},{"op":"connect","from":{"node":300,"slot":2},"to":{"node":301,"slot":0}})"));
    REQUIRE(result.ok);
    REQUIRE(document->graph().incomingEdge(301, 0) != nullptr);
    CHECK(document->graph().incomingEdge(301, 0)->fromNode == 300);

    result = document->applyCommands(command(
        document->revision(),
        R"({"op":"setSlotValue","node":301,"slot":1,"mode":"literal","value":2.0,"concreteType":"float"})"));
    REQUIRE(result.ok);
    CHECK(static_cast<int>(document->graph().findSlot(301, 1)->state.mode) ==
          static_cast<int>(sg::SlotMode::Literal));

    result = document->applyCommands(command(
        document->revision(),
        R"({"op":"disconnect","from":{"node":300,"slot":2}})"));
    REQUIRE(result.ok);
    CHECK(document->graph().incomingEdge(301, 0) == nullptr);
}

TEST_CASE("editor commands update layout without creating structural history") {
    std::string error;
    auto document = openSource(error);
    REQUIRE_MESSAGE(document != nullptr, error);
    const sg::NodeId nodeId = document->graph().nodes.front().id;
    const sg::Vec2 original = document->graph().findNode(nodeId)->position;

    const std::uint64_t revision = document->revision();
    sg::editor::CommandResult result = document->applyCommands(command(
        revision, R"({"op":"moveNodes","nodes":[)" + std::to_string(nodeId) +
                      R"(],"delta":[10,20]})"));
    REQUIRE(result.ok);
    CHECK(document->revision() == revision + 1);
    CHECK(document->graph().findNode(nodeId)->position.x == doctest::Approx(original.x + 10.0f));
    CHECK(document->graph().findNode(nodeId)->position.y == doctest::Approx(original.y + 20.0f));
    CHECK_FALSE(document->canUndo());
    CHECK(document->dirty());

    const std::uint64_t layoutRevision = document->revision();
    result = document->applyCommands(command(
        layoutRevision, R"({"op":"setLayout","view":{"pan":[5,6],"zoom":0.75},"nodes":[]})"));
    REQUIRE(result.ok);
    CHECK(document->layout().zoom == doctest::Approx(0.75f));
    CHECK(document->layout().pan.x == doctest::Approx(5.0f));
    CHECK(document->layout().pan.y == doctest::Approx(6.0f));
}

TEST_CASE("editor refreshes Keyword slots after adding enum entries") {
    std::string error;
    auto document = openSource(error);
    REQUIRE_MESSAGE(document != nullptr, error);

    std::string entries;
    for (int index = 1; index <= 8; ++index) {
        if (!entries.empty()) {
            entries += ",";
        }
        entries += R"({"id":)" + std::to_string(index) + R"(,"displayName":"M)" +
                   std::to_string(index) + R"(","referenceName":"MODE_)" +
                   std::to_string(index) + R"("})";
    }
    sg::editor::CommandResult result = document->applyCommands(command(
        document->revision(),
        std::string(R"({"op":"addKeyword","name":"Mode","refName":"_MODE","type":"enum","entries":[)") +
            entries + "]}"));
    REQUIRE(result.ok);
    result = document->applyCommands(command(
        document->revision(),
        R"({"op":"addNode","type":"Keyword","id":50,"settings":{"keyword":"_MODE"}})"));
    REQUIRE(result.ok);
    const sg::NodeInstance* keyword = document->graph().findNode(50);
    REQUIRE(keyword != nullptr);
    CHECK(keyword->inputSlots().size() == 8);

    for (int index = 9; index <= 12; ++index) {
        const std::string request =
            std::string(R"({"op":"setKeywordEntry","refName":"_MODE","entryId":)") +
            std::to_string(index) + R"(,"field":"displayName","value":"M)" +
            std::to_string(index) + R"("})";
        result = document->applyCommands(command(document->revision(), request));
        REQUIRE(result.ok);
    }
    keyword = document->graph().findNode(50);
    REQUIRE(keyword != nullptr);
    CHECK(keyword->inputSlots().size() == 12);
    CHECK(keyword->findSlot(12) != nullptr);
    CHECK(keyword->findSlot(12)->spec.displayName == "M12");
}

TEST_CASE("editor converts Unity Switch case JSON to the encoded setting") {
    std::string error;
    auto document = openSource(error);
    REQUIRE_MESSAGE(document != nullptr, error);
    const sg::editor::CommandResult result = document->applyCommands(command(
        document->revision(),
        R"({"op":"addNode","type":"Switch","id":50,"settings":{"cases":[{"name":"Low","comparison":"less","threshold":0.25},{"name":"High","comparison":5,"threshold":0.75}]}})"));
    REQUIRE(result.ok);
    const sg::NodeInstance* node = document->graph().findNode(50);
    REQUIRE(node != nullptr);
    const sg::Value* cases = node->setting("cases");
    REQUIRE(cases != nullptr);
    REQUIRE(cases->asString() != nullptr);
    CHECK(*cases->asString() == "Low|less|0.25;High|greaterOrEqual|0.75");
    CHECK(node->inputSlots().size() == 4);
    CHECK(node->findSlot(3)->spec.displayName == "A");
    CHECK(node->findSlot(4)->spec.displayName == "B");
}

TEST_CASE("editor property, keyword, group, and note commands validate") {
    std::string error;
    auto document = openSource(error);
    REQUIRE_MESSAGE(document != nullptr, error);
    const std::uint64_t revision = document->revision();

    sg::editor::CommandResult result = document->applyCommands(command(
        revision, R"({"op":"addProperty","name":"Brightness","type":"color","default":[0.2,0.4,0.6,1.0]})"));
    REQUIRE(result.ok);
    REQUIRE(document->graph().findProperty("_Brightness") != nullptr);
    CHECK(static_cast<int>(document->graph().findProperty("_Brightness")->defaultValue.type) ==
          static_cast<int>(sg::ValueType::Color));

    result = document->applyCommands(command(
        document->revision(),
        R"({"op":"addKeyword","name":"Mode","type":"enum","default":1,"entries":[{"id":1,"displayName":"A","referenceName":"MODE_A"}]})"));
    REQUIRE(result.ok);
    REQUIRE(document->graph().findKeyword("_Mode") != nullptr);
    CHECK(document->graph().findKeyword("_Mode")->entries.size() == 1);

    result = document->applyCommands(command(
        document->revision(),
        R"({"op":"addGroup","title":"Group","position":[1,2],"size":[300,200],"nodes":[]})"));
    REQUIRE(result.ok);
    CHECK(document->graph().groups.size() == 1);

    result = document->applyCommands(command(
        document->revision(),
        R"({"op":"addNote","title":"Note","position":[4,5],"text":"hello","theme":"classic"})"));
    REQUIRE(result.ok);
    CHECK(document->graph().notes.size() == 1);
    CHECK(document->layout().notes.size() == 1);
}

TEST_CASE("editor invalid layout sidecar does not block graph load") {
    std::string error;
    const std::filesystem::path graph = testRoot() / "bad_layout.sgraph.json";
    std::filesystem::copy_file(sourceGraph(), graph);
    {
        std::ofstream layout(sg::editor::defaultLayoutPath(graph), std::ios::binary);
        layout << "{ this is not json";
    }
    const sg::NodeRegistry registry = sg::makeBuiltinNodeRegistry();
    auto document = sg::editor::Document::open(graph, registry, error);
    REQUIRE_MESSAGE(document != nullptr, error);
    CHECK_FALSE(document->layoutError().empty());
    CHECK(document->graph().nodes.size() > 0);
    CHECK_FALSE(document->dirty());
}

TEST_CASE("editor rejects malformed command batches") {
    std::string error;
    auto document = openSource(error);
    REQUIRE_MESSAGE(document != nullptr, error);
    sg::editor::CommandResult result = document->applyCommands("{");
    CHECK_FALSE(result.ok);
    CHECK(result.code == "SG_INVALID_JSON");
    result = document->applyCommands("{\"commands\":{}}");
    CHECK_FALSE(result.ok);
    CHECK(result.code == "SG_INVALID_JSON");
}


TEST_CASE("editor createSubgraph extracts selection and writes a subgraph asset") {
    const sg::NodeRegistry registry = sg::makeBuiltinNodeRegistry();
    sg::Graph source;
    source.name = "SubgraphSource";
    source.target.id = "preview";
    source.target.subTarget = "preview";
    sg::NodeInstance constant = registry.instantiate("Float", 1);
    constant.setSetting("value", sg::Value::makeFloat(0.5f));
    REQUIRE(source.addNode(std::move(constant)));
    REQUIRE(source.addNode(registry.instantiate("Multiply", 2)));
    sg::NodeInstance second = registry.instantiate("Vector4", 3);
    second.setSetting("value", sg::Value::makeVector4({0.1f, 0.2f, 0.3f, 0.4f}));
    REQUIRE(source.addNode(std::move(second)));
    REQUIRE(source.addNode(registry.instantiate("BlockBaseColor", 100)));
    REQUIRE(source.addNode(registry.instantiate("BlockBaseColor", 101)));
    REQUIRE(source.addEdge({1, 0, 2, 0}));
    REQUIRE(source.addEdge({2, 2, 100, 0}));
    REQUIRE(source.addEdge({3, 0, 101, 0}));

    const std::filesystem::path graphPath = testRoot() / "subgraph_source.sgraph.json";
    REQUIRE(sg::saveGraph(graphPath, source));
    std::string error;
    auto document = sg::editor::Document::open(graphPath, registry, error);
    REQUIRE_MESSAGE(document != nullptr, error);

    const sg::editor::CommandResult result = document->applyCommands(command(
        document->revision(),
        R"({"op":"createSubgraph","name":"Leaf","selection":[2,3]})"));
    REQUIRE(result.ok);
    CHECK(result.message.empty());
    CHECK(result.dataJson.find("\"path\"") != std::string::npos);
    CHECK(document->graph().findNode(2) == nullptr);
    CHECK(document->graph().findNode(3) == nullptr);

    const sg::NodeInstance* subgraphNode = nullptr;
    for (const sg::NodeInstance& node : document->graph().nodes) {
        if (node.type == "Sub-graph" || node.type == "SubGraph") {
            subgraphNode = &node;
            break;
        }
    }
    REQUIRE(subgraphNode != nullptr);
    const sg::Value* reference = subgraphNode->setting("subgraph");
    REQUIRE(reference != nullptr);
    REQUIRE(reference->asString() != nullptr);
    CHECK(*reference->asString() == "Leaf");
    REQUIRE(subgraphNode->inputSlots().size() == 1);
    REQUIRE(subgraphNode->outputSlots().size() >= 2);
    const sg::Edge* inputEdge = document->graph().incomingEdge(
        subgraphNode->id, subgraphNode->inputSlots().front()->spec.id);
    REQUIRE(inputEdge != nullptr);
    CHECK(inputEdge->fromNode == 1);
    const sg::Edge* outputEdge = document->graph().incomingEdge(100, 0);
    REQUIRE(outputEdge != nullptr);
    CHECK(outputEdge->fromNode == subgraphNode->id);
    const sg::Edge* secondOutputEdge = document->graph().incomingEdge(101, 0);
    REQUIRE(secondOutputEdge != nullptr);
    CHECK(secondOutputEdge->fromNode == subgraphNode->id);
    CHECK(document->layout().nodes.size() == document->graph().nodes.size());

    const std::filesystem::path assetPath =
        document->assetPath().parent_path() / "subgraphs" / "Leaf.ssubgraph.json";
    REQUIRE(std::filesystem::exists(assetPath));
    const sg::GraphLoadResult loaded = sg::loadGraph(assetPath, registry);
    REQUIRE(loaded.ok);
    CHECK(static_cast<int>(loaded.graph.kind) == static_cast<int>(sg::GraphKind::SubGraph));
    CHECK(loaded.graph.name == "Leaf");
    CHECK(loaded.graph.properties.size() == 1);
    CHECK(loaded.graph.outputs.size() == 2);
    CHECK(loaded.graph.findNode(2) != nullptr);
    CHECK(loaded.graph.findNode(3) != nullptr);
    int outputNodes = 0;
    for (const sg::NodeInstance& node : loaded.graph.nodes) {
        if (node.type != "SubGraphOutput") {
            continue;
        }
        ++outputNodes;
        CHECK(loaded.graph.incomingEdge(node.id, 0) != nullptr);
        CHECK(loaded.graph.incomingEdge(node.id, 1) != nullptr);
    }
    CHECK(outputNodes == 1);
}


TEST_CASE("editor refreshes SubGraph slots after asset changes") {
    const sg::NodeRegistry registry = sg::makeBuiltinNodeRegistry();
    const std::filesystem::path root = testRoot();
    const std::filesystem::path project = root / "subgraph_refresh_project";
    std::error_code cleanup;
    std::filesystem::remove_all(project, cleanup);
    REQUIRE(std::filesystem::create_directories(project / "assets" / "subgraphs"));

    sg::Graph leaf;
    leaf.kind = sg::GraphKind::SubGraph;
    leaf.name = "Leaf";
    sg::Property tint;
    tint.name = "Tint";
    tint.refName = "_Tint";
    tint.type = sg::ValueType::Vector3;
    tint.defaultValue = sg::Value::makeVector3({1.0f, 1.0f, 1.0f});
    REQUIRE(leaf.addProperty(tint));
    leaf.outputs.push_back({"Color", sg::ValueType::Vector4, 0});
    REQUIRE(sg::saveGraph(project / "assets" / "subgraphs" / "Leaf.ssubgraph.json", leaf));

    sg::Graph main;
    main.name = "RefreshSubGraph";
    main.target.id = "preview";
    main.target.subTarget = "preview";
    sg::NodeInstance node = registry.instantiate("Sub-graph", 1);
    node.setSetting("subgraph", sg::Value::makeString(sg::ValueType::String, "Leaf"));
    REQUIRE(main.addNode(std::move(node)));
    const std::filesystem::path graphPath = project / "assets" / "main.sgraph.json";
    REQUIRE(sg::saveGraph(graphPath, main));

    std::string error;
    auto document = sg::editor::Document::open(graphPath, registry, error);
    REQUIRE_MESSAGE(document != nullptr, error);
    REQUIRE(document->graph().findNode(1)->inputSlots().size() == 1);
    REQUIRE(document->graph().findNode(1)->outputSlots().size() == 1);

    sg::Graph updated;
    updated.kind = sg::GraphKind::SubGraph;
    updated.name = "Leaf";
    REQUIRE(updated.addProperty(tint));
    sg::Property amount;
    amount.name = "Amount";
    amount.refName = "_Amount";
    amount.type = sg::ValueType::Float;
    amount.defaultValue = sg::Value::makeFloat(0.25f);
    REQUIRE(updated.addProperty(amount));
    updated.outputs.push_back({"Color", sg::ValueType::Vector4, 0});
    updated.outputs.push_back({"Mask", sg::ValueType::Float, 1});
    REQUIRE(sg::saveGraph(project / "assets" / "subgraphs" / "Leaf.ssubgraph.json", updated));

    const std::uint64_t revision = document->revision();
    sg::editor::CommandResult result =
        document->applyCommands(command(revision, R"({"op":"refreshSubGraphs"})"));
    REQUIRE(result.ok);
    CHECK(result.applied == 1);
    CHECK(document->revision() == revision + 1);
    CHECK(document->dirty());
    const sg::NodeInstance* refreshed = document->graph().findNode(1);
    REQUIRE(refreshed != nullptr);
    REQUIRE(refreshed->inputSlots().size() == 2);
    REQUIRE(refreshed->outputSlots().size() == 2);
    CHECK(refreshed->inputSlots()[0]->spec.name == "Amount");
    CHECK(refreshed->inputSlots()[1]->spec.name == "Tint");
    CHECK(refreshed->outputSlots()[0]->spec.name == "Color");
    CHECK(refreshed->outputSlots()[1]->spec.name == "Mask");
    CHECK(static_cast<int>(refreshed->outputSlots()[1]->spec.type) ==
          static_cast<int>(sg::ValueType::Float));

    REQUIRE(document->undo(error));
    const sg::NodeInstance* restored = document->graph().findNode(1);
    REQUIRE(restored != nullptr);
    CHECK(restored->inputSlots().size() == 1);
    CHECK(restored->outputSlots().size() == 1);

    std::filesystem::remove_all(project, cleanup);
}

TEST_CASE("editor refresh removes edges to deleted SubGraph slots") {
    const sg::NodeRegistry registry = sg::makeBuiltinNodeRegistry();
    const std::filesystem::path root = testRoot();
    const std::filesystem::path project = root / "subgraph_edge_refresh_project";
    std::error_code cleanup;
    std::filesystem::remove_all(project, cleanup);
    REQUIRE(std::filesystem::create_directories(project / "assets" / "subgraphs"));

    sg::Graph leaf;
    leaf.kind = sg::GraphKind::SubGraph;
    leaf.name = "Leaf";
    sg::Property tint;
    tint.name = "Tint";
    tint.refName = "_Tint";
    tint.type = sg::ValueType::Vector3;
    tint.defaultValue = sg::Value::makeVector3({1.0f, 1.0f, 1.0f});
    REQUIRE(leaf.addProperty(tint));
    leaf.outputs.push_back({"Color", sg::ValueType::Vector4, 0});
    REQUIRE(sg::saveGraph(project / "assets" / "subgraphs" / "Leaf.ssubgraph.json", leaf));

    sg::Graph main;
    main.name = "EdgeRefreshSubGraph";
    main.target.id = "preview";
    main.target.subTarget = "preview";
    sg::NodeInstance node = registry.instantiate("Sub-graph", 1);
    node.setSetting("subgraph", sg::Value::makeString(sg::ValueType::String, "Leaf"));
    REQUIRE(main.addNode(std::move(node)));
    const std::filesystem::path graphPath = project / "assets" / "main.sgraph.json";
    REQUIRE(sg::saveGraph(graphPath, main));

    std::string error;
    auto document = sg::editor::Document::open(graphPath, registry, error);
    REQUIRE_MESSAGE(document != nullptr, error);
    const sg::SlotInstance* tintSlot = document->graph().findNode(1)->findSlot("Tint");
    REQUIRE(tintSlot != nullptr);
    const sg::SlotId tintId = tintSlot->spec.id;
    const std::string connect =
        std::string(R"({"op":"addNode","type":"Float","id":2,"settings":{"value":0.5}},{"op":"connect","from":{"node":2,"slot":0},"to":{"node":1,"slot":)") +
        std::to_string(tintId) + "}}";
    sg::editor::CommandResult result =
        document->applyCommands(command(document->revision(), connect));
    REQUIRE(result.ok);
    REQUIRE(document->graph().incomingEdge(1, tintId) != nullptr);

    sg::Graph updated;
    updated.kind = sg::GraphKind::SubGraph;
    updated.name = "Leaf";
    sg::Property amount;
    amount.name = "Amount";
    amount.refName = "_Amount";
    amount.type = sg::ValueType::Float;
    amount.defaultValue = sg::Value::makeFloat(0.25f);
    REQUIRE(updated.addProperty(amount));
    updated.outputs.push_back({"Color", sg::ValueType::Vector4, 0});
    REQUIRE(sg::saveGraph(project / "assets" / "subgraphs" / "Leaf.ssubgraph.json", updated));

    const std::uint64_t revision = document->revision();
    result = document->applyCommands(command(revision, R"({"op":"refreshSubGraphs"})"));
    REQUIRE(result.ok);
    CHECK(document->revision() == revision + 1);
    const sg::NodeInstance* refreshed = document->graph().findNode(1);
    REQUIRE(refreshed != nullptr);
    REQUIRE(refreshed->inputSlots().size() == 1);
    CHECK(refreshed->inputSlots().front()->spec.name == "Amount");
    CHECK(document->graph().incomingEdge(1, tintId) == nullptr);

    std::filesystem::remove_all(project, cleanup);
}

TEST_CASE("editor createSubgraph supports more than four boundary inputs and outputs") {
    const sg::NodeRegistry registry = sg::makeBuiltinNodeRegistry();
    sg::Graph source;
    source.name = "WideSubgraphSource";
    source.target.id = "preview";
    source.target.subTarget = "preview";

    sg::NodeInstance custom = registry.instantiate("Custom Function", 10);
    custom.setSetting("inputSlots", sg::Value::makeString(
                                        sg::ValueType::String,
                                        "A0|float;A1|float;A2|float;A3|float;A4|float"));
    custom.setSetting("outputSlots", sg::Value::makeString(
                                         sg::ValueType::String,
                                         "O0|float;O1|float;O2|float;O3|float;O4|float"));
    REQUIRE(source.addNode(std::move(custom)));
    const sg::NodeDef* customDef = registry.find("Custom Function");
    REQUIRE(customDef != nullptr);
    REQUIRE(customDef->updateSlots != nullptr);
    REQUIRE(customDef->updateSlots(source, *source.findNode(10)));

    for (int index = 0; index < 5; ++index) {
        sg::NodeInstance input = registry.instantiate("Float", static_cast<sg::NodeId>(1 + index));
        input.setSetting("value", sg::Value::makeFloat(0.1f * static_cast<float>(index)));
        REQUIRE(source.addNode(std::move(input)));
        REQUIRE(source.addEdge({static_cast<sg::NodeId>(1 + index), 0, 10,
                                static_cast<sg::SlotId>(index)}));
        REQUIRE(source.addNode(registry.instantiate("BlockMetallic",
                                                    static_cast<sg::NodeId>(200 + index))));
        REQUIRE(source.addEdge({10, static_cast<sg::SlotId>(100 + index),
                                static_cast<sg::NodeId>(200 + index), 0}));
    }

    const std::filesystem::path graphPath = testRoot() / "wide_subgraph_source.sgraph.json";
    REQUIRE(sg::saveGraph(graphPath, source));
    std::string error;
    auto document = sg::editor::Document::open(graphPath, registry, error);
    REQUIRE_MESSAGE(document != nullptr, error);

    const sg::editor::CommandResult result = document->applyCommands(command(
        document->revision(),
        R"({"op":"createSubgraph","name":"Wide","selection":[10]})"));
    REQUIRE(result.ok);

    const sg::NodeInstance* subgraphNode = nullptr;
    for (const sg::NodeInstance& node : document->graph().nodes) {
        if (node.type == "Sub-graph" || node.type == "SubGraph") {
            subgraphNode = &node;
            break;
        }
    }
    REQUIRE(subgraphNode != nullptr);
    CHECK(subgraphNode->inputSlots().size() == 5);
    CHECK(subgraphNode->outputSlots().size() == 5);
    for (int index = 0; index < 5; ++index) {
        const sg::Edge* input = document->graph().incomingEdge(
            subgraphNode->id, subgraphNode->inputSlots()[index]->spec.id);
        REQUIRE(input != nullptr);
        CHECK(input->fromNode == static_cast<sg::NodeId>(1 + index));
        const sg::Edge* output = document->graph().incomingEdge(
            static_cast<sg::NodeId>(200 + index), 0);
        REQUIRE(output != nullptr);
        CHECK(output->fromNode == subgraphNode->id);
    }

    const sg::GraphLoadResult loaded =
        sg::loadGraph(document->assetPath().parent_path() / "subgraphs" / "Wide.ssubgraph.json",
                      registry);
    REQUIRE(loaded.ok);
    CHECK(loaded.graph.properties.size() == 5);
    CHECK(loaded.graph.outputs.size() == 5);
    int outputNodes = 0;
    for (const sg::NodeInstance& node : loaded.graph.nodes) {
        if (node.type != "SubGraphOutput") {
            continue;
        }
        ++outputNodes;
        for (int index = 0; index < 5; ++index) {
            CHECK(loaded.graph.incomingEdge(node.id, static_cast<sg::SlotId>(index)) != nullptr);
        }
    }
    CHECK(outputNodes == 1);

    std::error_code cleanup;
    std::filesystem::remove(testRoot() / "subgraphs" / "Wide.ssubgraph.json", cleanup);
}

TEST_CASE("editor createSubgraph copies categories and default precision") {
    const sg::NodeRegistry registry = sg::makeBuiltinNodeRegistry();
    const std::filesystem::path root = testRoot();
    sg::Graph source;
    source.name = "CategorySource";
    source.target.id = "preview";
    source.target.subTarget = "preview";
    source.defaultGraphPrecision = sg::GraphPrecision::Half;
    source.defaultPrecision = sg::ConcretePrecision::Half;
    sg::Category category;
    category.name = "Surface";
    category.children = {"Inputs"};
    source.categories.push_back(category);
    sg::Category inputsCategory;
    inputsCategory.name = "Inputs";
    inputsCategory.children = {"Advanced"};
    source.categories.push_back(inputsCategory);
    sg::Category advancedCategory;
    advancedCategory.name = "Advanced";
    source.categories.push_back(advancedCategory);

    sg::Property property;
    property.name = "Tint";
    property.refName = "_Tint";
    property.type = sg::ValueType::Float;
    property.defaultValue = sg::Value::makeFloat(0.5f);
    property.category = "Surface";
    REQUIRE(source.addProperty(property));
    sg::NodeInstance propertyNode = registry.instantiate("Property", 1);
    propertyNode.setSetting("property", sg::Value::makeString(sg::ValueType::String, "_Tint"));
    REQUIRE(source.addNode(std::move(propertyNode)));
    REQUIRE(source.addNode(registry.instantiate("BlockMetallic", 100)));
    REQUIRE(source.addEdge({1, 0, 100, 0}));

    const std::filesystem::path graphPath = root / "category_source.sgraph.json";
    REQUIRE(sg::saveGraph(graphPath, source));
    std::string error;
    auto document = sg::editor::Document::open(graphPath, registry, error);
    REQUIRE_MESSAGE(document != nullptr, error);
    const sg::editor::CommandResult result = document->applyCommands(command(
        document->revision(),
        R"({"op":"createSubgraph","name":"CategorySub","selection":[1]})"));
    REQUIRE(result.ok);

    const std::filesystem::path assetPath = root / "subgraphs" / "CategorySub.ssubgraph.json";
    const sg::GraphLoadResult loaded = sg::loadGraph(assetPath, registry);
    REQUIRE(loaded.ok);
    REQUIRE(loaded.graph.categories.size() == 3);
    const sg::Category* surfaceCategory = loaded.graph.findCategory("Surface");
    REQUIRE(surfaceCategory != nullptr);
    REQUIRE(surfaceCategory->children.size() == 1);
    CHECK(surfaceCategory->children.front() == "Inputs");
    const sg::Category* loadedInputsCategory = loaded.graph.findCategory("Inputs");
    REQUIRE(loadedInputsCategory != nullptr);
    REQUIRE(loadedInputsCategory->children.size() == 1);
    CHECK(loadedInputsCategory->children.front() == "Advanced");
    CHECK(loaded.graph.findCategory("Advanced") != nullptr);
    CHECK(static_cast<int>(loaded.graph.defaultGraphPrecision) ==
          static_cast<int>(sg::GraphPrecision::Half));
    CHECK(static_cast<int>(loaded.graph.defaultPrecision) ==
          static_cast<int>(sg::ConcretePrecision::Half));
    REQUIRE(loaded.graph.properties.size() == 1);
    CHECK(loaded.graph.properties.front().category == "Surface");

    std::error_code cleanup;
    std::filesystem::remove(assetPath, cleanup);
}

TEST_CASE("editor createSubgraph copies selected keyword definitions") {
    const sg::NodeRegistry registry = sg::makeBuiltinNodeRegistry();
    const std::filesystem::path root = testRoot();
    sg::Graph source;
    source.name = "KeywordSubgraphSource";
    source.target.id = "lit";
    source.target.subTarget = "lit";
    sg::Keyword keyword;
    keyword.name = "Mode";
    keyword.refName = "_MODE";
    keyword.type = sg::KeywordType::Boolean;
    keyword.defaultValue = 0;
    REQUIRE(source.addKeyword(keyword));

    sg::NodeInstance keywordNode = registry.instantiate("Keyword", 1);
    keywordNode.setSetting("keyword", sg::Value::makeString(sg::ValueType::String, "_MODE"));
    REQUIRE(source.addNode(std::move(keywordNode)));
    const sg::NodeDef* keywordDef = registry.find("Keyword");
    REQUIRE(keywordDef != nullptr);
    REQUIRE(keywordDef->updateSlots != nullptr);
    REQUIRE(keywordDef->updateSlots(source, *source.findNode(1)));
    REQUIRE(source.addNode(registry.instantiate("BlockMetallic", 100)));
    REQUIRE(source.addEdge({1, 0, 100, 0}));

    const std::filesystem::path graphPath = root / "keyword_subgraph_source.sgraph.json";
    REQUIRE(sg::saveGraph(graphPath, source));
    std::string error;
    auto document = sg::editor::Document::open(graphPath, registry, error);
    REQUIRE_MESSAGE(document != nullptr, error);

    const sg::editor::CommandResult result = document->applyCommands(command(
        document->revision(),
        R"({"op":"createSubgraph","name":"KeywordSub","selection":[1]})"));
    REQUIRE(result.ok);

    const std::filesystem::path assetPath =
        root / "subgraphs" / "KeywordSub.ssubgraph.json";
    const sg::GraphLoadResult loaded = sg::loadGraph(assetPath, registry);
    REQUIRE(loaded.ok);
    REQUIRE(loaded.graph.keywords.size() == 1);
    CHECK(loaded.graph.keywords.front().name == "Mode");
    CHECK(loaded.graph.keywords.front().refName == "_MODE");
    CHECK(static_cast<int>(loaded.graph.keywords.front().type) ==
          static_cast<int>(sg::KeywordType::Boolean));
    REQUIRE(loaded.graph.findNode(1) != nullptr);
    const sg::Value* copied = loaded.graph.findNode(1)->setting("keyword");
    REQUIRE(copied != nullptr);
    REQUIRE(copied->asString() != nullptr);
    CHECK(*copied->asString() == "_MODE");

    std::error_code cleanup;
    std::filesystem::remove(assetPath, cleanup);
}
TEST_CASE("editor createCustomFunction writes a shaders whitelist asset") {
    const sg::NodeRegistry registry = sg::makeBuiltinNodeRegistry();
    const std::filesystem::path project = testRoot() / "custom_function_project";
    std::error_code cleanup;
    std::filesystem::remove_all(project, cleanup);
    REQUIRE(std::filesystem::create_directories(project / "shaders"));
    REQUIRE(std::filesystem::create_directories(project / "assets"));
    const std::filesystem::path graphPath = project / "assets" / "source.sgraph.json";
    std::filesystem::copy_file(sourceGraph(), graphPath);

    std::string error;
    auto document = sg::editor::Document::open(graphPath, registry, error);
    REQUIRE_MESSAGE(document != nullptr, error);
    const std::uint64_t revision = document->revision();
    const std::size_t initialNodes = document->graph().nodes.size();
    const char* hlsl = "void EdgeTint(float Amount, out float3 Color) { Color = Amount.xxx; }";
    const std::string request =
        std::string(R"({"op":"createCustomFunction","name":"EdgeTint","hlsl":")") + hlsl +
        R"("})";
    sg::editor::CommandResult result = document->applyCommands(command(revision, request));
    REQUIRE(result.ok);
    CHECK(result.applied == 1);
    CHECK(document->revision() == revision + 1);
    CHECK(document->dirty());
    CHECK(result.dataJson.find("\"functionSource\"") != std::string::npos);
    CHECK(result.dataJson.find("\"node\"") != std::string::npos);
    CHECK(document->graph().nodes.size() == initialNodes + 1);
    const sg::NodeInstance* customFunction = nullptr;
    for (const sg::NodeInstance& node : document->graph().nodes) {
        if (node.type == "Custom Function") {
            customFunction = &node;
        }
    }
    REQUIRE(customFunction != nullptr);
    const sg::Value* sourceType = customFunction->setting("sourceType");
    const sg::Value* functionName = customFunction->setting("functionName");
    const sg::Value* functionSource = customFunction->setting("functionSource");
    const sg::Value* inputSlots = customFunction->setting("inputSlots");
    const sg::Value* outputSlots = customFunction->setting("outputSlots");
    REQUIRE(sourceType != nullptr);
    REQUIRE(functionName != nullptr);
    REQUIRE(functionSource != nullptr);
    REQUIRE(inputSlots != nullptr);
    REQUIRE(outputSlots != nullptr);
    REQUIRE(sourceType->asString() != nullptr);
    REQUIRE(functionName->asString() != nullptr);
    REQUIRE(functionSource->asString() != nullptr);
    REQUIRE(inputSlots->asString() != nullptr);
    REQUIRE(outputSlots->asString() != nullptr);
    CHECK(*sourceType->asString() == "file");
    CHECK(*functionName->asString() == "EdgeTint");
    CHECK(*functionSource->asString() == "custom-functions/EdgeTint.hlsl");
    CHECK(*inputSlots->asString() == "Amount|float");
    CHECK(*outputSlots->asString() == "Color|vector3");
    CHECK(customFunction->inputSlots().size() == 1);
    CHECK(customFunction->outputSlots().size() == 1);
    CHECK(customFunction->inputSlots().front()->spec.name == "Amount");
    CHECK(customFunction->outputSlots().front()->spec.name == "Color");
    CHECK(static_cast<int>(customFunction->outputSlots().front()->concreteType) ==
          static_cast<int>(sg::ConcreteValueType::Vector3));
    CHECK(document->layout().nodes.size() == document->graph().nodes.size());

    const std::filesystem::path assetPath =
        project / "shaders" / "custom-functions" / "EdgeTint.hlsl";
    REQUIRE(std::filesystem::exists(assetPath));
    std::ifstream stream(assetPath, std::ios::binary);
    REQUIRE(stream.good());
    const std::string contents((std::istreambuf_iterator<char>(stream)),
                               std::istreambuf_iterator<char>());
    CHECK(contents == hlsl);

    result = document->applyCommands(command(
        document->revision(),
        R"({"op":"createCustomFunction","name":"EdgeTint","hlsl":"float4 Other();"})"));
    CHECK_FALSE(result.ok);
    CHECK(result.code == "SG_INVALID_VALUE");
    CHECK(document->graph().nodes.size() == initialNodes + 1);

    result = document->applyCommands(command(
        document->revision(),
        R"({"op":"createCustomFunction","name":"../escape","hlsl":"float4 Other();"})"));
    CHECK_FALSE(result.ok);
    CHECK(result.code == "SG_INVALID_VALUE");

    std::filesystem::remove_all(project, cleanup);
}


TEST_CASE("editor syncs SubGraphOutput slots into graph outputs") {
    const sg::NodeRegistry registry = sg::makeBuiltinNodeRegistry();
    sg::Graph source;
    source.kind = sg::GraphKind::SubGraph;
    source.name = "OutputSync";
    REQUIRE(source.addNode(registry.instantiate("Float", 1)));
    REQUIRE(source.addNode(registry.instantiate("SubGraphOutput", 2)));
    REQUIRE(source.addEdge({1, 0, 2, 0}));

    const std::filesystem::path graphPath = testRoot() / "output_sync.ssubgraph.json";
    REQUIRE(sg::saveGraph(graphPath, source));
    std::string error;
    auto document = sg::editor::Document::open(graphPath, registry, error);
    REQUIRE_MESSAGE(document != nullptr, error);
    REQUIRE(document->graph().outputs.size() == 1);
    CHECK(document->graph().outputs.front().name == "Out 1");
    CHECK(static_cast<int>(document->graph().outputs.front().type) ==
          static_cast<int>(sg::ValueType::Float));

    sg::editor::CommandResult result = document->applyCommands(command(
        document->revision(),
        R"({"op":"addNode","type":"Vector4","id":3,"settings":{"value":[1.0,2.0,3.0,4.0]}},{"op":"connect","from":{"node":3,"slot":0},"to":{"node":2,"slot":1}})"));
    CAPTURE(result.code);
    CAPTURE(result.message);
    REQUIRE(result.ok);
    REQUIRE(document->graph().outputs.size() == 2);
    CHECK(document->graph().outputs[0].name == "Out 1");
    CHECK(static_cast<int>(document->graph().outputs[1].type) ==
          static_cast<int>(sg::ValueType::Vector4));
    CHECK(document->graph().outputs[1].slot == 1);
    CHECK(document->graph().outputs[1].name == "Out 2");

    result = document->applyCommands(command(
        document->revision(), R"({"op":"disconnect","from":{"node":3,"slot":0}})"));
    REQUIRE(result.ok);
    REQUIRE(document->graph().outputs.size() == 1);
    CHECK(document->graph().outputs.front().slot == 0);
}


TEST_CASE("editor expands SubGraph node slots from subgraph assets") {
    const sg::NodeRegistry registry = sg::makeBuiltinNodeRegistry();
    const std::filesystem::path project = testRoot() / "subgraph_node_project";
    std::error_code cleanup;
    std::filesystem::remove_all(project, cleanup);
    REQUIRE(std::filesystem::create_directories(project / "assets" / "subgraphs"));

    sg::Graph leaf;
    leaf.kind = sg::GraphKind::SubGraph;
    leaf.name = "Leaf";
    sg::Property tint;
    tint.name = "Tint";
    tint.refName = "_Tint";
    tint.type = sg::ValueType::Vector4;
    tint.defaultValue = sg::Value::makeVector4({1.0f, 1.0f, 1.0f, 1.0f});
    REQUIRE(leaf.addProperty(tint));
    leaf.outputs.push_back({"Out", sg::ValueType::Float, 0});
    REQUIRE(sg::saveGraph(project / "assets" / "subgraphs" / "Leaf.ssubgraph.json", leaf));

    sg::Graph leafTwo;
    leafTwo.kind = sg::GraphKind::SubGraph;
    leafTwo.name = "LeafTwo";
    sg::Property amount;
    amount.name = "Amount";
    amount.refName = "_Amount";
    amount.type = sg::ValueType::Float;
    amount.defaultValue = sg::Value::makeFloat(0.0f);
    REQUIRE(leafTwo.addProperty(amount));
    leafTwo.outputs.push_back({"Color", sg::ValueType::Vector4, 0});
    REQUIRE(sg::saveGraph(project / "assets" / "subgraphs" / "LeafTwo.ssubgraph.json", leafTwo));

    const std::filesystem::path graphPath = project / "assets" / "main.sgraph.json";
    std::filesystem::copy_file(sourceGraph(), graphPath);
    std::string error;
    auto document = sg::editor::Document::open(graphPath, registry, error);
    REQUIRE_MESSAGE(document != nullptr, error);

    sg::editor::CommandResult result = document->applyCommands(command(
        document->revision(),
        R"({"op":"addNode","type":"Sub-graph","id":20,"position":[10,20],"settings":{"subgraph":"Leaf"}})"));
    REQUIRE(result.ok);
    const sg::NodeInstance* node = document->graph().findNode(20);
    REQUIRE(node != nullptr);
    REQUIRE(node->inputSlots().size() == 1);
    REQUIRE(node->outputSlots().size() == 1);
    CHECK(node->inputSlots().front()->spec.name == "Tint");
    CHECK(static_cast<int>(node->inputSlots().front()->spec.type) ==
          static_cast<int>(sg::ValueType::Vector4));
    CHECK(node->outputSlots().front()->spec.name == "Out");
    CHECK(static_cast<int>(node->outputSlots().front()->spec.type) ==
          static_cast<int>(sg::ValueType::Float));
    CHECK(document->layout().nodes.size() == document->graph().nodes.size());

    result = document->applyCommands(command(
        document->revision(),
        R"({"op":"setNodeSetting","node":20,"name":"subgraph","value":"LeafTwo"})"));
    REQUIRE(result.ok);
    node = document->graph().findNode(20);
    REQUIRE(node != nullptr);
    REQUIRE(node->inputSlots().size() == 1);
    REQUIRE(node->outputSlots().size() == 1);
    CHECK(node->inputSlots().front()->spec.name == "Amount");
    CHECK(static_cast<int>(node->inputSlots().front()->spec.type) ==
          static_cast<int>(sg::ValueType::Float));
    CHECK(node->outputSlots().front()->spec.name == "Color");
    CHECK(static_cast<int>(node->outputSlots().front()->spec.type) ==
          static_cast<int>(sg::ValueType::Vector4));

    std::filesystem::remove_all(project, cleanup);
}


TEST_CASE("editor refreshes SubGraph node slots when opening a document") {
    const sg::NodeRegistry registry = sg::makeBuiltinNodeRegistry();
    const std::filesystem::path project = testRoot() / "subgraph_open_project";
    std::error_code cleanup;
    std::filesystem::remove_all(project, cleanup);
    REQUIRE(std::filesystem::create_directories(project / "assets" / "subgraphs"));

    sg::Graph leaf;
    leaf.kind = sg::GraphKind::SubGraph;
    leaf.name = "Leaf";
    sg::Property tint;
    tint.name = "Tint";
    tint.refName = "_Tint";
    tint.type = sg::ValueType::Vector3;
    tint.defaultValue = sg::Value::makeVector3({1.0f, 1.0f, 1.0f});
    REQUIRE(leaf.addProperty(tint));
    leaf.outputs.push_back({"Color", sg::ValueType::Vector4, 0});
    REQUIRE(sg::saveGraph(project / "assets" / "subgraphs" / "Leaf.ssubgraph.json", leaf));

    sg::Graph main;
    main.name = "SubGraphOpen";
    main.target.id = "preview";
    main.target.subTarget = "preview";
    sg::NodeInstance node = registry.instantiate("Sub-graph", 1);
    node.setSetting("subgraph", sg::Value::makeString(sg::ValueType::String, "Leaf"));
    REQUIRE(main.addNode(std::move(node)));
    REQUIRE(main.findNode(1)->inputSlots().size() > 1);
    const std::filesystem::path graphPath = project / "assets" / "main.sgraph.json";
    REQUIRE(sg::saveGraph(graphPath, main));

    std::string error;
    auto document = sg::editor::Document::open(graphPath, registry, error);
    REQUIRE_MESSAGE(document != nullptr, error);
    const sg::NodeInstance* reopened = document->graph().findNode(1);
    REQUIRE(reopened != nullptr);
    REQUIRE(reopened->inputSlots().size() == 1);
    REQUIRE(reopened->outputSlots().size() == 1);
    CHECK(reopened->inputSlots().front()->spec.name == "Tint");
    CHECK(static_cast<int>(reopened->inputSlots().front()->spec.type) ==
          static_cast<int>(sg::ValueType::Vector3));
    CHECK(reopened->outputSlots().front()->spec.name == "Color");
    CHECK(static_cast<int>(reopened->outputSlots().front()->spec.type) ==
          static_cast<int>(sg::ValueType::Vector4));
    CHECK_FALSE(document->dirty());

    std::filesystem::remove_all(project, cleanup);
}
